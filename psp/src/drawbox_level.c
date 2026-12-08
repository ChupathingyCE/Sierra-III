/* The draw box's level unit (PSP_DRAWBOX=1; psp_build.py builds it only then,
 * as pal_tags.c is: it reads a BSP's tag blocks). LEVEL (the lab's
 * briefs/d1_cut.md): one block a BSP, allocated at BSP load
 * (drawbox_level_bake, called by psp_fixups.py's FIXES_DRAWBOX where the BSP
 * is made current) and freed at unload (drawbox_level_free). Beside the old
 * level path until D1's delete: nothing draws from it yet.
 *
 * d1-bake step 2: the vertex pools. Per material, its vertices once in
 * compact_build's 16-bit form (psp_ge_compact_fit and _encode, psp_ge.c:
 * written once there, not copied), the lightmap's beside them.
 * d1-bake step 3: per cluster, the surfaces its leaves reach, each once, cut
 * into (cluster, material) chunks: a 16-bit index run each (the surfaces'
 * vertex indices, into the material's pool), a 32 B chunk record with its
 * pass, and the cluster table (8 B a cluster).
 * d1-bake step 4a: the material matrix table and each chunk's keys, colour
 * and alpha test.
 * d1-bake step 4b: each chunk's baked GE list (bake_list), the texture bind
 * slots its list CALLs and the fog slot. Not baked, because they change a
 * frame: the detail passes (3 and 4) and the glow pass, the uv centring
 * offset (uv_shift), the texture level slope, the fog's near and far, the
 * dither. The level pass (d1-pass) sets those, the view and projection, and
 * restores the model matrix and the CPU's copy of the GE state (gu_states)
 * after its CALLs.
 *
 * drawbox_poison.h comes after every other include. */

#ifdef PSP_DRAWBOX_EMPTY
/* PSP_DRAWBOX_EMPTY=1 (psp_build.py; d1bake-boot's bisect): the engine's two
 * calls kept, the unit's body left out */
struct structure_bsp;
void drawbox_level_bake(struct structure_bsp *bsp, short bsp_index) { (void)bsp; (void)bsp_index; }
void drawbox_level_free(void) {}
int drawbox_level_get_texcoords(unsigned int key, int vertex_index, float *uv, float *lightmap_uv)
{ (void)key; (void)vertex_index; (void)uv; (void)lightmap_uv; return 0; }
int drawbox_level_get_vertex_lighting(unsigned int key, int vertex_index, unsigned int *normal, unsigned int *radiosity)
{ (void)key; (void)vertex_index; (void)normal; (void)radiosity; return 0; }
struct drawbox_material;
struct drawbox_material const *drawbox_level_find(const void *vertices) { (void)vertices; return 0; }
int drawbox_level_decode(struct drawbox_material const *material, int index, float out[5])
{ (void)material; (void)index; (void)out; return 0; }
int drawbox_level_draw_words(struct drawbox_material const *material, const void **pool, float uv_scale[2],
	const unsigned int **matrix_words)
{ (void)material; (void)pool; (void)uv_scale; (void)matrix_words; return 0; }
void drawbox_level_origin(float origin[3]) { origin[0] = origin[1] = origin[2] = 0.0f; }
void drawbox_level_origin_hop(const float held_at[3]) { (void)held_at; }
unsigned long drawbox_level_hop_count(void) { return 0; }
unsigned int drawbox_level_normal(struct drawbox_material const *material, int index) { (void)material; (void)index; return 0; }
int drawbox_level_compact_origin(struct drawbox_material const *material, float origin[3])
{ (void)material; (void)origin; return 0; }
#else

#include "cseries.h"
#include "shaders/shader_definitions.h"
#include "shaders/shaders.h"
#include "structures/structure_bsp_definitions.h"
#include "tag_files/tag_groups.h"

#include <malloc.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "drawbox_level.h"
#include "drawbox_poison.h"

/* free(NULL) stops the PSP_DRAWBOX=1 build (d1bake-boot 47948098299: the
 * free with allocated 0 never returned; skipping it, the bake ran on to its
 * exitat), so the unit never hands free a null */
#define DRAWBOX_FREE(p) do { if (p) free(p); } while (0)

/* d1-heapB: LEVEL's normal, 2 B a vertex: the pack's 11:11:10 word unpacked
 * (psp_ge.c's unpack_normal), put on the octahedron (|x|+|y|+|z| = 1, the
 * lower half folded over) and x, y kept as signed bytes over 127, x low.
 * A zero vector keeps 0, which decodes to +z */
static unsigned short normal_encode(unsigned int word)
{
	float n[3], ax, ay, az, s, x, y;
	int qx, qy;

	unpack_normal(word, n);
	ax = n[0] < 0.0f ? -n[0] : n[0];
	ay = n[1] < 0.0f ? -n[1] : n[1];
	az = n[2] < 0.0f ? -n[2] : n[2];
	s = ax + ay + az;
	if (s <= 0.0f)
		return 0;
	x = n[0] / s;
	y = n[1] / s;
	if (n[2] < 0.0f)
	{
		float fx = (1.0f - ay / s) * (x >= 0.0f ? 1.0f : -1.0f);

		y = (1.0f - ax / s) * (y >= 0.0f ? 1.0f : -1.0f);
		x = fx;
	}
	qx = (int)(x * 127.0f + (x >= 0.0f ? 0.5f : -0.5f));
	qy = (int)(y * 127.0f + (y >= 0.0f ? 0.5f : -0.5f));
	if (qx > 127) qx = 127;
	if (qx < -127) qx = -127;
	if (qy > 127) qy = 127;
	if (qy < -127) qy = -127;
	return (unsigned short)((unsigned int)(qx & 0xFF) | ((unsigned int)(qy & 0xFF) << 8));
}

/* and back, unit length, as psp_ge.c's pack_normal word (what
 * drawbox_level_normal's callers read) */
static unsigned int normal_decode(unsigned short packed)
{
	float n[3], ax, ay, length;

	n[0] = (float)(signed char)(packed & 0xFF) * (1.0f / 127.0f);
	n[1] = (float)(signed char)(packed >> 8) * (1.0f / 127.0f);
	ax = n[0] < 0.0f ? -n[0] : n[0];
	ay = n[1] < 0.0f ? -n[1] : n[1];
	n[2] = 1.0f - ax - ay;
	if (n[2] < 0.0f)
	{
		float x = n[0];

		n[0] = (1.0f - ay) * (x >= 0.0f ? 1.0f : -1.0f);
		n[1] = (1.0f - ax) * (n[1] >= 0.0f ? 1.0f : -1.0f);
	}
	length = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
	n[0] /= length;
	n[1] /= length;
	n[2] /= length;
	return pack_normal(n);
}

void platform_log(char const *format, ...);
int psp_keep(const char *name);
void sceKernelDcacheWritebackRange(const void *p, unsigned int size);
unsigned int sceKernelMaxFreeMemSize(void);
int psp_geo_external(unsigned int address);
int psp_geo_pack_read(unsigned int address, void *to, unsigned int size);
unsigned int psp_geo_level_stride(void);
/* d1-bakepool: the stencil bake's added vertices of a material's wall, by the
 * copies' key (psp_ge.c) */
unsigned int psp_ge_bake_vertices(unsigned int key, unsigned int original, const float **vertices);
unsigned int psp_ge_bake_totals(unsigned int *walls, int *pending);

struct bitmap_data;
struct bitmap_data *bitmap_group_try_and_get_bitmap(long bitmap_group_index, short bitmap_index);
unsigned int psp_tex_bitmap_key(long bitmap_tag_index, int bitmap);
unsigned int psp_relief_key(unsigned int key);

/* a material's vertex pool and draw state; offsets into the block,
 * 0xffffffff: none. The keys, colour and alpha test are the ones
 * psp_fixups.py's lightmap draw hands psp_environment_draw (see
 * material_state); matrix_at is its 16 words in the material matrix table */
struct drawbox_material
{
	float compact_origin[3];
	float uv_scale[2];
	long count;
	unsigned int base_at, lightmap_at;
	unsigned int base_key, lightmap_key, color, alpha_tested;
	unsigned int matrix_at;
	unsigned int base_slot_at, lightmap_slot_at; /* its keys' bind slots */
	/* d1-access-a: the tag vertices in the pack, as the copies' key (the
	 * vertex buffer's hardware_format[1]); 0 when not the compressed kind in
	 * the pack. vertex_lit: the lightmap's 8 B vertices follow the material's */
	unsigned int vertex_address;
	long vertex_count;
	unsigned int vertex_lit;
	/* d1-normals: count words, the pack's normal word a vertex (its word 3,
	 * as psp_ge.c's level_stream_get keeps it in stream->normals) */
	unsigned int normals_at;
};

