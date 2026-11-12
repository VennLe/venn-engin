# 一键角色接入：本地 FBX → UE5 Mannequin 骨架 + 同一套 UE 动画

> 2026-11-10 · 目标：给**任意本地 FBX 人形模型**一条命令完成「绑定新方案骨架
> + 套用与 UE Mannequin 完全相同的 20 段动画」，并支持两种输入形态：
> 自带骨骼与蒙皮权重、以及完全没有骨骼的静态网格。
>
> 验收资产：`E:\dev\UE-project\UE_Basics\Content\anime-girl\source\anime-girl\anime-girl.fbx`
> （299 根源骨 + 54 个 morph target + 13 个材质 + 一把悬浮在头顶的道具伞）。

产物：

| 路径 | 说明 |
| --- | --- |
| `assets/models/characters/anime_girl_rerig.vmesh` / `.vskel` | **剥骨重建**路径，24 骨 / 20 clip，伞已撑好，游戏默认角色 |
| `assets/models/characters/anime_girl_ue.vmesh` / `.vskel` | **原生骨架重定向**路径，312 骨 / 20 clip |
| `assets/ue/mannequin/ue_clips.json` | UE 动画包：20 clip / 5340 轨 / 320400 关键帧 / 89 骨 restPose |
| `assets/textures/characters/anime-girl/` | 11 张贴图（6 张 D + 4 张 N + 1 张脸部 LUT） |
| `tools/ue_export/clips_to_json.py` | 从 `SKM_Manny_Simple.glb` 生成动画包 |

---

## 1 · 两条命令，两种输入形态

所有命令都在仓库根执行，`--asset-root assets` 决定贴图相对路径与默认动画包位置
（`<root>/ue/mannequin/ue_clips.json`）。

### A · 自带骨架 + 蒙皮权重（保留原骨、下标不动）

```bash
./build/bin/AssetC.exe "E:/.../anime-girl.fbx" \
  --ingest-character --asset-root assets \
  -o assets/models/characters/anime_girl_ue.vmesh
```

### B · 先剥掉原骨，再按 UE 新方案标准化重建

```bash
./build/bin/AssetC.exe "E:/.../anime-girl.fbx" \
  --ingest-character --strip-skin --asset-root assets \
  -o assets/models/characters/anime_girl_rerig.vmesh
```

`--strip-skin` 清空骨架/动画/权重，让 `--ingest-character` 判定为静态网格，
走 `autoRigHumanoid` 生成**标准化 UE 骨名**骨架。纯静态 FBX（本来就没有骨）
不加这个参数也会自动走同一条路径。`--ue-clips <path>` 可换动画包。

`--ingest-character` 顺手做三件事：抽独立 `.vskel`、写 `skelRef` 引用、接材质贴图。
这是与 `--autorig` / `--procanim` 单步命令的区别。

---

## 2 · 管线的五个阶段

```
FBX ──ufbx──> SourceModel
              │
    ┌─────────┴─────────┐
    │ joints 非空        │ joints 为空
    ▼                    ▼
 retargetSourceTo      autoRigHumanoid
 Mannequin()           （主质量带量测 → 23 根 UE 骨
 （源骨原地改名，          + 道具重定位 + 稳定道具骨）
  UE 缺骨追加末尾）        │
    └─────────┬─────────┘
              ▼
        adoptUeClips()     世界增量重定向 → 20 段 clip
              ▼
    adoptMaterialTextures() 拷贴图 + 写相对路径
              ▼
    .vmesh + .vskel（skelRef）
```

`AssetC` / `VennAssetIO` 刻意只链 `glm + ufbx + nlohmann_json`，不链 Vulkan/引擎库，
所以骨表、重定向、动画包合并全部下沉到 `assetio/`，engine 侧只做 inline 转发。

---

## 3 · 关键技术决策

### 3.1 骨表唯一化

`assetio/MannequinMap.{h,cpp}` 是 35 根 UE Mannequin 骨的**唯一**定义
（`MannequinBoneDef` / `MannequinOrigin: Copy/Lerp/Follow/AtOrigin`）。
`engine/character/MannequinSkeleton.h` 改为 inline 转发，杜绝两份骨表漂移。
Copy 骨候选名补了 3ds Max Biped 全名（如 `Bip001 L UpperArm`），否则会缺 16 根。

### 3.2 下标不动重定向

对自带骨架的路径：源骨**原地保留并改 UE 名**，UE 缺失骨追加到末尾；
顶点权重下标与源动画轨道下标一个字节不改。为此 `FbxImport.cpp` 改为
遍历**所有 mesh 的所有 skin_deformer** 全局去重收集骨（原来只取第一个 mesh 的
第一个 deformer，导致只导入 16 根面部骨），并用 `per-deformer clusterRemap`
把每个 deformer 内部 cluster 下标映射到全局骨下标；零权重骨按
`attrib_type == UFBX_ELEMENT_BONE` 从场景节点补齐。

