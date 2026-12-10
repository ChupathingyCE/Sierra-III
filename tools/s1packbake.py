#!/usr/bin/env python3
"""bspform S1's pack (<map>.s1p), written on the host in the form the PSP reads.

The file form is psp/src/s1pack.c's and psp/include/s1pack.h's, of the
s1block + s1block3b version. The spans are the bytes psp/src/drawbox_level.c
writes on a first load (783a038a: s1span_stream) with the keep words s1pack
s1span s1block s1block3b s1draw s1step s1blockdel, s1fetch off (a slot a
cluster) and no other word that changes the bake. The inputs beside the .pgeo,
under its name: .ptex (which base maps have relief) and .pstn (the walls' added
vertices, when the map has the file; taken as loaded before the bsp's bake).

  header, 832 bytes: magic 'S1PK', version, map_crc, 32 bsp slots of
    {version, map_crc, bsp, offset, bytes, clusters}, zero pad
  a section per bsp: its table, one {offset, bytes} a slot (offsets from the
    file's start), then its spans, each starting on 64 bytes, zero pads

All words are little-endian u32.

--undrawn: the form the PSP reads with the keep word s1undrawn too (version
| 0x400): every pooled material's vertices, drawn or not, and their normals.

usage: python3 s1packbake.py [--undrawn] map.map map.pgeo out.s1p
       python3 s1packbake.py --sum file.s1p"""
import os
import struct
import sys
import zlib

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'bake', 'lib'))  # the bake's readers

MAGIC = 0x4B503153  # 'S1PK'
S1PACK_VERSION = 5
S1PACK_RECORDS_APART = 0x100
S1PACK_POOL_NUMBERS = 0x200
S1PACK_UNDRAWN = 0x400  # --undrawn (keep word s1undrawn): every pooled material's parts, and their normals
VERSION = S1PACK_VERSION | S1PACK_RECORDS_APART | S1PACK_POOL_NUMBERS
BSPS = 32
ALIGN = 64

HEAD = struct.Struct('<III')  # magic, version, map_crc
SLOT = struct.Struct('<IIIIII')  # version, map_crc, bsp, offset, bytes, clusters
ENTRY = struct.Struct('<II')  # offset, bytes
HEADER_BYTES = 832  # HEAD + 32 SLOTs + 52 of pad


def round_up(at):
    return (at + ALIGN - 1) & ~(ALIGN - 1)


def map_crc_of(pgeo_path):
    """The crc the PSP opens the pack with: the .pgeo header's third word (as stencilbake.py takes it)."""
    with open(pgeo_path, 'rb') as f:
        return struct.unpack_from('<I', f.read(64), 8)[0]


def write_pack(path, map_crc, bsps, undrawn=False):
    """bsps is {bsp number: [span bytes, one a table slot, in slot order]}. Sections go in bsp order.
    undrawn: the spans are bsp_spans' undrawn form, so the version says so"""
    version = VERSION | (S1PACK_UNDRAWN if undrawn else 0)
    for bsp, spans in bsps.items():
        if not 0 <= bsp < BSPS:
            raise ValueError('bsp %d: a pack holds bsps 0 to %d' % (bsp, BSPS - 1))
        if not spans:
            raise ValueError('bsp %d has no spans' % bsp)
    header = bytearray(HEADER_BYTES)
    HEAD.pack_into(header, 0, MAGIC, version, map_crc)
    body = bytearray()
    for bsp in sorted(bsps):
        spans = bsps[bsp]
        section = HEADER_BYTES + len(body)
        table_bytes = len(spans) * ENTRY.size
        at = round_up(section + table_bytes)
        table = bytearray()
        data = bytearray()
        for span in spans:
            table += ENTRY.pack(at, len(span))
            data += span
            data += bytes(round_up(len(span)) - len(span))
            at += round_up(len(span))
        body += table
        body += bytes(round_up(table_bytes) - table_bytes)
        body += data
        SLOT.pack_into(header, HEAD.size + bsp * SLOT.size,
                       version, map_crc, bsp, section, at - section, len(spans))
    with open(path, 'wb') as f:
        f.write(header)
        f.write(body)


