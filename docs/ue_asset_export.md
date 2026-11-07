# 把 UE5 的骨架和动画原样搬进引擎

> 2026-11-07 · 用户原话：「我看到你用的还是 mixamo 中的动画，请换成
> `E:\dev\UE-project\UE_Basics\Content\Characters\Mannequins` 中的骨骼还有动画」
>
> 与上一份 [`mannequin_skeleton.md`](mannequin_skeleton.md) 的区别：那一份是
> **"按 UE 的命名和结构造一份"**（骨名对齐、程序化动画直出 UE 骨架）；
> 这一份是**"直接把 UE 的资产搬过来"** —— 89 根真骨、20 段真 clip，
> 数据源就是 `.uasset` 本身，中间不再有"仿"的成分。

产物：`assets/ue/mannequin/SKM_Manny_Simple.glb`（28.7 MB，1 个网格 / 89 骨 /
20 段动画）。演示场景 `assets/scenes/ue_mannequin.json` + 状态机
`assets/animators/mannequin_unarmed.anim.json`。

> **续篇（同日）**：这份资产接进引擎后暴露了两个独立的坑 —— ① 装配时
> 复合旋转被 `glm::eulerAngles`（YXZ）错解，角色**前进时倒着走**；
> ② 「添加人称角色」仍写死旧的 `alicia.vmesh`（仓库里资产落在 `ue/mannequin/`，
> 模板生成的新工程落在 `models/characters/`，写死哪一边都会失效）。
> 两条都记在 [`model_facing_2026-11-07.md`](model_facing_2026-11-07.md)。

---

## 1 · 环境：UE 5.8 能在命令行里跑

```
E:\dev\UE\UE_5.8\Engine\Binaries\Win64\UnrealEditor-Cmd.exe
```

版本从 `%PROGRAMDATA%\Epic\UnrealEngineLauncher\LauncherInstalled.dat` 读出来是
`AppVersion 5.8.4-58902052`。**命令行跑 Python 的关键是显式开插件**：

```bat
UnrealEditor-Cmd.exe <uproject> ^
  -run=pythonscript -script="tools\ue_export\export_gltf.py" ^
  -unattended -nosplash -nullrhi -stdout -nopause ^
  -EnablePlugins=PythonScriptPlugin
```

`PythonScriptPlugin` 的 `EnabledByDefault` 是 `false`，不加 `-EnablePlugins`
就是"命令成功、脚本没跑"。

> ⚠ **Python 的 `print` 不进 stdout。** 日志里只会看到
> `LogPythonScriptCommandlet: Running Python script: ... / executed successfully`，
> 那只能证明脚本被执行了，不能证明它干了什么。所以所有探测脚本都把结果
> **写文件**（`E:/tmp/ue_probe_out.txt`），不看 stdout。

---

## 2 · 资产清单

`Content/Characters/Mannequins` 下 128 个文件，`.uasset` 是 UE **5.6**
（`++UE5+Release-5.6`）编出来的，而 `UE_Basics.uproject` 的 `EngineAssociation`
写的是 `5.8` —— 跨小版本能读，只是第一次打开会重编一次。

能导出的 Unarmed 动画 20 段：

| 组 | clip |
|---|---|
| Idle | `MM_Idle` |
| Walk（8 向） | `MF_Unarmed_Walk_{Fwd,Fwd_Left,Left,Bwd_Left,Bwd,Bwd_Right,Right,Fwd_Right}` |
| Jog（8 向） | `MF_Unarmed_Jog_{同上}` |
| Jump 三段 | `MM_Jump`、`MM_Fall_Loop`、`MM_Land` |

骨架是 **89 根骨**（`SK_Mannequin` 的运行时版本，比文档里常说的 35 根多出
`thigh_twist_*`、`calf_twist_*`、`upperarm_twist_*`、`lowerarm_twist_*`、
完整五指、`ik_foot_*`、`ik_hand_*`、`interaction`、`center_of_mass`）。
**没有 `weapon_l` / `weapon_r`** —— UE 5.3 之后武器挂点改成 socket，不再是骨。

---

## 3 · 路线 A：FBX（动画能导，网格导不出）

`AnimSequenceExporterFBX` + `AssetExportTask` 在 `-nullrhi` 下**可用**，
20 段动画全部导出成功（0.9–2.6 MB/段）。

`SkeletalMeshExporterFBX` **必崩**：

```
Assertion failed: MeshObject  [SkinnedMeshComponent.cpp:4987]
```

