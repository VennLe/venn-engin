# 材质编辑器系统设计方案 · 2026-11-23

> 范围：`venn` 引擎（`/e/code/cpp/venn-engin`），初稿 HEAD `de64583`；P0/P1 落地后当前 HEAD `783c249`（`b0d84ba` → `783c249`）。
> **阅读顺序提示**：§4~§6 是初稿按理想架构写的规格，含 20 处虚构符号/过时行号/错误归因；实现 P2 前**必须先读 §8 的「P2 落地校正」**，以该章节的可执行边界为准。
> 目标：把「材质编辑器」定义成 **UI 编辑层 + 节点图 IR + 代码生成 + 编译/变体管线 + 资产与运行时绑定** 五层合起来的系统，给出从一次鼠标操作到屏幕上像素变化的完整链路。
> 本文是**设计方案**，不含实现；文中所有路径、符号、行号均以当前仓库源码为准（已逐项核对，不引用过时的路线图结论）。

---

## 0 · 先回答一个前置问题：这不是在推翻既有结论

仓库里对「材质节点图」有明确的**否定结论**，共四处：

| 文档 | 位置 | 原文要点 |
| --- | --- | --- |
| `docs/editor_roadmap.md` | L1069-1083 | **E24 资产编辑器框架（材质节点图 / 曲线编辑器）**，规划了 `editor/AssetEditorHost.*` / `editor/MaterialGraph.*` / `editor/CurveEditor.*`，规模 L，状态「待做」 |
| `docs/remaining_work_2026-10-27.md` | L183、L578 | `E24 \| 0 \| 明确不建议现在做` |
| `docs/panel_gap_review_2026-11-02.md` | L254 | `C10 \| 材质节点图（E24） \| 0 \| 明确不建议现在做（二次元材质是参数化的，118 个参数面板够用）` |
| `docs/developer_workflow_gaps.md` | L350-352 | 「不建议现在做的：材质节点图（E24 全量）—— 二次元材质是参数化的（ramp/SDF/各向异性）」 |

`docs/ship_roadmap.md:1226`、`docs/world_scale_roadmap.md:269` 也把它列为「非出游戏的必要条件」。

**这个结论今天仍然对**，但只对「一步到位做一个 UE 式、能编译任意 HLSL 的全量节点编辑器」成立。它成立的技术根因有三条，本方案必须逐条回避：

1. **变体位宽已经用满**：`engine/render/ShaderKeywords.h:95-128` 的 `ShaderKeyword` 是 8 位，`kKeywordAll` 已占满 bit0..7，`static_assert(kKeywordCount == VENN_KEYWORD_COUNT)`（L134-141）与 CMake `SHADER_KEYWORDS`（`CMakeLists.txt:620-635`）、`pbr.frag` 的 `#if` 三处逐位对齐。把「用了哪张图」塞进关键字位会立刻引爆 `2^N`。
2. **变体族共用一份 `VkPipelineLayout`**：`engine/render/VariantPipelines.h:17-23` 明确所有变体共享 `m_base.sharedLayout`，所以任何生成代码都**不能新增 set / binding**，也不能改 push 常量大小（`RenderTypes.h:282-293` 的 128 B 已满）。
3. **逐材质标量只有一条通道**：`engine/render/Bindless.h:94-139` 的 `GpuMaterialPage`（**112 B = 7×16 B**，`Bindless.h:130-139` 有 `sizeof` 与 7 个 `offsetof` 的 `static_assert`）是「全引擎唯一能放逐材质浮点的地方」。**前 32 B 与 32 B 时代逐字节相同**是真实且被源码注释（`Bindless.h:95-97`）钉死的设计约束；~~但把它归因成「被 `tools/verify_material_page.py` 的逐像素恒等判据钉死为逐字节兼容」是错的~~ **（P2 校正 C1：该脚本是端到端截图/像素判据，不读页表内存字节，不存在「字节→脚本」的因果关系；逐字节兼容应靠 `static_assert` 与 `.spv` 哈希基线证明）。详见 §8「P2 落地校正」C1**。

所以本方案的主张是：

> **节点图不取代参数化材质，而是它的另一种前端。**
> 图的输出槽一对一映射回 `assets::Material::Params` 与 `GpuMaterialPage` 字段；`.vmat`、材质实例稀疏覆盖、`bindless` 页表、场景序列化全部原样保留。图只是给「参数从哪来」增加了一条可表达、可复用、可 A/B 的推导链。
> 代码生成不是「编译一整份 pbr.frag 的替代 shader」，而是**生成注入片段**，在 `-DVENN_MATERIAL_GRAPH` 下由现有 `pbr.frag` 的材质取值处调用；`graphKey` 作为**与 KeywordMask 正交的独立轴**进入管线缓存，不占变体位。

这样 E24 的顾虑（参数化够用、别炸变体）被结构性满足，而用户要的五层能力全部落地。开工判据也写清楚：**只有当出现「需要 per-pixel 自定义逻辑」「跨材质复用同一套推导」「美术要反复 A/B 试错」三类需求之一时才启动**；纯调参继续用 `InspectorPanel::drawMaterialSection()`（`editor/InspectorPanel.cpp:8294`）。

---

## 1 · 总架构：五层与两条回路

```
┌─ L1  UI 编辑层 ───────────────────────────────────────────────────────┐
│  AssetEditorHost（多标签资产编辑器外壳）                               │
│  MaterialGraphPanel：节点库 │ 画布 │ 属性+预览球+编译诊断              │
│  GraphCanvas（新抽的公共画布控件）  / 命令 / 撤销 / logRect / TR()     │
└───────────────────────┬──────────────────────────────────────────────┘
                        │ 编辑操作 → 图变更事件（带 undo token）
┌─ L2  节点图 IR ────────▼──────────────────────────────────────────────┐
│  MaterialGraph（nodes / edges / outputs / meta）                      │
│  MaterialNodeRegistry（节点库 SSOT）  /  MGType 端口类型系统           │
│  validateGraph() → canonicalize() → graphDigest() → GraphKey           │
│  .mg.json 序列化 + 版本迁移                                           │
└───────────────────────┬──────────────────────────────────────────────┘
                        │ 规范 IR（视觉字段已剥离）
┌─ L3  代码生成 ─────────▼──────────────────────────────────────────────┐
│  优化：DCE / 常量折叠 / CSE / 输出槽绑定 / 成本检查                    │
│  降级：可完全折叠 → 直接写回 Material::Params（不产生 shader）         │
│  生成：material_graph.inc.glsl（函数体 + #line 映射）+ 参数 payload    │
└───────────────────────┬──────────────────────────────────────────────┘
                        │ GraphKey + GLSL 片段 + payload
┌─ L4  编译 / 变体管线 ──▼──────────────────────────────────────────────┐
│  稀疏编译：只编「该图实际用到的 KeywordMask」白名单                   │
│  产物：pbr.g<key16>.k<mask>.frag.spv → build/bin/shaders               │
│  VariantPipelines::get(KeywordMask, GraphKey)（共用 layout 不变）      │
│  ShaderHotReload 监听 .spv / VkPipelineCache 持久化 / DDC 缓存         │
│  缺产物 → 回退参数化基线图（永不黑屏）                                │
└───────────────────────┬──────────────────────────────────────────────┘
                        │ spv + payload + 回退标记
┌─ L5  资产与运行时绑定 ─▼──────────────────────────────────────────────┐
│  .vmat v2 持 graph 引用 / ContentBrowser / MaterialLibrary / .vmeta    │
│  SceneSerializer 只写引用+overrides / Bindless::materialPage() 写页表   │
│  Renderer::bindForwardVariant(kw, graphKey) → drawMesh → 像素          │
│  AssetBudget retain/release / AssetC --bake-material-graphs / shipping │
└──────────────────────────────────────────────────────────────────────┘
```

**两条回路**：
- **快回路（编辑期，秒级）**：拖动节点 → 图变更 → 优化器判断「可折叠」→ 直接改 `Material::Params` → `BindlessTextures::materialPage()` 下一帧写页表 → 预览球立刻变。**不经过编译**，覆盖 80% 的调参操作。
- **慢回路（编译期，亚秒~数秒）**：图含自定义运算，无法折叠 → 生成 GLSL → 按 mask 稀疏编译 → .spv 落盘 → `ShaderHotReload::poll()` 检测 mtime → `Renderer::pollShaderReload()` 触发 `createPipelines()` 变体族 `clear()` → 下一帧 `get()` 重读新 spv → 预览球与场景同步刷新。

两条回路共用同一份 IR、同一套撤销、同一个 `GraphKey`。**快回路是默认路径**，这是本方案能避开变体爆炸的核心。

---

## 2 · L1 · UI 编辑层：从界面操作说起

### 2.1 入口与窗口宿主

| 操作 | 落点 |
| --- | --- |
| ContentBrowser 双击 `.vmat` / `.mg.json` | `editor/ContentBrowser.cpp` 现有 `.vmat` 过滤（L110-112）扩展 `.mg.json`，走 `drag::kAsset` 同一套载荷 |
| Inspector 材质页 `Open Graph` 按钮 | `editor/InspectorPanel.cpp:8294 drawMaterialSection()` 头部增加一个按钮 + `MAT-GRAPH-OPEN` 锚点 |
| 命令面板 `Material: Open Graph Editor` | `EditorApp.cpp:11639 registerEditorCommands()` 加一条 `CommandDesc`；`EngineCommandRegistry::syncFromUi()` 自动投影成 `ui.*` 零参命令 |
| 脚本/Agent | `editor/AgentCommands.cpp` 新增 `material.graph.open / material.graph.compile / material.graph.digest / material.graph.list` 四条，权限 `Write`（除 list/digest 为 `Read`），声明 `supportsDryRun` |
| 面板注册 | `EditorApp.cpp:402-614 buildPanelTable()` 加一行 `PanelDesc{id="matgraph", title=TR("Material Graph"), group=PanelGroup::Authoring, ...}`；当前 49 条、`kMaxPanels=56`，余量足够。窗口稳定 ID 必须是 `###panel_matgraph` |