def read_pack(path):
    """(map_crc, {bsp: [span bytes]}) of the slots the PSP would take (s1pack_has), with or without its
    s1undrawn; ValueError on a file it wouldn't."""
    with open(path, 'rb') as f:
        data = f.read()
    if len(data) < HEADER_BYTES:
        raise ValueError('short header')
    magic, version, map_crc = HEAD.unpack_from(data, 0)
    if magic != MAGIC:
        raise ValueError('magic')
    if version not in (VERSION, VERSION | S1PACK_UNDRAWN):
        raise ValueError('version %#x, not %#x or %#x' % (version, VERSION, VERSION | S1PACK_UNDRAWN))
    bsps = {}
    for bsp in range(BSPS):
        s_version, s_crc, s_bsp, offset, size, clusters = SLOT.unpack_from(data, HEAD.size + bsp * SLOT.size)
        if s_version != version or s_crc != map_crc or s_bsp != bsp or not size or not clusters:
            continue
        if offset + clusters * ENTRY.size > len(data):
            raise ValueError('bsp %d: its table runs past the end' % bsp)
        spans = []
        for k in range(clusters):
            at, length = ENTRY.unpack_from(data, offset + k * ENTRY.size)
            if at + length > len(data):
                raise ValueError('bsp %d slot %d runs past the end' % (bsp, k))
            spans.append(data[at:at + length])
        bsps[bsp] = spans
    return map_crc, bsps


def sum_lines(path):
    """One line a bsp, as the PSP logs when it writes one: the crc chains over the spans' own bytes, no pads."""
    lines = []
    for bsp, spans in sorted(read_pack(path)[1].items()):
        crc = 0
        for span in spans:
            crc = zlib.crc32(span, crc)
        lines.append('s1pack: bsp %u sum slots %u bytes %u crc %08x'
                     % (bsp, len(spans), sum(len(s) for s in spans), crc))
    return lines


# ---------- the spans: drawbox_level.c's bake, as far as a span's bytes depend on it

F = np.float32
NONE = 0xFFFFFFFF
PACK_BASE = 0x0C000000  # psp_geo.c EXTERNAL_BASE
PGEO_HEADER = 64
SLIM = 0x10  # .pgeo header word 10: 24-byte rendered vertices
COMPACT_BYTES = 10  # a pool vertex: u, v, x, y, z shorts
MATERIAL_BYTES = 140  # sizeof(struct drawbox_material): its offsets are in the lists' CALLs
HELDSET_CLUSTERS = 1024  # past this the PSP bakes no spans
FOG_MARK = 0x0FFFFFF0  # S1SPAN_FOG_MARK
OPAQUE, FOG_PLANE, SEE_THROUGH = 0, 1, 2
RECORD = struct.Struct('<HBBIIIIIHHI')  # struct drawbox_chunk
SHADER_ENVIRONMENT = 3
SCENARIO_BSPS = 0x5A4  # the scenario tag's structure bsps block

# the GE's commands a chunk's list uses (drawbox_level.c's GE_*)
VADDR, IADDR, PRIM, JUMP, CALL, RET, BASE, VTYPE = 0x01, 0x02, 0x04, 0x08, 0x0A, 0x0B, 0x10, 0x12
LIGHTING, CULL, TEXTURE, BLEND, ALPHA_TEST = 0x17, 0x1D, 0x1E, 0x21, 0x22
SCALE_U, SCALE_V, OFFSET_U, OFFSET_V = 0x48, 0x49, 0x4A, 0x4B
AMBIENT_COLOR, AMBIENT_ALPHA, FRONT_FACE, TEX_WRAP, TEX_FUNC = 0x55, 0x58, 0x9B, 0xC7, 0xC9
FOG_COLOR, ALPHA_FUNC, DEPTH_FUNC, BLEND_FUNC, FIX_A, FIX_B, DEPTH_MASK = 0xCF, 0xDB, 0xDE, 0xDF, 0xE0, 0xE1, 0xE7
COMPACT_VTYPE = (2 << 0) | (2 << 7) | (2 << 11)  # 16-bit indices; s1span_place narrows it on the PSP


