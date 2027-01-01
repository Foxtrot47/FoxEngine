"""Readers for the EGO engine data of F1 25 tracks (Codemasters .erp archives).

Used by import_f1_track.py. Everything here was decoded from the files themselves;
the layouts are written down next to each reader. All integers are little-endian
unless noted.

Frame: EGO world space is right-handed, Y up, counter-clockwise front faces,
metres, the same as glTF. FoxEngine's frame is its Z mirror: (x, y, -z).

Requires numpy and Python 3.14 (compression.zstd) or the zstandard package; lz4
only for the few external mip chains stored with it.
"""

import json
import re
import struct
import xml.etree.ElementTree as ET
from pathlib import Path

import numpy as np

try:
    from compression.zstd import decompress as zstd_decompress
except ImportError:
    import zstandard

    def zstd_decompress(data):
        return zstandard.ZstdDecompressor().decompressobj().decompress(data)

ZSTD_MAGIC = b"\x28\xb5\x2f\xfd"


def cstr(data, offset):
    return data[offset:data.index(b"\0", offset)].decode("latin-1")


# --------------------------------------------------------------------------- .erp

class Erp:
    """ERPK v3 archive.

    Header: magic, u32 version, u64 0, u64 info offset, u64 info size, u64 data
    offset, u64 0. Info: u32 resources, u32 fragments, then per resource u32
    length, u16-prefixed name, char[16] type, u32, u8 fragment count, fragments of
    33 bytes (char[4] name, u64 offset, u64 size, u32 flags, u8 compression,
    u64 stored size) and a 16-byte hash. A fragment is zstd when it was worth
    compressing, else stored."""

    def __init__(self, path):
        self.path = Path(path)
        self.file = open(path, "rb")
        header = self.file.read(0x30)
        if header[:4] != b"ERPK":
            state = "zeros: the file is damaged on disk" if not any(header) else header[:8].hex()
            raise ValueError(f"{path}: not an ERPK archive ({state}); reinstall the addon")
        version, = struct.unpack_from("<I", header, 4)
        if version != 3:
            raise ValueError(f"{path}: ERPK version {version}, only 3 is known")
        info_offset, _, self.data_offset = struct.unpack_from("<3Q", header, 0x10)
        self.file.seek(info_offset)
        info = self.file.read(self.data_offset - info_offset)
        count, = struct.unpack_from("<I", info, 0)
        self.resources = {}
        p = 8
        for _ in range(count):
            length, = struct.unpack_from("<H", info, p + 4)
            name = info[p + 6:p + 6 + length].rstrip(b"\0").decode("latin-1")
            p += 6 + length
            kind = info[p:p + 16].split(b"\0")[0].decode("latin-1")
            fragments = [struct.unpack_from("<QQIBQ", info, p + 21 + 33 * i + 4) for i in range(info[p + 20])]
            p += 21 + 33 * len(fragments) + 16
            self.resources[name] = (kind, fragments)

    def __contains__(self, name):
        return name in self.resources

    def names(self, kind):
        return [name for name, (k, _) in self.resources.items() if k == kind]

    def read(self, name, fragment=0):
        offset, size, _, _, stored = self.resources[name][1][fragment]
        self.file.seek(self.data_offset + offset)
        data = self.file.read(stored)
        if stored != size and data[:4] == ZSTD_MAGIC:
            data = zstd_decompress(data)
        if len(data) != size:
            raise ValueError(f"{name}: fragment {fragment} is {len(data)} bytes, expected {size}")
        return data


class ErpSet:
    """Several archives read as one; the first that holds a resource provides it. The base
    game splits a track into a common, a per-session and a shared-objects archive."""

    def __init__(self, paths):
        self.path = Path(paths[0])
        self.resources, self.owner = {}, {}
        for archive in map(Erp, paths):
            for name, entry in archive.resources.items():
                if name not in self.resources:
                    self.resources[name], self.owner[name] = entry, archive

    __contains__, names = Erp.__contains__, Erp.names

    def read(self, name, fragment=0):
        return self.owner[name].read(name, fragment)


# --------------------------------------------------------------------------- BXML