**`AssetEditorHost`（新）**：`editor/AssetEditorHost.h/.cpp`，E24 原本就规划了这个文件。职责是**多标签资产编辑器外壳**：标签条（复用 `editor/ViewportTabs.cpp` 的手绘 `InvisibleButton` + DrawList 标签）、脏标记 `*`、Ctrl+S / Ctrl+Tab、关闭前确认、每个标签持有一个 `AssetEditor*`。第一版只注册 `MaterialGraphEditor` 一种编辑器类型，但接口留 `IAssetEditor{load(path), save(), draw(), dirty(), assetId()}` 给后续 CurveEditor / Prefab / AnimGraph 复用——这是 E24 里「框架」两个字的兑现方式。

### 2.2 主界面三栏

```
┌ 左：节点库 ──┬──────── 中：图画布 ──────────────┬─ 右：检查器 ──────┐
│ 搜索框      │  面包屑 / 自动排布 / 缩放 / A-B  │  预览球（离屏 RT） │
│ 分类树      │  ┌────┐      ╭────╮   ┌──────┐   │  节点属性          │
│  Constant   │  │Tex │─────▶│ Mul│──▶│Output│   │  图统计 / 成本     │
│  Texture    │  └────┘      ╰────╯   │ Base │   │  编译状态 / 错误   │
│  Math       │       网格背景 / 贝塞尔连线       │  （点击跳节点）    │
│  Utility    │                                  │                    │
│  Output     │  右键：添加节点 / 注释框 / 对齐   │                    │
└─────────────┴──────────────────────────────────┴────────────────────┘
```

### 2.3 逐项交互契约

| 用户动作 | 行为 | 撤销 / 事件 |
| --- | --- | --- |
| 从节点库拖到画布 | 在落点创建节点，端口按类型着色；`MG-NODE-ADD type= id=` 日志 | `MaterialGraphEditCommand`（新增，见 §2.5） |
| 从输出端口拖到输入端口 | 类型兼容才亮绿；不兼容亮红且松手不连；连上后若目标已有边则替换 | 同一命令，记录 before/after edge |
| 拖到空白处松手 | 弹出「按类型过滤的节点搜索菜单」，选中后自动连线 | 同上 |
| 滚轮 / 中键拖动 | 缩放（0.4~2.5）/ 平移；`toScreen/toCanvas` 双向变换 | 不进撤销（视图状态走 `EditorLayoutIO`） |
| 框选 / Ctrl+A / Delete | 多选、批量删除、批量复制粘贴（内部重映射 id） | 单条合并命令 |
| 右键节点 / 画布 / 连线 | `##nodectx` / `##canvasctx` / `##edgectx` 菜单：断开、折叠为常量、创建子图、注释 | 命令 |
| 点属性侧栏改常量 | 连续拖动合并为一次撤销（`Command.h` 的 `mergeAfter` 思路，参考 `ParamEditCommand`） | `ParamEditCommand` 复用 |
| `Ctrl+S` | 保存 `.mg.json` → 计算 `GraphKey` → 触发 L3/L4 → 更新所有引用材质 | 可撤销但最终落盘需确认 |
| `F5` / 自动 | 重新编译 + 热重载；编译错误进右侧错误面板 | `MAT-GRAPH-COMPILE key= ok= ms=` |
| `A / B` 切换 | 关闭图求值，回退参数化基线 `pbr.k<mask>.frag.spv`，逐像素对比 | `MAT-GRAPH-AB diff=` 日志 |
| 点错误行 | 生成代码带 `#line` 映射，跳到对应节点并高亮 | `MAT-GRAPH-GOTO node=` |

**预览球**：复用 #20 已落地的「Renderer/PostProcess 支持离屏视口输出」（`Renderer::recordOffscreenTarget()` `Renderer.cpp:7107-7124`），把一个单位球 + IBL 环境渲到离屏 RT，用 `ImGui::Image` 嵌入右栏。球体材质就是当前图的宿主材质；切换金属/粗糙预设、旋转、线框由右栏控制。**不新起一个 RenderPass**，避免和 FrameGraph 的 `kMaxPasses=5` 冲突。

### 2.4 复用 vs 新写（UI 层）

| 能力 | 现状 | 决策 |
| --- | --- | --- |
| 面板注册 / dock / 页签 / 工作区 / 布局落盘 | `editor/PanelRegistry.h`（`PanelDesc`、`kMaxPanels=56`）、`EditorApp.cpp:1362-1386 drawPanels`、`PanelDock.h`、`ViewportTabs.cpp`、`AnimationDock.cpp`、`Workspace.cpp`、`EditorLayoutIO.cpp` | **直接复用**，只加一行 |
| 节点画布交互 | `editor/AnimatorGraphPanel.cpp`：`toScreen/toCanvas`(L214/220)、`hitNode()`(L224)、`drawCanvas()`(L634)、滚轮缩放(662-668)、中键平移、`m_dragNode`(729)、`AddBezierCubic`(822)、`##nodectx/##canvasctx`(742-776)、三栏 `drawContent()` | **抽取成 `editor/GraphCanvas.h/.cpp` 公共控件**，不要复制。这是本方案第一个必须做的重构：目前 `AnimatorGraphPanel`、`CurveEditorPanel`、`TimelineEditorWindow`、`UiEditorWindow` 各自重写了一份 DrawList 交互 |
| 图数据/校验/JSON | `engine/animation/AnimGraphCanvas.h/.cpp`：`validateCanvas()`(L65)、`autoLayoutCanvas()`(L130, Kahn 分层)、`canvasToJson/FromJson()`(L189/215) | **借鉴结构，不直接复用**：它的 `outputType` 只有 `pose`、节点 type 只有 `clip/blend/state/output/param`，端口类型体系要重写（见 §3.2）。`autoLayoutCanvas()` 的 Kahn 分层可直接移植 |
| 拖拽贴图到节点 | `EditorDragDrop.h` `drag::kAsset` + `ContentBrowser.cpp:1758/2383` 载荷源 + `InspectorPanel::drawTextureChip()`(L8119) + `ThumbnailCache` | **直接复用** |
| 撤销栈 | `editor/Command.h`（`CommandStack` 128 上限、`SceneDeltaCommand`、`RawBytesEditCommand`、`ParamEditCommand`）、`EditorContext::structuralEdit()`(L601) | 复用栈；**新写** `MaterialGraphEditCommand`（见下） |
| 命令契约 / dry-run | `editor/EngineCommand.h/.cpp`（`CmdResult`/`CmdPermission`/`stateDigest`）、`AgentCommands.cpp` | 直接复用 |
| i18n / 字体 | `engine/i18n/ZhTable.cpp`、`editor/Localization.h` 的 `TR/TRL/trId`、`tools/check_font_coverage.py`、`tools/verify_i18n_coverage.py` | 所有字面量包 `TR()`；新汉字必须重跑 `gen_sdf_atlas.py` 并同步 `build/bin/assets/ui/fonts/` |
| 自动化锚点 | `engine/ui/DebugRects.h::logRect()`(L167)、`WidgetRegistry`、`tools/launcher_kit.py` 的 `wait_rect/click_rect` | 每个可点控件打稳定 tag：`MG-NODE`、`MG-PORT`、`MG-SLOT`、`MG-PREVIEW`、`MG-ERROR`；验收脚本只用 `wait_rect`，禁止写死坐标 |

### 2.5 撤销命令（必须新写）

`RawBytesEditCommand` 按字节回滚、`SceneDeltaCommand` 只快照场景，都不适用图拓扑。新增：

```cpp
// editor/Command.h
class MaterialGraphEditCommand : public Command {
    std::string m_assetPath;              // .mg.json 路径
    std::string m_before, m_after;        // 规范 IR JSON（不含视觉字段）
    uint64_t    m_beforeKey, m_afterKey;  // GraphKey，用于判断是否需要重编译
public:
    void undo() override;                 // 写回 m_before + 内存 IR 重建 + 条件重编译
    void redo() override;
    const char* name() const override { return "Edit Material Graph"; }
    bool mergeAfter(const Command& next) override;  // 连续属性拖动合并
};
```

**关键取舍**：撤销时若 `beforeKey == afterKey`（只是位置/注释变化），**不触发重编译**；只有规范 IR 变了才走慢回路。这条直接决定编辑手感。

---

## 3 · L2 · 节点图 IR

### 3.1 数据模型（`engine/material/MaterialGraph.h`，纯 CPU、无 ImGui）