class Material:
    """a structure material as the PSP's bake reads it. address: its pack
    address, 0 when it isn't the compressed kind in the pack. vertices: its
    pack bytes (count x stride, then count x 8 when lit), None when the pack is
    short of them. added: the walls' bake vertices, (n, 8) floats"""

    def __init__(self, first_surface, surface_count, pass_=OPAQUE, color=0, base_key=0, lightmap_key=0,
                 alpha_tested=0, address=0, lit=False, count=0, vertices=None, added=None):
        self.first_surface, self.surface_count, self.pass_ = first_surface, surface_count, pass_
        self.color, self.base_key, self.lightmap_key = color, base_key, lightmap_key
        self.alpha_tested, self.address, self.lit = alpha_tested, address, lit
        self.count, self.vertices, self.added = count, vertices, added


class Pool:
    """a pooled material's 16-bit copies: base and lightmap (None unlit), (n, 5) shorts,
    and each vertex's 2-byte normal"""

    def __init__(self, base, lightmap, uv_scale, normals):
        self.base, self.lightmap, self.uv_scale, self.normals = base, lightmap, uv_scale, normals
        self.count = len(base)


def align16(n):
    return (n + 15) & ~15


def shader_color(shader_address):
    """material_state's flat colour, from the shader's address in the tags"""
    h = (shader_address * 2654435761) & 0xFFFFFFFF
    r, g, b = 96 + ((h >> 8) & 0x7F), 96 + ((h >> 16) & 0x7F), 80 + ((h >> 24) & 0x5F)
    return 0xFF000000 | (b << 16) | (g << 8) | r


def normal_encode(words):
    """drawbox_level.c's normal_encode over an array of the pack's 11:11:10 normal words
    (psp_ge.c's unpack_normal): the octahedral x, y as signed bytes over 127, x low.
    All in singles and in the C's order (the PSP builds with -ffp-contract=off)"""
    words = np.asarray(words, np.uint32)

    def unpack(top, shifted_by, most):
        value = top.astype(np.int32).astype(F)
        return (value * (F(1) / F(shifted_by)) + F(1)) * (F(1) / F(most))

    x = unpack(words << np.uint32(21), 1048576, 2047)
    y = unpack((words >> np.uint32(11)) << np.uint32(21), 1048576, 2047)
    z = unpack((words >> np.uint32(22)) << np.uint32(22), 2097152, 1023)
    ax, ay, az = np.abs(x), np.abs(y), np.abs(z)
    s = ax + ay + az
    zero = s <= 0
    s = np.where(zero, F(1), s)
    px, py = x / s, y / s

    def sign(v):
        return np.where(v >= 0, F(1), F(-1))

    lower = z < 0
    px, py = (np.where(lower, (F(1) - ay / s) * sign(px), px),
              np.where(lower, (F(1) - ax / s) * sign(py), py))

    def quantize(v):
        return np.clip((v * F(127) + np.where(v >= 0, F(0.5), F(-0.5))).astype(np.int32), -127, 127)

    packed = (quantize(px) & 0xFF) | ((quantize(py) & 0xFF) << 8)
    return np.where(zero, 0, packed).astype('<u2')


