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
#include "drawbox_level.h"
struct structure_bsp;
void drawbox_level_bake(struct structure_bsp *bsp, short bsp_index) { (void)bsp; (void)bsp_index; }
void drawbox_level_free(void) {}
void drawbox_level_pass(short const *clusters, long cluster_count) { (void)clusters; (void)cluster_count; }
void drawbox_level_pass_prepare(short const *clusters, long cluster_count) { (void)clusters; (void)cluster_count; }
void drawbox_level_pass_counts(unsigned long counts[7]) { counts[0] = counts[1] = counts[2] = counts[3] = counts[4] = counts[5] = counts[6] = 0; }
int drawbox_level_drawn(void const *vertex_buffer) { (void)vertex_buffer; return 0; }
#else

#include "cseries.h"
#include "shaders/shader_definitions.h"
#include "shaders/shaders.h"
#include "structures/structure_bsp_definitions.h"
#include "tag_files/tag_groups.h"

#include <malloc.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "drawbox_level.h"
#include "drawbox_poison.h"
#include "psp_gulist.h" /* passdump: pspgu's list, for the old draw's words */

/* free(NULL) stops the PSP_DRAWBOX=1 build (d1bake-boot 47948098299: the
 * free with allocated 0 never returned; skipping it, the bake ran on to its
 * exitat), so the unit never hands free a null */
#define DRAWBOX_FREE(p) do { if (p) free(p); } while (0)

void platform_log(char const *format, ...);
int psp_keep(const char *name);
void sceGuSendCommandi(int cmd, int argument); /* pspgu: the level pass's BASE and CALL words */
void sceKernelDcacheWritebackRange(const void *p, unsigned int size);
void sceKernelDcacheWritebackInvalidateRange(const void *p, unsigned int size); /* the fog slot's line, at bake */
unsigned int sceKernelMaxFreeMemSize(void);
int psp_geo_external(unsigned int address);
int psp_geo_pack_read(unsigned int address, void *to, unsigned int size);
unsigned int psp_geo_level_stride(void);
int psp_tex_slot_words(unsigned int key, unsigned int *w, unsigned int *address, int *has_alpha);
unsigned int psp_ge_fog_color_now(void);
extern int gu_states; /* pspgu's (guInternal.h): the CPU's copy of the GE's switches */
/* pspgum's matrix state (gumInternal.h), for the model matrix after the pass's
 * CALLs; matrices as void * here, the unit takes no SDK header */
void sceGuSetMatrix(int type, const void *matrix);
void sceGumUpdateMatrix(void); /* the pass's first CALL: the matrices pspgum holds back */
extern int gum_current_mode, gum_current_matrix_update, gum_matrix_update[4];
extern void *gum_current_matrix, *gum_stack_depth[4];
#define GU_MODEL 2 /* pspgu.h */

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
	/* d1-pass step 4b: 1 when the level pass draws it (pooled, opaque, at
	 * least one chunk and every chunk listed), and the old lightmap draw skips
	 * it (drawbox_level_drawn); 0 and the old path draws it whole */
	unsigned int drawn;
};

/* d1-pass step 4b: a lightmap's materials block (the tag's, in memory) and
 * its first material's place in level.materials, so the old lightmap draw's
 * vertex buffer (&material->vertices) finds its LEVEL record */
