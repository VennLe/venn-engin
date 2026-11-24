# 材质编辑器 P0 交付 · 只读可视化 + IR 骨架

> 范围：`venn` 引擎（`/e/code/cpp/venn-engin`），基线 HEAD `de64583`。
> 依据：`docs/material_editor_design_2026-11-23.md` §9 的 P0 定义。
> 状态：**已实现并通过全部验收**，未改动任何 shader / `GpuMaterialPage` / 变体管线。
> 提交前工作树中含本文件与设计方案；构建产物均为全目标新编（含 `Game.exe`）。

---

## 1. P0 边界（先写清「不做什么」）

方案把材质编辑器拆成五层：**UI 编辑层 / 节点图 IR / 代码生成 / 编译与变体管线 / 资产与运行时绑定**。
P0 只交付前两层的骨架，且**只读**：

| 做 | 不做 |
| --- | --- |
| 纯 CPU 的图 IR（JSON 往返、校验、规范化、指纹、迁移） | 不改任何 `.vert` / `.frag` / `.glsl` |
| 把 14 个现有 `.vmat` 参数「画成」等价图 | 不动 `GpuMaterialPage`（112 B，前 32 B 被逐像素判据钉死） |
| 只读三栏面板 + 公共画布控件 + 标签外壳 | 不生成 GLSL、不编译、不产生 `.spv` |
| ContentBrowser 双击 `.vmat` 打开 | 不允许增删/拖动节点、不连线、无 Undo |
| 纯 CPU 自检 + 端到端验收 + 闸门同步 | 不占 8 位 `ShaderKeyword`、不扩 `VkPipelineLayout`、不碰 push 常量 |

一句话：**图是参数化材质的另一个前端，不是渲染语义的新来源**。所有输出槽都是既有字段的白名单映射。

---

## 2. 交付清单

### 2.1 新增（L2 IR，`engine/material/`）

| 文件 | 行数 | 职责 |
| --- | ---: | --- |
| `MaterialNodeRegistry.h` | 117 | X-macro SSOT：`VENN_MATERIAL_SLOTS`（13 槽）+ `VENN_MATERIAL_NODES`（13 种节点），枚举/标签/端口/成本由宏派生 |
| `MaterialGraph.h` | 193 | 图结构、`MaterialParamsView`、公共 API、P0 硬边界注释 |
| `MaterialGraph.cpp` | 820 | 校验、规范化、FNV-1a 64 指纹、JSON 往返、v0→v1 迁移、`.vmat` ↔ 参数 ↔ 图 |
| `MaterialGraphSelfTest.cpp` | 332 | 6 组纯 CPU 自检，输出 `MGRAPH-SUMMARY`，并逐文件打印 `MGRAPH-VMAT` 证据 |

关键 API：

```cpp
bool          paramsFromVmatJson(const std::string&, MaterialParamsView&);
MaterialGraph graphFromParams(const MaterialParamsView&, const std::string& id);
bool          paramsFromGraph(const MaterialGraph&, MaterialParamsView&);
MGValidation  validateGraph(const MaterialGraph&);
std::string   canonicalJson(const MaterialGraph&);   // 剥离 pos/comment/collapsed/meta
std::string   graphDigestHex(const MaterialGraph&);  // 16 位小写 hex
bool          migrateGraphJson(std::string&, std::uint32_t fromVersion);
int           runMaterialGraphSelfTest();
```

**13 个槽** = `baseColor / metallic / roughness / normalScale / ao / emissive / alphaCutoff / alphaMode / shadingModel / doubleSided / albedo / normal / orm`，一一对应 `.vmat` 已有字段；三个贴图槽是可选路径，缺省空串。
`MGType` 在方案的七种之外补了 `String`：`alphaMode` / `shadingModel` / 贴图路径是状态字段而非数值或纹理资源，没有它做不到 13 槽全量逐位还原。

### 2.2 新增（L1 只读 UI，`editor/`）

