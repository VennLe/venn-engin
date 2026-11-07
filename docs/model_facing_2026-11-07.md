# 角色朝向反了 180° + 「添加人称角色」仍是旧骨骼

> 2026-11-07 · 用户两个问题原文：
> 「1. 角色前进时方向是反了的，修改一下
>  2. 当添加人称角色时为什么添加出的二次元角色其骨骼和动画都是原来旧的，
>     不是最新的方案」
>
> 验收：`tools/verify_char_locomotion.py`（23/0）、`tools/verify_character_window.py`
> （默认 + `--no-model` 两路全 PASS）、`GAME-AXIS` 探针
> 实现：`engine/scene/EulerXYZ.h`（新）、`engine/scene/ModelInstance.cpp`、
> `engine/assets/ModelOrientation.cpp`、`editor/EditorScene.{h,cpp}`、
> `editor/CharacterWindow.cpp`

两个问题**不是同一个 bug**，但都属于"两处装配各写一份，然后走岔了"这一类。
分开记。

---

## 1 · 前进时倒着走：欧拉角约定冲突（YXZ vs XYZ）

### 1.1 先量化，别靠眼睛

截图只能看出"角色好像正对镜头"，但第三人称里正对镜头有两种可能：模型反了，
或者相机跑到前面去了。加一个探针把这件事变成数字 ——
`runtime/RuntimeApp.cpp` 里的 `GAME-AXIS`（`MYVK_RUNTIME_PLAYER_DUMP=1` 才打）：

用**渲染同款**的链路（`SkinnedMeshComponent::jointMatrices` + `invBind` + mesh
世界矩阵）把 `foot_l` / `ball_l` 两根骨的**世界位置**算出来，取"脚踝→脚趾"
的水平位移当"脚尖朝向"，再和实体前向、相机方向各取一次点积：

```
GAME-AXIS f=1 toe=(0.131,-0.010) toeDotFwd=+0.997 camDotFwd=-1.000 cam=(-3.45,0.00,1.97)
```

- `toeDotFwd ≈ +1` → 脚尖和前进方向同向，**正确**；`≈ -1` → 倒着走。
- `camDotFwd ≈ -1` → 相机在角色身后 = 正常第三人称。

修之前是 `toeDotFwd=-0.997 camDotFwd=-1.000`：相机没问题，是**模型自己的
"前"反了**。这条判据把"相机错了"和"模型错了"彻底分开，省掉了反复调
`PlayerController::update` 的时间。

### 1.2 根因

`ecs::TransformComponent::localMatrix()` 按 `T · Rx · Ry · Rz · S` 重建，
即 **XYZ** 约定；而 `glm::eulerAngles()` 用的是 **YXZ**（和 Unity 一致）。

单轴旋转下两者同解，所以平时完全看不出来。但 `scene/ModelInstance.cpp` 的
`applySubTransform` 处理的矩阵恰好是复合的：

- UE 导出的 glb 里 mesh 节点自带绕 X **+90°**（Y-up → Z-up）；
- 装配时又预乘一个绕 Z 的朝向补偿（`modelForwardYawDeg` 问骨架问出来的）。

`Rz(90°)·Rx(90°)` 用 YXZ 分解、再按 XYZ 重建，补偿角被挪到了别的轴上 ——
净效果正好是**脸朝后 180°**。

### 1.3 修法

新增 `engine/scene/EulerXYZ.h::eulerXYZFromMatrix()`，按 `R = Rx·Ry·Rz` 展开
（`y = asin(R02)`、`x = atan2(-R12, R22)`、`z = atan2(-R01, R00)`，含万向节锁分支），
`ModelInstance` 改用它。

**规则**：任何"把矩阵写回 `TransformComponent::rotation`"的地方都必须用这一份，
不要用 `glm::eulerAngles`。这已经是第二次踩 —— `physics/ScenePhysics.cpp` 里翻滚的
箱子早就吃过同款亏（也是"算得对、画不对"，只在截图里被发现），当时写了个局部版本
`eulerXYZFromMatrix`；现在提到公共头，两处共用。

### 1.4 同根因的另一半：`restWorldHeads` 在 Y-up 里取水平分量

`assets::modelForwardYawDeg()` 靠"脚踝→脚趾"的位移反解补偿角，它拿
`restWorldHeads()` 的 `(x, y)` 当水平面。**对 glTF 资产这是错的** ——
骨架里只存 `restLocal`，FBX 走 ufbx 已经转成 Z-up，而 glTF 的 `restLocal`
还留在 **Y-up（mesh 空间）**，那里的 `(x, y)` 是"右 / 上"。