`-nullrhi` 下没有渲染资源，所以断言失败；**带图形（去掉 `-nullrhi`）也一样崩**。
这不是我们的参数问题，是这条导出路径在命令行下不可用。

因为 UE 导出的 AnimSequence FBX **没有 skin**，`AssetC` 原来会拒绝它
（`reason=no mesh found in file`）。导入器为此加了一条路径：skin 找不到、
但 `importAnimations` 为真时，从"被动画驱动的节点"反推骨架
（`buildSkeletonFromAnimNodes`），`out.ok` 放宽成"有网格**或**有动画"。
现在 `ASSETC OK ... joints=89 clips=1` / `clip "Unreal Take" 7.57 s tracks=267`。

产物 `assets/ue/mannequin/raw/*.fbx` 只是这条路的验证，最终资产走路线 B。

---

## 4 · 路线 B：glTF（最终采用）

`unreal.GLTFExporter.export_to_gltf` 是纯数据路径，不需要渲染资源。

```python
unreal.GLTFExporter.export_to_gltf(obj, path, opts, [])
```

参数顺序是 `(对象, 路径, Options, selected_actors)`。写错会报：

| 写法 | 报错 |
|---|---|
| `(obj, path, [], opts)` | `Cannot nativize 'list' as 'Options'` |
| `(obj, path, opts)` | `required argument 'selected_actors' (pos 4) not found` |

两条实测出来的能力边界：

* 对 **SkeletalMesh** 导出 → `animations=0`（`export_animation_sequences` 对它无效）
* 对 **AnimSequence** 导出 → 自带**整份预览网格** + 1 段动画（267 通道）
* 对 **Skeleton** 资产导出 → 0 字节

于是流程是：网格单独导一次，20 段动画各导一次（每段 22 MB、99% 是重复网格），
再合并。

### 4.1 `merge_glb.py` 做的三件事

1. 按 accessor 从每个动画 glb 的 BIN 里取出**紧凑字节**，追加到 base 的 BIN，
   新建 `bufferView` / `accessor` 指过去；
2. channel 的 `target.node` **按节点名重映射**（两个文件的节点顺序不保证一致，
   按下标搬会让动画错骨）；
3. 修正节点结构（下面这条，是能不能站直的关键）。

### 4.2 UE 导出的 glb 层级是"反的"

```
node0  MannyMesh (mesh=0, skin=0)      ← 网格节点在根，还带着 skin
 └── root                              ← 骨骼根是它的**子**节点
      └── pelvis …
```

Y-up→Z-up 被烘进了 `pelvis` 的局部旋转
（`rot=[0.0224,-0.0224,-0.7068,-0.7068]`、`trans=[0,0.959,0.0228]`）。
而 Blender 导出的 `animate_girl_rigged.glb` 是 `Armature`（`+90°X`）当根、
骨骼在其下。

直接加载这份 glb 的症状是**角色平躺在地上**。原因在 `MeshLoader::parseSkeleton`：

```cpp
J.externalChain = worldOf(parent);          // 骨架外祖先链的**世界**矩阵
sk->invMeshNode = glm::inverse(meshNodeWorld);
```

根骨的父链（`externalChain`）里没有 Y-up→Z-up 那一转，而 `invBind` 是按
导出时的约定写的 —— 两者不一致，静止姿态就歪。

`merge_glb.py` 的末尾把结构改成标准形状：原网格节点就地变成 `Armature`
（`+90°X`），`MannyMesh` 挪成它的**兄弟子节点**：

```python
nodes.append({"name": "MannyMesh", "mesh": src["mesh"], "skin": src.get("skin", 0)})
src.pop("mesh", None); src.pop("skin", None)
src["name"] = "Armature"
src["rotation"] = [0.7071067811865476, 0.0, 0.0, 0.7071067811865476]
src["children"] = [root_idx, new_mesh_idx]
```

> 试过但**不行**的三种改法（都在运行时加载器里做轴修正，全部回滚）：
> ① 乘在根骨 `restLocal` 上 —— 根骨 `restLocal` 会被动画轨道整个覆盖，画面一动不动；
> ② 乘在 `externalChain` 上 —— 倒立；
> ③ 用 `glm::inverse(skeletonToEngine) *` —— 蜷缩成一团。
> 结论：**轴问题属于资产结构，不属于加载器**。加载器那三个矩阵是配套的
> （`subTransform = YupToZup · meshNodeWorld` 与 `invMeshNode = meshNodeWorld⁻¹`），
> 只改其中一个必然自相矛盾。