| 文件 | 行数 | 职责 |
| --- | ---: | --- |
| `GraphCanvas.h/.cpp` | 78 / 254 | 公共只读画布：ImDrawList 绘制节点框/端口/贝塞尔连线、缩放平移、命中测试、`logRect` 锚点。`readOnly()` 恒 true，不认识材质 IR |
| `MaterialGraphPanel.h/.cpp` | 45 / 241 | 三栏：节点库 / 画布 / 属性；显示节点数、边数、成本、digest、校验结果、13 个输出槽当前值 |
| `AssetEditorHost.h/.cpp` | 32 / 25 | 标签外壳（当前只托管材质图，为 P1 多资产编辑器留插槽） |

稳定锚点：`MG-CANVAS` / `MG-NODE` / `MG-PORT`，另有带下标的 `MG-NODE-<i>` / `MG-PORT-<i>`。
不带后缀的「总锚点」是刻意保留的：`tap.last_rect("MG-NODE")` 是整词匹配，带下标的 tag 命中不了。

### 2.3 修改（接线与闸门）

| 文件 | 改动 |
| --- | --- |
| `editor/EditorApp.cpp/.h` | 面板表新增第 50 条 `matgraph`（Authoring 组）、窗口宿主四段式 `drawAssetEditorHostWindow()`、`MYVK_MATGRAPH_OPEN` 注入口 |
| `editor/EditorContext.h` | `requestMaterialGraph()` / `takeMaterialGraphRequest()` 请求对 |
| `editor/ContentBrowser.cpp` | 双击 `.vmat` → `requestMaterialGraph(rel)` |
| `editor/EngineP2SelfTest.cpp` | `failures += runMaterialGraphSelfTest();`，**刻意不 `++modules`** |
| `engine/i18n/ZhTable.cpp` | 14 条中文词条（含刻意不重复登记已有 `Source`） |
| `tools/run_regression.py` | `TRIGGERS` 登记 `verify_material_graph_p0`（只登独有新文件） |
| `tools/check_feature_surface.py` | `ALLOW_EXACT` 补 `MYVK_MATGRAPH_OPEN` |
| `docs/material_editor_design_2026-11-23.md` | 纠正三处初稿事实错误（见 §4） |

### 2.4 新增验收与文档

- `tools/verify_material_graph_p0.py`（248 行）：A/B/C/D 四组 30 条断言。
- `docs/material_editor_p0_2026-11-23.md`（本文件）。

---

## 3. 端到端链路

```
ContentBrowser 双击 foo.vmat
   → EditorContext::requestMaterialGraph("materials/foo.vmat")
   → EditorApp::drawAssetEditorHostWindow()（① 取请求 ② 托盘 ③ 面板表 ④ 画）
   → AssetEditorHost::openMaterial()
   → MaterialGraphPanel::open()
        ├ readTextFile() 四个候选路径（rel / assets+rel / ../rel / ../assets+rel）
        ├ paramsFromVmatJson()      // .vmat → 13 槽参数视图
        ├ graphFromParams()         // 参数 → 等价图
        ├ validateGraph()           // 槽白名单 / 端口类型 / DAG / 规模上限
        └ rebuildCanvas()           // IR → 中性 GraphCanvasNode/Edge
   → GraphCanvas::draw() 打 MG-CANVAS / MG-NODE / MG-PORT
   → 日志 MATGRAPH-OPEN ... readonly=1
```

GUI 验收的 `MYVK_MATGRAPH_OPEN` **不绕过用户那条链**：注入口与双击都落到同一个 `requestMaterialGraph()`，所以 D 组验的就是真实入口，不是测试专用后门。

---

## 4. 关键设计决策与口径修正