def make_pool(material, stride):
    """the pool loop's vertices, psp_ge_compact_fit and _encode (all in
    singles, as the PSP computes them); None when the material isn't pooled"""
    if not material.address or material.vertices is None:
        return None
    count, lit = material.count, material.lit
    raw = np.frombuffer(material.vertices, np.uint8, count * stride).reshape(count, stride)
    position = raw[:, :12].copy().view('<f4').reshape(count, 3)
    uv = raw[:, stride - 8:stride].copy().view('<f4').reshape(count, 2)
    normal_words = raw[:, 12:16].copy().view('<u4').reshape(count)  # the vertex's word 3
    # the box is the material's own vertices', the uv scale is over the walls' too
    low, high = position.min(axis=0), position.max(axis=0)
    lightmap_uv = None
    if lit:
        t = np.frombuffer(material.vertices, '<i2', count * 4, count * stride).reshape(count, 4)[:, 2:4]
        lightmap_uv = (t.astype(F) * F(2) + F(1)) * (F(1) / F(65535))
    if material.added is not None and len(material.added):
        a = np.asarray(material.added, F)
        position = np.concatenate([position, a[:, 0:3]])
        uv = np.concatenate([uv, a[:, 3:5]])
        normal_words = np.concatenate([normal_words, a[:, 7].copy().view('<u4')])  # a bake vertex's word 7
        if lit:
            lightmap_uv = np.concatenate([lightmap_uv, a[:, 5:7]])
    step = F(1) / F(256)
    while True:
        origin = np.floor((low + high) * F(0.5) / step + F(0.5)) * step
        limit = F(32760) * step
        if not (np.any(high - origin > limit) or np.any(origin - low > limit)):
            break
        if not step < F(0.25):  # 64 times the base step: too wide
            return None
        step = step * F(2)
    most = np.fmax(np.fmax.reduce(np.abs(uv), axis=0), F(1e-6))
    uv_scale = most * (F(32768) / F(32767))
    q = np.floor((position - origin) / step + F(0.5)).astype(np.int32)
    base = np.empty((len(position), 5), '<i2')
    base[:, 0:2] = np.floor(uv / uv_scale * F(32768) + F(0.5)).astype(np.int32)
    base[:, 2:5] = q
    lightmap = None
    if lit:
        lightmap = np.empty_like(base)
        lightmap[:, 0:2] = np.floor(np.clip(lightmap_uv, F(0), F(1)) * F(32767) + F(0.5)).astype(np.int32)
        lightmap[:, 2:5] = q
    return Pool(base, lightmap, uv_scale, normal_encode(normal_words))


def walk_chunks(materials, surfaces, cluster_surfaces):
    """walk_chunks: each cluster's chunks [(material, vertex indices)], a run of
    its surfaces (in surface order) a material; none at all when the materials'
    surface ranges aren't sorted"""
    for k in range(1, len(materials)):
        if materials[k].first_surface < materials[k - 1].first_surface + materials[k - 1].surface_count:
            return [[] for _ in cluster_surfaces]
    clusters = []
    for listed in cluster_surfaces:
        chunks, k, current = [], 0, -1
        for s in sorted(set(listed)):
            if not 0 <= s < len(surfaces):
                continue
            while k < len(materials) and s >= materials[k].first_surface + materials[k].surface_count:
                k += 1
            if k == len(materials):
                break
            if s < materials[k].first_surface:
                continue
            if k != current:
                current = k
                chunks.append((k, []))
            chunks[-1][1].extend(int(v) for v in surfaces[s])
        clusters.append(chunks)
    return clusters


def ge(op, value=0):
    return (op << 24) | (int(value) & 0xFFFFFF)


def ge_float(value):
    """a float as the GE's 24-bit one (its top 24 bits)"""
    return struct.unpack('<I', struct.pack('<f', value))[0] >> 8


def address_words(op, at):
    return [ge(BASE, (at >> 8) & 0xF0000), ge(op, at)]


