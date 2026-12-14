#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tools/gen_templates.py —— 生成 templates/{first_person,third_person}/

启动器路线图 D6：「游戏类型 = 模板包，不是代码里的 if 分支」。
加一种类型（俯视角 / 横版 / 载具）= **加一个目录**，不改一行 C++。

这个脚本是**确定性**的：同样的输入跑两次，产出的字节完全一致
（json 用 sort_keys 之外的固定构造顺序 + indent=2 + 强制 \\n）。
所以 `templates/` 可以随仓库提交，改模板只改这一个脚本。

------------------------------------------------------------
两条刻意的设计（与 launcher_roadmap.md 原文的差异，已记进 §11 台账）
------------------------------------------------------------
① **模板不生成 `assets/input_map.json`**。
   `editor/InputMapIO.h` 明写"刻意不在仓库里塞一份 input_map.json 当作
   默认资产：那样出厂表就会被钉死"。模板同理 —— 拷一份进工程等于让
   Preferences ▸ Bindings 的"恢复默认"变成"恢复这份拷贝"。
   引擎在文件缺失时用 `InputMap::makeDefault()`，这是**正常状态**。

② **小镇地形材质用 `kind: "procedural"`**，不引用任何引擎自带 `.vmat`。
   D6 要求"模板不允许引用 build/bin/assets 里的模型/材质"，并建议用
   "扫模板里所有 path 字段"来自检。用 procedural 更彻底：那部分
   **一个路径都没有**，自检不必猜哪些路径算"工程外"。
   2026-11-24 起第一人称起始场景改成了封闭小屋：它自带的 8 个 `.vmat`
   与 8 张 PNG **连同场景一起拷进模板 assets/**，仍然是工程内自包含，
   不依赖 build/bin/assets —— 把 build/bin/assets 整个改名照样能开。

③ **模板不写 `config/render.json` 的开关集合**，只放一个 `{}`。
   E03 的纪律是"无文件 = 零动作、默认全关"。画质由创建向导的 Step 3
   写入（M4）——模板是"骨架"，画质是"用户选择"，两者不该混。

④ **工程自带一份能跑通的玩法代码**（`assets/scripts/*.vks`）。
   引擎的 C++ 是"能力"（渲染 / 物理 / 角色控制器），玩法住在脚本里。
   模板给的是**基本游戏环境**：地面 + 角色 + 5 个可收集光球 + 一个
   传送门 + 一份三段式主脚本（参数 / 状态 / 钩子）。新建的工程打开
   就能玩、Console 就有 `GAME-READY`，而不是一句 `print("HELLO")`。

用法：
    python tools/gen_templates.py            # 生成
    python tools/gen_templates.py --check    # 只校验（不写盘），CI 用
"""

import argparse
import json
import math
import os
import shutil
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT_ROOT = os.path.join(REPO, "templates")
# `read_repo_text()` / 二进制拷贝都以它为准（= `gen_templates.py` 的上一级）。
REPO_ROOT = REPO
# 模板自带的角色模型（2026-11-07 换成 UE 资产）。
#
# 用的是 `assets/ue/mannequin/SKM_Manny_Simple.glb` —— UE5 Mannequins 的
# 那份原文：1 网格 / 89 根真骨 / 20 段 Unarmed clip，全部由
# `Content/Characters/Mannequins` 的 `.uasset` 导出（步骤见
# `docs/ue_asset_export.md`）。
#
# 换掉的是原来那份 `default_character.vmesh`（Mixamo 命名、23 骨）。它当年
# 被选中的唯一理由是"片段名正好是 Idle / Walk / Run / Jump"；UE 资产的
# 片段名是 `MM_Idle` / `MF_Unarmed_Walk_Fwd` / ... —— 所以**模型与
# `PLAYER_CLIPS` 必须成对换**，只换一个的症状是角色在动、但动的是滑步。
#
# ⚠ 体积：这份 glb 有 28.7 MB（UE 的 glTF 导出把 27.6 万个顶点拆成了
#   每三角形 3 个，见文档「体积为什么这么大」一节）。模板会把它拷进
#   每个新工程。在意体积就改这一行指向自己的轻量模型 —— 模板机制
#   不认格式，`.vmesh` / `.glb` / `.gltf` / `.fbx` 都能拷。
PLAYER_MODEL_REL = "assets/ue/mannequin/SKM_Manny_Simple.glb"

# 2026-11-24：第一人称模板的起始场景 = 材质编辑器小屋案例。
# 源文件由 `tools/gen_material_editor_house_demo.py` 生成；这里只做**拷入模板**，
# 不重新实现一遍小屋摆放，避免两处几何/材质清单各自漂移。
HOUSE_START_SCENE_REL = "assets/scenes/tutorial_house/first_person_start.json"
HOUSE_MATERIAL_DIR_REL = "assets/data/tutorial_house/materials"
HOUSE_TEXTURE_DIR_REL = "assets/textures/materials/tutorial_house"
HOUSE_MATERIALS = (
    "ceiling_lamp.vmat", "cement.vmat", "door_handle.vmat", "door_wood.vmat",
    "marble.vmat", "white_plaster.vmat", "wood_bench.vmat", "wood_floor.vmat",
)
HOUSE_TEXTURES = (
    "cement_diff.png", "door_handle_diff.png", "door_wood_diff.png",
    "lamp_diffuser_diff.png", "marble_diff.png", "white_plaster_diff.png",
    "wood_bench_diff.png", "wood_floor_diff.png",
)

# 玩家用的四段 clip（+ 空中两段）。**必须与模型里 animation 的名字逐字一致**：
# 对不上时运行期打 `GAME-ANIM-MISSING`，角色停在上一段动画上（不崩，但走路
# 变滑行/僵住，是最难查的一类）。
#
# ⚠ 走的是引擎**硬编码四态**（`Locomotion`，见 RuntimeConfig.h 的注释），
#   **不挂 `controller`**。理由：README 的《动画怎么动》一节讲的就是这条
#   路径（blendSpace + 空中三态 + 步幅匹配），挂上状态机后那三样全部失效，
#   文档就成假的了。换成别的模型时只改这里，不用动状态机文件。
PLAYER_CLIPS = {
    "clip": "MM_Idle",
    "idleClip": "MM_Idle",
    "walkClip": "MF_Unarmed_Walk_Fwd",
    "runClip": "MF_Unarmed_Jog_Fwd",
    "jumpClip": "MM_Jump",
    "fallClip": "MM_Fall_Loop",
    "landClip": "MM_Land",
}

# 上一版生成过、这一版不再生成的模板文件（相对 templates/）。
# 只用于"删干净"，不参与生成。加法不必进这里，减法必须进 —— 因为
# `createFromTemplate` 拷的是**整个模板目录**，残留会原样进每个新工程。
STALE_TEMPLATE_FILES = [
    "third_person/assets/models/characters/default_character.vmesh",
    # 2026-11-07：模板不再挂状态机（改回硬编码四态 + UE clip 名），
    # 这份 `humanoid.anim.json` 的 clip 名（Idle/Walk/Run/Jump）对新模型
    # 一个都命中不了，留着只会让人以为"控制器在这个工程里生效"。
    "third_person/assets/animators/humanoid.anim.json",
]

# 天空参数与示例小镇（`assets/scenes/anime_town.json`）共用一份，
# 见 `tools/anime_style.py` 的文件头 —— 两边各抄一套就会出现
# "示例场景云很多、新建工程还是老样子"。
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from anime_style import anime_day_env                        # noqa: E402
# 小镇本体和引擎自带的 `assets/scenes/anime_town.json` 是同一个生成函数 ——
# 两份场景的差别只有一个 `GameStart`。改房子摆放只改那边。
from make_anime_town import build_doc as build_town          # noqa: E402


def player_model_asset_rel():
    """模型在 **`game.json` 的 `player.model`** 里的口径：相对 `assets/` 根。

    ⚠ 与 `player_model_template_rel()` 差一个 `assets/` 前缀 —— 这两个口径
    长得很像，混用不会报错，只会让新工程一 Play 就"模型加载失败、退回
    胶囊"。2026-11-07 就混过一次：`assets/models/...` 被当成资产根相对
    路径，最后解析成 `<project>/assets/assets/models/...`。
    """
    return "models/characters/" + os.path.basename(PLAYER_MODEL_REL)


def player_model_template_rel():
    """模型在**模板里**的落点（相对模板根 = 相对工程根）。"""
    return "assets/" + player_model_asset_rel()

# ============================================================
# 两种游戏类型的差异——每一行都能在 PlayerComponent 里找到依据
# ============================================================
# `launcher_roadmap.md` §4 的差异清单，这里就是它的**数据化**。
# ⚠ 只放"玩家/相机"相关的差异。渲染/画质不在这里（那是 render.json 的事）。
TYPES = {
    "first_person": {
        "label": "First person",
        "summary": "相机在眼睛位置，鼠标直接转视角",
        "player": {
            # mode 决定相机怎么摆（SceneSerializer.cpp:1933 的 "first"/"third"）
            "mode": "first",
            "eyeHeight": 1.7,        # 眼睛离"脚"的高度
            "moveSpeed": 3.0,
            "lookSpeed": 0.0025,
            "yaw": 0.0,
            "pitch": 0.0,            # 平视
            "camDistance": 0.0,      # 第一人称不参与
            "turnSpeed": 12.0,       # 第一人称不参与（保留默认，便于切换）
        },
        # 场景相机：第一人称由 PlayerController 每帧摆到眼位，
        # 这里的值只是"编辑器里第一次打开时"的观感。
        # ⚠ 单位是**弧度**、pitch 是**相机在目标上方**的俯角（正 = 相机在上）。
        #   2026-10-21 之前这里写的是度（-12.0 / -18.0），SceneSerializer 当
        #   弧度读 → setPitch 夹到 -89° → 新工程一打开相机沉在地面以下朝天看。
        "camera": {"distance": 8.0, "pitch": 0.20, "targetOffset": [0.0, 0.0, 1.0]},
        "body_visible": True,        # 占位胶囊（第一人称的实体本身还是要有）
        "script": "first_person",
    },
    "third_person": {
        "label": "Third person",
        "summary": "相机在角色斜后方，鼠标环绕 + 角色转身",
        "player": {
            "mode": "third",
            "eyeHeight": 1.7,
            "moveSpeed": 3.0,
            "lookSpeed": 0.0025,
            "yaw": 0.0,
            # ⚠ -0.35 = 视线略微向下 → 相机落到角色斜上方俯视。
            #   驱动相机时传的是 -pitch（见 EditorApp::runPlayers），
            #   所以负数在这里是"低头"、在相机那里是"俯视"。
            "pitch": -0.35,
            # 默认 3.5 拍不到全身，模板给宽一点
            "camDistance": 4.5,
            "turnSpeed": 12.0,       # 角色朝移动方向平滑转身
        },
        # 弧度、正数 = 相机在上方 → 越过角色的后肩往下看（第三人称该有的样子）。
        # 0.35 rad ≈ 20°，4.5m 距离下相机离地 ~2.7m，稳稳在地面栅格之上。
        "camera": {"distance": 4.5, "pitch": 0.35, "targetOffset": [0.0, 0.0, 1.2]},
        "body_visible": True,
        "script": "third_person",
    },
}


# ============================================================
# 场景
# ============================================================

def procedural(name, base, metallic=0.0, roughness=0.6, emissive=None):
    """一个程序化材质块。

    ⚠ 字段名逐字对齐 `SceneSerializer.cpp` 的 `resolveMaterial`：
      kind / name / baseColor(vec4) / metallic / roughness / emissive(vec3) /
      doubleSided / alphaMode。多写一个不存在的键不会报错，但少写一个不会
      用默认值——所以这里把所有**有默认值意识**的键都写上。
    """
    out = {
        "kind": "procedural",
        "name": name,
        "baseColor": base,
        "metallic": metallic,
        "roughness": roughness,
        "emissive": emissive or [0.0, 0.0, 0.0],
        "doubleSided": False,
        "alphaMode": "opaque",
    }
    return out


def transform(pos, scale=None):
    return {
        "position": [float(v) for v in pos],
        "rotation": [0.0, 0.0, 0.0],
        "scale": [float(v) for v in (scale or (1.0, 1.0, 1.0))],
    }


# ============================================================
# 地形（新工程的地面）
# ============================================================
# 模板必须**自带**一块地形，而不是引 engine 的 assets/terrain/*：
# 新工程的资产根是它自己的 assets/，看不到引擎目录（见 ProjectCreate）。
TERRAIN_COLS = 257
TERRAIN_ROWS = 257
TERRAIN_MPP = 2.0       # 每像素 2 m → 514 m 见方
TERRAIN_MAX_H = 6.0     # 缓起伏，不是山地（新工程第一眼要能走）
TERRAIN_FLAT_R = 14.0   # 出生点周围压平（米）


def _hash2(ix, iy):
    n = (ix * 374761393 + iy * 668265263) & 0xFFFFFFFF
    n = ((n ^ (n >> 13)) * 1274126177) & 0xFFFFFFFF
    return ((n ^ (n >> 16)) & 0xFFFFFFFF) / 0xFFFFFFFF


def _value_noise(x, y):
    ix, iy = math.floor(x), math.floor(y)
    fx, fy = x - ix, y - iy
    sx = fx * fx * (3.0 - 2.0 * fx)
    sy = fy * fy * (3.0 - 2.0 * fy)
    a = _hash2(ix, iy)
    b = _hash2(ix + 1, iy)
    c = _hash2(ix, iy + 1)
    d = _hash2(ix + 1, iy + 1)
    top = a + (b - a) * sx
    bot = c + (d - c) * sx
    return top + (bot - top) * sy


def _fbm(x, y, octaves=4):
    total, amp, freq, norm = 0.0, 1.0, 1.0, 0.0
    for _ in range(octaves):
        total += _value_noise(x * freq, y * freq) * amp
        norm += amp
        amp *= 0.5
        freq *= 2.0
    return total / norm


def terrain_height(xm, ym):
    """地形高度（米）。**恒 >= 0，且出生点（原点）恰好是 0**。

    2026-10-22（第十轮）改的是"归一化基准"这件事 —— 这是一次真 bug 的修复：

      以前：`terrain_height` 把出生点周围 14 m 压平到 0，然后
            `build_terrain_bytes` 用**全局最低点**归一化 `(v - lo) / span`。
            出生点那个 0 于是被抬到 (0 - lo)/span ≈ 0.56，乘 maxHeight 之后
            **地面在 3.35 m**，而场景里 GameStart 写的是 z = (0,0,0)。
            结果是新工程一进来，玩家的脚在地面下 3.35 m（用户原话：
            "物理特性上不允许说有任何物体能陷入其中，包括 GameStart"）。

      现在：世界 z = 0 **就是**地面。山脊往上长（0 .. max），洼地压到 0
            （它们本来就是"低处"，压平之后是平地，不影响"能不能走"）。
    """
    h = (_fbm(xm / 90.0, ym / 90.0, 4) - 0.5) * 2.0
    # 幂次让谷底更平、脊线更圆，读起来像"自然土坡"而不是噪声
    h = math.copysign(abs(h) ** 1.25, h)
    # [-1, 1] → [0, TERRAIN_MAX_H]：0 是地面基准，往上的才是"坡"
    z = (h * 0.5 + 0.5) * TERRAIN_MAX_H
    r = math.hypot(xm, ym)
    if r < TERRAIN_FLAT_R:
        t = r / TERRAIN_FLAT_R
        z *= t * t          # 出生点周围压平到 0（抬升量按 t² 渐入）
    return z


def _terrain_raw():
    """所有采样点的高度（米）。

    ⚠ 写入顺序必须与改动前**逐字节一致**（`for r: for c:`）。这份数组在
      磁盘上是"逐行"写的，而读取侧（`physics::Heightfield` / `terrain.vert`）
      按列主序解释 —— 两边一直是同一个约定，看起来就是把地形沿对角线翻了一
      下。噪声地形翻不翻无所谓，但**改了写入顺序会让所有已生成工程的
      地形形状变掉**，所以这里保持原样。
    """
    half = (TERRAIN_COLS - 1) * 0.5
    raw = []
    for r in range(TERRAIN_ROWS):
        for c in range(TERRAIN_COLS):
            raw.append(terrain_height((c - half) * TERRAIN_MPP,
                                      (r - half) * TERRAIN_MPP))
    return raw


_MAX_HEIGHT_CACHE = []


def terrain_max_height():
    """`.vterrain` 的 maxHeight = 实际最高点（归一化的分母）。

    以前这里是常量 `TERRAIN_MAX_H`，而高度图被"全局 min..max"归一化 ——
    两个数字取的不是同一把尺子，maxHeight 只是个近似值。现在归一化只除以
    最高点，maxHeight 就**必须**等于它，否则地面高度会整体差一截。
    """
    if not _MAX_HEIGHT_CACHE:
        _MAX_HEIGHT_CACHE.append(max(_terrain_raw()))
    return _MAX_HEIGHT_CACHE[0]


def build_terrain_bytes():
    """返回 (height.r32, splat.rgba8) 的字节。"""
    import struct as _struct
    raw = _terrain_raw()
    hi = max(raw)
    # 只用"出生点以上"这一段做归一化：原点（0 m）→ 0.0，最高点 → 1.0。
    # 负数（理论上没有，`terrain_height` 保证 >= 0）也钳到 0。
    norm = [max(v, 0.0) / hi for v in raw]
    height = _struct.pack("<%df" % len(norm), *norm)
    # splat：4 层指向同一材质，权重全给第 0 层（想分层刷地表在编辑里改）
    splat = bytearray(TERRAIN_COLS * TERRAIN_ROWS * 4)
    for i in range(TERRAIN_COLS * TERRAIN_ROWS):
        splat[i * 4] = 255
    return height, bytes(splat)


def build_terrain_json():
    return {
        "type": "terrain",
        "version": 1,
        "name": "ground",
        "cols": TERRAIN_COLS,
        "rows": TERRAIN_ROWS,
        "metersPerPixel": TERRAIN_MPP,
        "maxHeight": round(terrain_max_height(), 6),
        "splatRepeat": 1.0,
        "layerTiling": 6.0,
        "height": "height.r32",
        "splat": "splat.rgba8",
        "layers": ["materials/template_ground"] * 4,
    }


# ============================================================
# 地面贴图（2026-10-21 第九轮：没有贴图的地面看起来"糊成一团"）
# ============================================================
# 用户报"视口里近处远处的地面明显模糊重影"。实测根因不是 TAA/阴影
# （开关前后逐像素相同），而是**材质一张贴图都没有**：几百像素的纯渐变
# 色带，眼睛读成"糊"+ 马赫带。
#
# 这里纯 Python 生成两张**无缝**贴图（不依赖 PIL：宿主裸 python 没装）：
#   · albedo —— 土黄底 + 两个八度噪声 + 碎石子
#   · normal —— 由同一张高度场求梯度，让地面在掠射角下真的"有颗粒"
TEX_SIZE = 256


def _periodic_noise(x, y, period, seed):
    """周期性 value noise：period 用整数取模 → 贴图左右/上下无缝。"""
    ix, iy = int(math.floor(x)), int(math.floor(y))
    fx, fy = x - ix, y - iy
    sx = fx * fx * (3.0 - 2.0 * fx)
    sy = fy * fy * (3.0 - 2.0 * fy)

    def h(i, j):
        i %= period
        j %= period
        n = (i * 374761393 + j * 668265263 + seed * 1442695040) & 0xFFFFFFFF
        n = ((n ^ (n >> 13)) * 1274126177) & 0xFFFFFFFF
        return ((n ^ (n >> 16)) & 0xFFFFFFFF) / 0xFFFFFFFF

    a, b = h(ix, iy), h(ix + 1, iy)
    c, d = h(ix, iy + 1), h(ix + 1, iy + 1)
    top = a + (b - a) * sx
    bot = c + (d - c) * sx
    return top + (bot - top) * sy


def _ground_height(u, v):
    """0..1 的表面高度场（无缝）。u/v ∈ [0,1)。

    2026-10-22（第十轮）：低频削掉、高频加足。

    上一版是 16/48/128 三个八度、幅度 0.34/0.30/0.22 —— 低频占主导，
    256 像素铺 6 米时读出来是"几米一块的大斑"，配上法线贴图就是一层
    **丝绸一样的方向性反光**。用户原话："地面光泽度太高了，需要粗糙点
    看起来才自然些。"

    现在：低频只留 0.10（给一点自然的明暗起伏），能量压到 48/128 两个
    八度上 —— 那是"土颗粒"的尺度（1 米内几十个起伏）。远处的 mip 会把
    高频平均掉，正好退化成"粗糙无光泽"，而不是"远处变成塑料"。
    """
    base = (_periodic_noise(u * 16.0, v * 16.0, 16, 1) - 0.5) * 0.10
    mid = (_periodic_noise(u * 48.0, v * 48.0, 48, 2) - 0.5) * 0.24
    fine = (_periodic_noise(u * 128.0, v * 128.0, 128, 3) - 0.5) * 0.36
    return 0.5 + base + mid + fine


def build_ground_textures():
    """返回 (albedo_png_bytes, normal_png_bytes)。"""
    n = TEX_SIZE
    h = [[_ground_height(x / n, y / n) for x in range(n)] for y in range(n)]

    # ---- albedo：土黄底 * 噪声明暗 + 少量深色石子 ----
    base = (0.66, 0.53, 0.28)
    albedo = bytearray(n * n * 3)
    for y in range(n):
        row = h[y]
        for x in range(n):
            v = row[x]
            # 第十轮：对比度从 ±10% 提到 ±20%，并且给一点"土不纯"的偏色
            # （纯色底 + 弱噪声 = 塑料）。底线仍然是"读起来是土黄"，
            # 不是"深褐泥巴"。
            shade = 0.86 + 0.26 * v
            # 逐纹素的细颗粒（period 必须整除贴图尺寸，否则左右/上下有缝：
            # 256 纹素 × 0.5 = 128 = 正好一个周期）
            grain = (_periodic_noise(x * 0.5, y * 0.5, 128, 7) - 0.5) * 0.10
            shade *= 1.0 + grain
            pebble = 1.0 if v < 0.25 else 0.0
            r = base[0] * shade * (0.86 if pebble else 1.0)
            g = base[1] * shade * (0.90 if pebble else 1.0)
            b = base[2] * shade * (0.97 if pebble else 1.0)
            i = (y * n + x) * 3
            albedo[i] = max(0, min(255, int(r * 255)))
            albedo[i + 1] = max(0, min(255, int(g * 255)))
            albedo[i + 2] = max(0, min(255, int(b * 255)))

    # ---- normal：中心差分梯度（环绕取样 = 无缝）----
    # 1.3 → 3.6：这个系数直接决定"平地上有没有颗粒感"。1.3 时法线最大
    # 只偏 7°，掠射角下看到的是一层光滑的亮膜；3.6 才像干土。
    strength = 3.6
    normal = bytearray(n * n * 3)
    for y in range(n):
        for x in range(n):
            hl = h[y][(x - 1) % n]
            hr = h[y][(x + 1) % n]
            hd = h[(y - 1) % n][x]
            hu = h[(y + 1) % n][x]
            nx = (hl - hr) * strength
            ny = (hd - hu) * strength
            nz = 1.0
            ln = math.sqrt(nx * nx + ny * ny + nz * nz)
            i = (y * n + x) * 3
            normal[i] = int((nx / ln * 0.5 + 0.5) * 255)
            normal[i + 1] = int((ny / ln * 0.5 + 0.5) * 255)
            normal[i + 2] = int((nz / ln * 0.5 + 0.5) * 255)

    return _png_rgb(n, n, albedo), _png_rgb(n, n, normal)


def _png_rgb(w, h, rgb):
    """最小 PNG 编码（zlib 已过滤=0）。确定性：同样的 RGB → 同样的字节。"""
    import struct as _struct
    import zlib as _zlib

    def chunk(tag, data):
        c = _struct.pack(">I", len(data)) + tag + data
        return c + _struct.pack(">I", _zlib.crc32(tag + data) & 0xFFFFFFFF)

    raw = bytearray()
    stride = w * 3
    for y in range(h):
        raw.append(0)                      # filter = None
        raw += rgb[y * stride:(y + 1) * stride]
    out = bytearray(b"\x89PNG\r\n\x1a\n")
    out += chunk(b"IHDR", _struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
    out += chunk(b"IDAT", _zlib.compress(bytes(raw), 9))
    out += chunk(b"IEND", b"")
    return bytes(out)


# 新工程的默认地面材质：土黄。比 terrain_dirt 亮一档 —— 太暗会把起伏吃掉，
# 新建工程"第一眼看到一张有立体感的土坡"比"看到一块暗色平面"重要。
# ⚠ albedo / normal 必须带上：没有贴图的纯色地面在视口里就是一片糊。
TEMPLATE_GROUND_MAT = {
    "type": "material",
    "version": 1,
    "id": "materials/template_ground",
    "emissive": [0.0, 0.0, 0.0],
    "doubleSided": False,
    "normalScale": 1.0,
    "ao": 1.0,
    "alphaCutoff": 0.5,
    "alphaMode": "opaque",
    "shadingModel": "default",
    "baseColor": [0.66, 0.53, 0.28, 1.0],
    "metallic": 0.0,
    # 第十轮：0.92 → 1.0。土不会镜面反射，而地形着色器**没有**逐层粗糙度
    # 贴图（只有这一个标量），0.92 留下的是一个能整片滑动的宽高光 ——
    # 在平地上看起来就是"打了蜡"。拉满 = GGX 的 D 项退化成常数，
    # 高光只剩菲涅尔那一点点边缘，视觉上立刻变"干"。
    "roughness": 1.0,
    "albedo": {"kind": "file", "name": "template_ground_albedo",
               "path": "textures/template_ground_albedo.png", "srgb": True},
    "normal": {"kind": "file", "name": "template_ground_normal",
               "path": "textures/template_ground_normal.png", "srgb": False},
}


def start_scene(kind):
    """模板清单 / game.json 共用的**起始场景**口径（相对 assets/）。

    ⚠ 两处必须逐字一致：`template.json.startScene` 是给 C++ 创建流程写
      `venn.project.json` 用的；`assets/game.json.scene` 是运行时直接打开
      场景用的。过去两处都硬编码 "scenes/main.json"，现在只有第一人称
      换成了小屋，所以必须由这一个函数统一给出。
    """
    if kind == "first_person":
        return HOUSE_START_SCENE_REL[len("assets/"):]
    return "scenes/main.json"


def build_scene(kind, spec):
    """**新建工程的初始场景**：二次元小镇 + 出生点。

    2026-11-01 换的（用户原话："把原来的那个游戏初始化场景移除掉，用这个
    新的替代"）。在此之前这里是一张"空场景：地形 + 出生点"，那是 10-21
    那轮的要求（"初始化的场景不需要摆放任何物体"）；用户看过小镇之后
    改主意了 —— 新工程一打开就该是一眼能看出"这是二次元"的地方。

    于是现在：
      · `scenes/main.json` = 小镇（12 栋房子 / 主路 / 树 / 灌木 / 草地）
        + `GameStart`（出生点在街心原点，运行时按它生成玩家）；
      · `scenes/terrain.json` = 原来那张空地形场景，**降级**成普通场景。
        留着有两个用处：地形特性（`verify_terrain_physics` /
        `verify_terrain_renorm`）拿它当夹具；用户想知道"地形怎么用"也有
        一份能打开的样例。

    ⚠ 小镇本体来自 `tools/make_anime_town.py` 的 `build_doc()` —— 和引擎
      自带示例场景 `assets/scenes/anime_town.json` 是**同一个函数**生出来的，
      两者的差别只有这个 `GameStart`。别在这儿复制一份房子摆放代码。
    """
    doc = build_town(game_start=build_game_start(kind))
    # 相机：小镇自带的那台是"退到 -Y 26 m 看整条街"的展示机位；新工程里
    # 要能看清街心那个出生点小人在哪，所以拉近到 14 m（同一朝向）。
    doc["camera"] = {
        "target": [0.0, 0.0, 1.6],
        "yaw": math.pi / 2.0,      # 正对 +Y（街道纵深）
        "pitch": 0.26,             # 略俯视，能看到地面与两侧房子
        "distance": 14.0,
        "fov": 55.0,
    }
    doc["generator"] = "gen_templates.py (%s) —— 二次元小镇 + 出生点" % kind
    return doc


def build_game_start(kind):
    """出生点实体（`GameStart`）。

    ⚠ `mode` 必须跟着模板类型走：不写的话解析出来是 third，
      **first_person 模板会一按 Play 就变第三人称**（2026-10-24 踩过）。
    ⚠ 位置必须在街心原点：小镇的主路是沿 +Y 从 -26 铺到 +26 的一块块方砖，
      原点正在路中间，玩家落在这里不会插进房子也不会掉出地面。
    """
    return {
        "name": "GameStart",
        "transform": transform((0.0, 0.0, 0.0)),
        "parent": -1,
        "visible": True,
        "castShadow": False,
        "gameStart": {
            "yaw": 0.0,
            "enabled": True,
            "mode": "first" if kind == "first_person" else "third",
            "spawnOnRun": True,
        },
        "script": {"path": "scripts/main.vks", "enabled": True,
                   "timeScale": 1.0},
    }


def build_terrain_scene(kind, spec):
    """地形样例场景（`scenes/terrain.json`）—— **不是**初始场景。

    2026-10-21 到 2026-11-01 之间它是初始场景（"空场景：地形 + 出生点"），
    后来被小镇顶替。现在它只剩两个身份：
      · 地形特性用例的夹具（`verify_terrain_physics` 自己造场景，但
        `verify_terrain_renorm` 直接打开这一份）；
      · "引擎自带地形怎么用"的活文档。

    ⚠ 别把它当成"新建工程看到的东西"去改 —— 那是 `build_scene()`。

    ---- 下面是它当初始场景时的原始说明（保留）----
    用户要的是"新建工程进来是一张干净的地"：
      · 地面换成**真地形**（高度图 + splat，土黄色），不再是 20 m 平面；
      · 场上的道具全部取消（之前是 Ground + 5 个光球 + 传送门 + 玩家胶囊，
        一套能通关的小游戏）；
      · 玩家不再作为实体存在 —— 由 `GameStart` 标位置，运行时生成
        （见 `RuntimeApp` 的 `spawnPlayerFromGameStart`）。

    ⚠ `GameStart` 上挂 `main.vks`：它是**世界逻辑**脚本（打印 GAME-READY /
      GAME-MODE / SCORE），不依赖某个道具实体。挂在这里而不是"没有挂载点"，
      模板自带的脚本示例才还能跑、还能热重载。
    """
    cam = spec["camera"]

    terrain = {
        "name": "Terrain",
        "transform": transform((0.0, 0.0, 0.0)),
        "parent": -1,
        "visible": True,
        "castShadow": False,
        # locked = 视口点选跳过它、不给变换手柄（引擎自带地面就是这么钉住的）
        "locked": True,
        "terrain": {
            "source": "terrain/ground/terrain.vterrain",
            "visible": True,
            "heightScale": 1.0,
            "layers": ["", "", "", ""],
        },
    }

    # 出生点：站在原点。生成器已把原点周围 14 m 压平到 0，所以玩家落地
    # 不会滑；朝向 0 = +X（与 third_person 的相机构图一致）。
    #
    # 2026-10-24：`gameStart` 多两个字段 —— `mode` / `spawnOnRun`。
    #   · `mode` 决定运行时生成第几人称的玩家；
    #   · 不写的话解析出来是 third，**first_person 模板会一按 Play 就变第三
    #     人称**，所以必须跟着 kind 走。
    # 2026-11-01：实体本身抽成 `build_game_start()`，小镇场景共用同一份。
    game_start = build_game_start(kind)

    return {
        "version": 1,
        "generator": "gen_templates.py (%s) —— 地形样例（非初始场景）" % kind,
        # ------------------------------------------------------------
        # 场景相机（编辑器第一次打开这个场景时的取景）
        # ------------------------------------------------------------
        # ⚠⚠ 三个单位陷阱（2026-10-21 一次性踩全了）：
        #   1) **yaw / pitch 是弧度**，不是度；
        #   2) **pitch 与"视线仰角"反号**：pitch = 相机在目标**上方**的角度，
        #      写负数 = 相机沉到地面以下朝天看；
        #   3) yaw = π 才是"站在角色背后"：yaw=0 时相机在 +X 侧看向 -X，
        #      而角色默认朝 +X —— 那是正对着脸拍。
        "camera": {
            "target": list(cam["targetOffset"]),
            "yaw": math.pi,
            "pitch": cam["pitch"],
            "distance": cam["distance"],
            "fov": 55.0,
        },
        "light": {
            "direction": [0.42, 0.66, -0.62],
            "color": [1.0, 0.96, 0.9],
            "intensity": 3.2,
            "castsShadow": True,
            "ambientScale": 1.0,
        },
        # ------------------------------------------------------------
        # 天空（`environment` 全局块）
        # ------------------------------------------------------------
        # 2026-11-01 补的。在此之前模板里**没有** `environment` 块 → 走引擎
        # 默认天空，一打开是一块平铺的蓝天，跟"二次元风格"无关。
        # 小镇场景（`build_scene`）用的是同一个函数取参数，两边一致。
        "environment": anime_day_env(),
        "physics": {
            "enabled": True,
            "groundPlane": True,
            "fixedTimeStep": 0.0166666675,
            "maxSubSteps": 4,
            "allowSleep": True,
        },
        "entities": [terrain, game_start],
    }


# ============================================================
# 起始脚本（T1 · .vks）—— 工程的"基本游戏环境"
# ============================================================
# 这里给的不是一句 `print("HELLO")`，而是一份**能通关的小游戏**：
#   收齐 5 个光球 → 传送门点亮 → 走进去 → GAME-COMPLETE。
#
# 为什么值得写这么长（而不是留个 hello world）：
#   ① 模板是用户读到的**第一份代码**，它示范的写法会被照抄。留一句 print
#      相当于告诉用户"脚本只能打印"。
#   ② 它同时是一份活文档：`on start` / `on update` / `let` 跨帧状态 /
#      世界黑板 / 实体句柄 / 输入读取，全部在这 100 行里出现一次。
#   ③ Console 里的 `GAME-READY` 是"脚本真的跑起来了"的观测点；后面的
#      `SCORE 3 / 5`、`GAME-COMPLETE t= 12.4` 是"玩法真的在跑"的观测点。
#
# ⚠ print 的内容一律用**英文**：脚本文件是 UTF-8，而 Console 的字库/编码
#   链路不是本模板能保证的（注释里的中文不进运行时，随便写）。
MAIN_VKS = '''\
# ============================================================
# main.vks --- __PROJECT_NAME__ 的游戏逻辑主脚本
# 模板: __TEMPLATE_ID__   (VKS, 挂在 Player 实体上)
# ============================================================
#
# 【引擎负责什么，脚本负责什么】
#   C++ 引擎负责"能力"：渲染、物理、角色控制器（走/跑/跳）、输入采集。
#   "玩法"全部写在这个 .vks 里 --- 不需要编译 C++，改一行、保存，
#   编辑器立刻热重载（Console 里会多一行 VKS-RELOAD）。
#
# 【本工程的脚本分工】
#   assets/scripts/main.vks     本文件：挂在 Player 上，管全局流程 / 胜负
#   assets/scripts/pickup.vks   挂在 5 个 Pickup_* 光球上，管"被捡走"
#   assets/scripts/portal.vks   挂在 Portal 上，管"收齐后点亮自己"
#
#   ⚠ 为什么"点亮传送门"不写在主脚本里：setEmissive 是**只对自己生效**的
#     （它没有实体参数，改的是执行它的那个实体的材质）。想在 A 脚本里改
#     B 的材质，只能给 B 自己挂一份脚本。这条限制是有意的 —— 见规则 ②。
#
# 【VKS 速查】
#   let x = 0                 声明（文件开头的 let 先于 on start 生效）
#   x = x + dt                赋值；变量跨帧存活（不是局部变量）
#   if (...) { ... } else { ... }
#   while (...) { ... }       foreach (e in 列表) { ... }
#   on start { ... }          实例第一次执行前跑一次
#   on update { ... }         每帧跑一次
#   实体: self()  player()  find("名字")  exists(e)  name(e)
#   变换: pos(e)  setPos(e, vec3)  rot(e)  setRot(e, vec3)
#         visible(e)  setVisible(e, b)
#   材质: setEmissive(r, g, b)        <-- 只改【自己】的材质，见规则 ②
#   查询: dist(a, b)   near(center, 半径[, 上限])
#   黑板: worldAttr(k[, 默认])  setWorldAttr(k, v)   全局、进存档
#         attr(e, k[, 默认])    setAttr(e, k, v)     逐实体
#   输入: pressed("Jump")  held("Sprint")  released("Interact")
#         axis("MoveForward")     <-- 参数是 InputMap 里的动作名，不是键码
#   表现: print(...)  popup(数字)
#   协程: wait(秒)  waitFrames(n)  waitUntil(条件)   挂起这一句，不卡帧
#   数学: sin cos atan2 abs floor ceil round sqrt pow min max clamp lerp
#
# 【三条硬规则】
#   ① 角色移动交给 C++ 的 character 组件。不要在脚本里 setPos(player)：
#      物理步进会把位置改回去，表现为"走两步被拽回原地"，且日志无痕迹。
#   ② setEmissive 只能改【自己】的材质（没有实体参数），而且材质是按名字
#      共享的。想让某个物体单独发光，给它一个独立的材质名 —— 场景里 5 个
#      光球就是这么做的（template_pickup_1..5）。共用名字时，改一个会改全部。
#   ③ "靠近了没有"用 dist() 判断，不要用 on collide：编辑器的 Play 态没有
#      接触事件（只有运行时 Game.exe 有），同一份脚本在编辑器里会一动不动。
# ============================================================

# ---------------- 可调参数（集中在文件开头，方便调手感） ----------------
let TOTAL = 5              # 光球总数（= 场景里 Pickup_* 的个数）
let TIME_LIMIT = 120.0     # 限时（秒）；写 0 表示不限时

# ---------------- 运行期状态（跨帧存活） ----------------
let t = 0                  # 本局已过秒数
let picked = 0             # 已收集光球数
let lastPicked = -1        # 上一次读到的黑板值（只在变化时打日志）
let done = 0               # 0=进行中  1=通关  2=超时

on start {
    print("GAME-READY", "__PROJECT_NAME__")
    print("GAME-MODE", "__TEMPLATE_ID__")
    print("GAME-OBJ collect", TOTAL, "orbs before the timer runs out")

    # 从零开始计分：世界黑板是进存档的，重开一局要清掉上一次的进度。
    # 正式项目想"接着上次玩"，把这两行换成读档即可。
    setWorldAttr("picked", 0)
    setWorldAttr("total", TOTAL)   # 给 portal.vks 读（脚本之间靠黑板通信）
    lastPicked = -1
    setHealth(100)
}

on update {
    t = t + dt

    # ---- 1. 收集进度：只在黑板变化时打日志（否则每帧一行，刷爆 Console）----
    picked = worldAttr("picked", 0)
    if (picked != lastPicked) {
        lastPicked = picked
        print("SCORE", picked, "/", TOTAL)
    }

    # ---- 2. 胜负判定 ----
    #   "收齐 = 通关"。刻意的：终点不该依赖"玩家必须找到一个特定位置"，
    #   模板的第一局要保证**一定能走完**。传送门是奖励性的视觉反馈
    #   （portal.vks 负责点亮），不是必需条件。
    if (done == 0 && picked >= TOTAL) {
        done = 1
        print("GAME-COMPLETE t=", t)
        popup(100)
        setHealth(100)
    }
    if (done == 0 && TIME_LIMIT > 0.0 && t > TIME_LIMIT) {
        done = 2
        print("GAME-TIMEOUT t=", t)
    }
}
'''

PICKUP_VKS = '''\
# ============================================================
# pickup.vks --- 光球：玩家走近 1.6 m 就收走，并给世界黑板 +1
# 挂在场景里每一个 Pickup_* 上（同一份脚本、5 个独立实例）
# ============================================================
#
# 【为什么要 taken 这个守卫】
#   捡到之后只是 setVisible(false) --- 实例还在跑。没有 taken 的话，
#   玩家站在原地会每帧 +1，分数瞬间爆掉（而且不报错，只有分数看得出）。
#
# 【实例变量 vs 世界黑板】
#   taken    逐实体一份（不存盘）-> 用来自我节流
#   picked   全局一份（进存档）  -> 用来记总分
#
# 【动画】
#   自转 + 上下浮动。这不是装饰：静止的小球在场景里很难被注意到，
#   而"会动的、发光的"是玩家一眼就能识别出的可交互物。
# ============================================================

let taken = 0
let R = 1.6                # 拾取半径（米）
let SPIN = 90.0            # 自转速度（度/秒）
let BOB = 0.18             # 上下浮动幅度（米）
let base = vec3(0, 0, 0)   # 出生位置（start 里记下，浮动以它为基准）

on start {
    base = pos(self())
}

on update {
    # 自转 + 浮动
    r = rot(self())
    setRot(self(), vec3(r.x, r.y, r.z + SPIN * dt))
    setPos(self(), vec3(base.x, base.y, base.z + sin(time * 2.0) * BOB))

    # 拾取（全部逻辑就这三行）
    if (taken == 0 && dist(pos(self()), pos(player())) < R) {
        taken = 1
        setWorldAttr("picked", worldAttr("picked", 0) + 1)
        setVisible(self(), false)
        popup(10)
        print("PICKUP", name(self()), worldAttr("picked", 0))
    }
}
'''

PORTAL_VKS = '''\
# ============================================================
# portal.vks --- 终点地标：一直自转；玩家收齐光球后点亮自己并加速
# 挂在场景里的 Portal 实体上
# ============================================================
#
# 【它不负责"通关判定"】
#   通关是"收齐 5 个球"，写在 main.vks 里。这一份只做**视觉反馈** ——
#   模板的第一局必须保证一定能走完，而"走到某个位置"依赖镜头朝向和玩家
#   找路的运气，不该是通关条件。
#
# 【为什么需要单独一份脚本】
#   `setEmissive(r, g, b)` **只对自己生效**（没有实体参数，改的是执行它的
#   那个实体的材质）。主脚本挂在 Player 上，它没办法把 Portal 点亮 ——
#   所以"点亮"必须住在 Portal 自己身上。这也是引擎刻意的设计：脚本能动的
#   只有"自己 + 几个窄动作"，不能随手改别人。
#
# 【脚本之间怎么通信】
#   世界黑板（`worldAttr` / `setWorldAttr`）。main.vks 在 start 里写
#   `total`，pickup.vks 每收一个把 `picked` +1，这里读 `picked >= total`。
#   黑板是**全局**的，任何脚本都能读 —— 比"脚本之间互相持有句柄"简单得多。
# ============================================================

let SPIN = 40.0            # 自转速度（度/秒）
let lit = 0                # 是否已经点亮（只做一次）

on start {
    setEmissive(0.05, 0.36, 0.45)     # 未激活：暗青
}

on update {
    r = rot(self())
    setRot(self(), vec3(r.x, r.y, r.z + SPIN * dt))

    # 收齐了就亮 + 转得更快（worldAttr 的第二参数是默认值：主脚本还没跑时兜底）
    if (lit == 0 && worldAttr("picked", 0) >= worldAttr("total", 5)) {
        lit = 1
        SPIN = SPIN * 2.5
        setEmissive(0.2, 0.95, 0.8)   # 激活：亮青绿
        print("GAME-PORTAL-ON")
    }
}
'''


# ============================================================
# game.json / render.json / template.json
# ============================================================
def build_game_json(kind, spec):
    """运行时出厂配置。

    ⚠ **不写 `quality`**。路线图 P4 实测：`RuntimeConfig::quality` 是空挂
      字段（读进来 → env 覆盖 → 只打印日志，没有任何消费者）。M4 把它
      明确废弃，画质的权威是 `config/render.json`（D3 的"配置单源"）。
      模板如果还写 quality，就是亲手再造一个"两份数据漂移"。

    ⚠ `title` 用占位符，创建时替换成工程名。
    ⚠ `scene` 是**资产相对路径**（与 project.startScene 同一个值）。
    """
    out = {
        "_comment": "__PROJECT_NAME__ 的运行时出厂配置。"
                    "优先级: 命令行 > 环境变量(MYVK_RUNTIME_*) > 本文件 > 内置默认。"
                    "language: auto = 跟随系统界面语言（en / zh 可写死）。"
                    "画质不在这里 —— 见 config/render.json。",
        "scene": start_scene(kind),
        "title": "__PROJECT_NAME__",
        "width": 1280,
        "height": 720,
        "fullscreen": False,
        "maxFps": 60,
        "unfocusedFps": 15,
        "timeScale": 1.0,
        # 2026-10-29：写 `auto` 而不是 `zh` —— 模板是给**别人**的起点，
        # 写死中文等于让英文玩家装完就看到中文。`auto` 由运行时解析成
        # 系统界面语言（见 RuntimeApp::onInit 的 I18N-KEY src=system）。
        "language": "auto",
        "startState": "playing",
        "audio": {
            "enabled": True,
            "device": "default",
            "master": 1.0,
            "music": 0.7,
            "sfx": 1.0,
            "voice": 1.0,
            "mute": False,
            "muteOnFocusLost": False,
            "duckDepth": 0.75,
            "maxVoices": 64,
        },
    }
    # ---- 玩家外观（2026-11-03，2026-11-07 换成 UE 角色）----
    # 只有第三人称写它：第一人称相机就在眼睛位置，给玩家挂一个完整角色
    # 模型会看到自己的脖子内壁（而且 FP 的意义本就是"看不见自己"；
    # `PlayerComponent::hideBodyFirstPerson` 默认 true，挂上也会被隐藏，
    # 白白多一次 28.7 MB 的加载）。所以 FP 模板仍然是胶囊占位体。
    #
    # ⚠ 这一段补的是"新工程打开能看到角色"——在此之前四个模板**一个都
    #   没有可见角色**，新人建完工程看到的是空气中的胶囊体，而"让它变成
    #   一个人"要求手改 game.json 的 player 块（面板当时不编辑它）。
    if kind == "third_person":
        out["player"] = {
            # ⚠ 这个值是**相对 assets 根**（`models/...`），不是相对工程根。
            "model": player_model_asset_rel(),
            **PLAYER_CLIPS,
            "fitBody": True,
        }
    return out


def build_template_json(kind, spec):
    """模板清单。

    `placeholders` 是**白名单**（P9）：创建时只替换这里列出的串，
    绝不做"全目录字符串替换" —— 那会改坏材质名 / 资产 id。
    `files` 给自检对账用：创建出来的工程里必须**逐个存在**。
    """
    return {
        "format": 1,
        "id": kind,
        "label": spec["label"],
        "summary": spec["summary"],
        "gameType": kind,
        "startScene": start_scene(kind),
        "placeholders": ["__PROJECT_NAME__", "__TEMPLATE_ID__"],
        "files": [
            "README.md",
            "assets/game.json",
            "assets/scenes/main.json",
            "assets/scripts/main.vks",
            "assets/scripts/pickup.vks",
            "assets/scripts/portal.vks",
        ]
        # 第一人称起始场景用完整的小屋资产（场景 + 8 个 .vmat + 8 张贴图）。
        # 清单里的路径逐条对应新工程里的真实文件；K11 会逐个对账。
        + ([HOUSE_START_SCENE_REL]
           + [HOUSE_MATERIAL_DIR_REL + "/" + n for n in HOUSE_MATERIALS]
           + [HOUSE_TEXTURE_DIR_REL + "/" + n for n in HOUSE_TEXTURES]
           if kind == "first_person" else [])
        # 2026-11-03：第三人称自带一个**能看见的角色**。
        # ⚠ 只列进清单、不在这里造内容 —— 模型是二进制，由 main() 拷。
        #   2026-11-07 起模板**不再带状态机**：玩家走硬编码四态 + 空中三态，
        #   clip 名写在 game.json 的 player 块里（见 PLAYER_CLIPS）。
        + ([player_model_template_rel()] if kind == "third_person" else [])
        + [
            # 地形：vterrain + 两张二进制 + 默认材质
            "assets/terrain/ground/terrain.vterrain",
            "assets/terrain/ground/height.r32",
            "assets/terrain/ground/splat.rgba8",
            "assets/materials/template_ground.vmat",
            "assets/textures/template_ground_albedo.png",
            "assets/textures/template_ground_normal.png",
            "config/render.json",
        ],
    }


# ============================================================
# 工程自带的 README（给"创建完不知道从哪下手"的人看）
# ============================================================
# ⚠ 用 `{{...}}` 而不是 `__X__` 做二次占位：`__PROJECT_NAME__` /
#   `__TEMPLATE_ID__` 是**创建时**由 `ProjectCreate` 按白名单替换的，
#   这里要在**生成时**就替换掉，两套占位符必须能区分开，否则会互相吃掉。
README_TEMPLATE = '''\
# __PROJECT_NAME__

由 **Venn 启动器** 从 `{{KIND}}`（{{LABEL}}）模板创建的工程 —— {{SUMMARY}}

## 怎么玩

在启动器里打开这个工程（或直接打开 `venn.project.json`），按 Play：

1. `WASD` 移动，`Shift` 疾跑，`Space` 跳跃（这是默认绑定）
{{SPAWN_LINE}}{{START_PLAY}}{{PLAYER_PLAY}}{{VIEW_ITEM}}

{{START_SECTION}}{{VIEW_SECTION}}## 目录结构

| 路径 | 作用 |
|---|---|
| `venn.project.json` | 工程身份（名字 / 类型 / 起始场景 / 代码模式），启动器写，别手改 |
{{START_ROW}}| `assets/scenes/main.json` | **{{START_MAIN_LABEL}}**：二次元小镇（街道 / 12 栋房子 / 树 / 灌木）+ `GameStart` 出生点 |
| `assets/scenes/terrain.json` | 地形样例：一块 257×257 的土黄地形 + 出生点，想看"地形怎么用"就打开它 |
| `assets/scripts/main.vks` | **游戏逻辑主脚本**（挂在 `GameStart` 上，管流程与世界状态） |
| `assets/scripts/pickup.vks` | 收集物逻辑（挂到任意实体上即生效，可多份实例各自持状态） |
| `assets/scripts/portal.vks` | 终点逻辑（收齐后点亮自己，演示两个脚本靠世界黑板通信） |
| `assets/game.json` | 运行时出厂配置（窗口尺寸、限帧、音频、**玩家外观**） |
{{PLAYER_ROW}}| `config/render.json` | 画质开关（创建向导写入；删成 `{}` = 全部默认） |

{{PLAYER_SECTION}}{{ANIM_SECTION}}## 游戏逻辑写在哪

**写在 `.vks` 脚本里，不写 C++。** 引擎的 C++ 提供能力（渲染 / 物理 /
角色控制器 / 输入采集），脚本提供玩法。好处是：改完保存就生效，不用编译。

改 `assets/scripts/main.vks` → 保存 → 编辑器 Play 态**自动热重载**
（Console 出现 `VKS-RELOAD`）。手感参数都集中在文件开头：

    let TOTAL = 5              # 光球总数（= 场景里 Pickup_* 的个数）
    let TIME_LIMIT = 120.0     # 限时（秒），写 0 = 不限时

脚本语言的完整说明见 `assets/scripts/main.vks` 开头的「VKS 速查」，
以及引擎的 `docs/script_roadmap.md`。

## 常见的下一步

- **加一个可拾取物**：随便放一个实体（Cube/球都行），把 Inspector ▸ Script
  指向 `scripts/pickup.vks`；再把 `main.vks` 的 `TOTAL` 改成你要的总数。
- **搬房子 / 加一栋**：`assets/scenes/main.json` 里的房子是**内联图元**
  （`kind: builtin` 的 cube / plane + 内联材质），在视口里复制一栋再摆位置
  就行，不依赖任何外部模型文件。
- **加自己的逻辑**：新建 `assets/scripts/my_game.vks`，在实体的
  Inspector ▸ Script 里指向它。一个实体一份实例，变量互不干扰。
- **读输入**：`pressed("Jump")` / `held("Sprint")` / `axis("MoveForward")`，
  参数是 Preferences ▸ Bindings 里的**动作名**，不是键码。
- **存分数**：`setWorldAttr("score", 10)` 写世界黑板（进存档）；
  `setAttr(self(), "hp", 5)` 写逐实体变量（不进存档）。

## 三个别做的事

1. **不要在脚本里 `setPos(player())`**：移动归角色控制器 / 物理管，
   脚本改位置会被下一步物理拉回去（表现为"走两步被拽回原地"，无报错）。
2. **不要用 `on collide` 做靠近判定**：编辑器的 Play 态没有接触事件，
   同一份脚本在编辑器里会一动不动。用 `dist()`。
3. **不要手改 `venn.project.json` 的 `code` 段**，除非你确认
   `assets/scripts` 是不是指向外部目录的联接。
'''


# ---- 类型专属的两节长文档 ----
#
# 为什么它们长在 Python 里而不是 templates/*/README.md 里：README 是**唯一**
# 带 `{{KIND}}` / `{{LABEL}}` / `{{SUMMARY}}` 这类"生成期"占位符的文件
# （工程名 `__PROJECT_NAME__` 是创建期才替换的另一套）。这两节一旦只写进
# 模板目录，`gen_templates.py --check` 就永远红着，下一次谁重跑生成器就
# 把它们抹掉 —— 2026-11-07 换角色模型时踩过一次，靠 `git diff` 才发现。
TP_SPAWN_LINE = '''\
2. 出生点在**街心**：引擎按场景里的 `GameStart` 生成玩家，Console 打印
   `GAME-READY` / `GAME-MODE`
'''
FP_SPAWN_LINE = '''\
2. 出生点在**封闭小屋门内侧**，面朝大理石圆桌与屋顶自然灯；引擎按
   `GameStart` 生成第一人称玩家，Console 打印 `GAME-READY` / `GAME-MODE`
'''
TP_START_PLAY = '''\
3. 这一版**没有**摆玩法道具 —— 起始场景是一条街 + 12 栋房子 + 树。
   想加东西直接拖进视口；`scripts/pickup.vks` / `scripts/portal.vks` 是
   现成可抄的示例（收集物 / 终点），挂到新实体上就会跑
'''
FP_START_PLAY = '''\
3. 这一版**没有**摆玩法道具 —— 起始场景是一间封闭小屋。想加东西直接
   拖进视口；`scripts/pickup.vks` / `scripts/portal.vks` 是现成可抄的示例
   （收集物 / 终点），挂到新实体上就会跑
'''
TP_START_ROW = ""   # 第三人称仍以 main.json 为起始场景，目录表里不额外加行
FP_START_ROW = '''\
| `assets/scenes/tutorial_house/first_person_start.json` | **初始场景**：封闭小屋（木地板 / 白内墙 / 水泥外墙 / 大理石圆桌 / 两张木长椅 / 带把手木门 / 屋顶自然灯）+ 门内侧 `GameStart` |
| `assets/data/tutorial_house/materials/` | 小屋自带的 8 个 `.vmat`（编辑器材质编辑器可直接打开） |
| `assets/textures/materials/tutorial_house/` | 小屋自带的 8 张程序化贴图 |
'''
FP_START_SECTION = '''\
## 起始场景：封闭小屋

新建工程的 `venn.project.json` 与 `assets/game.json` 都指向
`scenes/tutorial_house/first_person_start.json` —— 一打开就是那间封闭小屋：
门在身后、桌子在正前方、屋顶灯在头顶。八种材质（大理石 / 木地板 / 木椅 /
白灰泥 / 水泥 / 黄褐木门 / 金属把手 / 灯罩）连同贴图一起拷进工程，
可以直接在材质编辑器里打开改参数，不依赖引擎安装目录。`GameStart` 的
`fovFirst` 在这份场景里显式写成了 **55**（与案例截图同一视角），下面说的
"默认 80"是其它场景不写这个字段时的引擎默认值。

想回到原来的小镇起点：在编辑器里打开 `assets/scenes/main.json` 即可，那份
场景仍然随第一人称模板一起发布。

'''
FP_VIEW_SECTION = '''\
## 视角与眼位（对标 UE5 的 FirstPerson 模板）

这一版的第一人称不是"相机贴脸"，四条口径都对着 UE 的源码走：

| UE 里的东西 | 这里对应 |
|---|---|
| `ACharacter::GetActorEyesViewPoint` 用 `GetMesh()->GetSocketLocation("head")` | 眼位 = 骨架 **head 骨**在世界里的位置，不是"脚 + 一个常数" |
| socket 的**相对变换**（美术在骨架资产里摆的那 4~5 cm） | Inspector ▸ `GameStart` ▸ **Eye offset**（米，玩家局部轴） |
| `bUsePawnControlRotation` | 相机朝向**永远来自输入**，只借骨骼的位置。头骨怎么转都不甩镜头 |
| `bOwnerNoSee` + `bCastHiddenShadow` | 第一人称看不见自己的身体，**但影子还在** —— 低头能看见自己的影子 |
| `SetViewTargetWithBlend(..., BlendTime)` | 换视角是一段平滑过渡（`View blend`，0 = 硬切） |

五个参数都在场景里 `GameStart` 的 Inspector 段：

- **Eye bone** —— 眼位骨名（默认 `head`；匹配不分大小写、允许 `mixamorig:` 前缀，会跳过 `Head_end`/`*_tip` 这类末端辅助骨）
- **Eye offset** —— 相对头骨的偏移。头骨在**颅底**，眼睛还在它上方几厘米，这段差要作者给（UE 里就是 socket）
- **First person FOV** —— 默认 80（UE 模板用 90；80 边缘拉伸小一点）
- **Hide own body in first person** —— 就是 `bOwnerNoSee`
- **View blend** —— 换视角过渡时长，默认 0.22 s

⚠ 这些都是**出生配置**：改完要重新 Play 才生效。第一人称的镜头**每帧**
跟着头骨走，但过了一道阻尼（`0.045 s`）—— 呼吸和迈步带来的那点抖动
不会 1:1 放大到全屏，否则看久了会晕。

## 身体为什么不跟着移动转（`bUseControllerRotationYaw`）

UE 的两个角色模板在这一点上**互斥**，别把第三人称的手感搬过来：

| | 第三人称（`third_person`） | 第一人称（本模板） |
|---|---|---|
| 角色 yaw | 跟**移动方向**转（`bOrientRotationToMovement`） | 跟**控制器**转（`bUseControllerRotationYaw`） |
| 按 `A` 侧步时 | 人会转过去朝左走 | 人不转，横着走 |
| 引擎里的开关 | `orientToMovement = true` | `orientToMovement = false` |

这个不只是手感偏好，是**几何后果**：第一人称的眼位挂在 `head` 骨上，头骨
不在身体中线上（侧偏约 9 cm）。要是身体跟着移动方向转，侧步时头骨会绕中线
横移那 9 cm，配 80° 视场就是整个画面平移一下 —— 那才是"第一人称发晃"的
真实来源，跟镜头阻尼没关系。

切到第三人称时引擎会自动把 `orientToMovement` 打开，切回来再关掉，
这个覆盖写在做视角切换的那一处（`ViewMode`）。想自己改就改
`assets/game.json` 的 `player.orientToMovement`。

## 动画怎么动

**这个模板默认没有角色模型** —— 第一人称看不见自己，出厂就是胶囊占位体
（`assets/game.json` 里没有 `player` 块，`assets/models/` 下也没有角色资产）。
身体虽然看不见，但**影子还在**，所以一旦你给它挂上模型就会露馅。

想让影子有个人形，`Edit ▸ Project Settings...` → **Player** 段 →
`Pick...` 挑一个模型（`.vmesh` / `.glb` / `.gltf` / `.fbx` 都行）。
挂上之后就与第三人称共用同一套四态 + 空中三态，四条口径完全一致：

- **地面 `Idle ↔ Walk ↔ Run` 是混合的**（等价 `UBlendSpace1D` / `BS_Locomotion`），
  按速度在相邻两段间线性加权。硬切是两个完整姿势整身平均，两条腿各走各的
  相位，看起来像腿打结；混合是"3/4 步 + 1/4 步"，还是连续步态。
  分界点是 `blendWalkAt`（默认 1.2 m/s）与 `blendRunAt`（默认 5.0 m/s），
  按**移动速度**放，不是按动画自然步速放。
- **空中分 `Jump` / `Fall` / `Land` 三段，都不循环**。判据只看竖直速度的
  **方向**：离地且 `vz > 0` = `Jump`，离地且 `vz ≤ 0` = `Fall`，
  落地后 `landRecoverSec` 内 = `Land`。
- **身体不跟着移动方向转**（上一节的 `bUseControllerRotationYaw`）。
  这一条挂了模型之后才是"看得见"的：侧步时身体的朝向不变。
- 想退回老的三态硬切做对照：`player.blendSpace` 改成 `false`。

⚠ 挂模型之后如果走路变成滑行，先看片段名对不对得上：`player` 块的
`idleClip` / `walkClip` / `runClip` / `jumpClip`（+ 空中的 `fallClip` /
`landClip`）要写**新模型里真实的 clip 名**。对不上时运行期打
`GAME-ANIM-MISSING`，角色停在上一段动画上。


'''