/* the material matrix table: per material its GE model matrix (lattice to
 * the held origin), 16 words: the select, 12 matrix words, RET, two NOPs.
 * A chunk's list CALLs it; drawbox_level_matrices rewrites it when the held
 * origin hops (d1-origin's caller) */
#define DRAWBOX_MATRIX_WORDS 16
#define GE_CMD(op, value) ((unsigned int)(op) << 24 | ((unsigned int)(value) & 0xffffffu))
#define GE_RET 0x0b
#define GE_MODEL_SELECT 0x3a /* pspsdk's sceGuSetMatrix(GU_MODEL): 58, then 12 of 59 (0x2a/0x2b are the bones') */
#define GE_MODEL_DATA 0x3b
#define COMPACT_SCALE ((1.0f / 256.0f) * 32768.0f) /* psp_ge.c's compact_begin: COMPACT_STEP * 32768 */
#define COMPACT_STEP (1.0f / 256.0f) /* psp_ge.c's, the lattice's step */

/* the rest of the GE's commands a chunk's list uses (pspgu's guInternal.h
 * numbers, as pspgu's sceGu* send them; the enables as psp_ge.c's
 * gu_state_command) and pspgu.h's values */
#define GE_NOP 0x00
#define GE_VADDR 0x01
#define GE_IADDR 0x02
#define GE_PRIM 0x04
#define GE_JUMP 0x08
#define GE_CALL 0x0a
#define GE_BASE 0x10
#define GE_VTYPE 0x12
#define GE_LIGHTING 0x17
#define GE_CULL 0x1d
#define GE_TEXTURE 0x1e
#define GE_BLEND 0x21
#define GE_ALPHA_TEST 0x22
#define GE_AMBIENT_COLOR 0x55 /* sceGuColor: sceGuMaterial's 85 and 88 */
#define GE_AMBIENT_ALPHA 0x58
#define GE_TEX_SCALE_U 0x48
#define GE_TEX_SCALE_V 0x49
#define GE_TEX_OFFSET_U 0x4a
#define GE_TEX_OFFSET_V 0x4b
#define GE_FRONT_FACE 0x9b /* sceGuFrontFace: 0 for GU_CW, 1 for GU_CCW */
#define GE_TEX_WRAP 0xc7
#define GE_TEX_FUNC 0xc9
#define GE_FOG_COLOR 0xcf
#define GE_ALPHA_FUNC 0xdb
#define GE_DEPTH_FUNC 0xde
#define GE_BLEND_FUNC 0xdf
#define GE_BLEND_FIX_A 0xe0
#define GE_BLEND_FIX_B 0xe1
#define GE_DEPTH_MASK 0xe7
#define GE_TRIANGLES 3
#define GE_PRIM_MOST 65535u /* a PRIM's count field; the next PRIM goes on from where it stopped */
#define GE_TFX_REPLACE 3
#define GE_TCC_RGB 0
#define GE_TCC_RGBA 1
#define GE_REPEAT 0
#define GE_CLAMP 1
#define GE_EQUAL 2
#define GE_GREATER 6
#define GE_GEQUAL 7
#define GE_DST_COLOR 0
#define GE_FIX 10
#define GE_ADD 0
/* GU_TEXTURE_16BIT | GU_VERTEX_16BIT | GU_INDEX_16BIT | GU_TRANSFORM_3D, psp_ge.c's draw_pass */
#define GE_COMPACT_VTYPE ((2u << 0) | (2u << 7) | (2u << 11))

/* a texture bind slot: one a distinct key a BSP (its base maps' and its
 * lightmap pages'), CALLed by every chunk list drawing with it (spec section
 * 3b's r3: binds of resident textures only, written on change). Baked
 * unbound: a base slot turns the texture off (the old path's flat draw when
 * the bind fails), a lightmap slot only returns (its pass is switched off,
 * see lightmap_switch). The level pass writes a bound slot's words when its
 * texture is resident and its address changes (TODO d1-pass): psp_tex.c's
 * bind words inline (bind_block's 48 words at most), never a CALL to its
 * bind block, since GE CALLs nest two deep (findings/ge_audit_2026-11-27.md
 * item 12: the level pass CALLs the chunk's list, the list CALLs this); a base
 * slot for a texture without alpha also turns the alpha test off and sets
 * the RGB colour function, as the old path's base_alpha does */
#define DRAWBOX_SLOT_WORDS 48
#define DRAWBOX_SLOT_LIGHTMAP 1 /* a slot's kind: 0 a base map's psp_tex key, 1 a lightmap page's bitmap */
/* the fog slot: the colour the lightmap pass puts back (the frame's fog
 * colour), written each frame by the level pass (TODO d1-pass); baked as RET */
#define DRAWBOX_FOG_SLOT_WORDS 4

/* a chunk's pass, as structure_render_lightmaps splits a material today
 * (structure_render.c: a shader not transparent is drawn, a transparent one
 * goes to the transparent queue, with the fog offset when the material's
 * fog-plane flag is set) */
enum
{
	DRAWBOX_PASS_OPAQUE,
	DRAWBOX_PASS_FOG_PLANE,
	DRAWBOX_PASS_SEE_THROUGH,
	DRAWBOX_PASSES
};

/* a (cluster, material) chunk, 32 B (one cache half); offsets into the block.
 * base_key, lightmap_key, color and alpha_tested are its material's. list_at
 * is its baked GE list (bake_list), DRAWBOX_NONE when its material has no
 * pool (too wide, or not in the pack: the old path's floats draw it).
 * lightmap_switch is the list word where its lightmap pass's switch is (BASE
 * and JUMP past the pass: off; two NOPs: on), 0 when it has no lightmap pass */
struct drawbox_chunk
{
	unsigned short material; /* its place in level.materials */
	unsigned char pass, alpha_tested;
	unsigned int base_key, lightmap_key, color;
	unsigned int index_at; /* the run: index_count 16-bit vertex indices into the material's pool */
	unsigned int list_at;
	unsigned short list_words, lightmap_switch;
	unsigned int index_count;
};

/* a cluster's chunks, consecutive in level.chunks */
struct drawbox_cluster
{
	unsigned int first_chunk, chunk_count;
};

typedef char drawbox_chunk_size_check[sizeof(struct drawbox_chunk) == 32 ? 1 : -1];
typedef char drawbox_cluster_size_check[sizeof(struct drawbox_cluster) == 8 ? 1 : -1];

/* a leaf's surface reference as the tag holds it (8 B: surface, bsp3d node;
 * structures.c checks the size, the type isn't in a header) */
struct drawbox_surface_reference
{
	long surface_index, bsp3d_node_index;
};

#define DRAWBOX_NONE 0xffffffffu
#define DRAWBOX_ALIGN(n) (((n) + 15u) & ~15u)
#define DRAWBOX_FOG_PLANE_FLAG 2 /* structure_render.c's _structure_material_fog_plane_bit, 1 */

static struct
{
	void *allocated; /* malloc's; block is it rounded up to 16 bytes (the port's malloc.h has no memalign) */
	char *block; /* one block a BSP */
	unsigned int bytes;
	struct drawbox_material *materials; /* in the block, the BSP's lightmaps' materials in order */
	long material_count;
	short bsp_index;
	struct drawbox_cluster *clusters; /* in the block, one a BSP cluster */
	long cluster_count;
	struct drawbox_chunk *chunks; /* in the block, cluster by cluster, each cluster's by material */
	long chunk_count;
	unsigned short *indices; /* in the block, the chunks' runs in chunk order */
	unsigned int index_count;
	unsigned int *matrices; /* in the block, DRAWBOX_MATRIX_WORDS a material */
	float origin[3]; /* the held origin the matrices are written from */
	unsigned int *slot_keys; /* in the block, 2 words a slot: key, kind */
	unsigned int *slots; /* in the block, DRAWBOX_SLOT_WORDS a slot */
	long slot_count, slot_room;
	unsigned int *fog_slot; /* in the block, DRAWBOX_FOG_SLOT_WORDS */
	unsigned int *lists; /* in the block, the chunks' lists in chunk order */
	unsigned int list_words, list_room;
	unsigned short *order; /* in the block, d1-lookup: the materials with pack vertices by vertex_address */
	long order_count;
} level = {NULL, NULL, 0, NULL, 0, -1, NULL, 0, NULL, 0, NULL, 0, NULL, {0.0f, 0.0f, 0.0f},
	NULL, NULL, 0, 0, NULL, NULL, 0, 0, NULL, 0};

