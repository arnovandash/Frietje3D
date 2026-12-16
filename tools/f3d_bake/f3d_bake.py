#!/usr/bin/env python3
"""f3d_bake: offline asset baker for Frietje3D (Milestone 1 prototype).

Bakes the deterministic benchmark workload into hardware-ready binaries:

  bench.f3dm        mesh pack: DS GX display lists (ground grid + lit cube)
  checker.f3dt      16-colour 32x32 checkerboard texture + palette
  f3d_sin_lut.inc   1024-entry 4.12 sine table for src/core/fx32.c

Everything is generated from constants in this file, so two runs always
produce byte-identical output. Standard library only.

Binary formats (little-endian, every section 4-byte aligned)

  .f3dm
    0   char[4]  "F3DM"
    4   u16      version (2)
    6   u16      mesh_count
    8   u32      file_size
    12  u16      part_count
    14  u16      material_count
    16  u32      lists_offset  byte offset of the display lists
    20  meshes, 24 bytes each:
          s32 x, y, z, radius  bounding sphere, 20.12 model units
          u16 first_part
          u16 part_count
          u16 polys            polygons submitted by all parts
          u16 verts            vertices submitted by all parts
    ..  parts, 12 bytes each:
          u32 list             byte offset from lists_offset
          u32 words            length in 32-bit words
          u16 material
          u16 reserved (0)
    ..  materials, 16 bytes each, shared by the whole pack:
          u32 dif_amb          GX command parameters, see Material
          u32 spe_emi
          u32 polygon_attr
          s16 texture          texture slot to bind, -1 for untextured
          u16 reserved (0)
    ..  display lists: packed GXFIFO command words, ready for DMA

  .f3dt
    0   char[4]  "F3DT"
    4   u16      version (1)
    6   u8       format (GX texture format, 3 = 16-colour palette)
    7   u8       flags (0)
    8   u16      width
    10  u16      height
    12  u32      tex_offset
    16  u32      tex_bytes
    20  u32      pal_offset
    24  u16      pal_colors
    26  u8       s_size (GX size code, width  = 8 << s_size)
    27  u8       t_size (GX size code, height = 8 << t_size)
    28  u32      file_size
    ..  texel data, then palette (BGR555)
"""

import argparse
import math
import os
import struct
import sys
from collections import namedtuple

F3DM_VERSION = 2
F3DT_VERSION = 1

FX_ONE = 4096          # 20.12 / 4.12 fixed point
SIN_LUT_SIZE = 1024

# GX geometry commands used by the baker.
GX_COLOR = 0x20
GX_NORMAL = 0x21
GX_TEXCOORD = 0x22
GX_VTX_16 = 0x23
GX_VTX_10 = 0x24
GX_VTX_XY = 0x25
GX_VTX_XZ = 0x26
GX_VTX_YZ = 0x27
GX_POLYGON_ATTR = 0x29
GX_TEXIMAGE_PARAM = 0x2A
GX_DIF_AMB = 0x30
GX_SPE_EMI = 0x31
GX_BEGIN_VTXS = 0x40

GX_PARAM_COUNT = {
    GX_COLOR: 1, GX_NORMAL: 1, GX_TEXCOORD: 1, GX_VTX_16: 2,
    GX_VTX_10: 1, GX_VTX_XY: 1, GX_VTX_XZ: 1, GX_VTX_YZ: 1,
    GX_POLYGON_ATTR: 1, GX_TEXIMAGE_PARAM: 1, GX_DIF_AMB: 1, GX_SPE_EMI: 1,
    GX_BEGIN_VTXS: 1,
}

GX_PRIM_TRIANGLES = 0
GX_PRIM_QUADS = 1

# DIF_AMB bit: the diffuse colour is also the current vertex colour
DIF_VERTEX_COLOR = 1 << 15

# POLYGON_ATTR bits
POLY_LIGHT0 = 1 << 0
POLY_BACK = 1 << 6
POLY_FRONT = 1 << 7
POLY_DEPTH_EQUAL = 1 << 14
POLY_FOG = 1 << 15
POLY_ALPHA_OPAQUE = 31 << 16

# .f3dt flags (wired to TEXIMAGE_PARAM bits 16, 17, 29)
TEX_REPEAT_S = 1 << 0
TEX_REPEAT_T = 1 << 1
TEX_COLOR0_TRANSPARENT = 1 << 2