TP_ANIM_SECTION = '''\
## 动画怎么动（对标 UE5 源码）

地面和空中是两套逻辑，别用一套思路去调。

**地面 `Idle ↔ Walk ↔ Run` 是混合的，不是切换的。** 引擎里没有"Walk 播完播 Run"
这回事，等价于 UE 的 `UBlendSpace1D`（`BS_Locomotion`）：横轴是**移动速度**，
按速度落在**相邻两段**之间做线性加权。差别不在"有没有过渡"，而在过渡期腿在
干什么 —— 硬切是两个完整姿势整身平均（两条腿各走各的相位，看起来像腿打结），
混合空间是"3/4 步 + 1/4 步"，仍然是一个连续步态。

两个数决定它怎么分：

- `blendWalkAt`（默认 1.2 m/s）—— 走满权重对应的速度
- `blendRunAt`（默认 5.0 m/s）—— 跑满权重对应的速度

> 注意这两个数按**移动速度**放，不是按动画的自然步速放。UE 里 Walk@200 是因为
> 它 `MaxWalkSpeed=500`；这里的走路满速是 4.5，所以 `blendWalkAt` 得落在
> 走路区间里，否则一按 `W` 就直接整段落到 Run 上（"人一按 W 就在跑"）。
> 步幅不匹配另外由**步幅匹配**（`strideMatch`）负责，两件事分工，别混。

**空中分三段，都不循环。** 对应 UE 动画蓝图里的三态：

| 段 | 判据 | 循环 |
|---|---|---|
| `Jump` | 离地且竖直速度 **> 0**（还在上升） | 否，只播一遍 |
| `Fall` | 离地且竖直速度 **≤ 0**（开始下落） | 否 |
| `Land` | 落地后 `landRecoverSec`（默认 0.12 s）内 | 否 |

判据只能用竖直速度的**方向**，不能用大小 —— 起跳那一瞬间速度最大但在上升，
抛物线顶点速度为零却已经在下降。

**转身由"移动方向"决定，不是由"相机朝向"（`bOrientRotationToMovement`）。**
按 `W` 往背后跑，角色会以 `rotationRateDeg`（默认 500°/s）匀速转过去；
转的是角色的 yaw，相机不跟着转。这和第一人称是两条互斥的路线 —— 切到第一
人称时引擎会自动把 `orientToMovement` 关掉（详见上面第 5 条）。

想让动画退回老的三态硬切做对照，把 `assets/game.json` 的 `player` 块里
`blendSpace` 改成 `false` 即可（`fadeSeconds` 会重新接管过渡）。

'''

