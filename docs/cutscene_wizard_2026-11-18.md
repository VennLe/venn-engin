# 过场一键装配向导（Cutscene Wizard）· 2026-11-18

> 需求起点：开发者原话 —— "`.json` 文件需要自己去写显得太繁琐，可否实现自动装配"。
> 落地形态经确认选择 **编辑器一键向导**：选模板、填主体、写两句台词，点一下按钮
> 就把 Director / 相机 / `.seq.json` / `.dlg.json` 全部装好，全程不碰 JSON 与命令行。

代码：

* `engine/sequence/CutsceneRecipe.h` —— 配方数据层（header-only，纯数学 + 自检）
* `editor/CutsceneWizardWindow.{h,cpp}` —— 编辑器面板（View/Window 菜单 + 底栏托盘）
* `editor/EditorApp.{h,cpp}` / `editor/EditorContext.h` —— 面板注册 + 一次性请求
* `editor/main.cpp` —— `cutrecipe` 自检套件
* `tools/verify_cutscene_wizard.py` —— 端到端验收（走真入口，不进 DEFAULT）

---

## 0 · 一句话

**在场景里选中主体（角色），打开 Cutscene wizard，选一个镜头模板、写两句台词，点
「Assemble cutscene」—— 时间轴、台词、导演空物体和相机实体全部生成并存档，按 Play
就能看。**

---

## 1 · 30 秒上手

| 步 | 做什么 | 在哪 |
|---|---|---|
| ① | 打开任意场景（如 `assets/scenes/anime_town.json`） | Content 面板双击 |
| ② | 选中要拍的角色 | Hierarchy / 视口点选 |
| ③ | **View / Window ▸ Authoring ▸ Cutscene wizard** | 或底栏 `+` 托盘勾选 |
| ④ | 填资产名 `opening`，选模板 `Orbit · 环绕展示` | 表单 |
| ⑤ | 点 **From selection** 抓主体位置与朝向 | 表单 |
| ⑥ | 在台词框写两句，点 **Assemble cutscene** | 表单 |
| ⑦ | 按 **Play** | 相机自动接管，到点出字幕 |

产物：

```text
assets/sequences/opening.seq.json   # 相机关键帧 + Fade/Line/Music 事件
assets/dialogues/opening.dlg.json   # 台词骨架（id=l1,l2...）
场景新增：Director_opening（Sequencer+Dialogue 组件）
          CutsceneCam_opening（Camera 组件，已反解好机位）
```

自动化入口（与 Timeline editor 同一条请求链）：

```bash
MYVK_EDITOR_CUTWIZ=opening \
MYVK_EDITOR_CUTWIZ_SCRIPT=assemble \
MYVK_FRAMES=120 build/bin/Editor.exe
```

`MYVK_EDITOR_CUTWIZ_SCRIPT` 只认 `assemble` / `preview`，且**只跑一次**（与
`MYVK_EDITOR_TLED_SCRIPT` 同一纪律）。注入文本用 ASCII。

---

## 2 · 五种镜头模板

| 模板 | 关键帧 | 机位语义 | 适用 |
|---|---|---|---|
| `Establish` | 4 | 远景高位 → 推近降到胸口，FOV 收窄 | 开场引子 |
| `Orbit` | 5 | 绕主体 -60° → +60°，匀速 | 角色展示 |
| `TwoShot` | 3 + 2 marker | 两台实体机位半程硬切（正反打） | 对话对切 |
| `Locked` | 1 | 固定机位，正前方胸口高 | 单人对白 |
| `CraneUp` | 3 | 低机位贴身 → 升高拉远，FOV 放开 | 段落收尾 |

每个模板都产：

* `camera[]`：按 `t` 升序，显式 `duration`，每帧带 `ease`
* `events[]`：`Fade in(t=0)` + `Line(t=40%, 仅有台词时)` + `Music(t=65%, 仅有音乐时)` + `Fade out(t=duration-0.2)`
* `DialogueAsset`：`l1 → l2 → ...` 串好，最后一句结束

---

## 3 · 机位反解：为什么它不是"随便算个 yaw"

引擎约定（`engine/scene/CameraSystem.cpp::poseFromWorld`）：