struct drawbox_run
{
	char const *first;
	long count, first_k;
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
 * texture is resident and its address changes (slot_refresh): psp_tex.c's
 * bind words inline (psp_tex_slot_words, 40 at most), never a CALL to its
 * bind block, since GE CALLs nest two deep (findings/ge_audit_2026-11-27.md
 * item 12: the level pass CALLs the chunk's list, the list CALLs this); a base
 * slot for a texture without alpha also turns the alpha test off and sets
 * the RGB colour function, as the old path's base_alpha does */
#define DRAWBOX_SLOT_WORDS 48
/* a slot's record: its key, its kind, the address its words bind (0:
 * unbound) and the pass's frame that last asked for it */
#define DRAWBOX_SLOT_KEY_WORDS 4
#define DRAWBOX_SLOT_LIGHTMAP 1 /* a slot's kind: 0 a base map's psp_tex key, 1 a lightmap page's bitmap */
/* the fog slot: the colour the lightmap pass puts back (the frame's fog
 * colour), FOG_COLOR and RET, written by the level pass when the colour
 * changes (fog_slot_refresh); baked as RET. d1-pass ME replay: its words sit
 * on a 64-byte line of their own (DRAWBOX_FOG_ROOM holds one wherever the
 * room starts on a 16-byte step) and are written only through the uncached
 * view, so no cache writes the line back over them: the replay may run on the
 * ME, which can't make the cache's system calls */
#define DRAWBOX_FOG_SLOT_WORDS 4
#define DRAWBOX_FOG_ROOM 128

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
	unsigned int *slot_keys; /* in the block, DRAWBOX_SLOT_KEY_WORDS a slot */
	unsigned int *slots; /* in the block, DRAWBOX_SLOT_WORDS a slot */
	long slot_count, slot_room;
	unsigned int *fog_slot; /* in the block, DRAWBOX_FOG_SLOT_WORDS */
	unsigned int *lists; /* in the block, the chunks' lists in chunk order */
	unsigned int list_words, list_room;
	struct drawbox_run *runs; /* malloc's, one a lightmap with materials (d1-pass step 4b) */
	long run_count, run_last; /* run_last: the run the last lookup found */
} level = {NULL, NULL, 0, NULL, 0, -1, NULL, 0, NULL, 0, NULL, 0, NULL, {0.0f, 0.0f, 0.0f},
	NULL, NULL, 0, 0, NULL, NULL, 0, 0, NULL, 0, 0};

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
static float drawbox_level_held[3]; /* psp_ge.c's held origin (drawbox_level_origin_hop, below) */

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

/* the most words bake_list writes for a chunk of count indices, lit: the
 * fixed words, and a pass's PRIMs */
#define LIST_FIXED_WORDS 64
static unsigned int list_words_most(unsigned int count)
{
	return LIST_FIXED_WORDS + 2 * prim_words(count);
}

/* the bind slot of (key, kind), its offset into the block; a slot is taken
 * the first time a key is asked for, baked unbound (see DRAWBOX_SLOT_WORDS) */
static unsigned int slot_at(unsigned int key, unsigned int kind)
{
	long k;
	unsigned int *w;

	for (k = 0; k < level.slot_count; k++)
		if (level.slot_keys[DRAWBOX_SLOT_KEY_WORDS * k] == key && level.slot_keys[DRAWBOX_SLOT_KEY_WORDS * k + 1] == kind)
			return (unsigned int)((char *)(level.slots + DRAWBOX_SLOT_WORDS * k) - level.block);
	if (level.slot_count == level.slot_room)
		return DRAWBOX_NONE; /* not reached: the room is the distinct keys counted before */
	k = level.slot_count++;
	level.slot_keys[DRAWBOX_SLOT_KEY_WORDS * k] = key;
	level.slot_keys[DRAWBOX_SLOT_KEY_WORDS * k + 1] = kind;
	level.slot_keys[DRAWBOX_SLOT_KEY_WORDS * k + 2] = 0;
	level.slot_keys[DRAWBOX_SLOT_KEY_WORDS * k + 3] = 0;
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
		/* off until the level pass binds the page (lightmap_switch_set: its
		 * target is the list's five tail words below): the old path skips
		 * pass 2 when psp_tex_bind_lightmap fails */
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
	DRAWBOX_FREE(level.runs);
	if (steps)
		platform_log("bakesteps: free returned");
	memset(&level, 0, sizeof(level));
	if (steps)
		platform_log("bakesteps: cleared");
	level.bsp_index = -1;
	if (psp_keep("bakesteps"))
		platform_log("bakesteps: freed");
}

/* d1-pass step 1, the level pass (spec section 1, the frame's step 2): for
 * each visible cluster (VIS's answer, mevisland's rendered_clusters as
 * psp_mevisland_collect copies them into the frame), a BASE and CALL to each
 * of its opaque chunks' baked lists, as psp_ge.c sends its sub-lists (pspgu's
 * sceGuCallList without its stall update). A chunk with no list (its material
 * has no pool) is drawn by the old path's floats; fog-plane and see-through
 * chunks go to the transparent queue (a later step). Step 2: the bind slots a
 * chunk CALLs are brought up to date before its CALL (slot_refresh; since
 * fault 1, as the pass is written down: drawbox_level_pass_prepare), and
 * step 2b its lightmap pass switched to match its lightmap slot
 * (lightmap_switch_set); step 2c the fog slot to the frame's fog colour
 * before the CALLs and the switches the lists leave off sent back to
 * gu_states' after them; step 2d pspgum's model matrix sent back after
 * them (pass_model_restore). Not yet set here (later steps of d1-pass): the
 * frame's per-frame passes; a
 * cluster index outside LEVEL's table is skipped and counted. Every count is
 * the main CPU's, kept by drawbox_level_pass_prepare: the pass itself may be
 * the ME's replay, and writes none of this unit's variables (they share
 * cache lines with the main CPU's, psp_build.py's me_objects being psp_ge,
 * psp_tex, pspgu and pspgum only) */
static struct { unsigned long frames, clusters, calls, skipped, binds, unbound, switches; } pass_counts;
/* drawbox_level_pass_prepare's calls: a slot's once-a-pass stamp (its key
 * record's word 3) */
static unsigned long prepares;

/* a bind slot (its offset into the block) brought up to date, once a frame:
 * its texture asked for (psp_tex_slot_words: brought in, counted used this
 * frame) and, when the address it sits at isn't the one the slot binds, the
 * slot rewritten. Bound, a base slot is TEXTURE on, the alpha test off and the
 * RGB colour function when the texture has no alpha (else two NOPs), the bind
 * words, RET; a lightmap slot a NOP, the bind words, RET. Unbound (not
 * resident), as baked: TEXTURE off and RET, or RET. The slot's first word is
 * its gate: written back last when binding and first when unbinding, so a
 * list the GE is still drawing from last frame reads either form, or the
 * gate's old form over words that are harmless with it (a texture off over
 * bind words; a RET first) */
static void slot_refresh(unsigned int slot_offset)
{
	unsigned int *keys, *w, address, gate, n;
	long k;
	int has_alpha = 0, base;

	if (slot_offset == DRAWBOX_NONE)
		return;
	k = (long)((slot_offset - (unsigned int)((char *)level.slots - level.block)) / (DRAWBOX_SLOT_WORDS * 4));
	keys = level.slot_keys + DRAWBOX_SLOT_KEY_WORDS * k;
	if (keys[3] == (unsigned int)prepares)
		return;
	keys[3] = (unsigned int)prepares;
	base = keys[1] != DRAWBOX_SLOT_LIGHTMAP;
	psp_tex_slot_words(keys[0], NULL, &address, &has_alpha);
	if (!address)
		pass_counts.unbound++;
	if (address == keys[2])
		return;
	w = level.slots + DRAWBOX_SLOT_WORDS * k;
	if (!address)
	{
		/* unbind: the gate first, then the RET past it */
		w[0] = base ? GE_CMD(GE_TEXTURE, 0) : GE_CMD(GE_RET, 0);
		sceKernelDcacheWritebackRange(w, 4);
		w[1] = GE_CMD(GE_RET, 0);
		sceKernelDcacheWritebackRange(w, DRAWBOX_SLOT_WORDS * 4);
		keys[2] = 0;
		return;
	}
	/* bind: the words past the gate first, then the gate */
	n = 1;
	if (base)
	{
		w[n++] = has_alpha ? GE_CMD(GE_NOP, 0) : GE_CMD(GE_ALPHA_TEST, 0);
		w[n++] = has_alpha ? GE_CMD(GE_NOP, 0) : GE_CMD(GE_TEX_FUNC, (GE_TCC_RGB << 8) | GE_TFX_REPLACE);
	}
	n += (unsigned int)psp_tex_slot_words(keys[0], w + n, &address, &has_alpha);
	w[n] = GE_CMD(GE_RET, 0);
	sceKernelDcacheWritebackRange(w, DRAWBOX_SLOT_WORDS * 4);
	gate = base ? GE_CMD(GE_TEXTURE, 1) : GE_CMD(GE_NOP, 0);
	w[0] = gate;
	sceKernelDcacheWritebackRange(w, 4);
	keys[2] = address;
	pass_counts.binds++;
}

/* d1-pass step 2b: a chunk's lightmap pass switched on when its lightmap slot
 * binds a page (the slot record's word 2), off when it doesn't, as the old
 * path skips pass 2 when psp_tex_bind_lightmap fails. Off is bake_list's BASE
 * and JUMP past the pass, to the list's five tail words (TEX_SCALE_U and V,
 * TEXTURE, CULL, RET); on is two NOPs. Written only when it flips, in the
 * order that keeps every middle state whole for a list the GE may still be
 * drawing: on, the JUMP first (a lone BASE is harmless, every address word
 * after it sets its own); off, the BASE first, then the JUMP */
static void lightmap_switch_set(struct drawbox_chunk const *chunk, unsigned int slot_offset)
{
	unsigned int *list, *at, *keys, off[2];
	long k;
	int on, is_on;

	if (chunk->lightmap_switch == 0 || slot_offset == DRAWBOX_NONE)
		return;
	k = (long)((slot_offset - (unsigned int)((char *)level.slots - level.block)) / (DRAWBOX_SLOT_WORDS * 4));
	keys = level.slot_keys + DRAWBOX_SLOT_KEY_WORDS * k;
	on = keys[2] != 0;
	list = (unsigned int *)(level.block + chunk->list_at);
	at = list + chunk->lightmap_switch;
	is_on = at[1] == GE_CMD(GE_NOP, 0);
	if (on == is_on)
		return;
	if (on)
	{
		at[1] = GE_CMD(GE_NOP, 0);
		sceKernelDcacheWritebackRange(at, 8);
		at[0] = GE_CMD(GE_NOP, 0);
	}
	else
	{
		emit_address(off, GE_JUMP, list + chunk->list_words - 5);
		at[0] = off[0];
		sceKernelDcacheWritebackRange(at, 8);
		at[1] = off[1];
	}
	sceKernelDcacheWritebackRange(at, 8);
	pass_counts.switches++;
}

/* d1-pass step 2c: the fog slot brought to the frame's fog colour
 * (psp_ge_fog_color_now), once a frame, written only when it changes: the
 * RET past it first, then the FOG_COLOR word, so a list still drawn from
 * last frame reads RET or a whole slot. Through the uncached view (the slot's
 * line is out of both caches): stores, a sync between them for their order,
 * and no system call, so the ME's replay may run it */
static void fog_slot_refresh(void)
{
	volatile unsigned int *slot = (volatile unsigned int *)((unsigned int)level.fog_slot | 0x40000000u);
	unsigned int word = GE_CMD(GE_FOG_COLOR, psp_ge_fog_color_now());

	if (slot[0] == word)
		return;
	slot[1] = GE_CMD(GE_RET, 0);
	__asm__ __volatile__("sync" ::: "memory");
	slot[0] = word;
	__asm__ __volatile__("sync" ::: "memory");
}

/* the switches a chunk's list leaves off (LIGHTING, CULL, TEXTURE, ALPHA_TEST
 * at its end; BLEND after its lightmap pass), as pspgu.h numbers them in
 * gu_states and their command words (psp_ge.c's gu_state_command) */
static const unsigned char pass_switches[][2] = {
	{10, GE_LIGHTING}, {5, GE_CULL}, {9, GE_TEXTURE}, {0, GE_ALPHA_TEST}, {4, GE_BLEND},
};

/* d1-pass step 2c: after the CALLs, each switch a list touched sent back to
 * what gu_states says it was before the pass, so the GE and the CPU's copy
 * (sceGuGetStatus, gu_state_set's skips) agree again for the draws after */
static void pass_switches_restore(void)
{
	unsigned int i;

	for (i = 0; i < sizeof(pass_switches) / sizeof(pass_switches[0]); i++)
		sceGuSendCommandi(pass_switches[i][1], (gu_states >> pass_switches[i][0]) & 1);
}

/* d1-pass step 2d: the model matrix after the CALLs. A chunk's list CALLs its
 * material's matrix (GE_MODEL_SELECT and 12 words), so the GE ends the pass on
 * the last material's; the draws after it get theirs from pspgum (gum_draw's
 * sceGumUpdateMatrix), which sends the model matrix only when its update flag
 * is set. Flag set: the GE already holds an older matrix than pspgum's and the
 * next update sends it, nothing to do. Flag clear: the GE held pspgum's model
 * matrix before the pass, and gets it back here. The model's flag is
 * gum_current_matrix_update and its matrix gum_current_matrix while it is the
 * mode (sceGumMatrixMode), else gum_matrix_update[GU_MODEL] and
 * gum_stack_depth[GU_MODEL] */
static void pass_model_restore(void)
{
	if (gum_current_mode == GU_MODEL)
	{
		if (!gum_current_matrix_update)
			sceGuSetMatrix(GU_MODEL, gum_current_matrix);
	}
	else if (!gum_matrix_update[GU_MODEL])
		sceGuSetMatrix(GU_MODEL, gum_stack_depth[GU_MODEL]);
}

/* "passdump" (d1-pass fault 2, d1pfix-emu 48014576310: c20's walls still
 * undrawn after 97fff7a5): at the pass's DUMP_CALL'th window, the words the GE
 * gets for one material both ways. Since the foreman's read of d1pdump-emu
 * 48016615573 (the first CALLed material had 0 old words): the window's
 * visible cluster ids, each with the chunks the pass CALLs for it; then each
 * material the pass draws is let draw the old way too (drawbox_level_drawn
 * answers 0), in lookup order, until one writes words into pspgu's list (from
 * its lookup to the next): those words, the old draw's first indices, and the
 * pass's chunks for that material in the visible clusters, the first whole
 * (its list, matrix, slots, fog slot, pool head). Straight sends only: asked under
 * gedefer it does nothing (the replay may run on the ME, which can't log) */
#define DUMP_CALL 300
#define DUMP_LINE_WORDS 32
#define DUMP_OLD_MOST 256
#define DUMP_CLUSTERS_MOST 512
#define DUMP_PAIRS_LINE 24
#define DUMP_CHUNKS_LINE 16
#define DUMP_TRIES 64
static int dump_state; /* 0 not asked, 1 due, 2 old draw armed, 3 old draw writing, 4 done */
static unsigned int dump_material;
static unsigned int *dump_old_from;

static void dump_words(char const *what, unsigned int const *w, unsigned int count)
{
	static char const digits[] = "0123456789abcdef";
	char line[DUMP_LINE_WORDS * 9 + 1];
	unsigned int i, j;

	for (i = 0; i < count; i += DUMP_LINE_WORDS)
	{
		char *p = line;

		for (j = i; j < count && j < i + DUMP_LINE_WORDS; j++)
		{
			int s;

			for (s = 28; s >= 0; s -= 4)
				*p++ = digits[(w[j] >> s) & 15u];
			*p++ = ' ';
		}
		*p = 0;
		platform_log("passdump: %s %u-%u: %s", what, i, j - 1, line);
	}
}

static void dump_pass_chunk(struct drawbox_chunk const *chunk)
{
	struct drawbox_material const *material = &level.materials[chunk->material];
	short const *pool = (short const *)(level.block + material->base_at);
	unsigned short const *indices = (unsigned short const *)(level.block + chunk->index_at);

	platform_log("passdump: pass %lu chunk %ld material %u pass %u colour %08x alpha %u indices %u list %08x words %u "
		"switch %u; table origin %d %d %d held %d %d %d (x1000); compact origin %d %d %d uv scale %d %d (x1000); "
		"base_at %u lightmap_at %u base slot %u lightmap slot %u; gu_states %08x",
		pass_counts.frames, (long)(chunk - level.chunks), (unsigned int)chunk->material, (unsigned int)chunk->pass,
		chunk->color, (unsigned int)chunk->alpha_tested, chunk->index_count, (unsigned int)(level.block + chunk->list_at),
		(unsigned int)chunk->list_words, (unsigned int)chunk->lightmap_switch, (int)(level.origin[0] * 1000.0f),
		(int)(level.origin[1] * 1000.0f), (int)(level.origin[2] * 1000.0f), (int)(drawbox_level_held[0] * 1000.0f),
		(int)(drawbox_level_held[1] * 1000.0f), (int)(drawbox_level_held[2] * 1000.0f),
		(int)(material->compact_origin[0] * 1000.0f), (int)(material->compact_origin[1] * 1000.0f),
		(int)(material->compact_origin[2] * 1000.0f), (int)(material->uv_scale[0] * 1000.0f),
		(int)(material->uv_scale[1] * 1000.0f), material->base_at, material->lightmap_at, material->base_slot_at,
		material->lightmap_slot_at, (unsigned int)gu_states);
	dump_words("list", (unsigned int const *)(level.block + chunk->list_at), chunk->list_words);
	dump_words("matrix", (unsigned int const *)(level.block + material->matrix_at), DRAWBOX_MATRIX_WORDS);
	dump_words("base slot", (unsigned int const *)(level.block + material->base_slot_at), DRAWBOX_SLOT_WORDS);
	if (material->lightmap_at != DRAWBOX_NONE)
		dump_words("lightmap slot", (unsigned int const *)(level.block + material->lightmap_slot_at), DRAWBOX_SLOT_WORDS);
	dump_words("fog slot", level.fog_slot, DRAWBOX_FOG_SLOT_WORDS);
	platform_log("passdump: first indices %u %u %u %u %u %u; pool %ld vertices, first (u v x y z) %d %d %d %d %d, "
		"%d %d %d %d %d, %d %d %d %d %d", indices[0], indices[1], indices[2], indices[3], indices[4], indices[5],
		material->count, pool[0], pool[1], pool[2], pool[3], pool[4], pool[5], pool[6], pool[7], pool[8], pool[9],
		pool[10], pool[11], pool[12], pool[13], pool[14]);
}

/* passdump2: the visible clusters the dump window's pass walked (a copy:
 * prepare runs on the main CPU and the dump is straight sends only) */
static short dump_clusters[DUMP_CLUSTERS_MOST];
static long dump_cluster_count, dump_tries;

/* a decimal and its separator at p (no stdio in this unit); the end returned */
static char *dump_put(char *p, long v, char after)
{
	char digits[12];
	int n = 0;

	if (v < 0)
	{
		*p++ = '-';
		v = -v;
	}
	do
		digits[n++] = (char)('0' + v % 10);
	while ((v /= 10) != 0 && n < 11);
	while (n > 0)
		*p++ = digits[--n];
	*p++ = after;
	*p = 0;
	return p;
}

/* the window's visible cluster ids, each with the opaque chunks the pass
 * CALLs for it (ids:calls, DUMP_PAIRS_LINE a line) */
static void dump_cluster_list(short const *clusters, long cluster_count)
{
	char line[DUMP_PAIRS_LINE * 12 + 1];
	long i, j, n;

	dump_cluster_count = cluster_count < DUMP_CLUSTERS_MOST ? cluster_count : DUMP_CLUSTERS_MOST;
	memcpy(dump_clusters, clusters, dump_cluster_count * sizeof(short));
	platform_log("passdump: window %lu: %ld visible clusters (of %ld in LEVEL), %ld copied", pass_counts.frames,
		cluster_count, level.cluster_count, dump_cluster_count);
	for (i = 0; i < cluster_count; i += DUMP_PAIRS_LINE)
	{
		char *p = line;

		*p = 0;
		for (j = i; j < cluster_count && j < i + DUMP_PAIRS_LINE; j++)
		{
			long id = clusters[j];

			n = 0;
			if (id >= 0 && id < level.cluster_count)
			{
				struct drawbox_chunk const *chunk = level.chunks + level.clusters[id].first_chunk;
				struct drawbox_chunk const *end = chunk + level.clusters[id].chunk_count;

				for (; chunk < end; chunk++)
					n += chunk->pass == DRAWBOX_PASS_OPAQUE && chunk->list_at != DRAWBOX_NONE && chunk->list_words != 0 &&
						level.materials[chunk->material].drawn;
			}
			else
				n = -1;
			p = dump_put(dump_put(p, id, ':'), n, ' ');
		}
		platform_log("passdump: clusters %ld-%ld: %s", i, j - 1, line);
	}
}

/* the pass's chunks for one material in the window's visible clusters:
 * (cluster, chunk, indices) each, DUMP_PAIRS_LINE at most, the totals, then
 * the first one whole (dump_pass_chunk) */
static void dump_pass_material(unsigned int k)
{
	char line[DUMP_CHUNKS_LINE * 24 + 1], *p = line;
	struct drawbox_chunk const *first = NULL;
	long i, chunks = 0, indices = 0;

	*p = 0;
	for (i = 0; i < dump_cluster_count; i++)
	{
		long id = dump_clusters[i];
		struct drawbox_chunk const *chunk, *end;

		if (id < 0 || id >= level.cluster_count)
			continue;
		chunk = level.chunks + level.clusters[id].first_chunk;
		end = chunk + level.clusters[id].chunk_count;
		for (; chunk < end; chunk++)
		{
			if (chunk->material != k || chunk->pass != DRAWBOX_PASS_OPAQUE || chunk->list_at == DRAWBOX_NONE ||
				chunk->list_words == 0)
				continue;
			if (chunks < DUMP_CHUNKS_LINE)
				p = dump_put(dump_put(dump_put(p, id, '/'), (long)(chunk - level.chunks), '/'), (long)chunk->index_count, ' ');
			if (!first)
				first = chunk;
			chunks++;
			indices += chunk->index_count;
		}
	}
	platform_log("passdump: pass material %u: %ld chunks, %ld indices in the visible clusters (cluster/chunk/indices): %s",
		k, chunks, indices, line);
	if (first)
		dump_pass_chunk(first);
}

/* the old draw's index head: its words' last BASE and IADDR before the first
 * PRIM, the PRIM's count and the first six 16-bit indices there */
static void dump_old_indices(unsigned int const *w, unsigned int count)
{
	unsigned int i, base = 0, iaddr = 0, vtype = 0, prim = 0, address;

	for (i = 0; i < count && !prim; i++)
	{
		unsigned int op = w[i] >> 24;

		if (op == 0x10)
			base = w[i] & 0xffffffu;
		else if (op == 0x02)
			iaddr = w[i] & 0xffffffu;
		else if (op == 0x12)
			vtype = w[i] & 0xffffffu;
		else if (op == 0x04)
			prim = w[i] & 0xffffffu;
	}
	address = ((base & 0xf0000u) << 8) | iaddr;
	if (prim && address >= 0x08800000u && address < 0x0a000000u - 12u)
	{
		unsigned short const *x = (unsigned short const *)address;

		platform_log("passdump: old first prim %08x vtype %06x indices at %08x: %u %u %u %u %u %u", prim, vtype, address,
			x[0], x[1], x[2], x[3], x[4], x[5]);
	}
	else
		platform_log("passdump: old first prim %08x vtype %06x index address %08x (not read)", prim, vtype, address);
}

/* the old draw's words for the tried material, when the next lookup comes
 * (or the next window's prepare): none, and the next material the pass draws
 * is tried (DUMP_TRIES at most); some, and both ways are logged */
static void dump_old_end(void)
{
	unsigned int *to = gu_list->current;
	unsigned int count = to > dump_old_from ? (unsigned int)(to - dump_old_from) : 0;

	dump_tries++;
	if (count == 0)
	{
		platform_log("passdump: old draw material %u: 0 words (try %ld)", dump_material, dump_tries);
		dump_state = dump_tries < DUMP_TRIES ? 2 : 4;
		return;
	}
	platform_log("passdump: old draw material %u (try %ld): list %08x to %08x, %u words%s", dump_material, dump_tries,
		(unsigned int)dump_old_from, (unsigned int)to, count, count > DUMP_OLD_MOST ? " (first ones only)" : "");
	dump_words("old", dump_old_from, count > DUMP_OLD_MOST ? DUMP_OLD_MOST : count);
	dump_old_indices(dump_old_from, count > DUMP_OLD_MOST ? DUMP_OLD_MOST : count);
	dump_pass_material(dump_material);
	dump_state = 4;
}

/* d1-pass fault 1 (foreman 2026-12-07 23:39): the bind slots and lightmap
 * switches the pass will CALL brought up to date as the pass is written down,
 * on the main CPU (psp_ge_level_pass, before its record), the same chunks the
 * pass walks: psp_tex_slot_words is the main CPU's alone (it may read the
 * Memory Stick) and refuses ME work, so the replay (on the ME under gedefer)
 * only sends BASE and CALL. The words still name the same textures when the
 * replay's list is drawn: a texture asked here is marked used this frame
 * (psp_tex.c frame_set_mark), no load this frame evicts a marked texture
 * (protected_at; geshow2's busy GE keeps last frame's too), a resident texture
 * never moves, and the mark ages only at psp_tex_frame_end, after the replay
 * is collected. A slot found unbound here may bind in a later window's
 * prepare of the same frame (a load the budget let in), never the reverse */
void drawbox_level_pass_prepare(short const *clusters, long cluster_count)
{
	long i;

	if (!level.chunks || !clusters)
		return;
	prepares++;
	pass_counts.frames++;
	if (dump_state == 3)
		dump_old_end(); /* the tried material was the window's last lookup */
	if (dump_state >= 1 && dump_state <= 3)
	{
		platform_log("passdump: window ended with no material the old draw wrote words for (state %d, %ld tried)",
			dump_state, dump_tries);
		dump_state = 4;
	}
	if (dump_state == 0 && pass_counts.frames == DUMP_CALL && psp_keep("passdump") && !psp_keep("gedefer"))
	{
		dump_state = 1;
		dump_cluster_list(clusters, cluster_count);
	}
	for (i = 0; i < cluster_count; i++)
	{
		struct drawbox_cluster const *cluster;
		struct drawbox_chunk const *chunk, *end;
		struct drawbox_material const *material;

		if (clusters[i] < 0 || clusters[i] >= level.cluster_count)
		{
			pass_counts.skipped++;
			continue;
		}
		pass_counts.clusters++;
		cluster = &level.clusters[clusters[i]];
		chunk = level.chunks + cluster->first_chunk;
		end = chunk + cluster->chunk_count;
		for (; chunk < end; chunk++)
		{
			if (chunk->pass != DRAWBOX_PASS_OPAQUE || chunk->list_at == DRAWBOX_NONE || chunk->list_words == 0)
				continue;
			material = &level.materials[chunk->material];
			if (!material->drawn)
				continue;
			pass_counts.calls++;
			slot_refresh(material->base_slot_at);
			if (material->lightmap_at != DRAWBOX_NONE)
			{
				slot_refresh(material->lightmap_slot_at);
				lightmap_switch_set(chunk, material->lightmap_slot_at);
			}
		}
	}
}

void drawbox_level_pass(short const *clusters, long cluster_count)
{
	long i;
	unsigned long calls = 0;

	if (!level.chunks)
		return;
	fog_slot_refresh();
	for (i = 0; i < cluster_count; i++)
	{
		struct drawbox_cluster const *cluster;
		struct drawbox_chunk const *chunk, *end;
		struct drawbox_material const *material;

		if (clusters[i] < 0 || clusters[i] >= level.cluster_count)
			continue;
		cluster = &level.clusters[clusters[i]];
		chunk = level.chunks + cluster->first_chunk;
		end = chunk + cluster->chunk_count;
		for (; chunk < end; chunk++)
		{
			unsigned int at;

			if (chunk->pass != DRAWBOX_PASS_OPAQUE || chunk->list_at == DRAWBOX_NONE || chunk->list_words == 0)
				continue;
			material = &level.materials[chunk->material];
			/* step 4b: a material the old lightmap draw still draws (one of its
			 * chunks unlisted) is left to it whole, never drawn twice */
			if (!material->drawn)
				continue;
			/* fault 2: pspgum sends a matrix only at a draw (sceGumDrawArray's
			 * sceGumUpdateMatrix), and the CALLs are no gum draw: the view and
			 * projection the frame's camera set (psp_ge.c:6754, 6835) are still
			 * held back here when nothing drew since, and the GE draws the lists
			 * through the last ones sent. Sent once, before the first CALL */
			if (calls == 0)
				sceGumUpdateMatrix();
			at = (unsigned int)(level.block + chunk->list_at);
			sceGuSendCommandi(GE_BASE, (int)((at >> 8) & 0xf0000u));
			sceGuSendCommandi(GE_CALL, (int)(at & 0xffffffu));
			calls++;
		}
	}
	if (calls)
	{
		pass_switches_restore();
		pass_model_restore();
	}
	if (dump_state == 1)
		dump_state = 2; /* passdump: the old draw's lookups tried from here */
}

/* the pass's counts since the map began (frames, clusters drawn, list CALLs,
 * clusters skipped, slots rewritten bound, slot asks that found the texture
 * not resident, lightmap switches flipped), for a log line */
void drawbox_level_pass_counts(unsigned long counts[7])
{
	counts[0] = pass_counts.frames;
	counts[1] = pass_counts.clusters;
	counts[2] = pass_counts.calls;
	counts[3] = pass_counts.skipped;
	counts[4] = pass_counts.binds;
	counts[5] = pass_counts.unbound;
	counts[6] = pass_counts.switches;
}

/* d1-pass step 4b: 1 when the level pass draws the material whose vertex
 * buffer this is (&material->vertices, as structure_render_pass hands the
 * lightmap draw), so the old draw skips it. The materials come in lightmap
 * order, so the last run found is looked at first */
int drawbox_level_drawn(void const *vertex_buffer)
{
	char const *m = (char const *)vertex_buffer - offsetof(struct structure_material, vertices);
	long r, k;

	if (dump_state == 3)
		dump_old_end();
	if (!vertex_buffer || level.run_count <= 0)
		return 0;
	for (r = 0; r < level.run_count; r++)
	{
		struct drawbox_run const *run = &level.runs[(level.run_last + r) % level.run_count];
		long offset = (long)(m - run->first);

		if (offset < 0 || offset >= run->count * (long)sizeof(struct structure_material) ||
			offset % (long)sizeof(struct structure_material) != 0)
			continue;
		level.run_last = (level.run_last + r) % level.run_count;
		k = run->first_k + offset / (long)sizeof(struct structure_material);
		if (dump_state == 2 && k < level.material_count && level.materials[k].drawn)
		{
			/* passdump: a material the pass drew, drawn the old way too; its
			 * words looked at the next lookup */
			dump_material = (unsigned int)k;
			dump_old_from = gu_list->current;
			dump_state = 3;
			return 0;
		}
		return k < level.material_count && level.materials[k].drawn;
	}
	return 0;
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
	unsigned int indices;
};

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
			}
		}
	}
}