```cpp
enum class MGType : uint8_t { Float, Vec2, Vec3, Vec4, Texture, Bool, Material };
enum class MGStage : uint8_t { Fragment, Vertex, Both };

struct MGPort { std::string name; MGType type; std::string label; bool optional = false; };
struct MGNode {
    uint32_t id = 0;              // 资产内稳定，删除不复用
    std::string type;             // MaterialNodeRegistry 的键
    std::vector<MGValue> params;  // 常量参数（按 registry 声明顺序）
    glm::vec2 pos{0};             // 视觉字段，不进 digest
    std::string comment;          // 视觉字段，不进 digest
    bool collapsed = false;       // 视觉字段
};
struct MGEdge {
    uint32_t fromNode, fromPort;  // 端口用索引，不用字符串
    uint32_t toNode,   toPort;
};
struct MGOutputBinding { std::string slot; MGEdge source; }; // slot = "baseColor" / "metallic" / ...
struct MaterialGraph {
    uint32_t version = kMaterialGraphVersion;   // 从 1 开始，独立版本号
    std::string id;                             // 资产稳定 id
    std::string parent;                         // 可选：继承另一张图（P3）
    std::vector<MGNode> nodes;
    std::vector<MGEdge> edges;
    std::vector<MGOutputBinding> outputs;
    std::string meta;                           // 作者/标签，不进 digest
};
```

**四条硬约束**（写进 header 注释和自检）：
1. `outputs` 的 slot 必须来自 `Material::Params` 的既有字段白名单（§3.4），**不允许自定义输出槽**——这是「图不取代参数化材质」的兑现点。
2. 单图节点数 ≤ 256、纹理节点 ≤ 11（受 `GpuMaterialPage` 的贴图槽数限制）、参数 payload ≤ 页表尾段容量（§5.3）。
3. 不允许 `MGStage::Vertex`（位移/顶点动画）进入 P0~P2；`pbr.frag` 的 hook 在片元，顶点位移需要另一套 `water.vert` 式的方案，列为 P4 边界。
4. 图必须无环、每个必填输入恰有一条边、每个输出槽恰有一条边。

### 3.2 类型系统与隐式转换

| 从 \ 到 | Float | Vec2 | Vec3 | Vec4 | Texture |
| --- | --- | --- | --- | --- | --- |
| Float | ✅ | ✅ 广播 | ✅ 广播 | ✅ 广播 | ❌ |
| Vec2 | ❌ | ✅ | ❌ | ❌ | ❌ |
| Vec3 | ❌ | ❌ | ✅ | ✅ 补 1 | ❌ |
| Vec4 | ❌ | ❌ | ⚠ 截断（警告） | ✅ | ❌ |
| Texture | ❌ | ❌ | ❌ | ❌ | ✅（只进 Sample / 语义槽） |

`Texture` 只能通过 `TextureSample` 节点变成 `Vec4`，或直连四个语义槽（`rampMap / matcapMap / sdfShadowMap / detailMap`）。**类型不兼容是校验错误，不是运行时转换**——避免生成代码里出现静默截断。

### 3.3 节点库 SSOT（`engine/material/MaterialNodeRegistry.h`）

用 X-macro 表驱动，一份声明同时派生：节点库 UI、默认参数、端口签名、GLSL 模板、中文词条、自检清单、成本权重。

```cpp
#define VENN_MATERIAL_NODES(X)                                                    \
  X(ConstFloat,  "Constant",   {},                    {{"out", MGType::Float}},  "mg_const_float.glsl",  1) \
  X(ConstColor,  "Color",      {},                    {{"out", MGType::Vec4}},   "mg_const_color.glsl",  1) \
  X(TextureSample,"Texture",   {{"uv",Vec2,opt},{"tex",Texture}}, {{"rgba",Vec4},{"r",Float}}, "mg_tex.glsl", 4) \
  X(Add,         "Add",        {{"a",Vec3},{"b",Vec3}},{{"out",Vec3}},          "mg_add.glsl",          2) \
  X(Mul,         "Multiply",   {{"a",Vec3},{"b",Vec3}},{{"out",Vec3}},          "mg_mul.glsl",          2) \
  X(Lerp,        "Lerp",       {{"a",Vec3},{"b",Vec3},{"t",Float}},{{"out",Vec3}}, "mg_lerp.glsl",      3) \
  X(Fresnel,     "Fresnel",    {{"n",Vec3},{"v",Vec3},{"p",Float}},{{"out",Float}},"mg_fresnel.glsl",  8) \
  X(Noise,       "Noise",      {{"uv",Vec2},{"scale",Float}},{{"out",Float}},    "mg_noise.glsl",       12) \
  X(Output,      "Output",     {{...slots...}},       {},                       "",                       0)
```

每个节点带 `cost`（ALU 权重），`validateGraph()` 累加后与 `MYVK_MATERIAL_GRAPH_COST_MAX` 比较，超预算直接拒绝保存并给出可读性报告。这比事后掉帧好。

### 3.4 输出槽 → 现有参数的一一映射

| 图输出槽 | 落点 | 备注 |
| --- | --- | --- |
| `baseColor` | `Material::baseColorFactor` + `gMat.tex0.x` | 已存在 |
| `metallic` / `roughness` / `ao` | `Material::Params` 标量 + `gMat.tex0.z` ORM | 已存在 |
| `normal` | `normalMap` + `normalScale` | 已存在 |
| `emissive` | `emissiveMap` + `emissive` | 已存在 |
| `alpha` / `alphaCutoff` | `PushConstants::skin.w`、`alphaMode` | 状态位，不走图 |
| `height` | `heightMap` + `heightScale`（POM，`VENN_PARALLAX`） | 已存在 |
| `ramp` / `matcap` / `sdfShadow` / `detail` | `gMat.tex1.w / tex2.xyz` + `params/params2` | 四个语义槽，**已在 `pbr.frag` 实算**（`toonRampTint` L578-610、matcap L2000-2007、`faceSdfMask` L634-653、detail L1588-1591） |
| `eye` / `aniso` | `spare / spare2` | 已存在 |

> **重要事实校正**：`docs/anime_gap_audit.md` 与 `tools/verify_material_page.py` 仍描述「96 B / 单通道 ramp / SDF 只是通道打通」，但**源码已是 112 B、3 通道 ramp、SDF/眼睛/各向异性全部实算**。本方案以 `Bindless.h` 与 `pbr.frag` 为准。另一个坑：这四个语义槽只在 `#if VENN_BINDLESS` 分支存在，非 bindless 时 `toonRampTint()` 返回 `vec3(1.0)`——**图编辑器必须要求 bindless 开启**，或在 UI 上给出明确警告。

### 3.5 规范化、校验、指纹

```
validateGraph(g)                 // 结构错误（清单见 §3.1）
  → canonicalize(g)              // 节点按 id 排序、边按 (from,to) 排序、
                                 //   剥离 pos/comment/collapsed/meta、浮点按 6 位量化
  → graphDigest(g) = fnv1a_64(canonicalJson)
  → GraphKey = hash(graphDigest, generatorVersion, backendId, GLSL_TARGET)
```

**`GraphKey` 不含视觉字段**：拖节点位置、改注释、折叠节点都**不触发重编译**，这是编辑手感的第二个关键点。`generatorVersion` 变化时全部图失效并重新烘焙（避免生成器升级后旧的 .spv 混用）。

### 3.6 序列化（`.mg.json`）

```json
{
  "version": 1,
  "id": "mg.brick_wall",
  "generator": 1,
  "nodes":  [{"id":1,"type":"TextureSample","params":{"tex":"textures/brick_albedo.png","uv":"vUV"},"pos":[120,80]}],
  "edges":  [{"from":[1,0],"to":[7,0]}],
  "outputs":[{"slot":"baseColor","from":[7,0]}],
  "meta":   {"author":"","tags":[]}
}
```

- 独立资产放 `assets/materials/graphs/`；同步 `CMakeLists.txt:1051` 的 `VENN_ALWAYS_ASSET_DIRS`（现有 `assets/materials` 在 L1082）。
- `canvasToJson/FromJson` 只借鉴形状，**字段口径完全新写**（`AnimGraphCanvas` 的 `pose` 语义不适用）。
- 版本迁移表 `migrateGraph(json, fromVersion) → json`，与 `SceneDocument.h:50 kSceneFormatVersion=2` 的做法一致；**必须补上当前仓库缺失的 `kMaterialDocVersion`**（`Material.h:426/472` 只有注释提及，实际 .vmat 是字面量 `"version":1`，无迁移表）。

---

## 4 · L3 · 代码生成

### 4.1 优化器（决定走快回路还是慢回路）

| Pass | 作用 |
| --- | --- |
| `bindOutputs()` | 把 `outputs[]` 绑到 `Material::Params` 白名单槽，检查类型 |
| `dce()` | 从输出槽反向可达性标记，删掉未连到输出的节点 |
| `constantFold()` | 全常量子树直接求值成 `MGValue` |
| `cse()` | 相同 (type, params, inputs) 子树合并，生成一次局部变量 |
| `textureBind()` | Texture 节点 → `GpuMaterialPage` 的贴图槽下标；超 11 个报错 |
| `packParams()` | 剩余常量打包进页表尾段（§5.3），返回 payload 布局描述 |
| `classify()` | **全部可折叠 → `FoldToParams`；否则 → `EmitGLSL`** |

`FoldToParams` 时图编辑器**等价于一个可视化参数面板**：写回 `Material::Params`，走现有 `captureParams/diffParams/mergeParams`（`Material.h:477-607`）与稀疏覆盖位，**零 shader 变更、零重编译**。P1 阶段所有图都走这条路，这就是渐进落地的安全网。

### 4.2 生成 GLSL 片段，而不是整份 shader

`pbr.frag` 目前只在 L111 `#include "common.glsl"`（glslc 已支持 `#include`），`main()` 在 L1517，`gMat` 在 L1520 取值、L1528 之后开始材质采样。方案：

