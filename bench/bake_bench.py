#!/usr/bin/env python3
"""Bakes bench/ meshes: lit spheres of three sizes, in the engine's format."""

import math
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..",
                                "tools", "f3d_bake"))
import f3d_bake as f3d  # noqa: E402

GX_PRIM_QUAD_STRIP = 3


def sphere(rings, sides, colour):
    mesh = f3d.Mesh()
    ambient = f3d.rgb15(*(c // 4 for c in colour))
    dl = mesh.part(f3d.Material.lit(f3d.rgb15(*colour), ambient,
                                    f3d.POLY_LIGHT0 | f3d.POLY_FRONT | f3d.POLY_ALPHA_OPAQUE))

    def point(ring, side):
        a = math.pi * ring / rings
        b = 2 * math.pi * (side % sides) / sides
        p = (math.sin(a) * math.cos(b), math.cos(a), math.sin(a) * math.sin(b))
        dl.normal(*p)
        dl.vertex(*(0.8 * c for c in p))

    for ring in range(rings):
        dl.cmd(f3d.GX_BEGIN_VTXS, GX_PRIM_QUAD_STRIP)
        for side in range(sides + 1):
            point(ring, side)
            point(ring + 1, side)
            if side:
                dl.quad_done()
    return mesh


def tex_quad():
    mesh = f3d.Mesh()
    dl = mesh.part(f3d.Material.unlit(f3d.rgb15(31, 31, 31),
                                      f3d.POLY_FRONT | f3d.POLY_BACK | f3d.POLY_ALPHA_OPAQUE))
    dl.begin_quads()
    corners = ((-1.5, -1.5, 0, 128), (1.5, -1.5, 128, 128),
               (1.5, 1.5, 128, 0), (-1.5, 1.5, 0, 0))
    for x, y, s, t in corners:
        dl.texcoord(s, t)
        dl.vertex(x, y, -2.0)
    dl.quad_done()
    return mesh


def mapped_pack():
    """Three quads: pack textures 0 and 1 and one untextured, for the slot table test."""
    mesh = f3d.Mesh()
    for i, texture in enumerate((0, 1, -1)):
        dl = mesh.part(f3d.Material.unlit(f3d.rgb15(31, 31 - i, 31),
                                          f3d.POLY_FRONT | f3d.POLY_ALPHA_OPAQUE, texture=texture))
        dl.begin_quads()
        for x, y in ((-1, -1), (1, -1), (1, 1), (-1, 1)):
            dl.texcoord((x + 1) * 32, (1 - y) * 32)
            dl.vertex(x * 0.5 + i, y * 0.5, -2.0)
        dl.quad_done()
    return mesh


def build_tex4x4():
    w, h = 128, 128
    green = f3d.rgb15(2, 30, 4)
    cyan = f3d.rgb15(4, 24, 30)
    px = [green if (((x // 16) + (y // 16)) & 1) == 0 else cyan
          for y in range(h) for x in range(w)]
    tex, idx, pal = f3d.encode_tex4x4(px, w, h)
    return f3d.build_f3dt(tex, pal, w, h, f3d.GX_TEXFMT_COMP4X4, idx=idx)


def main():
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    meshes = [sphere(4, 6, (28, 12, 6)), sphere(8, 12, (8, 26, 10)),
              sphere(12, 20, (8, 14, 30)), tex_quad()]
    f3d.write_if_changed(os.path.join(out, "spheres.f3dm"), f3d.build_f3dm(meshes))
    f3d.write_if_changed(os.path.join(out, "tex4x4.f3dt"), build_tex4x4())
    f3d.write_if_changed(os.path.join(out, "mapped.f3dm"), f3d.build_f3dm([mapped_pack()]))


if __name__ == "__main__":
    main()