1. **`.vmat` 实测 14 个，不是方案写的 13 个**：根目录 12 + `library/` 2。B 组对磁盘文件集合做精确相等校验，不硬编码旧数字，并单独断言 `len(disk)==14` 防止口径再次漂移。设计方案初稿的「13 个根 + 2 个」和「13 个 .vmat」已就地纠正。
2. **自检输出叫 `MGRAPH-SUMMARY`，不叫 `MGRAPH-TOTAL`**：`verify_engine_p2.py` B/⑤ 硬断言 `--selftest=p2` 恰好 10 行 `^[A-Z0-9]+-TOTAL`；同时 `P2-TOTAL fail=0 modules=9` 与 `EDITOR-SELFTEST-TOTAL suites=20` 也是硬断言。所以新自检并入既有 P2 聚合但**不 `++modules`**、不新增 P2 模块、不新增自检套件。A5/A6/A7/A8 四条专门守住这一点。
3. **专项脚本不进 196 例 `DEFAULT`**：沿用 `verify_cutscene_wizard` / `verify_grass_gpu` / `verify_water_flood` 的既有纪律，只在 `TRIGGERS` 登记影响面。因此 `check_component_schema.py:184` 的 196 基线、`check_regression_map.py` 的 fixtures 表都不用改；C9 反向断言这一点。
4. **IR 放 `engine/material/`，避开 `GLOBAL_GLOBS` 横切**：不触碰 `pbr.frag` / `Renderer.cpp` 这类会触发全量 196 例的横切文件。
5. **`digest` 剥离纯视觉字段**：`pos / comment / collapsed / meta` 不进 FNV-1a 64；节点按 id 排序、边按 `(from,to)` 排序、浮点量化到 6 位。自检同时断言「改位置不改 digest」与「改常量必改 digest」，这是 P2 稀疏编译不误重编的前提。
6. **纯 CPU，无 GPU 依赖**：`engine/material/` 不 include ImGui / Vulkan，可在无窗口自检里直接跑；`MaterialParamsView` 刻意不复用 `assets::Material::Params`（27 字段、含位掩码语义），因为 `.vmat` 只落盘其中一部分，混用会让「逐位还原」失去明确口径。
7. **`GpuMaterialPage` 一字未动**：`kMaxTextureNodes = 11` 只是把既有贴图槽数写成注释常量，供 P2 校验用，未改任何运行时结构。

---

## 5. 闸门同步清单（全部已验证）

| 闸门 | 处理 | 结果 |
| --- | --- | --- |
| CMake GLOB | 新增 `.cpp` 自动纳入，构建日志确认 `GLOB mismatch!` 正确识别 3 个新文件 | PASS |
| CTest | 8 条不变 | 8/8 PASS |
| `--selftest=p2` | 10 行 `-TOTAL`、`modules=9` | PASS |
| `--selftest=all` | `suites=20 pass=20 fail=0` | PASS |
| `check_feature_surface.py` | 50 个特性 UI 面 + 裸 env 白名单 | PASS |
| `check_regression_map.py` | TRIGGERS 影响面精确相等 | PASS |
| `check_component_schema.py` | 29 项、196 基线 | PASS |
| `check_font_coverage.py` | 新增汉字全部已在图集，无需重烤 SDF | `15/0` PASS |
| `verify_i18n_coverage.py` | 14 条新词条全部 `TR()` 包裹、无重复 en 键 | PASS |
| `run_regression.py --self-test` | TRIGGERS 改动后的 runner 自检 | `38/0` PASS |

---

## 6. 验收结果（2026-11-24，全目标新编产物）

| 项目 | 结果 |
| --- | --- |
| `msvc-build.cmd build`（全目标） | `BUILD_RC=0`；`Editor.exe` / `Game.exe` / `AssetC.exe` 均本轮新链接 |
| `verify_material_graph_p0.py` 完整单跑 | **`MGRAPHP0-TOTAL pass=30 fail=0`** |
| ├ A 纯 CPU 自检（8） | `MGRAPH-SUMMARY pass=73 fail=0`；10 行 `-TOTAL` / `modules=9` / `suites=20` 全保持 |
| ├ B 真资产逐位还原（6） | 14 个 `.vmat` 全部 `ok=1`，14 个 digest 互异 |
| ├ C 指纹与静态契约（9） | 连跑两次逐位一致；canonicalize / FNV / 迁移 / P0 边界 / 闸门登记全过 |
| └ D 只读 GUI 锚点（7） | `MG-CANVAS (269,139)-(799,708)`、`MG-NODE (293,163)-(489,221)`、`MG-PORT (484,194)-(494,204)`；无 validation error |
| `verify_engine_p2.py` | `PASS=46 FAIL=0` |
| `verify_p1_ui_arch.py` | `P1-UI-TOTAL pass=34 fail=0` |
| 五项静态闸门 | 全 PASS |
| `git status`（提交前） | 仅本任务相关改动，无基线截图被改写 |

