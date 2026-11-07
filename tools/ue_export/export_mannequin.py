"""把 UE Mannequins 的骨骼与 Unarmed 动画导出成 FBX。

在 UE 5.8 命令行里跑：
  UnrealEditor-Cmd.exe UE_Basics.uproject -run=pythonscript \\
    -script=".../export_mannequin.py" -unattended -nosplash -nullrhi \\
    -stdout -nopause -EnablePlugins=PythonScriptPlugin

产物落在 OUT_DIR，文件名 = 资产名 + .fbx。
结果写 OUT_DIR/_export_report.txt（UE 的 print 不进 stdout，这条踩过）。
"""
import os
import unreal

OUT_DIR = "E:/code/cpp/venn-engin/assets/ue/mannequin/raw"

# 网格导出需要 SkinnedMeshComponent 有 MeshObject，而 `-nullrhi` 下没有渲染
# 资源，`SkeletalMeshExporterFBX` 会断言在 `SkinnedMeshComponent.cpp:4987`。
# 用 `UE_EXPORT_MESH=0` 跳过（本工程只要骨骼与动画）。
MESHES = (
    ["/Game/Characters/Mannequins/Meshes/SKM_Manny_Simple"]
    if os.environ.get("UE_EXPORT_MESH", "1") != "0" else []
)

BASE = "/Game/Characters/Mannequins/Anims/Unarmed"
ANIMS = [
    BASE + "/MM_Idle",
    BASE + "/Jump/MM_Jump",
    BASE + "/Jump/MM_Fall_Loop",
    BASE + "/Jump/MM_Land",
]
for d in ("Fwd", "Fwd_Left", "Left", "Bwd_Left", "Bwd", "Bwd_Right",
          "Right", "Fwd_Right"):
    ANIMS.append(BASE + "/Walk/MF_Unarmed_Walk_" + d)
    ANIMS.append(BASE + "/Jog/MF_Unarmed_Jog_" + d)

if os.environ.get("UE_EXPORT_ANIM", "1") == "0":
    ANIMS = []

_lines = []


def log(*a):
    s = " ".join(str(x) for x in a)
    _lines.append("UE-EXPORT " + s)
    print("UE-EXPORT", s)


def export_one(path, exporter_cls):
    obj = unreal.load_asset(path)
    if not obj:
        log("MISS", path)
        return False
    name = path.rsplit("/", 1)[-1]
    dst = os.path.join(OUT_DIR, name + ".fbx")
    task = unreal.AssetExportTask()
    task.set_editor_property("object", obj)
    task.set_editor_property("filename", dst)
    task.set_editor_property("automated", True)
    task.set_editor_property("replace_identical", True)
    task.set_editor_property("prompt", False)
    if exporter_cls is not None:
        task.set_editor_property("exporter", exporter_cls())
    ok = unreal.Exporter.run_asset_export_task(task)
    size = os.path.getsize(dst) if os.path.exists(dst) else 0
    log("export", name, "ok=%s" % ok, "bytes=%d" % size)
    return bool(ok) and size > 0


def main():
    os.makedirs(OUT_DIR, exist_ok=True)
    ok = 0
    total = 0
    try:
        for p in MESHES:
            total += 1
            if export_one(p, unreal.SkeletalMeshExporterFBX):
                ok += 1
        for p in ANIMS:
            total += 1
            if export_one(p, unreal.AnimSequenceExporterFBX):
                ok += 1
        log("summary ok=%d total=%d" % (ok, total))
    finally:
        with open(os.path.join(OUT_DIR, "_export_report.txt"), "w",
                  encoding="utf-8") as f:
            f.write("\n".join(_lines) + "\n")


main()