def read_bxml(data):
    """Binary XML: "\\1BXML", then records. Element: u32 length, u16 attribute
    count, name, name/value pairs (all NUL-terminated); `04 00 05 00 00 00`
    closes an element, `04 00 06 00 00 00` ends the document."""
    if data[:5] != b"\x01BXML":
        raise ValueError("not a BXML document")
    holder = ET.Element("document")
    stack = [holder]
    p = 5
    while len(data) - p >= 6 and data[p:p + 6] != b"\x04\0\x06\0\0\0":
        if data[p:p + 6] == b"\x04\0\x05\0\0\0":
            stack.pop()
            p += 6
            continue
        length, attributes = struct.unpack_from("<IH", data, p)
        end = p + length + 2
        fields = data[p + 6:end - 1].split(b"\0")
        if len(fields) != 1 + 2 * attributes:
            raise ValueError(f"BXML element at {p:#x}: {len(fields)} strings for {attributes} attributes")
        fields = [f.decode("latin-1") for f in fields]
        stack.append(ET.SubElement(stack[-1], fields[0], dict(zip(fields[1::2], fields[2::2]))))
        p = end
    return holder[0]


# --------------------------------------------------------------------------- !pkg

class Package:
    """`!pkg` object tree (.wep worlds and .layer instance lists).

    A reference is u32: high bit = offset of a node (`!idi` dictionary of (key, value),
    each with a hash when bit 24 of its count is set, `!ili` list), else the top byte
    selects a table of the `!vca` directory (0 = the `!sbi` string table, by byte
    offset; others = `!vbi` typed arrays, by index)."""

    FLOATS = ("fp32", "vec2", "vec3", "vec4", "quat")

    def __init__(self, data):
        self.data = data
        self.nodes = {}
        directory = data.index(b"!vca")
        count, = struct.unpack_from("<I", data, directory + 4)
        self.tables = [o & 0x7FFFFFFF for o in struct.unpack_from(f"<{count}I", data, directory + 8)]
        self.root = self.value(struct.unpack_from("<I", data, 8)[0])

    def value(self, ref):
        if ref & 0x80000000:
            return self._node(ref & 0x7FFFFFFF)
        table, index = self.tables[ref >> 24], ref & 0xFFFFFF
        d = self.data
        if d[table:table + 4] == b"!sbi":
            start = table + 8 + index + 1
            return d[start:start + d[start - 1]].decode("latin-1")
        kind = d[table + 4:table + 8].decode("latin-1")
        size, = struct.unpack_from("<I", d, table + 12)
        raw = d[table + 16 + index * size:table + 16 + (index + 1) * size]
        if kind == "mat4":
            return np.frombuffer(raw, "<f4").reshape(4, 4).astype(np.float64)
        if kind == "bool":
            return bool(raw[0])
        if kind in ("ui32", "si32"):
            return struct.unpack("<I" if kind == "ui32" else "<i", raw)[0]
        if kind in self.FLOATS:
            values = np.frombuffer(raw, "<f4").tolist()
            return values[0] if len(values) == 1 else values
        return raw

    def _node(self, offset):
        if offset not in self.nodes:
            d = self.data
            tag = d[offset:offset + 4]
            header, = struct.unpack_from("<I", d, offset + 4)
            count = header & 0xFFFFFF
            if tag == b"!idi":
                width = 3 if header >> 24 & 1 else 2
                entries = np.frombuffer(d, "<u4", count * width, offset + 8).reshape(-1, width)[:, :2].tolist()
                self.nodes[offset] = {self.value(k): self.value(v) for k, v in entries}
            elif tag == b"!ili":
                self.nodes[offset] = [self.value(v) for v in struct.unpack_from(f"<{count}I", d, offset + 8)]
            else:
                raise ValueError(f"unknown package node {tag} at {offset:#x}")
        return self.nodes[offset]


# --------------------------------------------------------------------------- buffers, meshes, models

SEMANTICS = {1: "position", 2: "normal", 3: "tangent", 5: "texcoord", 6: "color", 7: "joints", 8: "weights"}
# Vertex element format -> (dtype, components, scale).
VERTEX_FORMATS = {47: ("<f4", 3, None), 51: ("<f4", 4, None), 35: ("<f2", 4, None), 29: ("<f2", 2, None),
                  14: ("u1", 4, 255.0), 13: ("u1", 4, None), 31: ("<u2", 4, None)}


def read_buffer(erp, name):
    """(element stride, raw bytes) of a GfxBufferRes: u32 flags, stride, count, format."""
    _, stride, count, _ = struct.unpack("<4I", erp.read(name, 0))
    data = erp.read(name, 1)
    return stride, np.frombuffer(data, np.uint8, stride * count).reshape(count, stride)