---

## 5 · 引擎侧的三处修改

| 文件 | 改动 | 触发症状 |
|---|---|---|
| `assetio/FbxImport.cpp` | 纯动画 FBX（无 skin）从"被动画驱动的节点"建骨架 | `ASSETC FAIL ... no mesh found in file` |
| `runtime/RuntimeApp.cpp` | `attachPlayerModel` 按扩展名分派 `loadGLTF` / `loadFBX` | `FBX load failed: ... (Unrecognized file format)` |
| `engine/character/MannequinSkeleton.cpp` | `isMannequinSkeleton` 跳过 `weapon_l` / `weapon_r` | Manny 被误判成"待重定向的第三方角色"，89 骨被塞到 91 骨（`synth=2`） |

第二条是纯缺陷：玩家模型路径写死了 `am.loadFBX`，`.glb` 进去必然报错。

---

## 6 · 一个藏得很深的坑：蒙皮网格的包围盒不能直接用顶点算

角色站直之后，镜头永远对着**膝盖**。日志：

```
GAME-PLAYER model lift=0.281 m (bounds z: -0.281..0.144)
GAME-PLAYER capsule radius=0.150 halfHeight=0.100 totalHeight=0.500 (model=0.425 fit=1)
GAME-PLAYER camera distance=2.50 targetOffset.z=0.18
```

身高被算成 **0.425 m**（真实 1.805 m），于是 `fitBody()` 给出 0.5 m 胶囊、
相机手臂缩到下限 2.5 m、注视点落到 0.18 m。

根因：`Mesh::upload` 的 AABB 是从 `POSITION` 属性直接算的，而**蒙皮网格的
`POSITION` 只是"绑定姿态的原始坐标"** —— 真正的位置要乘 `skinMat`。AABB 的
消费者 `modelWorldBoundsYaw` 又会再乘一次 `sub.transform`
（`= YupToZup · meshNodeWorld`），于是算出来的盒子和画面毫无关系。

修法不猜任何坐标系约定，用**渲染同一条公式**在静止姿态下把顶点过一遍：

```cpp
animation::Pose rest;
rest.setRest(*model->skeleton);
animation::poseToJoints(*model->skeleton, rest, jointMats);   // invMeshNode·world·invBind
// 每个顶点：p' = Σ w · jointMats[j] · p
sp.mesh->setBounds(lo, hi);                                   // Mesh 新增的覆盖接口
```

因为 `pbr.vert` 里就是 `localPos = skinMat * inPos`，而 `localPos` 正是
`sub.transform` 的输入空间 —— 两边逐项对应，外部链怎么转都跟着对。

修完：

```
GAME-PLAYER model lift=0.000 m (bounds z: -0.000..1.805)
GAME-PLAYER facing yaw=90.0 spanX=0.425 spanY=1.109 shouldersAlong=Y ok=1
GAME-PLAYER capsule radius=0.289 halfHeight=0.614 totalHeight=1.805 (model=1.805 fit=1)
GAME-PLAYER camera distance=3.61 targetOffset.z=0.76
```

顺带把 `facing ... ok` 从 0 变成 1 —— 朝向自检本来也在读这个盒子。

---

## 7 · 验收

最省事：双击 `tools\ue_export\play_ue_mannequin.bat`（只做设环境变量 + 切到
`build\bin` + 起 `Game.exe` 三件事）。

> 这个 `.bat` 是 **纯 ASCII** 的，别往里加中文注释：cmd.exe 按控制台代码页
> （这里是 GBK）逐行解析批处理，UTF-8 的中文会把后面的行拆坏，症状是
> `'e.json rem' 不是内部或外部命令` 这种莫名其妙的报错。

手工等价命令：

```bat
cd build\bin
set MYVK_RUNTIME_SCENE=scenes/ue_mannequin.json
set MYVK_RUNTIME_PLAYER_MODEL=ue/mannequin/SKM_Manny_Simple.glb
set MYVK_RUNTIME_CONTROLLER=animators/mannequin_unarmed.anim.json
Game.exe
```

期望日志：

```
glTF: skinned model, 89 joints, 20 clips
MODEL-CLIPS root=3 n=20 first=MM_Idle,MF_Unarmed_Walk_Fwd,...
GAME-PLAYER visual=model ... height=1.805 m (1:1)
ANIM-CTL-LOAD path=animators/mannequin_unarmed.anim.json states=4 params=3 transitions=8
ANIM-CTL-INIT state=Idle clip=MM_Idle
```