1. 新增 `assets/shaders/material_graph.glsl`（**构建期生成的稳定 stub**，提交进仓库的是一个空实现，保证 GLSL 依赖图与热重载名单不缺文件）。
2. `pbr.frag` 在 `main()` 的材质取值后、采样前插入唯一 hook：
   ```glsl
   #include "material_graph.glsl"      // 顶部，与 common.glsl 并列
   ...
   #if VENN_MATERIAL_GRAPH
       vennMaterialGraphEval(gMat, vUV, vNormal, vWorldPos, /* inout */ matParams);
   #endif
   ```
   `matParams` 是一个局部 `struct`，字段与 `Material::Params` 输出槽一一对应；hook 只改这个 struct，后续 BRDF 代码一行不动。
3. 生成器按 `GraphKey` 输出 `build/bin/shaders/material_graph.g<key16>.glsl`：拓扑排序后的节点局部变量 + 节点模板实例化 + 输出槽赋值。每段前插 `#line <n> "<nodeType>:<nodeId>"`，编译错误可反查到节点。
4. **合法化规则（硬性）**：生成代码只能读 `gMat` / `push` / 已有 `set0`/`set1` 资源与 `vUV/vNormal/vWorldPos` 等 varying，**禁止声明任何新的 `layout(set=, binding=)`**——因为 `VariantPipelines` 共用一份 `VkPipelineLayout`（`VariantPipelines.h:17-23`）。生成器在发射前静态扫描模板，出现 `layout(` 直接报编译前错误。

### 4.3 参数打包：只追加，不改前 112 B

`GpuMaterialPage` 前 32 B 被 `verify_material_page.py` 的逐像素恒等判据钉死，前 112 B 被 `static_assert` 与 `pbr.frag` 的 std430 布局锁住。方案是**向后追加**，保持前 112 B 逐字节不变：

```cpp
struct GpuMaterialPage {
    /* ...现有 112 B，一个字节都不动... */
    glm::vec4 spare2{0};                 // 96
    // ---- 112 B 起：材质图 payload（新增）----
    glm::uvec4 graphMeta{0};             // 112 x=GraphKey 低 32 / y=高 32 / z=flags / w=instCount
    glm::vec4  graphParams[8]{0};        // 128..255：32 个 float 常量 + 指令/纹理下标
};
static_assert(sizeof(GpuMaterialPage) == 256);
static_assert(offsetof(GpuMaterialPage, graphMeta) == 112);
```

- 112 B → 256 B × 4096 页 × 2 帧 ≈ 3.2 MB（注释里现有账是 1.4 MB），可接受。
- **兼容性**：老资产/非 bindless 路径只读前 112 B，逐字节不变 ⇒ `verify_material_page.py` 的恒等类判据继续 PASS，不需要改判据。
- `graphParams` 同时承载「图字节码」：若未来要支持任意节点而不爆炸 spv，可在这 32 个 float 里放指令序列，由 `material_graph.glsl` 里的通用求值器解释（见 §4.4 轨道 B）。

### 4.4 双轨：生成式 vs 解释式

| | 轨道 A · 生成式（默认） | 轨道 B · 解释式（P3 可选） |
| --- | --- | --- |
| 产物 | 每 `GraphKey` 一份 GLSL 片段 → `.spv` | **一份** `VENN_GRAPH_INTERP` spv，指令数据在 `graphParams` |
| 性能 | 最优，常量被编译器折叠 | 循环 + switch，ALU 略高 |
| 变体数 | 60 mask × 用到的图（稀疏，见 §5.2） | 60 mask，与图数量无关 |
| 适用 | 发布、稳定图 | 编辑期试错、临时图、超出成本预算的图 |
| 切换 | 由 `classify()` 与 DDC 命中情况自动选，UI 显示当前轨道 | |

轨道 B 是「变体爆炸」的保险丝：当某个项目里图数量超过阈值（建议 64），编辑器自动把新图标记为解释式，并在发布时由 `AssetC --bake-material-graphs` 把高频图提升为生成式。**这与 `docs/render_roadmap.md:565` 的 R2-4（远期变体对策）不冲突**，反而是它的前置观测手段。

---

## 5 · L4 · 编译 / 变体管线

### 5.1 `GraphKey` 是与 `KeywordMask` 正交的轴

**绝对不要把图编进 `ShaderKeyword`**：8 位已满，`ShaderKeywords.h:134-141` 的 `static_assert`、`CMakeLists.txt:620-635` 的 `SHADER_KEYWORDS`、`pbr.frag` 的 `#if` 三处必须逐位对齐，加一位就要重排 60 份白名单。

正确做法是在 `VariantPipelines` 层扩一维：

```cpp
// engine/render/VariantPipelines.h
struct PipelineKey {
    KeywordMask kw;      // uint8，语义完全不变
    uint64_t    graph;   // 0 = 参数化基线（现有行为）
    bool operator<(const PipelineKey&) const;
};
const rhi::Pipeline& get(KeywordMask kw, uint64_t graph = 0);  // 保留旧签名重载，零迁移
```

- `m_pipelines` 的键从 `KeywordMask` 改成 `PipelineKey`；`applyKeywordState()` / `m_keyMask` / `m_spvMask` / `m_stateMask` 逻辑**原样保留**。
- 文件名规则扩成 `pbr.g<key16>.k<mask>.frag.spv`；`graph==0` 时仍是 `pbr.k<mask>.frag.spv`（`ShaderKeywords.cpp:52-67 variantShaderFile()` 增加可选 graph 参数，默认值保持旧行为）。
- `m_base.sharedLayout` 不变 ⇒ 生成代码不得新增 binding（§4.2 已强制）。

### 5.2 稀疏编译：不编「60 × N」

现在的主族是 `pbr 24 + skin 24 + toon 12 = 60` 份（`CMakeLists.txt:606`），bindless 族再 ×2。若每张图全编就是 120 × N。方案：

1. **收集实际 mask**：保存图时扫描场景中所有引用该图的材质，`keywordsOf(mat)`（`ShaderKeywords.cpp:81-120`）求并集，再并入 `GROUP_alpha`（`CMakeLists.txt:661`）的互斥取值与 `ShadingModel` 全集，得到 `requiredMasks`（典型 3~8 个）。
2. **编辑器内编译**：调用 `glslc`（路径解析复用 `CMakeLists.txt:549-562` 的 `GLSLC` 查找逻辑，或新增 `engine/material/MaterialCompiler.cpp` 持有一个 `GLSLC` 路径配置），加与构建期**完全相同**的 `-D` 集合 + `-DVENN_MATERIAL_GRAPH=1 -I build/bin/shaders`，输出到 `build/bin/shaders/`。
3. **DDC 缓存**：`assets/materials/ddc/<key16>/<mask>.spv` 与 `<key16>/manifest.json`（记录 generatorVersion、glslc 版本、源 digest）。命中就复制，不重编。
4. **回退链**：`get(kw, graph)` 找不到对应 spv → 记一条 `MAT-GRAPH-FALLBACK key= mask=` 日志 → 用 `graph=0` 的基线 spv + `FoldToParams` 的参数值。**永不黑屏、永不崩溃**。
5. **发布烘焙**：`AssetC --bake-material-graphs --all` 遍历全部 `.mg.json` × 全部 `requiredMasks`，产出完整 spv 集写入打包目录；CI/`VennShadersCopy` 不动（构建期仍只编白名单变体）。这条把「运行态没有 glslc」的问题彻底关掉。

### 5.3 热重载与管线缓存的联动

- `engine/render/ShaderHotReload.cpp` 只轮询 `.spv` 的 mtime（`watch()` L23-33 / `poll()` L35-47），因此生成产物落盘后**无需改热重载代码**；但 `Renderer::watchShaderFiles()`（`Renderer.cpp:5403-5459`）目前遍历 `0..kKeywordAll` 注册主族与 bindless 族，需要为新图族补一个「按 DDC manifest 动态注册」的入口 `watchGraphVariants(key, masks)`。
- `Renderer::pollShaderReload()`（L5468-5516）是 `waitIdle + createPipelines()` 全量重建（约每 15 帧检查一次），`VariantPipelines::init()` 的 `clear()` 会惰性重建。编辑期可接受；若频繁保存造成卡顿，P3 再改成只 `clear()` 受影响的 `PipelineKey` 条目。
- `engine/rhi/PipelineCache.*` 的磁盘持久化与 `notePipelineCreated()` 自动生效；`PipelineCacheStore::get()` 的 header 校验 vendor/device/`pipelineCacheUUID` 保证跨机器不误用。
- **生成代码不得改 `ShaderKeywords.h` 的位序**，因此 `check_regression_map.py` 的 `GLOBAL_GLOBS`（`ShaderKeywords.*` 是横切文件）不会被触发 ⇒ 新增材质图不会莫名其妙导致 196 例全量。这是选择正交轴的最大工程收益。

### 5.4 编译诊断

`MaterialCompiler` 捕获 glslc stderr，解析 `file:line: error`，用生成时的 `#line` 映射反查节点 id，产出结构化 `CompileDiagnostic{nodeId, severity, message, line}`。UI 错误面板点击 → `MAT-GRAPH-GOTO node=<id>` → 画布聚焦并高亮。同时提供 `Copy generated GLSL` 便于人工排查。

---

## 6 · L5 · 资产与运行时绑定

### 6.1 `.vmat` v2

现有 `SceneSerializer.cpp:377-504 materialToJson()` 有四分支 `kind`（`instance/vmat/model/procedural`），`resolveMaterial()` 在 L506-845 读盘并递归解析。`procedural` 分支字段清单在 L432-503。方案：