### 3.3 世界增量重定向（R 轨道）

UE 包里 R 是「UE 骨架局部轴系下的**绝对**局部旋转」（采样器 `setRest` → 轨道值
覆盖 `Pose.rotation`）。直抄有两个坑：UE 骨架树顶有 Armature 层（绕 X +90°）；
UE 有 89 骨而我们可能只有 23 骨，**跳过的中间骨旋转会丢**，链式 FK 必然分叉
（现场是弯腰前倾、手臂后甩，t=0 位移 0.45~1.6 m）。

搬的是每根骨相对自己 rest 的**世界旋转增量**：

```
D_ue(i,t) = W_ue(i,t) · W_ue_rest(i)^-1          // Y-up 世界系
D_z (i,t) = C · D_ue · C^-1                      // C = 绕 X +90°
W_ours(i,t) = D_z(i,t) · W_rest_ours(i)
r_ours(i,t) = W_ours(parent,t)^-1 · W_ours(i,t)  // 按目标父链反解
```

对任意目标骨架按骨名匹配都成立：UE 有而目标没有的中间骨，其旋转已累积在全链
FK 的 `W_ue` 里；`invBind` 按 rest 世界矩阵算，rest 自身的世界旋转被完全抵消，
所以目标骨架 rest 怎么定义都行。

T 轨道（骨长语义）只保留 `root/pelvis`，按增量缩放：
`t_ours = restLocal.T + C·(t_track − t_rest_ue) × heightScale`，S 全丢。

### 3.4 主质量带量测

`dominantBand()` 沿 Z 和臂展轴建 128-bin 直方图，从峰值向两侧扩展，遇到连续
低密度空隙就截断。原因：anime-girl 的伞悬浮在头顶上方，全 AABB 是 3.412 m，
本体只有 1.626 m；拿 3.412 当身高会让 pelvis 位移 ×1.89，走路第一步就蹿出去
半米，而且静止帧完全看不出异常。量测与 `heightScale` 共用同一个函数。

### 3.5 道具：聚合绑定 → 重定位 → 稳定挂点骨

三步，全部按几何判据，不写死网格名：

1. 子网格 >30% 顶点在主质量带之外 ⇒ 整片当道具，100% 绑到最近的末端骨。
   连通片分析按空间位置量化合并 UV 接缝重复顶点（否则主片被切碎，最大片会
   变成头发）；附件片用「Z 最高 10% 顶点质心」作上端锚点，候选限定躯干竖链，
   避免长发/裙摆跟手或跟脚。
2. 若道具组呈**长柄竖直**形态（Z 跨度 > 0.5×身高，且最低点高于头顶），
   整组平移让握持端落到 `hand_r`。伞柄底从 z=0.090 移到 z=-0.765
   （`hand_r` 在 -0.733），伞面仍在头顶上方。
3. **稳定道具骨 `weapon_r`**：与 `hand_r` 共位、`restLocal=I`、`invBind` 取
   `hand_r` 的、追加在骨表末尾且不参与距离绑定。`hand_r` 在 `MM_Idle` 首帧有
   约 56.5° 世界旋转增量，直接绑会把伞甩成斜举。`adoptUeClips` 识别
   `weapon_*` 且 UE 包无同名骨的「稳定骨」，为它生成抵消父骨旋转的 R 轨道：

   ```
   r(i,t) = W(parent,t)^-1 · W_rest(i)
   ⇒ FK 世界旋转恒等于 rest，平移仍来自父链（跟手）
   ```

   静止帧 `jointMat = W_rest · invBind(hand_r) = I`，绑定一字节不变。

### 3.6 toon 的 `_LightTex` 不是 PBR normal

Unity 风格 `Materials/*.json` 的 `_MainTex` 接 albedo(D)，这个是对的；
但 `_LightTex` 是 toon shader 的复合光照槽：`*_N.png` 蓝通道均值只有 ~120
（标准切线法线平坦区应 ≈255），`Female_Face_Lightmap` 更是绿底橙脸的阴影 LUT。
按 PBR `n = tex*2-1` 解码会把法线压成近水平。现在贴图**照拷不丢**、
原始引用记进 `normalRaw` 备查，但 `normalPath` 留空，让引擎用几何法线着色。
标准 PBR 资产走 glTF `normalTexture` / FBX `_BumpMap`，不受这条规则影响。

### 3.7 动画包生成的 `times` 坑

`clips_to_json.py` 曾把时间轴写成
`[t for t, _ in zip(times, range(0))]` —— `range(0)` 恒空，所有轨道 0 关键帧，
FK 每一帧都等于 rest。现在是 `[round(float(t[0]), 6) for t in times]` 并加
`len(stamps) == len(values)` 断言。重生成后 20 clip / 5340 轨 / 320400 关键帧，
另有 `armature`（+90° 根旋转）与 89 骨 `restPose` 供消费端做坐标桥接。