class SubMesh:
    """One draw of a mesh: `slot` is the material slot name, `streams` maps
    (semantic, index) to its (count, n) float array and `tris` indexes them."""

    __slots__ = ("slot", "streams", "tris")

    def __init__(self, slot, streams, tris):
        self.slot, self.streams, self.tris = slot, streams, tris


def read_model_levels(erp, idf):
    """[(distance in metres up to which it is drawn, row-vector matrix)] per level of detail
    of a GfxModelRes (`<idf>?model`), [] when the archive lacks it.

    u32 levels, nodes, nodes, levels, bounding sphere and box (48 bytes), per level f32
    distance and u32, per node (120 bytes) u32 name offset, i32 parent, translation,
    quaternion xyzw, scale, a 4x4 matrix, u32 kind (1 = draws a mesh), u32; then the mesh names
    and the node names. A level's node is named like the first level's with an `_x<level>`
    suffix and has a transform of its own; animated models have several nodes per level
    and keep the identity."""
    if f"{idf}?model" not in erp:
        return []
    data = erp.read(f"{idf}?model")
    levels, nodes = struct.unpack_from("<2I", data, 0)
    first, names_at = 64 + 8 * levels, 64 + 8 * levels + 120 * nodes
    if data[names_at:names_at + 7] != b"eaid://":
        return []  # a skinned model: more tables before the names
    names = [s.decode("latin-1") for s in data[names_at:].split(b"\0")][levels:levels + nodes]

    def record(node):
        parent, = struct.unpack_from("<i", data, first + 120 * node + 4)
        values = np.frombuffer(data, "<f4", 10, first + 120 * node + 8).astype(np.float64)
        x, y, z, w = values[3:7]
        matrix = np.eye(4)
        matrix[:3, :3] = np.array([[1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w)],
                                   [2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w)],
                                   [2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y)]]
                                  ) * values[7:, None]
        matrix[3, :3] = values[:3]
        return parent, matrix

    drawing = [k for k in range(nodes) if struct.unpack_from("<I", data, first + 120 * k + 112)[0] == 1]
    out = []
    for level in range(levels):
        suffix = [re.search(r"_x(\d+)$", names[k]) for k in drawing]
        found = drawing if len(drawing) == 1 else [k for k, s in zip(drawing, suffix)
                                                   if (int(s[1]) if s else 0) == level]
        matrix = np.eye(4)
        if len(found) == 1:
            node = found[0]
            while node >= 0:
                node, local = record(node)
                matrix = matrix @ local
        out.append((struct.unpack_from("<f", data, 64 + 8 * level)[0], matrix))
    return out


MESH_BASE = 0x4C  # string and table offsets of a GfxMeshRes count from here
MESH_RECORD = 88


def read_mesh(erp, name):
    """Submeshes of a GfxMeshRes (`<idf>?lod=N&mesh`).

    Header (13 u32): submeshes, streams, index buffers, -, -, then offsets from
    0x4C of the stream names, index buffer names, slot names, -, then vertex
    element count, element table, end, -. Submesh (88 bytes at 0x4C): streams,
    topology, index size, first index, index count, base vertex, bounding sphere,
    -, -, offset of its slot name, -, 8 stream slots. Vertex element: stream
    (local to its declaration), byte offset, semantic, semantic index, format;
    submeshes with the same layout share a declaration."""
    data = erp.read(name)
    header = struct.unpack_from("<13I", data, 0)
    count = header[0]

    def names(first, last):
        return [s.decode("latin-1") for s in data[MESH_BASE + first:MESH_BASE + last].split(b"\0") if s]

    streams, indices = names(header[5], header[6]), names(header[6], header[7])
    declarations = []
    for element in struct.iter_unpack("<5I", data[MESH_BASE + header[10]:MESH_BASE + header[10] + 20 * header[9]]):
        if element[0] == 0 and element[1] == 0:
            declarations.append([])
        declarations[-1].append(element)
    index_size = struct.unpack("<4I", erp.read(indices[0], 0))[1]
    index_data = np.frombuffer(erp.read(indices[0], 1), f"<u{index_size}")
    out = []
    for i in range(count):
        record = struct.unpack_from("<6I4f12I", data, MESH_BASE + MESH_RECORD * i)
        buffers = [read_buffer(erp, streams[record[14 + s]])[1] for s in range(record[0])]
        strides = [b.shape[1] for b in buffers]
        declaration = next((d for d in declarations if declared_strides(d) == strides), None)
        if declaration is None:
            raise ValueError(f"{name}: submesh {i} has no vertex declaration for strides {strides}")
        tris = index_data[record[3]:record[3] + record[4]].astype(np.int64).reshape(-1, 3) + record[5]
        # Two Road America props ship indices past their vertices.
        tris = tris[(tris < min(len(b) for b in buffers)).all(axis=1)]
        slot = cstr(data, MESH_BASE + header[7] + record[12])
        out.append(SubMesh(slot, read_streams(buffers, declaration), tris))
    return out