/* a float as the GE's 24-bit one (its top 24 bits) */
static unsigned int ge_float(float value)
{
	union { float f; unsigned int u; } bits;

	bits.f = value;
	return bits.u >> 8;
}

/* the material matrix table from the held origin: per material, compact_begin's
 * matrix (scale COMPACT_SCALE, translation its lattice origin) less the origin,
 * in sceGuSetMatrix's GU_MODEL order (x, y, z, w columns, 3 rows) */
void drawbox_level_matrices(float const origin[3])
{
	long k;

	if (!level.matrices)
		return;
	level.origin[0] = origin[0];
	level.origin[1] = origin[1];
	level.origin[2] = origin[2];
	for (k = 0; k < level.material_count; k++)
	{
		unsigned int *w = level.matrices + DRAWBOX_MATRIX_WORDS * k;
		struct drawbox_material const *material = &level.materials[k];
		float m[12] = {COMPACT_SCALE, 0.0f, 0.0f, 0.0f, COMPACT_SCALE, 0.0f, 0.0f, 0.0f, COMPACT_SCALE,
			material->compact_origin[0] - origin[0], material->compact_origin[1] - origin[1],
			material->compact_origin[2] - origin[2]};
		int i;

		w[0] = GE_CMD(GE_MODEL_SELECT, 0);
		for (i = 0; i < 12; i++)
			w[1 + i] = GE_CMD(GE_MODEL_DATA, ge_float(m[i]));
		w[13] = GE_CMD(GE_RET, 0);
		w[14] = w[15] = 0; /* NOP */
	}
	/* the GE reads it from memory: a list read through the cache hangs it
	 * (findings/ge_audit_2026-11-27.md item 12) */
	if (level.material_count > 0)
		sceKernelDcacheWritebackRange(level.matrices, (unsigned int)level.material_count * DRAWBOX_MATRIX_WORDS * 4);
}

/* an address word with its BASE before it, as pspgu's sceGuCallList and
 * sceGuDrawArray send them */
static unsigned int *emit_address(unsigned int *w, unsigned int op, void const *at)
{
	unsigned int address = (unsigned int)at;

	*w++ = GE_CMD(GE_BASE, (address >> 8) & 0xf0000u);
	*w++ = GE_CMD(op, address);
	return w;
}

/* count indices as triangles, a PRIM each GE_PRIM_MOST */
static unsigned int *emit_prims(unsigned int *w, unsigned int count)
{
	while (count > 0)
	{
		unsigned int n = count > GE_PRIM_MOST ? GE_PRIM_MOST : count;

		*w++ = GE_CMD(GE_PRIM, (GE_TRIANGLES << 16) | n);
		count -= n;
	}
	return w;
}

static unsigned int prim_words(unsigned int count)
{
	return (count + GE_PRIM_MOST - 1) / GE_PRIM_MOST;
}


/* d1-heapA: the words bake_list writes for a chunk of a pooled material,
 * counted section by section from its emits (an emit_address is 2 words):
 * pass 1 from LIGHTING to the ALPHA_TEST after its PRIMs, 23; pass 2 when lit,
 * the JUMP to the DEPTH_FUNC it lands past, 24; the tail to RET, 5. A change to
 * bake_list changes these (bakesteps logs a chunk where the two part) */
#define LIST_PASS1_WORDS (5 + 2 + 4 + 2 + 5 + 2 + 2 + 1)
#define LIST_PASS2_WORDS (2 + 2 + 11 + 2 + 2 + 1 + 2 + 2)
#define LIST_TAIL_WORDS 5
static unsigned int list_words_exact(int lit, unsigned int count)
{
	if (count == 0)
		return 0;
	return LIST_PASS1_WORDS + prim_words(count) + LIST_TAIL_WORDS +
		(lit ? LIST_PASS2_WORDS + prim_words(count) : 0);
}

/* the bind slot of (key, kind), its offset into the block; a slot is taken
 * the first time a key is asked for, baked unbound (see DRAWBOX_SLOT_WORDS) */
static unsigned int slot_at(unsigned int key, unsigned int kind)
{
	long k;
	unsigned int *w;

	for (k = 0; k < level.slot_count; k++)
		if (level.slot_keys[2 * k] == key && level.slot_keys[2 * k + 1] == kind)
			return (unsigned int)((char *)(level.slots + DRAWBOX_SLOT_WORDS * k) - level.block);
	if (level.slot_count == level.slot_room)
		return DRAWBOX_NONE; /* not reached: the room is the distinct keys counted before */
	k = level.slot_count++;
	level.slot_keys[2 * k] = key;
	level.slot_keys[2 * k + 1] = kind;
	w = level.slots + DRAWBOX_SLOT_WORDS * k;
	memset(w, 0, DRAWBOX_SLOT_WORDS * 4);
	if (kind == DRAWBOX_SLOT_LIGHTMAP)
		w[0] = GE_CMD(GE_RET, 0);
	else
	{
		w[0] = GE_CMD(GE_TEXTURE, 0);
		w[1] = GE_CMD(GE_RET, 0);
	}
	return (unsigned int)((char *)w - level.block);
}

/* the lists' words by spec 3b's requirements, for the bake's log line (the
 * d1-bake row): r1 the fixed light block (lighting off, the flat ambient
 * colour and alpha), r2's switch (the JUMP over the lightmap pass) and the
 * pass's own words, r3 the CALLs to the bind slots and the fog slot. Summed
 * over a BSP's lists; the slots' own words are slot_count x DRAWBOX_SLOT_WORDS */
static struct { unsigned int r1, r2_switch, r2_pass, r3_calls; } list_parts;

/* a chunk's GE list at w, as the old path's lightmap draw sends a material
 * (psp_ge.c's level draw, build 20 on: cull, pass 1 the base map, pass 2 the
 * lightmap multiplied in where pass 1 drew; draw_pass's compact form through
 * compact_begin's matrix and texture scale). r1-r3 (spec section 3b): the
 * lighting written off every list (the level's fixed light block: it has no
 * lights); the lightmap pass a switch the level pass flips (r2: CALLs nest two
 * deep, so the pass sits in the list and is JUMPed over, not CALLed); the binds
 * a slot (r3). Its words, or 0 when its material has no pool */
