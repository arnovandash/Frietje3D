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


def main():
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    meshes = [sphere(4, 6, (28, 12, 6)), sphere(8, 12, (8, 26, 10)), sphere(12, 20, (8, 14, 30))]
    f3d.write_if_changed(os.path.join(out, "spheres.f3dm"), f3d.build_f3dm(meshes))


if __name__ == "__main__":
    main()