单段验证（绕过状态机，直接钉住一段）：

```bat
set MYVK_RUNTIME_PLAYER_CLIP=MF_Unarmed_Walk_Fwd
```

会看到 `ANIM-SKIN ... joints=89`、`ANIM-STRIDE-CURVE clip=MF_Unarmed_Walk_Fwd
nominal=2.760`、`dur=1.5000` 并在 1.5 s 处 `ANIM-WRAP` —— 说明轨道真的在播，
不是静止姿态。

---

## 8 · 复现步骤

```bat
:: ① 网格（23 MB，0 段动画 —— 对 SkeletalMesh 导出 animation 无效）
UnrealEditor-Cmd.exe <uproject> -run=pythonscript ^
  -script="tools\ue_export\export_gltf.py" -unattended -nosplash -nullrhi ^
  -stdout -nopause -EnablePlugins=PythonScriptPlugin

:: ② 20 段动画（每段 ~22 MB，自带整份预览网格）
... -script="tools\ue_export\export_gltf_anims.py" ...

:: ③ 合并 + 修节点结构 → assets/ue/mannequin/SKM_Manny_Simple.glb
py -3.12 tools\ue_export\merge_glb.py
```

中间产物落在 `assets/ue/mannequin/raw/`（**已被 .gitignore 忽略**：20 × 22 MB
≈ 440 MB，其中 99% 是重复网格）。只提交合并后的单文件。

`tools/ue_export/export_mannequin.py` 是路线 A（FBX）的实现，留着是因为
"纯动画 FBX" 那条导入链需要一个生成器来回归。

---

## 9 · 已知限制

0. **引擎自己的出厂配置没换**。`assets/game.json` 里没加 `player` 块 ——
   试过，加完 `verify_player_character` 的 V7/V7b 和 `verify_gameplay` 的
   条目计数（写死 210，实际 243）同时变红，因为这两个用例的期望值绑在
   "出厂是胶囊/旧角色"上。**新建工程**不受影响：模板自带 `player` 块，
   编辑器 Play 也读它（见第 10 节）。
1. **材质是 UE 的默认灰**。glb 里 `materials 2` / `images 0` —— 只导了几何和
   蒙皮，没有导贴图。要出 UE 的皮肤质感需要另外把 `Textures/` 下的
   `T_Manny_*` 一起导出来并接上材质（`Manny.vmat`）。
2. **8 向动画只用了 `_Fwd`**。四态状态机没有方向参数，斜向走位要等二维混合
   空间接进来（日志里的 `ANIM-SPACE2D`）。20 段 clip 都在文件里，接的时候
   不用重新导出。
3. **`MM_Fall_Loop` / `MM_Land` 只在新建工程里接上了**。模板的 `player` 块
   写了 `fallClip` / `landClip`（引擎的空中三态直接用），但演示用的
   `assets/animators/mannequin_unarmed.anim.json` 只有四态，落地缓冲要另加
   "空中/落地"两个状态与 `Grounded` 的下降沿。
4. **28.7 MB 的单文件**。20 段 267 通道的动画全塞在一个 glb 里，加载一次
   约 0.9 s。要瘦可以先裁掉不用的方向、或按需拆成多个 glb。

---

## 10 · 让"新建工程"和"编辑器 Play"都用上它（2026-11-07）

第 1～9 节把资产做出来了，但**新建的游戏里看到的还是旧的**。三处断点，
每一处的症状都一样（"角色是旧的"），原因完全不同：

### 10.1 模板里的模型、`game.json` 里的路径

`templates/` 由 `tools/gen_templates.py` **生成**（不要手改）。第三人称模板
原来带的是 `models/characters/default_character.vmesh`（23 骨、Mixamo 命名）
和一份 `animators/humanoid.anim.json`。改成：

```python
PLAYER_MODEL_REL = "assets/ue/mannequin/SKM_Manny_Simple.glb"
PLAYER_CLIPS = {                      # 必须与 glb 里 animation 名逐字一致
    "clip": "MM_Idle", "idleClip": "MM_Idle",
    "walkClip": "MF_Unarmed_Walk_Fwd", "runClip": "MF_Unarmed_Jog_Fwd",
    "jumpClip": "MM_Jump", "fallClip": "MM_Fall_Loop", "landClip": "MM_Land",
}
```