static unsigned int bake_list(struct drawbox_chunk *chunk, unsigned int *w, unsigned int cull, unsigned int front)
{
	struct drawbox_material const *material = &level.materials[chunk->material];
	unsigned int *start = w, *jump;
	void const *indices = level.block + chunk->index_at;

	chunk->lightmap_switch = 0;
	if (material->base_at == DRAWBOX_NONE || chunk->index_count == 0)
		return 0;
	*w++ = GE_CMD(GE_LIGHTING, 0);
	*w++ = GE_CMD(GE_FRONT_FACE, front);
	*w++ = GE_CMD(GE_CULL, cull);
	*w++ = GE_CMD(GE_AMBIENT_COLOR, chunk->color); /* the flat colour when the base slot is unbound */
	*w++ = GE_CMD(GE_AMBIENT_ALPHA, chunk->color >> 24);
	list_parts.r1 += 3; /* LIGHTING, AMBIENT_COLOR, AMBIENT_ALPHA */
	list_parts.r3_calls += 2; /* the base slot's CALL, below */
	w = emit_address(w, GE_CALL, level.block + material->matrix_at);
	/* pass 1: the base map; the slot comes after the alpha test so a bound
	 * texture without alpha can turn it off */
	*w++ = GE_CMD(GE_TEX_FUNC, ((chunk->alpha_tested ? GE_TCC_RGBA : GE_TCC_RGB) << 8) | GE_TFX_REPLACE);
	*w++ = GE_CMD(GE_TEX_WRAP, (GE_REPEAT << 8) | GE_REPEAT);
	*w++ = GE_CMD(GE_ALPHA_FUNC, GE_GREATER | (0x7f << 8) | (0xff << 16));
	*w++ = GE_CMD(GE_ALPHA_TEST, chunk->alpha_tested ? 1 : 0);
	w = emit_address(w, GE_CALL, level.block + material->base_slot_at);
	*w++ = GE_CMD(GE_TEX_SCALE_U, ge_float(material->uv_scale[0]));
	*w++ = GE_CMD(GE_TEX_SCALE_V, ge_float(material->uv_scale[1]));
	*w++ = GE_CMD(GE_TEX_OFFSET_U, 0);
	*w++ = GE_CMD(GE_TEX_OFFSET_V, 0);
	*w++ = GE_CMD(GE_VTYPE, GE_COMPACT_VTYPE);
	w = emit_address(w, GE_IADDR, indices);
	w = emit_address(w, GE_VADDR, level.block + material->base_at);
	w = emit_prims(w, chunk->index_count);
	*w++ = GE_CMD(GE_ALPHA_TEST, 0);
	if (material->lightmap_at != DRAWBOX_NONE)
	{
		/* pass 2: the lightmap, depth EQUAL, src x dst, the fog white */
		chunk->lightmap_switch = (unsigned short)(w - start);
		jump = w;
		w += 2;
		w = emit_address(w, GE_CALL, level.block + material->lightmap_slot_at);
		*w++ = GE_CMD(GE_TEX_FUNC, (GE_TCC_RGB << 8) | GE_TFX_REPLACE);
		*w++ = GE_CMD(GE_TEX_WRAP, (GE_CLAMP << 8) | GE_CLAMP);
		*w++ = GE_CMD(GE_TEX_SCALE_U, ge_float(32768.0f / 32767.0f));
		*w++ = GE_CMD(GE_TEX_SCALE_V, ge_float(32768.0f / 32767.0f));
		*w++ = GE_CMD(GE_DEPTH_FUNC, GE_EQUAL);
		*w++ = GE_CMD(GE_DEPTH_MASK, 1);
		*w++ = GE_CMD(GE_FOG_COLOR, 0xffffff);
		*w++ = GE_CMD(GE_BLEND_FUNC, GE_DST_COLOR | (GE_FIX << 4) | (GE_ADD << 8));
		*w++ = GE_CMD(GE_BLEND_FIX_A, 0);
		*w++ = GE_CMD(GE_BLEND_FIX_B, 0);
		*w++ = GE_CMD(GE_BLEND, 1);
		w = emit_address(w, GE_IADDR, indices);
		w = emit_address(w, GE_VADDR, level.block + material->lightmap_at);
		w = emit_prims(w, chunk->index_count);
		*w++ = GE_CMD(GE_BLEND, 0);
		w = emit_address(w, GE_CALL, level.fog_slot);
		*w++ = GE_CMD(GE_DEPTH_MASK, 0);
		*w++ = GE_CMD(GE_DEPTH_FUNC, GE_GEQUAL);
		/* off until the level pass binds the page (TODO d1-pass): the old
		 * path skips pass 2 when psp_tex_bind_lightmap fails */
		emit_address(jump, GE_JUMP, w);
		list_parts.r2_switch += 2;
		list_parts.r3_calls += 4; /* the lightmap slot's and the fog slot's CALLs */
		list_parts.r2_pass += (unsigned int)(w - jump) - 2 - 4;
	}
	*w++ = GE_CMD(GE_TEX_SCALE_U, ge_float(1.0f));
	*w++ = GE_CMD(GE_TEX_SCALE_V, ge_float(1.0f));
	*w++ = GE_CMD(GE_TEXTURE, 0);
	*w++ = GE_CMD(GE_CULL, 0);
	*w++ = GE_CMD(GE_RET, 0);
	return (unsigned int)(w - start);
}

/* the draw state psp_fixups.py's lightmap draw works out for a material's
 * shader and hands psp_environment_draw (psp_fixups.py:623-732, build 20): the
 * colour from the shader's address, and for an environment shader (type 3 at
 * +36) its base map's key (the map at +148, its relief version when the pack
 * has one) and its alpha test (+40 bit 0); the lightmap key is the BSP's
 * lightmap page's bitmap, as structure_render_lightmaps begins it, and only
 * when the material's lightmap vertices follow its own. The detail and glow
 * states that draw also sets are per frame and not baked here */
static void material_state(struct structure_bsp const *bsp, struct structure_lightmap const *lightmap,
	struct structure_material const *material, int lit, struct drawbox_material *out)
{
	char const *shader = material->shader.index == NONE ? NULL :
		(char const *)shader_definition_get(material->shader.index);
	unsigned long hash = (unsigned long)shader * 2654435761UL;
	unsigned int r = 96 + ((hash >> 8) & 0x7F), g = 96 + ((hash >> 16) & 0x7F), b = 80 + ((hash >> 24) & 0x5F);

	out->color = 0xFF000000u | (b << 16) | (g << 8) | r;
	out->base_key = 0;
	out->alpha_tested = 0;
	if (shader && *(short const *)(shader + 36) == 3)
	{
		out->base_key = psp_relief_key(psp_tex_bitmap_key(*(long const *)(shader + 148), 0));
		out->alpha_tested = *(unsigned short const *)(shader + 40) & 1;
	}
	out->lightmap_key = 0;
	if (lit && bsp->lightmap_group.index != NONE)
		out->lightmap_key = (unsigned int)bitmap_group_try_and_get_bitmap(bsp->lightmap_group.index, lightmap->bitmap_index);
}

void drawbox_level_free(void)
{
	/* bakesteps: each free, from the bake or an engine unload site (d1bake-boot
	 * 47943475588 stopped before the bake's stage line) */
	/* d1bake-boot 47946285207, 47948098299: free(NULL) stops this build (the
	 * freeguard run passed it, the plain one didn't), so every free here goes
	 * through DRAWBOX_FREE */
	int steps = psp_keep("bakesteps");

	if (steps)
		platform_log("bakesteps: free, allocated %08x, level at %08x, %u bytes", (unsigned int)level.allocated,
			(unsigned int)&level, (unsigned int)sizeof(level));
	DRAWBOX_FREE(level.allocated);
	if (steps)
		platform_log("bakesteps: free returned");
	memset(&level, 0, sizeof(level));
	if (steps)
		platform_log("bakesteps: cleared");
	level.bsp_index = -1;
	if (psp_keep("bakesteps"))
		platform_log("bakesteps: freed");
}

/* the material's pack address and whether its lightmap's vertices follow its
 * own there (as psp_environment_draw reads them: vertex_buffer + 1); 0 when
 * the material isn't the compressed kind in the pack */
static unsigned int material_address(struct structure_material const *material, int *lit)
{
	struct vertex_buffer const *base = &material->vertices, *lightmap = &material->lightmap_vertices;
	unsigned int address, lightmap_address;

	*lit = 0;
	if (base->type != _rasterizer_vertex_type_environment_compressed || !base->hardware_format || base->count <= 0)
		return 0;
	address = ((unsigned int const *)base->hardware_format)[1];
	if (!psp_geo_external(address))
		return 0;
	if (lightmap->hardware_format && lightmap->count == base->count)
	{
		lightmap_address = ((unsigned int const *)lightmap->hardware_format)[1];
		*lit = lightmap_address == address + psp_geo_level_stride() * (unsigned int)base->count;
	}
	return address;
}

#define FOR_EACH_MATERIAL(bsp, k, material) \
	for (lightmap_index = 0, k = 0; lightmap_index < (bsp)->lightmaps.count; lightmap_index++) \
		for (lightmap = TAG_BLOCK_GET_ELEMENT(&(bsp)->lightmaps, lightmap_index, struct structure_lightmap), \
			material_index = 0; material_index < lightmap->materials.count; material_index++, k++) \
			if ((material = TAG_BLOCK_GET_ELEMENT(&lightmap->materials, material_index, struct structure_material)) != NULL)

/* a material's pass (see DRAWBOX_PASS_OPAQUE) */
static int material_pass(struct structure_material const *material)
{
	struct shader *shader;

	if (material->shader.index == NONE)
		return DRAWBOX_PASS_OPAQUE;
	shader = shader_definition_get(material->shader.index);
	if (!shader || !shader_type_is_transparent(shader->base.type))
		return DRAWBOX_PASS_OPAQUE;
	return (material->flags & DRAWBOX_FOG_PLANE_FLAG) ? DRAWBOX_PASS_FOG_PLANE : DRAWBOX_PASS_SEE_THROUGH;
}

struct drawbox_walk
{
	long chunks, passes[DRAWBOX_PASSES];
	unsigned int indices, list_words; /* list_words: list_words_exact summed a chunk */
};

/* d1-heapA: a chunk of material k and count indices closes: its list's words
 * into the walk (lit as the bake's pool reads it, material_address) */
static void walk_close_chunk(struct drawbox_walk *walk, struct structure_material const *material, unsigned int count)
{
	int lit;

	if (material && count && material_address(material, &lit))
		walk->list_words += list_words_exact(lit, count);
}