渲染链里 `kYupToZup` 和 `invMeshNode` 被约掉了，所以网格画出来是对的，
**只有这份反解数据是错的**。修法是把每个关节位置乘
`sk.skeletonToEngine`（只含旋转+缩放，不含平移，对位置点够用）归一到 Z-up
再取分量。FBX 的 `skeletonToEngine` 是单位阵，行为逐位不变。

> 注：单改这一处**不足以**修好朝向（`GAME-PLAYER forward local` 仍是
> `(0,-1)`）—— 真正生效的是 §1.3。但它是同一根因的另一半：留着不改，
> 换一个资产或换一版导出就可能再翻车。

### 1.5 验证

```
UE 资产 ue/mannequin/SKM_Manny_Simple.glb
  GAME-PLAYER forward local=(0.000,-1.000) rawYaw=90.0 yaw=90.0 derived=1 (declared=90.0)
  GAME-AXIS toeDotFwd=+0.997 camDotFwd=-1.000

老资产 models/characters/alicia.vmesh（回归，不该被改坏）
  GAME-PLAYER forward local=(-0.000,1.000) rawYaw=-90.0 yaw=-90.0 derived=1 (declared=90.0)
  GAME-AXIS toeDotFwd=+0.999 camDotFwd=-1.000
```

alicia 的 `rawYaw=-90` 与改前一致，说明修复只影响"复合旋转"那条路径。
截图 `E:/tmp/dir_fixed.png`：角色背对镜头、影子方向正常。

---

## 2 · 「添加人称角色」拿到的还是旧骨骼

### 2.1 症状与定位

Shift+A ▸ Player ▸ Third-Person Player 建出来的角色，面板显示的还是 alicia
（128 骨 / 4 clip / 1.652 m），而不是 UE Mannequins 的 89 骨 / 20 clip / 1.805 m。

根因是 `editor/EditorScene.h` 里一个写死的常量：

```cpp
inline constexpr const char* kDefaultCharacterAsset = "models/characters/alicia.vmesh";
```

上一轮把 UE 资产做出来了，但**同一份资产在仓库里有两个落点**：

| 上下文 | 落点 | 原因 |
| --- | --- | --- |
| 仓库自带 | `assets/ue/mannequin/SKM_Manny_Simple.glb` | 导出产物的原始落点（见 `ue_asset_export.md`） |
| 模板生成的新工程 | `assets/models/characters/SKM_Manny_Simple.glb` | `gen_templates.py` 会拷贝；工程里不该有 `ue/` 这种导出中间目录 |

写死任何一个字符串，必然有一边失效 —— 之前的症状正是"新建工程里是 UE 角色、
编辑器面板里还是旧的 alicia"。

### 2.2 修法：有序候选表 + 探盘

```cpp
inline constexpr const char* kDefaultCharacterAssets[] = {
    "ue/mannequin/SKM_Manny_Simple.glb",
    "models/characters/SKM_Manny_Simple.glb",
    "models/characters/alicia.vmesh",   // 老工程兜底
};

std::string pickDefaultCharacterPath();   // 返回相对 assets 根；全都没有返回空串
```

两个消费点统一走它：

- `EditorScene::bindDefaultCharacter()` —— 装配进场景；为空时打 WARN 退回胶囊。
- `CharacterWindow::open()` —— "preview-only" 预览（视口里没有角色，面板得自己
  找一具身体）。日志补了 `joints=` / `clips=`，这样"到底装的是哪一具"一眼可查：
  `preview-only default character 'ue/mannequin/SKM_Manny_Simple.glb' joints=89 clips=20`。

### 2.3 顺带修掉的三个门禁坑

这三个都不是业务代码的错，是**用例自己站错了位置**，但会让门禁长期红灯，
最后没人看：

1. **左栏 380 → 450**（`CharacterWindow.cpp`）。380 时页签栏**已经进入滚动状态**：
   `Skeleton` 被挤出视野、`Animation` 显示成 `Anim…`。`CHAR-TAB-Animation` 的矩形
   照常打印，位置却在栏外 —— 点击等于点空白，面板停在 Weights 页，于是
   "点 clip 行 → 点按键槽 → 按 K 绑定"整条链全落空。表现是
   `verify_char_locomotion` 的 C4b/C5/C9 一起红而 C4a 绿（矩形存在，只是点不到）。
   380 的账是"文字自然宽合计 365 + 4 个间隔"，漏算了 ImGui 每页签的左右 padding
   （≈12px）和溢出后才出现的滚动箭头（≈20px）。
