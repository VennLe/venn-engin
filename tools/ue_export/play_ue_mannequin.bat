@echo off
rem ============================================================
rem  UE5 Mannequin demo: run the third-person character on the
rem  REAL UE assets (89 joints / 20 Unarmed clips).
rem
rem  Kept as an opt-in launcher instead of editing assets/game.json:
rem  game.json is the factory config, and changing it turns
rem  verify_player_character (V7/V7b) and verify_gameplay's entry
rem  count red -- those cases are pinned to the old default.
rem  See docs/ue_asset_export.md section 7 (Chinese).
rem
rem  NOTE: this file is intentionally ASCII-only. cmd.exe parses
rem  batch files in the console codepage (GBK here), so Chinese
rem  comments get garbled and the parser then trips over them.
rem
rem  Usage: build first, then double-click this file.
rem      cmake --build build --target VennRuntime
rem ============================================================

set MYVK_RUNTIME_SCENE=scenes/ue_mannequin.json
set MYVK_RUNTIME_PLAYER_MODEL=ue/mannequin/SKM_Manny_Simple.glb
set MYVK_RUNTIME_CONTROLLER=animators/mannequin_unarmed.anim.json

rem To pin one specific clip, drop the "rem " below and rename.
rem Available names are in the MODEL-CLIPS log line (20 clips).
rem set MYVK_RUNTIME_PLAYER_CLIP=MF_Unarmed_Walk_Fwd

cd /d "%~dp0..\..\build\bin"
if not exist Game.exe (
    echo [x] build\bin\Game.exe not found. Build it first:
    echo     cmake --build build --target VennRuntime
    pause
    exit /b 1
)
Game.exe %*