/* the chunks, as FIXES_DRAWBYTES's census walks them (Sierra-III 80d30852):
 * per cluster, the surfaces its leaves' references reach, each once (a bit a
 * surface), then in surface order, so by material (material_of is in
 * first_surface_index order, the surfaces' runs not overlapping: the caller
 * checks), a chunk a material reached. Counts only, or with fill the cluster
 * table, the chunk records and the index runs written into the block */
static void walk_chunks(struct structure_bsp *bsp, struct structure_material *const *material_of, long materials,
	unsigned char *bits, int fill, struct drawbox_walk *walk)
{
	long cluster, surfaces = bsp->surfaces.count, bytes = surfaces / 8 + 1;
	struct structure_leaf *leaves = bsp->leaves.count > 0 ?
		TAG_BLOCK_GET_ELEMENT(&bsp->leaves, 0, struct structure_leaf) : NULL;
	struct drawbox_surface_reference *references = bsp->surface_references.count > 0 ?
		TAG_BLOCK_GET_ELEMENT(&bsp->surface_references, 0, struct drawbox_surface_reference) : NULL;
	struct structure_surface *surface_list = surfaces > 0 ?
		TAG_BLOCK_GET_ELEMENT(&bsp->surfaces, 0, struct structure_surface) : NULL;

	memset(walk, 0, sizeof(*walk));
	for (cluster = 0; cluster < bsp->clusters.count; cluster++)
	{
		long leaf_index, byte, k = 0, current = -1;
		struct drawbox_chunk *chunk = NULL;
		unsigned int open_count = 0; /* d1-heapA: the open chunk's indices */

		if (fill)
		{
			level.clusters[cluster].first_chunk = (unsigned int)walk->chunks;
			level.clusters[cluster].chunk_count = 0;
		}
		if (!leaves || !references || !surface_list)
			continue;
		memset(bits, 0, bytes);
		for (leaf_index = 0; leaf_index < bsp->leaves.count; leaf_index++)
		{
			struct structure_leaf const *leaf = &leaves[leaf_index];
			long r;

			if (leaf->cluster_index != cluster)
				continue;
			for (r = 0; r < leaf->surface_reference_count; r++)
			{
				long reference = leaf->first_surface_reference_index + r, s;

				if (reference < 0 || reference >= bsp->surface_references.count)
					continue;
				s = references[reference].surface_index;
				if (s >= 0 && s < surfaces)
					bits[s >> 3] |= (unsigned char)(1 << (s & 7));
			}
		}
		for (byte = 0; byte < bytes && k < materials; byte++)
		{
			long b;

			if (!bits[byte])
				continue;
			for (b = 0; b < 8; b++)
			{
				long s = byte * 8 + b;
				struct structure_material const *material;

				if (!(bits[byte] & (1 << b)))
					continue;
				while (k < materials && s >= material_of[k]->first_surface_index + material_of[k]->surface_count)
					k++;
				if (k == materials)
					break;
				material = material_of[k];
				if (s < material->first_surface_index)
					continue; /* in no material */
				if (k != current)
				{
					int pass = material_pass(material);

					if (current >= 0)
						walk_close_chunk(walk, material_of[current], open_count);
					open_count = 0;
					current = k;
					if (fill)
					{
						chunk = &level.chunks[walk->chunks];
						memset(chunk, 0, sizeof(*chunk));
						chunk->material = (unsigned short)k;
						chunk->pass = (unsigned char)pass;
						chunk->alpha_tested = (unsigned char)level.materials[k].alpha_tested;
						chunk->base_key = level.materials[k].base_key;
						chunk->lightmap_key = level.materials[k].lightmap_key;
						chunk->color = level.materials[k].color;
						chunk->index_at = (unsigned int)((char *)(level.indices + walk->indices) - level.block);
						level.clusters[cluster].chunk_count++;
					}
					walk->chunks++;
					walk->passes[pass]++;
				}
				if (fill)
				{
					unsigned short *run = level.indices + walk->indices;

					run[0] = surface_list[s].vertex_indices[0];
					run[1] = surface_list[s].vertex_indices[1];
					run[2] = surface_list[s].vertex_indices[2];
					chunk->index_count += 3;
				}
				walk->indices += 3;
				open_count += 3;
			}
		}
		if (current >= 0)
			walk_close_chunk(walk, material_of[current], open_count);
	}
}