`runIngest` 里动画包路径**只算一次**并同时传给 `runAutoRig` 与 `adoptUeClips`；
曾经 AutoRig 拿空串读不到 restPose 回落 fallback，而动画合并读到真 UE R 轨道，
两套坐标系导致 FK 第 0 帧把腿甩出 1.6 m。

---

## 4 · anime-girl 验收结果

### 剥骨重建路径（游戏默认角色）

```
ASSETC AUTORIG ok=1 height=1.626 fullH=3.412 armSpan=0.944 armAxis=0
                fwdSign=-1 joints=24 verts=124083 measured=105598
                props=3 rigged=124083 maxInf=4 maxErr=2.38e-07
ASSETC INGEST  ok=1 action=autorig srcJoints=0 joints=24
                pkgClips=20 adopted=20 skipped=0 tracks=480 dropped=3540
                mats=12 texCopied=11 height=1.639 ueHeight=1.805 scale=0.908
ASSETC SKEL    joints=24 sockets=3 digest=eb9e7ac3c41d2181
```

- `weapon_r` 吃掉 3 个伞子网格共 18174 顶点；`tracks=480` = 20 clip ×
  (23 根有 UE 名的骨 + 1 根稳定道具骨)。
- 离线 FK（`tools/_probe_fk.py`）验证 `MM_Idle` / `MF_Unarmed_Walk_Fwd` /
  `MF_Unarmed_Jog_Fwd` 各 4 个时刻：`weapon_r` 世界旋转漂移 ≤0.47°、
  与 `hand_r` 距离恒为 0.0000、`jointMat` 旋转 ≈0° ⇒ 伞只跟手平移、不旋转。
- 渲染：伞面水平撑开、伞柄竖直；角色贴图有红发/粉/青/黄/白机械甲等完整颜色；
  `PLAYER-DEFAULT bound ... lift=1.706 boundsZ=-1.706..0.852 -> bottom=0.0000`
  ⇒ 脚底精确贴地，胶囊 `0.409/0.870` 按人体高度而非含伞全高计算。
- 11 张贴图在仓库与 `build/bin/assets` 各 11/11；13 个材质中 12 个接了
  albedo（`MAT_HairShadow_UI` 本来就是纯色阴影材质，无贴图）。

### 原生骨架重定向路径

```
ASSETC INGEST ok=1 action=retarget srcJoints=299 joints=312
               copied=22 synth=13 aux=277 missing=0
               pkgClips=20 adopted=20 tracks=740 mats=12 texCopied=11
               height=1.626 ueHeight=1.805 scale=0.901
ASSETC SKEL   joints=312 sockets=3 digest=f7e20d4de0fbcacd
```

用当前代码重烤后，15 个子网格全部渲染、贴图正常、20 段 clip 可播，
`verify_character_window.py --model .../anime_girl_ue.vmesh` PASS。
早期担心的「带 morph 的 10 个子网格不渲染」在重烤后**未复现**
（当时那份产物生成于 `times` 全空、R 直抄的旧代码）。

### 回归

| 脚本 | 结果 |
| --- | --- |
| `verify_character_window.py --model .../anime_girl_rerig.vmesh` | PASS |
| `verify_character_window.py --model .../anime_girl_ue.vmesh` | PASS |
| `verify_char_locomotion.py` | PASS 23/23 |

`verify_char_locomotion.py` 的 C5e/C5e2/C5e3 原先写死「默认角色是 UE glb、
89 骨、不重定向、不用 `.vskel`」。现在改为按 `PLAYER_CHAR_REL` 的资产形态
（`.vmesh` vs `.glb`）自适应：`.vmesh` **应当**经 UE 骨表重定向（missing=0）
且**应当**走独立 `.vskel`；`.glb` 两者都不该发生。默认角色换回去时不用再改断言。

---

## 5 · 作为游戏初始化角色

`assets/game.json`（与 `build/bin/assets/game.json` 同步）：

```json
"player": {
  "model": "models/characters/anime_girl_rerig.vmesh",
  "idleClip": "MM_Idle",
  "walkClip": "MF_Unarmed_Walk_Fwd",
  "runClip": "MF_Unarmed_Jog_Fwd"
}
```

运行时日志确认 `PLAYER-DEFAULT bound path=models/characters/anime_girl_rerig.vmesh
meshes=15 skinned=1 joints=36 clips=20`，`MANNEQUIN retarget ok=1 bones=36 ue=35
copy=22 synth=12 aux=1 missing=0`，`VMESH-SKEL source=asset ref=.../anime_girl_rerig.vskel
bones=24 sockets=3`。编辑器 Play 里 W → `MF_Unarmed_Walk_Fwd`、松开 → `MM_Idle`，
视口像素差异 1.12%（静止实测 ≤0.05%），状态机闭环正常。