def format_size(fmt):
    dtype, components, _ = VERTEX_FORMATS[fmt]
    return np.dtype(dtype).itemsize * components


def declared_strides(declaration):
    strides = {}
    for stream, offset, _, _, fmt in declaration:
        strides[stream] = max(strides.get(stream, 0), offset + format_size(fmt))
    return [strides[s] for s in sorted(strides)]


def read_streams(buffers, declaration):
    streams = {}
    for stream, offset, semantic, index, fmt in declaration:
        dtype, _, scale = VERTEX_FORMATS[fmt]
        values = buffers[stream][:, offset:offset + format_size(fmt)].copy().view(dtype).astype(np.float64)
        # A few shipped meshes store NaN normals and tangents.
        np.nan_to_num(values, copy=False, nan=0.0, posinf=0.0, neginf=0.0)
        streams[SEMANTICS.get(semantic, semantic), index] = values if scale is None else values / scale
    return streams


def read_material_binding(erp, name):
    """{slot name: material resource} of a GfxMatBindRes (`<idf>.emb?context=...`):
    u32 slots, u32 materials, u32 offset of the material names from 12, then per
    slot its name's and its material name's offset."""
    data = erp.read(name)
    count, _, materials = struct.unpack_from("<3I", data, 0)
    out = {}
    for i in range(count):
        slot, material = struct.unpack_from("<2I", data, 12 + 8 * i)
        out[cstr(data, 12 + 8 * count + slot)] = cstr(data, 12 + materials + material)
    return out


class EgoMaterial:
    """GfxMaterialRes: `shader` (file stem), `params` {name: tuple} and `textures`
    {name: resource}.

    Header (8 u32): records, -, then offsets from the end of the records of -,
    the shader name, parameter names, texture names. Record (9 u32): name offset,
    kind (1 value, 2 texture), type, usage (3 = heap index), size, -, -, value
    or texture-name offset, -."""

    COMPONENTS = {3: "f", 0x20003: "2f", 0x30003: "3f", 0x40003: "4f", 6: "I"}

    def __init__(self, erp, name):
        data = erp.read(name)
        header = struct.unpack_from("<8I", data, 0)
        base = 0x20 + 36 * header[0]
        self.name = name.rsplit("/", 1)[-1].rsplit(".", 1)[0]
        self.shader = cstr(data, base + header[3]).rsplit("/", 1)[-1].split(".")[0]
        self.params, self.textures = {}, {}
        for i in range(header[0]):
            record = struct.unpack_from("<9I", data, 0x20 + 36 * i)
            key = cstr(data, base + header[4] + record[0]).removeprefix("me_")
            if record[1] == 2:
                self.textures[key] = cstr(data, base + header[5] + record[7])
            elif record[3] != 3 and record[2] in self.COMPONENTS:
                self.params[key] = struct.unpack_from("<" + self.COMPONENTS[record[2]], data, base + record[7])

    def value(self, key, default):
        return self.params.get(key, (default,))[0]

    def color(self, key):
        return np.array(self.params.get(key, (1.0, 1.0, 1.0)))


# --------------------------------------------------------------------------- terrain