void drawbox_level_bake(struct structure_bsp *bsp, short bsp_index)
{
	struct structure_lightmap *lightmap;
	struct structure_material *material, **material_of = NULL;
	long lightmap_index, material_index, k, materials = 0, pooled = 0, wide = 0, unpacked = 0, most = 0, sorted = 1, drawn;
	unsigned int stride, bytes, at, vertex_bytes = 0, record_bytes, list_room = 0;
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
		DRAWBOX_ALIGN(slots * DRAWBOX_SLOT_KEY_WORDS * 4) + slots * DRAWBOX_SLOT_WORDS * 4 + DRAWBOX_FOG_ROOM;
	/* the lists' room: list_words_most a chunk, its PRIMs summed over the
	 * chunks at most a chunk each more than the runs' whole */
	list_room = (unsigned int)walk.chunks * (LIST_FIXED_WORDS + 2) + 2 * (walk.indices / GE_PRIM_MOST);
	bytes = record_bytes + DRAWBOX_ALIGN(walk.indices * sizeof(unsigned short)) + DRAWBOX_ALIGN(list_room * 4);
	FOR_EACH_MATERIAL(bsp, k, material)
		if (material_address(material, &lit))
		{
			bytes += DRAWBOX_ALIGN(material->vertices.count * DRAWBOX_COMPACT_BYTES) * (lit ? 2 : 1);
			if (material->vertices.count > most)
				most = material->vertices.count;
		}
	level.allocated = malloc(bytes + 15);
	level.block = level.allocated ? (char *)(((unsigned int)level.allocated + 15u) & ~15u) : NULL;
	scratch = most > 0 ? (float *)malloc(most * 2 * DRAWBOX_GE_VERTEX_BYTES) : NULL;
	/* d1-pool: the pack's bytes come in by a synchronous read into one reusable
	 * buffer, the largest material's count * (stride + 8); psp_geo_lock, the
	 * streaming cache, read at most SYNC_FRAME_BUDGET a frame and gave NULL on
	 * a miss (b30 pooled 16 of 117 at d1bake-emu) */
	pack_bytes = most > 0 ? (char *)malloc((unsigned int)most * (stride + 8u)) : NULL;
	if (steps)
		platform_log("bakesteps: block %u bytes at %08x, scratch %ld vertices at %08x, pack bytes %08x", bytes,
			(unsigned int)level.block, most, (unsigned int)scratch, (unsigned int)pack_bytes);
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
	at += DRAWBOX_ALIGN(slots * DRAWBOX_SLOT_KEY_WORDS * 4);
	level.slots = (unsigned int *)(level.block + at);
	level.slot_room = slots;
	at += slots * DRAWBOX_SLOT_WORDS * 4;
	/* the fog slot's own line: written here, then out of this CPU's cache
	 * (written back and dropped), so only the uncached view touches it after */
	level.fog_slot = (unsigned int *)(((unsigned int)(level.block + at) + 63u) & ~63u);
	level.fog_slot[0] = GE_CMD(GE_RET, 0);
	level.fog_slot[1] = level.fog_slot[2] = level.fog_slot[3] = 0;
	sceKernelDcacheWritebackInvalidateRange(level.fog_slot, 64);
	at += DRAWBOX_FOG_ROOM;
	level.lists = (unsigned int *)(level.block + at);
	level.list_room = list_room;
	at += DRAWBOX_ALIGN(list_room * 4);
	FOR_EACH_MATERIAL(bsp, k, material)
	{
		struct drawbox_material *pool = &level.materials[k];
		unsigned int address = material_address(material, &lit);
		long count = material->vertices.count, i, axis;
		float low[3] = {1e30f, 1e30f, 1e30f}, high[3] = {-1e30f, -1e30f, -1e30f};
		static float const origin[3] = {0.0f, 0.0f, 0.0f};
		float *base = scratch, *lightmap_uv = scratch + count * 5;
		char const *raw = pack_bytes;
		unsigned int uv_at = (stride - 8) / 4, raw_bytes = (unsigned int)count * (stride + (lit ? 8u : 0u));
		int got;

		memset(pool, 0, sizeof(*pool));
		pool->base_at = pool->lightmap_at = DRAWBOX_NONE;
		pool->matrix_at = (unsigned int)((char *)(level.matrices + DRAWBOX_MATRIX_WORDS * k) - level.block);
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
		if (!psp_ge_compact_fit(low, high, base, (int)count, pool->compact_origin, pool->uv_scale))
		{
			wide++;
			continue;
		}
		pool->count = count;
		pool->base_at = at;
		at += DRAWBOX_ALIGN(count * DRAWBOX_COMPACT_BYTES);
		if (lit)
		{
			pool->lightmap_at = at;
			at += DRAWBOX_ALIGN(count * DRAWBOX_COMPACT_BYTES);
		}
		/* world positions, origin 0: the held origin (spec section 4) is the
		 * material matrix table's (drawbox_level_matrices) */
		psp_ge_compact_encode(base, lit ? lightmap_uv : NULL, (int)count, origin, pool->compact_origin, pool->uv_scale,
			(short *)(level.block + pool->base_at), lit ? (short *)(level.block + pool->lightmap_at) : NULL);
		vertex_bytes += DRAWBOX_ALIGN(count * DRAWBOX_COMPACT_BYTES) * (lit ? 2 : 1);
		pooled++;
	}
	DRAWBOX_FREE(pack_bytes);
	DRAWBOX_FREE(scratch);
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
	/* from the origin psp_ge.c holds now (0 before its first hop); each hop
	 * after rewrites the table (drawbox_level_origin_hop) */
	drawbox_level_matrices(drawbox_level_held);
	/* the lists after the matrices and slots they CALL. Cull as the old
	 * level draw's (psp_ge.c's level_cull: "nocull" off, "cullflip" the
	 * other face, else LEVEL_FRONT, GU_CW) */
	cull = psp_keep("nocull") ? 0 : 1;
	front = cull && psp_keep("cullflip") ? 1 : 0;
	for (k = 0; k < level.chunk_count; k++)
	{
		struct drawbox_chunk *chunk = &level.chunks[k];
		unsigned int words = 0;

		chunk->list_at = DRAWBOX_NONE;
		if (level.list_words + list_words_most(chunk->index_count) <= level.list_room)
			words = bake_list(chunk, level.lists + level.list_words, cull, front);
		if (words == 0)
			continue;
		chunk->list_at = (unsigned int)((char *)(level.lists + level.list_words) - level.block);
		chunk->list_words = (unsigned short)words;
		level.list_words += words;
		listed++;
	}
	if (steps)
		platform_log("bakesteps: lists %u words of %u, %ld listed", level.list_words, level.list_room, listed);
	/* d1-pass step 4b: which materials the level pass draws, and the lookup
	 * the old lightmap draw asks before drawing one (drawbox_level_drawn).
	 * Bits: 1 pooled, 2 an opaque chunk listed, 4 a chunk unlisted or not
	 * opaque; drawn is 3 exactly. Without the runs nothing is drawn by the pass */
	level.runs = bsp->lightmaps.count > 0 ?
		(struct drawbox_run *)malloc(bsp->lightmaps.count * sizeof(*level.runs)) : NULL;
	for (k = 0; k < level.material_count; k++)
		level.materials[k].drawn = level.runs && sorted && level.materials[k].base_at != DRAWBOX_NONE ? 1 : 0;
	for (k = 0; k < level.chunk_count; k++)
	{
		struct drawbox_chunk const *chunk = &level.chunks[k];

		level.materials[chunk->material].drawn |=
			chunk->pass == DRAWBOX_PASS_OPAQUE && chunk->list_at != DRAWBOX_NONE && chunk->list_words != 0 ? 2 : 4;
	}
	drawn = 0;
	for (k = 0; k < level.material_count; k++)
	{
		level.materials[k].drawn = level.materials[k].drawn == 3;
		drawn += (long)level.materials[k].drawn;
	}
	k = 0;
	for (lightmap_index = 0; level.runs && lightmap_index < bsp->lightmaps.count; lightmap_index++)
	{
		lightmap = TAG_BLOCK_GET_ELEMENT(&bsp->lightmaps, lightmap_index, struct structure_lightmap);
		if (lightmap->materials.count > 0)
		{
			struct drawbox_run *run = &level.runs[level.run_count++];

			run->first = (char const *)TAG_BLOCK_GET_ELEMENT(&lightmap->materials, 0, struct structure_material);
			run->count = lightmap->materials.count;
			run->first_k = k;
		}
		k += lightmap->materials.count;
	}
	if (steps)
		platform_log("bakesteps: drawn by the pass %ld of %ld materials, %ld runs", drawn, level.material_count,
			level.run_count);
	sceKernelDcacheWritebackRange(level.block, level.bytes);
	if (steps)
		platform_log("bakesteps: written back");
	{
		/* the port's <malloc.h> has no struct mallinfo (build 3 of sierra-batch 47930004046 failed on it);
		psp_libc.c's room helper reads it there, as psp_ge.c's heap figure does */
		extern unsigned long psp_heap_room_kb(void);

		platform_log("drawbox level: bsp %d: %ld clusters, %ld chunks (%ld opaque/%ld fog/%ld see-through, %ld listed), "
			"%ld materials (%ld pooled, %ld too wide, %ld not in the pack), %ld bind slots, %u KB vertices, %u KB indices, "
			"%u KB lists, %u KB records, %u KB block; list words %u (r1 light block %u, r2 switch %u pass %u, "
			"r3 slot calls %u; slot words %lu, fog slot %u); sorted %ld; heap room after %lu KB inside, %u KB largest outside",
			(int)bsp_index, level.cluster_count, level.chunk_count, walk.passes[DRAWBOX_PASS_OPAQUE],
			walk.passes[DRAWBOX_PASS_FOG_PLANE], walk.passes[DRAWBOX_PASS_SEE_THROUGH], listed, materials, pooled, wide,
			unpacked, level.slot_count, vertex_bytes / 1024, level.index_count * 2 / 1024, level.list_words * 4 / 1024,
			record_bytes / 1024, level.bytes / 1024, level.list_words, list_parts.r1, list_parts.r2_switch,
			list_parts.r2_pass, list_parts.r3_calls, (unsigned long)level.slot_count * DRAWBOX_SLOT_WORDS,
			(unsigned int)DRAWBOX_FOG_SLOT_WORDS, sorted, psp_heap_room_kb(), sceKernelMaxFreeMemSize() / 1024);
	}
}

#endif /* PSP_DRAWBOX_EMPTY */

/* d1-origin's hop count (merged for d1-pass): built in both forms, as
 * psp_ge.c's hop block calls it under PSP_DRAWBOX */
static unsigned long drawbox_level_hops;

/* the origin psp_ge.c last held (origin_held_at), for a bake after the hop */
static float drawbox_level_held[3];

/* d1-pass step 4a: on a hop the GE's eye moves to the new held origin
 * (psp_ge.c's ge_eye), so the material matrix table (each material's lattice
 * origin less the held one) is rewritten from it; kept for the next bake,
 * which may come with no hop (a BSP switch near where the eye was) */
void drawbox_level_origin_hop(const float held_at[3])
{
	drawbox_level_held[0] = held_at[0];
	drawbox_level_held[1] = held_at[1];
	drawbox_level_held[2] = held_at[2];
#ifndef PSP_DRAWBOX_EMPTY
	drawbox_level_matrices(held_at);
#endif
	drawbox_level_hops++;
}

unsigned long drawbox_level_hop_count(void)
{
	return drawbox_level_hops;
}
