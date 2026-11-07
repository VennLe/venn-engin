"""把 20 段 Unarmed 动画逐个导出成 glb（每个自带网格，合并时只取动画）。

为什么不用 FBX：FBX 动画导出本身没问题，但**网格**导不出来（UE 5.8 的
`SkeletalMeshExporterFBX` 断言 MeshObject）。glTF 这条路能同时拿到网格、
蒙皮、骨架和动画，于是合并脚本只搬运 animations，网格取 Manny 的那一份。
"""
import os
import unreal

OUT_DIR = "E:/code/cpp/venn-engin/assets/ue/mannequin/raw"
BASE = "/Game/Characters/Mannequins/Anims/Unarmed"

ANIMS = [BASE + "/MM_Idle"]
for d in ("Fwd", "Fwd_Left", "Left", "Bwd_Left", "Bwd", "Bwd_Right",
          "Right", "Fwd_Right"):
    ANIMS.append(BASE + "/Walk/MF_Unarmed_Walk_" + d)
for d in ("Fwd", "Fwd_Left", "Left", "Bwd_Left", "Bwd", "Bwd_Right",
          "Right", "Fwd_Right"):
    ANIMS.append(BASE + "/Jog/MF_Unarmed_Jog_" + d)
ANIMS += [BASE + "/Jump/MM_Jump", BASE + "/Jump/MM_Fall_Loop",
          BASE + "/Jump/MM_Land"]

lines = []


def log(*a):
    s = " ".join(str(x) for x in a)
    lines.append(s)
    print(s)


def opts():
    o = unreal.GLTFExportOptions()
    for k, v in (("export_animation_sequences", True),
                 ("export_vertex_skin_weights", True),
                 ("export_morph_targets", False),
                 ("export_source_model", True),
                 ("use_mesh_quantization", False)):
        try:
            o.set_editor_property(k, v)
        except Exception as e:                                # noqa: BLE001
            log("opt_fail", k, repr(e))
    return o


ok = 0
try:
    os.makedirs(OUT_DIR, exist_ok=True)
    for path in ANIMS:
        name = path.rsplit("/", 1)[-1]
        dst = os.path.join(OUT_DIR, name + ".glb")
        obj = unreal.load_asset(path)
        if not obj:
            log("MISS", name)
            continue
        try:
            unreal.GLTFExporter.export_to_gltf(obj, dst, opts(), [])
            size = os.path.getsize(dst) if os.path.exists(dst) else 0
            log("export", name, "bytes=%d" % size)
            if size:
                ok += 1
        except Exception as e:                                # noqa: BLE001
            log("EXC", name, repr(e))
    log("summary ok=%d total=%d" % (ok, len(ANIMS)))
finally:
    with open(os.path.join(OUT_DIR, "_gltf_anims_report.txt"), "w",
              encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