```text
forward = (-cos(pitch)·cos(yaw), +cos(pitch)·sin(yaw), -sin(pitch))
yaw     = atan2(fwd.y, -fwd.x)
pitch   = asin(-fwd.z)        # 正 = 相机在上方俯视
```

配方从"以主体为心、方位角 az、半径 r、高度 h"算出相机位置，再反解 yaw/pitch：

```cpp
const glm::vec3 f = glm::normalize(target - cam);
k.yaw   = std::atan2(f.y, -f.x);
k.pitch = std::asin(std::clamp(-f.z, -1.0f, 1.0f));
```

⚠ 千万别用常见 FPS 那套 `yaw=atan2(dx, dz)`：那样生成的资产在编辑器里看着对、
进 Play 差 90°，两边各自自洽、没有日志能看出来。自检的 **look-at 点积 ≥ 0.999**
断言钉的就是这一条。

---

## 4 · 写盘与场景接线（走的都是既有正路）

1. `m_ctx.structuralEdit()` 包裹建实体 + 挂组件 —— 一次 Ctrl+Z 全撤。
2. `sequence::saveSequence()` / `dialogue::saveDialogue()` —— 临时文件 + rename，
   失败 `err` 是人话；路径相对 `assets/`。
3. 编辑器从 `build/bin` 启动，`resolveAssetPath` 把文件写进 `build/bin/assets/`，
   Game.exe 下次启动就能读到。**要进版本库需手工拷回源树 `assets/`**
   （P2 字体同步踩过同一个坑；这是已知边界，不是 bug）。
4. `scene::saveScene()` 落场景，组件 `path` / `priority` / 机位 rotation 全部写盘。
5. `TwoShot` 的两条 `shots[]` marker 用 `ecs::guidToHex(w.guid(cam))` 绑实体 guid。

---

## 5 · 验收

```bash
# 数据层自检（无窗口）
build/bin/Editor.exe --selftest=cutrecipe
#   → RECIPE-TOTAL pass=78 fail=0 presets=5

# 端到端（真开面板 + 真装配 + 真写盘）
/c/Users/v_lweiili/.workbuddy/binaries/python/envs/default/Scripts/python.exe \
  tools/verify_cutscene_wizard.py
#   → CUTWIZ-TOTAL pass=19 fail=0
```

静态闸门（本轮已跑）：

```text
check_font_coverage.py       FONTCOV-TOTAL pass=15 fail=0
verify_i18n_coverage.py      结果 PASS（新增词条全部有中文）
check_regression_map.py      结果 PASS
```

---

## 6 · 明确没做（别照着试）

* **没有实时预览装配结果**：`preview` 只打印关键帧/事件计数，不出画面。要看运镜
  仍按 Play，或到 Timeline editor 拖播放头。
* **没有把成品资产自动拷回源树**：只写 `build/bin/assets/`，跨 clean build 需手工拷。
* **没有撤销写盘**：Ctrl+Z 只撤场景实体；已写出的 `.seq.json` / `.dlg.json` 不会删。
* **台词是骨架**：speaker 留空、无选项/无语音，要在 Script editor 里补。
* **没有视口里拖关键帧**：模板机位是参数化的，精细调整仍回 Timeline editor。
* **没跑全量回归**：196 例 `DEFAULT` 清单未改；改动前权威结论仍是
  `149 PASS / 47 FAIL / 0 SKIP / 0 TIMEOUT`。本轮只跑专项 + 静态闸门。

---

## 7 · 证据索引

| 项 | 位置 |
|---|---|
| 构建日志 | `E:/code/cpp/_venn_verify/_regression/cutscene_wizard_build*.log` |
| 配方自检 | `RECIPE-TOTAL`（`Editor.exe --selftest=cutrecipe`） |
| 端到端 | `CUTWIZ-TOTAL`（`tools/verify_cutscene_wizard.py`） |
| 装配日志 | `CUTWIZ-ASSEMBLE name=... preset=... keys=... events=... cams=...` |
| 面板锚点 | `CUTWIZ-WIN` / `CUTWIZ-NAME` / `CUTWIZ-ASSEMBLE-BTN` |
| 回归映射 | `tools/run_regression.py` 的 `TRIGGERS["verify_cutscene_wizard"]` |