```json
{
  "version": 2,
  "kind": "procedural",
  "name": "Brick Wall",
  "...": "既有参数字段全部保留（作为 A/B 基线与回退值）",
  "graph": {
    "ref": "assets/materials/graphs/brick_wall.mg.json",
    "digest": "9f3a...",
    "mode": "auto",
    "requiredMasks": [0, 2, 8]
  }
}
```

- **老 `"version":1` 原样读**：`resolveMaterial()` 加 `if (doc.value("version",1) >= 2 && doc.contains("graph"))` 分支，缺省路径逐位不变 ⇒ 12 个根 `.vmat` + `library/` 2 个，共 **14 个**零迁移（P0 落地时实测修正，本文初稿误写 13）。
- 新增 `kMaterialDocVersion = 2` 与 `migrateMaterialDoc()`，补上仓库目前缺失的材质版本号单点。
- `graph.mode`：`auto`（默认，DDC 命中走生成式）/ `fold`（强制快回路）/ `interp`（解释式）/ `off`（A/B 基线）。
- **参数字段不能删**：它们是图编译失败、DDC 未命中、shipping 未烘焙时的回退值，也是 `A/B` 对比的参照。

### 6.2 资产链路同步清单

| 环节 | 改动 |
| --- | --- |
| `engine/assets/MaterialLibrary.h/.cpp` | `MaterialLibraryEntry`（L32-54）加 `graphPath` / `graphDigest`；`parseVmat()` 读 v2 字段；索引仍只读，不碰 GPU |
| `editor/ContentBrowser.cpp` | `.vmat` 过滤（L110-112）扩 `.mg.json`；双击派发给 `AssetEditorHost`；右键加 `Bake Graph` / `Show in Graph Editor` |
| `editor/MaterialLibraryPanel.cpp` | 卡片显示「有图」徽标；`applyToSelection()`(L151) 走 `structuralEdit`，同时带 graph 引用 |
| `engine/assets/Vmeta.h/.cpp` | **不动**。`materials` 仍是 glTF 名 → 材质 id 映射，图是材质内部实现细节 |
| `assetio/Reimport.h/.cpp` | 目前只是规划层（`dryRun=true`，不真重烤）。新增 `graph` 变更时 `ReimportPlan.rebuild` 要包含「依赖该图的材质」，但保持规划层语义，不在 P0~P2 接实际重烤 |
| `engine/scene/SceneSerializer.cpp` | `materialToJson()` 对 `VMAT`/`Instance`/`Model` 继续只写「引用 + overrides」（L386-430），**图引用属于材质资产本体，不写进场景**，避免场景膨胀；`overridesToJson/FromJson`（L183-349）保持不变 |
| `CMakeLists.txt:1051 VENN_ALWAYS_ASSET_DIRS` | 加 `assets/materials/graphs`、`assets/materials/ddc`（ddc 只在编辑器构建拷贝，shipping 排除） |
| `assetc/main.cpp` | 新增 `--bake-material-graphs`、`--material-graph-info`（与既有 `--info` 打材质 L269-274 并列） |
| `engine/assets/AssetBudget.*` / `AssetManager::collectGarbage()` | 图产物按 `GraphKey` `retain/release`；DDC 条目可被 GC，但磁盘 manifest 保留（可重建） |
| `engine/assets/AsyncLoader.*` | **不碰**。它只读盘、主线程交付（L11-15 明确不碰 VkDevice），GPU 上传仍走主线程同步路径 |
| shipping | `VENN_SHIPPING` 下不编 `editor/MaterialGraph*`（CMake 已有剔除 `VennEditor` 的先例，L996-1001）；运行时只读烘焙产物，不带 glslc |

### 6.3 运行时绑定链（一次 draw 的完整路径）

```
Editor Ctrl+S
  → MaterialGraph::save(.mg.json)
  → canonicalize + GraphKey
  → classify(): FoldToParams ? 写回 Material::Params : EmitGLSL
  → MaterialCompiler 稀疏编译 requiredMasks → build/bin/shaders/pbr.g<k>.k<m>.frag.spv
  → DDC manifest 落盘；watchGraphVariants() 注册热重载监听
  → 遍历引用该图的材质，标脏
  → BindlessTextures::materialPage() (Bindless.cpp:197-294)
       写 tex0/tex1/tex2 + params/params2/spare/spare2 + graphMeta/graphParams
  → Renderer::buildDrawLists() 计算 it.keywords = effectiveKeywords(*mat) (L3817)
       + it.graphKey = mat.graphKey()
  → bindForwardVariant(kw, graphKey) → m_forwardPipelines.get(kw, graphKey)
  → drawMesh() push 页号进 push.emissive.w (Renderer.cpp:5971)
  → pbr.frag: gMat = pages[uint(push.emissive.w+0.5)] (L1520)
       → #if VENN_MATERIAL_GRAPH: vennMaterialGraphEval(gMat, ...)
       → 写 matParams → 既有 BRDF / IBL / toon / eye 逻辑一行不改
  → 像素
```

**回退**：任一环节缺产物 → `graphKey=0` + 基线参数 → 画面退化为现有参数化材质，并在 UI/日志标注。这条链保证「图编辑器坏了，游戏照样能跑」。

---

## 7 · 端到端时序（用户视角）

| 步 | 用户做什么 | 系统发生什么 | 反馈 |
| --- | --- | --- | --- |
| 1 | 双击 `crate.vmat` | `AssetEditorHost` 开标签；`resolveMaterial()` 读 v1 → `graphFromParams()` 自动生成一张等价图（1:1 映射，纯展示） | 画布出现 `Constant → Output` 的链 |
| 2 | 拖入 `TextureSample`，连到 `baseColor` | `MaterialGraphEditCommand` 入栈；`validateGraph()` 通过 | 连线高亮，预览球即时更新（快回路） |
| 3 | 再拖 `Noise` + `Lerp` 做污渍混合 | `classify()` 判定不可折叠 → 标脏，显示「需要编译」 | 右栏出现 `Compile` 按钮与预计成本 |
| 4 | 按 `F5` | 优化 → 生成 GLSL（带 `#line`）→ glslc 编 `requiredMasks` → .spv 落盘 → DDC | `MAT-GRAPH-COMPILE key=... ok=1 ms=...` |
| 5 | — | `ShaderHotReload::poll()` 命中 → `createPipelines()` → 变体族惰性重建 | 预览球与场景视口同步刷新 |
| 6 | 按 `B` 对比 | `graphKey=0`，走基线 spv + 原 `Material::Params` | `MAT-GRAPH-AB diff=12.4%` |
| 7 | `Ctrl+S` | `.mg.json` 落盘；`.vmat` 升 v2 写 `graph.ref/digest/masks`；场景 JSON 不变 | 标签 `*` 消失，`MAT-GRAPH-SAVE` 日志 |
| 8 | 点 `Apply to Selection` | `structuralEdit()` → 材质实例覆盖位 + `SceneDeltaCommand` | 选中物体立刻换材质，可 Ctrl+Z |
| 9 | 打包前 | `AssetC --bake-material-graphs --all` | 完整 spv 集 + payload 进包，运行态零编译 |

---

## 8 · 分期落地路线

> 每期都遵守仓库的**五件套准入**（`docs/render_roadmap.md:1431-1440`）：实现 → `FeatureRegistry` 登记 → UI 面 → 序列化 → `verify_*.py` + `DEFAULT` + `TRIGGERS`，由 `tools/check_feature_surface.py` 把关。GUI 验收脚本一律串行。

### P0 · 只读可视化 + IR 骨架（规模 M，零渲染风险）

**做什么**：`MaterialGraph.h/.cpp`、`MaterialNodeRegistry.h`、`.mg.json` 读写 + 版本迁移、`graphFromParams()`（参数化材质 → 等价图，只读）、`MaterialGraphPanel` 只读画布（`GraphCanvas` 抽取的第一版）、`AssetEditorHost` 标签外壳、ContentBrowser 双击入口。

**不做什么**：不改任何 shader、不改 `GpuMaterialPage`、不编译、不允许编辑。

**验收**：`tools/verify_material_graph_p0.py`
- A：纯 CPU 自检 `MGRAPH-SUMMARY pass=N fail=0`（校验/规范化/digest/往返/迁移），并入既有 `WATER`/`ANIM` 那样的自检聚合方式，**不新增 P2 模块**（`verify_engine_p2.py` B/⑤ 硬断言 `--selftest=p2` 恰好 10 行 `^[A-Z0-9]+-TOTAL`，新增输出行只能叫 `MGRAPH-SUMMARY`，且 `failures += ...` 不能 `++modules`）。
- B：**14 个**现有 `.vmat`（根目录 12 + `library/` 2）全部能生成等价图且 `params → graph → params` 逐位还原。
- C：`graphDigest` 对位置/注释变化不变，对节点/边/常量变化必变。
- D：GUI 锚点 `MG-CANVAS` / `MG-NODE` / `MG-PORT`，用 `launcher_kit.wait_rect`，不写死坐标。

### P1 · 可编辑 + 快回路（规模 M，仍是零 shader 风险）

**做什么**：节点增删连线、框选/复制/自动排布/注释框、`MaterialGraphEditCommand` 撤销、`Material::Params` 写回、预览球、A/B 对比、i18n + 字体图集、命令面板与 4 条 Agent 命令、`MYVK_MATERIAL_GRAPH` 特性开关登记。