**模板不带状态机了**。原来的 `humanoid.anim.json` 里 clip 名是
`Idle/Walk/Run/Jump`，对 UE 资产一个都命中不了；而引擎那条"硬编码四态 +
混合空间 + 空中三态"（`Locomotion`）本来就比那份四态机强，且 README 的
《动画怎么动》讲的就是它。所以：清空 `controller`，把六段 clip 名写进
`player` 块。少一个文件，也少一处"模板里的状态机与仓库里的状态机各自漂移"。

三个容易踩的点：

| 坑 | 症状 |
|---|---|
| `player.model` 是**相对 assets 根**（`models/...`），模板落点是**相对工程根**（`assets/models/...`） | 写成后者 → 解析成 `<project>/assets/assets/models/...`，模型加载失败退回胶囊 |
| `createFromTemplate` 是 `copyTree(模板目录)`，**整目录**拷 | 模板里删掉的资产不清 `build/bin/templates/` 就会被拷进每个新工程 |
| CMake 的 `copy_directory` **只增不减** | 同上，而且删了源文件之后目标目录还留着 |

`gen_templates.py` 的 `STALE_TEMPLATE_FILES` 会删源目录里的残留并打印
提醒；`<build>/bin/templates/` 需要手工清一次（构建规则改不动这个语义）。

### 10.2 编辑器 Play 不读 `game.json`

这是用户报"初始化出来的角色骨骼和动画还是旧的"的**直接原因**。编辑器
`bindDefaultCharacter` 里写死了 `kDefaultCharacterAsset = alicia.vmesh`
（141 骨、Mixamo 四段），工程的 `player` 块只有 `Game.exe` 才看。于是同一个
工程：编辑器里是 alicia，出包才是 UE 角色 —— 典型的"编辑器 vs 出包"分歧。

现在 `editor/EditorScene.cpp` 的 `bindDefaultCharacter` 先读工程的
`assets/game.json`（走 `project::GameFile`，别在这里再解析一遍 JSON）：
`player.model` 非空就用它，起始 clip 走 `player.clip` → `player.idleClip`
→ 模型第一段。没有 `player` 块的老工程照旧退回 alicia。

日志证据（`verify_template_play.py` 的 Play 日志）：

```
PLAYER-DEFAULT clipNames=[MM_Idle,MF_Unarmed_Walk_Fwd,...,MM_Land] clipName=[MM_Idle]
PLAYER-DEFAULT bound path=models/characters/SKM_Manny_Simple.glb joints=89 clips=20 height=1.805
EDIT-ANIM state=idle clip=MM_Idle (same) speed=0.00 ground=1
```

### 10.3 缺 clip 名时的语义兜底

编辑器 Play 不读 `player` 块的 clip 名（只认 `LocomotionConfig` 的默认
`Idle/Walk/Run/Jump`），而 UE 的片段叫 `MM_Idle` / `MF_Unarmed_Walk_Fwd` /
`MF_Unarmed_Jog_Fwd` / `MM_Jump`。所以 `updateLocomotion` 里加了一层兜底：
**精确命中优先**（老资产行为完全不变），没命中才按子串找
（`idle` / `walk` / `jog`→`run` / `jump` / `fall` / `land`），还找不到就原样
留着让 `*-ANIM-MISSING` 照旧喊出来。

`cfg` 因此改成**按值传** —— 兜底改的是函数自己那份副本，调用方的配置不被
悄悄改写。只兜**非空**的名字：`fallClip` / `landClip` 的空值语义是"沿用
jumpClip / 不启用落地缓冲"，不能因为模型里恰好有 `*_Fall_*` 就点亮。

### 10.4 顺带修掉的

- `editor/ProjectSettingsPanel.cpp` 的模型下拉原来只扫 `.vmesh`，模板带
  `.glb` 之后面板说"没有模型"——改成 `.vmesh/.glb/.gltf/.fbx`，后缀比较
  不分大小写。
- `tools/gen_templates.py --check` 在 `core.autocrlf=true` 的机器上对**每个**
  文件都报漂移（脚本写 LF、checkout 写 CRLF），已归一化行尾；顺带把仓库里
  手工增补的两节文档（《视角与眼位》《动画怎么动》）搬回生成器 —— 否则
  重跑生成器会把它们抹掉（这次真踩了，靠 `git diff` 才发现）。
- `tools/verify_package.py` 少 `import safe_remove`，跑到一半 `NameError`
  崩掉（D 组全过但整个脚本红）。
