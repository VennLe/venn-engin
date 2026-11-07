"""用 glTF 导出 SKM_Manny_Simple（带骨架、蒙皮、形态目标、动画）。

为什么不用 FBX：UE 5.8 的 `SkeletalMeshExporterFBX` 在命令行/无窗口下会断言
`MeshObject`（`SkinnedMeshComponent.cpp:4987`），网格一个字节也导不出来。
glTF 导出器走的是纯数据路径，不需要 SkinnedMeshComponent。
"""
import os
import unreal

OUT_DIR = "E:/code/cpp/venn-engin/assets/ue/mannequin/raw"
MESH = "/Game/Characters/Mannequins/Meshes/SKM_Manny_Simple"
DST = os.path.join(OUT_DIR, "SKM_Manny_Simple.glb")

lines = []


def log(*a):
    s = " ".join(str(x) for x in a)
    lines.append(s)
    print(s)


def main():
    os.makedirs(OUT_DIR, exist_ok=True)
    mesh = unreal.load_asset(MESH)
    if not mesh:
        log("MISS", MESH)
        return
    opts = unreal.GLTFExportOptions()
    for k, v in (("export_animation_sequences", True),
                 ("export_vertex_skin_weights", True),
                 ("export_morph_targets", True),
                 ("export_source_model", True),
                 ("export_preview_mesh", False),
                 ("use_mesh_quantization", False)):
        try:
            opts.set_editor_property(k, v)
        except Exception as e:                                # noqa: BLE001
            log("opt_fail", k, repr(e))
    # 签名是 (object, file_path, options, selected_actors)。
    ok = unreal.GLTFExporter.export_to_gltf(mesh, DST, opts, [])
    size = os.path.getsize(DST) if os.path.exists(DST) else 0
    log("export glb ok=%s bytes=%d" % (ok, size))


try:
    main()
except Exception as e:                                        # noqa: BLE001
    log("EXC", repr(e))
finally:
    with open(os.path.join(OUT_DIR, "_gltf_report.txt"), "w",
              encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