---

## 6 · 已知边界

- **retarget 路径不搬几何**：保留源骨架与原权重，所以道具保持在 FBX 里的原始
  位置（anime-girl 的伞仍悬浮头顶）。要「撑好伞」用剥骨重建路径。
  给源骨架路径也做道具重定位需要同步改写源权重与源动画轨道，尚未实现。
- **toon 着色风格**：引擎是 Cook-Torrance PBR，没有 matcap / toon ramp /
  轮廓线，二次元贴图会显得偏亮偏"玻璃"。贴图数据完整、UV 未改、morph 保留，
  这是着色模型差异，不是贴图丢失。
- **8 向动画只接了 `_Fwd`**、`MM_Fall_Loop` / `MM_Land` 未进状态机、
  UE 角色材质默认灰等，属于上一阶段遗留，不在本轮范围内。
- **稳定骨命名约定**：`adoptUeClips` 只把 UE 包里没有同名骨、且名字以
  `weapon_` 开头的骨当稳定道具骨；换名字需要同步改这里。

### 6.1 P1 / P2 之后的状态（2026-11-12 复核）

上面四条写的是一键接入管线交付时的边界，P1 之后按实际实现重新记账
（判据与实测见 `docs/animation_p1_implementation_2026-11-10.md` §5）。
**P2（工业能力 + 调试，commit `f3287d6`）没有改动这四条**：P2 的 IK 只改
姿势不搬顶点，`game.json` 与 `AssetC` 命令行也一行没动，因此下表在 P2 之后
仍然成立（对账见 `docs/animation_p2_implementation_2026-11-12.md` §6）：

| 原边界 | 现状 |
|---|---|
| 8 向只接 `_Fwd` | **能力已补齐**：`assets/graphs/BS_Locomotion2D.animgraph.json` 摆了 Idle + Walk/Jog × 8 向共 17 个可编辑样本，`AnimatorSystem` 每帧从角色控制器灌 `Speed` / `Direction`。但 `game.json` 默认玩家仍走老九段 + `_Fwd`，要启用需在场景里写 `graphPath`。 |
| `weapon_` 前缀硬编码 | **运行时路径已数据驱动**：`RetargetSource` 读 `BoneMap::propBones`，改 `ue_manny.bonemap.json` 即生效；离线 `adoptUeClips` 仍是前缀判断（`assetio` 不能反向依赖 `engine/animation`）。 |
| retarget 路径不搬几何 | **仍未关闭**：`BoneMap::attachments` 只是声明 + JSON 往返，没有消费方；伞要撑好仍用剥骨重建路径。P2 未处理，顺延 P3。 |
| `weapon_` 稳定骨前缀 | 同上，运行时已解除、离线仍在。 |

`MM_Fall_Loop` / `MM_Land` 未进 HSM、toon 着色差异两条不变。

---

## 7 · 从零复现

```bash
cd /e/code/cpp/venn-engin
ninja -C build VennAssetC

# 1) 生成 UE 动画包（只需一次；源 glb 见 docs/ue_asset_export.md）
py -3.12 tools/ue_export/clips_to_json.py

# 2) 剥骨重建路径（推荐，含伞挂点）
./build/bin/AssetC.exe "E:/.../anime-girl.fbx" --ingest-character \
  --strip-skin --asset-root assets \
  -o assets/models/characters/anime_girl_rerig.vmesh

# 3) 原生骨架重定向路径
./build/bin/AssetC.exe "E:/.../anime-girl.fbx" --ingest-character \
  --asset-root assets -o assets/models/characters/anime_girl_ue.vmesh

# 4) 同步运行时 + 验证
cp assets/models/characters/anime_girl_*.v{mesh,skel} build/bin/assets/models/characters/
py -3.12 tools/verify_character_window.py --model assets/models/characters/anime_girl_rerig.vmesh
py -3.12 tools/verify_char_locomotion.py
```

---

## 8 · 诊断探针

`tools/_probe_ingest_dump.py` 解析 `.vmesh` 的 SKEL / MAT / ANIM 区块，
`tools/_probe_fk.py` 按引擎采样语义离线 FK 复算世界位置（本轮用它验证
`weapon_r` 的旋转恒定性），`tools/_probe_ue_fk.py` 验证 Y-up→Z-up 的
旋转方向（`C=+90°X` 单独就能正立，多乘 Armature 那层 = 180° 会翻过去），
`tools/_probe_retarget_proto.py` 是落地世界增量重定向前的 Python 原型。
四个都是一次性排查工具，保留作可复现证据，不参与构建与回归。