2. **`verify_character_window.py::wait_clip_rect` 取"最靠上"的一行**。原来倒序扫取
   最后一条，在 20 段 clip 的 UE 角色上会拿到已滚出视野的 `MM_Land`。
3. **`verify_char_locomotion.py` 的期望值跟默认角色解耦**。C0/C0b/C0c 那组明确
   标成"验**导入链路**"（`.vmesh` + 独立 `.vskel` + 挂点），体检对象仍是 alicia；
   C4b/C5/C9/C5e 改用 `PLAYER_*` 一组常量（`ue/mannequin/SKM_Manny_Simple.glb` /
   89 / 20 / 1.805 / 绑 `MF_Unarmed_Walk_Fwd` 而不是 `MM_Jump` —— 后者在 20 段里
   排第 19，左栏要滚动）。C5e2/C5e3 的语义随之反转：**断言 UE 原始骨架"没有"
   被再重定向**（真跑了会 89→91），**断言不出现** `VMESH-SKEL source=asset`（glb 走
   内嵌骨架）。
4. **`verify_char_preview.py` 的 P3 写死了 `CHAR-CLIP-Walk`**。默认角色换成 UE 后，
   20 段 clip 叫 `MF_Unarmed_Walk_Fwd` 之类，`Walk` 一条都不会打印 → "点 clip"
   根本没点下去 → P3 稳红在 0.000%（**注意别误判成"预览不动了"**：预览本身是
   好的，修完 P3 实测 23.4%）。改成按"名字含 walk"挑、取最靠上一行、排除
   `CHAR-CLIP-KEY-`，日志里带上实际点到的 clip 名。

**教训**：默认角色换名/换资产时，把 `tools/verify_*.py` 里所有写死的资产路径、
clip 名、骨骼数过一遍 —— 它们是踩着旧默认写的，不会自己跟着走。

---

## 3 · 回归结果（本轮实测）

| 用例 | 结果 |
| --- | --- |
| `verify_char_locomotion` | **23 / 0** |
| `verify_character_window`（注入模型） | PASS |
| `verify_character_window --no-model`（走 UE 默认角色） | PASS |
| `verify_char_preview` | **13 / 0**（P3 改按名字挑 clip 后） |
| `verify_player` / `verify_player_feel` / `verify_player_ground` / `verify_player_jump` | PASS（player 首轮鼠标接管偶发，复跑过） |
| `verify_player_character` / `verify_procanim` / `verify_model_scale` | 11/0 · 26/0 · PASS |
| `verify_third_person_camera` / `verify_template_play` / `verify_launcher_create` | PASS |
| `verify_template_scene` / `verify_layout_drag` / `verify_project_settings` | PASS |
| `verify_vmesh` / `verify_prefab` / `verify_sceneio` / `verify_drop_to_floor` | PASS |
| `verify_skin_weights` / `verify_lod` / `check_regression_map` | 7/0 · PASS · PASS |
| `ANIM-TOTAL` / `MQ-TOTAL` | 486/0 · 52/0 |
| `verify_gameplay` | PASS（判据从写死 210 改成 `>=210 且 fail=0`） |

**既有红灯**（本轮用 `git stash` 回到基线重编、逐条复现过，与本次改动无关）：

- `verify_material_drag` —— `albedo: None` / `normal: None`，基线完全一致。
  拖拽本身没触发绑定；与 `verify_asset_drag` 的 `CB-CELL=None` 同源（Content
  面板条目取不到），2026-10-22 就记过这条在本机起不来。
- `verify_package` —— B13 期望列表停在 2026-10-28，而模板 `main.json` 在 11-05
  改成小镇，`terrain/ground/*` 早已是无人引用的样例，闭包正确地把它剔掉了。
  是**期望值过期**，不是打包漏文件。
- `verify_joints`（16 条）/ `verify_character_import`（1 条）。
- `verify_mesh_params` / `verify_primitive_roundtrip` —— 编辑器不再打印
  `MESH-PARAM*` 日志（`现有: []`），疑似 11-05 前后 Inspector 页签过滤改动把
  Mesh 段挪出了默认页签；两个用例都没等到矩形。**与本次改动无交集**
  （没动 InspectorPanel），待单独排查。`primitive_roundtrip` 原本会带着未定义
  变量抛 `UnboundLocalError`，已修成干净判红。

---

## 4 · 还没做的

- 材质仍是 UE 默认灰（`images 0`）—— `SKM_Manny_Simple.glb` 导出时没带贴图。
- 8 向动画只接了 `_Fwd` 一族，侧移/后退还在用前向的 clip。
- `MM_Fall_Loop` / `MM_Land` 还没进状态机（20 段里只用了 idle/walk/jog/jump）。