class TerrainModel:
    """TerrainRes (`<idf>?context=render` of a TerrainRender instance): u32
    clusters, materials, batches, streams, then per cluster a bounding sphere and
    box (48 bytes) and 4 u32, per batch first index, index count, base vertex, -,
    per batch its material, per material 8 stream slots (-1 = unused: position,
    normal, tangent, then the shader's own), per stream its stride, ..., and u32
    offsets into the string pool that ends the resource (index buffer, streams,
    material slots; slots of one material share its string)."""

    def __init__(self, erp, name):
        data = erp.read(name)
        clusters, materials, batches, streams = struct.unpack_from("<4I", data, 0)
        p = 16 + 64 * clusters
        self.batches = np.frombuffer(data, "<u4", 4 * batches, p).reshape(-1, 4).astype(np.int64)
        p += 16 * batches
        self.batch_material = np.frombuffer(data, "<u4", batches, p)
        p += 4 * batches
        slots = np.frombuffer(data, "<i4", 8 * materials, p).reshape(-1, 8)
        p += 32 * materials
        strides = struct.unpack_from(f"<{streams}I", data, p)
        pool, count = data.index(b"eaid://", p), 1 + streams + materials
        names = [cstr(data, pool + o) for o in struct.unpack_from(f"<{count}I", data, pool - 4 * count)]
        self.indices = np.frombuffer(erp.read(names[0], 1), "<u2").astype(np.int64)
        self.materials = names[1 + streams:1 + streams + materials]
        self.slots = [[int(s) for s in row if s >= 0] for row in slots]
        self.strides = strides
        self.erp, self.stream_names, self.loaded = erp, names[1:1 + streams], {}

    def stream(self, index):
        if index not in self.loaded:
            self.loaded[index] = read_buffer(self.erp, self.stream_names[index])[1]
        return self.loaded[index]

    def triangles(self, material):
        """(n, 3) vertex indices of every batch drawn with `material`."""
        parts = [self.indices[first:first + count].reshape(-1, 3) + base
                 for (first, count, base, _), m in zip(self.batches, self.batch_material) if m == material]
        return np.concatenate(parts) if parts else np.zeros((0, 3), np.int64)


# --------------------------------------------------------------------------- collision

def read_physics_terrain(data):
    """(vertices, triangles, material code per triangle) of a `TRN~` JPAK.

    JPAK: magic, u32 0, u32 files, ..., 32-byte entries (name offset, size, data
    offset, size) from 0x20. Each `qt_*.vcqtc` file is one quadtree cell: at 0x1C
    u32 triangles, vertices, materials, vertex offset, at 0x38 the triangle offset,
    at 0x50 the char[4] material codes; vertices are 16 bytes (float3, colour),
    triangles 4 bytes: big-endian u16 (3 edge flags, 3-bit material, 10-bit vertex
    a), then b - a and c - a. A triangle over several cells is stored in each, so
    duplicates are dropped. `qtsmooth*`/`qtkerb*` files repeat the kerbs smoothed."""
    if data[:4] != b"JPAK":
        raise ValueError("not a JPAK archive")
    vertices, triangles, codes, base = [], [], [], 0
    for i in range(struct.unpack_from("<I", data, 8)[0]):
        name, size, offset, _ = struct.unpack_from("<4I", data, 0x20 + 32 * i)
        if not cstr(data, name).startswith("qt_"):
            continue
        cell = data[offset:offset + size]
        tri_count, vertex_count, material_count, vertex_offset = struct.unpack_from("<4I", cell, 0x1C)
        tri_offset, = struct.unpack_from("<I", cell, 0x38)
        materials = np.array([cell[0x50 + 4 * m:0x54 + 4 * m].decode("latin-1") for m in range(material_count)])
        vertices.append(np.frombuffer(cell, "<f4", 4 * vertex_count, vertex_offset).reshape(-1, 4)[:, :3])
        packed = np.frombuffer(cell, np.uint8, 4 * tri_count, tri_offset).reshape(-1, 4).astype(np.int64)
        head = packed[:, 0] << 8 | packed[:, 1]
        a = head & 0x3FF
        triangles.append(np.stack([a, a + packed[:, 2], a + packed[:, 3]], axis=1) + base)
        codes.append(materials[head >> 10 & 7])
        base += vertex_count
    vertices = np.concatenate(vertices).astype(np.float64)
    triangles, codes = np.concatenate(triangles), np.concatenate(codes)
    # Weld to millimetres: cells repeat their border vertices and triangles.
    _, first, weld = np.unique(np.round(vertices * 1000).astype(np.int64), axis=0, return_index=True,
                               return_inverse=True)
    vertices, triangles = vertices[first], weld.reshape(-1)[triangles]
    _, keep = np.unique(np.sort(triangles, axis=1), axis=0, return_index=True)
    return vertices, triangles[keep], codes[keep]


# --------------------------------------------------------------------------- textures

# GfxSurfaceRes format -> (DXGI format of the UNORM variant, bytes per 4x4 block; 0 = 4 bytes per pixel):
# BC1, BC3 and BC7 with their sRGB twins, BC2, BC4, BC5, BC6H.
SURFACE_FORMATS = {15: (28, 0), 52: (71, 8), 54: (71, 8), 55: (77, 16), 57: (77, 16), 62: (74, 16), 63: (80, 8),
                   65: (83, 16), 67: (95, 16), 69: (98, 16), 70: (98, 16)}