void drawbox_level_bake(struct structure_bsp *bsp, short bsp_index)
{
	struct structure_lightmap *lightmap;
	struct structure_material *material, **material_of = NULL;
	long lightmap_index, material_index, k, materials = 0, pooled = 0, wide = 0, unpacked = 0, most = 0, sorted = 1;
	long most_all = 0, bake_walls = 0, bake_vertices = 0, bake_unpooled = 0;
	unsigned int stride, bytes, at, vertex_bytes = 0, normal_bytes = 0, bake_bytes = 0, record_bytes, list_room = 0;
	unsigned int *keys = NULL, cull, front;
	long key_count = 0, slots = 0, listed = 0;
	float *scratch = NULL;
	char *pack_bytes = NULL;
	unsigned char *bits = NULL;
	struct drawbox_walk walk;
	int lit;

	/* "bakesteps" (d1bake-boot's crash at the first bake, never reached its log
	 * line, sierra-batch 47933837345): a line at each stage, a material each.
	 * The entry line comes before any other call (47943475588: every build
	 * stopped before the stage line, so it may never have been entered) */
	int steps = psp_keep("bakesteps");

	if (steps)
		platform_log("bakesteps: enter bsp %d at %08x, level %08x allocated %08x", (int)bsp_index,
			(unsigned int)bsp, (unsigned int)&level, (unsigned int)level.allocated);
	/* "nobake" (d1bake-boot 47936567495: the on runs died at 1 s with no
	 * bakesteps line): the unit linked, the bake never run */
	if (psp_keep("nobake"))
		return;
	stride = psp_geo_level_stride();
	if (steps)
		platform_log("bakesteps: stride %u; freeing", stride);
	drawbox_level_free();
	memset(&list_parts, 0, sizeof(list_parts));
	if (steps)
		platform_log("bakesteps: bsp %d at %08x: %ld lightmaps, %ld surfaces, %ld clusters, %ld leaves, %ld refs, stride %u",
			(int)bsp_index, (unsigned int)bsp, bsp ? bsp->lightmaps.count : -1L, bsp ? bsp->surfaces.count : -1L,
			bsp ? bsp->clusters.count : -1L, bsp ? bsp->leaves.count : -1L, bsp ? bsp->surface_references.count : -1L,
			stride);
	if (!bsp)
		return;
	/* sizes first: the materials' records, the cluster table, the chunks'
	 * records and index runs (a counting walk), then each pool (16-byte aligned) */
	FOR_EACH_MATERIAL(bsp, k, material)
		;
	materials = k; /* every material's record, by its place in the lightmaps' order */
	material_of = materials > 0 ? (struct structure_material **)malloc(materials * sizeof(*material_of)) : NULL;
	bits = (unsigned char *)malloc(bsp->surfaces.count / 8 + 1);
	keys = materials > 0 ? (unsigned int *)malloc(materials * 4 * sizeof(*keys)) : NULL;
	if ((materials > 0 && (!material_of || !keys)) || !bits)
	{
		platform_log("drawbox level: bsp %d: no memory for the walk", (int)bsp_index);
		DRAWBOX_FREE(material_of);
		DRAWBOX_FREE(bits);
		DRAWBOX_FREE(keys);
		return;
	}
	/* the bind slots' room: the distinct (key, kind) pairs, as material_state
	 * works them out again below */
	FOR_EACH_MATERIAL(bsp, k, material)
	{
		struct drawbox_material state;
		unsigned int pair[4];
		long p, q;

		if (steps)
			platform_log("bakesteps: key %ld: shader %ld, lightmap bitmap %d", k, (long)material->shader.index,
				(int)lightmap->bitmap_index);
		material_state(bsp, lightmap, material, material_address(material, &lit) && lit, &state);
		pair[0] = state.base_key; pair[1] = 0;
		pair[2] = state.lightmap_key; pair[3] = DRAWBOX_SLOT_LIGHTMAP;
		for (p = 0; p < 2; p++)
		{
			for (q = 0; q < key_count; q++)
				if (keys[2 * q] == pair[2 * p] && keys[2 * q + 1] == pair[2 * p + 1])
					break;
			if (q == key_count)
			{
				keys[2 * key_count] = pair[2 * p];
				keys[2 * key_count + 1] = pair[2 * p + 1];
				key_count++;
			}
		}
	}
	DRAWBOX_FREE(keys);
	slots = key_count;
	if (material_of)
		memset(material_of, 0, materials * sizeof(*material_of));
	FOR_EACH_MATERIAL(bsp, k, material)
	{
		material_of[k] = material;
		if (k > 0 && (!material_of[k - 1] ||
			material->first_surface_index < material_of[k - 1]->first_surface_index + material_of[k - 1]->surface_count))
			sorted = 0;
	}
	for (k = 0; k < materials; k++)
		if (!material_of[k])
			sorted = 0;
	if (steps)
		platform_log("bakesteps: %ld materials, %ld slots, sorted %ld", materials, slots, sorted);
	if (sorted)
		walk_chunks(bsp, material_of, materials, bits, 0, &walk);
	else
		memset(&walk, 0, sizeof(walk));
	if (steps)
		platform_log("bakesteps: counted %ld chunks, %u indices", walk.chunks, walk.indices);
	record_bytes = DRAWBOX_ALIGN(materials * sizeof(struct drawbox_material)) +
		DRAWBOX_ALIGN(bsp->clusters.count * sizeof(struct drawbox_cluster)) +
		DRAWBOX_ALIGN(walk.chunks * sizeof(struct drawbox_chunk)) + materials * DRAWBOX_MATRIX_WORDS * 4 +
		DRAWBOX_ALIGN(slots * 2 * 4) + slots * DRAWBOX_SLOT_WORDS * 4 + DRAWBOX_FOG_SLOT_WORDS * 4 +
		DRAWBOX_ALIGN(materials * sizeof(unsigned short));
	/* the lists' room (d1-heapA): list_words_exact a chunk, summed by the
	 * counting walk; a chunk whose material won't pool (not in the pack, or
	 * too wide) is counted and writes none */
	list_room = walk.list_words;
	bytes = record_bytes + DRAWBOX_ALIGN(walk.indices * sizeof(unsigned short)) + DRAWBOX_ALIGN(list_room * 4);
	FOR_EACH_MATERIAL(bsp, k, material)
	{
		unsigned int address = material_address(material, &lit);

		if (address)
		{
			/* d1-bakepool: its wall's bake vertices after its own, in the
			 * pools and the normals */
			const float *added_vertices;
			long all = material->vertices.count +
				(long)psp_ge_bake_vertices(address, (unsigned int)material->vertices.count, &added_vertices);

			bytes += DRAWBOX_ALIGN(all * DRAWBOX_COMPACT_BYTES) * (lit ? 2 : 1) + DRAWBOX_ALIGN(all * DRAWBOX_NORMAL_BYTES);
			if (material->vertices.count > most)
				most = material->vertices.count;
			if (all > most_all)
				most_all = all;
		}
	}
	level.allocated = malloc(bytes + 15);
	level.block = level.allocated ? (char *)(((unsigned int)level.allocated + 15u) & ~15u) : NULL;
	scratch = most_all > 0 ? (float *)malloc(most_all * 2 * DRAWBOX_GE_VERTEX_BYTES) : NULL;
	/* d1-pool: the pack's bytes come in by a synchronous read into one reusable
	 * buffer, the largest material's count * (stride + 8); psp_geo_lock, the
	 * streaming cache, read at most SYNC_FRAME_BUDGET a frame and gave NULL on
	 * a miss (b30 pooled 16 of 117 at d1bake-emu) */
	pack_bytes = most > 0 ? (char *)malloc((unsigned int)most * (stride + 8u)) : NULL;
	if (steps)
		platform_log("bakesteps: block %u bytes at %08x, scratch %ld vertices at %08x, pack bytes %08x", bytes,
			(unsigned int)level.block, most_all, (unsigned int)scratch, (unsigned int)pack_bytes);
	if (!level.block || (most > 0 && (!scratch || !pack_bytes)))
	{
		platform_log("drawbox level: bsp %d: no memory for %u bytes", (int)bsp_index, bytes);
		DRAWBOX_FREE(pack_bytes);
		DRAWBOX_FREE(scratch);
		DRAWBOX_FREE(material_of);
		DRAWBOX_FREE(bits);
		drawbox_level_free();
		return;
	}
	level.bytes = bytes;
	level.bsp_index = bsp_index;
	level.materials = (struct drawbox_material *)level.block;
	level.material_count = materials;
	at = DRAWBOX_ALIGN(materials * sizeof(struct drawbox_material));
	level.clusters = (struct drawbox_cluster *)(level.block + at);
	level.cluster_count = bsp->clusters.count;
	at += DRAWBOX_ALIGN(bsp->clusters.count * sizeof(struct drawbox_cluster));
	level.chunks = (struct drawbox_chunk *)(level.block + at);
	level.chunk_count = walk.chunks;
	at += DRAWBOX_ALIGN(walk.chunks * sizeof(struct drawbox_chunk));
	level.indices = (unsigned short *)(level.block + at);
	level.index_count = walk.indices;
	at += DRAWBOX_ALIGN(walk.indices * sizeof(unsigned short));
	level.matrices = (unsigned int *)(level.block + at);
	at += materials * DRAWBOX_MATRIX_WORDS * 4;
	level.slot_keys = (unsigned int *)(level.block + at);
	at += DRAWBOX_ALIGN(slots * 2 * 4);
	level.slots = (unsigned int *)(level.block + at);
	level.slot_room = slots;
	at += slots * DRAWBOX_SLOT_WORDS * 4;
	level.fog_slot = (unsigned int *)(level.block + at);
	level.fog_slot[0] = GE_CMD(GE_RET, 0);
	level.fog_slot[1] = level.fog_slot[2] = level.fog_slot[3] = 0;
	at += DRAWBOX_FOG_SLOT_WORDS * 4;
	level.order = (unsigned short *)(level.block + at);
	at += DRAWBOX_ALIGN(materials * sizeof(unsigned short));
	level.lists = (unsigned int *)(level.block + at);
	level.list_room = list_room;
	at += DRAWBOX_ALIGN(list_room * 4);
	FOR_EACH_MATERIAL(bsp, k, material)
	{
		struct drawbox_material *pool = &level.materials[k];
		unsigned int address = material_address(material, &lit);
		long count = material->vertices.count, i, axis, added, all;
		float low[3] = {1e30f, 1e30f, 1e30f}, high[3] = {-1e30f, -1e30f, -1e30f};
		static float const origin[3] = {0.0f, 0.0f, 0.0f};
		const float *added_vertices = NULL;
		float *base, *lightmap_uv;
		char const *raw = pack_bytes;
		unsigned int uv_at = (stride - 8) / 4, raw_bytes = (unsigned int)count * (stride + (lit ? 8u : 0u));
		int got;

		/* d1-bakepool: as level_stream_get, the wall's bake vertices after
		 * the material's own (indices count..all-1, the pieces' indices) */
		added = address ? (long)psp_ge_bake_vertices(address, (unsigned int)count, &added_vertices) : 0;
		all = count + added;
		base = scratch;
		lightmap_uv = scratch + all * 5;
		memset(pool, 0, sizeof(*pool));
		pool->base_at = pool->lightmap_at = pool->normals_at = DRAWBOX_NONE;
		pool->matrix_at = (unsigned int)((char *)(level.matrices + DRAWBOX_MATRIX_WORDS * k) - level.block);
		pool->vertex_address = address;
		pool->vertex_count = address ? count : 0;
		pool->vertex_lit = address && lit;
		if (steps)
			platform_log("bakesteps: pool %ld: %ld vertices at %08x, lit %d, at %u", k, count, address, lit, at);
		material_state(bsp, lightmap, material, address && lit, pool);
		pool->base_slot_at = slot_at(pool->base_key, 0);
		pool->lightmap_slot_at = slot_at(pool->lightmap_key, DRAWBOX_SLOT_LIGHTMAP);
		/* the pack's bytes: the material's rendered vertices (stride each),
		 * then its lightmap's (8 each), one block, as level_stream_get reads them */
		got = address ? psp_geo_pack_read(address, pack_bytes, raw_bytes) : 0;
		if (!address || got != (int)raw_bytes)
		{
			platform_log("drawbox level: bsp %d: material %ld not in the pack, address %08x, read %d of %u",
				(int)bsp_index, k, address, got, raw_bytes);
			unpacked++;
			bake_unpooled += added;
			continue;
		}
		for (i = 0; i < count; i++)
		{
			float const *vertex = (float const *)(raw + stride * i);
			float *b = base + 5 * i;

			b[0] = vertex[uv_at]; b[1] = vertex[uv_at + 1];
			b[2] = vertex[0]; b[3] = vertex[1]; b[4] = vertex[2];
			for (axis = 0; axis < 3; axis++)
			{
				if (b[2 + axis] < low[axis]) low[axis] = b[2 + axis];
				if (b[2 + axis] > high[axis]) high[axis] = b[2 + axis];
			}
			if (lit)
			{
				short const *texcoord = (short const *)(raw + stride * count + 8 * i + 4);
				float *l = lightmap_uv + 5 * i;

				l[0] = (texcoord[0] * 2.0f + 1.0f) * (1.0f / 65535.0f);
				l[1] = (texcoord[1] * 2.0f + 1.0f) * (1.0f / 65535.0f);
			}
		}
		/* d1-bakepool: the bake's vertices, in the copy's order (psp_ge.c's
		 * level_stream_get: x y z u v, lightmap u v as floats, word 7 the
		 * normal). Inside the wall, so as there the box is the material's own
		 * (low, high); the uv scale is fitted over all, as compact_build's */
		for (i = 0; i < added; i++)
		{
			float const *a = added_vertices + 8 * i;
			float *b = base + 5 * (count + i);

			b[0] = a[3]; b[1] = a[4];
			b[2] = a[0]; b[3] = a[1]; b[4] = a[2];
			if (lit)
			{
				float *l = lightmap_uv + 5 * (count + i);

				l[0] = a[5]; l[1] = a[6];
			}
		}
		if (!psp_ge_compact_fit(low, high, base, (int)all, pool->compact_origin, pool->uv_scale))
		{
			wide++;
			bake_unpooled += added;
			continue;
		}
		pool->count = all;
		pool->base_at = at;
		at += DRAWBOX_ALIGN(all * DRAWBOX_COMPACT_BYTES);
		if (lit)
		{
			pool->lightmap_at = at;
			at += DRAWBOX_ALIGN(all * DRAWBOX_COMPACT_BYTES);
		}
		/* world positions, origin 0: the held origin (spec section 4) is the
		 * material matrix table's (drawbox_level_matrices) */
		psp_ge_compact_encode(base, lit ? lightmap_uv : NULL, (int)all, origin, pool->compact_origin, pool->uv_scale,
			(short *)(level.block + pool->base_at), lit ? (short *)(level.block + pool->lightmap_at) : NULL);
		vertex_bytes += DRAWBOX_ALIGN(count * DRAWBOX_COMPACT_BYTES) * (lit ? 2 : 1);
		/* d1-normals: the normals beside the pool, from the word the copy keeps
		 * (psp_ge.c's level_stream_get: ((const unsigned int *)vertex)[3]; a
		 * bake vertex's is its word 7). d1-heapB: 2 B a vertex, octahedral */
		pool->normals_at = at;
		for (i = 0; i < count; i++)
			((unsigned short *)(level.block + at))[i] = normal_encode(((unsigned int const *)(raw + stride * i))[3]);
		for (i = 0; i < added; i++)
			((unsigned short *)(level.block + at))[count + i] =
				normal_encode(((unsigned int const *)(added_vertices + 8 * i))[7]);
		at += DRAWBOX_ALIGN(all * DRAWBOX_NORMAL_BYTES);
		normal_bytes += DRAWBOX_ALIGN(count * DRAWBOX_NORMAL_BYTES);
		if (added)
		{
			bake_walls++;
			bake_vertices += added;
			/* what the bake adds to the block: its share of the pools and normals */
			bake_bytes += DRAWBOX_ALIGN(all * DRAWBOX_COMPACT_BYTES) * (lit ? 2 : 1) + DRAWBOX_ALIGN(all * DRAWBOX_NORMAL_BYTES) -
				(DRAWBOX_ALIGN(count * DRAWBOX_COMPACT_BYTES) * (lit ? 2 : 1) + DRAWBOX_ALIGN(count * DRAWBOX_NORMAL_BYTES));
		}
		pooled++;
	}
	DRAWBOX_FREE(pack_bytes);
	DRAWBOX_FREE(scratch);
	/* d1-lookup: every material with pack vertices (pooled or not; the decode
	 * refuses one not pooled), sorted by its address once, for
	 * drawbox_level_find's binary search (insertion sort: at most a few
	 * hundred, once a bake) */
	level.order_count = 0;
	for (k = 0; k < materials; k++)
	{
		unsigned int address = level.materials[k].vertex_address;
		long j = level.order_count;

		if (!address)
			continue;
		while (j > 0 && level.materials[level.order[j - 1]].vertex_address > address)
		{
			level.order[j] = level.order[j - 1];
			j--;
		}
		level.order[j] = (unsigned short)k;
		level.order_count++;
	}
	if (steps)
		platform_log("bakesteps: pools done at %u: %ld pooled, %ld wide, %ld unpacked", at, pooled, wide, unpacked);
	/* the chunks after the pools: each copies its material's keys, colour and
	 * alpha test */
	if (sorted)
		walk_chunks(bsp, material_of, materials, bits, 1, &walk);
	else
		memset(level.clusters, 0, level.cluster_count * sizeof(struct drawbox_cluster));
	if (steps)
		platform_log("bakesteps: chunks filled, %u indices", walk.indices);
	DRAWBOX_FREE(material_of);
	DRAWBOX_FREE(bits);
	{
		static float const zero[3] = {0.0f, 0.0f, 0.0f};

		/* origin 0 until d1-origin holds one and calls this on a hop */
		drawbox_level_matrices(zero);
	}
	/* the lists after the matrices and slots they CALL. Cull as the old
	 * level draw's (psp_ge.c's level_cull: "nocull" off, "cullflip" the
	 * other face, else LEVEL_FRONT, GU_CW) */
	cull = psp_keep("nocull") ? 0 : 1;
	front = cull && psp_keep("cullflip") ? 1 : 0;
	for (k = 0; k < level.chunk_count; k++)
	{
		struct drawbox_chunk *chunk = &level.chunks[k];
		unsigned int words = 0;
		/* d1-heapA: the room is exact (walk.list_words), so the guard asks
		 * the exact count, not the old worst case of 64 + 2 a PRIM (d1heapa-emu:
		 * the last lit chunk, 54 words, failed its 66 and went unlisted) */
		unsigned int exact = list_words_exact(level.materials[chunk->material].lightmap_at != DRAWBOX_NONE,
			chunk->index_count);

		chunk->list_at = DRAWBOX_NONE;
		if (level.list_words + exact <= level.list_room)
			words = bake_list(chunk, level.lists + level.list_words, cull, front);
		if (words == 0)
			continue;
		if (steps && words != exact)
			platform_log("bakesteps: chunk %ld wrote %u words, counted %u", k, words, exact);
		chunk->list_at = (unsigned int)((char *)(level.lists + level.list_words) - level.block);
		chunk->list_words = (unsigned short)words;
		level.list_words += words;
		listed++;
	}
	if (steps)
		platform_log("bakesteps: lists %u words of %u, %ld listed", level.list_words, level.list_room, listed);
	sceKernelDcacheWritebackRange(level.block, level.bytes);
	if (steps)
		platform_log("bakesteps: written back");
	{
		/* the port's <malloc.h> has no struct mallinfo (build 3 of sierra-batch 47930004046 failed on it);
		psp_libc.c's room helper reads it there, as psp_ge.c's heap figure does */
		extern unsigned long psp_heap_room_kb(void);
		unsigned int file_walls, file_vertices;
		int file_pending;

		/* d1-bakepool: the bake's vertices pooled (walls, vertices, KB they add
		 * to the block), those whose material isn't pooled, and the stencil
		 * file's whole (every wall, pooled or not; "pending": it waits for the
		 * load's end, after this bake, so LEVEL has none of them) */
		file_vertices = psp_ge_bake_totals(&file_walls, &file_pending);
		platform_log("drawbox level: bsp %d: bake %ld walls, %ld vertices, %u KB (%ld vertices not pooled; the file's %u walls, "
			"%u vertices%s)", (int)bsp_index, bake_walls, bake_vertices, bake_bytes / 1024, bake_unpooled, file_walls,
			file_vertices, file_pending ? ", pending" : "");
		platform_log("drawbox level: bsp %d: %ld clusters, %ld chunks (%ld opaque/%ld fog/%ld see-through, %ld listed), "
			"%ld materials (%ld pooled, %ld too wide, %ld not in the pack), %ld bind slots, %u KB vertices, %u KB normals, %u KB indices, "
			"%u KB lists, %u KB records, %u KB block; list words %u (r1 light block %u, r2 switch %u pass %u, "
			"r3 slot calls %u; slot words %lu, fog slot %u); sorted %ld; heap room after %lu KB inside, %u KB largest outside",
			(int)bsp_index, level.cluster_count, level.chunk_count, walk.passes[DRAWBOX_PASS_OPAQUE],
			walk.passes[DRAWBOX_PASS_FOG_PLANE], walk.passes[DRAWBOX_PASS_SEE_THROUGH], listed, materials, pooled, wide,
			unpacked, level.slot_count, vertex_bytes / 1024, normal_bytes / 1024, level.index_count * 2 / 1024, level.list_words * 4 / 1024,
			record_bytes / 1024, level.bytes / 1024, level.list_words, list_parts.r1, list_parts.r2_switch,
			list_parts.r2_pass, list_parts.r3_calls, (unsigned long)level.slot_count * DRAWBOX_SLOT_WORDS,
			(unsigned int)DRAWBOX_FOG_SLOT_WORDS, sorted, psp_heap_room_kb(), sceKernelMaxFreeMemSize() / 1024);
	}
}

