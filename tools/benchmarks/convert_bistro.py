"""Blender-side conversion of a Bistro FBX scene to glTF.

Run through Blender, not the system Python:

    blender.exe --background --factory-startup --python convert_bistro.py -- \
        --fbx BistroExterior.fbx --out BistroExterior.gltf
"""

import argparse
import os
import sys

import bpy


def main() -> int:
    argv = sys.argv
    if "--" in argv:
        argv = argv[argv.index("--") + 1:]
    else:
        argv = []
    parser = argparse.ArgumentParser()
    parser.add_argument("--fbx", required=True)
    parser.add_argument("--out", required=True)
    # Blender's glTF exporter supports AUTO/JPEG/WEBP/NONE; AUTO keeps PNG where needed.
    parser.add_argument("--image-format", default="AUTO", choices=["AUTO", "JPEG", "WEBP", "NONE"])
    args = parser.parse_args(argv)

    source = os.path.abspath(args.fbx)
    target = os.path.abspath(args.out)
    if not os.path.isfile(source):
        print(f"missing FBX: {source}", file=sys.stderr)
        return 1
    os.makedirs(os.path.dirname(target), exist_ok=True)

    bpy.ops.wm.read_factory_settings(use_empty=True)
    print(f"importing {source}", flush=True)
    bpy.ops.import_scene.fbx(filepath=source, use_custom_normals=True)

    objects = [obj for obj in bpy.context.scene.objects if obj.type == "MESH"]
    for obj in objects:
        obj.data.calc_loop_triangles()
    triangles = sum(len(obj.data.loop_triangles) for obj in objects)
    print(f"imported {len(objects)} meshes, {triangles} triangles", flush=True)
    if not objects:
        print("the FBX contained no mesh objects", file=sys.stderr)
        return 1

    print(f"exporting {target}", flush=True)
    bpy.ops.export_scene.gltf(
        filepath=target,
        export_format="GLTF_SEPARATE",
        export_apply=True,
        export_texcoords=True,
        export_normals=True,
        export_materials="EXPORT",
        export_image_format=args.image_format,
        export_cameras=False,
        export_lights=False,
        use_selection=False,
        export_yup=True,
    )
    print("export complete", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