> **P1 落地校正（2026-11-24，本文初稿 4 处与实装不符，已按仓库真实约束收窄）**：
> 1. **预览球不是离屏 RT**：`Renderer::m_previewTarget` 是全局单例且与 `CharacterWindow` 互抢，MDI 开启时 `recordOffscreenTarget()` 整体跳过。实装改为**纯 CPU 双圆 A/B 色块**（`ImGui` draw list 画 `baseColor` 圆 + metallic/roughness 调制高光环），P2 再谈真材质球。
> 2. **不动 `FeatureRegistry.cpp`**：它属于 `GLOBAL_GLOBS`，一改触发全量 196 例。`MYVK_MATERIAL_GRAPH` 实装走「面板 `Enable editing` 开关 + `check_feature_surface.py` 裸 env 白名单」，刻意不登记进特性注册表；§9 第 4 行同理只做白名单登记。
> 3. **专项不进 196 例 DEFAULT**：沿用 P0 与 `verify_cutscene_wizard`/`verify_grass_gpu`/`verify_water_flood` 纪律，`verify_material_graph_p0/p1/p2` 只在 `TRIGGERS` 登记影响面，不递增 `DEFAULT`、`check_component_schema.py:184` 的 196 基线不动；§9 第 3 行「196 基线 +3」不适用。
> 4. **`.vmat` 格式保持 v1**：写回以原文档为基准、只覆盖 13 槽，保留 `type/version/id/library` 及所有未知 key；`.vmat` v2 的 `graph` 引用是 P2 的事，P1 不新增 `.mg.json`。

**关键约束**：此期 `classify()` 恒返回 `FoldToParams`，即**所有图最终都退化成参数**，P0/P1 不产生任何 `.spv`。这样 E24 的「参数化够用」结论仍然成立，而编辑体验已经完整。P1 节点库只开放 `ConstScalar/Vec3/Color/String/Bool` 五个可折叠常量节点，`Add/Mul/Lerp/Fresnel/Noise/TextureSample/VertexOffset` 标 `(P2)`/`(P4)` 且禁止添加。

**验收**：`verify_material_graph_p1.py` 扩 A~E（实装 `MGRAPHP1-TOTAL pass=57 fail=0`）；Undo/Redo 逐位还原、连续拖动合并、digest 不变时不重算；`verify_i18n_coverage.py` / `check_font_coverage.py` / `check_feature_surface.py` 全绿。

### P2 · 代码生成 + 稀疏编译（规模 L，本方案的真正分水岭）

**做什么**：优化器全套、`material_graph.glsl` hook、`GpuMaterialPage` 追加到 256 B（前 112 B 不动）、`MaterialCompiler` + DDC、`PipelineKey(kw, graph)` 扩维、`watchGraphVariants()`、编译诊断与 `#line` 跳转、`.vmat` v2、`AssetC --bake-material-graphs`。

**验收**：`verify_material_graph_p2.py`
- A：生成代码静态扫描无 `layout(`、无新增 set/binding。
- B：`GpuMaterialPage` 前 112 B 逐字节不变（`verify_material_page.py` 恒等类判据继续 PASS，**不改判据**）。
- C：真场景日志 `MAT-GRAPH-COMPILE` / `MAT-GRAPH-FALLBACK` / `MAT-GRAPH-AB`，零 Vulkan validation error。
- D：像素证据——生成式 vs 基线有可测差异，解释式 vs 生成式逐像素一致（容差内），A/B 切回原图逐像素还原。
- E：DDC 命中不重编；`generatorVersion` 变化使全部图失效并重建。