GX_TEXFMT_PAL4 = 2
GX_TEXFMT_PAL16 = 3
GX_TEXFMT_PAL256 = 4
GX_TEXFMT_COMP4X4 = 5

# Hardware ceilings from DESIGN.md.
MAX_POLYS = 2048
MAX_VERTS = 6144


def rgb15(r, g, b):
    """5-bit-per-channel colour, DS BGR555 layout."""
    assert 0 <= r < 32 and 0 <= g < 32 and 0 <= b < 32
    return r | (g << 5) | (b << 10)


def v16(value):
    """World units -> 4.12 signed fixed point, checked against GX range."""
    fixed = int(round(value * FX_ONE))
    if not -0x8000 <= fixed <= 0x7FFF:
        raise ValueError(f"vertex coordinate {value} outside the 4.12 range")
    return fixed & 0xFFFF


def n10(value):
    """Unit-vector component -> 10-bit signed 1.0.9 fixed point."""
    fixed = int(round(value * 512))
    fixed = max(-512, min(511, fixed))
    return fixed & 0x3FF


class DisplayList:
    """Collects GX commands and packs them four to a command word."""

    def __init__(self):
        self.commands = []
        self.points = []    # vertex positions as baked, 4.12 integers
        self.polys = 0
        self.verts = 0
        self._last_raw = None

    def cmd(self, op, *params):
        if len(params) != GX_PARAM_COUNT[op]:
            raise ValueError(f"command 0x{op:02x} takes {GX_PARAM_COUNT[op]} parameters")
        self.commands.append((op, [p & 0xFFFFFFFF for p in params]))

    def color(self, colour):
        self.cmd(GX_COLOR, colour)

    def normal(self, x, y, z):
        self.cmd(GX_NORMAL, n10(x) | (n10(y) << 10) | (n10(z) << 20))

    def texcoord(self, s, t):
        """s, t in texels (12.4 fixed point on the wire)."""
        self.cmd(GX_TEXCOORD, ((s * 16) & 0xFFFF) | (((t * 16) & 0xFFFF) << 16))

    def texcoord_f(self, s, t):
        """s, t in fractional texels (rounded to 12.4 fixed point)."""
        si = int(round(s * 16)) & 0xFFFF
        ti = int(round(t * 16)) & 0xFFFF
        self.cmd(GX_TEXCOORD, si | (ti << 16))

    def vertex(self, x, y, z):
        raw = v16(x), v16(y), v16(z)
        if (raw[0] & 0x3F) == 0 and (raw[1] & 0x3F) == 0 and (raw[2] & 0x3F) == 0:
            p = (((raw[0] >> 6) & 0x3FF) |
                 (((raw[1] >> 6) & 0x3FF) << 10) |
                 (((raw[2] >> 6) & 0x3FF) << 20))
            self.cmd(GX_VTX_10, p)
        elif self._last_raw is not None and raw[2] == self._last_raw[2]:
            self.cmd(GX_VTX_XY, raw[0] | (raw[1] << 16))
        elif self._last_raw is not None and raw[1] == self._last_raw[1]:
            self.cmd(GX_VTX_XZ, raw[0] | (raw[2] << 16))
        elif self._last_raw is not None and raw[0] == self._last_raw[0]:
            self.cmd(GX_VTX_YZ, raw[1] | (raw[2] << 16))
        else:
            self.cmd(GX_VTX_16, raw[0] | (raw[1] << 16), raw[2])
        self._last_raw = raw
        self.points.append(tuple(c - 0x10000 if c & 0x8000 else c for c in raw))
        self.verts += 1

    def begin_triangles(self):
        self.cmd(GX_BEGIN_VTXS, GX_PRIM_TRIANGLES)

    def tri_done(self):
        self.polys += 1

    def begin_quads(self):
        self.cmd(GX_BEGIN_VTXS, GX_PRIM_QUADS)

    def quad_done(self):
        self.polys += 1

    def pack(self):
        """Return the packed command stream as a list of 32-bit words.

        Each group is one word holding up to four command bytes, followed
        by the parameters of those commands in order. A short final group
        is padded with command 0x00 (NOP). END_VTXS is never emitted: the
        hardware does not need it and a trailing parameterless command is
        a known source of packing trouble.
        """
        words = []
        for i in range(0, len(self.commands), 4):
            group = self.commands[i:i + 4]
            header = 0
            for slot, (op, _) in enumerate(group):
                header |= op << (8 * slot)
            words.append(header)
            for _, params in group:
                words.extend(params)
        return words