/* d1-access-a: the two lookup readers' accessors (object lighting's
 * sample_lightmap, psp_fixups.py FIXES_36). The material by its key in LEVEL's
 * table (the last one found first: a sample asks one material's three
 * vertices), then the vertex's words read from the pack as level_stream_get's
 * copy takes them (psp_ge.c:10044-10045, :10058-10060): one synchronous read a
 * word pair, no copy and no drain. 0 when the key isn't a pooled BSP's
 * material in the pack or the index is past its vertices */
static long material_last = 0;

static struct drawbox_material const *material_of_key(unsigned int key, int vertex_index)
{
	long k;

	if (!level.materials || key == 0 || vertex_index < 0)
		return NULL;
	if (material_last >= level.material_count || level.materials[material_last].vertex_address != key)
	{
		for (k = 0; k < level.material_count && level.materials[k].vertex_address != key; k++)
			;
		if (k == level.material_count)
			return NULL;
		material_last = k;
	}
	return vertex_index < level.materials[material_last].vertex_count ? &level.materials[material_last] : NULL;
}

static int vertex_words(struct drawbox_material const *material, int vertex_index, unsigned int offset, void *out,
	unsigned int size, int lightmap)
{
	unsigned int stride = psp_geo_level_stride();
	unsigned int at = lightmap ? material->vertex_address + stride * (unsigned int)material->vertex_count +
		8u * (unsigned int)vertex_index : material->vertex_address + stride * (unsigned int)vertex_index;

	return psp_geo_pack_read(at + offset, out, size) == (int)size;
}