def uv_offset(indices, pool):
    """chunk_uv_offset: the whole repeats that bring the chunk's uvs near 0 (-0.0 kept)"""
    out = []
    for axis in range(2):
        q = pool.base[indices, axis]
        total = F(int(q.min()) + int(q.max()))
        out.append(-np.floor(total * (F(0.5) / F(32768)) * pool.uv_scale[axis] + F(0.5)))
    return out


def chunk_list(material, pool, indices, calls, offsets):
    """bake_list's words as s1span_list leaves them in a span. calls: the
    records offsets of the matrix and the two bind slots (the fog's CALL is a
    mark). offsets: the span offsets of the list, the indices, the vertices and
    the lightmap's (all 0 but the list's when the chunk's vertices aren't in the
    span). Returns (words, lightmap switch)"""
    matrix_at, base_slot_at, lightmap_slot_at = calls
    list_at, index_at, vertex_at, lightmap_at = offsets
    prims = [ge(PRIM, (3 << 16) | min(len(indices) - done, 65535)) for done in range(0, len(indices), 65535)]
    offset_u, offset_v = uv_offset(indices, pool)
    alpha = 1 if material.alpha_tested else 0
    w = [ge(LIGHTING, 0), ge(FRONT_FACE, 1), ge(CULL, 1),
         ge(AMBIENT_COLOR, material.color), ge(AMBIENT_ALPHA, material.color >> 24)]
    w += address_words(CALL, matrix_at)
    w += [ge(TEX_FUNC, (alpha << 8) | 3), ge(TEX_WRAP, 0), ge(ALPHA_FUNC, 6 | (0x7F << 8) | (0xFF << 16)),
          ge(ALPHA_TEST, alpha)]
    w += address_words(CALL, base_slot_at)
    w += [ge(SCALE_U, ge_float(pool.uv_scale[0])), ge(SCALE_V, ge_float(pool.uv_scale[1])),
          ge(OFFSET_U, ge_float(offset_u)), ge(OFFSET_V, ge_float(offset_v)), ge(VTYPE, COMPACT_VTYPE)]
    w += address_words(IADDR, index_at) + address_words(VADDR, vertex_at) + prims + [ge(ALPHA_TEST, 0)]
    switch = 0
    if pool.lightmap is not None:
        switch = len(w)
        w += [0, 0]
        w += address_words(CALL, lightmap_slot_at)
        one = ge_float(F(32768) / F(32767))
        w += [ge(TEX_FUNC, 3), ge(TEX_WRAP, (1 << 8) | 1), ge(SCALE_U, one), ge(SCALE_V, one),
              ge(OFFSET_U, 0), ge(OFFSET_V, 0), ge(DEPTH_FUNC, 2), ge(DEPTH_MASK, 1), ge(FOG_COLOR, 0xFFFFFF),
              ge(BLEND_FUNC, 10 << 4), ge(FIX_A, 0), ge(FIX_B, 0), ge(BLEND, 1)]
        w += address_words(IADDR, index_at) + address_words(VADDR, lightmap_at) + prims + [ge(BLEND, 0)]
        w += address_words(CALL, FOG_MARK) + [ge(DEPTH_MASK, 0), ge(DEPTH_FUNC, 7)]
        # the pass is off until the level pass binds its page: a jump past it
        w[switch:switch + 2] = address_words(JUMP, list_at + 4 * len(w))
    w += [ge(SCALE_U, ge_float(1.0)), ge(SCALE_V, ge_float(1.0)), ge(TEXTURE, 0), ge(CULL, 0), ge(RET, 0)]
    return w, switch