class SurfaceLibrary:
    """GfxSurfaceRes textures written as DDS files.

    Fragment 0 (10 u32): dimension, -, format, width, height, depth, mips, slices.
    Fragment 1 holds the mips of that size down; an optional fragment 2 names a
    `.mipmaps` file with the larger ones: u8-prefixed path, NUL, u32 count, per mip
    u16 compression, u64 offset, stored size, size. The addon ships only the files
    of its own textures; the base game's come from `game` when it is given,
    otherwise the texture keeps its inline size."""

    def __init__(self, erp, addon_mipmaps, game, out_dir):
        self.erp, self.addon, self.game, self.out = erp, addon_mipmaps, game, out_dir
        self.written, self.low_res = {}, []

    def dds(self, name):
        """Path of the DDS of a GfxSRVResource/`.image` texture, or None. A view names its
        image from byte 24 on: usually its own name + `.image`, but not in every addon."""
        if name not in self.erp:
            return None
        kind = self.erp.resources[name][0]
        if kind == "GfxSRVResource":
            name = cstr(self.erp.read(name), 24)
        elif kind != "GfxSurfaceRes":
            return None
        if name not in self.erp:
            return None
        if name not in self.written:
            self.written[name] = self._write(name)
        return self.written[name]

    def _external(self, name):
        data = self.erp.read(name, 2)
        length = data[0]
        path = data[1:1 + length].decode("latin-1")
        count, = struct.unpack_from("<I", data, 2 + length)
        mips = [struct.unpack_from("<H3Q", data, 6 + length + 26 * i) for i in range(count)]
        candidates = [self.addon / path.rsplit("/", 1)[-1]] if self.addon else []
        if self.game:
            candidates.append(self.game / path)
        # Istanbul Park re-made three Spa textures under their old names: the game's file is not theirs.
        size = max(offset + stored for _, offset, stored, _ in mips)
        file = next((c for c in candidates if c.is_file() and c.stat().st_size == size), None)
        return file, mips

    def _write(self, name):
        _, _, fmt, width, height, _, mip_count, slices, _, _ = struct.unpack("<10I", self.erp.read(name, 0))
        if fmt not in SURFACE_FORMATS or slices != 1:
            return None
        dxgi, block = SURFACE_FORMATS[fmt]
        payload, larger = self.erp.read(name, 1), b""
        if len(self.erp.resources[name][1]) > 2:
            file, mips = self._external(name)
            if file is None:
                self.low_res.append(name)
            else:
                blob = file.read_bytes()
                larger = b"".join(self._mip(blob, *mip) for mip in mips)
                width, height, mip_count = width << len(mips), height << len(mips), mip_count + len(mips)
        stem = name.split("://", 1)[1].rsplit("/", 1)[-1].removesuffix(".image").rsplit(".", 1)[0].lower()
        path = self.out / f"{stem}.dds"
        if path in self.written.values():
            path = self.out / f"{stem}_{len(self.written)}.dds"
        path.write_bytes(dds_header(width, height, mip_count, dxgi, block) + larger + payload)
        return path

    @staticmethod
    def _mip(blob, compression, offset, stored, size):
        data = blob[offset:offset + stored]
        if stored == size:
            return data
        if data[:4] == ZSTD_MAGIC:
            return zstd_decompress(data)
        import lz4.block
        return lz4.block.decompress(data, uncompressed_size=size)


def dds_header(width, height, mips, dxgi, block):
    pitch = max(1, (width + 3) // 4) * max(1, (height + 3) // 4) * block if block else width * 4
    flags = 0x1 | 0x2 | 0x4 | 0x1000 | 0x20000 | (0x80000 if block else 0x8)
    header = struct.pack("<7I", 124, flags, height, width, pitch, 0, mips) + b"\0" * 44
    header += struct.pack("<2I4s5I", 32, 0x4, b"DX10", 0, 0, 0, 0, 0)
    header += struct.pack("<5I", 0x1000 | 0x400000 | 0x8, 0, 0, 0, 0)
    return b"DDS " + header + struct.pack("<5I", dxgi, 3, 0, 1, 0)


def read_json(path):
    return json.loads(Path(path).read_text(encoding="utf-8-sig"))