FP_VIEW_ITEM = '''\
4. `V` 键切到第三人称再切回来（`ToggleView`，手柄是 Y），镜头是一段
   **过渡**不是硬切 —— 见下面「视角与眼位」'''

TP_VIEW_ITEM = '''\
5. `V` 键切到第一人称再切回来（`ToggleView`，手柄是 Y）：切过去之后
   身体**看不见了但影子还在**（`bOwnerNoSee` + `bCastHiddenShadow`），
   眼位挂在骨架的 `head` 骨上。五个视角参数都在 `GameStart` 的
   Inspector 段（Eye bone / Eye offset / First person FOV /
   Hide own body / View blend），改完要重新 Play 才生效。
   切过去之后**身体不再跟着移动方向转**（`bUseControllerRotationYaw`
   接管）：侧步时人还是朝前，否则头骨会绕中线横移几厘米，配 80° 视场
   就是画面平移一下'''


def build_readme(kind, spec):
    """README 里的类型名 / 摘要按模板参数化（两种类型各一份）。

    ⚠ 六个占位符必须**全部**替换掉（`{{` 残留会原样出现在新工程的 README
    里）。加新的类型专属段落时，两条分支都要给值 —— 空的也要给。
    """
    text = README_TEMPLATE
    text = text.replace("{{KIND}}", kind)
    text = text.replace("{{LABEL}}", spec["label"])
    text = text.replace("{{SUMMARY}}", spec["summary"])
    text = text.replace("{{SPAWN_LINE}}",
                        FP_SPAWN_LINE if kind == "first_person" else TP_SPAWN_LINE)
    text = text.replace("{{START_PLAY}}",
                        FP_START_PLAY if kind == "first_person" else TP_START_PLAY)
    text = text.replace("{{START_MAIN_LABEL}}",
                        "备用场景" if kind == "first_person" else "初始场景")
    text = text.replace("{{START_ROW}}",
                        FP_START_ROW if kind == "first_person" else TP_START_ROW)
    text = text.replace("{{START_SECTION}}",
                        FP_START_SECTION if kind == "first_person" else "")
    # 2026-11-03：第三人称模板自带可见角色。README 里必须**说清楚它在哪、
    # 怎么换** —— 否则"我的工程里有个黑色小人"会被当成 bug。
    if kind == "third_person":
        text = text.replace(
            "{{PLAYER_SECTION}}",
            "## 你的角色\n\n"
            "出生时引擎会按 `GameStart` 生成玩家，并把 `assets/game.json` 的\n"
            "`player` 块挂上去：模型 `SKM_Manny_Simple.glb` —— UE5 Mannequins\n"
            "的原版骨架与动画（89 根骨、20 段 Unarmed clip），这个模板用其中\n"
            "六段（四段地面 + 空中 `Fall` / `Land`）。**模型在界面上就能换**：\n"
            "`Edit ▸ Project Settings...` → **Player** 段 → 点 `Pick...` 挑\n"
            "`assets/models/` 下的任意 `.vmesh` / `.glb` / `.gltf` / `.fbx`。\n"
            "清空模型 = 回到胶囊占位体。\n\n"
            "六段 clip 名也写在 `player` 块里（`idleClip` / `walkClip` /\n"
            "`runClip` / `jumpClip` / `fallClip` / `landClip`）。换成别的\n"
            "模型时**这六行要一起改** —— 对不上时运行期会打\n"
            "`GAME-ANIM-MISSING`，角色停在上一段动画上（不崩，但走路变滑行）。\n\n"
            "⚠ 这份 glb 有 28.7 MB：UE 的 glTF 导出把 27.6 万个顶点拆成了\n"
            "每三角形 3 个，体积九成是这个。在意体积就换自己的轻量模型。\n\n")
        text = text.replace(
            "{{PLAYER_PLAY}}",
            "4. **你能看见自己**：这个工程带了一个角色模型 + 走路动画\n"
            "   （见下面的「你的角色」一节）\n")
        text = text.replace(
            "{{PLAYER_ROW}}",
            "| `assets/models/characters/SKM_Manny_Simple.glb` | 玩家角色"
            "（UE5 Mannequins：89 骨 / 20 clip，`player` 块里用其中 6 段） |\n")
        text = text.replace("{{VIEW_ITEM}}", TP_VIEW_ITEM)
        text = text.replace("{{VIEW_SECTION}}", "")
        text = text.replace("{{ANIM_SECTION}}", TP_ANIM_SECTION)
    else:
        text = text.replace("{{PLAYER_SECTION}}", "")
        text = text.replace("{{PLAYER_PLAY}}", "")
        # ⚠ 结尾**不能**带换行：模板里 `{{PLAYER_ROW}}` 与下一行表格行是
        #   同一行（见 README_TEMPLATE）—— 补换行会把表格切成两截。
        text = text.replace("{{PLAYER_ROW}}", "")
        text = text.replace("{{VIEW_ITEM}}", FP_VIEW_ITEM)
        text = text.replace("{{VIEW_SECTION}}", FP_VIEW_SECTION)
        text = text.replace("{{ANIM_SECTION}}", "")
    assert "{{" not in text, "README 里还有没替换的占位符: " + \
        text[text.index("{{"):text.index("{{") + 40]
    return text