int drawbox_level_get_texcoords(unsigned int key, int vertex_index, float *uv, float *lightmap_uv)
{
	struct drawbox_material const *material = material_of_key(key, vertex_index);
	float base[2];
	short texcoord[2];

	if (!material || !vertex_words(material, vertex_index, psp_geo_level_stride() - 8, base, 8, 0))
		return 0;
	if (material->vertex_lit)
	{
		if (!vertex_words(material, vertex_index, 4, texcoord, 4, 1))
			return 0;
		lightmap_uv[0] = (texcoord[0] * 2.0f + 1.0f) * (1.0f / 65535.0f);
		lightmap_uv[1] = (texcoord[1] * 2.0f + 1.0f) * (1.0f / 65535.0f);
	}
	else
		lightmap_uv[0] = lightmap_uv[1] = 0.0f;
	uv[0] = base[0];
	uv[1] = base[1];
	return 1;
}

int drawbox_level_get_vertex_lighting(unsigned int key, int vertex_index, unsigned int *normal, unsigned int *radiosity)
{
	struct drawbox_material const *material = material_of_key(key, vertex_index);
	unsigned int word[1];

	if (!material || !vertex_words(material, vertex_index, 12, word, 4, 0))
		return 0;
	*normal = word[0];
	*radiosity = 0;
	if (material->vertex_lit && !vertex_words(material, vertex_index, 0, radiosity, 4, 1))
		return 0;
	return 1;
}

/* d1-lookup: the copy's pointer readers' lookup (level_stream_find's key:
 * psp_ge.c's stream_key, the pack address for vertices kept outside, else the
 * cache's address for them) by binary search of the bake's address order */
unsigned int psp_geo_address_of(const void *ptr);

struct drawbox_material const *drawbox_level_find(const void *vertices)
{
	unsigned int key = (unsigned int)vertices, external;
	long low = 0, high = level.order_count, mid;

	if (!level.order || !vertices)
		return NULL;
	if (!psp_geo_external(key))
	{
		external = psp_geo_address_of(vertices);
		if (external)
			key = external;
	}
	while (low < high)
	{
		mid = (low + high) / 2;
		if (level.materials[level.order[mid]].vertex_address < key)
			low = mid + 1;
		else
			high = mid;
	}
	return low < level.order_count && level.materials[level.order[low]].vertex_address == key ?
		&level.materials[level.order[low]] : NULL;
}

/* and a pooled vertex decoded on the CPU as the GE reads it: u v (the 16-bit
 * words over 32768 times uv_scale, compact_begin's sceGuTexScale) and x y z
 * from the held origin (COMPACT_ENCODE's float copy, the lattice point:
 * compact_origin + q * COMPACT_STEP, less level.origin, 0 until d1-origin).
 * 0 when the material isn't pooled or the index is past its pool */
int drawbox_level_decode(struct drawbox_material const *material, int index, float out[5])
{
	short const *c;
	int axis;

	if (!material || material->base_at == DRAWBOX_NONE || index < 0 || index >= material->count)
		return 0;
	c = (short const *)(level.block + material->base_at) + 5 * index;
	out[0] = (float)c[0] * (1.0f / 32768.0f) * material->uv_scale[0];
	out[1] = (float)c[1] * (1.0f / 32768.0f) * material->uv_scale[1];
	for (axis = 0; axis < 3; axis++)
		out[2 + axis] = material->compact_origin[axis] + (float)c[2 + axis] * COMPACT_STEP - level.origin[axis];
	return 1;
}

/* d1-rd-see: the see-through queue's level-1 draw words (drawbox_level.h) */
int drawbox_level_draw_words(struct drawbox_material const *material, const void **pool, float uv_scale[2],
	const unsigned int **matrix_words)
{
	if (!material || material->base_at == DRAWBOX_NONE)
		return 0;
	*pool = level.block + material->base_at;
	uv_scale[0] = material->uv_scale[0];
	uv_scale[1] = material->uv_scale[1];
	*matrix_words = (const unsigned int *)(level.block + material->matrix_at);
	return (int)material->count;
}

void drawbox_level_origin(float origin[3])
{
	origin[0] = level.origin[0];
	origin[1] = level.origin[1];
	origin[2] = level.origin[2];
}

/* d1-origin's hop (psp_ge.c's hop block, the first set included): the
 * material matrix table rewritten from the new held origin, so LEVEL's held
 * origin follows ge_eye (d1-rd-see's flush gate; merged on the foreman's
 * 04:42 call) */
static unsigned long drawbox_level_hops;

void drawbox_level_origin_hop(const float held_at[3])
{
	drawbox_level_matrices(held_at);
	drawbox_level_hops++;
}

unsigned long drawbox_level_hop_count(void)
{
	return drawbox_level_hops;
}

/* d1-normals: a pooled vertex's normal word; 0 when the material isn't pooled
 * or the index is past its pool. d1-heapB: decoded from its 2 B */
unsigned int drawbox_level_normal(struct drawbox_material const *material, int index)
{
	if (!material || material->normals_at == DRAWBOX_NONE || index < 0 || index >= material->count)
		return 0;
	return normal_decode(((unsigned short const *)(level.block + material->normals_at))[index]);
}

/* d1-rd-shadow: a pooled material's lattice origin (compact_origin, in the
 * world): its pool's position s/32768 is compact_origin + s * COMPACT_STEP,
 * minus LEVEL's held origin after its matrix words. 0 when not pooled */
int drawbox_level_compact_origin(struct drawbox_material const *material, float origin[3])
{
	if (!material || material->base_at == DRAWBOX_NONE)
		return 0;
	origin[0] = material->compact_origin[0];
	origin[1] = material->compact_origin[1];
	origin[2] = material->compact_origin[2];
	return 1;
}

#endif /* PSP_DRAWBOX_EMPTY */