> **P2 落地校正（2026-11-24 · HEAD `783c249` · 基于任务 #530 的真实契约勘察）**
>
> 本文 §4~§6 是**设计时按理想架构写的规格**，逐条回查源码后发现 **20 处虚构符号 / 过时行号 / 错误归因**。P2 是「真正的分水岭」，在动第一行代码前先把可执行边界钉死。以下编号即实现时的整改清单；原文不删，以本校正为准。
>
> **A 类 · 符号在仓库中不存在（按虚构 API 写会直接编译失败）**
>
> | # | 原文位置 | 虚构/错误描述 | 仓库真实契约 |
> | --- | --- | --- | --- |
> | A1 | §4.1 | `classify()`、六个 Pass（`bindOutputs/dce/constantFold/cse/textureBind/packParams`） | 实装只有 `classifyGraph(const MaterialGraph&)`（`engine/material/MaterialGraphEdit.cpp:74-79`），**恒返回 `MGCompilePath::FoldToParams`**，六个优化 Pass 全仓不存在、需从零实现。**复核修正（#537）**：`EmitGLSL` 枚举值**已存在**（`MaterialGraphEdit.h:47`，注释「P2 才启用」；`MaterialGraphEdit.cpp:71` 有 `compilePathName()` 转换），只是当前 `classifyGraph()` 从不返回它 —— P2 要做的是「让分派真正用上它」，不是新建枚举 |
> | A2 | §4.2 L311 | 局部 `struct matParams`，hook 只改它，后续 BRDF 一行不动 | **`matParams` 全仓不存在**。`pbr.frag` 的材质取值分散在 `push.baseColorFactor/pbr/emissive`、`texture(albedoMap, ...)` 与 `#if VENN_BINDLESS` 下的 `gMat.*`；没有单一可 hook 的 struct |
> | A3 | §5.1 L359 | `struct PipelineKey { kw, graph }` 已在 `VariantPipelines.h` | **不存在**。当前是 `std::unordered_map<KeywordMask, std::unique_ptr<rhi::Pipeline>> m_pipelines` + `const rhi::Pipeline& get(KeywordMask)`。改键必须同步 `createdList()` 与 `Renderer::watchShaderFiles()` |
> | A4 | §5.3/§5.4 | `watchGraphVariants()`、`MaterialCompiler`、`CompileDiagnostic` | 三者全仓不存在，均需从零实现 |
> | A5 | §6.1 | `kMaterialDocVersion`、`migrateMaterialDoc()`、`graphKey()`、`resolveMaterial()` 读 `version` | 四者全仓不存在；`SceneSerializer::resolveMaterial()` **完全不读 `.vmat` 的 `version` 字段**，v2 分支要从零接线 |
> | A6 | §5.2/§6.2 | `AssetC --bake-material-graphs` / `--material-graph-info` | 全仓不存在；`assetc/main.cpp` 既有 `--info` 打材质（L269-274）可作挂点 |
> | A7 | §5.1 L368 | `variantShaderFile()` 增加可选 graph 参数 | 函数确实在 `ShaderKeywords.cpp:52-67`，但签名只有 `(baseName, KeywordMask)`，产出 `pbr.k<mask>.frag.spv`，**没有 graph 维度** |
>
> **B 类 · 路径、行号、变体族数量错**
>
> | # | 原文位置 | 错误 | 真实值 |
> | --- | --- | --- | --- |
> | B1 | §4.2 L300 | `main()` L1517、`gMat` L1520 取值 | `main()` **L1516**，首次材质采样 **L1573**；`gMat` **只在 `#if VENN_BINDLESS` 分支声明**，非 bindless 编译单元没有 `gMat` |
> | B2 | §4.2 L308 | hook 直接以 `gMat` 为参数 | 必须整体包进 `#if VENN_BINDLESS`；新增宏 `VENN_MATERIAL_GRAPH` 必须 `#ifndef / #define 0` **默认关闭** |
> | B3 | §4.2 L312、§5.2 L376 | 生成片段落 `build/bin/shaders/` + `-I build/bin/shaders` | **不成立**。构建期 glslc 只带 `-I${SHADER_SRC_DIR}`（即 `assets/shaders`），`SHADER_INCLUDES` 的 `GLOB assets/shaders/*.glsl` 只进 `DEPENDS`、不单独编译。生成片段必须落 **`assets/shaders/`** 才会被 include 找到 |
> | B4 | §5.2 L373 | 主族是 `pbr 24 + skin 24 + toon 12 = 60`（把三个着色模型当成三个文件族） | **复核确认（#537）**：`CMakeLists.txt:665` 确有 `set(SHADING_MODELS pbr skin toon)`，但 `SHADER_MODELS_pbr.frag` 把三者合进**同一份 `pbr.frag`**，靠 `-DVENN_SHADING_SKIN/TOON` 区分，`collect_variants()` 只产出 `pbr.k<mask>.frag.spv` 一族。实产 `pbr.k*.spv` **60** 份 + `pbr.bindless.k*.spv` **60** 份 = 120 份（`build/bin/shaders/` 实测 `pbr*.spv` 共 123 个，另 3 个是其它命名）。所以偏差在「三个文件族」的归类，不在 60 这个数字 |
> | B5 | §4.3/§6.3 | 引用 `Bindless.cpp:294`、`pbr.frag:1520` 等行号 | **复核修正（#537）**：§0 L26 的「112 B，7×16 B」**本来就是对的** —— `engine/render/Bindless.h:130-139` 的 `static_assert(sizeof(GpuMaterialPage) == 112, "...（7 × 16B）")` 与 7 个 `offsetof` 断言逐位钉死了这个布局，不构成偏差。本行原写「是 96 B /『7×16 B』」属**校正稿自身的过度断言，已撤回**；真正待核对的只有 §6.3 引用的 `Bindless.cpp:197-294` 行号区间 |
>
> **C 类 · 判据归因错（最危险，会误导验收口径）**
>
> | # | 原文位置 | 错误 | 校正 |
> | --- | --- | --- | --- |
> | C1 | §0 L26、§4.3 L317、§8 P2-B | 「前 32 B 被 `tools/verify_material_page.py` 的逐像素恒等判据钉死为逐字节兼容」「前 112 B 逐字节不变 ⇒ 恒等类判据继续 PASS，不改判据」 | **`verify_material_page.py` 是端到端截图/像素判据，不是字节布局判据**，它不读 `GpuMaterialPage` 的内存字节，两者无因果关系。零渲染变化应改用「hook 默认关闭 + 全部既有 `.spv` 哈希逐位不变」证明。**阶段 A 定稿（2026-11-24）**：基线已归档为 `docs/evidence/p2_spv_baseline.json`（**185 个 `.spv`**）；唯一权威摘要口径为「按文件名升序，对每项拼 `key=hash\n` 后取 SHA-256，截前 16 位十六进制」，canonical `digest-of-digests=30eb3d10eeb6126d`。旧值 `29ed5020b4ad361`、`VALONLY/INSERTORDER=eabe18a5a9ef1c77` 因排序或分隔符口径不同**作废，仅留作历史**，后续验收一律以「185 条逐项比对」+ 本 canonical 值为准。**P4 更新（2026-11-25）**：材质图 VM 接入 `pbr.frag` 后 60 份 `pbr.bindless.k*.frag.spv` 重编，基线已按同一口径重生成一次，canonical 更新为 `9167685ef81c1749`；Unit-1 的 `30eb3d10eeb6126d` 与 P4 首轮的 `8de142d012b7035c` 均降为历史值，验收脚本 C4 以新值为准 |
> | C2 | §4.3 L327 | 「向后追加即可，`static_assert(sizeof == 256)`」 | 112→256 B 必须**四处同步**：C++ `GpuMaterialPage`、GLSL 侧 `pages[]` 的 std430 布局、页表 buffer size、`Bindless.h:130` 的 static_assert。漏一处即 GPU 读错偏移 |
>
> **D 类 · 工程纪律约束（原文未写或写反，P0/P1 已用血泪验证）**
>
> | # | 约束 | 说明 |
> | --- | --- | --- |
> | D1 | §5.3 L386「不改 `ShaderKeywords.h` ⇒ 不会触发 196 例全量」**只对一半** | `assets/shaders/pbr.frag` 与 `common.glsl` 本身就在 `GLOBAL_GLOBS`，`check_regression_map.py:120-121` 的 fixture `run("pbr.frag（横切）→ 全量", ..., want=None)` 已钉死「横切文件 → 全量」。**只要动 hook 就必然被 `impact_analysis()` 判全量**。合规替代：`--explain` 干跑 + 定点单跑 + 专项 + CTest 8/8 + 五项静态闸门 + runner self-test 38/0；**`--all` 196 例必须单独授权** |
> | D2 | 自检输出格式 | `--selftest=p2` 必须**恰好 10 行** `^[A-Z0-9]+-TOTAL`、`P2-TOTAL fail=0 modules=9`、`EDITOR-SELFTEST-TOTAL suites=20`（`CMakeLists.txt:1366` 与多份脚本钉死）。P2 新增纯 CPU 自检只能输出 **`MGRAPH-P2-SUMMARY`**（`*-SUMMARY`），在 `editor/EngineP2SelfTest.cpp` 里 `failures += ...` 但**不 `++modules`、不新增 selftest suite**。专项脚本自己的 `MGRAPHP2-TOTAL` 是 Python 侧收尾行，不参与 10 行计数 |
> | D3 | 特性开关 | 沿用 P1 结论，**不动 `engine/render/FeatureRegistry.*`**（GLOBAL_GLOBS）；走 `check_feature_surface.py` D 组裸 env 白名单 + 面板开关 |
> | D4 | 专项登记 | `verify_material_graph_p2.py` **只在 `TRIGGERS` 登记影响面**，不进 196 例 `DEFAULT`，`check_component_schema.py:184` 的 196 基线不动 |
> | D5 | CMake 可完全避开 | `VennEngine`/`VennEditor`/`VennAssetC` 三个 target 都是 `GLOB_RECURSE ... CONFIGURE_DEPENDS`，新增 `engine/material/*.cpp`、`editor/*.cpp`、`assetc/*.cpp` **自动纳入，无需改 CMake**。但 §6.2 L430 要给 `VENN_ALWAYS_ASSET_DIRS` 加目录就得改 CMake（横切），单独评估 |
> | D6 | P1 被钉死的断言必须同步放开 | P2 支持运算节点要改 `MaterialGraphEdit.cpp` 三处：`addNode()` 的 `isFoldableNodeType` 门禁、`connect()` 的硬阻塞（只允许 `e.toNode == Output` 且源类型 == `slotNodeType(slot)`）、`classifyGraph()` 恒返回。同时 P1 自检里两条明写「P2 时要改」的断言（`testClassifyAndFold` 塞 `"Add"` 后仍断言 `FoldToParams`、`check(addNode(g,"Add",...) == 0, "P2 op nodes are refused in P1")`）与 `verify_material_graph_p1.py` B3 判据都要同步更新，否则 `MGRAPH-P1-SUMMARY pass=49` / `MGRAPHP1-TOTAL pass=57` 会红 |
> | D7 | 不可用的资源位 | `PushConstants` **128 B 已满**（`RenderTypes.h`），`graphKey` **不能进 push 常量**；所有变体共用一份 `VkPipelineLayout`，生成代码不得新增 `layout(set=, binding=)`（§4.2 的静态扫描规则仍有效） |
> | D8 | 工具链与热重载 | `glslc` 在 `/e/code/vulkan/core/Bin/glslc`（`VULKAN_SDK=E:\code\vulkan\core`）；`ShaderHotReload` **只监听 `.spv`、不监听源码**；`pollShaderReload()` 是 `waitIdle + createPipelines()` 全量重建 |
>
> **校正后的可执行边界：拆成两个独立交付单元**
>
> | | **Unit-1 · 零渲染风险离线侧（推荐先交）** | **Unit-2 · 运行时绑定侧（需单独授权）** |
> | --- | --- | --- |
> | 范围 | L3 优化器 + GLSL 片段生成 + 常量折叠/CSE/DCE + DDC + 离线编译诊断；`classifyGraph()` 分派、`addNode/connect` 门禁放开；新增 `MGRAPH-P2-SUMMARY` 自检；`verify_material_graph_p2.py` | `pbr.frag` hook（默认 0）、`GpuMaterialPage` 112→256 B 四处同步、`PipelineKey{kw,graph}` + `createdList()` + `watchShaderFiles()`、`.vmat` v2 + `resolveMaterial()` 读 version、AssetC 烘焙、CMake 资产目录 |
> | **明确不碰** | `pbr.frag`、`common.glsl`、`GpuMaterialPage`、`Bindless.*`、`VariantPipelines.*`、`ShaderKeywords.*`、`CMakeLists.txt`、`FeatureRegistry.*` | — |
> | 验收证据 | 全目标构建 `BUILD_RC=0`、CTest 8/8、五项静态闸门、P0/P1 零回归、新自检与专项、**185 个 `.spv` 哈希与基线逐位一致（0 变化）** | 上述全部 + 像素 A/B 证据 + 零 validation error；因改 `pbr.frag` 触发横切，需 `--all` 196 例授权或明确接受定点证据替代 |
> | 可独立提交 | 是 | 否（依赖 Unit-1） |
>
> **动代码前必须拍板的四个决策**（#537 复核补入 ⓪，它最早发生）：
>
> - **⓪ 是否允许 P2 改动 P1 已钉死的判据/自检断言**（**最先拍板，Unit-1 阶段就会撞上**）。D6 指出放开运算节点会让 `MaterialGraphEdit.cpp:369-385` 两条自检（`classify is always FoldToParams in P1` / `classify still FoldToParams even for non-foldable input`）与 `verify_material_graph_p1.py` B3 判据转红，于是「同步改判据」看起来是唯一解。但这与仓库既有纪律「**不改既有 `verify_*.py` 判据/阈值、`DEFAULT` 恒 196**」直接冲突，也不是纯粹的脚本 bug 修正（P1 判据是刻意钉死 P1 契约的）。可选路径：(a) **推荐** —— P1 的既有判据与自检断言一字不改，把 P2 的运算节点能力做成 `MYVK_MATERIAL_GRAPH_P2=1` opt-in；默认路径仍只开放 5 个可折叠常量节点，P1 的门禁/断言/专项全部继续 PASS，P2 新行为由 `verify_material_graph_p2.py` 单独覆盖；(b) 明确授权修改 P1 自检与 B3 判据，并把 `MGRAPH-P1-SUMMARY pass=49` / `MGRAPHP1-TOTAL pass=57` 这两个已发布数字同步改口径（会动 P0/P1 交付文档与日志的历史结论）。**不选 (b) 就不要动 P1 任何既有判据。**
> - ① `--all` 196 例是否授权（Unit-2 改 `pbr.frag` 后按纪律不能擅自跑；不授权则用 `--explain` 干跑 + 定点单跑 + 专项 + CTest + 五项静态闸门 + runner self-test 作为证据）。
> - ② `GpuMaterialPage` 是否扩容到 256 B（二进制布局变更，影响全部 bindless 材质，需 C++/GLSL/buffer size/static_assert 四处同步）。
> - ③ P2 是一次性交 Unit-1+Unit-2，还是分两个提交单元（**推荐后者**，Unit-1 可独立验证、独立提交、独立回滚）。