# ============================================================
# 写盘（确定性）
# ============================================================
def dump_json(obj):
    return json.dumps(obj, ensure_ascii=False, indent=2) + "\n"


def read_repo_text(rel):
    """读仓库里的一个文本资产（相对仓库根）。

    ⚠ 模板**生成**时依赖它，所以 `--check` 也会跟着它变 —— 这正是想要的：
    改了 `assets/animators/humanoid.anim.json` 之后，模板里那份旧拷贝
    必须被判成漂移，而不是两边各自安静地活着。
    """
    here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    with open(os.path.join(here, rel), "r", encoding="utf-8",
              newline="") as f:
        return f.read()


def write_text(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    # newline="\n"：Windows 上也不要 CRLF，否则同一份模板在两台机器上
    # 生成出的字节不同，`--check` 会假报"漂移"。
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)


def generate_texts():
    """返回 {相对路径: 文本}。生成与校验共用这一份，**不会漂移**。"""
    files = {}
    for kind, spec in TYPES.items():
        base = kind
        files[base + "/template.json"] = dump_json(build_template_json(kind, spec))
        # 初始场景 = 二次元小镇（2026-11-01 起）。`terrain.json` 是原来那张
        # 空地形场景，降级成普通场景保留（地形特性的夹具 + 用法样例）。
        files[base + "/assets/scenes/main.json"] = dump_json(build_scene(kind, spec))
        files[base + "/assets/scenes/terrain.json"] = \
            dump_json(build_terrain_scene(kind, spec))
        if kind == "first_person":
            # 小屋起始场景与其 8 个材质是**文本资产**：读仓库生成物原样拷入。
            # 源文件由 gen_material_editor_house_demo.py 产出，避免两处漂移。
            files[base + "/" + HOUSE_START_SCENE_REL] = read_repo_text(
                HOUSE_START_SCENE_REL).replace("\r\n", "\n")
            for name in HOUSE_MATERIALS:
                rel = HOUSE_MATERIAL_DIR_REL + "/" + name
                files[base + "/" + rel] = read_repo_text(rel).replace("\r\n", "\n")
        files[base + "/assets/game.json"] = dump_json(build_game_json(kind, spec))
        files[base + "/config/render.json"] = "{}\n"
        # ⚠ 两个类型的脚本内容**逐字相同**（差异在场景的 player/camera 段）：
        #   玩法不该因为"第一人称"就分叉成两份要各自维护的源码。
        files[base + "/assets/scripts/main.vks"] = MAIN_VKS
        # pickup/portal 两份脚本保留：它们是"脚本能干什么"的示例，新建工程
        # 里没引用（场景里已经没有光球/传送门），想抄请自行挂到实体上。
        files[base + "/assets/scripts/pickup.vks"] = PICKUP_VKS
        files[base + "/assets/scripts/portal.vks"] = PORTAL_VKS
        # 地形（新工程自带一整块土黄地面）+ 它的默认材质
        files[base + "/assets/terrain/ground/terrain.vterrain"] = \
            dump_json(build_terrain_json())
        files[base + "/assets/materials/template_ground.vmat"] = \
            dump_json(TEMPLATE_GROUND_MAT)
        # 2026-11-07：这里原本会原样搬一份 `animators/humanoid.anim.json`。
        # 现在模板不挂状态机了（走硬编码四态 + UE clip 名），所以没有
        # 动画器要搬 —— 少了"模板里的状态机"与"仓库里的状态机"各自漂移
        # 这个老问题。
        files[base + "/README.md"] = build_readme(kind, spec)
    return files


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true",
                    help="只校验 templates/ 与脚本是否一致，不写盘")
    args = ap.parse_args()

    files = generate_texts()
    drift = []
    written = 0
    for rel, text in sorted(files.items()):
        abs_path = os.path.join(OUT_ROOT, rel)
        exists = os.path.isfile(abs_path)
        old = None
        if exists:
            with open(abs_path, "r", encoding="utf-8", newline="") as f:
                old = f.read()
            # ⚠ `core.autocrlf=true` 时 `git checkout` 往工作区写的是 CRLF，
            # 而本脚本一律写 LF（见 write_text 的理由）。不归一化的话，
            # 一次全新 checkout 之后 `--check` 会把**每个**文件都报成漂移，
            # 于是这条门禁自动变成"永远红"，谁也不再信它。
            old = old.replace("\r\n", "\n")
        if old == text:
            continue
        if args.check:
            drift.append(rel)
        else:
            write_text(abs_path, text)
            written += 1

    # ---- 角色模型（二进制，与地形同一条理由不进 generate_texts）----
    # ⚠ 拷的是**跑得起来的成品**，不是"给美术二次编辑的源文件"。
    #   `.glb` 与 `.vmesh` 都满足这一点；`.fbx` 也行，但会走 ufbx 现解析。
    src_rel = PLAYER_MODEL_REL
    dst_rel = player_model_template_rel()
    if args.check:
        # 二进制没法逐字节比对（28 MB 读进内存只为报个漂移不值当），
        # 只校验"该有的在、该没的不在"。
        if not os.path.isfile(os.path.join(OUT_ROOT, "third_person", dst_rel)):
            drift.append("third_person/" + dst_rel + " (missing)")
    else:
        src = os.path.join(REPO_ROOT, src_rel)
        if os.path.isfile(src):
            p = os.path.join(OUT_ROOT, "third_person", dst_rel)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            shutil.copyfile(src, p)
        else:
            print("⚠ 缺少角色模型源文件: " + src_rel, file=sys.stderr)

    # ---- 小屋贴图（二进制，与第一人称起始场景配套）----
    # 8 张 512×512 PNG 总量很小，--check 也逐字节比对：贴图悄悄换掉而
    # .vmat 没动时，画面会变但模板校验不该装作没看见。
    for name in HOUSE_TEXTURES:
        src = os.path.join(REPO_ROOT, HOUSE_TEXTURE_DIR_REL, name)
        dst = os.path.join(OUT_ROOT, "first_person", HOUSE_TEXTURE_DIR_REL, name)
        if args.check:
            if not (os.path.isfile(src) and os.path.isfile(dst)):
                drift.append("first_person/" + HOUSE_TEXTURE_DIR_REL + "/" +
                             name + " (missing)")
            elif open(src, "rb").read() != open(dst, "rb").read():
                drift.append("first_person/" + HOUSE_TEXTURE_DIR_REL + "/" +
                             name + " (bytes differ)")
        elif os.path.isfile(src):
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            shutil.copyfile(src, dst)
        else:
            print("⚠ 缺少小屋贴图源文件: " + src, file=sys.stderr)

    # ---- 清掉"上一版生成过、这一版不再生成"的文件 ----
    # ⚠ 必须清：`createFromTemplate` 是 `copyTree(模板目录)` —— **整目录**
    #   拷进新工程，不是在清单里挑。留着旧模型的话，每个新工程都会多背
    #   一份 4.3 MB 的 Mixamo 角色；而留着 `humanoid.anim.json` 更糟 ——
    #   它的 clip 名（Idle/Walk/Run/Jump）对新模型一个都命中不了。
    stale_removed = []
    for stale in STALE_TEMPLATE_FILES:
        p = os.path.join(OUT_ROOT, stale)
        if args.check:
            if os.path.exists(p):
                drift.append(stale + " (stale)")
        elif os.path.exists(p):
            os.remove(p)
            print("removed stale " + stale)
            stale_removed.append(stale)

    if stale_removed:
        # `copy_directory` 只增不减（见 CMakeLists 的注释），所以这里必须
        # 提醒一句 —— 不清 goal 目录的话，新建工程还是会把旧资产拷进去。
        print("⚠ 这些文件必须从 <build>/bin/templates/ 里一并删掉，否则新建"
              "工程仍会拷到它们：")
        for s in stale_removed:
            print("    " + os.path.join("build", "bin", "templates", s))

    # ---- 地形二进制（不进 generate_texts：`--check` 走的是文本比对）----
    if not args.check:
        height, splat = build_terrain_bytes()
        albedo, normal = build_ground_textures()
        for kind in TYPES:
            for name, data in (("height.r32", height),
                               ("splat.rgba8", splat)):
                p = os.path.join(OUT_ROOT, kind, "assets", "terrain",
                                 "ground", name)
                os.makedirs(os.path.dirname(p), exist_ok=True)
                with open(p, "wb") as f:
                    f.write(data)
            for name, data in (("template_ground_albedo.png", albedo),
                               ("template_ground_normal.png", normal)):
                p = os.path.join(OUT_ROOT, kind, "assets", "textures", name)
                os.makedirs(os.path.dirname(p), exist_ok=True)
                with open(p, "wb") as f:
                    f.write(data)

    if args.check:
        if drift:
            print("TEMPLATES-DRIFT %d file(s) differ from gen_templates.py:"
                  % len(drift))
            for d in drift:
                print("  " + d)
            print("结果: FAIL: templates/ 与 gen_templates.py 不一致")
            return 1
        print("TEMPLATES-CHECK ok files=%d" % len(files))
        print("结果: PASS")
        return 0

    print("TEMPLATES-GEN written=%d total=%d root=%s"
          % (written, len(files), OUT_ROOT))
    for kind in TYPES:
        print("  %-14s -> %s" % (kind, os.path.join(OUT_ROOT, kind)))
    print("结果: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
