#pragma once
// ============================================================
// editor/CutsceneWizardWindow —— 过场一键装配向导
//
// 对应 docs/cutscene_sequencer.md §10「不想手写 JSON」的下一步：
// 选模板 + 填主体位置 + 写两句台词 → 一键产出可直接 Play 的完整过场。
//
// 它做的事（全部走引擎既有链路，不另起炉灶）：
//   1. recipe::build()            数据层翻译成关键帧 / 事件 / 台词骨架
//   2. m_ctx.structuralEdit()     建 Director + 相机实体（可 Ctrl+Z）
//   3. sequence::saveSequence()   写 .seq.json（临时文件 + rename）
//      dialogue::saveDialogue()   写 .dlg.json
//   4. 填组件 path / 机位 guid，保存场景
//
// ⚠ 写盘路径相对 assets/（"sequences/xxx.seq.json"），由 resolveAssetPath
//   决定落到哪 —— 编辑器从 build/bin 启动，所以直接写进 build/bin/assets，
//   Game.exe 下一次启动就能读到（见 docs 的"面板写出去的那份就是 Game
//   读到的那份"纪律）。要进版本库需手工把文件也拷回源树 assets/。
// ============================================================

#include "sequence/CutsceneRecipe.h"

#include <string>
#include <vector>

namespace editor {

class EditorContext;

class CutsceneWizardWindow {
  public:
    explicit CutsceneWizardWindow(EditorContext& ctx);

    void draw(bool& open);
    bool isOpen() const { return m_open; }
    void close();

    // 自动化入口（与 MYVK_EDITOR_TLED 同一条请求链）：打开并预填资产名。
    void open(const std::string& name);

    // 供编辑器命令表 / 自动化调用：直接执行一键装配，不经过 UI。
    // 返回 0 = 成功；非 0 = 失败（err 是人话）。
    int assemble(std::string& err);

    // 注入脚本钩子使用的动作名（只跑一次）：assemble / preview。
    void runInjectedScript();

  private:
    void drawForm();
    void drawResult();
    void captureSelection();
    void preview();

    EditorContext& m_ctx;
    bool m_open = false;
    bool m_injected = false;

    // ---- 表单 ----
    std::string m_name;
    int m_preset = 0;
    float m_duration = 8.0f;
    float m_fov = 45.0f;
    float m_radius = 5.0f;
    float m_subjectX = 0.0f;
    float m_subjectY = 0.0f;
    float m_subjectZ = 0.9f;
    float m_facingDeg = 0.0f;
    std::vector<std::string> m_lines;
    std::string m_music;
    bool m_createRig = true;

    // ---- 结果 ----
    std::string m_lastSeqPath;
    std::string m_lastDlgPath;
    std::string m_lastError;
    int m_lastKeys = 0;
    int m_lastEvents = 0;
    bool m_lastOk = false;

    // 文本缓冲（ImGui InputText 用）
    char m_nameBuf[128] = {};
    char m_lineBuf[512] = {};
    char m_musicBuf[128] = {};
};

} // namespace editor