> **阶段 B 决策记录（2026-11-24 · 用户「按推荐的执行顺序完成」授权）**
>
> | 决策 | 拍板结果 | 落地边界 |
> | --- | --- | --- |
> | **⓪** | **(a) opt-in，不改 P1 判据** | P2 运算节点仅由 `MYVK_MATERIAL_GRAPH_P2=1` 开启；`addNode()/connect()` 的 P1 默认门禁与 `MaterialGraphEdit.cpp:369-385` 两条自检、`verify_material_graph_p1.py` B3 判据**一字不改**。P2 新增独立 `addNodeP2()/connectP2()` 与 `classifyGraph()` 分派，默认仍只开放 5 个可折叠常量节点。 |
> | **①** | **不授权 `--all` 196** | 用 `--explain` 干跑、定点单跑、专项、CTest 8/8、五项静态闸门、runner self-test 与 185 个 `.spv` 哈希零变化作为证据；Unit-2 改 `pbr.frag` 前不碰全量。 |
> | **②** | **`GpuMaterialPage` 不扩容** | 本轮完全不碰 `Bindless.*` / `GpuMaterialPage` 112 B 布局；256 B 留到 Unit-2 单独评估并四处同步。 |
> | **③** | **拆两个提交单元** | 只交 **Unit-1（零渲染风险离线侧）**，可独立构建/验证/提交/回滚；**D（全量回归授权门）与 E（Unit-2 运行时绑定）一律不动**。 |
>
> 以上四项的推荐选项即本轮执行契约；C 阶段任何实现若需要改 P1 既有判据、扩容页表、动 `pbr.frag` 或跑 `--all`，都视为越界，必须先回到本表重新拍板。

### P3 · 发布与变体治理（规模 M）

**做什么**：解释式轨道、图数量阈值自动降级、`--bake` 全量烘焙 + shipping 剔除、`variantSwitches` 与 `variantCount` 统计进 `RenderStats`/GPU 时间轴、图成本面板、按 `PipelineKey` 粒度的增量 `clear()`。此期才正式回应 `docs/render_roadmap.md:565` 的 R2-4 观测需求。

### P4 · 明确列为边界（本方案不做）

- 子图 / 材质函数库 / 跨图继承（`parent` 字段预留但 P0~P3 不实现）
- 顶点位移节点（需要 `water.vert` 式的独立顶点方案与新的 hook）
- 多层材质混合（会把 `GpuMaterialPage` 变成不定长 + 二级索引，直接违背「固定语义槽」的设计取舍，见 `Bindless.h:90-93` 注释）
- 声明式 RenderGraph 可视化（E27，仍被未做的 R7-1 阻塞，与本方案解耦）
- 任意用户手写 GLSL 节点（安全与可移植性，先只开放 registry 白名单节点）

> **P4 实作更新（2026-11-25）**：用户授权「完成未实现部分并加以完善」后，本节的边界被部分突破——
> Node Group 以**编译期递归内联**落地（不是运行时子图调用）、Script 以**受限表达式 → VM 指令**
> 落地（仍不是 OSL 运行时编译器）、材质图以 `set0/binding28` 的指令流 SSBO 接入像素，
> 页表只从 112 B 追加到 128 B，未做多层材质混合、未开放任意手写 GLSL、未做顶点位移。
> 交付事实与验证见 `docs/material_editor_p4_2026-11-25.md`；本节保留为原方案的历史边界。

---

## 9 · 落地时必须同步的闸门与清单

| 动作 | 必须同步 |
| --- | --- |
| 新增 `engine/material/*`、`editor/MaterialGraph*`、`editor/AssetEditorHost.*`、`editor/GraphCanvas.*` | `tools/run_regression.py` `TRIGGERS`(L1667) 加 `verify_material_graph_p0/p1/p2` → 新文件路径；`check_regression_map.py` fixtures 补条目，否则 A/C 组红 |
| 新增 `engine/render/*` 文件（如 `MaterialCompiler` 放在 render 下） | `RENDER_MODULES`(L1602) 或 `GLOBAL_GLOBS`(L1542) 登记，否则 F 组报漏登记；**建议放 `engine/material/` 避开横切** |
| 新增 3 个 `verify_*.py` | `TRIGGERS` 登记独有新文件（**P1 落地校正**：专项不进 `DEFAULT`，196 基线不动、不做「+3」；收尾行仍须打 `OK_RE` 认得的「结果: PASS」）。横切文件重复登记会破坏 `check_regression_map` 的「期望 affected 集合精确相等」 |
| 新增 `MYVK_MATERIAL_GRAPH*` | `check_feature_surface.py` 裸 env 白名单（D 组）+ 面板 `Enable editing` 开关。**P1 落地校正**：刻意不动 `engine/render/FeatureRegistry.*`——它在 `GLOBAL_GLOBS`，登记会触发全量 196 例 |
| 新增中文词条 | `engine/i18n/ZhTable.cpp` → `tools/gen_sdf_atlas.py` 重生成 `assets/ui/fonts/noto_sc_sdf.{png,json}` → **同步 `build/bin/assets/ui/fonts/`** → `check_font_coverage.py` / `verify_i18n_coverage.py` |
| 改 `assets/shaders/pbr.frag` / `common.glsl` | ⚠ 二者在 `GLOBAL_GLOBS`，**一改触发全量 196 例**。hook 应一次性加好、默认 `#if` 关闭，避免多次全量 |
| 新增 `assets/shaders/material_graph.glsl` | `CMakeLists.txt:565-584` 的 `SHADER_GLSL_SOURCES`/`SHADER_INCLUDES` 是 `CONFIGURE_DEPENDS GLOB`，**自动纳入，无需改 CMake**；但要注册进 `Renderer::watchShaderFiles()` 的依赖 |
| 新增 `.mg.json` / DDC 目录 | `CMakeLists.txt:1051 VENN_ALWAYS_ASSET_DIRS` |
| 纯 CPU 自检 | `CMakeLists.txt:1351-1382 VENN_CTEST_CASES`（现 8 条）；CI(`.github/workflows/ci.yml`) 只跑 CTest，GUI verify 不进 CI |
| 构建 | ⚠ **必须同时构建 `VennEditor` 与 `VennRuntime`**（以及 Launcher / AssetC 若链接了 `VennEngine`）。2026-11-23 的定点复筛已实证：只编 Editor 会让 `Game.exe` 停在旧版，加载新 `.spv` 时报 `spectrumTex` 的 `VUID-VkGraphicsPipelineCreateInfo-layout-07988` |

---

## 10 · 风险登记

| # | 风险 | 缓解 |
| --- | --- | --- |
| R1 | 变体爆炸（60 mask × N 图） | `GraphKey` 正交轴 + 稀疏 `requiredMasks` + DDC + 解释式轨道 + `--bake` 离线烘焙；**不占 8 位关键字** |
| R2 | 共用 `VkPipelineLayout` 无法加资源 | 生成器静态禁止 `layout(`；参数只走页表追加段 |
| R3 | 改 `GpuMaterialPage` 破坏既有逐像素判据 | 只向后追加，前 112 B 逐字节不变；`static_assert` 锁偏移 |
| R4 | 运行态没有 glslc | 编辑器期编译 + DDC + `--bake`；缺产物回退基线 |
| R5 | 热重载全量重建卡顿 | P2 接受；P3 改成按 `PipelineKey` 增量 `clear()` |
| R6 | 图编辑器把老资产搞坏 | `.vmat` v1 原样读；参数字段全部保留作回退；场景只写引用+overrides |
| R7 | `pbr.frag` 是 `GLOBAL_GLOBS` 横切文件 | hook 一次性提交、默认关闭；后续改动集中在生成产物（`.glsl` 不在横切名单） |
| R8 | 二次元语义槽只在 `VENN_BINDLESS` 生效 | UI 在未开 bindless 时显式警告并禁用 ramp/matcap/SDF/detail 输出槽 |
| R9 | 图 JSON 被手改导致 digest 与 DDC 不一致 | `validateGraph()` + `generatorVersion` + manifest 源 digest 三重校验 |
| R10 | 编辑器命令权限与 dry-run 缺失 | 新增 4 条 `EngineCommand` 全部声明 `CmdPermission` / `supportsDryRun` / `stateDigest` |

---

## 11 · 验收契约总表

| 层 | 权威判据 | 现有可复用工具 |
| --- | --- | --- |
| L1 UI | `MG-*` 锚点 rect 可见/可点、Tab 顺序、中英文切换、Undo/Redo 逐位还原 | `launcher_kit.py`、`DebugRects::logRect`、`verify_undo_settings.py`、`verify_i18n_coverage.py` |
| L2 IR | `MGRAPH-SUMMARY`、往返逐位一致、digest 稳定性、迁移表覆盖 v1→v2 | 参考 `AnimGraphCanvas::runAnimGraphCanvasSelfTest()` 的纯 CPU 自检形态 |
| L3 生成 | 生成代码契约（无 `layout(`）、常量折叠 DCE 结果、成本预算 | 新增静态检查 + `check_component_schema.py` 风格 |
| L4 编译 | `MAT-GRAPH-COMPILE/FALLBACK/AB`、零 VUID、DDC 命中率、CTest 9/9 | `verify_shader_variants.py`、`verify_shader_hotreload.py`、`ctest` |
| L5 资产 | `.vmat` v1/v2 双读、场景零膨胀、`--bake` 产物完整、shipping 无 glslc 依赖 | `verify_material_roundtrip.py`、`verify_material_instances.py`、`verify_material_page.py` |

**全局纪律**（沿用仓库既有约定）：不擅自启动 196 例 `--all`；不改 `verify_*.py` 既有判据与阈值；`DEFAULT` 只在登记新用例时递增并同步 `check_component_schema.py:184`；GUI 验收脚本串行；每次重生成字体图集同步 `build/bin/assets/ui/fonts/`；新增自检输出行**不得叫 `*-TOTAL`**（`verify_engine_p2.py` B/⑤ 硬断言 p2 恰好 10 行）。