def bsp_spans(materials, surfaces, cluster_surfaces, stride, undrawn=False):
    """one span a cluster, in cluster order. surfaces: (n, 3) vertex indices;
    cluster_surfaces: each cluster's surface numbers (its subclusters' lists).
    undrawn (keep word s1undrawn): every pooled material's chunk has its parts,
    drawn or not, and a normals part follows the pool numbers"""
    pools = [make_pool(m, stride) for m in materials]
    clusters = walk_chunks(materials, surfaces, cluster_surfaces)
    chunk_count = sum(len(c) for c in clusters)
    # a material's vertices go in the spans when the level pass draws it: pooled,
    # and every chunk of it opaque (a pooled material's chunks are all listed);
    # under undrawn, whenever it's pooled
    carried = [pool is not None and (undrawn or m.pass_ == OPAQUE) for m, pool in zip(materials, pools)]
    # the records' layout, for the CALLs' offsets: a bind slot a distinct (key, kind)
    slots = {}
    for m in materials:
        for pair in ((m.base_key, 0), (m.lightmap_key, 1)):
            slots.setdefault(pair, len(slots))
    matrices_at = (align16(len(materials) * MATERIAL_BYTES) + align16(len(clusters) * 8) +
                   align16(chunk_count * RECORD.size) + align16(chunk_count * 12))
    slots_at = matrices_at + len(materials) * 64 + align16(len(slots) * 16)

    spans = []
    for chunks in clusters:
        body = bytearray()  # the span past its 16-byte header
        for k, run in chunks:
            m, pool = materials[k], pools[k]
            indices = np.array(run, np.int64)
            if pool is not None and (indices >= pool.count).any():
                raise ValueError('material %d: an index past its %d vertices: the PSP reads past the pool there'
                                 % (k, pool.count))
            lit = pool is not None and pool.lightmap is not None
            list_words = 0
            if pool is not None:  # list_words_exact
                prims = (len(run) + 65534) // 65535
                list_words = 28 + prims + (26 + prims if lit else 0)
            at = 16 + len(body) + RECORD.size
            list_at = NONE
            if list_words:
                list_at = at
                at += align16(list_words * 4)
            index_at, vertex_at, lightmap_at = NONE, 0, 0
            parts = bytearray()
            if carried[k]:
                used = list(dict.fromkeys(run))  # distinct, in first-use order
                remap = {v: to for to, v in enumerate(used)}
                half = align16(len(used) * COMPACT_BYTES)
                vertex_at = at
                parts += pool.base[used].tobytes().ljust(half, b'\0')
                if lit:
                    lightmap_at = at + half
                    parts += pool.lightmap[used].tobytes().ljust(half, b'\0')
                index_at = at + len(parts)
                packed = np.array([remap[v] for v in run], '<u2' if len(used) > 256 else 'u1').tobytes()
                parts += packed.ljust(align16(len(packed)), b'\0')
                # the pool-number part (s1block3b): 0xffff past the distinct ones
                numbers = np.array(used, '<u2').tobytes()
                part = align16(half // COMPACT_BYTES * 2)
                parts += numbers.ljust(part, b'\xff')
                if undrawn:  # the normals part, the same size, zero past the distinct ones
                    parts += pool.normals[used].tobytes().ljust(part, b'\0')
            words, switch = [], 0
            if list_words:
                calls = (matrices_at + 64 * k, slots_at + 192 * slots[(m.base_key, 0)],
                         slots_at + 192 * slots[(m.lightmap_key, 1)])
                offsets = (list_at, index_at if carried[k] else 0, vertex_at, lightmap_at)
                words, switch = chunk_list(m, pool, indices, calls, offsets)
                assert len(words) == list_words
            body += RECORD.pack(k, m.pass_, m.alpha_tested, m.base_key, m.lightmap_key, m.color,
                                index_at, list_at, list_words, switch, len(run))
            body += struct.pack('<%dI' % list_words, *words).ljust(align16(list_words * 4), b'\0')
            body += parts
        spans.append(struct.pack('<II8x', len(chunks), 16 + len(body)) + bytes(body))
    return spans


# ---------- the map, the .pgeo, the .ptex and the .pstn

def texture_keys(ptex_path):
    """the keys the texture pack has (psp_tex_has)"""
    with open(ptex_path, 'rb') as f:
        magic, count, size = struct.unpack('<III', f.read(12))
        if magic != 0x31585450 or size != count * 20:
            raise ValueError('%s is not a texture pack' % ptex_path)
        directory = f.read(size)
    return {struct.unpack_from('<I', directory, 20 * i)[0] for i in range(count)}


def walls(pstn_path, map_crc):
    """{pack address: (original vertex count, added vertices (n, 8))}, as psp_ge_bake_vertices finds them"""
    if not os.path.exists(pstn_path):
        print('s1packbake: no %s: no added wall vertices' % os.path.basename(pstn_path))
        return {}
    with open(pstn_path, 'rb') as f:
        data = f.read()
    magic, version, crc, count = struct.unpack_from('<4I', data, 0)
    if magic != 0x4E545350 or version != 1 or (map_crc and crc != map_crc):
        raise ValueError('%s is not this map\'s stencil bake' % pstn_path)
    out, at = {}, 64
    for _ in range(count):
        key, original, added, affected, pieces = struct.unpack_from('<5I', data, at)
        at += 20
        out.setdefault(key, (original, np.frombuffer(data, '<f4', added * 8, at).reshape(added, 8)))
        at = (at + added * 32 + affected * 12 + pieces * 6 + 3) & ~3
    return out


def map_bsps(map_path, pgeo_path):
    """yields (bsp number, materials, surfaces, cluster_surfaces, stride) a BSP of the map.
    Offsets are the engine's structs' (structure_bsp_definitions.h)"""
    from halomap import CacheMap
    m = CacheMap(map_path)
    data = m.data
    with open(pgeo_path, 'rb') as f:
        pack = f.read()
    header = struct.unpack_from('<16I', pack, 0)
    pack_size, stride = header[3], 24 if header[10] & SLIM else 32
    stem = os.path.splitext(pgeo_path)[0]
    textures = texture_keys(stem + '.ptex')
    added_to = walls(stem + '.pstn', header[2])

    def bitmap_address(group_index, bitmap):
        """the bitmap's data record in the tags: the PSP's texture key"""
        group = m.by_id.get(group_index) if group_index != -1 else None
        if group is None:
            return 0
        count, address = struct.unpack_from('<iI', data, m.off(group.address) + 96)
        return address + 48 * bitmap if 0 <= bitmap < count and address else 0

    scenario = m.by_id[m.scenario_id]
    count, table = struct.unpack_from('<iI', data, m.off(scenario.address) + SCENARIO_BSPS)
    for which in range(count):
        start, size, address = struct.unpack_from('<III', data, m.off(table) + 32 * which)

        def tr(a, which=which, start=start, size=size, address=address):
            if not address <= a < address + size:
                raise ValueError('bsp %d: address %08x is outside it' % (which, a))
            return start + (a - address)

        def block(at):
            """a tag block's (count, address)"""
            return struct.unpack_from('<iI', data, at)

        bsp = tr(struct.unpack_from('<I', data, start)[0])
        group_index, = struct.unpack_from('<i', data, bsp + 12)
        sn, sp = block(bsp + 248)
        surfaces = np.frombuffer(data, '<u2', sn * 3, tr(sp)).reshape(sn, 3) if sn > 0 else np.zeros((0, 3), '<u2')
        materials = []
        lightmaps, lightmaps_at = block(bsp + 260)
        for li in range(lightmaps):
            lightmap = tr(lightmaps_at) + 32 * li
            bitmap, = struct.unpack_from('<h', data, lightmap)
            mn, mp = block(lightmap + 20)
            for mi in range(mn):
                at = tr(mp) + 256 * mi
                shader_index, = struct.unpack_from('<i', data, at + 12)
                flags, first, surface_count = struct.unpack_from('<Hii', data, at + 18)
                # the two vertex buffers: type, count, hardware_format
                vtype, vcount, hardware = struct.unpack_from('<h2xi8xI', data, at + 176)
                lcount, lhardware = struct.unpack_from('<4xi8xI', data, at + 196)
                shader = m.by_id.get(shader_index) if shader_index != -1 else None
                so = m.off(shader.address) if shader else 0
                kind = struct.unpack_from('<h', data, so + 36)[0] if shader else -1
                pass_ = OPAQUE
                if kind == 1 or 5 <= kind <= 10:  # shader_type_is_transparent
                    pass_ = FOG_PLANE if flags & 2 else SEE_THROUGH
                base_key, alpha = 0, 0
                if kind == SHADER_ENVIRONMENT:
                    base_key = bitmap_address(struct.unpack_from('<i', data, so + 148)[0], 0)
                    if base_key and (base_key | 2) in textures:  # psp_relief_key
                        base_key |= 2
                    alpha = struct.unpack_from('<H', data, so + 40)[0] & 1
                key, lit = 0, False
                if vtype == 1 and hardware and vcount > 0:  # material_address
                    a, = struct.unpack_from('<I', data, tr(hardware) + 4)
                    if PACK_BASE <= a < PACK_BASE + pack_size:
                        key = a
                        if lhardware and lcount == vcount:
                            lit = struct.unpack_from('<I', data, tr(lhardware) + 4)[0] == a + stride * vcount
                vertices, added = None, None
                if key:
                    want = vcount * (stride + (8 if lit else 0))
                    offset = key - PACK_BASE
                    if offset + want <= pack_size and PGEO_HEADER + offset + want <= len(pack):
                        vertices = pack[PGEO_HEADER + offset:PGEO_HEADER + offset + want]
                    original, extra = added_to.get(key, (None, None))
                    if original == vcount and original + len(extra) <= 65535:
                        added = extra
                materials.append(Material(
                    first, surface_count, pass_, shader_color(shader.address if shader else 0), base_key,
                    bitmap_address(group_index, bitmap) if lit else 0, alpha, key, lit, vcount, vertices, added))
        clusters, clusters_at = block(bsp + 308)
        cluster_surfaces = []
        for c in range(clusters):
            listed = []
            subclusters, subclusters_at = block(tr(clusters_at) + 0x68 * c + 0x34)
            for i in range(subclusters if subclusters_at else 0):
                n, indices_at = block(tr(subclusters_at) + 0x24 * i + 0x18)
                if n > 0 and indices_at:
                    # a map with its geometry outside keeps these as unsigned shorts
                    listed.extend(struct.unpack_from('<%dH' % n, data, tr(indices_at)))
            cluster_surfaces.append(listed)
        yield which, materials, surfaces, cluster_surfaces, stride


def bake(map_path, pgeo_path, out_path, undrawn=False):
    bsps = {}
    for which, materials, surfaces, cluster_surfaces, stride in map_bsps(map_path, pgeo_path):
        if not 0 < len(cluster_surfaces) <= HELDSET_CLUSTERS:
            print('s1packbake: bsp %d: %d clusters, no spans' % (which, len(cluster_surfaces)))
            continue
        bsps[which] = bsp_spans(materials, surfaces, cluster_surfaces, stride, undrawn)
        print('s1packbake: bsp %d: %d clusters, %d spans' % (which, len(cluster_surfaces), len(bsps[which])))
    write_pack(out_path, map_crc_of(pgeo_path), bsps, undrawn)


def main(argv):
    undrawn = '--undrawn' in argv
    argv = [a for a in argv if a != '--undrawn']
    if len(argv) == 2 and argv[0] == '--sum':
        path = argv[1]
    elif len(argv) == 3:
        path = argv[2]
    else:
        print(__doc__, file=sys.stderr)
        return 2
    try:
        if len(argv) == 3:
            bake(*argv, undrawn=undrawn)
        lines = sum_lines(path)
    except (OSError, ValueError) as e:
        print('s1packbake: %s: %s' % (path, e), file=sys.stderr)
        return 1
    for line in lines:
        print(line)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