> 未跑 `--all` 全量 196 例：按项目纪律需用户单独授权。本次改动落在 `engine/material/` 与 `editor/` 的独有新文件，`TRIGGERS` 已登记影响面；`verify_engine_p2` / `verify_p1_ui_arch` 两份最可能受「新增面板 / 自检输出」影响的既有专项已串行单跑通过。

---

## 7. 过程中修掉的三个问题

1. **`glm::vec2 → ImVec2` 编译错误**（`GraphCanvas.cpp:80`）：IR 层 `MGNode::pos` 用 `glm::vec2` 保持中性，画布只认 `ImVec2`。在 `layoutOf()` 显式转换，不改 IR 结构。
2. **`MGRAPH-VMAT` 证据行 B 组全漏**：Windows 下 `printf` 经管道输出是 CRLF，B 组正则写死 `$` 未吸收 `\r`，导致 `logged=0` 而 `MGRAPH-VMAT-COUNT n=14` 正常。把 B 组正则改成与 A 组一致的 `\s*$`。**这是验收脚本判据过严，不是引擎 bug**。
3. **D 组自定义 `RECT_RE` 会运行时抛异常**：`re.compile()` 得到的是 `re.Pattern`，不能再做 `%` 字符串格式化。改为直接复用 `verify_flags` 导出的 `F.wait_rect()` → `tap.last_rect()`，它已处理 tag 字符类含数字、坐标逐个捕获、CRLF、取最后一条四个历史坑。

另按上一轮定点复筛的教训，本次**全目标构建**而非只编 `VennEditor`，避免留下陈旧 `Game.exe` + 新 shader 产物导致的 `spectrumTex` / Set 1 Binding 3 VUID 报错。

---

## 8. 已知限制 / P1 移交

- 图是**只读**的：不能增删节点、连线、拖动；`GraphCanvas::readOnly()` 恒 true。
- 图不落盘：`.vmat` 未改格式，场景序列化未改，没有 `.mg.json` 资产文件实际写入。`graphToJson()` 目前只服务自检与后续 P1。
- 节点库里 `Vertex Offset`（Vertex 阶段）标注 `(P4)`：P0 的图求值概念上只覆盖 Fragment 阶段，顶点阶段留给 P4。
- `AssetEditorHost` 目前只托管一张材质图，标签栏/多资产切换是空壳，为 P1 预留。
- P1 按方案走**快回路**：可折叠的图直接写回 `Material::Params`，零 shader 风险；只有含自定义运算的图才进入 L3 代码生成。P0/P1 都不碰 `pbr.frag` 的 hook。
- P2 之前必须先解决 `ShaderKeywords.h` 8 位已用满 + `VariantPipelines` 共用一份 `VkPipelineLayout` 的约束，把 `GraphKey` 做成与 `KeywordMask` 正交的 `PipelineKey{kw, graph}` 轴。

---

## 9. 复现命令

```bash
cd /e/code/cpp/venn-engin
PY=/c/Users/v_lweiili/.workbuddy/binaries/python/envs/default/Scripts/python.exe

# 全目标构建（勿只编 VennEditor）
VENN_VS_DIR="C:\Program Files\Microsoft Visual Studio\2022\Professional" \
  cmd //c "msvc-build.cmd build"

ctest --test-dir build --output-on-failure
"$PY" tools/check_feature_surface.py
"$PY" tools/check_regression_map.py
"$PY" tools/check_component_schema.py
"$PY" tools/check_font_coverage.py
"$PY" tools/verify_i18n_coverage.py
"$PY" tools/run_regression.py --self-test

# GUI 组会抢前台，必须串行单跑，不要与其它 GUI 脚本并发
"$PY" tools/verify_material_graph_p0.py            # 完整 A/B/C/D
"$PY" tools/verify_material_graph_p0.py --skip-gui # 只跑纯 CPU 的 A/B/C
"$PY" tools/verify_engine_p2.py
"$PY" tools/verify_p1_ui_arch.py
```