class Material(namedtuple("Material", "dif_amb spe_emi polygon_attr texture name")):
    """GX state sent before a part. Equal materials share one table entry.

    A name keeps a material apart from others that look the same, so the game
    can change it at run time without touching them (see material_index).
    """
    __slots__ = ()

    @classmethod
    def lit(cls, diffuse, ambient, polygon_attr, texture=-1, name=None):
        return cls(diffuse | (ambient << 16), 0, polygon_attr, texture, name)

    @classmethod
    def unlit(cls, colour, polygon_attr, texture=-1, name=None):
        """One flat colour. COLOR commands in the display list override it."""
        return cls(colour | DIF_VERTEX_COLOR, 0, polygon_attr, texture, name)


class Mesh:
    """A list of parts, each one display list drawn with one material."""

    def __init__(self, list_class=DisplayList):
        self.list_class = list_class
        self.parts = []

    def part(self, material):
        """Start a part and return its display list."""
        dl = self.list_class()
        self.parts.append((material, dl))
        return dl

    @property
    def polys(self):
        return sum(dl.polys for _, dl in self.parts)

    @property
    def verts(self):
        return sum(dl.verts for _, dl in self.parts)

    def bounds(self):
        """Bounding sphere (x, y, z, radius) around the middle of the box."""
        points = [p for _, dl in self.parts for p in dl.points]
        centre = [(min(axis) + max(axis)) // 2 for axis in zip(*points)]
        far = max(sum((a - b) ** 2 for a, b in zip(p, centre)) for p in points)
        return (*centre, math.isqrt(far) + 1)


def material_table(meshes):
    """The distinct materials of a pack, in order of first use."""
    return list(dict.fromkeys(m for mesh in meshes for m, _ in mesh.parts))


def material_index(meshes, name):
    """Material number of a named material, for the game's generated header."""
    found = [i for i, m in enumerate(material_table(meshes)) if m.name == name]
    if len(found) != 1:
        raise ValueError(f"{len(found)} materials are named {name!r}")
    return found[0]


def build_grid():
    """Ground reference grid on the y = 0 plane, drawn as thin quads.

    GX has no line primitive, so each grid line is a quad 0.08 units wide.
    The two axis lines are submitted first: they share depth with the
    lines that cross them, and with a 'less than' depth test the first
    polygon drawn wins.
    """
    mesh = Mesh()
    dl = mesh.part(Material.unlit(0, POLY_FRONT | POLY_BACK | POLY_ALPHA_OPAQUE))
    extent = 4
    half_width = 0.04
    grey = rgb15(11, 12, 14)
    x_axis = rgb15(28, 6, 6)    # line along X (z = 0)
    z_axis = rgb15(6, 10, 28)   # line along Z (x = 0)

    dl.begin_quads()

    def line_along_z(x, colour):
        dl.color(colour)
        dl.vertex(x - half_width, 0, -extent)
        dl.vertex(x - half_width, 0, extent)
        dl.vertex(x + half_width, 0, extent)
        dl.vertex(x + half_width, 0, -extent)
        dl.quad_done()

    def line_along_x(z, colour):
        dl.color(colour)
        dl.vertex(-extent, 0, z - half_width)
        dl.vertex(-extent, 0, z + half_width)
        dl.vertex(extent, 0, z + half_width)
        dl.vertex(extent, 0, z - half_width)
        dl.quad_done()

    line_along_x(0, x_axis)
    line_along_z(0, z_axis)
    for i in range(-extent, extent + 1):
        if i != 0:
            line_along_x(i, grey)
            line_along_z(i, grey)
    return mesh


def build_cube(tex_size):
    """Unit-ish cube centred on the origin, one lit textured quad per face.

    Quads wind counter-clockwise seen from outside, so the front-face-only
    polygon attribute culls the inside.
    """
    mesh = Mesh()
    dl = mesh.part(Material.lit(rgb15(31, 31, 31), rgb15(9, 9, 10),
                                POLY_LIGHT0 | POLY_FRONT | POLY_ALPHA_OPAQUE, texture=0))
    h = 0.75
    axes = ((1, 0, 0), (0, 1, 0), (0, 0, 1))

    dl.begin_quads()

    for axis in range(3):
        for sign in (1, -1):
            n = tuple(sign * c for c in axes[axis])
            # u x v == n in both cases.
            if sign > 0:
                u, v = axes[(axis + 1) % 3], axes[(axis + 2) % 3]
            else:
                u, v = axes[(axis + 2) % 3], axes[(axis + 1) % 3]
            dl.normal(*n)
            corners = ((-1, -1, 0, tex_size), (1, -1, tex_size, tex_size),
                       (1, 1, tex_size, 0), (-1, 1, 0, 0))
            for cu, cv, s, t in corners:
                pos = [h * (n[k] + cu * u[k] + cv * v[k]) for k in range(3)]
                dl.texcoord(s, t)
                dl.vertex(*pos)
            dl.quad_done()
    return mesh


def build_f3dm(meshes):
    """Pack a list of Mesh objects."""
    materials = material_table(meshes)
    number = {m: i for i, m in enumerate(materials)}
    mesh_table = part_table = lists = b""
    part_count = 0
    for mesh in meshes:
        mesh_table += struct.pack("<4i4H", *mesh.bounds(), part_count, len(mesh.parts),
                                  mesh.polys, mesh.verts)
        for material, dl in mesh.parts:
            words = dl.pack()
            part_table += struct.pack("<IIHH", len(lists), len(words), number[material], 0)
            lists += struct.pack(f"<{len(words)}I", *words)
        part_count += len(mesh.parts)
    material_bytes = b"".join(
        struct.pack("<IIIhH", m.dif_amb, m.spe_emi, m.polygon_attr, m.texture, 0)
        for m in materials)
    tables = mesh_table + part_table + material_bytes
    lists_offset = 20 + len(tables)
    header = struct.pack("<4sHHIHHI", b"F3DM", F3DM_VERSION, len(meshes),
                         lists_offset + len(lists), part_count, len(materials), lists_offset)
    assert len(header) == 20 and lists_offset % 4 == 0
    return header + tables + lists


def build_checker_texture(size=32, cell=8):
    """16-colour checkerboard with a one-texel border, 4 bits per texel."""
    palette = [0] * 16
    palette[1] = rgb15(31, 25, 6)    # frietje yellow
    palette[2] = rgb15(13, 7, 3)     # brown
    palette[3] = rgb15(31, 31, 29)   # border
    texels = bytearray(size * size // 2)
    for y in range(size):
        for x in range(size):
            if x in (0, size - 1) or y in (0, size - 1):
                index = 3
            else:
                index = 1 + (((x // cell) + (y // cell)) & 1)
            pos = y * size + x
            # The low nibble is the left texel.
            texels[pos // 2] |= index << (4 * (pos & 1))
    return bytes(texels), palette


def gx_size_code(pixels):
    code = {8: 0, 16: 1, 32: 2, 64: 3, 128: 4, 256: 5, 512: 6, 1024: 7}.get(pixels)
    if code is None:
        raise ValueError(f"texture dimension {pixels} is not a power of two in 8..1024")
    return code


def _rgb15_tuple(c):
    return (c & 31, (c >> 5) & 31, (c >> 10) & 31)


def encode_tex4x4(rgb15_pixels, width, height):
    """Encode a BGR555 image (row-major) as DS 4x4 compressed texels, index, and palette."""
    if width % 4 != 0 or height % 4 != 0:
        raise ValueError(f"4x4 texture dimensions must be multiples of 4, got {width}x{height}")
    if len(rgb15_pixels) != width * height:
        raise ValueError("pixel count does not match width * height")

    texels = bytearray()
    idx_bytes = bytearray()
    palette = []
    pair_map = {}

    for by in range(0, height, 4):
        for bx in range(0, width, 4):
            block = [rgb15_pixels[(by + y) * width + (bx + x)] for y in range(4) for x in range(4)]
            tuples = [_rgb15_tuple(c) for c in block]
            c0_t = tuple(min(t[k] for t in tuples) for k in range(3))
            c1_t = tuple(max(t[k] for t in tuples) for k in range(3))
            c0 = rgb15(*c0_t)
            c1 = rgb15(*c1_t)

            pair = (c0, c1)
            pair_idx = pair_map.get(pair)
            if pair_idx is None:
                pair_idx = len(palette) // 2
                pair_map[pair] = pair_idx
                palette.extend((c0, c1))

            c2_t = tuple((5 * c0_t[k] + 3 * c1_t[k]) // 8 for k in range(3))
            c3_t = tuple((3 * c0_t[k] + 5 * c1_t[k]) // 8 for k in range(3))
            choices = (c0_t, c1_t, c2_t, c3_t)

            word = 0
            for i, pt in enumerate(tuples):
                best_k = 0
                best_d = 1 << 30
                for k, ct in enumerate(choices):
                    d = (pt[0] - ct[0]) ** 2 + (pt[1] - ct[1]) ** 2 + (pt[2] - ct[2]) ** 2
                    if d < best_d:
                        best_d = d
                        best_k = k
                word |= best_k << (2 * i)

            texels += struct.pack("<I", word)
            idx_bytes += struct.pack("<H", (3 << 14) | pair_idx)

    return bytes(texels), bytes(idx_bytes), palette


def build_f3dt(texels, palette, width, height, fmt, idx=b"", flags=0):
    header_size = 32
    tex = texels + b"\0" * (-len(texels) % 4)
    idx_padded = idx + b"\0" * (-len(idx) % 4) if fmt == GX_TEXFMT_COMP4X4 else b""
    pal = struct.pack(f"<{len(palette)}H", *palette)
    pal += b"\0" * (-len(pal) % 4)
    tex_offset = header_size
    pal_offset = tex_offset + len(tex) + len(idx_padded)
    file_size = pal_offset + len(pal)
    header = struct.pack("<4sHBBHHIIIHBBI", b"F3DT", F3DT_VERSION, fmt, flags & 0xFF,
                         width, height, tex_offset, len(texels), pal_offset,
                         len(palette), gx_size_code(width), gx_size_code(height),
                         file_size)
    assert len(header) == header_size
    return header + tex + idx_padded + pal


def build_sin_lut():
    """C initialiser list: sin(2*pi*i/1024) in 4.12, one full turn."""
    values = [int(round(math.sin(2 * math.pi * i / SIN_LUT_SIZE) * FX_ONE))
              for i in range(SIN_LUT_SIZE)]
    lines = ["/* Generated by tools/f3d_bake/f3d_bake.py. Do not edit. */"]
    for i in range(0, SIN_LUT_SIZE, 12):
        lines.append("    " + ", ".join(f"{v:5d}" for v in values[i:i + 12]) + ",")
    return "\n".join(lines) + "\n"


def write_if_changed(path, data):
    """Write only when the content differs, so make does not rebuild for nothing."""
    mode = "b" if isinstance(data, bytes) else ""
    try:
        with open(path, "r" + mode) as f:
            if f.read() == data:
                return False
    except FileNotFoundError:
        pass
    with open(path, "w" + mode) as f:
        f.write(data)
    return True


def main(argv=None):
    project_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    parser = argparse.ArgumentParser(
        description="Bake the Frietje3D benchmark assets (grid + cube display "
                    "lists, checker texture, sine table).")
    parser.add_argument("--out", default=os.path.join(project_root, "build", "assets"),
                        help="directory for bench.f3dm and checker.f3dt "
                             "(default: <project>/build/assets)")
    parser.add_argument("--gen", default=os.path.join(project_root, "build", "gen"),
                        help="directory for generated C includes "
                             "(default: <project>/build/gen)")
    parser.add_argument("-q", "--quiet", action="store_true", help="print nothing on success")
    args = parser.parse_args(argv)

    tex_size = 32
    grid = build_grid()
    cube = build_cube(tex_size)
    polys = grid.polys + cube.polys
    verts = grid.verts + cube.verts
    if polys > MAX_POLYS or verts > MAX_VERTS:
        print(f"error: workload exceeds the GX budget ({polys} polys, {verts} verts)",
              file=sys.stderr)
        return 1

    f3dm = build_f3dm([grid, cube])
    texels, palette = build_checker_texture(tex_size)
    f3dt = build_f3dt(texels, palette, tex_size, tex_size, GX_TEXFMT_PAL16)
    lut = build_sin_lut()

    os.makedirs(args.out, exist_ok=True)
    os.makedirs(args.gen, exist_ok=True)
    outputs = (
        (os.path.join(args.out, "bench.f3dm"), f3dm),
        (os.path.join(args.out, "checker.f3dt"), f3dt),
        (os.path.join(args.gen, "f3d_sin_lut.inc"), lut),
    )
    for path, data in outputs:
        changed = write_if_changed(path, data)
        if not args.quiet:
            state = "wrote" if changed else "unchanged"
            print(f"{state:9} {os.path.relpath(path, project_root)} ({len(data)} bytes)")
    if not args.quiet:
        print(f"workload: {polys} polys, {verts} verts "
              f"(grid {grid.polys}/{grid.verts}, cube {cube.polys}/{cube.verts}), "
              f"budget {MAX_POLYS}/{MAX_VERTS}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
