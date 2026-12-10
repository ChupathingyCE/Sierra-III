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
void drawbox_level_release(void) {}
void drawbox_level_lightsum_model(float const *ambient, int light_count, float const *light0, float const *light1)
{ (void)ambient; (void)light_count; (void)light0; (void)light1; }
void drawbox_level_lightsum_log(long now) { (void)now; }
void drawbox_level_glow_time(float seconds) { (void)seconds; }
void drawbox_level_pass(short const *clusters, long cluster_count) { (void)clusters; (void)cluster_count; }
void drawbox_level_pass_prepare(short const *clusters, long cluster_count) { (void)clusters; (void)cluster_count; }
void drawbox_level_pass_counts(unsigned long counts[13]) { counts[0] = counts[1] = counts[2] = counts[3] = counts[4] = counts[5] = counts[6] = counts[7] = counts[8] = counts[9] = counts[10] = counts[11] = counts[12] = 0; }
int drawbox_level_drawn(void const *vertex_buffer) { (void)vertex_buffer; return 0; }
int drawbox_level_holds(unsigned int address) { (void)address; return 0; }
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
int drawbox_level_compact_copy(struct drawbox_material const *material, int lowest, int highest, void *room)
{ (void)material; (void)room; return highest < lowest ? 0 : highest - lowest + 1; }
int drawbox_level_unheld_used(struct drawbox_material const *material, const unsigned short *indices, long index_count,
	int reader)
{ (void)material; (void)indices; (void)reader; return (int)index_count; }
int drawbox_level_s1readers(void) { return 0; }
int drawbox_level_s1readers_for(struct drawbox_material const *material) { (void)material; return 0; }
int drawbox_level_material_drawn(struct drawbox_material const *material) { (void)material; return 0; }
void drawbox_level_origin(float origin[3]) { origin[0] = origin[1] = origin[2] = 0.0f; }
unsigned int drawbox_level_normal(struct drawbox_material const *material, int index) { (void)material; (void)index; return 0; }
int drawbox_level_compact_origin(struct drawbox_material const *material, float origin[3], float *step)
{ (void)material; (void)origin; (void)step; return 0; }
#else

#include "cseries.h"
#include "shaders/shader_definitions.h"
#include "shaders/shaders.h"
#include "structures/structure_bsp_definitions.h"
#include "tag_files/tag_groups.h"

#include <malloc.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "drawbox_level.h"
#include "drawbox_ground.h"
#include "drawbox_poison.h"
#include "psp_geo.h" /* "s1form": the pack reader's ask (psp/include) */
#include "s1pack.h"  /* "s1form": the bake's writer */

/* free(NULL) stops the PSP_DRAWBOX=1 build (d1bake-boot 47948098299: the
 * free with allocated 0 never returned; skipping it, the bake ran on to its
 * exitat), so the unit never hands free a null */
#define DRAWBOX_FREE(p) do { if (p) free(p); } while (0)

/* "fill0" / "fillff" (s1f-src round 8, H15: a10's picture after a reload
 * moves with timing or layout, an unwritten read?): every block this unit
 * mallocs is filled with 0x00 or 0xFF before its first use */
static unsigned long drawbox_filled_mallocs, drawbox_filled_bytes; /* printed at each shot */
static int drawbox_filled_with = -1;

/* "gecontent" (s1f-src round 10, H19): this unit's live mallocs, for psp_ge.c
 * to place the level pass's addresses in, uncached: [0] slots used, [1]
 * mallocs made, [2] not kept (no slot), then from [4] (start, bytes, the
 * malloc's number) a slot; 0 bytes is a free one */
#define DRAWBOX_LIVE_SLOTS 1023
static unsigned int *drawbox_live;

const unsigned int *drawbox_level_live_mallocs(void)
{
	return drawbox_live;
}

static void drawbox_live_add(void *block, size_t bytes)
{
	unsigned int k;

	drawbox_live[1]++;
	for (k = 0; k < drawbox_live[0] && drawbox_live[5 + 3 * k]; k++)
		;
	if (k == DRAWBOX_LIVE_SLOTS)
	{
		drawbox_live[2]++;
		return;
	}
	drawbox_live[4 + 3 * k] = (unsigned int)block;
	drawbox_live[5 + 3 * k] = (unsigned int)bytes;
	drawbox_live[6 + 3 * k] = drawbox_live[1];
	if (k == drawbox_live[0])
		drawbox_live[0] = k + 1;
}

static void *drawbox_fill_malloc(size_t bytes)
{
	int psp_keep(const char *name);
	void platform_log(const char *format, ...);
	void sceKernelDcacheWritebackInvalidateRange(const void *p, unsigned int size);
	static int fill = -2, track = -1;
	void *block = malloc(bytes);

	if (track == -1)
	{
		unsigned int size = ((4 + 3 * DRAWBOX_LIVE_SLOTS) * 4 + 63) & ~63u;
		char *raw;

		track = psp_keep("gecontent") != 0;
		raw = track ? malloc(size + 64) : NULL;
		if (raw)
		{
			void *table = (void *)(((unsigned int)raw + 63) & ~63u);

			memset(table, 0, size);
			sceKernelDcacheWritebackInvalidateRange(table, size);
			drawbox_live = (unsigned int *)((unsigned int)table | 0x40000000u);
		}
	}
	if (block && drawbox_live)
		drawbox_live_add(block, bytes);
	if (fill == -2)
	{
		fill = psp_keep("fill0") ? 0x00 : psp_keep("fillff") ? 0xFF : -1;
		if (fill >= 0)
			platform_log("s1fill: drawbox_level's mallocs filled with 0x%02x", fill);
	}
	if (block && fill >= 0)
	{
		memset(block, fill, bytes);
		drawbox_filled_with = fill;
		drawbox_filled_mallocs++;
		drawbox_filled_bytes += bytes;
	}
	return block;
}
/* (the engine's headers make malloc a macro, debug_malloc: the call above
 * went through it, so free still finds its header) */
#undef malloc
#define malloc(bytes) drawbox_fill_malloc(bytes)

static void drawbox_live_free(void *block)
{
	unsigned int k;

	for (k = 0; drawbox_live && block && k < drawbox_live[0]; k++)
		if (drawbox_live[5 + 3 * k] && drawbox_live[4 + 3 * k] == (unsigned int)block)
		{
			drawbox_live[5 + 3 * k] = 0;
			break;
		}
	free(block);
}
/* (likewise the engine's free, debug_free) */
#undef free
#define free(block) drawbox_live_free(block)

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
void sceGuSendCommandi(int cmd, int argument); /* pspgu: the level pass's BASE and CALL words */
void sceKernelDcacheWritebackRange(const void *p, unsigned int size);
void sceKernelDcacheWritebackInvalidateRange(const void *p, unsigned int size); /* the fog slot's line, at bake */
unsigned int sceKernelMaxFreeMemSize(void);
unsigned int sceKernelGetSystemTimeLow(void); /* d1-bspsize: the bake's us */
int psp_geo_external(unsigned int address);
int psp_geo_pack_read(unsigned int address, void *to, unsigned int size);
unsigned int psp_geo_level_stride(void);
int psp_tex_slot_words(unsigned int key, unsigned int *w, unsigned int *address, int *has_alpha);
unsigned int psp_ge_fog_color_now(void);
void psp_ge_fog_dist_now(float *near_d, float *far_d);
extern real periodic_function_evaluate(short function, real input);
/* scenario.h's (d1-heldpvs): reads the current BSP's PVS, which at the bake is
 * the BSP being baked */
extern boolean scenario_test_pvs(short cluster_index0, short cluster_index1);
void psp_ge_level_glow_colors(void const *shader, float const *primary, float const *secondary, unsigned int out[2]);
/* "layertrace": psp_ge.c's layer marks and counts, its numbers */
int psp_ge_layer_kind(int layer);
void psp_ge_layer_count(int what, unsigned long n);
#define LT_DETAIL 1
#define LTC_BASE 0
#define LTC_DETAIL 1
#define LTC_DETAIL_CHUNKS 2
void psp_ge_level_chunk_glow(void const *shader, unsigned int const colors[2], float const uv_scale[2],
	float const uv_offset[2], void const *base_pool, void const *indices, unsigned int index_count, unsigned short const *kept,
	unsigned int kept_count, void const *corners, unsigned int corner_count, int narrow);
void psp_ge_level_chunk_submerged(void const *indices, unsigned int index_count, void const *base_pool,
	float const compact_origin[3], float step, float const *low, float const *high, unsigned short const *kept,
	unsigned int kept_count, void const *corners, unsigned int corner_count, int dither_off, int narrow);
int psp_ge_layer_dither_off(void);
int psp_tex_size(unsigned int key, int *width, int *height);
/* d1-detail: psp_ge.c's (psp_ge_detail_frame) */
struct psp_ge_detail_frame_state
{
	float near_d, far_d, bias, pixels_per_unit, base_bias, fog_near, fog_far;
	int mode, base_mode;
};
int psp_ge_detail_frame(struct psp_ge_detail_frame_state *out);
float psp_ge_base_level(int *mode, float *bias);
float psp_ge_detail_slope(float uv_per_unit, int width, int height, float scale, float pixels);
unsigned int psp_ge_detail_neutral(unsigned int key);
int psp_ge_box_detail_near(const float low[3], const float high[3], float far_d);
extern long psp_structure_vertex_stride; /* psp_geo.c: 6 a packed map, 32 an old one */
extern int gu_states; /* pspgu's (guInternal.h): the CPU's copy of the GE's switches */
/* pspgum's matrix state (gumInternal.h), for the model matrix after the pass's
 * CALLs; matrices as void * here, the unit takes no SDK header */
void sceGuSetMatrix(int type, const void *matrix);
void sceGumUpdateMatrix(void); /* the pass's first CALL: the matrices pspgum holds back */
extern int gum_current_mode, gum_current_matrix_update, gum_matrix_update[4];
extern void *gum_current_matrix, *gum_stack_depth[4];
#define GU_MODEL 2 /* pspgu.h */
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
	float step; /* d1-wide: its lattice's step, COMPACT_STEP * 2^n, 0 when not pooled */
	float uv_scale[2];
	long count;
	unsigned int base_at, lightmap_at;
	unsigned int base_key, lightmap_key, color, alpha_tested;
	unsigned int matrix_at;
	unsigned int base_slot_at, lightmap_slot_at; /* its keys' bind slots */
	/* d1-detail (a): its shader's detail and micro detail maps (psp_fixups.py:642-682,
	 * which hands them psp_ge_level_detail), key 0: none, the tiling, and each's
	 * detail slot (DRAWBOX_NONE: none) */
	unsigned int detail_key[2];
	float detail_scale[2][2];
	unsigned int detail_slot_at[2];
	/* d1-detail (b): texture coordinate units per world unit over the material's
	 * triangles (psp_ge.c's uv_density, its first 512 triangles), the detail
	 * slope's input; 0 when it has none */
	float uv_per_unit;
	/* d1-wide round 10: the base map's size, width << 16 | height, the base
	 * pass's slope's input; 0 with no base map */
	unsigned int base_size;
	/* d1-pass step 4b: 1 when the level pass draws it (pooled, opaque, at
	 * least one chunk and every chunk listed), and the old lightmap draw skips
	 * it (drawbox_level_drawn); 0 and the old path draws it whole */
	unsigned int drawn;
	/* d1-access-a: the tag vertices in the pack, as the copies' key (the
	 * vertex buffer's hardware_format[1]); 0 when not the compressed kind in
	 * the pack. vertex_lit: the lightmap's 8 B vertices follow the material's */
	unsigned int vertex_address;
	long vertex_count;
	unsigned int vertex_lit;
	/* d1-normals: count words, the pack's normal word a vertex (its word 3,
	 * as psp_ge.c's level_stream_get keeps it in stream->normals) */
	unsigned int normals_at;
	/* d1-glow: its environment shader when that has a self-illumination map
	 * (NULL: none), and the two glow colours this window (the prepare's,
	 * read uncached by the pass) */
	char const *glow_shader;
	unsigned int glow_color[2];
	/* s1-readers (2): under "s1block3b" its first entry in level.homes (one a
	 * pool vertex); DRAWBOX_NONE: none (not pooled, or no table) */
	unsigned int home_at;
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
#define GE_FRONT_FACE 0x9b /* sceGuFrontFace (pspsdk): 1 for GU_CW, 0 for GU_CCW (round 4: 0 for GU_CW culled LEVEL's front faces, d1pfix8-emu) */
#define GE_TEX_WRAP 0xc7
#define GE_TEX_LEVEL 0xc8 /* pspsdk's sceGuTexLevelMode: 200, (bias * 16 as a byte) << 16 | mode */
#define GE_TEX_SLOPE 0xd0 /* sceGuTexSlope: 208, a float */
#define GE_FOG1 0xcd /* sceGuFog: 205 the far end, 206 1 / (far - near), 207 the colour */
#define GE_FOG2 0xce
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
#define GE_NARROW_VTYPE ((GE_COMPACT_VTYPE & ~(3u << 11)) | (1u << 11)) /* s1-draw: 8-bit indices */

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
/* a detail slot (d1-detail, findings/d1detail_2026-12-09.md): a detail map's
 * pass state, CALLed by the level pass after a chunk's list: about 14 state
 * words, up to 40 bind words (psp_tex_slot_words) and RET. Baked as RET: a
 * pass whose map isn't resident skips. No CALL inside it: the pass CALLs it
 * and a GE CALL nests two deep */
#define DRAWBOX_DETAIL_SLOT_WORDS 64
#define DRAWBOX_DETAIL_KEY_WORDS 6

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
	/* d1-detail (a): the detail slots, one a distinct (key, u, v): their records
	 * (DRAWBOX_DETAIL_KEY_WORDS a slot: key, u and v's float bits, the address
	 * bound, the pass's stamp) and DRAWBOX_DETAIL_SLOT_WORDS words each */
	unsigned int *detail_keys;
	unsigned int *detail_slots;
	long detail_count, detail_room;
	unsigned int *lists; /* in the block, the chunks' lists in chunk order */
	unsigned int list_words, list_room;
	struct drawbox_run *runs; /* malloc's, one a lightmap with materials (d1-pass step 4b) */
	long run_count, run_last; /* run_last: the run the last lookup found */
	/* in the block, a chunk's box (d1-pass round 3): 6 shorts, the low then
	 * high lattice point of its vertices, relative to its material's
	 * compact_origin in COMPACT_STEPs (chunk_boxes); low above high: empty */
	short *boxes;
	unsigned short *order; /* in the block, d1-lookup: the materials with pack vertices by vertex_address */
	long order_count;
	/* d1-bspbake: the bytes malloc gave the held block (a bake's bytes + 15
	 * fit when no more than this); kept across drawbox_level_release */
	unsigned int capacity;
	/* s1-draw: under "s1draw" each cluster's span, kept from s1span_print
	 * (malloc'd, a cluster) and a chunk's list in it (its absolute address, a
	 * chunk; 0 for none: the block's list is drawn) */
	char **spans;
	unsigned int *span_list;
	/* s1-block (1): under "s1block", beside span_list, two words a chunk: its
	 * span's vertex part and indices (absolute addresses; 0 for none) */
	unsigned int *span_parts;
	/* s1-readers (2): under "s1block3b" the home table, a word a pool vertex
	 * of every pooled material (from its home_at): chunk << 16 | its slot in
	 * that chunk's span vertex part, the first placed span holding it;
	 * DRAWBOX_NONE when no held span does. home_bytes: its size */
	unsigned int *homes;
	unsigned int home_bytes;
	/* s1-block (3): the records (materials, clusters, chunks, boxes, matrices,
	 * slot keys and slots, detail keys and slots, the fog slot, order). Under
	 * "s1block" their own area (records_bytes of it, held across bsps as the
	 * block is); without the word records is block and records_bytes 0. Every
	 * matrix_at and slot offset, and a span's CALLs, are into records */
	char *records;
	void *records_allocated;
	unsigned int records_bytes, records_capacity;
} level ={NULL, NULL, 0, NULL, 0, -1, NULL, 0, NULL, 0, NULL, 0, NULL, {0.0f, 0.0f, 0.0f},
	NULL, NULL, 0, 0, NULL, NULL, 0, 0, NULL, 0, 0, NULL, NULL, 0};
/* s1-draw: level.span_list's low bit says the list's indices are 8-bit (its
 * address is on a 16-byte step: S1DRAW_ADDRESS takes it off) */
#define S1DRAW_NARROW 1u
#define S1DRAW_ADDRESS(word) ((word) & ~15u)
#define DRAWBOX_BOX_SHORTS 6
#define DRAWBOX_COMPACT_STEP (1.0f / 256.0f) /* psp_ge.c's COMPACT_STEP */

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
		/* d1-wide: the material's own step (COMPACT_SCALE at the base step) */
		float scale = material->step * 32768.0f;
		float m[12] = {scale, 0.0f, 0.0f, 0.0f, scale, 0.0f, 0.0f, 0.0f, scale,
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
 * the JUMP to the DEPTH_FUNC it lands past, 26; the tail to RET, 5. A change to
 * bake_list changes these (bakesteps logs a chunk where the two part) */
#define LIST_PASS1_WORDS (5 + 2 + 4 + 2 + 5 + 2 + 2 + 1)
#define LIST_PASS2_WORDS (2 + 2 + 2 + 11 + 2 + 2 + 1 + 2 + 2)
#define LIST_TAIL_WORDS 5
static unsigned int list_words_exact(int lit, unsigned int count)
{
	if (count == 0)
		return 0;
	return LIST_PASS1_WORDS + prim_words(count) + LIST_TAIL_WORDS +
		(lit ? LIST_PASS2_WORDS + prim_words(count) : 0);
}

/* the bind slot of (key, kind), its offset into the records; a slot is taken
 * the first time a key is asked for, baked unbound (see DRAWBOX_SLOT_WORDS) */
static unsigned int slot_at(unsigned int key, unsigned int kind)
{
	long k;
	unsigned int *w;

	for (k = 0; k < level.slot_count; k++)
		if (level.slot_keys[DRAWBOX_SLOT_KEY_WORDS * k] == key && level.slot_keys[DRAWBOX_SLOT_KEY_WORDS * k + 1] == kind)
			return (unsigned int)((char *)(level.slots + DRAWBOX_SLOT_WORDS * k) - level.records);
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
	return (unsigned int)((char *)w - level.records);
}

/* the detail slot of (key, u, v), its offset into the records; taken the first
 * time it is asked for, baked as RET (d1-detail (a)). DRAWBOX_NONE for key 0 */
static unsigned int detail_slot_at(unsigned int key, float u, float v)
{
	unsigned int ubits, vbits, *r;
	long k;

	if (!key)
		return DRAWBOX_NONE;
	memcpy(&ubits, &u, 4);
	memcpy(&vbits, &v, 4);
	for (k = 0; k < level.detail_count; k++)
	{
		r = level.detail_keys + DRAWBOX_DETAIL_KEY_WORDS * k;
		if (r[0] == key && r[1] == ubits && r[2] == vbits)
			return (unsigned int)((char *)(level.detail_slots + DRAWBOX_DETAIL_SLOT_WORDS * k) - level.records);
	}
	if (level.detail_count == level.detail_room)
		return DRAWBOX_NONE; /* not reached: the room is the distinct triples counted before */
	k = level.detail_count++;
	r = level.detail_keys + DRAWBOX_DETAIL_KEY_WORDS * k;
	r[0] = key;
	r[1] = ubits;
	r[2] = vbits;
	r[3] = r[4] = r[5] = 0;
	memset(level.detail_slots + DRAWBOX_DETAIL_SLOT_WORDS * k, 0, DRAWBOX_DETAIL_SLOT_WORDS * 4);
	level.detail_slots[DRAWBOX_DETAIL_SLOT_WORDS * k] = GE_CMD(GE_RET, 0);
	return (unsigned int)((char *)(level.detail_slots + DRAWBOX_DETAIL_SLOT_WORDS * k) - level.records);
}

/* the lists' words by spec 3b's requirements, for the bake's log line (the
 * d1-bake row): r1 the fixed light block (lighting off, the flat ambient
 * colour and alpha), r2's switch (the JUMP over the lightmap pass) and the
 * pass's own words, r3 the CALLs to the bind slots and the fog slot. Summed
 * over a BSP's lists; the slots' own words are slot_count x DRAWBOX_SLOT_WORDS */
static struct { unsigned int r1, r2_switch, r2_pass, r3_calls; } list_parts;

/* d1-pass fault 6 round 2, for an A/B side each: "passnoalpha" bakes pass 1's
 * alpha test off, "passnodepth" the depth test off for the whole list (on
 * again by pass_switches_restore) */
static int bake_noalpha, bake_nodepth;
#define GE_DEPTH_TEST 0x23
/* round 3, b30's pale cover: "passnofog" bakes the GE's fog off for the whole
 * list (on again by pass_switches_restore). The fog plane can't be the cover:
 * the PSP never draws it (psp_fixups.py SKIPPED_PASSES, structure_render_fog);
 * the GE's distance fog on LEVEL's own triangles can */
static int bake_nofog;
#define GE_FOG 0x1f
/* round 3 (2b): "passnocut" sends every crossing chunk whole, as before (2b),
 * for an A/B side; read at bake, on the main CPU (the pass may be the ME's) */
static int pass_nocut;
static int pass_noslope; /* "d1nobaseslope" (base_level) */
/* d1-wide round 13 (b): H5 split by pass, dither off in each as the old draw's
 * ge_blend(1), each with the keep word that leaves it on: "d1ditherdet" the
 * detail passes, "d1dithersub" the submerged pass (round 11's H1 and H3 are
 * out: 0 px, d1wide11_noeffect) */
static int pass_dither_det, pass_dither_sub;
#define GE_DITHER 0x20
/* GU_TEXTURE_32BITF | GU_VERTEX_32BITF | GU_TRANSFORM_3D: struct ge_vertex,
 * the cut's pieces, drawn without indices */
#define GE_FLOAT_VTYPE ((3u << 0) | (3u << 7))

/* a chunk's GE list at w, as the old path's lightmap draw sends a material
 * (psp_ge.c's level draw, build 20 on: cull, pass 1 the base map, pass 2 the
 * lightmap multiplied in where pass 1 drew; draw_pass's compact form through
 * compact_begin's matrix and texture scale). r1-r3 (spec section 3b): the
 * lighting written off every list (the level's fixed light block: it has no
 * lights); the lightmap pass a switch the level pass flips (r2: CALLs nest two
 * deep, so the pass sits in the list and is JUMPed over, not CALLed); the binds
 * a slot (r3). Its words, or 0 when its material has no pool */
/* d1-wide round 10 (a30's streak): "d1nouvoff" bakes the base pass's texture
 * offset as 0, as before */
static int bake_nouvoff;

/* s1-block (2): where a chunk's vertices and indices are read from. Under
 * "s1block" a chunk with a list in a held span reads that span's own parts
 * (level.span_parts: the vertex part, then the indices, 8-bit when
 * S1DRAW_NARROW; a lit chunk's vertex part is two equal halves, base then
 * lightmap); any other chunk reads the block's pools, 16-bit */
struct chunk_source
{
	char const *base, *lightmap; /* lightmap NULL: none */
	void const *indices;
	int narrow, from_span;
};

/* s1f-blockdel (1): a pack hit makes no block. While its bake runs, the
 * indices are in this buffer of their own (NULL: they are in the block); at
 * and lists_at are where the block would have had the indices and the lists,
 * so the chunks' records come out as with one */
static struct { unsigned short *indices; unsigned int at, lists_at; } s1noblock;

/* a chunk's indices while the bake runs */
static unsigned short const *bake_indices(struct drawbox_chunk const *chunk)
{
	if (s1noblock.indices)
		return s1noblock.indices + (chunk->index_at - s1noblock.at) / 2;
	return (unsigned short const *)(level.block + chunk->index_at);
}

static struct chunk_source chunk_source(struct drawbox_chunk const *chunk, struct drawbox_material const *material)
{
	struct chunk_source from;
	long n = chunk - level.chunks;
	unsigned int span = level.span_parts ? level.span_list[n] : 0;
	int lit = material->lightmap_at != DRAWBOX_NONE;

	if (span && level.span_parts[2 * n + 1])
	{
		unsigned int vertices = level.span_parts[2 * n], indices = level.span_parts[2 * n + 1];

		from.base = (char const *)vertices;
		from.lightmap = lit ? (char const *)(vertices + (indices - vertices) / 2) : NULL;
		from.indices = (void const *)indices;
		from.narrow = (span & S1DRAW_NARROW) != 0;
		from.from_span = 1;
	}
	else
	{
		from.base = level.block + material->base_at;
		from.lightmap = lit ? level.block + material->lightmap_at : NULL;
		from.indices = level.block + chunk->index_at;
		from.narrow = 0;
		from.from_span = 0;
	}
	return from;
}

static unsigned int source_index(struct chunk_source const *from, unsigned int i)
{
	return from->narrow ? ((unsigned char const *)from->indices)[i] : ((unsigned short const *)from->indices)[i];
}

/* the base pass's texture offset for a chunk: the whole number of repeats that
 * brings the middle of its uvs near 0, as the old draw's uv_shift does by the
 * vertex nearest the eye (the GE loses precision on large coordinates; a whole
 * repeat changes nothing under REPEAT). From the pool as the GE reads it */
static void chunk_uv_offset(struct drawbox_chunk const *chunk, struct drawbox_material const *material, float offset[2])
{
	struct chunk_source from = chunk_source(chunk, material);
	short const *pool = (short const *)from.base;
	int low[2] = {32767, 32767}, high[2] = {-32768, -32768}, axis;
	unsigned int i;

	offset[0] = offset[1] = 0.0f;
	if (bake_nouvoff)
		return;
	for (i = 0; i < chunk->index_count; i++)
		for (axis = 0; axis < 2; axis++)
		{
			int q = pool[5 * source_index(&from, i) + axis];

			if (q < low[axis]) low[axis] = q;
			if (q > high[axis]) high[axis] = q;
		}
	for (axis = 0; axis < 2; axis++)
		offset[axis] = -floorf((float)(low[axis] + high[axis]) * (0.5f / 32768.0f) * material->uv_scale[axis] + 0.5f);
}

/* d1-glowwalk: the glow pass's texture offset each frame, chunk_uv_offset's
 * formula over 8 sampled indices (step index_count/8+1) instead of every one
 * (c20 draws ~42 glow chunks a frame). Any whole number of repeats draws the
 * same under REPEAT, so the sample's middle need only be near the chunk's; 0
 * under d1nouvoff, as the base's */
static void glow_uv_offset(struct drawbox_chunk const *chunk, struct drawbox_material const *material, float offset[2])
{
	struct chunk_source from = chunk_source(chunk, material);
	short const *pool = (short const *)from.base;
	int low[2] = {32767, 32767}, high[2] = {-32768, -32768}, axis;
	unsigned int i, step = chunk->index_count / 8 + 1;

	offset[0] = offset[1] = 0.0f;
	if (bake_nouvoff)
		return;
	for (i = 0; i < chunk->index_count; i += step)
		for (axis = 0; axis < 2; axis++)
		{
			int q = pool[5 * source_index(&from, i) + axis];

			if (q < low[axis]) low[axis] = q;
			if (q > high[axis]) high[axis] = q;
		}
	for (axis = 0; axis < 2; axis++)
		offset[axis] = -floorf((float)(low[axis] + high[axis]) * (0.5f / 32768.0f) * material->uv_scale[axis] + 0.5f);
}

static unsigned int bake_list(struct drawbox_chunk *chunk, unsigned int *w, unsigned int cull, unsigned int front)
{
	struct drawbox_material const *material = &level.materials[chunk->material];
	unsigned int *start = w, *jump;
	void const *indices = level.block + chunk->index_at;
	float uv_offset[2];

	chunk->lightmap_switch = 0;
	if (material->base_at == DRAWBOX_NONE || chunk->index_count == 0)
		return 0;
	*w++ = GE_CMD(GE_LIGHTING, 0);
	if (bake_nodepth)
		*w++ = GE_CMD(GE_DEPTH_TEST, 0);
	if (bake_nofog)
		*w++ = GE_CMD(GE_FOG, 0);
	*w++ = GE_CMD(GE_FRONT_FACE, front);
	*w++ = GE_CMD(GE_CULL, cull);
	*w++ = GE_CMD(GE_AMBIENT_COLOR, chunk->color); /* the flat colour when the base slot is unbound */
	*w++ = GE_CMD(GE_AMBIENT_ALPHA, chunk->color >> 24);
	list_parts.r1 += 3; /* LIGHTING, AMBIENT_COLOR, AMBIENT_ALPHA */
	list_parts.r3_calls += 2; /* the base slot's CALL, below */
	w = emit_address(w, GE_CALL, level.records + material->matrix_at);
	/* pass 1: the base map; the slot comes after the alpha test so a bound
	 * texture without alpha can turn it off */
	*w++ = GE_CMD(GE_TEX_FUNC, ((chunk->alpha_tested ? GE_TCC_RGBA : GE_TCC_RGB) << 8) | GE_TFX_REPLACE);
	*w++ = GE_CMD(GE_TEX_WRAP, (GE_REPEAT << 8) | GE_REPEAT);
	*w++ = GE_CMD(GE_ALPHA_FUNC, GE_GREATER | (0x7f << 8) | (0xff << 16));
	*w++ = GE_CMD(GE_ALPHA_TEST, chunk->alpha_tested && !bake_noalpha ? 1 : 0);
	w = emit_address(w, GE_CALL, level.records + material->base_slot_at);
	*w++ = GE_CMD(GE_TEX_SCALE_U, ge_float(material->uv_scale[0]));
	*w++ = GE_CMD(GE_TEX_SCALE_V, ge_float(material->uv_scale[1]));
	/* s1f-blockdel: with no block the list is a scratch one, written only for
	 * its length and its switch's place; no vertex is there to read */
	if (s1noblock.indices)
		uv_offset[0] = uv_offset[1] = 0.0f;
	else
		chunk_uv_offset(chunk, material, uv_offset);
	*w++ = GE_CMD(GE_TEX_OFFSET_U, ge_float(uv_offset[0]));
	*w++ = GE_CMD(GE_TEX_OFFSET_V, ge_float(uv_offset[1]));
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
		w = emit_address(w, GE_CALL, level.records + material->lightmap_slot_at);
		*w++ = GE_CMD(GE_TEX_FUNC, (GE_TCC_RGB << 8) | GE_TFX_REPLACE);
		*w++ = GE_CMD(GE_TEX_WRAP, (GE_CLAMP << 8) | GE_CLAMP);
		*w++ = GE_CMD(GE_TEX_SCALE_U, ge_float(32768.0f / 32767.0f));
		*w++ = GE_CMD(GE_TEX_SCALE_V, ge_float(32768.0f / 32767.0f));
		/* the lightmap clamps: no offset */
		*w++ = GE_CMD(GE_TEX_OFFSET_U, 0);
		*w++ = GE_CMD(GE_TEX_OFFSET_V, 0);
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
 * states that draw also sets are per frame and not baked here (the glow's
 * colours: glow_refresh) */
static void material_state(struct structure_bsp const *bsp, struct structure_lightmap const *lightmap,
	struct structure_material const *material, int lit, struct drawbox_material *out)
{
	char const *shader = material->shader.index == NONE ? NULL :
		(char const *)shader_definition_get(material->shader.index);
	unsigned long hash = (unsigned long)shader * 2654435761UL;
	unsigned int r = 96 + ((hash >> 8) & 0x7F), g = 96 + ((hash >> 16) & 0x7F), b = 80 + ((hash >> 24) & 0x5F);

	out->color = 0xFF000000u | (b << 16) | (g << 8) | r;
	/* d1-glow: psp_fixups.py's lit test (type 3 at +36, the map's index at +608) */
	out->glow_shader = shader && *(short const *)(shader + 36) == 3 && *(long const *)(shader + 608) != NONE ? shader : NULL;
	out->glow_color[0] = out->glow_color[1] = 0;
	out->base_key = 0;
	out->alpha_tested = 0;
	if (shader && *(short const *)(shader + 36) == 3)
	{
		out->base_key = psp_relief_key(psp_tex_bitmap_key(*(long const *)(shader + 148), 0));
		out->alpha_tested = *(unsigned short const *)(shader + 40) & 1;
	}
	{
		int width = 0, height = 0;

		if (out->base_key)
			psp_tex_size(out->base_key, &width, &height);
		out->base_size = ((unsigned int)width << 16) | ((unsigned int)height & 0xffffu);
	}
	/* d1-detail (a): the detail maps' keys and tiling, psp_fixups.py:642-682 word for
	 * word (+176/+180 and +196 the detail map, +244/+248 and +264 the micro map; a
	 * blended shader's first map dropped, the rescale by the base map's size) */
	out->detail_key[0] = out->detail_key[1] = 0;
	out->detail_scale[0][0] = out->detail_scale[0][1] = out->detail_scale[1][0] = out->detail_scale[1][1] = 1.0f;
	if (shader && out->base_key)
	{
		int which;

		for (which = 0; which < 2; which++)
		{
			short function = *(short const *)(shader + (which ? 244 : 176));
			float scale = *(float const *)(shader + (which ? 248 : 180));
			unsigned int key = function == 2 ? 0 : psp_tex_bitmap_key(*(long const *)(shader + (which ? 264 : 196)), 0);

			if (!which && *(short const *)(shader + 42) != 0 && *(long const *)(shader + 216) != -1 &&
				*(long const *)(shader + 216) != *(long const *)(shader + 196))
				key = 0;
			if (!key || scale <= 0.0f)
				continue;
			out->detail_key[which] = key;
			out->detail_scale[which][0] = out->detail_scale[which][1] = scale;
			if ((*(unsigned short const *)(shader + 108) & 1) && *(short const *)(key + 4) > 0 && *(short const *)(key + 6) > 0)
			{
				out->detail_scale[which][0] *= (float)*(short const *)((out->base_key & ~3u) + 4) / (float)*(short const *)(key + 4);
				out->detail_scale[which][1] *= (float)*(short const *)((out->base_key & ~3u) + 6) / (float)*(short const *)(key + 6);
			}
		}
	}
	out->lightmap_key = 0;
	if (lit && bsp->lightmap_group.index != NONE)
		out->lightmap_key = (unsigned int)bitmap_group_try_and_get_bitmap(bsp->lightmap_group.index, lightmap->bitmap_index);
}

/* s1-step (briefs/d1_bspform.md 'S1 build cut', lead 01:4x): under "s1step"
 * the kept spans stay span-relative (s1span_print leaves them unplaced, the
 * pack's stand-in) and the camera's step copies them into a fixed page pool.
 * (2) each cluster's portal neighbours, from the bake: cluster c's are
 * neighbours[neighbour_at[c] .. neighbour_at[c + 1]) (malloc'd, freed with the
 * spans). (3) the pool: one malloc of S1STEP_POOL_KB in 4 KB pages (lead rule
 * 3, r2) on a 16-byte step, its owner map (1 B a page: 0 free, 1 held, 2 freed
 * but last frame's lists may still read it) in the same malloc past the pages;
 * kept for the map, freed at drawbox_level_free. Per cluster {first page,
 * pages, last frame in the camera's PVS, held, want (1 the camera's PVS, 2 a
 * neighbour's), no room this step}. (4) the step: s1step_frame, from
 * drawbox_level_pass_prepare. (5) the counts, since the map began */
#define S1STEP_POOL_KB 1440
#define S1STEP_PAGE 4096u
#define S1STEP_PAGES (S1STEP_POOL_KB * 1024u / S1STEP_PAGE)
#define S1STEP_PACE 6 /* neighbours' spans copied a frame (lead 02:0x rule 1) */
/* "s1form" (task s1f-src, S1's PSP form): the spans live in the pack, not in
 * RAM. The bake writes them there (or finds them) and keeps only each
 * cluster's {offset, bytes} (span_at); the step reserves a page run as before
 * and asks the pack reader for the span (reading: its slot); a frame polls the
 * reads and places a span only once it's whole. A read in flight holds its
 * pages (counted used, owner 1) and is never evicted. The pack's handle is
 * taken for a step's reads and let go once none is in flight (lead 03:5x) */
#define S1FORM_IN_FLIGHT 24 /* under S1READER_SLOTS: a done slot is polled before the ring reuses it */
struct s1step_cluster
{
	unsigned short first, pages;
	unsigned long last;
	unsigned char held, want, no_room, reading;
	signed char slot;
};
static struct
{
	short *neighbours;
	unsigned int *neighbour_at;
	char *pool_raw, *pool;
	unsigned char *owner;
	struct s1step_cluster *clusters;
	long camera;
	int on, pending;
	unsigned int used;
	unsigned long steps, held, copied, copied_bytes, evicted, quiet, late, no_room, most;
	/* s1form: on for this bsp, the offset table, reads in flight, counts */
	int form, open_state; /* open_state: -1 not tried this frame, else psp_s1form_open's */
	unsigned int *span_at;
	unsigned int in_flight;
	unsigned long asked, read_failed, ring_full, settled; /* settled: s1form_settle's waits */
	/* s1f-blockdel: those waits, and their us, with no block to draw from */
	unsigned long gone_waits, gone_wait_us;
} s1step;
static void s1step_line(void);
static void s1block_line(void);
static void s1step_frame(void);
/* s1f-fetch (3), defined after the light cache it fills */
static void s1fetch_free(void);
static void s1fetch_frame(void);
static void s1fetch_load(void);
static int s1fetch_reading(void);

/* s1-draw: the kept spans freed (every free under if: free(NULL) stops this
 * build, lesson free-null-any-close), from both the full free and the release
 * a bsp switch and every bake begin with, before they clear level */
static unsigned long s1readers_number_bytes, s1readers_home_far; /* s1-readers (1), (2): below */
static unsigned long s1readers_rehomed; /* s1-readers (5): s1step_evict's */
static void s1owners_line(void); /* s1-readers (6), below: declared before s1draw_free's call */
static void s1draw_free(void)
{
	long c;

	/* s1form: no read may still land in the pool's pages once they're free */
	if (s1step.form)
	{
		psp_s1form_wait_idle();
		psp_s1form_close();
		s1step.in_flight = 0;
		s1step.form = 0;
	}
	/* s1f-fetch: its buffer too, no read left to land in it */
	s1fetch_free();
	DRAWBOX_FREE(s1step.span_at);
	s1step.span_at = NULL;
	/* s1-step (5): the line before the frees (a switch's release, the map's
	 * free); the pool's held pages freed, not yet past the GE's quiet */
	if (s1step.on)
	{
		s1step_line();
		for (c = 0; c < (long)S1STEP_PAGES; c++)
			if (s1step.owner[c] == 1)
				s1step.owner[c] = 2;
		s1step.used = 0;
		s1step.held = 0;
		s1step.on = 0;
	}
	DRAWBOX_FREE(s1step.clusters);
	DRAWBOX_FREE(s1step.neighbours);
	DRAWBOX_FREE(s1step.neighbour_at);
	s1step.clusters = NULL;
	s1step.neighbours = NULL;
	s1step.neighbour_at = NULL;

	if (level.spans)
	{
		for (c = 0; c < level.cluster_count; c++)
			DRAWBOX_FREE(level.spans[c]);
		DRAWBOX_FREE(level.spans);
	}
	DRAWBOX_FREE(level.span_list);
	if (level.span_parts) /* the drawbox heap stops on free(NULL) */
		DRAWBOX_FREE(level.span_parts);
	level.span_parts = NULL;
	if (level.homes) /* s1-readers (4): the bsp's line first */
		psp_ge_s1readers_line((int)level.bsp_index, level.home_bytes, s1readers_number_bytes, s1readers_home_far,
			s1readers_rehomed);
	if (level.homes) /* s1-readers (6): "s1owners" */
		s1owners_line();
	if (level.homes) /* s1-readers (2) */
		DRAWBOX_FREE(level.homes);
	level.homes = NULL;
	level.home_bytes = 0;
}
static void groundcount_end(void); /* d1-groundcount, below */

/* d1-ramlight option C: the words the two lookup readers ask, kept by vertex,
 * so a vertex asked again costs no stick read (2048 entries, 4-way LRU, 64 KB
 * since d1-ramlight-2048, 512 entries missed the 1 ms bar;
 * a set is kept most recent first). Hashed as ramsim_feed hashed, which sized
 * it (ramsim-emu2). Emptied with the level and on a lookup with no material */
#define LIGHTCACHE_WAYS 4
#define LIGHTCACHE_SETS 512

struct lightcache_entry
{
	unsigned int vertex_address;
	unsigned int vertex_index;
	float base_uv[2];
	unsigned int normal;
	unsigned int radiosity; /* 0 when the material isn't vertex lit */
	short lightmap_uv[2];
	unsigned int valid;
};

typedef char lightcache_entry_is_32_bytes[sizeof(struct lightcache_entry) == 32 ? 1 : -1];

static struct lightcache_entry lightcache[LIGHTCACHE_SETS][LIGHTCACHE_WAYS];
static int lightcache_used = 0;

static void lightcache_clear(void)
{
	if (lightcache_used)
		memset(lightcache, 0, sizeof(lightcache));
	lightcache_used = 0;
}

void drawbox_level_free(void)
{
	/* bakesteps: each free, from the bake or an engine unload site (d1bake-boot
	 * 47943475588 stopped before the bake's stage line) */
	/* d1bake-boot 47946285207, 47948098299: free(NULL) stops this build (the
	 * freeguard run passed it, the plain one didn't), so every free here goes
	 * through DRAWBOX_FREE */
	int steps = psp_keep("bakesteps");

	lightcache_clear();
	if (steps)
		platform_log("bakesteps: free, allocated %08x, level at %08x, %u bytes", (unsigned int)level.allocated,
			(unsigned int)&level, (unsigned int)sizeof(level));
	s1draw_free();
	/* s1-step (3): the pool is the map's, its counts with it */
	DRAWBOX_FREE(s1step.pool_raw);
	memset(&s1step, 0, sizeof(s1step));
	groundcount_end();
	ground_free();
	DRAWBOX_FREE(level.records_allocated);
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

/* d1-bspbake (lead 21:5x): a BSP let go of inside a map (the switch, the
 * reload) drops its contents but holds the block, so the next bsp's bake
 * reuses it rather than asking the heap for one run that long again (d20's
 * return to bsp 0 asked 1574304 B, largest block 1267 KB: dbd1_d20_heap).
 * The runs go; everything but allocated, block and capacity is cleared.
 * drawbox_level_free stays the full free, at scenario_unload */
void drawbox_level_release(void)
{
	void *allocated = level.allocated;
	char *block = level.block;
	unsigned int capacity = level.capacity;
	void *records_allocated = level.records_allocated;
	unsigned int records_capacity = level.records_capacity;

	if (psp_keep("bakesteps"))
		platform_log("bakesteps: release, allocated %08x, capacity %u", (unsigned int)allocated, capacity);
	groundcount_end();
	ground_free();
	DRAWBOX_FREE(level.runs);
	s1draw_free();
	memset(&level, 0, sizeof(level));
	level.allocated = allocated;
	level.block = block;
	level.capacity = capacity;
	level.records_allocated = records_allocated;
	level.records_capacity = records_capacity;
	level.bsp_index = -1;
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
static struct { unsigned long frames, clusters, calls, skipped, binds, unbound, switches, crossing, crossing_most, detail_binds, detail_chunks, detail_draws, detail_far; } pass_counts;
/* drawbox_level_pass_prepare's calls: a slot's once-a-pass stamp (its key
 * record's word 3) */
static unsigned long prepares;

/* d1-heldset (bspform S1's held-set count), "heldset": prints only. The bake
 * puts each cluster's piece bytes (its drawn chunks' indices, and each chunk's
 * own distinct vertices re-cut from the pool) in heldset_kb, in bytes; prepare
 * sums them over the frame's clusters. heldset_on: this bsp's table is filled */
#define DRAWBOX_HELDSET_CLUSTERS 1024
static unsigned int heldset_kb[DRAWBOX_HELDSET_CLUSTERS];
static int heldset_on;
static struct { unsigned long clusters, kb; } heldset_most;
/* d1-stepunion, under "heldset" too: a cluster's piece bytes with a chunk's
 * indices at a byte each when it names 256 vertices or fewer (F2), and its
 * records (its own, its chunks', their lists). The camera's cluster as of the
 * last change, and the frame it changed */
static unsigned int heldset_f2[DRAWBOX_HELDSET_CLUSTERS];
static unsigned int heldset_records[DRAWBOX_HELDSET_CLUSTERS];
/* s1-draw: the chunk counts are since the map began; kept and no_memory are the
 * last bake's. s1-block: block_reads, the chunks drawn off a span whose cut,
 * detail, glow and submerged would still read the block (bar 0) */
static struct { unsigned long chunks, spans, narrow, lit, cut, block_reads; unsigned int kept, no_memory; } s1draw_counts;
static long stepunion_camera;
static unsigned long stepunion_since;
extern long psp_stepunion_cluster(void); /* render.c: render.cluster_index */

/* the F2 piece bytes of every cluster either a or n sees (n == a: a's PVS),
 * their records' bytes in *records */
static unsigned int stepunion_bytes(long a, long n, unsigned int *records)
{
	unsigned int bytes = 0;
	long b;

	*records = 0;
	for (b = 0; b < level.cluster_count; b++)
		if (scenario_test_pvs((short)a, (short)b) || scenario_test_pvs((short)n, (short)b))
		{
			bytes += heldset_f2[b];
			*records += heldset_records[b];
		}
	return bytes;
}

/* d1-groundcount (bspform S1's count c, the ground answer's span and the light
 * cache's size), "groundcount": prints only. One heap block, outside level (its
 * memset would lose it): a material's first vertex (offset), then 5 B a vertex
 * of every material's own: its owner (the first cluster whose chunks name it,
 * -1 none), flags (1: up, normal z >= 0.7; 2: ever asked by the light lookup)
 * and the frame that last asked it. A cluster has its own frame stamp and four
 * longs for the dump */
#define DRAWBOX_GROUNDCOUNT_UP 1
#define DRAWBOX_GROUNDCOUNT_ASKED 2
static struct
{
	void *block; /* NULL: off */
	long *offset;
	unsigned long *tally;
	short *owner;
	unsigned short *stamp, *cluster_stamp;
	unsigned char *flags;
	long vertices, clusters;
	/* this frame's asks, and the most distinct a frame of this bsp so far */
	unsigned long asked, in_pvs, out_pvs, none, asked_clusters, most;
} groundcount;

/* after the chunks are filled: each cluster's distinct vertices, those an
 * earlier cluster owns (shared), and the up ones, its ground span at 20 B each.
 * The stamps mark a vertex counted for this cluster, and are cleared after */
static void groundcount_own(void)
{
	unsigned long owned = 0, up = 0, worst = 0;
	long c, worst_at = -1;

	for (c = 0; c < level.cluster_count; c++)
	{
		struct drawbox_cluster const *cluster = &level.clusters[c];
		unsigned long named = 0, shared = 0, floors = 0;
		unsigned int n, j;

		for (n = 0; n < cluster->chunk_count && cluster->first_chunk + n < (unsigned int)level.chunk_count; n++)
		{
			struct drawbox_chunk const *chunk = &level.chunks[cluster->first_chunk + n];
			unsigned short const *index = (unsigned short const *)(level.block + chunk->index_at);
			unsigned int count;
			long first;

			if (chunk->material >= level.material_count)
				continue;
			count = (unsigned int)level.materials[chunk->material].vertex_count;
			first = groundcount.offset[chunk->material];
			for (j = 0; j < chunk->index_count; j++)
			{
				long v = first + index[j];
				int floor_one;

				if (index[j] >= count || groundcount.stamp[v] == (unsigned short)(c + 1))
					continue;
				groundcount.stamp[v] = (unsigned short)(c + 1);
				floor_one = groundcount.flags[v] & DRAWBOX_GROUNDCOUNT_UP;
				named++;
				if (floor_one)
					floors++;
				if (groundcount.owner[v] >= 0)
					shared++;
				else
				{
					groundcount.owner[v] = (short)c;
					owned++;
					if (floor_one)
						up++;
				}
			}
		}
		platform_log("groundcount: bsp %d cluster %ld: verts %lu (shared %lu), up %lu (%lu KB)", (int)level.bsp_index, c,
			named, shared, floors, floors * 20 / 1024);
		if (floors > worst)
		{
			worst = floors;
			worst_at = c;
		}
	}
	memset(groundcount.stamp, 0, groundcount.vertices * 2);
	platform_log("groundcount: bsp %d: verts %ld, owned %lu, up %lu, worst cluster up %lu at %ld", (int)level.bsp_index,
		groundcount.vertices, owned, up, worst, worst_at);
}

/* the light lookup asks material k's vertex: counted once a frame, in or out of
 * the camera cluster's PVS by its owner */
static void groundcount_ask(long k, int vertex_index)
{
	long v = groundcount.offset[k] + vertex_index;
	unsigned short now = (unsigned short)(pass_counts.frames % 65535 + 1);
	long owner, camera;

	groundcount.flags[v] |= DRAWBOX_GROUNDCOUNT_ASKED;
	if (groundcount.stamp[v] == now)
		return;
	groundcount.stamp[v] = now;
	groundcount.asked++;
	owner = groundcount.owner[v];
	if (owner < 0)
	{
		groundcount.none++;
		return;
	}
	camera = psp_stepunion_cluster();
	if (camera >= 0 && camera < groundcount.clusters && scenario_test_pvs((short)camera, (short)owner))
		groundcount.in_pvs++;
	else
		groundcount.out_pvs++;
	if (groundcount.cluster_stamp[owner] != now)
	{
		groundcount.cluster_stamp[owner] = now;
		groundcount.asked_clusters++;
	}
}

/* a line a cluster with any vertex ever asked, by owner */
static void groundcount_clusters(void)
{
	long c, v;

	memset(groundcount.tally, 0, groundcount.clusters * 16);
	for (v = 0; v < groundcount.vertices; v++)
	{
		unsigned long *t;
		int flags = groundcount.flags[v];

		if (groundcount.owner[v] < 0)
			continue;
		t = groundcount.tally + 4 * groundcount.owner[v];
		if (flags & DRAWBOX_GROUNDCOUNT_ASKED)
			t[0]++;
		if (flags & DRAWBOX_GROUNDCOUNT_UP)
			t[1]++;
		t[2]++;
		if (flags == (DRAWBOX_GROUNDCOUNT_UP | DRAWBOX_GROUNDCOUNT_ASKED))
			t[3]++;
	}
	for (c = 0; c < groundcount.clusters; c++)
	{
		unsigned long const *t = groundcount.tally + 4 * c;

		if (t[0])
			platform_log("groundcount: bsp %d cluster %ld: asked ever %lu of up %lu, verts %lu (asked up %lu)",
				(int)level.bsp_index, c, t[0], t[1], t[2], t[3]);
	}
}

/* the next frame's prepare: the last frame's asks */
static void groundcount_frame(void)
{
	unsigned long frame = pass_counts.frames;

	if (groundcount.asked > groundcount.most || frame % 30 == 0)
		platform_log("groundcount: bsp %d frame %lu: asked %lu distinct (in pvs %lu, out %lu, none %lu), clusters %lu, camera %ld",
			(int)level.bsp_index, frame, groundcount.asked, groundcount.in_pvs, groundcount.out_pvs, groundcount.none,
			groundcount.asked_clusters, psp_stepunion_cluster());
	if (groundcount.asked > groundcount.most)
		groundcount.most = groundcount.asked;
	groundcount.asked = groundcount.in_pvs = groundcount.out_pvs = groundcount.none = groundcount.asked_clusters = 0;
	if (frame && frame % 300 == 0)
		groundcount_clusters();
}

/* the bsp goes (free or release): its last cluster lines, then the block */
static void groundcount_end(void)
{
	if (!groundcount.block)
		return;
	groundcount_clusters();
	DRAWBOX_FREE(groundcount.block);
	memset(&groundcount, 0, sizeof(groundcount));
}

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
	k = (long)((slot_offset - (unsigned int)((char *)level.slots - level.records)) / (DRAWBOX_SLOT_WORDS * 4));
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
/* s1-draw (4): the same switch in the chunk's list in its span (same
 * lightmap_switch offset; off JUMPs to the span list's five tail words), in the
 * same order, flipped on its own state so it can never drift from the block's */
static void s1draw_switch(unsigned int *list, struct drawbox_chunk const *chunk, int on)
{
	unsigned int *at = list + chunk->lightmap_switch, off[2];

	if (on == (at[1] == GE_CMD(GE_NOP, 0)))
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
}

static void lightmap_switch_set(struct drawbox_chunk const *chunk, unsigned int slot_offset)
{
	unsigned int *list, *at, *keys, off[2];
	long k;
	int on, is_on;

	if (chunk->lightmap_switch == 0 || slot_offset == DRAWBOX_NONE)
		return;
	k = (long)((slot_offset - (unsigned int)((char *)level.slots - level.records)) / (DRAWBOX_SLOT_WORDS * 4));
	keys = level.slot_keys + DRAWBOX_SLOT_KEY_WORDS * k;
	on = keys[2] != 0;
	if (level.span_list && level.span_list[chunk - level.chunks])
		s1draw_switch((unsigned int *)S1DRAW_ADDRESS(level.span_list[chunk - level.chunks]), chunk, on);
	if (!level.block) /* s1f-blockdel: no baked list, the span's is the one */
		return;
	list =(unsigned int *)(level.block + chunk->list_at);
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

/* d1-detail (a): the frame's detail inputs (psp_ge_detail_frame), asked once a
 * frame by drawbox_level_pass_prepare on the main CPU; detail_on 0: the detail
 * passes are off this frame. The pass (b) reads them */
static struct psp_ge_detail_frame_state detail_frame;
static int detail_on;

/* d1-wide round 10 (a30's speckle): the base pass's mip level as the old draw
 * picks it (texture_levels_by_distance, a slope a material), asked once a frame
 * beside detail_frame and read uncached by the pass. on 0: "d1nobaseslope",
 * the state left as it comes, as before */
static struct { float pixels, bias; int mode, on, dither_det, dither_sub; } base_level; /* dither_*: H5 by pass, this frame */
#define GE_LEVEL_SLOPE 2 /* pspgu's GU_TEXTURE_SLOPE */

/* a GE level-mode word (sceGuTexLevelMode): the bias in sixteenths, clamped to a
 * signed byte, over the mode */
static unsigned int level_mode_word(int mode, float bias)
{
	int offset = (int)(bias * 16.0f);

	if (offset > 128)
		offset = 128;
	if (offset < -128)
		offset = -128;
	return GE_CMD(GE_TEX_LEVEL, ((unsigned int)offset << 16) | (unsigned int)mode);
}

/* a fog's two distance words (sceGuFog): the far end, then 1 / (far - near) */
static void fog_words(unsigned int *w, float near_d, float far_d)
{
	float distance = far_d - near_d;

	distance = (distance > 0.00001f || distance < -0.00001f) ? 1.0f / distance : 0.0f;
	w[0] = GE_CMD(GE_FOG1, ge_float(far_d));
	w[1] = GE_CMD(GE_FOG2, ge_float(distance));
}

/* d1-detail (a): a detail slot (its offset into the records) brought up to date,
 * once a frame. Its words are a detail pass's state, as psp_ge.c's passes 3
 * and 4 set it (psp_ge.c:11960-11993): the map's texture on, the replace
 * function, repeat, the tiling, offset 0, depth EQUAL and masked, the fog faded
 * to the map's neutral grey between near and far, 2 x src x dst blending and
 * the level mode; then the bind words (psp_tex_slot_words) and RET. The
 * slope is a material's (its uv density), so the pass sends it, not the slot.
 * Not here: the dither (ge_layer_dither, a frame state the list's draws keep)
 * and the cull (the list left it off; EQUAL depth keeps a back face out).
 * Written like slot_refresh: the first word RET while the rest is written, then
 * the first word; unbound (not resident) it is RET alone, the record's word 3
 * the address bound, 0 for none, which the pass reads to skip the draw */
static void detail_slot_refresh(unsigned int slot_offset)
{
	unsigned int *r, *w, words[DRAWBOX_DETAIL_SLOT_WORDS], address = 0, n = 0, grey;
	long k;
	int has_alpha = 0;
	float scale_u, scale_v;

	if (slot_offset == DRAWBOX_NONE)
		return;
	k = (long)((slot_offset - (unsigned int)((char *)level.detail_slots - level.records)) / (DRAWBOX_DETAIL_SLOT_WORDS * 4));
	r = level.detail_keys + DRAWBOX_DETAIL_KEY_WORDS * k;
	if (r[4] == (unsigned int)prepares)
		return;
	r[4] = (unsigned int)prepares;
	w = level.detail_slots + DRAWBOX_DETAIL_SLOT_WORDS * k;
	if (detail_on)
		psp_tex_slot_words(r[0], NULL, &address, &has_alpha);
	if (!address)
	{
		if (r[3] == 0)
			return;
		w[0] = GE_CMD(GE_RET, 0);
		sceKernelDcacheWritebackRange(w, 4);
		r[3] = 0;
		sceKernelDcacheWritebackRange(r, DRAWBOX_DETAIL_KEY_WORDS * 4);
		return;
	}
	grey = psp_ge_detail_neutral(r[0]);
	words[n++] = GE_CMD(GE_NOP, 0); /* the gate, set last */
	words[n++] = GE_CMD(GE_TEXTURE, 1);
	words[n++] = GE_CMD(GE_TEX_FUNC, (GE_TCC_RGB << 8) | GE_TFX_REPLACE);
	words[n++] = GE_CMD(GE_TEX_WRAP, (GE_REPEAT << 8) | GE_REPEAT);
	memcpy(&scale_u, &r[1], 4);
	memcpy(&scale_v, &r[2], 4);
	words[n++] = GE_CMD(GE_TEX_SCALE_U, ge_float(scale_u));
	words[n++] = GE_CMD(GE_TEX_SCALE_V, ge_float(scale_v));
	words[n++] = GE_CMD(GE_TEX_OFFSET_U, 0);
	words[n++] = GE_CMD(GE_TEX_OFFSET_V, 0);
	words[n++] = GE_CMD(GE_DEPTH_FUNC, GE_EQUAL);
	words[n++] = GE_CMD(GE_DEPTH_MASK, 1);
	fog_words(words + n, detail_frame.near_d, detail_frame.far_d);
	n += 2;
	words[n++] = GE_CMD(GE_FOG_COLOR, grey);
	words[n++] = GE_CMD(GE_BLEND_FUNC, GE_DST_COLOR | (GE_DST_COLOR << 4) | (GE_ADD << 8)); /* DST_COLOR over SRC_COLOR: both 0 */
	words[n++] = GE_CMD(GE_BLEND, 1);
	words[n++] = level_mode_word(detail_frame.mode, detail_frame.bias);
	n += (unsigned int)psp_tex_slot_words(r[0], words + n, &address, &has_alpha);
	words[n++] = GE_CMD(GE_RET, 0);
	if (n > DRAWBOX_DETAIL_SLOT_WORDS)
		return; /* not reached: 16 fixed words, 40 bind words at most, RET */
	/* the map's size, word 5 of the record: the pass's slope input (a map's
	 * size is its own, so it changes only when the texture does) */
	{
		int map_width = 0, map_height = 0;
		unsigned int size;

		psp_tex_size(r[0], &map_width, &map_height);
		size = ((unsigned int)map_width << 16) | ((unsigned int)map_height & 0xffffu);
		if (r[5] != size)
		{
			r[5] = size;
			sceKernelDcacheWritebackRange(r, DRAWBOX_DETAIL_KEY_WORDS * 4);
		}
	}
	if (r[3] == address && memcmp(w + 1, words + 1, (n - 1) * 4) == 0)
		return;
	w[0] = GE_CMD(GE_RET, 0);
	sceKernelDcacheWritebackRange(w, 4);
	memcpy(w + 1, words + 1, (n - 1) * 4);
	sceKernelDcacheWritebackRange(w, DRAWBOX_DETAIL_SLOT_WORDS * 4);
	w[0] = words[0];
	sceKernelDcacheWritebackRange(w, 4);
	r[3] = address;
	sceKernelDcacheWritebackRange(r, DRAWBOX_DETAIL_KEY_WORDS * 4);
	pass_counts.detail_binds++;
}

/* the switches a chunk's list leaves off (LIGHTING, CULL, TEXTURE, ALPHA_TEST
 * at its end; BLEND after its lightmap pass), as pspgu.h numbers them in
 * gu_states and their command words (psp_ge.c's gu_state_command) */
static const unsigned char pass_switches[][2] = {
	{10, GE_LIGHTING}, {5, GE_CULL}, {9, GE_TEXTURE}, {0, GE_ALPHA_TEST}, {4, GE_BLEND},
	{1, GE_DEPTH_TEST}, /* "passnodepth"'s (fault 6 round 2) */
	{7, GE_FOG}, /* "passnofog"'s (round 3) */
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

/* d1-detail (b): each material's uv_per_unit, at bake after the chunks: psp_ge.c's
 * uv_density (sqrt of the uv area over the world area of its first 512
 * triangles) over the pool as the GE reads it (the 16-bit uvs over 32768 times
 * uv_scale; positions in lattice steps, a constant factor off the world's by
 * COMPACT_STEP), the chunks' triangles in chunk order. A lead, not the old
 * path's number: its triangles are a stream's kept ones in the draw's order */
/* (in three parts so a bake with no block can add a material's chunks while
 * its pool is in the one buffer: s1f-blockdel) */
static float *uv_density_begin(int filled)
{
	float *uv_area;
	long k;

	for (k = 0; k < level.material_count; k++)
		level.materials[k].uv_per_unit = 0.0f; /* the block is malloc's */
	if (level.material_count <= 0 || !filled)
		return NULL;
	/* one block, so one free: d1detail-emu3 (48343331152) took the unguarded
	 * free(NULL) of a failed calloc at bake+0x1d28; the heap is short (A48) */
	/* malloc + memset, not calloc: the engine maps malloc/free to debug_malloc/
	 * debug_free and not calloc, so a calloc block freed at :1049 had no debug
	 * header (d1detail-emu5 48348260170: only d1uvoff ran; write to 0+4 in
	 * debug_free from bake+0x1ce4) */
	uv_area = (float *)malloc((size_t)level.material_count * (2 * sizeof(float) + sizeof(unsigned short)));
	if (!uv_area)
		platform_log("d1detail: uv density: no heap for %ld materials, uv_per_unit stays 0 (detail off)",
			level.material_count);
	else
		memset(uv_area, 0, (size_t)level.material_count * (2 * sizeof(float) + sizeof(unsigned short)));
	return uv_area;
}

/* one chunk's triangles into its material's sums; pool: its material's */
static void uv_density_chunk(float *uv_area, struct drawbox_chunk const *chunk, unsigned short const *index,
	short const *pool)
{
	float *world_area = uv_area + level.material_count;
	unsigned short *seen = (unsigned short *)(world_area + level.material_count);
	struct drawbox_material const *material = &level.materials[chunk->material];
	unsigned int t;

	for (t = 0; t + 2 < chunk->index_count && seen[chunk->material] < 512; t += 3, seen[chunk->material]++)
	{
		short const *a = pool + 5 * index[t], *b = pool + 5 * index[t + 1], *d = pool + 5 * index[t + 2];
		float e1[3], e2[3], n[3];
		float du1 = (float)(b[0] - a[0]), dv1 = (float)(b[1] - a[1]), du2 = (float)(d[0] - a[0]), dv2 = (float)(d[1] - a[1]);
		int axis;

		for (axis = 0; axis < 3; axis++)
		{
			e1[axis] = (float)(b[2 + axis] - a[2 + axis]) * material->step;
			e2[axis] = (float)(d[2 + axis] - a[2 + axis]) * material->step;
		}
		n[0] = e1[1] * e2[2] - e1[2] * e2[1];
		n[1] = e1[2] * e2[0] - e1[0] * e2[2];
		n[2] = e1[0] * e2[1] - e1[1] * e2[0];
		world_area[chunk->material] += sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
		uv_area[chunk->material] += fabsf(du1 * dv2 - du2 * dv1);
	}
}

/* the sums to each material's uv_per_unit, and their room freed */
static void uv_density_end(float *uv_area)
{
	float *world_area;
	long k;

	if (!uv_area)
		return;
	world_area = uv_area + level.material_count;
	for (k = 0; k < level.material_count; k++)
	{
		struct drawbox_material *material = &level.materials[k];
		float su = material->uv_scale[0] * (1.0f / 32768.0f), sv = material->uv_scale[1] * (1.0f / 32768.0f);

		/* the uv area in 16-bit words, to texture coordinates by uv_scale's two */
		material->uv_per_unit = world_area[k] > 0.0f ? sqrtf(uv_area[k] * fabsf(su * sv) / world_area[k]) : 0.0f;
	}
	DRAWBOX_FREE(uv_area);
}

static void materials_uv_density(int filled)
{
	float *uv_area = uv_density_begin(filled);
	long c;

	if (!uv_area)
		return;
	for (c = 0; c < level.chunk_count; c++)
	{
		struct drawbox_chunk const *chunk = &level.chunks[c];
		struct drawbox_material const *material;

		/* chunk_boxes' guards: a chunk's material in range, and pooled */
		if (chunk->material >= level.material_count || chunk->index_count < 3)
			continue;
		material = &level.materials[chunk->material];
		if (material->base_at == DRAWBOX_NONE)
			continue;
		uv_density_chunk(uv_area, chunk, bake_indices(chunk), (short const *)(level.block + material->base_at));
	}
	uv_density_end(uv_area);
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
/* d1-pass round 3 (2), the foreman's cut in the pass: whether a chunk's box
 * needs the old level draw's near, guard-band or far cut this window (psp_ge.c
 * build 66's box test, psp_ge_box_crosses), its box from the lattice to world
 * positions as the encode put them (origin 0) */
static int chunk_crosses(struct drawbox_chunk const *chunk, struct drawbox_material const *material)
{
	short const *box = level.boxes + DRAWBOX_BOX_SHORTS * (chunk - level.chunks);
	float low[3], high[3];
	int axis;

	if (box[0] > box[3])
		return 0;
	for (axis = 0; axis < 3; axis++)
	{
		low[axis] = material->compact_origin[axis] + (float)box[axis] * material->step;
		high[axis] = material->compact_origin[axis] + (float)box[3 + axis] * material->step;
	}
	return psp_ge_box_crosses(low, high);
}

/* round 3 (2b): a crossing chunk's scratch list for this window, CALLed in
 * place of its baked one. The cut (psp_ge_level_chunk_cut) and the list are
 * both made where the pass runs, in the frame's display list memory: nothing
 * of this unit is written (the pass may be the ME's replay), nothing outlives
 * the frame, and two windows each get their own. The baked words are copied,
 * read through the uncached view (the main CPU wrote the lightmap switch; the
 * reader may be the ME), with each pass's index address and PRIMs replaced by
 * the kept triangles', then the pieces drawn (float vertices, no indices)
 * through the same matrix and texture state, and VTYPE put back. The
 * lightmap switch's JUMP (off) still lands on the baked list's tail, which
 * RETs to the pass as the copy's would. Its address, or the baked list's when
 * the list has no room */
/* d1-detail (b): the cut scratch_list made last, for the detail passes after the
 * chunk's list (kept NULL: the chunk went whole, the baked list) */
static struct { unsigned short *kept; unsigned int kept_count, corner_count; void *corners[2]; } scratch_cut;

static unsigned int scratch_list(struct drawbox_chunk const *chunk, struct drawbox_material const *material)
{
	/* s1-block (2): off a span, its list, vertices and indices; the kept
	 * indices are 16-bit, so the copy's 8-bit VTYPE word goes back */
	struct chunk_source from = chunk_source(chunk, material);
	unsigned int baked = from.from_span ? S1DRAW_ADDRESS(level.span_list[chunk - level.chunks]) :
		(unsigned int)(level.block + chunk->list_at);
	unsigned int const *src = (unsigned int const *)(baked | 0x40000000u);
	unsigned short *kept;
	unsigned int kept_count, corner_count, i, pass = 0, room;
	void *corners[2];
	unsigned int *list, *w;

	scratch_cut.kept = NULL;
	if (!psp_ge_level_chunk_cut(from.indices, chunk->index_count, from.base, from.lightmap,
			material->compact_origin, material->step, &kept, &kept_count, corners, &corner_count, from.narrow))
		return baked;
	/* each pass: BASE and IADDR, PRIMs no more than the baked ones (kept is a
	 * subset), and the pieces' VTYPE, BASE and VADDR, PRIMs, VTYPE */
	room = chunk->list_words + 2 * (4 + prim_words(corner_count));
	list = (unsigned int *)psp_ge_list_take((int)(room * 4));
	if (!list)
		return baked;
	scratch_cut.kept = kept;
	scratch_cut.kept_count = kept_count;
	scratch_cut.corner_count = corner_count;
	scratch_cut.corners[0] = corners[0];
	scratch_cut.corners[1] = corners[1];
	w = list;
	for (i = 0; i < chunk->list_words; i++)
	{
		unsigned int word = src[i], op = word >> 24;

		if (op == GE_BASE && i + 1 < chunk->list_words && (src[i + 1] >> 24) == GE_IADDR)
		{
			w = emit_address(w, GE_IADDR, kept);
			i++;
			continue;
		}
		if (op == GE_PRIM)
		{
			while (i + 1 < chunk->list_words && (src[i + 1] >> 24) == GE_PRIM)
				i++;
			w = emit_prims(w, kept_count);
			if (corner_count > 0 && pass < 2 && corners[pass])
			{
				*w++ = GE_CMD(GE_VTYPE, GE_FLOAT_VTYPE);
				w = emit_address(w, GE_VADDR, corners[pass]);
				w = emit_prims(w, corner_count);
				*w++ = GE_CMD(GE_VTYPE, GE_COMPACT_VTYPE);
			}
			pass++;
			continue;
		}
		*w++ = from.narrow && word == GE_CMD(GE_VTYPE, GE_NARROW_VTYPE) ? GE_CMD(GE_VTYPE, GE_COMPACT_VTYPE) : word;
	}
	return (unsigned int)list;
}

/* d1-glow: the game's time for the glows' periodic functions, set by
 * structure_render.c before the pass (psp_fixups.py, FIXES_DRAWBOX) */
static float glow_time;

void drawbox_level_glow_time(float seconds)
{
	glow_time = seconds;
}

/* d1-glow: a material's two glow colours this window, psp_fixups.py's lightmap
 * draw word for word (each between its off colour at +424 and on colour at
 * +412 by the function at +436 of (time + phase at +444) / period at +440, the
 * secondary's 60 bytes on), written back for the pass */
static void glow_refresh(struct drawbox_material *material)
{
	char const *definition = material->glow_shader;
	float colours[2][3] = { { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f } };
	int which, channel;

	for (which = 0; which < 2; which++)
	{
		float const *on = (float const *)(definition + 412 + 60 * which), *off = on + 3;
		float period = *(float const *)(definition + 440 + 60 * which);
		float value;

		if (period == 0.0f)
			continue;
		value = periodic_function_evaluate(*(short const *)(definition + 436 + 60 * which),
			(glow_time + *(float const *)(definition + 444 + 60 * which)) / period);
		for (channel = 0; channel < 3; channel++)
			colours[which][channel] = off[channel] + (on[channel] - off[channel]) * value;
	}
	psp_ge_level_glow_colors(definition, colours[0], colours[1], material->glow_color);
	sceKernelDcacheWritebackRange(material->glow_color, sizeof(material->glow_color));
}

/* s1bd-parting (probe, never for play; keep seedwho): what the pass is about
 * to draw, as sums that match between two runs when the draws do (no heap
 * address goes into one). A line for a bake's frames 1-3, then every 10th to
 * 300 */
static unsigned int s1bdp_since; /* frames since the last bake */

struct s1bdp_tex
{
	unsigned int n, unbound, off, zero, slot, tex;
};

static unsigned int s1bdp_sum(unsigned int h, void const *at, unsigned int bytes)
{
	unsigned char const *p = (unsigned char const *)at;
	unsigned int i;

	for (i = 0; i < bytes; i++)
		h = (h ^ p[i]) * 16777619u;
	return h;
}

static unsigned int s1bdp_word(unsigned int h, unsigned int word)
{
	return s1bdp_sum(h, &word, 4);
}

/* a bound slot's words but its texture and palette addresses, and the first
 * 128 bytes where its texture sits */
static void s1bdp_slot(struct s1bdp_tex *t, unsigned int slot_offset)
{
	unsigned int const *keys, *w;
	unsigned char const *texels;
	unsigned int i, any = 0;
	long k;

	t->n++;
	if (slot_offset == DRAWBOX_NONE)
	{
		t->unbound++;
		return;
	}
	k = (long)((slot_offset - (unsigned int)((char *)level.slots - level.records)) / (DRAWBOX_SLOT_WORDS * 4));
	keys = level.slot_keys + DRAWBOX_SLOT_KEY_WORDS * k;
	w = level.slots + DRAWBOX_SLOT_WORDS * k;
	if (!keys[2])
	{
		t->unbound++;
		return;
	}
	for (i = 0; i < DRAWBOX_SLOT_WORDS; i++)
	{
		unsigned int op = w[i] >> 24;

		if ((op >= 0xa0 && op <= 0xaf) || op == 0xb0 || op == 0xb1)
			continue;
		t->slot = s1bdp_word(t->slot, w[i]);
		if (w[i] == GE_CMD(GE_RET, 0))
			break;
	}
	texels = (unsigned char const *)keys[2];
	for (i = 0; i < 128; i++)
		any |= texels[i];
	t->zero += !any;
	t->tex = s1bdp_sum(t->tex, texels, 128);
}

static void s1bdp_frame(short const *clusters, long cluster_count)
{
	static int on = -1;
	struct s1bdp_tex base, light;
	unsigned int calls = 0, cut = 0, nospan = 0, call_bad = 0;
	unsigned int records = 2166136261u, matrices = 2166136261u, lists = 2166136261u, vertices = 2166136261u;
	long i;

	if (on < 0)
		on = psp_keep("seedwho") ? 1 : 0;
	/* (not span_parts: a side without s1block has none, and it must print) */
	if (!on || !level.span_list)
		return;
	s1bdp_since++;
	if (s1bdp_since > 300 || (s1bdp_since > 3 && s1bdp_since % 10 != 0))
		return;
	memset(&base, 0, sizeof(base));
	memset(&light, 0, sizeof(light));
	for (i = 0; i < cluster_count; i++)
	{
		struct drawbox_chunk const *chunk, *end;

		if (clusters[i] < 0 || clusters[i] >= level.cluster_count)
			continue;
		chunk = level.chunks + level.clusters[clusters[i]].first_chunk;
		end = chunk + level.clusters[clusters[i]].chunk_count;
		for (; chunk < end; chunk++)
		{
			struct drawbox_material const *material = &level.materials[chunk->material];
			unsigned int n = (unsigned int)(chunk - level.chunks);
			unsigned int const *list;
			unsigned int j;

			if (chunk->pass != DRAWBOX_PASS_OPAQUE || chunk->list_at == DRAWBOX_NONE || chunk->list_words == 0 ||
				!material->drawn)
				continue;
			calls++;
			records = s1bdp_word(records, chunk->material | ((unsigned int)chunk->alpha_tested << 16));
			records = s1bdp_word(records, chunk->base_key);
			records = s1bdp_word(records, chunk->lightmap_key);
			records = s1bdp_word(records, chunk->color);
			records = s1bdp_word(records, chunk->list_words | ((unsigned int)chunk->lightmap_switch << 16));
			records = s1bdp_word(records, chunk->index_count);
			if (level.boxes)
				records = s1bdp_sum(records, level.boxes + DRAWBOX_BOX_SHORTS * n, DRAWBOX_BOX_SHORTS * sizeof(short));
			matrices = s1bdp_sum(matrices, level.matrices + DRAWBOX_MATRIX_WORDS * chunk->material,
				DRAWBOX_MATRIX_WORDS * 4);
			s1bdp_slot(&base, material->base_slot_at);
			if (!level.span_list[n])
			{
				nospan++;
				continue;
			}
			if (!pass_nocut && level.boxes && chunk_crosses(chunk, material))
				cut++;
			list = (unsigned int const *)S1DRAW_ADDRESS(level.span_list[n]);
			if (material->lightmap_at != DRAWBOX_NONE)
			{
				s1bdp_slot(&light, material->lightmap_slot_at);
				if (chunk->lightmap_switch && list[chunk->lightmap_switch + 1] != GE_CMD(GE_NOP, 0))
					light.off++;
			}
			/* the span's list: an address as its distance from the list, a
			 * CALL as which of this load's slots it reaches (0: none) */
			for (j = 0; j < chunk->list_words; j++)
			{
				unsigned int word = list[j];

				if ((word >> 24) == GE_BASE && j + 1 < chunk->list_words)
				{
					unsigned int op = list[j + 1] >> 24;

					if (op == GE_IADDR || op == GE_VADDR || op == GE_JUMP || op == GE_CALL)
					{
						unsigned int to = ((word & 0x0f0000u) << 8) | (list[j + 1] & 0xffffffu);
						unsigned int value = to - ((unsigned int)list & 0x0fffffffu);

						if (op == GE_CALL)
						{
							unsigned int r = (unsigned int)level.records;

							value = to == ((r + material->matrix_at) & 0x0fffffffu) ? 1 :
								to == ((r + material->base_slot_at) & 0x0fffffffu) ? 2 :
								to == ((r + material->lightmap_slot_at) & 0x0fffffffu) ? 3 :
								to == ((unsigned int)level.fog_slot & 0x0fffffffu) ? 4 : 0;
							call_bad += !value;
						}
						else if (op == GE_VADDR) /* its first six vertices */
							vertices = s1bdp_sum(vertices, (void const *)to, 60);
						lists = s1bdp_word(lists, (op << 24) | (value & 0xffffffu));
						j++;
						continue;
					}
				}
				lists = s1bdp_word(lists, word);
			}
		}
	}
	platform_log("s1bdp: bsp %d at %u calls %u cut %u nospan %u rec %08x mat %08x list %08x vtx %08x badcall %u",
		(int)level.bsp_index, s1bdp_since, calls, cut, nospan, records, matrices, lists, vertices, call_bad);
	platform_log("s1bdp: bsp %d at %u base %u unbound %u zero %u slot %08x tex %08x light %u unbound %u off %u "
		"zero %u slot %08x tex %08x", (int)level.bsp_index, s1bdp_since, base.n, base.unbound, base.zero, base.slot,
		base.tex, light.n, light.unbound, light.off, light.zero, light.slot, light.tex);
}

void drawbox_level_pass_prepare(short const *clusters, long cluster_count)
{
	long i;
	unsigned long crossing = 0;
	unsigned long held_clusters = 0, held_bytes = 0;

	if (!level.chunks || !clusters)
		return;
	prepares++;
	if (groundcount.block)
		groundcount_frame();
	pass_counts.frames++;
	detail_on = psp_ge_detail_frame(&detail_frame);
	/* the pass may be the ME's replay: it reads these two through the uncached view */
	sceKernelDcacheWritebackRange(&detail_frame, sizeof(detail_frame));
	sceKernelDcacheWritebackRange(&detail_on, sizeof(detail_on));
	base_level.pixels = psp_ge_base_level(&base_level.mode, &base_level.bias);
	base_level.on = !pass_noslope;
	base_level.dither_det = !pass_dither_det && psp_ge_layer_dither_off();
	base_level.dither_sub = !pass_dither_sub && psp_ge_layer_dither_off();
	sceKernelDcacheWritebackRange(&base_level, sizeof(base_level));
	/* s1-step (4): the camera's step, as stepunion sees it below, taken before
	 * the clusters so this frame's span_list is the one the pass and the
	 * counts read */
	if (s1step.on)
		s1step_frame();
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
		if (heldset_on)
		{
			held_clusters++;
			held_bytes += heldset_kb[clusters[i]];
		}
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
			if (detail_on)
			{
				detail_slot_refresh(material->detail_slot_at[0]);
				detail_slot_refresh(material->detail_slot_at[1]);
			}
			if (material->glow_shader)
				glow_refresh(&level.materials[chunk->material]);
			/* round 3 (2a): counted here; the pass cuts it (2b, scratch_list),
			 * testing again where it runs */
			if (level.boxes && chunk_crosses(chunk, material))
				crossing++;
			/* s1-draw: counted here, on the main CPU (the pass may be the ME's
			 * replay), by the pass's own test; the pass tests again where it runs */
			if (level.span_list)
			{
				unsigned int span = level.span_list[chunk - level.chunks];

				s1draw_counts.chunks++;
				if (!span)
				{
					/* s1-step (5): late, drawn from the block */
					s1step.late += s1step.on;
					continue;
				}
				if (level.span_parts && !chunk_source(chunk, material).from_span)
					s1draw_counts.block_reads++;
				if (!pass_nocut && level.boxes && chunk_crosses(chunk, material))
					s1draw_counts.cut++;
				else
				{
					s1draw_counts.spans++;
					s1draw_counts.narrow += span & S1DRAW_NARROW;
					s1draw_counts.lit += material->lightmap_at != DRAWBOX_NONE;
				}
			}
		}
	}
	s1bdp_frame(clusters, cluster_count);
	pass_counts.crossing += crossing;
	if (crossing > pass_counts.crossing_most)
		pass_counts.crossing_most = crossing;
	if (level.span_list && pass_counts.frames % 300 == 0)
		platform_log("s1draw: frames %lu chunks from spans %lu of %lu, 8-bit %lu, lit %lu, cut on block %lu, "
			"spans kept KB %u B %u, no memory %u", pass_counts.frames, s1draw_counts.spans, s1draw_counts.chunks,
			s1draw_counts.narrow, s1draw_counts.lit, s1draw_counts.cut, s1draw_counts.kept / 1024, s1draw_counts.kept,
			s1draw_counts.no_memory);
	if (level.span_parts && pass_counts.frames % 300 == 0)
		platform_log("s1block: frames %lu chunks off a span read on the block %lu", pass_counts.frames,
			s1draw_counts.block_reads);
	if (s1step.on && pass_counts.frames % 300 == 0)
		s1step_line();
	if (heldset_on)
	{
		if (held_clusters > heldset_most.clusters)
			heldset_most.clusters = held_clusters;
		if (held_bytes / 1024 > heldset_most.kb)
		{
			heldset_most.kb = held_bytes / 1024;
			platform_log("heldset: bsp %d frame %lu: clusters %lu, %lu KB (most clusters %lu)", (int)level.bsp_index,
				pass_counts.frames, held_clusters, heldset_most.kb, heldset_most.clusters);
		}
		/* d1-stepunion (E): the camera's step from cluster A to B, and what a
		 * block holding both PVSs would hold */
		{
			long camera = psp_stepunion_cluster();

			if (camera >= 0 && camera < level.cluster_count && camera != stepunion_camera)
			{
				if (stepunion_camera >= 0)
				{
					unsigned int records;
					unsigned int bytes = stepunion_bytes(stepunion_camera, camera, &records);

					platform_log("stepunion: bsp %d frame %lu: %ld->%ld after %lu frames, union %u KB F2", (int)level.bsp_index,
						pass_counts.frames, stepunion_camera, camera, pass_counts.frames - stepunion_since, bytes / 1024);
				}
				stepunion_camera = camera;
				stepunion_since = pass_counts.frames;
			}
		}
	}
}

/* d1-detail (b): whether a chunk's box reaches within the detail fade's far end
 * of the eye (psp_ge_box_detail_near), its box as chunk_crosses makes it; a
 * chunk without a box (the walk didn't fill them) counts as near, an empty box
 * as not */
static int chunk_detail_near(struct drawbox_chunk const *chunk, struct drawbox_material const *material, float far_d)
{
	short const *box;
	float low[3], high[3];
	int axis;

	if (!level.boxes)
		return 1;
	box = level.boxes + DRAWBOX_BOX_SHORTS * (chunk - level.chunks);
	if (box[0] > box[3])
		return 0;
	for (axis = 0; axis < 3; axis++)
	{
		low[axis] = material->compact_origin[axis] + (float)box[axis] * material->step;
		high[axis] = material->compact_origin[axis] + (float)box[3 + axis] * material->step;
	}
	return psp_ge_box_detail_near(low, high, far_d);
}

/* d1-detail (b): an address word with its BASE, sent into the list now (the
 * pass's own words go by sceGuSendCommandi) */
static void send_address(unsigned int op, void const *at)
{
	unsigned int address = (unsigned int)at;

	sceGuSendCommandi(GE_BASE, (int)((address >> 8) & 0xf0000u));
	sceGuSendCommandi((int)op, (int)(address & 0xffffffu));
}

static void send_prims(unsigned int count)
{
	while (count > 0)
	{
		unsigned int n = count > GE_PRIM_MOST ? GE_PRIM_MOST : count;

		sceGuSendCommandi(GE_PRIM, (int)((GE_TRIANGLES << 16) | n));
		count -= n;
	}
}

/* d1-detail (b): a chunk's detail passes (psp_ge.c's passes 3 and 4), sent
 * right after its list's CALL (and its scratch list's cut, scratch_cut): for
 * each of its material's two maps that is bound (the record's word 3, read
 * uncached: the slot is the main CPU's), the slot CALLed (its state: texture,
 * replace, repeat, depth EQUAL, mask, the fog faded to the map's grey, 2 x src x
 * dst, the level mode), the tiling over the material's uv scale (the slot's
 * words are the tiling alone), the slope by this material's uv density, then the
 * same triangles through the base pool as the list's first pass drew them: the
 * kept indices and the cut's pieces for a crossing chunk, else the baked run.
 * After the last map the state the list left (and the old path's end of pass 4)
 * put back: blend off, depth GEQUAL and unmasked, scale 1, texture off, the
 * level mode of the frame, the fog's two distances and its colour slot. The
 * list left VTYPE compact, CULL 0 and ALPHA_TEST 0, which these keep. Returns
 * the maps drawn */
static int detail_chunk(struct drawbox_chunk const *chunk, struct drawbox_material const *material,
	struct psp_ge_detail_frame_state const *frame, unsigned int const *fog_restore, int dither_off)
{
	int which, drawn = 0;

	for (which = 0; which < 2; which++)
	{
		unsigned int slot = material->detail_slot_at[which];
		unsigned int const *r;
		float scale_u, scale_v, slope = 0.0f;
		unsigned int size;

		if (slot == DRAWBOX_NONE)
			continue;
		r = (unsigned int const *)((unsigned int)(level.detail_keys + DRAWBOX_DETAIL_KEY_WORDS *
			((slot - (unsigned int)((char *)level.detail_slots - level.records)) / (DRAWBOX_DETAIL_SLOT_WORDS * 4))) | 0x40000000u);
		if (!r[3])
			continue;
		memcpy(&scale_u, &r[1], 4);
		memcpy(&scale_v, &r[2], 4);
		size = r[5];
		send_address(GE_CALL, level.records + slot);
		/* the chunk's base offset is left over (the list's, or its lightmap
		 * pass jumped) */
		sceGuSendCommandi(GE_TEX_OFFSET_U, 0);
		sceGuSendCommandi(GE_TEX_OFFSET_V, 0);
		if (dither_off)
			sceGuSendCommandi(GE_DITHER, 0);
		sceGuSendCommandi(GE_TEX_SCALE_U, (int)(ge_float(material->uv_scale[0] * scale_u) & 0xffffffu));
		sceGuSendCommandi(GE_TEX_SCALE_V, (int)(ge_float(material->uv_scale[1] * scale_v) & 0xffffffu));
		if (frame->pixels_per_unit > 0.0f)
			slope = psp_ge_detail_slope(material->uv_per_unit, (int)(size >> 16), (int)(size & 0xffffu),
				sqrtf(fabsf(scale_u * scale_v)), frame->pixels_per_unit);
		if (slope > 0.0f)
			sceGuSendCommandi(GE_TEX_SLOPE, (int)(ge_float(slope) & 0xffffffu));
		else if (frame->mode != frame->base_mode)
			sceGuSendCommandi(GE_TEX_LEVEL, (int)(level_mode_word(frame->base_mode, frame->bias) & 0xffffffu)); /* the old path's no-slope form: the frame's own mode */
		if (scratch_cut.kept)
		{
			send_address(GE_IADDR, scratch_cut.kept);
			send_address(GE_VADDR, chunk_source(chunk, material).base);
			send_prims(scratch_cut.kept_count);
			if (scratch_cut.corner_count > 0 && scratch_cut.corners[0])
			{
				sceGuSendCommandi(GE_VTYPE, (int)GE_FLOAT_VTYPE);
				send_address(GE_VADDR, scratch_cut.corners[0]);
				send_prims(scratch_cut.corner_count);
				sceGuSendCommandi(GE_VTYPE, (int)GE_COMPACT_VTYPE);
			}
		}
		else
		{
			struct chunk_source from = chunk_source(chunk, material);

			/* s1-block (2): a span's 8-bit indices, the VTYPE compact again after */
			if (from.narrow)
				sceGuSendCommandi(GE_VTYPE, (int)GE_NARROW_VTYPE);
			send_address(GE_IADDR, from.indices);
			send_address(GE_VADDR, from.base);
			send_prims(chunk->index_count);
			if (from.narrow)
				sceGuSendCommandi(GE_VTYPE, (int)GE_COMPACT_VTYPE);
		}
		drawn++;
	}
	if (drawn)
	{
		unsigned int const *words = fog_restore;

		sceGuSendCommandi(GE_BLEND, 0);
		sceGuSendCommandi(GE_DEPTH_MASK, 0);
		sceGuSendCommandi(GE_DEPTH_FUNC, GE_GEQUAL);
		sceGuSendCommandi(GE_TEX_SCALE_U, (int)(ge_float(1.0f) & 0xffffffu));
		sceGuSendCommandi(GE_TEX_SCALE_V, (int)(ge_float(1.0f) & 0xffffffu));
		sceGuSendCommandi(GE_TEXTURE, 0);
		sceGuSendCommandi(GE_TEX_OFFSET_U, 0);
		sceGuSendCommandi(GE_TEX_OFFSET_V, 0);
		if (dither_off)
			sceGuSendCommandi(GE_DITHER, 1);
		sceGuSendCommandi(GE_TEX_LEVEL, (int)(level_mode_word(frame->base_mode, frame->base_bias) & 0xffffffu));
		sceGuSendCommandi(GE_FOG1, (int)(words[0] & 0xffffffu));
		sceGuSendCommandi(GE_FOG2, (int)(words[1] & 0xffffffu));
		send_address(GE_CALL, level.fog_slot);
	}
	return drawn;
}

/* d1-wide cause 2: a chunk's planar fog below the plane (psp_ge.c), after its
 * list and detail passes, its box as chunk_detail_near makes it */
static void submerged_chunk(struct drawbox_chunk const *chunk, struct drawbox_material const *material, int dither_off)
{
	float low[3], high[3];
	int axis;

	if (level.boxes)
	{
		short const *box = level.boxes + DRAWBOX_BOX_SHORTS * (chunk - level.chunks);

		if (box[0] > box[3])
			return;
		for (axis = 0; axis < 3; axis++)
		{
			low[axis] = material->compact_origin[axis] + (float)box[axis] * material->step;
			high[axis] = material->compact_origin[axis] + (float)box[3 + axis] * material->step;
		}
	}
	struct chunk_source from = chunk_source(chunk, material);

	psp_ge_level_chunk_submerged(from.indices, chunk->index_count,
		from.base, material->compact_origin, material->step, level.boxes ? low : NULL,
		level.boxes ? high : NULL, scratch_cut.kept, scratch_cut.kept ? scratch_cut.kept_count : 0,
		scratch_cut.kept ? scratch_cut.corners[0] : NULL, scratch_cut.kept ? scratch_cut.corner_count : 0, dither_off,
		from.narrow);
}

void drawbox_level_pass(short const *clusters, long cluster_count)
{
	long i;
	unsigned long calls = 0;
	struct psp_ge_detail_frame_state const *frame =
		(struct psp_ge_detail_frame_state const *)((unsigned int)&detail_frame | 0x40000000u);
	int detail = *(int const *)((unsigned int)&detail_on | 0x40000000u);
	__typeof__(base_level) const *base = (__typeof__(base_level) const *)((unsigned int)&base_level | 0x40000000u);
	unsigned int fog_restore[2];
	float fog_n, fog_f;

	if (!level.chunks)
		return;
	fog_slot_refresh();
	psp_ge_fog_dist_now(&fog_n, &fog_f);
	fog_words(fog_restore, fog_n, fog_f);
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
			unsigned int at, narrow;
			float slope;

			if (chunk->pass != DRAWBOX_PASS_OPAQUE || chunk->list_at == DRAWBOX_NONE || chunk->list_words == 0)
				continue;
			material = &level.materials[chunk->material];
			/* step 4b: a material the old lightmap draw still draws (one of its
			 * chunks unlisted) is left to it whole, never drawn twice */
			if (!material->drawn)
				continue;
			/* s1f-blockdel: no block, so a chunk with no span parts held is
			 * not drawn (s1form_settle waits for the camera's clusters; late
			 * counts one that still isn't here) */
			if (!level.block && !chunk_source(chunk, material).from_span)
				continue;
			/* fault 2: pspgum sends a matrix only at a draw (sceGumDrawArray's
			 * sceGumUpdateMatrix), and the CALLs are no gum draw: the view and
			 * projection the frame's camera set (psp_ge.c:6754, 6835) are still
			 * held back here when nothing drew since, and the GE draws the lists
			 * through the last ones sent. Sent once, before the first CALL */
			if (calls == 0)
				sceGumUpdateMatrix();
			at = (unsigned int)(level.block + chunk->list_at);
			/* round 3 (2b): a chunk whose box needs the near, guard-band or far
			 * cut this window draws its scratch list (scratch_list) */
			scratch_cut.kept = NULL;
			narrow = 0;
			if (!pass_nocut && level.boxes && chunk_crosses(chunk, material))
			{
				at = scratch_list(chunk, material);
				/* no room for the cut: the whole list, 8-bit if off a span */
				if (!scratch_cut.kept)
					narrow = chunk_source(chunk, material).narrow;
			}
			else if (level.span_list && level.span_list[chunk - level.chunks])
			{
				/* s1-draw (3): an uncut chunk draws its list in its cluster's
				 * span (its own vertices and indices); a cut one, and detail,
				 * glow and submerged, read the block unless "s1block" */
				at = S1DRAW_ADDRESS(level.span_list[chunk - level.chunks]);
				narrow = level.span_list[chunk - level.chunks] & S1DRAW_NARROW;
			}
			slope = 0.0f;
			if (base->on)
			{
				slope = psp_ge_detail_slope(material->uv_per_unit, (int)(material->base_size >> 16),
					(int)(material->base_size & 0xffffu), 1.0f, base->pixels);
				if (slope > 0.0f)
					sceGuSendCommandi(GE_TEX_SLOPE, (int)(ge_float(slope) & 0xffffffu));
				sceGuSendCommandi(GE_TEX_LEVEL,
					(int)(level_mode_word(slope > 0.0f ? GE_LEVEL_SLOPE : base->mode, base->bias) & 0xffffffu));
			}
			sceGuSendCommandi(GE_BASE, (int)((at >> 8) & 0xf0000u));
			sceGuSendCommandi(GE_CALL, (int)(at & 0xffffffu));
			calls++;
			/* s1-draw (3): an 8-bit list leaves VTYPE at 8-bit indices; detail,
			 * glow and submerged take the list to have left it compact
			 * (detail_chunk's note; off a span it sets 8-bit itself) */
			if (narrow)
				sceGuSendCommandi(GE_VTYPE, (int)GE_COMPACT_VTYPE);
			/* d1-detail (b): the detail passes, for a chunk with a bound map and a
			 * box the fade's far end reaches (the old draw's near buckets) */
			if (detail && (material->detail_slot_at[0] != DRAWBOX_NONE || material->detail_slot_at[1] != DRAWBOX_NONE))
			{
				if (chunk_detail_near(chunk, material, frame->far_d))
				{
					int layer = psp_ge_layer_kind(LT_DETAIL);
					int drawn = detail_chunk(chunk, material, frame, fog_restore, base->dither_det);

					psp_ge_layer_count(LTC_DETAIL, (unsigned long)drawn);
					psp_ge_layer_count(LTC_DETAIL_CHUNKS, drawn > 0);
					psp_ge_layer_kind(layer);
					pass_counts.detail_chunks += drawn > 0;
					pass_counts.detail_draws += (unsigned long)drawn;
				}
				else
					pass_counts.detail_far++;
			}
			/* d1-glow: after the detail passes, as the old draw */
			if (material->glow_shader)
			{
				unsigned int const *colors = (unsigned int const *)((unsigned int)material->glow_color | 0x40000000u);

				if (colors[0] || colors[1])
				{
					/* as level_glow_pass: the base's coordinates (uv_shift: an
					 * offset of whole repeats from 8 sampled indices, 0 under
					 * d1nouvoff) and its level of detail (the base slope);
					 * detail left the frame's mode */
					float uv_offset[2];
					struct chunk_source from = chunk_source(chunk, material);

					glow_uv_offset(chunk, material, uv_offset);
					if (slope > 0.0f)
					{
						sceGuSendCommandi(GE_TEX_SLOPE, (int)(ge_float(slope) & 0xffffffu));
						sceGuSendCommandi(GE_TEX_LEVEL, (int)(level_mode_word(GE_LEVEL_SLOPE, base->bias) & 0xffffffu));
					}
					psp_ge_level_chunk_glow(material->glow_shader, colors, material->uv_scale, uv_offset,
						from.base, from.indices,
						chunk->index_count, scratch_cut.kept, scratch_cut.kept ? scratch_cut.kept_count : 0,
						scratch_cut.kept ? scratch_cut.corners[0] : NULL, scratch_cut.kept ? scratch_cut.corner_count : 0,
						from.narrow);
					if (slope > 0.0f)
						sceGuSendCommandi(GE_TEX_LEVEL, (int)(level_mode_word(base->mode, base->bias) & 0xffffffu));
				}
			}
			submerged_chunk(chunk, material, base->dither_sub);
		}
	}
	psp_ge_layer_count(LTC_BASE, calls);
	if (calls)
	{
		/* the lists' base offset and level mode back to the frame's */
		sceGuSendCommandi(GE_TEX_OFFSET_U, 0);
		sceGuSendCommandi(GE_TEX_OFFSET_V, 0);
		if (base->on)
			sceGuSendCommandi(GE_TEX_LEVEL, (int)(level_mode_word(base->mode, base->bias) & 0xffffffu));
		pass_switches_restore();
		pass_model_restore();
	}
}

/* the pass's counts since the map began (frames, clusters drawn, list CALLs,
 * clusters skipped, slots rewritten bound, slot asks that found the texture
 * not resident, lightmap switches flipped), for a log line */
void drawbox_level_pass_counts(unsigned long counts[13])
{
	counts[9] = pass_counts.detail_binds;
	counts[10] = pass_counts.detail_chunks;
	counts[11] = pass_counts.detail_draws;
	counts[12] = pass_counts.detail_far;
	counts[7] = pass_counts.crossing;
	counts[8] = pass_counts.crossing_most;
	counts[0] = pass_counts.frames;
	counts[1] = pass_counts.clusters;
	counts[2] = pass_counts.calls;
	counts[3] = pass_counts.skipped;
	counts[4] = pass_counts.binds;
	counts[5] = pass_counts.unbound;
	counts[6] = pass_counts.switches;
}

/* d1-delete: 1 when an address (uncached bit cleared) lies in LEVEL's block or
 * its records, for gereads' GR_LEVEL in the old copies' arena's place
 * (drawbox_d1.list's gr_place row) */
int drawbox_level_holds(unsigned int address)
{
	unsigned int start = (unsigned int)level.block & ~0x40000000u;
	unsigned int records = (unsigned int)level.records & ~0x40000000u;

	/* (s1f-blockdel: with no block, the records alone) */
	return (level.block && address >= start && address < start + level.bytes) ||
		(address >= records && address < records + level.records_bytes);
}

/* d1-pass step 4b: 1 when the level pass draws the material whose vertex
 * buffer this is (&material->vertices, as structure_render_pass hands the
 * lightmap draw), so the old draw skips it. The materials come in lightmap
 * order, so the last run found is looked at first */
int drawbox_level_drawn(void const *vertex_buffer)
{
	char const *m = (char const *)vertex_buffer - offsetof(struct structure_material, vertices);
	long r, k;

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

/* d1-groundcount: the block (see groundcount, above), sized by every
 * material's own vertices, before the pool loop; materials is their count */
static void groundcount_begin(struct structure_bsp *bsp, long materials)
{
	long lightmap_index, material_index, k, total = 0;
	struct structure_lightmap *lightmap;
	struct structure_material *material;
	long clusters = level.cluster_count;
	unsigned int bytes;
	char *at;

	FOR_EACH_MATERIAL(bsp, k, material)
		total += material->vertices.count;
	bytes = materials * 4 + clusters * (16 + 2) + total * 5;
	at = (char *)malloc(bytes);
	if (!at)
	{
		platform_log("groundcount: bsp %d: no memory for %u bytes, skipped", (int)level.bsp_index, bytes);
		return;
	}
	memset(at, 0, bytes);
	groundcount.block = at;
	groundcount.vertices = total;
	groundcount.clusters = clusters;
	groundcount.offset = (long *)at;
	at += materials * 4;
	groundcount.tally = (unsigned long *)at;
	at += clusters * 16;
	groundcount.owner = (short *)at;
	at += total * 2;
	groundcount.stamp = (unsigned short *)at;
	at += total * 2;
	groundcount.cluster_stamp = (unsigned short *)at;
	at += clusters * 2;
	groundcount.flags = (unsigned char *)at;
	memset(groundcount.owner, 0xff, total * 2);
	total = 0;
	FOR_EACH_MATERIAL(bsp, k, material)
	{
		groundcount.offset[k] = total;
		total += material->vertices.count;
	}
}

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

/* d1-pass fault 6(the foreman's read of d1pbake2-emu 48046058854: c20's ring
 * walkway and bridge pieces, b30's middle cliff, not drawn at all): the old
 * draw takes a rendered cluster's surfaces from its subclusters' lists
 * (structure_visibility_traverse_subclusters; retail clusters have no list of
 * their own), while the census's walk took them from the cluster's leaves'
 * references. A surface in a subcluster but in no leaf of that cluster was in
 * no chunk there, and its material, handed whole to the pass (step 4b), was
 * drawn by neither. The engine's cluster and subcluster records
 * (structure_visibility.c's own, 0x68 and 0x24 bytes), as far as the lists */
struct drawbox_vis_cluster
{
	char head[0x34];
	struct tag_block subclusters;
	char lens_flares[4];
	struct tag_block surface_indices;
	char mirrors[0x5C - 0x50];
	struct tag_block portal_indices; /* shorts, into the bsp's cluster_portals */
};

/* structures.c's struct structure_cluster_portal, its two clusters */
struct drawbox_vis_portal
{
	short cluster_indices[2];
	char tail[0x40 - 4];
};

struct drawbox_vis_subcluster
{
	float world_bounds[6];
	struct tag_block surface_indices;
};

typedef char drawbox_vis_cluster_size[sizeof(struct drawbox_vis_cluster) == 0x68 ? 1 : -1];
typedef char drawbox_vis_portal_size[sizeof(struct drawbox_vis_portal) == 0x40 ? 1 : -1];
typedef char drawbox_vis_subcluster_size[sizeof(struct drawbox_vis_subcluster) == 0x24 ? 1 : -1];

/* a cluster's surfaces as bits (a bit a surface): from its subclusters'
 * lists, or with from_leaves its leaves' references (the census's walk,
 * keep word "walkleaf"). A packed map's lists and references are unsigned
 * shorts, an old one's longs (the engine's PSP_SURFACE_INDEX and
 * psp_surface_reference, psp_fixups.py) */
static void cluster_bits(struct structure_bsp *bsp, long cluster, unsigned char *bits, int from_leaves)
{
	long surfaces = bsp->surfaces.count;
	int packed = psp_structure_vertex_stride == 6;

	memset(bits, 0, surfaces / 8 + 1);
	if (from_leaves)
	{
		struct structure_leaf *leaves = bsp->leaves.count > 0 ?
			TAG_BLOCK_GET_ELEMENT(&bsp->leaves, 0, struct structure_leaf) : NULL;
		void const *references = bsp->surface_references.count > 0 ? (void const *)bsp->surface_references.address : NULL;
		long leaf_index;

		if (!leaves || !references)
			return;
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
				s = packed ? (long)((unsigned short const *)references)[2 * reference] :
					((long const *)references)[2 * reference];
				if (s >= 0 && s < surfaces)
					bits[s >> 3] |= (unsigned char)(1 << (s & 7));
			}
		}
	}
	else
	{
		struct drawbox_vis_cluster const *c;
		long i, j;

		if (cluster < 0 || cluster >= bsp->clusters.count || !bsp->clusters.address)
			return;
		c = (struct drawbox_vis_cluster const *)bsp->clusters.address + cluster;
		if (c->subclusters.count <= 0 || !c->subclusters.address)
			return;
		for (i = 0; i < c->subclusters.count; i++)
		{
			struct drawbox_vis_subcluster const *sub = (struct drawbox_vis_subcluster const *)c->subclusters.address + i;

			if (sub->surface_indices.count <= 0 || !sub->surface_indices.address)
				continue;
			for (j = 0; j < sub->surface_indices.count; j++)
			{
				long s = packed ? (long)((unsigned short const *)sub->surface_indices.address)[j] :
					((long const *)sub->surface_indices.address)[j];

				if (s >= 0 && s < surfaces)
					bits[s >> 3] |= (unsigned char)(1 << (s & 7));
			}
		}
	}
}

/* bakesteps only (fault 6): the two walks' sets compared, cluster by
 * cluster: surfaces only a subcluster lists (the holes, if the leaves' walk
 * is used), only a leaf reaches, and the clusters where either differs. One
 * line a bake, under the 'counted' line known to print */
static void walk_compare(struct structure_bsp *bsp, unsigned char *bits, int from_leaves)
{
	long bytes = bsp->surfaces.count / 8 + 1, cluster, byte, b;
	long in_sub = 0, in_leaf = 0, sub_only = 0, leaf_only = 0, clusters_sub_only = 0, clusters_leaf_only = 0;
	unsigned char *other = (unsigned char *)malloc(bytes);

	if (!other)
	{
		platform_log("bakesteps: walk sets: no memory");
		return;
	}
	for (cluster = 0; cluster < bsp->clusters.count; cluster++)
	{
		long s_only = 0, l_only = 0;

		cluster_bits(bsp, cluster, bits, 0);
		cluster_bits(bsp, cluster, other, 1);
		for (byte = 0; byte < bytes; byte++)
			for (b = 0; b < 8; b++)
			{
				int s = (bits[byte] >> b) & 1, l = (other[byte] >> b) & 1;

				in_sub += s;
				in_leaf += l;
				s_only += s && !l;
				l_only += l && !s;
			}
		sub_only += s_only;
		leaf_only += l_only;
		clusters_sub_only += s_only > 0;
		clusters_leaf_only += l_only > 0;
	}
	free(other);
	platform_log("bakesteps: walk sets: %ld clusters, subclusters list %ld surfaces, leaves reach %ld; "
		"%ld only in subclusters (%ld clusters), %ld only in leaves (%ld clusters); walk from %s",
		bsp->clusters.count, in_sub, in_leaf, sub_only, clusters_sub_only, leaf_only, clusters_leaf_only,
		from_leaves ? "leaves (walkleaf)" : "subclusters");
}

/* the chunks, as FIXES_DRAWBYTES's census walks them (Sierra-III 80d30852),
 * but from the subclusters' lists (fault 6, above): per cluster, the
 * surfaces its subclusters list, each once (a bit a surface), then in
 * surface order, so by material (material_of is in first_surface_index
 * order, the surfaces' runs not overlapping: the caller checks), a chunk a
 * material reached. Counts only, or with fill the cluster table, the chunk
 * records and the index runs written into the block */
static void walk_chunks(struct structure_bsp *bsp, struct structure_material *const *material_of, long materials,
	unsigned char *bits, int fill, int from_leaves, struct drawbox_walk *walk)
{
	long cluster, surfaces = bsp->surfaces.count, bytes = surfaces / 8 + 1;
	struct structure_surface *surface_list = surfaces > 0 ?
		TAG_BLOCK_GET_ELEMENT(&bsp->surfaces, 0, struct structure_surface) : NULL;

	memset(walk, 0, sizeof(*walk));
	for (cluster = 0; cluster < bsp->clusters.count; cluster++)
	{
		long byte, k = 0, current = -1;
		struct drawbox_chunk *chunk = NULL;
		unsigned int open_count = 0; /* d1-heapA: the open chunk's indices */

		if (fill)
		{
			level.clusters[cluster].first_chunk = (unsigned int)walk->chunks;
			level.clusters[cluster].chunk_count = 0;
		}
		if (!surface_list)
			continue;
		cluster_bits(bsp, cluster, bits, from_leaves);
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
						chunk->index_at = s1noblock.indices ? s1noblock.at + (unsigned int)walk->indices * 2u :
							(unsigned int)((char *)(level.indices + walk->indices) - level.block);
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

/* d1-pass round 3 (2): each chunk's box, the low and high lattice point over
 * the vertices its run reaches in its material's pool (compact_vertex: u, v,
 * x, y, z shorts), so pass_prepare tests the chunk as the old level draw tests
 * a material (build 66's box). Empty (low above high) for a chunk whose
 * material has no pool, or every chunk when the walk didn't fill them */
static void chunk_box_empty(long k)
{
	short *box = level.boxes + DRAWBOX_BOX_SHORTS * k;

	box[0] = box[1] = box[2] = 32767;
	box[3] = box[4] = box[5] = -32768;
}

/* chunk k's box over the vertices its indices reach in pool, its material's */
static void chunk_box_grow(long k, unsigned short const *index, short const *pool)
{
	short *box = level.boxes + DRAWBOX_BOX_SHORTS * k;
	unsigned int i;
	int axis;

	for (i = 0; i < level.chunks[k].index_count; i++)
	{
		short const *q = pool + (DRAWBOX_COMPACT_BYTES / 2) * index[i] + 2;

		for (axis = 0; axis < 3; axis++)
		{
			if (q[axis] < box[axis])
				box[axis] = q[axis];
			if (q[axis] > box[3 + axis])
				box[3 + axis] = q[axis];
		}
	}
}

static void chunk_boxes(long filled)
{
	long k;

	for (k = 0; k < level.chunk_count; k++)
	{
		struct drawbox_chunk const *chunk = &level.chunks[k];

		chunk_box_empty(k);
		if (!filled || chunk->material >= level.material_count || level.materials[chunk->material].base_at == DRAWBOX_NONE)
			continue;
		chunk_box_grow(k, bake_indices(chunk), (short const *)(level.block + level.materials[chunk->material].base_at));
	}
}

/* s1f-blockdel: with no block, material k's chunks take their boxes and uv
 * sums while its pool is in the bake's one buffer */
static void s1noblock_material(long k, short const *pool, float *uv_area)
{
	long c;

	for (c = 0; c < level.chunk_count; c++)
	{
		struct drawbox_chunk const *chunk = &level.chunks[c];

		if (chunk->material != k)
			continue;
		chunk_box_grow(c, bake_indices(chunk), pool);
		if (uv_area && chunk->index_count >= 3)
			uv_density_chunk(uv_area, chunk, bake_indices(chunk), pool);
	}
}

/* the indices' buffer goes after their last read */
static void s1noblock_drop(void)
{
	if (!s1noblock.indices)
		return;
	DRAWBOX_FREE(s1noblock.indices);
	s1noblock.indices = NULL;
	level.indices = NULL;
}

/* "d1pooldump" (d1-wide cause 3, a30's streak): a pool whose lattice step
 * grew, its 16-bit words decoded against the pack's floats, which are the old
 * copy's (level_stream_get). raw: the pack's count vertices (the bake's added
 * ones left out). The uv words are decoded both ways, signed (compact_encode's
 * writing) and unsigned (how PPSSPP's decoder reads a 16-bit texcoord) */
static void pool_dump(long k, struct drawbox_material const *pool, char const *raw, unsigned int stride,
	unsigned int uv_at, long count)
{
	short const *words = (short const *)(level.block + pool->base_at);
	float low[5] = {1e30f, 1e30f, 1e30f, 1e30f, 1e30f}, high[5] = {-1e30f, -1e30f, -1e30f, -1e30f, -1e30f};
	float position_error = 0.0f, signed_error[2] = {0.0f, 0.0f}, unsigned_error[2] = {0.0f, 0.0f};
	long i, negative[2] = {0, 0}, every = count / 12 + 1;
	int axis;

	platform_log("d1pooldump: pool %ld: step x%d, origin %.4f %.4f %.4f, uv scale %.4f %.4f, %ld of %ld vertices",
		k, (int)(pool->step / DRAWBOX_COMPACT_STEP), pool->compact_origin[0], pool->compact_origin[1],
		pool->compact_origin[2], pool->uv_scale[0], pool->uv_scale[1], count, pool->count);
	for (i = 0; i < count; i++)
	{
		float const *vertex = (float const *)(raw + stride * i);
		short const *c = words + (DRAWBOX_COMPACT_BYTES / 2) * i;
		float source[5] = {vertex[uv_at], vertex[uv_at + 1], vertex[0], vertex[1], vertex[2]};

		for (axis = 0; axis < 5; axis++)
		{
			if (source[axis] < low[axis]) low[axis] = source[axis];
			if (source[axis] > high[axis]) high[axis] = source[axis];
		}
		for (axis = 0; axis < 2; axis++)
		{
			float s = fabsf((float)c[axis] * (1.0f / 32768.0f) * pool->uv_scale[axis] - source[axis]);
			float u = fabsf((float)(unsigned short)c[axis] * (1.0f / 32768.0f) * pool->uv_scale[axis] - source[axis]);

			if (source[axis] < 0.0f) negative[axis]++;
			if (s > signed_error[axis]) signed_error[axis] = s;
			if (u > unsigned_error[axis]) unsigned_error[axis] = u;
		}
		for (axis = 0; axis < 3; axis++)
		{
			float e = fabsf(pool->compact_origin[axis] + (float)c[2 + axis] * pool->step - source[2 + axis]);

			if (e > position_error) position_error = e;
		}
		if (i % every == 0)
			platform_log("d1pooldump: pool %ld vertex %ld: source uv %.4f %.4f at %.3f %.3f %.3f, words %d %d at %d %d %d",
				k, i, source[0], source[1], source[2], source[3], source[4], c[0], c[1], c[2], c[3], c[4]);
	}
	platform_log("d1pooldump: pool %ld source: u %.4f to %.4f, v %.4f to %.4f, x %.2f to %.2f, y %.2f to %.2f, "
		"z %.2f to %.2f, negative u %ld, v %ld", k, low[0], high[0], low[1], high[1], low[2], high[2], low[3], high[3],
		low[4], high[4], negative[0], negative[1]);
	platform_log("d1pooldump: pool %ld decode: worst position error %.5f (step %.5f), worst uv error signed "
		"%.5f %.5f, unsigned %.4f %.4f", k, position_error, pool->step, signed_error[0], signed_error[1],
		unsigned_error[0], unsigned_error[1]);
}

/* s1-span (bspform S1's pack form, briefs/d1_bspform.md "S1 build cut"),
 * "s1span" under "heldset" (its f2 and records are the line's yardstick):
 * prints only. Each cluster laid out as one span in a malloc'd buffer, every
 * part on a 16-byte step: the header, then a chunk at a time its record, its
 * list's words, its distinct vertices in first-use order (the base pool's, then
 * the lightmap pool's when lit; no normals, L2) and its indices into them, a
 * byte each when it has 256 or fewer, else two. The record's index_at and
 * list_at and the list's IADDR, VADDR and JUMP are offsets into the span; its
 * CALLs (matrix, bind slots, fog) stay on the bsp's own, which no span holds.
 * The list's VTYPE still says 16-bit indices: the draw from spans sets it */
struct s1span_header
{
	unsigned int chunk_count, bytes;
};

/* s1-readers (1): under "s1block3b" (with "s1block") a pooled chunk's span
 * carries a pool-number part after its indices: the 2 B pool vertex number of
 * each slot of its vertex part, 0xffff past distinct. Its slots are
 * ALIGN(distinct x COMPACT_BYTES) / COMPACT_BYTES, so s1span_place sizes it
 * from the vertex part alone (distinct itself isn't in the span). The home
 * table (s1-readers (2)) is filled from it. s1pack's version takes 0x200 */
static int s1readers = -1;
static unsigned long s1readers_number_bytes;
/* s1-readers (9), test word "s1seeblock" (round 6, H1: d20-play's see-through
 * parts on bsp 0's pack reload): the see and answer readers read every
 * material from the block, never a home. Set in s1readers_homes_take (main
 * thread), written back for the ME */
static int s1seeblock;

static int s1readers_on(void)
{
	if (s1readers < 0)
		s1readers = psp_keep("s1block") && psp_keep("s1block3b") ? 1 : 0;
	return s1readers;
}
static unsigned int s1readers_home(unsigned int n, int set); /* s1-readers (2), below */

/* the part's bytes for a vertex part (one half when lit) of half bytes */
static unsigned int s1span_numbers_bytes(unsigned int half)
{
	return DRAWBOX_ALIGN(half / DRAWBOX_COMPACT_BYTES * 2);
}

/* a chunk's pool under heldset's guards, or NULL: no vertices go in its span */
static struct drawbox_material const *s1span_pool(struct drawbox_chunk const *chunk)
{
	struct drawbox_material const *pool;

	if (chunk->material >= level.material_count)
		return NULL;
	pool = &level.materials[chunk->material];
	return pool->drawn && pool->base_at != DRAWBOX_NONE ? pool : NULL;
}

/* the chunk's distinct vertices numbered in first-use order, in remap by pool
 * index (seen: a bit each, most/8 + 1 bytes); how many */
static unsigned int s1span_number(struct drawbox_chunk const *chunk, struct drawbox_material const *pool,
	unsigned char *seen, unsigned int most, unsigned short *remap)
{
	unsigned short const *index = (unsigned short const *)(level.block + chunk->index_at);
	unsigned int j, distinct = 0;

	memset(seen, 0, most / 8 + 1);
	for (j = 0; j < chunk->index_count; j++)
		if (index[j] < (unsigned int)pool->count && !(seen[index[j] / 8] & (1 << (index[j] % 8))))
		{
			seen[index[j] / 8] |= 1 << (index[j] % 8);
			remap[index[j]] = (unsigned short)distinct++;
		}
	return distinct;
}

/* s1form-emu4: a CALL to the fog slot is kept as this mark, not an offset:
 * level.fog_slot is 64-aligned by its address (drawbox_level_bake), so its
 * offset in the records moves with their address mod 64 (a10's reload:
 * 08e986a0 then 0925ecd0, 32 then 16), and the offset CALL landed 16 bytes off
 * the slot. Above any records' size; s1span_place sends it to this load's slot.
 * "s1fogold" keeps the offset (the bug, for the batch's own side) */
#define S1SPAN_FOG_MARK 0x0ffffff0u
static unsigned long s1span_fog_calls;

/* the chunk's list in the span (words, already copied from the block): each
 * address into the chunk's own parts rewritten as its offset in the span */
static void s1span_list(unsigned int *words, struct drawbox_chunk const *chunk, struct drawbox_material const *pool,
	unsigned int list_at, unsigned int index_at, unsigned int vertex_at, unsigned int lightmap_at)
{
	unsigned int block = (unsigned int)level.block;
	unsigned int list_from = (block + chunk->list_at) & 0x0fffffffu;
	unsigned int fog = (unsigned int)level.fog_slot & 0x0fffffffu;
	unsigned int i;
	static int fog_old = -1;

	if (fog_old < 0)
		fog_old = psp_keep("s1fogold") ? 1 : 0;

	for (i = 0; i + 1 < chunk->list_words; i++)
	{
		unsigned int op, address, to;

		if ((words[i] >> 24) != GE_BASE)
			continue;
		op = words[i + 1] >> 24;
		address = ((words[i] & 0x0f0000u) << 8) | (words[i + 1] & 0xffffffu);
		if (op == GE_IADDR)
			to = index_at;
		else if (op == GE_VADDR)
			to = pool && pool->lightmap_at != DRAWBOX_NONE && address == ((block + pool->lightmap_at) & 0x0fffffffu) ?
				lightmap_at : vertex_at;
		else if (op == GE_JUMP)
			to = list_at + (address - list_from);
		else if (op == GE_CALL && address == fog && !fog_old)
		{
			to = S1SPAN_FOG_MARK;
			s1span_fog_calls++;
		}
		else if (op == GE_CALL)
			/* s1form-emu2: the bsp's own slots (matrix, base, lightmap), all
			 * in the records, kept as offsets into them: a reload may put
			 * them elsewhere (a10's block: 08e984a0 then 0925ead0) */
			to = address - ((unsigned int)level.records & 0x0fffffffu);
		else
			continue;
		emit_address(words + i, op, (void const *)to);
		i++;
	}
}

/* s1-draw (2): a span placed at base (its address, on a 16-byte step): the
 * inverse of s1span_list, record by record. Each list's IADDR, VADDR and JUMP
 * (offsets into the span) get base added; its CALLs (offsets into the records,
 * the bsp's own slots) get this load's level.records added. A chunk whose vertices are 256 or fewer gets its VTYPE word at
 * 8-bit indices: the span alone says which, as ALIGN(distinct x COMPACT_BYTES)
 * (its vertex part, halved when lit) is no more than 256 x COMPACT_BYTES
 * exactly when distinct is 256 or fewer, and the next record follows its
 * indices. Writes span_list (when not NULL) a chunk from first: the list's
 * address, S1DRAW_NARROW set for 8-bit; returns the chunks it saw */
static unsigned int s1span_place(char *span, unsigned int base, unsigned int *span_list)
{
	struct s1span_header header;
	unsigned int at = DRAWBOX_ALIGN(sizeof header), n;

	memcpy(&header, span, sizeof header);
	for (n = 0; n < header.chunk_count && at < header.bytes; n++)
	{
		struct drawbox_chunk record;
		unsigned int next, narrow = 0, vertex_at;

		memcpy(&record, span + at, sizeof record);
		next = at + DRAWBOX_ALIGN(sizeof record);
		if (record.list_at != DRAWBOX_NONE)
			next += DRAWBOX_ALIGN(record.list_words * 4);
		vertex_at = next; /* the vertex part, up to the indices */
		if (record.index_at != DRAWBOX_NONE)
		{
			int lit = record.material < level.material_count &&
				level.materials[record.material].lightmap_at != DRAWBOX_NONE;

			narrow = (record.index_at - next) / (lit ? 2 : 1) <= 256 * DRAWBOX_COMPACT_BYTES;
			next = DRAWBOX_ALIGN(record.index_at + record.index_count * (narrow ? 1 : 2));
			if (s1readers_on()) /* s1-readers (1): past the pool-number part */
				next += s1span_numbers_bytes((record.index_at - vertex_at) / (lit ? 2 : 1));
		}
		if (record.list_at != DRAWBOX_NONE)
		{
			unsigned int *words = (unsigned int *)(span + record.list_at);
			unsigned int i;

			for (i = 0; i + 1 < record.list_words; i++)
			{
				unsigned int op;

				if (narrow && words[i] == GE_CMD(GE_VTYPE, GE_COMPACT_VTYPE))
					words[i] = GE_CMD(GE_VTYPE, GE_NARROW_VTYPE);
				if ((words[i] >> 24) != GE_BASE)
					continue;
				op = words[i + 1] >> 24;
				if (op == GE_IADDR || op == GE_VADDR || op == GE_JUMP || op == GE_CALL)
				{
					/* a CALL's offset is into this load's records, the rest into
					 * the span; the fog mark is this load's fog slot */
					unsigned int offset = ((words[i] & 0x0f0000u) << 8) | (words[i + 1] & 0xffffffu);

					emit_address(words + i, op, op == GE_CALL && offset == S1SPAN_FOG_MARK ?
						(void const *)level.fog_slot :
						(void const *)((op == GE_CALL ? (unsigned int)level.records : base) + offset));
					i++;
				}
			}
			if (span_list && record.list_words != 0)
			{
				span_list[n] = (base + record.list_at) | (narrow ? S1DRAW_NARROW : 0);
				if (level.span_parts)
				{
					unsigned int *parts = level.span_parts + 2 * (span_list - level.span_list + n);

					parts[0] = base + vertex_at;
					parts[1] = record.index_at != DRAWBOX_NONE ? base + record.index_at : 0;
					sceKernelDcacheWritebackRange(parts, 2 * sizeof(unsigned int));
					s1readers_home((unsigned int)(span_list - level.span_list + n), 1);
				}
			}
		}
		at = next;
	}
	sceKernelDcacheWritebackRange(span, header.bytes);
	return n;
}

/* s1-block (1): the parts table beside a new span_list, under "s1block",
 * empty (s1span_place fills it; malloc, never calloc: lesson bake-no-calloc) */
/* s1-readers (2): the home table, under s1readers_on: each pooled material
 * (s1span_pool's guards, so exactly those whose spans carry pool numbers) gets
 * home_at, its count of entries from there, all DRAWBOX_NONE till a span is
 * placed (malloc, never calloc: lesson bake-no-calloc). Every other material,
 * and all of them with no table, home_at DRAWBOX_NONE */
static unsigned long s1readers_home_far; /* chunks past 0xffff: never homed */
static void s1owners_take(short bsp_index, unsigned int total); /* s1-readers (6), below */
static int s1step_has_span(long c);

static void s1readers_homes_take(short bsp_index)
{
	unsigned int total = 0;
	long k;

	if (!s1readers_on() || !level.materials)
		return;
	/* s1-readers (6): a pack load builds no span, so nothing adds to it there:
	 * 0, not the last bake's figure (s1readers-emu2) */
	s1readers_number_bytes = 0;
	if (level.homes) /* the drawbox heap stops on free(NULL) */
		DRAWBOX_FREE(level.homes);
	level.homes = NULL;
	level.home_bytes = 0;
	s1readers_home_far = 0;
	s1readers_rehomed = 0;
	for (k = 0; k < level.material_count; k++)
	{
		struct drawbox_material *material = &level.materials[k];

		material->home_at = DRAWBOX_NONE;
		if (material->drawn && material->base_at != DRAWBOX_NONE && material->count > 0)
		{
			material->home_at = total;
			total += (unsigned int)material->count;
		}
	}
	if (total)
		level.homes = (unsigned int *)malloc(total * sizeof(unsigned int));
	if (!level.homes)
	{
		for (k = 0; k < level.material_count; k++)
			level.materials[k].home_at = DRAWBOX_NONE;
		if (total)
			platform_log("s1readers: bsp %d: no memory for %u pool vertices' homes", (int)bsp_index, total);
	}
	else
	{
		level.home_bytes = total * sizeof(unsigned int);
		memset(level.homes, 0xff, level.home_bytes);
		/* s1-readers (4): the ME's readers (gemeon) read it uncached */
		sceKernelDcacheWritebackRange(level.homes, level.home_bytes);
		platform_log("s1readers: bsp %d: home table %u B for %u pool vertices", (int)bsp_index, level.home_bytes, total);
		s1owners_take(bsp_index, total);
	}
	sceKernelDcacheWritebackRange(level.materials, (unsigned int)level.material_count * sizeof *level.materials);
	sceKernelDcacheWritebackRange(&s1readers, sizeof(s1readers)); /* s1-readers (4): set for the ME */
	s1seeblock = psp_keep("s1seeblock"); /* s1-readers (9) */
	sceKernelDcacheWritebackRange(&s1seeblock, sizeof(s1seeblock));
	if (s1seeblock)
		platform_log("s1seeblock: bsp %d see and answer read the block", (int)bsp_index);
}

/* s1-readers (2): placed chunk n's pool numbers into the home table (set:
 * first holder wins) or, at its eviction, its entries out of it (!set: those
 * still naming n; s1-readers (5): s1step_evict then sets them again from the
 * other held chunks, so a vertex another held chunk has stays held). Returns
 * how many entries it changed. Read from n's span through span_parts, so
 * call it after s1span_place writes them and before s1step_evict clears them.
 * The part sits at ALIGN(index end), its slots the vertex half / COMPACT_BYTES,
 * and the indices are 8-bit exactly when the slots are 256 or fewer (as
 * s1span_place's narrow). s1-readers (4): the entries it changed are written
 * back, as the see, shadow and light readers run on the ME under gemeon and
 * read the table uncached (s1readers_home_vertex) */
static unsigned int s1readers_home(unsigned int n, int set)
{
	struct drawbox_chunk const *chunk;
	struct drawbox_material const *pool;
	unsigned short const *numbers;
	unsigned int vertices, indices, slots, k, *home, low = 0xffffffffu, high = 0, changed = 0;

	if (!level.homes || !level.span_parts || n >= (unsigned int)level.chunk_count)
		return 0;
	vertices = level.span_parts[2 * n];
	indices = level.span_parts[2 * n + 1];
	chunk = &level.chunks[n];
	if (!indices || chunk->material >= level.material_count)
		return 0;
	pool = &level.materials[chunk->material];
	if (pool->home_at == DRAWBOX_NONE)
		return 0;
	if (n > 0xffff)
	{
		if (set)
			s1readers_home_far++;
		return 0;
	}
	slots = (indices - vertices) / (pool->lightmap_at != DRAWBOX_NONE ? 2 : 1) / DRAWBOX_COMPACT_BYTES;
	numbers = (unsigned short const *)DRAWBOX_ALIGN(indices + chunk->index_count * (slots <= 256 ? 1 : 2));
	home = level.homes + pool->home_at;
	for (k = 0; k < slots; k++)
	{
		unsigned int v = numbers[k];

		if (v >= (unsigned int)pool->count)
			continue; /* 0xffff: past distinct */
		if (set && home[v] == DRAWBOX_NONE)
			home[v] = n << 16 | k;
		else if (!set && home[v] != DRAWBOX_NONE && home[v] >> 16 == n)
			home[v] = DRAWBOX_NONE;
		else
			continue;
		changed++;
		if (v < low) low = v;
		if (v > high) high = v;
	}
	if (low <= high)
		sceKernelDcacheWritebackRange(home + low, (high - low + 1) * sizeof(unsigned int));
	return changed;
}

/* s1-readers (6), instrument "s1owners" (round 3, H3; foreman 12-10 08:27):
 * whose is a stream's unheld vertex. Taken with the home table: per pool
 * vertex the first chunk naming it, chunks with a list first (s1span_place
 * homes only those), DRAWBOX_NONE when none does (from the block's indices,
 * as s1span_number reads them); per chunk its cluster; per cluster the pass
 * frame + 1 it was last placed (0 never). drawbox_level_unheld_used sorts
 * each unheld index by its owner (main CPU only; the ME's streams under
 * gemeon are counted 'me' only): none (no chunk names it), nolist (only
 * chunks with no list do), never (its cluster never placed), evicted (placed
 * before, not held now), reading (its read in flight), held (held, yet no
 * home: a home bug). Counts are of indices, a vertex each time a stream names
 * it. The first 12 owner clusters a bsp get a line each; the counts' line
 * goes beside the s1readers line */
static int s1owners = -1;
static unsigned int *s1owners_chunk;
static unsigned short *s1owners_cluster;
static unsigned long *s1owners_placed;
/* s1-readers (7): none split in three: unhomed (the material has no home:
 * home_at DRAWBOX_NONE, or no material), past (v past its count), table (homed,
 * in range, yet no chunk names v); each unhomed material a reader is handed
 * gets one 's1owners: unhomed' line (its fields and the reader) */
static unsigned long s1owners_counts[9]; /* unhomed past table nolist never evicted reading held me */
static long s1owners_seen[12];
static unsigned int s1owners_seen_count;
static long s1owners_unhomed_seen[16]; /* material index * 4 + reader */
static unsigned int s1owners_unhomed_count;

static int s1owners_on(void)
{
	if (s1owners < 0)
		s1owners = s1readers_on() && psp_keep("s1owners") ? 1 : 0;
	return s1owners;
}

static void s1owners_free(void)
{
	if (s1owners_chunk) /* the drawbox heap stops on free(NULL) */
		DRAWBOX_FREE(s1owners_chunk);
	if (s1owners_cluster)
		DRAWBOX_FREE(s1owners_cluster);
	if (s1owners_placed)
		DRAWBOX_FREE(s1owners_placed);
	s1owners_chunk = NULL;
	s1owners_cluster = NULL;
	s1owners_placed = NULL;
	memset(s1owners_counts, 0, sizeof s1owners_counts);
	s1owners_seen_count = 0;
	s1owners_unhomed_count = 0;
}

static void s1owners_take(short bsp_index, unsigned int total)
{
	unsigned int j, none = 0, nolist = 0;
	long c, n;
	int pass;

	s1owners_free();
	if (!s1owners_on() || !level.homes || !level.block || level.chunk_count <= 0 || level.cluster_count <= 0)
		return;
	s1owners_chunk = (unsigned int *)malloc(total * sizeof(unsigned int));
	s1owners_cluster = (unsigned short *)malloc((unsigned int)level.chunk_count * sizeof(unsigned short));
	s1owners_placed = (unsigned long *)malloc((unsigned int)level.cluster_count * sizeof(unsigned long));
	if (!s1owners_chunk || !s1owners_cluster || !s1owners_placed)
	{
		platform_log("s1owners: bsp %d: no memory for the owners' tables", (int)bsp_index);
		s1owners_free();
		return;
	}
	memset(s1owners_chunk, 0xff, total * sizeof(unsigned int));
	memset(s1owners_cluster, 0xff, (unsigned int)level.chunk_count * sizeof(unsigned short));
	memset(s1owners_placed, 0, (unsigned int)level.cluster_count * sizeof(unsigned long));
	for (c = 0; c < level.cluster_count; c++)
		for (n = (long)level.clusters[c].first_chunk;
			n < (long)(level.clusters[c].first_chunk + level.clusters[c].chunk_count) && n < level.chunk_count; n++)
			s1owners_cluster[n] = (unsigned short)c;
	for (pass = 0; pass < 2; pass++)
		for (n = 0; n < level.chunk_count; n++)
		{
			struct drawbox_chunk const *chunk = &level.chunks[n];
			struct drawbox_material const *pool = s1span_pool(chunk);
			unsigned short const *index;
			int listed = chunk->list_at != DRAWBOX_NONE && chunk->list_words != 0;

			if (!pool || pool->home_at == DRAWBOX_NONE || chunk->index_at == DRAWBOX_NONE || listed != !pass)
				continue;
			index = (unsigned short const *)(level.block + chunk->index_at);
			for (j = 0; j < chunk->index_count; j++)
				if (index[j] < (unsigned int)pool->count && s1owners_chunk[pool->home_at + index[j]] == DRAWBOX_NONE)
					s1owners_chunk[pool->home_at + index[j]] = (unsigned int)n;
		}
	for (j = 0; j < total; j++)
	{
		if (s1owners_chunk[j] == DRAWBOX_NONE)
			none++;
		else if (level.chunks[s1owners_chunk[j]].list_at == DRAWBOX_NONE || !level.chunks[s1owners_chunk[j]].list_words)
			nolist++;
	}
	platform_log("s1owners: bsp %d: of %u pool vertices no chunk names %u, only listless chunks %u", (int)bsp_index,
		total, none, nolist);
}

/* cluster c placed this frame (s1step_copy, s1form_poll) */
static void s1owners_placed_at(long c)
{
	if (s1owners_placed && c >= 0 && c < level.cluster_count)
		s1owners_placed[c] = pass_counts.frames + 1;
}

/* the main CPU's stack is above 16 MB of the address space, the ME's below
 * (psp_me.h's psp_cpu_is_me, copied: this unit doesn't take psp_me.h) */
static __inline__ __attribute__((always_inline)) int s1owners_cpu_is_me(void)
{
	unsigned int sp;

	__asm__ ("move %0, $sp" : "=r"(sp));
	return (sp & 0x1FFFFFFFu) < 0x01000000u;
}

static void s1owners_sort(struct drawbox_material const *material, unsigned int v, int reader)
{
	static char const *const kinds[] = {"unhomed", "past", "table", "nolist", "never", "evicted", "reading", "held"};
	static char const *const readers[] = {"see", "answer", "shadow", "light"};
	struct s1step_cluster const *held = NULL;
	unsigned int n = DRAWBOX_NONE, k;
	long c = -1;
	int kind = 2;

	if (!s1owners_chunk)
		return;
	if (s1owners_cpu_is_me())
	{
		s1owners_counts[8]++; /* the ME's cache: read as it is, a lead */
		return;
	}
	if (reader < 0 || reader > 3)
		reader = 0;
	if (!material || material->home_at == DRAWBOX_NONE)
	{
		/* s1-readers (7): once per material and reader a bsp */
		long key = material ? (long)(material - level.materials) * 4 + reader : -4 + reader;

		s1owners_counts[0]++;
		for (k = 0; k < s1owners_unhomed_count; k++)
			if (s1owners_unhomed_seen[k] == key)
				return;
		if (s1owners_unhomed_count >= sizeof s1owners_unhomed_seen / sizeof s1owners_unhomed_seen[0])
			return;
		s1owners_unhomed_seen[s1owners_unhomed_count++] = key;
		if (material)
			platform_log("s1owners: unhomed bsp %d frame %lu reader %s mat %d v %u drawn %u base_at %d count %ld "
				"alpha_tested %u color %08x base_key %08x vertex_address %08x vertex_count %ld lit %u normals_at %d "
				"glow %d", (int)level.bsp_index, pass_counts.frames, readers[reader], (int)(material - level.materials), v,
				material->drawn, material->base_at == DRAWBOX_NONE ? -1 : (int)material->base_at, material->count,
				material->alpha_tested, material->color, material->base_key, material->vertex_address,
				material->vertex_count, material->vertex_lit,
				material->normals_at == DRAWBOX_NONE ? -1 : (int)material->normals_at, material->glow_shader ? 1 : 0);
		else
			platform_log("s1owners: unhomed bsp %d frame %lu reader %s mat none v %u", (int)level.bsp_index,
				pass_counts.frames, readers[reader], v);
		return;
	}
	if (v >= (unsigned int)material->count)
		kind = 1;
	else
		n = s1owners_chunk[material->home_at + v];
	if (n != DRAWBOX_NONE && s1owners_cluster[n] != 0xffff)
	{
		c = s1owners_cluster[n];
		held = s1step.clusters ? &s1step.clusters[c] : NULL;
		if (level.chunks[n].list_at == DRAWBOX_NONE || !level.chunks[n].list_words)
			kind = 3;
		else if (held && held->held)
			kind = 7;
		else if (held && held->reading)
			kind = 6;
		else
			kind = s1owners_placed[c] ? 5 : 4;
	}
	s1owners_counts[kind]++;
	for (k = 0; k < s1owners_seen_count; k++)
		if (s1owners_seen[k] == c)
			return;
	if (s1owners_seen_count >= sizeof s1owners_seen / sizeof s1owners_seen[0])
		return;
	s1owners_seen[s1owners_seen_count++] = c;
	platform_log("s1owners: bsp %d frame %lu camera %ld mat %d v %u chunk %d list %u cluster %ld %s held %d want %d "
		"reading %d no_room %d has_span %d placed %ld", (int)level.bsp_index, pass_counts.frames, s1step.camera,
		material ? (int)(material - level.materials) : -1, v, n == DRAWBOX_NONE ? -1 : (int)n,
		n == DRAWBOX_NONE ? 0u : (unsigned int)level.chunks[n].list_words, c, kinds[kind], held ? held->held : -1,
		held ? held->want : -1, held ? held->reading : -1, held ? held->no_room : -1,
		c >= 0 && s1step.clusters ? s1step_has_span(c) : -1, c >= 0 ? (long)s1owners_placed[c] - 1 : -1);
}

/* the counts' line, before the bsp's frees (s1draw_free) */
static void s1owners_line(void)
{
	if (s1owners_chunk)
		platform_log("s1owners: bsp %d unheld by owner unhomed %lu past %lu table %lu nolist %lu never %lu evicted %lu "
			"reading %lu held %lu me %lu", (int)level.bsp_index, s1owners_counts[0], s1owners_counts[1],
			s1owners_counts[2], s1owners_counts[3], s1owners_counts[4], s1owners_counts[5], s1owners_counts[6],
			s1owners_counts[7], s1owners_counts[8]);
	s1owners_free();
}

static void s1block_parts_take(short bsp_index)
{
	unsigned int bytes = (unsigned int)level.chunk_count * 2 * sizeof(unsigned int);

	if (!psp_keep("s1block"))
		return;
	s1readers_homes_take(bsp_index);
	level.span_parts = (unsigned int *)malloc(bytes);
	if (!level.span_parts)
	{
		platform_log("s1block: bsp %d: no memory for %ld chunks' parts, read from the block", (int)bsp_index,
			level.chunk_count);
		return;
	}
	memset(level.span_parts, 0, bytes);
	sceKernelDcacheWritebackRange(level.span_parts, bytes);
	s1draw_counts.kept += bytes;
	platform_log("s1block: bsp %d: parts table %u B for %ld chunks", (int)bsp_index, bytes, level.chunk_count);
}

/* s1f-streamwrite: one cluster's span, built by s1span_build_one for both
 * s1span_print (all kept or freed) and s1span_stream (each written to the pack
 * and freed at once). bytes and chunks come from s1span_size; the rest are the
 * built span's parts, for the lines */
struct s1span_one
{
	unsigned int bytes, chunks, record_bytes, vertices, vertex_bytes, index_bytes, mismatches;
};

/* the lines' figures, over a bsp's spans (largest_at -1: none built) */
struct s1span_tally
{
	unsigned int sum, largest, f2, records, mismatches, normals, failed;
	/* the largest span's parts, in bytes (vertices: how many) */
	unsigned int big_chunks, big_records, big_vertices, big_vertex_bytes, big_index_bytes;
	long largest_at;
};

/* cluster c's span's bytes (and its chunks), seen and remap the scratch for
 * most vertices: pass 1 */
static unsigned int s1span_size(long c, unsigned char *seen, unsigned int most, unsigned short *remap,
	unsigned int *chunks)
{
	struct drawbox_cluster const *cluster = &level.clusters[c];
	struct s1span_header header;
	unsigned int bytes = DRAWBOX_ALIGN(sizeof header), n;

	*chunks = 0;
	for (n = 0; n < cluster->chunk_count && cluster->first_chunk + n < (unsigned int)level.chunk_count; n++)
	{
		struct drawbox_chunk const *chunk = &level.chunks[cluster->first_chunk + n];
		struct drawbox_material const *pool = s1span_pool(chunk);

		(*chunks)++;
		bytes += DRAWBOX_ALIGN(sizeof *chunk);
		if (chunk->list_at != DRAWBOX_NONE)
			bytes += DRAWBOX_ALIGN(chunk->list_words * 4);
		if (pool)
		{
			unsigned int distinct = s1span_number(chunk, pool, seen, most, remap);

			bytes += DRAWBOX_ALIGN(distinct * DRAWBOX_COMPACT_BYTES) * (pool->lightmap_at != DRAWBOX_NONE ? 2 : 1) +
				DRAWBOX_ALIGN(chunk->index_count * (distinct <= 256 ? 1 : 2));
			if (s1readers_on())
				bytes += s1span_numbers_bytes(DRAWBOX_ALIGN(distinct * DRAWBOX_COMPACT_BYTES));
		}
	}
	return bytes;
}

/* cluster c's span built (one->bytes and one->chunks from s1span_size) into a
 * new malloc, 15 bytes over and the span on a 16-byte step when pad, with its
 * proof (every index read back names the pool's vertex's bytes); the malloc
 * returned (NULL: no memory), the span in *out */
static char *s1span_build_one(long c, struct s1span_one *one, int pad, unsigned char *seen, unsigned int most,
	unsigned short *remap, char **out)
{
	struct drawbox_cluster const *cluster = &level.clusters[c];
	struct s1span_header header;
	unsigned int bytes = one->bytes, chunks = one->chunks, at, n;
	char *span, *raw;

	one->record_bytes = one->vertices = one->vertex_bytes = one->index_bytes = one->mismatches = 0;
	raw = (char *)malloc(bytes + (pad ? 15 : 0));
	if (!raw)
		return NULL;
	span = pad ? (char *)DRAWBOX_ALIGN((unsigned int)raw) : raw;
	memset(span, 0, bytes);
	header.chunk_count = chunks;
	header.bytes = bytes;
	memcpy(span, &header, sizeof header);
	at = DRAWBOX_ALIGN(sizeof header);
	for (n = 0; n < chunks; n++)
	{
		struct drawbox_chunk const *chunk = &level.chunks[cluster->first_chunk + n];
		struct drawbox_material const *pool = s1span_pool(chunk);
		struct drawbox_chunk copy = *chunk;
		unsigned int record_at = at, list_at = DRAWBOX_NONE, index_at = DRAWBOX_NONE;
		unsigned int vertex_at = 0, lightmap_at = 0, distinct = 0, wide = 0, j, numbers_at = 0;
		unsigned short const *index = (unsigned short const *)(level.block + chunk->index_at);
		int lit = pool && pool->lightmap_at != DRAWBOX_NONE;

		at += DRAWBOX_ALIGN(sizeof copy);
		if (chunk->list_at != DRAWBOX_NONE)
		{
			list_at = at;
			at += DRAWBOX_ALIGN(chunk->list_words * 4);
		}
		one->record_bytes += at - record_at;
		if (pool)
		{
			distinct = s1span_number(chunk, pool, seen, most, remap);
			wide = distinct > 256;
			vertex_at = at;
			at += DRAWBOX_ALIGN(distinct * DRAWBOX_COMPACT_BYTES);
			if (lit)
			{
				lightmap_at = at;
				at += DRAWBOX_ALIGN(distinct * DRAWBOX_COMPACT_BYTES);
			}
			one->vertices += distinct;
			one->vertex_bytes += at - vertex_at;
			index_at = at;
			at += DRAWBOX_ALIGN(chunk->index_count * (wide ? 2 : 1));
			one->index_bytes += at - index_at;
			if (s1readers_on())
			{
				unsigned int part = s1span_numbers_bytes(DRAWBOX_ALIGN(distinct * DRAWBOX_COMPACT_BYTES));

				numbers_at = at;
				memset(span + numbers_at, 0xff, part);
				at += part;
				s1readers_number_bytes += part;
			}
			for (j = 0; j < chunk->index_count; j++)
			{
				unsigned int v = index[j], to;

				if (v >= (unsigned int)pool->count)
					continue; /* the check below counts it */
				to = remap[v];
				memcpy(span + vertex_at + to * DRAWBOX_COMPACT_BYTES,
					level.block + pool->base_at + v * DRAWBOX_COMPACT_BYTES, DRAWBOX_COMPACT_BYTES);
				if (lit)
					memcpy(span + lightmap_at + to * DRAWBOX_COMPACT_BYTES,
						level.block + pool->lightmap_at + v * DRAWBOX_COMPACT_BYTES, DRAWBOX_COMPACT_BYTES);
				if (numbers_at)
					((unsigned short *)(span + numbers_at))[to] = (unsigned short)v;
				if (wide)
					((unsigned short *)(span + index_at))[j] = (unsigned short)to;
				else
					((unsigned char *)(span + index_at))[j] = (unsigned char)to;
			}
		}
		copy.index_at = index_at;
		copy.list_at = list_at;
		memcpy(span + record_at, &copy, sizeof copy);
		if (list_at != DRAWBOX_NONE)
		{
			memcpy(span + list_at, level.block + chunk->list_at, chunk->list_words * 4);
			s1span_list((unsigned int *)(span + list_at), chunk, pool, list_at,
				pool ? index_at : 0, vertex_at, lightmap_at);
		}
		/* the proof: every index, read back from the span, names the pool's
		 * vertex's bytes in both pools */
		if (pool)
			for (j = 0; j < chunk->index_count; j++)
			{
				unsigned int v = index[j];
				unsigned int to = wide ? ((unsigned short const *)(span + index_at))[j] :
					((unsigned char const *)(span + index_at))[j];

				if (v >= (unsigned int)pool->count || to >= distinct ||
					memcmp(span + vertex_at + to * DRAWBOX_COMPACT_BYTES,
						level.block + pool->base_at + v * DRAWBOX_COMPACT_BYTES, DRAWBOX_COMPACT_BYTES) ||
					(lit && memcmp(span + lightmap_at + to * DRAWBOX_COMPACT_BYTES,
						level.block + pool->lightmap_at + v * DRAWBOX_COMPACT_BYTES, DRAWBOX_COMPACT_BYTES)) ||
					(numbers_at && ((unsigned short const *)(span + numbers_at))[to] != v))
					one->mismatches++;
			}
	}
	*out = span;
	return raw;
}

/* a built span's figures into the tally */
static void s1span_tally_add(struct s1span_tally *t, long c, struct s1span_one const *one)
{
	t->sum += one->bytes;
	t->mismatches += one->mismatches;
	t->normals += one->vertices * DRAWBOX_NORMAL_BYTES;
	if (one->bytes > t->largest)
	{
		t->largest = one->bytes;
		t->largest_at = c;
		t->big_chunks = one->chunks;
		t->big_records = one->record_bytes;
		t->big_vertices = one->vertices;
		t->big_vertex_bytes = one->vertex_bytes;
		t->big_index_bytes = one->index_bytes;
	}
}

/* s1span_print's two lines (s1span_stream prints them the same) */
static void s1span_report(short bsp_index, struct s1span_tally const *t)
{
	platform_log("s1span: bsp %d: clusters %ld spans KB %u largest KB %u (cluster %ld) f2 KB %u records KB %u mismatches %u",
		(int)bsp_index, level.cluster_count, t->sum / 1024, t->largest / 1024, t->largest_at, t->f2 / 1024,
		t->records / 1024, t->mismatches);
	platform_log("s1span: bsp %d: largest span, cluster %ld: chunks %u, records and lists %u B, vertices %u in %u B, "
		"indices %u B; all spans' normal bytes %u KB, spans with no memory %u", (int)bsp_index, t->largest_at,
		t->big_chunks, t->big_records, t->big_vertices, t->big_vertex_bytes, t->big_index_bytes, t->normals / 1024,
		t->failed);
}

/* the most vertices a drawn material's pool holds, and the scratch for that
 * many (0: no memory, logged; both freed) */
static int s1span_scratch(short bsp_index, unsigned int *most, unsigned char **seen, unsigned short **remap)
{
	long k;

	*most = 0;
	for (k = 0; k < level.material_count; k++)
		if (level.materials[k].base_at != DRAWBOX_NONE && (unsigned int)level.materials[k].count > *most)
			*most = (unsigned int)level.materials[k].count;
	*seen = (unsigned char *)malloc(*most / 8 + 1);
	*remap = (unsigned short *)malloc((*most + 1) * sizeof(unsigned short));
	if (!*seen || !*remap)
	{
		platform_log("s1span: bsp %d: no memory for %u vertices' numbers, skipped", (int)bsp_index, *most);
		DRAWBOX_FREE(*seen);
		DRAWBOX_FREE(*remap);
		return 0;
	}
	return 1;
}

static void s1span_print(short bsp_index)
{
	struct s1span_tally tally;
	unsigned int most;
	unsigned char *seen;
	unsigned short *remap;
	long c;
	/* s1-draw (1): under "s1draw" the spans are kept, not freed (each malloc'd
	 * 15 bytes over and placed on a 16-byte step), and every chunk's list in its
	 * span noted (malloc, never calloc: lesson bake-no-calloc) */
	int draw = psp_keep("s1draw");
	int step = psp_keep("s1step");

	s1draw_counts.kept = s1draw_counts.no_memory = 0;
	s1readers_number_bytes = 0;
	if (draw)
	{
		level.spans = (char **)malloc((unsigned int)level.cluster_count * sizeof(char *));
		level.span_list = (unsigned int *)malloc((unsigned int)level.chunk_count * sizeof(unsigned int));
		if (!level.spans || !level.span_list)
		{
			platform_log("s1draw: bsp %d: no memory for %ld spans' and %ld chunks' table, drawn from the block",
				(int)bsp_index, level.cluster_count, level.chunk_count);
			/* not s1draw_free: spans' pointers aren't cleared yet */
			DRAWBOX_FREE(level.spans);
			DRAWBOX_FREE(level.span_list);
			level.spans = NULL;
			level.span_list = NULL;
			draw = 0;
		}
		else
		{
			memset(level.spans, 0, (unsigned int)level.cluster_count * sizeof(char *));
			memset(level.span_list, 0, (unsigned int)level.chunk_count * sizeof(unsigned int));
			s1draw_counts.kept = (unsigned int)level.cluster_count * sizeof(char *) +
				(unsigned int)level.chunk_count * sizeof(unsigned int);
			s1block_parts_take(bsp_index);
		}
	}
	if (!s1span_scratch(bsp_index, &most, &seen, &remap))
		return;
	memset(&tally, 0, sizeof tally);
	tally.largest_at = -1;
	for (c = 0; c < level.cluster_count; c++)
	{
		struct s1span_one one;
		char *span, *raw;

		tally.f2 += heldset_f2[c];
		tally.records += heldset_records[c];
		/* the span's size */
		one.bytes = s1span_size(c, seen, most, remap, &one.chunks);
		raw = s1span_build_one(c, &one, draw, seen, most, remap, &span);
		if (!raw)
		{
			tally.failed++;
			continue;
		}
		if (draw)
		{
			/* s1-draw (1), (2): kept, placed where it lies, its lists noted;
			 * s1-step (1): kept span-relative, never placed (span_list stays 0,
			 * the block draws until the step copies it into the pool) */
			level.spans[c] = raw;
			if (!step)
				s1span_place(span, (unsigned int)span, level.span_list + level.clusters[c].first_chunk);
			s1draw_counts.kept += one.bytes + 15;
		}
		else
			DRAWBOX_FREE(raw);
		s1span_tally_add(&tally, c, &one);
	}
	DRAWBOX_FREE(seen);
	DRAWBOX_FREE(remap);
	if (draw)
	{
		/* the pass may be the ME's replay: the table it reads goes to memory */
		s1draw_counts.no_memory = tally.failed;
		sceKernelDcacheWritebackRange(level.span_list, (unsigned int)level.chunk_count * sizeof(unsigned int));
		sceKernelDcacheWritebackRange(&level, sizeof(level));
		platform_log("s1draw: bsp %d: spans kept %ld, KB %u, no memory %u", (int)bsp_index,
			level.cluster_count - (long)tally.failed, s1draw_counts.kept / 1024, tally.failed);
	}
	s1span_report(bsp_index, &tally);
}

/* s1f-streamwrite (s1blockdel): a first load's spans written to the pack as
 * each is built, never all in RAM at once. The caller has made the span tables
 * empty, as a hit's, and filled the extra clusters' spans[] and sizes[] (and
 * placed the one written ahead). Pass 1 sizes every cluster (s1span_print's
 * size loop); pass 2 builds each span as s1span_print does (bytes + 15, on a
 * 16-byte step, the same proof), puts it and frees it at once; level.spans[c]
 * stays NULL. s1span_print's lines are printed the same. 1: every span is in
 * the pack (*written: their bytes); 0: logged, the caller falls back */
static int s1span_stream(short bsp_index, unsigned int bsp, unsigned int count, unsigned int extra,
	void const **spans, unsigned int *sizes, unsigned int *written)
{
	struct s1span_tally tally;
	unsigned int most, chunks, c;
	unsigned char *seen;
	unsigned short *remap;
	char const *why = NULL;

	s1readers_number_bytes = 0;
	if (!s1span_scratch(bsp_index, &most, &seen, &remap))
	{
		platform_log("s1blockdel: bsp %d stream failed at cluster 0 (no scratch)", (int)bsp_index);
		return 0;
	}
	memset(&tally, 0, sizeof tally);
	tally.largest_at = -1;
	for (c = 0; c < count; c++)
		sizes[c] = s1span_size((long)c, seen, most, remap, &chunks);
	if (!s1pack_begin(bsp, count + extra, sizes))
	{
		why = "begin";
		c = 0;
	}
	else
		for (c = 0; c < count; c++)
		{
			struct s1span_one one;
			char *span, *raw;
			struct drawbox_cluster const *cluster = &level.clusters[c];

			tally.f2 += heldset_f2[c];
			tally.records += heldset_records[c];
			/* pass 1's size, and its chunks (s1span_size's bound) */
			one.bytes = sizes[c];
			one.chunks = cluster->first_chunk >= (unsigned int)level.chunk_count ? 0 :
				cluster->chunk_count < (unsigned int)level.chunk_count - cluster->first_chunk ? cluster->chunk_count :
				(unsigned int)level.chunk_count - cluster->first_chunk;
			raw =s1span_build_one((long)c, &one, 1, seen, most, remap, &span);
			if (!raw)
			{
				why = "no memory";
				break;
			}
			if (!s1pack_put(c, span))
				why = "put";
			DRAWBOX_FREE(raw);
			if (why)
				break;
			s1span_tally_add(&tally, (long)c, &one);
		}
	/* the extra clusters: the index span at count; count + 1 was placed ahead,
	 * so its put only advances */
	for (; !why && c < count + extra; c++)
		if (!s1pack_put(c, spans[c]))
			why = "put";
	DRAWBOX_FREE(seen);
	DRAWBOX_FREE(remap);
	/* (a begin that failed still ends: it clears the placed span) */
	if (!s1pack_end() && !why)
		why = "end";
	if (why)
	{
		platform_log("s1blockdel: bsp %d stream failed at cluster %u (%s)", (int)bsp_index, c, why);
		return 0;
	}
	*written = tally.sum;
	s1span_report(bsp_index, &tally);
	/* M: the most span bytes held at once; S: what s1span_print would have
	 * kept in RAM till the step copied them (each span + 15) */
	platform_log("s1blockdel: bsp %d streamed spans %u KB %u most span KB %u kept-before KB %u", (int)bsp_index,
		count, tally.sum / 1024, (tally.largest + 15 + 1023) / 1024, (tally.sum + 15 * count) / 1024);
	return 1;
}

/* s1-step (2): cluster a's p-th portal's other cluster, as d1-stepunion's walk
 * (the bake's 'stepunion' block) reads it; -1 for none */
static long s1step_neighbour(struct structure_bsp *bsp, long a, long p)
{
	struct drawbox_vis_cluster const *vis = (struct drawbox_vis_cluster const *)bsp->clusters.address;
	struct drawbox_vis_portal const *portals = (struct drawbox_vis_portal const *)bsp->cluster_portals.address;
	struct drawbox_vis_portal const *portal;
	short portal_index;
	long n;

	portal_index = ((short const *)vis[a].portal_indices.address)[p];
	if (portal_index < 0 || portal_index >= bsp->cluster_portals.count)
		return -1;
	portal = &portals[portal_index];
	n = portal->cluster_indices[0] == a ? portal->cluster_indices[1] : portal->cluster_indices[0];
	return n < 0 || n >= level.cluster_count || n == a ? -1 : n;
}

/* s1-step (2): every cluster's portal neighbours, each once, in one short
 * table and its offsets (malloc+memset, never calloc: lesson bake-no-calloc) */
static void s1step_neighbours(struct structure_bsp *bsp, short bsp_index)
{
	struct drawbox_vis_cluster const *vis = (struct drawbox_vis_cluster const *)bsp->clusters.address;
	unsigned int room = 0, count = 0, most = 0, i;
	long a, p, n;

	if (!vis || !bsp->cluster_portals.address || level.cluster_count <= 0)
	{
		platform_log("s1step: bsp %d: no portals, no neighbours", (int)bsp_index);
		return;
	}
	for (a = 0; a < level.cluster_count && a < bsp->clusters.count; a++)
		if (vis[a].portal_indices.address && vis[a].portal_indices.count > 0)
			room += (unsigned int)vis[a].portal_indices.count;
	s1step.neighbour_at = (unsigned int *)malloc(((unsigned int)level.cluster_count + 1) * sizeof(unsigned int));
	s1step.neighbours = (short *)malloc((room ? room : 1) * sizeof(short));
	if (!s1step.neighbour_at || !s1step.neighbours)
	{
		platform_log("s1step: bsp %d: no memory for %u neighbours, skipped", (int)bsp_index, room);
		DRAWBOX_FREE(s1step.neighbour_at);
		DRAWBOX_FREE(s1step.neighbours);
		s1step.neighbour_at = NULL;
		s1step.neighbours = NULL;
		return;
	}
	memset(s1step.neighbour_at, 0, ((unsigned int)level.cluster_count + 1) * sizeof(unsigned int));
	memset(s1step.neighbours, 0, (room ? room : 1) * sizeof(short));
	for (a = 0; a < level.cluster_count; a++)
	{
		s1step.neighbour_at[a] = count;
		if (a >= bsp->clusters.count || !vis[a].portal_indices.address)
			continue;
		for (p = 0; p < vis[a].portal_indices.count && count < room; p++)
		{
			n = s1step_neighbour(bsp, a, p);
			if (n < 0)
				continue;
			for (i = s1step.neighbour_at[a]; i < count && s1step.neighbours[i] != (short)n; i++)
				;
			if (i == count)
				s1step.neighbours[count++] = (short)n;
		}
		if (count - s1step.neighbour_at[a] > most)
			most = count - s1step.neighbour_at[a];
	}
	s1step.neighbour_at[level.cluster_count] = count;
	platform_log("s1step: bsp %d: neighbours %u (most %u a cluster), table %u B", (int)bsp_index, count, most,
		(unsigned int)((level.cluster_count + 1) * sizeof(unsigned int) + room * sizeof(short)));
}

/* s1-step (3): the pool (once a map) and this bsp's cluster table; on only when
 * the neighbours, the table and the pool are all there, else every chunk draws
 * from the block (the spans stay unplaced) */
static void s1step_begin(short bsp_index)
{
	unsigned int bytes = (unsigned int)level.cluster_count * sizeof(struct s1step_cluster);

	if (!s1step.neighbours || !s1step.neighbour_at || level.cluster_count <= 0)
		return;
	if (!s1step.pool_raw)
	{
		platform_log("s1step: bsp %d: no %u KB pool, drawn from the block", (int)bsp_index,
			(unsigned int)S1STEP_POOL_KB);
		return;
	}
	s1step.clusters = (struct s1step_cluster *)malloc(bytes);
	if (!s1step.clusters)
	{
		platform_log("s1step: bsp %d: no memory for %ld clusters' table, drawn from the block", (int)bsp_index,
			level.cluster_count);
		return;
	}
	memset(s1step.clusters, 0, bytes);
	s1step.camera = -1;
	s1step.pending = 0;
	s1step.on = 1;
	platform_log("s1step: bsp %d: pool %u KB in %u pages at %08x, clusters' table %u B", (int)bsp_index,
		(unsigned int)S1STEP_POOL_KB, (unsigned int)S1STEP_PAGES, (unsigned int)s1step.pool, bytes);
}

/* s1-step round 4 (s1step_heap: a10 bsp 6's 2.6 MB grow failed on a hole split
 * by placement order): the pool is taken straight after the level block's
 * malloc and freed straight before the block is freed or grown, so the two
 * always leave one hole; a held block keeps its pool */
static void s1step_pool_take(short bsp_index)
{
	/* s1form: the reader's reads land on a 64-byte step (a cache line) */
	unsigned int step = psp_s1form_on() ? 63 : 15;

	/* (s1f-blockdel: or the block already gone, its records standing) */
	if (s1step.pool_raw || (!level.allocated && !(level.records_bytes && !level.block)))
		return;
	s1step.pool_raw = (char *)malloc(S1STEP_PAGES * S1STEP_PAGE + step + S1STEP_PAGES);
	if (!s1step.pool_raw)
	{
		platform_log("s1step: bsp %d: no memory for the %u KB pool after the block", (int)bsp_index,
			(unsigned int)S1STEP_POOL_KB);
		return;
	}
	s1step.pool = (char *)(((unsigned int)s1step.pool_raw + step) & ~step);
	s1step.owner = (unsigned char *)(s1step.pool + S1STEP_PAGES * S1STEP_PAGE);
	memset(s1step.owner, 0, S1STEP_PAGES);
	platform_log("s1step: bsp %d: pool %u KB taken at %08x, block at %08x", (int)bsp_index,
		(unsigned int)S1STEP_POOL_KB, (unsigned int)s1step.pool_raw, (unsigned int)level.allocated);
}

/* s1f-blockdel (3c; lead 12-10 07:2x: the block goes, no small block): the
 * words under which the block is the bake's alone, never held in play */
static int s1blockdel_on(void)
{
	return psp_keep("s1blockdel") && psp_keep("s1block") && psp_keep("s1block3b") && psp_keep("s1span") &&
		psp_keep("s1step");
}

/* the bake's peak: the heap room at its start less the least seen after */
static struct { unsigned long start, least; } s1blockdel_room;

static void s1blockdel_room_sample(int start)
{
	extern unsigned long psp_heap_room_kb(void);
	unsigned long room = psp_heap_room_kb();

	if (start)
		s1blockdel_room.start = s1blockdel_room.least = room;
	else if (room < s1blockdel_room.least)
		s1blockdel_room.least = room;
}

/* after the bake's last read of the block: with every cluster in the pack
 * (s1step.form) nothing in play needs it, so it goes and the pool is taken
 * after. Else (spans kept in RAM, a table that got no memory) it stays. No
 * list the GE has been sent names this bake's block yet */
static void s1blockdel_free(short bsp_index)
{
	s1blockdel_room_sample(0);
	if (s1step.form && level.span_parts && level.records_bytes)
	{
		/* (0: a pack hit made none) */
		unsigned int block_kb = level.allocated ? (level.bytes + 1023u) / 1024 : 0;

		DRAWBOX_FREE(level.allocated);
		level.allocated = NULL;
		level.capacity = 0;
		level.block = NULL; /* (level.bytes stays: the bake's lines print it) */
		level.indices = NULL;
		level.lists = NULL;
		sceKernelDcacheWritebackRange(&level, sizeof(level));
		platform_log("s1blockdel: bsp %d bake peak KB %lu block KB %u freed late waits %lu us %lu", (int)bsp_index,
			s1blockdel_room.start - s1blockdel_room.least, block_kb, s1step.gone_waits, s1step.gone_wait_us);
	}
	else
		platform_log("s1blockdel: bsp %d block kept (pack %d, parts %d, records apart %u)", (int)bsp_index,
			s1step.form, level.span_parts != NULL, level.records_bytes);
	s1step_pool_take(bsp_index);
}

/* the first run of pages free (a page freed this step counts free), first fit;
 * -1 for none */
static long s1step_run(unsigned int pages)
{
	unsigned int at, run = 0;

	for (at = 0; at < S1STEP_PAGES; at++)
	{
		run = s1step.owner[at] == 1 ? 0 : run + 1;
		if (run == pages)
			return (long)(at + 1 - pages);
	}
	return -1;
}

/* cluster c let go: its chunks' span_list entries to 0 first, written back
 * (the pass may be the ME's replay), then its pages freed, owed a quiet */
static void s1step_evict(long c)
{
	struct drawbox_cluster const *cluster = &level.clusters[c];
	struct s1step_cluster *held = &s1step.clusters[c];
	unsigned int n, end = cluster->first_chunk + cluster->chunk_count, cleared = 0;

	if (end > (unsigned int)level.chunk_count)
		end = (unsigned int)level.chunk_count;
	if (level.homes) /* s1-readers (2): while span_parts and its pages still hold it */
		for (n = cluster->first_chunk; n < end; n++)
			if (level.span_list[n])
				cleared += s1readers_home(n, 0);
	for (n = cluster->first_chunk; n < end; n++)
		level.span_list[n] = 0;
	if (end > cluster->first_chunk)
		sceKernelDcacheWritebackRange(level.span_list + cluster->first_chunk,
			(end - cluster->first_chunk) * sizeof(unsigned int));
	if (level.span_parts && end > cluster->first_chunk)
	{
		memset(level.span_parts + 2 * cluster->first_chunk, 0, (end - cluster->first_chunk) * 2 * sizeof(unsigned int));
		sceKernelDcacheWritebackRange(level.span_parts + 2 * cluster->first_chunk,
			(end - cluster->first_chunk) * 2 * sizeof(unsigned int));
	}
	memset(s1step.owner + held->first, 2, held->pages);
	s1step.used -= held->pages;
	held->held = 0;
	s1step.held--;
	s1step.evicted++;
	/* s1-readers (5): a vertex c's chunks shared with a chunk still held got
	 * its entry cleared above: set it again from those chunks (only theirs
	 * whose material one of c's has; s1readers_home fills only empty entries) */
	if (cleared)
	{
		long b;
		unsigned int m, k, b_end;

		for (b = 0; b < level.cluster_count; b++)
		{
			if (!s1step.clusters[b].held)
				continue;
			b_end = level.clusters[b].first_chunk + level.clusters[b].chunk_count;
			if (b_end > (unsigned int)level.chunk_count)
				b_end = (unsigned int)level.chunk_count;
			for (m = level.clusters[b].first_chunk; m < b_end; m++)
			{
				if (!level.span_list[m])
					continue;
				for (k = cluster->first_chunk; k < end; k++)
					if (level.chunks[k].material == level.chunks[m].material)
						break;
				if (k < end)
					s1readers_rehomed += s1readers_home(m, 1);
			}
		}
	}
}

/* cluster c's kept span copied into a page run and placed there; no run free:
 * the least recently in the camera's PVS of the held clusters outside it is
 * evicted (for a neighbour's copy, only one outside W) and the run sought
 * again; none left: counted no room, left on the block this step. 1 copied */
/* cluster c has a span: in the pack (s1form's table) or kept in RAM */
static int s1step_has_span(long c)
{
	return s1step.form ? s1step.span_at[2 * c + 1] != 0 : level.spans[c] != NULL;
}

static int s1step_copy(long c)
{
	extern int psp_ge_level_quiet(void);
	extern void sceKernelDcacheWritebackInvalidateRange(const void *p, unsigned int size);
	struct s1step_cluster *held = &s1step.clusters[c];
	struct s1span_header header;
	char *span = NULL, *to;
	unsigned int pages, n;
	long at, b, oldest;
	int slot;

	if (held->held || held->reading || held->no_room || !s1step_has_span(c))
		return 0;
	if (s1step.form)
	{
		/* s1form (3): the pack's handle once a frame (a refusal tried again
		 * next frame); the reads in flight kept under the ring's size */
		if (s1step.open_state < 0)
			s1step.open_state = psp_s1form_open();
		if (!s1step.open_state || s1step.in_flight >= S1FORM_IN_FLIGHT)
		{
			s1step.pending = 1;
			return 0;
		}
		header.bytes = s1step.span_at[2 * c + 1];
	}
	else
	{
		span = (char *)DRAWBOX_ALIGN((unsigned int)level.spans[c]);
		memcpy(&header, span, sizeof header);
	}
	pages = (header.bytes + S1STEP_PAGE - 1) / S1STEP_PAGE;
	while ((at = pages <= S1STEP_PAGES ? s1step_run(pages) : -1) < 0)
	{
		oldest = -1;
		for (b = 0; b < level.cluster_count && pages <= S1STEP_PAGES; b++)
			if (s1step.clusters[b].held && s1step.clusters[b].want != 1 && (held->want == 1 || !s1step.clusters[b].want) &&
				(oldest < 0 || s1step.clusters[b].last < s1step.clusters[oldest].last))
				oldest = b;
		if (oldest < 0)
		{
			held->no_room = 1;
			s1step.no_room++;
			return 0;
		}
		s1step_evict(oldest);
	}
	/* pages freed this step: last frame's lists may still CALL them (lesson
	 * ge-reuse-wait), so the frame's waits are taken once, and every freed
	 * page is past them */
	if (memchr(s1step.owner + at, 2, pages))
	{
		psp_ge_level_quiet();
		s1step.quiet++;
		for (n = 0; n < S1STEP_PAGES; n++)
			if (s1step.owner[n] == 2)
				s1step.owner[n] = 0;
	}
	to = s1step.pool + (unsigned int)at * S1STEP_PAGE;
	if (s1step.form)
	{
		/* asked, placed when whole (s1form_poll); the pages' old lines out of
		 * the cache first, so none is written back over the read */
		sceKernelDcacheWritebackInvalidateRange(to, pages * S1STEP_PAGE);
		slot = s1reader_ask(s1step.span_at[2 * c], header.bytes, to, S1READER_DELTA, NULL);
		if (slot < 0)
		{
			s1step.ring_full++;
			s1step.pending = 1;
			return 0;
		}
		memset(s1step.owner + at, 1, pages);
		held->first = (unsigned short)at;
		held->pages = (unsigned short)pages;
		held->reading = 1;
		held->slot = (signed char)slot;
		s1step.in_flight++;
		s1step.asked++;
		s1step.used += pages;
		if (s1step.used > s1step.most)
			s1step.most = s1step.used;
		return 1;
	}
	memcpy(to, span, header.bytes);
	s1span_place(to, (unsigned int)to, level.span_list + level.clusters[c].first_chunk);
	s1owners_placed_at(c); /* s1-readers (6) */
	if (header.chunk_count)
		sceKernelDcacheWritebackRange(level.span_list + level.clusters[c].first_chunk,
			header.chunk_count * sizeof(unsigned int));
	memset(s1step.owner + at, 1, pages);
	held->first = (unsigned short)at;
	held->pages = (unsigned short)pages;
	held->held = 1;
	s1step.held++;
	s1step.used += pages;
	if (s1step.used > s1step.most)
		s1step.most = s1step.used;
	s1step.copied++;
	s1step.copied_bytes += header.bytes;
	return 1;
}

/* s1-step (4), each pass frame: where the camera changes cluster (stepunion's
 * test), W = PVS(c) plus PVS(n) of every portal neighbour n; held clusters
 * outside W evicted, PVS(c)'s missing copied at once, the neighbours' then
 * S1STEP_PACE a frame (the bsp's first frame: W whole) */
static void s1step_frame_step(void);

/* s1form (3): the reads done since last frame placed (header checked against
 * the table's bytes); a cut-short read's pages go free, counted, and the
 * cluster stays on the block */
static void s1form_poll(void)
{
	long b;

	for (b = 0; b < level.cluster_count && s1step.in_flight; b++)
	{
		struct s1step_cluster *held = &s1step.clusters[b];
		struct s1span_header header;
		char *to;
		int state;

		if (!held->reading || !(state = s1reader_slot_state(held->slot)))
			continue;
		held->reading = 0;
		s1step.in_flight--;
		to = s1step.pool + (unsigned int)held->first * S1STEP_PAGE;
		memcpy(&header, to, sizeof header);
		if (state < 0 || header.bytes != s1step.span_at[2 * b + 1])
		{
			s1step.read_failed++;
			memset(s1step.owner + held->first, 0, held->pages);
			s1step.used -= held->pages;
			continue;
		}
		s1span_place(to, (unsigned int)to, level.span_list + level.clusters[b].first_chunk);
		s1owners_placed_at(b); /* s1-readers (6) */
		if (header.chunk_count)
			sceKernelDcacheWritebackRange(level.span_list + level.clusters[b].first_chunk,
				header.chunk_count * sizeof(unsigned int));
		held->held = 1;
		s1step.held++;
		s1step.copied++;
		s1step.copied_bytes += header.bytes;
	}
}

/* s1form-emu2 (foreman 04:4x): a camera-PVS cluster (want 1) not yet placed
 * drew from the block for a frame (late: d40 shot 3, 51 px vs off; placed at
 * once, 0 px), so this frame waits for its reads and places them: the reads
 * the ring or a cut-short read held back are asked again, at most 8 rounds;
 * a refused open leaves it late (counted), as before */
static void s1form_settle(void)
{
	int round;
	long b;

	for (round = 0; round < 8; round++)
	{
		int waiting = 0;

		for (b = 0; b < level.cluster_count && !waiting; b++)
			waiting = s1step.clusters[b].want == 1 && !s1step.clusters[b].held && !s1step.clusters[b].no_room &&
				s1step_has_span(b);
		if (!waiting)
			return;
		for (b = 0; b < level.cluster_count; b++)
			if (s1step.clusters[b].want == 1)
				s1step_copy(b);
		if (!s1step.open_state || !s1step.in_flight)
			return;
		{
			unsigned int at = sceKernelGetSystemTimeLow();

			psp_s1form_wait_idle();
			/* s1f-blockdel: a late cluster has only this wait, no block */
			if (!level.block)
			{
				s1step.gone_waits++;
				s1step.gone_wait_us += sceKernelGetSystemTimeLow() - at;
			}
		}
		s1form_poll();
		s1step.settled++;
	}
}

static void s1step_frame(void)
{
	if (!s1step.form)
	{
		s1step_frame_step();
		return;
	}
	s1step.open_state = -1;
	if (s1step.in_flight)
		s1form_poll();
	s1fetch_frame();
	s1step_frame_step();
	s1form_settle();
	/* (4): the handle let go once nothing is in flight or waiting */
	if (!s1step.in_flight && !s1step.pending && !s1fetch_reading())
		psp_s1form_close();
}

static void s1step_frame_step(void)
{
	long camera = psp_stepunion_cluster(), b, limit = S1STEP_PACE;
	unsigned int i;
	int pass;

	if (camera >= 0 && camera < level.cluster_count && camera != s1step.camera)
	{
		if (s1step.camera < 0)
			limit = level.cluster_count;
		else
			s1step.steps++;
		s1step.camera = camera;
		for (b = 0; b < level.cluster_count; b++)
		{
			struct s1step_cluster *held = &s1step.clusters[b];

			held->want = 0;
			held->no_room = 0;
			if (scenario_test_pvs((short)camera, (short)b))
			{
				held->want = 1;
				held->last = pass_counts.frames;
				continue;
			}
			for (i = s1step.neighbour_at[camera]; i < s1step.neighbour_at[camera + 1]; i++)
				if (scenario_test_pvs(s1step.neighbours[i], (short)b))
				{
					held->want = 2;
					break;
				}
		}
		for (b = 0; b < level.cluster_count; b++)
			if (s1step.clusters[b].held && !s1step.clusters[b].want)
				s1step_evict(b);
		for (b = 0; b < level.cluster_count; b++)
			if (s1step.clusters[b].want == 1)
				s1step_copy(b);
		s1step.pending = 1;
	}
	if (!s1step.pending)
		return;
	s1step.pending = 0;
	/* s1form: first the camera's PVS that the ring or the handle held back
	 * (not paced), then the neighbours' as before */
	for (pass = s1step.form ? 1 : 2; pass <= 2; pass++)
		for (b = 0; b < level.cluster_count; b++)
		{
			struct s1step_cluster const *held = &s1step.clusters[b];

			if (held->want != pass || held->held || held->reading || held->no_room || !s1step_has_span(b))
				continue;
			if (pass == 2 && limit-- <= 0)
			{
				s1step.pending = 1;
				break;
			}
			s1step_copy(b);
		}
}

/* s1-block (3): the records' KB, the pool's most held (the map's so far) and
 * the block's KB; after a bsp's bake and with each s1step line, the last of them
 * before the bsp's frees */
static void s1block_line(void)
{
	if (level.records_bytes)
		platform_log("s1block: bsp %d records KB %u pool most KB %lu block KB %u", (int)level.bsp_index,
			(level.records_bytes + 1023u) / 1024, s1step.most * (S1STEP_PAGE / 1024), (level.bytes + 1023u) / 1024);
	/* s1f-blockdel: the three that must fit beside each other at 32 MB */
	if (level.records_bytes && s1blockdel_on())
		platform_log("s1blockdel: bsp %d home KB %u pool most KB %lu records KB %u", (int)level.bsp_index,
			(unsigned int)((level.home_bytes + 1023u) / 1024), s1step.most * (S1STEP_PAGE / 1024),
			(level.records_bytes + 1023u) / 1024);
}

/* s1-step (5): the line, every 300 pass frames and before the frees */
static void s1step_line(void)
{
	unsigned int at, run = 0, largest = 0;

	s1block_line();

	for (at = 0; at < S1STEP_PAGES; at++)
	{
		run = s1step.owner[at] == 1 ? 0 : run + 1;
		if (run > largest)
			largest = run;
	}
	platform_log("s1step: bsp %d frames %lu steps %lu held %lu KB %u pages free %u largest run %u copied %lu KB %lu "
		"evicted %lu quiet waits %lu late %lu no room %lu pool most KB %lu", (int)level.bsp_index, pass_counts.frames,
		s1step.steps, s1step.held, s1step.used * (S1STEP_PAGE / 1024), (unsigned int)S1STEP_PAGES - s1step.used,
		largest, s1step.copied, s1step.copied_bytes / 1024, s1step.evicted, s1step.quiet, s1step.late, s1step.no_room,
		s1step.most * (S1STEP_PAGE / 1024));
	if (psp_s1form_on())
	{
		unsigned int opens, refused, us, worst;

		psp_s1form_counts(&opens, &refused, &us, &worst);
		platform_log("s1form: bsp %d frames %lu asked %lu in flight %u read failed %lu ring full %lu late %lu settled %lu opens %u "
			"refused %u open us %u worst %u pool most KB %lu late waits %lu us %lu", (int)level.bsp_index,
			pass_counts.frames, s1step.asked, s1step.in_flight, s1step.read_failed, s1step.ring_full, s1step.late,
			s1step.settled, opens, refused, opens ? us / opens : 0, worst, s1step.most * (S1STEP_PAGE / 1024),
			s1step.gone_waits, s1step.gone_wait_us);
	}
}

/* s1form (1), the bake's writer (lead 02:4x, writer B): the bsp's spans from
 * the pack if it holds them (no bake), else baked (s1span_print) and written,
 * and either way only each cluster's {offset, bytes} kept, the spans freed.
 * 0: not this form (the caller bakes as before); 1: done, the step reads the
 * pack (s1step.form), or the spans stay in RAM if the pack failed */
/* s1f-fetch (1), keep word "s1fetch" (with s1pack, s1ground): bsp's section
 * takes the ground's two spans after its clusters */
static int s1fetch_extra(short bsp_index, long clusters)
{
	return psp_keep("s1fetch") && psp_keep("s1pack") && psp_keep("s1ground") && psp_keep("s1span") &&
		psp_s1form_on() && psp_keep("s1draw") && psp_keep("s1step") && clusters > 0 &&
		(unsigned int)bsp_index < S1PACK_BSPS;
}

/* s1f-cells: material k's pack read (raw) to ground_add, every vertex with the
 * light lookups' words at their offsets (vertex_words: the normal at 12,
 * radiosity at the lightmap part's 0; drawbox_level_get_texcoords: base uv at
 * stride - 8, lightmap uv shorts at the lightmap part's 4; unlit 0s);
 * ground_add keeps the class */
static void ground_add_material(long k, char const *raw, unsigned int stride, long count, int lit)
{
	unsigned int uv_at = (stride - 8) / 4;
	long i;

	for (i = 0; i < count; i++)
	{
		float n[3];
		float const *vertex = (float const *)(raw + stride * i);
		unsigned int lightmap_words[2] = {0u, 0u};

		unpack_normal(((unsigned int const *)vertex)[3], n);
		if (lit)
			memcpy(lightmap_words, raw + stride * count + 8 * i, 8);
		ground_add(k, i, vertex[0], vertex[1], n[2], ((unsigned int const *)vertex)[3], lightmap_words[0],
			vertex + uv_at, lightmap_words[1]);
		ground_bake_normal(k, n[2], lit); /* s1-notup: returns at once without its word */
	}
}

/* the streamed cells' entries in the pack, written ahead of the bsp's section */
static struct { int bsp_at; /* bsp + 1, 0 none */ unsigned int entries_at; } s1cells;

/* does the pool loop pool this material: its own steps up to the fit, on its
 * pack read (base and bake vertices in scratch, d1-wide's wider steps) */
static int s1fetch_pools(unsigned int address, char const *raw, unsigned int stride, long count, float *scratch)
{
	const float *added_vertices = NULL;
	long added = (long)psp_ge_bake_vertices(address, (unsigned int)count, &added_vertices), all = count + added, i;
	float low[3] = {1e30f, 1e30f, 1e30f}, high[3] = {-1e30f, -1e30f, -1e30f};
	float origin[3], uv_scale[2], step = DRAWBOX_COMPACT_STEP;
	unsigned int uv_at = (stride - 8) / 4;
	int axis, fitted;

	for (i = 0; i < count; i++)
	{
		float const *vertex = (float const *)(raw + stride * i);
		float *b = scratch + 5 * i;

		b[0] = vertex[uv_at]; b[1] = vertex[uv_at + 1];
		b[2] = vertex[0]; b[3] = vertex[1]; b[4] = vertex[2];
		for (axis = 0; axis < 3; axis++)
		{
			if (b[2 + axis] < low[axis]) low[axis] = b[2 + axis];
			if (b[2 + axis] > high[axis]) high[axis] = b[2 + axis];
		}
	}
	for (i = 0; i < added; i++)
	{
		float const *a = added_vertices + 8 * i;
		float *b = scratch + 5 * (count + i);

		b[0] = a[3]; b[1] = a[4];
		b[2] = a[0]; b[3] = a[1]; b[4] = a[2];
	}
	while (!(fitted = psp_ge_compact_fit(low, high, scratch, (int)all, origin, uv_scale, step)) &&
		!psp_keep("d1nowidestep") && step < DRAWBOX_COMPACT_STEP * 64.0f)
		step *= 2.0f;
	if (psp_keep("d1widefloat") && step > DRAWBOX_COMPACT_STEP)
		fitted = 0;
	return fitted;
}

/* s1f-fetch (5) (lead 2026-12-10 04:5x): the bsp's cells, before its block is
 * placed, from scratch off the heap that is given back before it: a pass over
 * the pooled materials' pack vertices for the box, one for the ranges, then one
 * a leaf range, its entries written to the pack as it completes. Nothing on a
 * pack hit (the load reads the pack's) */
static void s1fetch_cells_bake(struct structure_bsp *bsp, short bsp_index, long materials, long most, long most_all)
{
	struct structure_lightmap *lightmap;
	struct structure_material *material;
	long lightmap_index, material_index, k, index_leaves;
	unsigned int stride = psp_geo_level_stride(), at = 0, start;
	unsigned int pack_size = (unsigned int)most * (stride + 8u);
	unsigned int scratch_size = (unsigned int)most_all * 2 * DRAWBOX_GE_VERTEX_BYTES;
	void const *index;
	unsigned int index_bytes, entry_bytes;
	unsigned long refused;
	char *raw;
	float *scratch;

	s1cells.bsp_at = 0;
	if (most <= 0 || most_all <= 0 || materials <= 0)
		return;
	psp_s1form_wait_idle();
	if (!psp_s1form_open() || s1pack_spans((unsigned int)bsp_index) == (unsigned int)bsp->clusters.count + 2)
		return;
	start = sceKernelGetSystemTimeLow();
	raw = (char *)malloc(pack_size);
	scratch = (float *)malloc(scratch_size);
	if (!raw || !scratch)
		platform_log("s1ground: bsp %d: no memory for the cells' read, %u bytes, skipped", (int)bsp_index,
			pack_size + scratch_size);
	else if (s1pack_ahead_begin(&at) &&
		ground_stream_begin((int)bsp_index, materials, pack_size + scratch_size, s1pack_ahead_put))
	{
		int first = 1;

		while (ground_stream_pass())
		{
			FOR_EACH_MATERIAL(bsp, k, material)
			{
				int lit;
				unsigned int address, bytes;
				long count = material->vertices.count;

				if (!ground_stream_wants(k))
					continue;
				address = material_address(material, &lit);
				bytes = (unsigned int)count * (stride + (lit ? 8u : 0u));
				if (!address || psp_geo_pack_read(address, raw, bytes) != (int)bytes)
					continue;
				/* (only the first pass asks: a material that gave it nothing
				 * isn't wanted again) */
				if (first && !s1fetch_pools(address, raw, stride, count, scratch))
					continue;
				ground_add_material(k, raw, stride, count, lit);
			}
			first = 0;
		}
		if (ground_stream_spans((int)bsp_index, &index, &index_bytes, &entry_bytes, &refused) && s1pack_ahead_end())
		{
			s1cells.bsp_at = bsp_index + 1;
			s1cells.entries_at = at;
			index_leaves = (long)(index_bytes - 16) / 6;
			platform_log("s1fetch: bsp %d cells streamed ms %u leaves %ld entries KB %u", (int)bsp_index,
				(sceKernelGetSystemTimeLow() - start) / 1000, index_leaves, (entry_bytes + 1023) / 1024);
		}
	}
	DRAWBOX_FREE(raw);
	DRAWBOX_FREE(scratch);
}

/* the sum line's: over the index's leaves, then the entries read back from the
 * pack; 0 when they can't be */
static unsigned int s1fetch_sum(void const *index, unsigned int index_bytes, unsigned int at, unsigned int bytes)
{
	unsigned int h = ground_sum(GROUND_SUM_START, index, index_bytes - 16);
	void *piece = malloc(4096);

	if (!piece)
		return 0;
	while (bytes)
	{
		unsigned int n = bytes < 4096 ? bytes : 4096;

		if (!s1pack_read(at, n, piece))
		{
			h = 0;
			break;
		}
		h = ground_sum(h, piece, n);
		at += n;
		bytes -= n;
	}
	free(piece);
	return h;
}

/* the tables s1span_print would make, empty: nothing placed till the step (a
 * pack hit's, and s1span_stream's). 0: no memory, logged */
static int s1form_tables_empty(short bsp_index, unsigned int count)
{
	level.spans = (char **)malloc(count * sizeof(char *));
	level.span_list = (unsigned int *)malloc((unsigned int)level.chunk_count * sizeof(unsigned int));
	if (!level.spans || !level.span_list)
	{
		DRAWBOX_FREE(level.spans);
		DRAWBOX_FREE(level.span_list);
		level.spans = NULL;
		level.span_list = NULL;
		platform_log("s1form: bsp %d: no memory for the span tables", (int)bsp_index);
		return 0;
	}
	memset(level.spans, 0, count * sizeof(char *));
	memset(level.span_list, 0, (unsigned int)level.chunk_count * sizeof(unsigned int));
	s1draw_counts.kept = count * sizeof(char *) + (unsigned int)level.chunk_count * sizeof(unsigned int);
	s1draw_counts.no_memory = 0;
	s1block_parts_take(bsp_index);
	sceKernelDcacheWritebackRange(level.span_list, (unsigned int)level.chunk_count * sizeof(unsigned int));
	sceKernelDcacheWritebackRange(&level, sizeof(level));
	return 1;
}

/* s1f-fetch (1): the two extra clusters' spans[] and sizes[] at count and
 * count + 1. s1fetch_cells_bake ran before the block: the entries are in the
 * pack already (placed ahead), the index in the heap. keep: s1cells stays
 * this bsp's, for a fallback's second call */
static void s1form_cells(short bsp_index, unsigned int count, void const **spans, unsigned int *sizes, int keep)
{
	unsigned long refused = 0;
	unsigned int index_bytes = 0, entry_bytes = 0;
	void const *index = NULL;

	spans[count] = spans[count + 1] = NULL;
	sizes[count] = sizes[count + 1] = 0;
	if (s1cells.bsp_at == bsp_index + 1 &&
		ground_stream_spans((int)bsp_index, &index, &index_bytes, &entry_bytes, &refused))
	{
		spans[count] = index;
		sizes[count] = index_bytes;
		sizes[count + 1] = entry_bytes;
		platform_log("s1fetch: bsp %d written index KB %u entries KB %u leaves %u refused %lu sum %08x",
			(int)bsp_index, (index_bytes + 1023) / 1024, (entry_bytes + 1023) / 1024,
			(index_bytes - 16) / 6, refused, /* (16: the codes' frame) */
			s1fetch_sum(index, index_bytes, s1cells.entries_at, entry_bytes));
		s1pack_place(count + 1, s1cells.entries_at, entry_bytes);
	}
	else
		platform_log("s1fetch: bsp %d no cells", (int)bsp_index);
	if (!keep)
		s1cells.bsp_at = 0;
}

static int s1form_bake(short bsp_index, unsigned int bake_start)
{
	unsigned int c, count = (unsigned int)level.cluster_count, offset, bytes, written = 0, span_ms = 0;
	unsigned int bsp = (unsigned int)bsp_index;
	int hit;
	/* s1f-fetch (1): the ground's index and entries spans after the clusters;
	 * a slot of the other count is rebaked */
	unsigned int extra = s1fetch_extra(bsp_index, level.cluster_count) ? 2 : 0;

	if (!psp_s1form_on() || !psp_keep("s1draw") || !psp_keep("s1step") || level.cluster_count <= 0 ||
		bsp >= S1PACK_BSPS)
		return 0;
	/* the pack's main-thread calls only while the reader is idle */
	psp_s1form_wait_idle();
	if (!psp_s1form_open())
	{
		platform_log("s1form: bsp %d: the pack wouldn't open, baked to RAM", (int)bsp_index);
		return 0;
	}
	hit = s1pack_spans(bsp) == count + extra;
	/* s1form-emu6 (round 6: a10's picture after a reload differs from off,
	 * H1 the fog CALL out). Each word changes only what a pack hit does:
	 * "s1formbake" the hit is ignored, spans baked to RAM and copied as off
	 * does (pack and reader still open); "s1formprint" spans baked, then freed
	 * as a first load's, still read from the pack; "s1formwait" the load takes
	 * the bake's time (spans bytes / 10 us), nothing else; "s1formhold" RAM
	 * the size of off's kept spans held, never read */
	if (hit && psp_keep("s1formbake"))
	{
		s1span_print(bsp_index);
		platform_log("s1form: bsp %d in the pack, rebaked to RAM (s1formbake)", (int)bsp_index);
		return 1;
	}
	if (hit && psp_keep("s1formprint"))
	{
		s1span_print(bsp_index);
		if (!level.spans)
			return 1;
		platform_log("s1form: bsp %d in the pack, spans baked and dropped (s1formprint)", (int)bsp_index);
	}
	else if (hit)
	{
		if (!s1form_tables_empty(bsp_index, count))
			return 1;
	}
	else
	{
		void const **spans;
		unsigned int *sizes, at = sceKernelGetSystemTimeLow();
		int streamed = 0;

		/* s1f-streamwrite: each span written to the pack as it is built, never
		 * all in RAM; a failed stream falls back to the path below */
		if (psp_keep("s1blockdel"))
		{
			spans = (void const **)malloc((count + extra) * sizeof(void *));
			sizes = (unsigned int *)malloc((count + extra) * sizeof(unsigned int));
			if (!spans || !sizes)
				platform_log("s1blockdel: bsp %d stream failed at cluster 0 (no memory for %u sizes)", (int)bsp_index,
					count + extra);
			else if (!s1form_tables_empty(bsp_index, count))
				platform_log("s1blockdel: bsp %d stream failed at cluster 0 (no tables)", (int)bsp_index);
			else
			{
				memset(spans, 0, (count + extra) * sizeof(void *));
				memset(sizes, 0, (count + extra) * sizeof(unsigned int));
				if (extra)
					s1form_cells(bsp_index, count, spans, sizes, 1);
				streamed = s1span_stream(bsp_index, bsp, count, extra, spans, sizes, &written);
				if (streamed)
				{
					if (extra)
						s1cells.bsp_at = 0;
				}
				else
				{
					/* the empty tables go: s1span_print makes its own */
					DRAWBOX_FREE(level.spans);
					DRAWBOX_FREE(level.span_list);
					level.spans = NULL;
					level.span_list = NULL;
					if (level.span_parts) /* the drawbox heap stops on free(NULL) */
						DRAWBOX_FREE(level.span_parts);
					level.span_parts = NULL;
					written = 0;
				}
			}
			DRAWBOX_FREE(spans);
			DRAWBOX_FREE(sizes);
			span_ms = (sceKernelGetSystemTimeLow() - at) / 1000;
		}
		if (!streamed)
		{
			at = sceKernelGetSystemTimeLow();
			s1span_print(bsp_index);
			span_ms = (sceKernelGetSystemTimeLow() - at) / 1000;
			if (!level.spans)
				return 1;
			spans = (void const **)malloc((count + extra) * sizeof(void *));
			sizes = (unsigned int *)malloc((count + extra) * sizeof(unsigned int));
			if (spans && sizes)
			{
				if (extra)
					s1form_cells(bsp_index, count, spans, sizes, 0);
				for (c = 0; c < count; c++)
				{
					struct s1span_header header;

					spans[c] = NULL;
					sizes[c] = 0;
					if (level.spans[c])
					{
						spans[c] = (void const *)DRAWBOX_ALIGN((unsigned int)level.spans[c]);
						memcpy(&header, spans[c], sizeof header);
						sizes[c] = header.bytes;
						written += header.bytes;
					}
				}
				s1pack_write_bsp(bsp, count + extra, spans, sizes);
			}
			DRAWBOX_FREE(spans);
			DRAWBOX_FREE(sizes);
			if (s1pack_spans(bsp) != count + extra)
			{
				/* kept in RAM, the step copies as before */
				platform_log("s1form: bsp %d: not written to the pack, its spans kept in RAM", (int)bsp_index);
				return 1;
			}
		}
	}
	s1step.span_at = (unsigned int *)malloc(2 * count * sizeof(unsigned int));
	if (!s1step.span_at)
	{
		/* (a hit has no spans in RAM: every chunk draws from the block) */
		platform_log("s1form: bsp %d: no memory for the %u clusters' offsets", (int)bsp_index, count);
		return 1;
	}
	for (c = 0; c < count; c++)
	{
		if (!s1pack_span(bsp, c, &offset, &bytes))
			offset = bytes = 0;
		s1step.span_at[2 * c] = offset;
		s1step.span_at[2 * c + 1] = bytes;
		/* the RAM copy goes: the pack holds it now */
		DRAWBOX_FREE(level.spans[c]);
		level.spans[c] = NULL;
	}
	s1step.form = 1;
	s1step.in_flight = 0;
	s1draw_counts.kept = count * sizeof(char *) + (unsigned int)level.chunk_count * sizeof(unsigned int) +
		2 * count * sizeof(unsigned int);
	if (hit)
	{
		unsigned int total = 0, held = 0;

		/* s1span_print's write-back, which a hit skipped: the pass may be the
		 * ME's replay, which reads level from memory */
		sceKernelDcacheWritebackRange(&level, sizeof(level));
		for (c = 0; c < count; c++)
			total += s1step.span_at[2 * c + 1];
		/* round 7 (H11): the hit gives the main thread up once, no wait */
		if (psp_keep("s1formyield"))
		{
			extern int sceKernelDelayThread(unsigned int us);

			sceKernelDelayThread(0);
			platform_log("s1form: bsp %d yielded once (s1formyield)", (int)bsp_index);
		}
		if (psp_keep("s1formwait"))
		{
			extern int sceKernelDelayThread(unsigned int us);

			sceKernelDelayThread(total / 10);
			platform_log("s1form: bsp %d waited us %u (s1formwait)", (int)bsp_index, total / 10);
		}
		/* round 8 (H14, a race at the load): the wait at three lengths */
		{
			unsigned int ms = psp_keep("s1wait50") ? 50 : psp_keep("s1wait500") ? 500 :
				psp_keep("s1wait2000") ? 2000 : 0;

			if (ms)
			{
				extern int sceKernelDelayThread(unsigned int us);

				sceKernelDelayThread(ms * 1000);
				platform_log("s1form: bsp %d waited ms %u (s1wait)", (int)bsp_index, ms);
			}
		}
		if (psp_keep("s1formhold"))
		{
			/* (the step reads span_at, never these; s1draw_free frees them) */
			for (c = 0; c < count; c++)
				if (s1step.span_at[2 * c + 1] && (level.spans[c] = (char *)malloc(s1step.span_at[2 * c + 1] + 15)))
					held += s1step.span_at[2 * c + 1] + 15;
			platform_log("s1form: bsp %d holds KB %u (s1formhold)", (int)bsp_index, held / 1024);
		}
		platform_log("s1form: bsp %d from pack (%u clusters)", (int)bsp_index, count);
	}
	else
		platform_log("s1form: bsp %d baked ms %u (spans ms %u) written KB %u, fog calls marked %lu", (int)bsp_index,
			(sceKernelGetSystemTimeLow() - bake_start) / 1000, span_ms, written / 1024, s1span_fog_calls);
	if (extra)
	{
		/* s1f-fetch (2): the index read into the heap (sync: the pack is open
		 * and the reader idle, as above); the cells and their scratch go */
		unsigned int index_at = 0, index_bytes = 0, entries_at = 0, entries_bytes = 0;
		void *index;

		if (!s1pack_span(bsp, count, &index_at, &index_bytes) ||
			!s1pack_span(bsp, count + 1, &entries_at, &entries_bytes))
			index_bytes = 0;
		index = ground_fetch_begin((int)bsp_index, index_bytes);
		/* (3): then the camera's node before frame 1 */
		if (ground_fetch_end(index && s1pack_read(index_at, index_bytes, index), entries_at, entries_bytes))
			s1fetch_load();
	}
	return 1;
}

/* s1f-blockdel (1): whether this bake makes no block: s1form_bake will find
 * the bsp in the pack and take it from there (inside heldset's walk), and no
 * word asks for the spans or the pools to be built from one */
static int s1blockdel_hit(short bsp_index, long clusters, unsigned int records_apart)
{
	unsigned int extra;

	if (!s1blockdel_on() || !records_apart || !psp_keep("heldset") || clusters <= 0 ||
		clusters > DRAWBOX_HELDSET_CLUSTERS || !psp_s1form_on() || !psp_keep("s1draw") ||
		(unsigned int)bsp_index >= S1PACK_BSPS || psp_keep("s1formbake") || psp_keep("s1formprint") ||
		psp_keep("d1pooldump"))
		return 0;
	psp_s1form_wait_idle();
	if (!psp_s1form_open())
		return 0;
	extra = s1fetch_extra(bsp_index, clusters) ? 2 : 0;
	return s1pack_spans((unsigned int)bsp_index) == (unsigned int)clusters + extra;
}

void drawbox_level_bake(struct structure_bsp *bsp, short bsp_index)
{
	/* s1f-blockdel (1): the one pool's buffer and the one list's, used in the
	 * block's place on a pack hit, and the uv sums taken beside them */
	short *noblock_pool = NULL;
	unsigned int *noblock_list = NULL;
	float *noblock_uv = NULL;
	int no_block;
	struct structure_lightmap *lightmap;
	struct structure_material *material, **material_of = NULL;
	long lightmap_index, material_index, k, materials = 0, pooled = 0, wide = 0, unpacked = 0, most = 0, sorted = 1, drawn;
	long most_all = 0, bake_walls = 0, bake_vertices = 0, bake_unpooled = 0;
	unsigned int stride, bytes, at, vertex_bytes = 0, normal_bytes = 0, bake_bytes = 0, record_bytes, list_room = 0;
	unsigned int records_apart, records_at = 0, *record_at;
	unsigned int *keys = NULL, cull, front, *dkeys = NULL;
	long key_count = 0, slots = 0, listed = 0, dkey_count = 0;
	float *scratch = NULL;
	char *pack_bytes = NULL;
	unsigned char *bits = NULL;
	struct drawbox_walk walk;
	int lit;
	/* d1-bspsize: the whole bsp's bake time, entry to the block line, and the
	 * pools the block lays out for materials the pass doesn't draw (F4) */
	unsigned int bake_start = sceKernelGetSystemTimeLow(), undrawn_bytes = 0;
	/* d1-stepunion (D): the clock after the sort, the count, the block, the
	 * pools, the chunks and the lists */
	unsigned int part_at[6] = { 0 };
	long undrawn_materials = 0;

	/* "bakesteps" (d1bake-boot's crash at the first bake, never reached its log
	 * line, sierra-batch 47933837345): a line at each stage, a material each.
	 * The entry line comes before any other call (47943475588: every build
	 * stopped before the stage line, so it may never have been entered) */
	int steps = psp_keep("bakesteps");
	/* s1-step round 4: the pool after the block, the walk's scratch after both */
	int step_on = psp_keep("s1span") && psp_keep("s1step");
	/* fault 6: "walkleaf" walks the leaves' references as before, for an A/B
	 * side; else the subclusters' lists, the old draw's */
	int walk_leaves = psp_keep("walkleaf");
	/* d1detail-emu5 (round 5; emu4's segv moved to bake+0x1ce4 with every free
	 * guarded): one hypothesis a keep word. d1uvoff: no uv density walk;
	 * d1slotoff: no detail slots taken in the pool loop; d1nofreea / d1nofreeb:
	 * leak the frees after the pool loop / after the chunks (a side that runs
	 * names the free's group); d1freelog: a line before each of the four */
	int d1uvoff = psp_keep("d1uvoff"), d1slotoff = psp_keep("d1slotoff");
	int d1nofreea = psp_keep("d1nofreea"), d1nofreeb = psp_keep("d1nofreeb"), d1freelog = psp_keep("d1freelog");
	/* d1-wide cause 3: "d1pooldump" dumps each pool whose step grew;
	 * "d1widefloat" leaves those unpooled (the old draw, in floats), so a
	 * side with it says whether the streak is theirs */
	int d1pooldump = psp_keep("d1pooldump"), d1widefloat = psp_keep("d1widefloat");
	/* d1-wide round 13 (c): "d1nowidestep" tries no wider step, so a too-wide
	 * material stays unpooled and the old draw takes it (a30's one) */
	int d1nowidestep = psp_keep("d1nowidestep");

	if (steps)
		platform_log("bakesteps: enter bsp %d at %08x, level %08x allocated %08x", (int)bsp_index,
			(unsigned int)bsp, (unsigned int)&level, (unsigned int)level.allocated);
	/* "nobake" (d1bake-boot 47936567495: the on runs died at 1 s with no
	 * bakesteps line): the unit linked, the bake never run */
	if (psp_keep("nobake"))
		return;
	stride = psp_geo_level_stride();
	if (steps)
		platform_log("bakesteps: stride %u; releasing", stride);
	/* d1-bspbake: the last bsp's contents go, its block is held for this one */
	drawbox_level_release();
	if (s1blockdel_on())
		s1blockdel_room_sample(1);
	heldset_on = 0;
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
	dkeys = materials > 0 ? (unsigned int *)malloc(materials * 6 * sizeof(*dkeys)) : NULL;
	if ((materials > 0 && (!material_of || !keys || !dkeys)) || !bits)
	{
		platform_log("drawbox level: bsp %d: no memory for the walk", (int)bsp_index);
		DRAWBOX_FREE(material_of);
		DRAWBOX_FREE(bits);
		DRAWBOX_FREE(keys);
		DRAWBOX_FREE(dkeys);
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
		/* d1-detail (a): the detail slots' room, the distinct (key, u, v) */
		for (p = 0; p < 2; p++)
		{
			unsigned int triple[3];

			if (!state.detail_key[p])
				continue;
			triple[0] = state.detail_key[p];
			memcpy(&triple[1], &state.detail_scale[p][0], 4);
			memcpy(&triple[2], &state.detail_scale[p][1], 4);
			for (q = 0; q < dkey_count; q++)
				if (dkeys[3 * q] == triple[0] && dkeys[3 * q + 1] == triple[1] && dkeys[3 * q + 2] == triple[2])
					break;
			if (q == dkey_count)
			{
				dkeys[3 * dkey_count] = triple[0];
				dkeys[3 * dkey_count + 1] = triple[1];
				dkeys[3 * dkey_count + 2] = triple[2];
				dkey_count++;
			}
		}
	}
	DRAWBOX_FREE(keys);
	DRAWBOX_FREE(dkeys);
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
	part_at[0] = sceKernelGetSystemTimeLow();
	if (steps)
		platform_log("bakesteps: %ld materials, %ld slots, sorted %ld", materials, slots, sorted);
	if (sorted)
		walk_chunks(bsp, material_of, materials, bits, 0, walk_leaves, &walk);
	else
		memset(&walk, 0, sizeof(walk));
	part_at[1] = sceKernelGetSystemTimeLow();
	if (steps)
	{
		platform_log("bakesteps: counted %ld chunks, %u indices", walk.chunks, walk.indices);
		walk_compare(bsp, bits, walk_leaves);
	}
	record_bytes = DRAWBOX_ALIGN(materials * sizeof(struct drawbox_material)) +
		DRAWBOX_ALIGN(bsp->clusters.count * sizeof(struct drawbox_cluster)) +
		DRAWBOX_ALIGN(walk.chunks * sizeof(struct drawbox_chunk)) +
		DRAWBOX_ALIGN(walk.chunks * DRAWBOX_BOX_SHORTS * sizeof(short)) + materials * DRAWBOX_MATRIX_WORDS * 4 +
		DRAWBOX_ALIGN(slots * DRAWBOX_SLOT_KEY_WORDS * 4) + slots * DRAWBOX_SLOT_WORDS * 4 + DRAWBOX_FOG_ROOM +
		DRAWBOX_ALIGN(dkey_count * DRAWBOX_DETAIL_KEY_WORDS * 4) + dkey_count * DRAWBOX_DETAIL_SLOT_WORDS * 4 +
		DRAWBOX_ALIGN(materials * sizeof(unsigned short));
	/* the lists' room (d1-heapA): list_words_exact a chunk, summed by the
	 * counting walk; a chunk whose material won't pool (not in the pack, or
	 * too wide) is counted and writes none */
	list_room = walk.list_words;
	/* s1-block (3): under "s1block" the records are their own area, not in
	 * the block's bytes */
	records_apart = psp_keep("s1block") ? record_bytes : 0;
	bytes = record_bytes - records_apart + DRAWBOX_ALIGN(walk.indices * sizeof(unsigned short)) +
		DRAWBOX_ALIGN(list_room * 4);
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
	{
		/* d1-pass fault 4: the GE's 768 KB display list before this block, or
		 * c20's block leaves no run that long and the list comes back NULL */
		extern void psp_ge_display_list_take(void);

		psp_ge_display_list_take();
	}
	no_block = s1blockdel_hit(bsp_index, bsp->clusters.count, records_apart);
	{
		/* d1-bspbake (lead 21:5x): the held block reused when this bsp fits
		 * it, else freed and asked again (a grow). Last frame's lists CALL
		 * into it, so before it is written the frame end's waits are taken
		 * early (psp_ge_level_quiet: the frame out with the ME collected,
		 * the shown list settled) */
		extern int psp_ge_level_quiet(void);
		const char *how = "new";
		int waited = 0;

		/* s1-step round 4 (s1step_heap): the walk's scratch (material_of,
		 * bits) is let go before the block and taken again after it and the
		 * pool, so it never sits between them; bits is cleared per cluster
		 * (cluster_bits), material_of is refilled below */
		if (step_on)
		{
			DRAWBOX_FREE(material_of);
			DRAWBOX_FREE(bits);
			material_of = NULL;
			bits = NULL;
		}
		/* (s1f-blockdel holds no block: the records the GE read are enough) */
		if (level.allocated || s1step.pool_raw || level.records_allocated)
			waited = psp_ge_level_quiet();
		/* s1-block (3): the records are held as the block is; they go before
		 * a block is made or grown, so the two free as one hole */
		if (level.records_allocated && (!level.allocated || bytes + 15u > level.capacity ||
			records_apart + 15u > level.records_capacity))
		{
			DRAWBOX_FREE(level.records_allocated);
			level.records_allocated = NULL;
			level.records_capacity = 0;
		}
		if (no_block)
		{
			/* s1f-blockdel: one held from the last bsp goes, past the quiet */
			how = "none (pack hit)";
			DRAWBOX_FREE(level.allocated);
			level.allocated = NULL;
			level.capacity = 0;
		}
		else if (level.allocated)
		{
			if (bytes + 15u <= level.capacity)
				how = "held";
			else
			{
				how = "grew";
				DRAWBOX_FREE(level.allocated);
				level.allocated = NULL;
				level.capacity = 0;
			}
		}
		/* s1-step fix (s1step_emu, a10 bsp 6: the 1440 KB pool from bsp 0
		 * stayed on the heap through the 2.6 MB grow): the pool goes before a
		 * block is made or grown, past the GE's quiet above, and
		 * s1step_pool_take takes it again straight after the block (round
		 * 4), so the two free as one hole; its counts stay the map's */
		if (s1step.pool_raw && !level.allocated)
		{
			DRAWBOX_FREE(s1step.pool_raw);
			s1step.pool_raw = s1step.pool = NULL;
			s1step.owner = NULL;
			platform_log("s1step: bsp %d: pool freed before the block", (int)bsp_index);
		}
		/* s1f-fetch (5): the ground cells first, their scratch given back
		 * before the block is placed */
		if (s1fetch_extra(bsp_index, bsp->clusters.count))
			s1fetch_cells_bake(bsp, bsp_index, materials, most, most_all);
		if (!level.allocated && !no_block)
		{
			level.allocated = malloc(bytes + 15);
			level.capacity = level.allocated ? bytes + 15u : 0;
		}
		level.block = level.allocated ? (char *)(((unsigned int)level.allocated + 15u) & ~15u) : NULL;
		platform_log("drawbox level: bsp %d: block %s %u of %u%s", (int)bsp_index, how, no_block ? 0u : bytes + 15u,
			level.capacity, waited ? " (GE waited)" : "");
		/* s1f-blockdel takes the pool once the block is gone (s1blockdel_free) */
		if (step_on && !s1blockdel_on())
			s1step_pool_take(bsp_index);
		/* after the pool, which stays straight after the block */
		if (records_apart && !level.records_allocated)
		{
			level.records_allocated = malloc(records_apart + 15);
			level.records_capacity = level.records_allocated ? records_apart + 15u : 0;
		}
		if (step_on)
		{
			material_of = materials > 0 ? (struct structure_material **)malloc(materials * sizeof(*material_of)) : NULL;
			bits = (unsigned char *)malloc(bsp->surfaces.count / 8 + 1);
			if (material_of)
			{
				memset(material_of, 0, materials * sizeof(*material_of));
				FOR_EACH_MATERIAL(bsp, k, material)
					material_of[k] = material;
			}
		}
	}
	scratch = most_all > 0 ? (float *)malloc(most_all * 2 * DRAWBOX_GE_VERTEX_BYTES) : NULL;
	/* d1-pool: the pack's bytes come in by a synchronous read into one reusable
	 * buffer, the largest material's count * (stride + 8); psp_geo_lock, the
	 * streaming cache, read at most SYNC_FRAME_BUDGET a frame and gave NULL on
	 * a miss (b30 pooled 16 of 117 at d1bake-emu) */
	pack_bytes = most > 0 ? (char *)malloc((unsigned int)most * (stride + 8u)) : NULL;
	if (no_block)
	{
		/* (the largest pool, its lightmap's half after it) */
		s1noblock.indices = (unsigned short *)malloc((unsigned int)walk.indices * 2u + 16u);
		noblock_pool = (short *)malloc(DRAWBOX_ALIGN(most_all * DRAWBOX_COMPACT_BYTES) * 2 + 16u);
	}
	part_at[2] = sceKernelGetSystemTimeLow();
	if (s1blockdel_on())
		s1blockdel_room_sample(0);
	if (steps)
		platform_log("bakesteps: block %u bytes at %08x, scratch %ld vertices at %08x, pack bytes %08x", bytes,
			(unsigned int)level.block, most_all, (unsigned int)scratch, (unsigned int)pack_bytes);
	level.records = !records_apart ? level.block :
		level.records_allocated ? (char *)(((unsigned int)level.records_allocated + 15u) & ~15u) : NULL;
	if ((!level.block && !no_block) || (no_block && (!s1noblock.indices || !noblock_pool)) || !level.records ||
		(most > 0 && (!scratch || !pack_bytes)) || (step_on && ((materials > 0 && !material_of) || !bits)))
	{
		platform_log("drawbox level: bsp %d: no memory for %u bytes (block %s, records %u %s, scratch %s, pack %s)",
			(int)bsp_index, bytes, no_block ? (s1noblock.indices && noblock_pool ? "none" : "none, buffers FAILED") :
			level.block ? "ok" : "FAILED", records_apart, level.records ? "ok" : "FAILED",
			most > 0 && !scratch ? "FAILED" : "ok", most > 0 && !pack_bytes ? "FAILED" : "ok");
		s1noblock_drop();
		DRAWBOX_FREE(noblock_pool);
		DRAWBOX_FREE(pack_bytes);
		DRAWBOX_FREE(scratch);
		DRAWBOX_FREE(material_of);
		DRAWBOX_FREE(bits);
		drawbox_level_free();
		return;
	}
	level.bytes = bytes;
	level.bsp_index = bsp_index;
	level.records_bytes = records_apart;
	/* the records' cursor: their own area's, or the block's (the old layout,
	 * the indices between the boxes and the matrices) */
	at = 0;
	record_at = records_apart ? &records_at : &at;
	level.materials = (struct drawbox_material *)level.records;
	level.material_count = materials;
	*record_at = DRAWBOX_ALIGN(materials * sizeof(struct drawbox_material));
	level.clusters = (struct drawbox_cluster *)(level.records + *record_at);
	level.cluster_count = bsp->clusters.count;
	*record_at += DRAWBOX_ALIGN(bsp->clusters.count * sizeof(struct drawbox_cluster));
	level.chunks = (struct drawbox_chunk *)(level.records + *record_at);
	level.chunk_count = walk.chunks;
	*record_at += DRAWBOX_ALIGN(walk.chunks * sizeof(struct drawbox_chunk));
	level.boxes = (short *)(level.records + *record_at);
	*record_at += DRAWBOX_ALIGN(walk.chunks * DRAWBOX_BOX_SHORTS * sizeof(short));
	s1noblock.at = at;
	level.indices = no_block ? s1noblock.indices : (unsigned short *)(level.block + at);
	level.index_count = walk.indices;
	at += DRAWBOX_ALIGN(walk.indices * sizeof(unsigned short));
	level.matrices = (unsigned int *)(level.records + *record_at);
	*record_at += materials * DRAWBOX_MATRIX_WORDS * 4;
	level.slot_keys = (unsigned int *)(level.records + *record_at);
	*record_at += DRAWBOX_ALIGN(slots * DRAWBOX_SLOT_KEY_WORDS * 4);
	level.slots = (unsigned int *)(level.records + *record_at);
	level.slot_room = slots;
	*record_at += slots * DRAWBOX_SLOT_WORDS * 4;
	level.detail_keys = (unsigned int *)(level.records + *record_at);
	*record_at += DRAWBOX_ALIGN(dkey_count * DRAWBOX_DETAIL_KEY_WORDS * 4);
	level.detail_slots = (unsigned int *)(level.records + *record_at);
	level.detail_room = dkey_count;
	*record_at += dkey_count * DRAWBOX_DETAIL_SLOT_WORDS * 4;
	/* the fog slot's own line: written here, then out of this CPU's cache
	 * (written back and dropped), so only the uncached view touches it after */
	level.fog_slot = (unsigned int *)(((unsigned int)(level.records + *record_at) + 63u) & ~63u);
	level.fog_slot[0] = GE_CMD(GE_RET, 0);
	level.fog_slot[1] = level.fog_slot[2] = level.fog_slot[3] = 0;
	sceKernelDcacheWritebackInvalidateRange(level.fog_slot, 64);
	*record_at += DRAWBOX_FOG_ROOM;
	level.order = (unsigned short *)(level.records + *record_at);
	*record_at += DRAWBOX_ALIGN(materials * sizeof(unsigned short));
	s1noblock.lists_at = at;
	level.lists = no_block ? NULL : (unsigned int *)(level.block + at);
	level.list_room = list_room;
	at += DRAWBOX_ALIGN(list_room * 4);
	if (psp_keep("groundcount"))
		groundcount_begin(bsp, materials);
	/* (with s1fetch the cells were streamed above) */
	if (psp_keep("s1ground") && !s1fetch_extra(bsp_index, bsp->clusters.count))
	{
		ground_begin((int)bsp_index, materials);
		if (psp_keep("s1notup"))
			ground_notup_begin();
	}
	if (no_block)
	{
		/* s1f-blockdel: the chunks before the pools, so each pool's boxes and
		 * uv sums are taken while it is in the buffer (their materials' words
		 * are copied in after the pools) */
		if (sorted)
			walk_chunks(bsp, material_of, materials, bits, 1, walk_leaves, &walk);
		else
			memset(level.clusters, 0, level.cluster_count * sizeof(struct drawbox_cluster));
		for (k = 0; k < level.chunk_count; k++)
			chunk_box_empty(k);
		if (!d1uvoff)
			noblock_uv = uv_density_begin(sorted);
	}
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
		int got, fitted;

		/* d1-bakepool: as level_stream_get, the wall's bake vertices after
		 * the material's own (indices count..all-1, the pieces' indices) */
		added = address ? (long)psp_ge_bake_vertices(address, (unsigned int)count, &added_vertices) : 0;
		all = count + added;
		base = scratch;
		lightmap_uv = scratch + all * 5;
		memset(pool, 0, sizeof(*pool));
		pool->base_at = pool->lightmap_at = pool->normals_at = DRAWBOX_NONE;
		pool->matrix_at = (unsigned int)((char *)(level.matrices + DRAWBOX_MATRIX_WORDS * k) - level.records);
		pool->vertex_address = address;
		pool->vertex_count = address ? count : 0;
		pool->vertex_lit = address && lit;
		if (steps)
			platform_log("bakesteps: pool %ld: %ld vertices at %08x, lit %d, at %u", k, count, address, lit, at);
		material_state(bsp, lightmap, material, address && lit, pool);
		pool->base_slot_at = slot_at(pool->base_key, 0);
		pool->lightmap_slot_at = slot_at(pool->lightmap_key, DRAWBOX_SLOT_LIGHTMAP);
		pool->detail_slot_at[0] = d1slotoff ? DRAWBOX_NONE :
			detail_slot_at(pool->detail_key[0], pool->detail_scale[0][0], pool->detail_scale[0][1]);
		pool->detail_slot_at[1] = d1slotoff ? DRAWBOX_NONE :
			detail_slot_at(pool->detail_key[1], pool->detail_scale[1][0], pool->detail_scale[1][1]);
		/* d1-pass fault 3: a step line a pool call (c20's crash after pool 281's
		 * line), with the keys (b30's untextured cliff: a base key 0 has no texture) */
		if (steps)
			platform_log("bakesteps: pool %ld state: shader %ld, base key %08x, lightmap key %08x, alpha %d, "
				"slots %u %u", k, (long)material->shader.index, pool->base_key, pool->lightmap_key,
				(int)pool->alpha_tested, pool->base_slot_at, pool->lightmap_slot_at);
		/* d1-pass fault 4 (b30's pale cliff: pools 24-27, 79-82 base key 0 with a
		 * lightmap): material_state's own inputs, to tell a shader that isn't an
		 * environment one (type at +36 not 3), one with no base map (+148 -1) and
		 * a base map whose key is 0 at the bake (looked up again here) */
		if (steps && !pool->base_key && material->shader.index != NONE)
		{
			char const *shader = (char const *)shader_definition_get(material->shader.index);

			platform_log("bakesteps: pool %ld no base: shader at %08x, type %d, base map %ld, key now %08x", k,
				(unsigned int)shader, shader ? (int)*(short const *)(shader + 36) : -1,
				shader ? *(long const *)(shader + 148) : -2L,
				shader && *(short const *)(shader + 36) == 3 ? psp_tex_bitmap_key(*(long const *)(shader + 148), 0) : 0u);
		}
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
		if (steps)
			platform_log("bakesteps: pool %ld read %d", k, got);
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
		if (steps)
			platform_log("bakesteps: pool %ld bounds %d %d %d to %d %d %d", k, (int)low[0], (int)low[1], (int)low[2],
				(int)high[0], (int)high[1], (int)high[2]);
		/* d1-wide: a refusal at the base step retries at twice, four times ...
		 * up to 64 times the base, the material's own step kept; too wide past
		 * that stays unpooled as before */
		pool->step = DRAWBOX_COMPACT_STEP;
		while (!(fitted = psp_ge_compact_fit(low, high, base, (int)all, pool->compact_origin, pool->uv_scale, pool->step)) &&
			!d1nowidestep && pool->step < DRAWBOX_COMPACT_STEP * 64.0f)
			pool->step *= 2.0f;
		if (d1widefloat && pool->step > DRAWBOX_COMPACT_STEP)
		{
			platform_log("d1widefloat: pool %ld left unpooled, step x%d", k, (int)(pool->step / DRAWBOX_COMPACT_STEP));
			fitted = 0;
		}
		if (!fitted)
		{
			pool->step = 0.0f;
			wide++;
			bake_unpooled += added;
			continue;
		}
		if (pool->step > DRAWBOX_COMPACT_STEP)
			platform_log("bakesteps: pool %ld lattice step x%d", k, (int)(pool->step / DRAWBOX_COMPACT_STEP));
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
			pool->step, no_block ? noblock_pool : (short *)(level.block + pool->base_at), !lit ? NULL :
			no_block ? (short *)((char *)noblock_pool + DRAWBOX_ALIGN(all * DRAWBOX_COMPACT_BYTES)) :
			(short *)(level.block + pool->lightmap_at));
		if (no_block && sorted)
			s1noblock_material(k, noblock_pool, noblock_uv);
		if (steps)
			platform_log("bakesteps: pool %ld encoded", k);
		if (d1pooldump && pool->step > DRAWBOX_COMPACT_STEP)
			pool_dump(k, pool, raw, stride, uv_at, count);
		vertex_bytes += DRAWBOX_ALIGN(count * DRAWBOX_COMPACT_BYTES) * (lit ? 2 : 1);
		/* d1-normals: the normals beside the pool, from the word the copy keeps
		 * (psp_ge.c's level_stream_get: ((const unsigned int *)vertex)[3]; a
		 * bake vertex's is its word 7). d1-heapB: 2 B a vertex, octahedral */
		pool->normals_at = at;
		/* (no block, no normals: the spans carry none) */
		for (i = 0; !no_block && i < count; i++)
			((unsigned short *)(level.block + at))[i] = normal_encode(((unsigned int const *)(raw + stride * i))[3]);
		if (groundcount.block)
			for (i = 0; i < count; i++)
			{
				float n[3];

				unpack_normal(((unsigned int const *)(raw + stride * i))[3], n);
				if (n[2] >= 0.7f)
					groundcount.flags[groundcount.offset[k] + i] |= DRAWBOX_GROUNDCOUNT_UP;
			}
		/* s1-ground: the raw vertex's world x, y (word 0, 1) */
		if (ground_on)
			ground_add_material(k, raw, stride, count, lit);
		for (i = 0; !no_block && i < added; i++)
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
	ground_end();
	DRAWBOX_FREE(noblock_pool);
	if (d1freelog)
		platform_log("d1detail: free a: pack_bytes %08x, scratch %08x", (unsigned int)pack_bytes, (unsigned int)scratch);
	if (!d1nofreea)
	{
		DRAWBOX_FREE(pack_bytes);
		DRAWBOX_FREE(scratch);
	}
	if (d1freelog)
		platform_log("d1detail: free a done");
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
	part_at[3] = sceKernelGetSystemTimeLow();
	if (steps)
		platform_log("bakesteps: pools done at %u: %ld pooled, %ld wide, %ld unpacked", at, pooled, wide, unpacked);
	/* the chunks after the pools: each copies its material's keys, colour and
	 * alpha test */
	if (no_block)
		for (k = 0; k < level.chunk_count; k++)
		{
			struct drawbox_chunk *chunk = &level.chunks[k];
			struct drawbox_material const *pool = &level.materials[chunk->material];

			chunk->alpha_tested = (unsigned char)pool->alpha_tested;
			chunk->base_key = pool->base_key;
			chunk->lightmap_key = pool->lightmap_key;
			chunk->color = pool->color;
		}
	else
	{
		if (sorted)
			walk_chunks(bsp, material_of, materials, bits, 1, walk_leaves, &walk);
		else
			memset(level.clusters, 0, level.cluster_count * sizeof(struct drawbox_cluster));
		chunk_boxes(sorted);
	}
	if (d1freelog)
		platform_log("d1detail: uv density in");
	if (no_block)
		uv_density_end(noblock_uv);
	else if (!d1uvoff)
		materials_uv_density(sorted);
	part_at[4] = sceKernelGetSystemTimeLow();
	if (steps)
		platform_log("bakesteps: chunks filled, %u indices", walk.indices);
	if (d1freelog)
		platform_log("d1detail: free b: material_of %08x, bits %08x", (unsigned int)material_of, (unsigned int)bits);
	if (!d1nofreeb)
	{
		DRAWBOX_FREE(material_of);
		DRAWBOX_FREE(bits);
	}
	if (d1freelog)
		platform_log("d1detail: free b done");
	/* from the origin psp_ge.c holds now (0 before its first hop); each hop
	 * after rewrites the table (drawbox_level_origin_hop) */
	drawbox_level_matrices(drawbox_level_held);
	/* the lists after the matrices and slots they CALL. Cull as the old
	 * level draw's (psp_ge.c's level_cull: "nocull" off, "cullflip" the
	 * other face, else LEVEL_FRONT, GU_CW). One cull for every material, as
	 * the old draw sets it once for the level (psp_ge.c:11584-11590). The
	 * word is sceGuFrontFace's: GU_CW sends 1 (round 4; it wrote 0 to
	 * round 3, the front faces culled: d1pfix8-emu, nocull filled them) */
	cull = psp_keep("nocull") ? 0 : 1;
	front = cull && psp_keep("cullflip") ? 0 : 1;
	bake_noalpha = psp_keep("passnoalpha");
	bake_nodepth = psp_keep("passnodepth");
	bake_nofog = psp_keep("passnofog");
	pass_nocut = psp_keep("passnocut");
	bake_nouvoff = psp_keep("d1nouvoff");
	pass_noslope = psp_keep("d1nobaseslope");
	pass_dither_det = psp_keep("d1ditherdet");
	pass_dither_sub = psp_keep("d1dithersub");
	if (no_block)
	{
		/* s1f-blockdel: each list is written over this one, for its words'
		 * count and its switch's place, which the records keep */
		unsigned int most_words = 0;

		for (k = 0; k < level.chunk_count; k++)
		{
			unsigned int words = list_words_exact(level.materials[level.chunks[k].material].lightmap_at != DRAWBOX_NONE,
				level.chunks[k].index_count);

			if (words > most_words)
				most_words = words;
		}
		noblock_list = (unsigned int *)malloc(most_words * 4 + 16);
		if (!noblock_list)
			platform_log("s1blockdel: bsp %d: no memory for a %u word list, none listed", (int)bsp_index, most_words);
	}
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
		if (level.list_words + exact <= level.list_room && (!no_block || noblock_list))
			words = bake_list(chunk, no_block ? noblock_list : level.lists + level.list_words, cull, front);
		if (words == 0)
			continue;
		if (steps && words != exact)
			platform_log("bakesteps: chunk %ld wrote %u words, counted %u", k, words, exact);
		chunk->list_at = no_block ? s1noblock.lists_at + level.list_words * 4u :
			(unsigned int)((char *)(level.lists + level.list_words) - level.block);
		chunk->list_words = (unsigned short)words;
		level.list_words += words;
		listed++;
	}
	DRAWBOX_FREE(noblock_list);
	part_at[5] = sceKernelGetSystemTimeLow();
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
	/* d1-wide round 8 (a30's streak, c20's panels): "d1matold0", "d1matold1"
	 * and "d1matold2" leave the first, middle or last third of the materials to
	 * the old draw, "d1matoldall" every one, so a side where a fault goes names
	 * its materials; "d1matlog" a line a material. Round 9: "d1matr0" to
	 * "d1matr5" leave nine materials each, 0-8 to 45-53 (a30's streak is in
	 * 0-53). Bake only */
	{
		static char const *const nine[6] = {"d1matr0", "d1matr1", "d1matr2", "d1matr3", "d1matr4", "d1matr5"};
		int old0 = psp_keep("d1matold0"), old1 = psp_keep("d1matold1"), old2 = psp_keep("d1matold2");
		int old_all = psp_keep("d1matoldall");
		int old_nine[6], any_nine = 0;
		long left = 0;

		for (k = 0; k < 6; k++)
			any_nine |= old_nine[k] = psp_keep(nine[k]);
		for (k = 0; k < level.material_count; k++)
		{
			long third = k * 3 / level.material_count;

			if (level.materials[k].drawn &&
				(old_all || (third == 0 && old0) || (third == 1 && old1) || (third == 2 && old2) ||
					(k < 54 && old_nine[k / 9])))
			{
				level.materials[k].drawn = 0;
				left++;
			}
		}
		if (old0 || old1 || old2 || old_all || any_nine)
			platform_log("d1matold: %ld materials left to the old draw of %ld drawn", left, drawn);
		drawn -= left;
	}
	/* d1-wide round 10 (c20's panels): "d1matglow" leaves every self-lit
	 * environment material (a glow map at +608, psp_fixups.py:698) to the old
	 * draw, which has the glow pass LEVEL's doesn't yet. Bake only */
	if (psp_keep("d1matglow"))
	{
		long glow = 0;

		FOR_EACH_MATERIAL(bsp, k, material)
		{
			char const *shader = material->shader.index == NONE ? NULL :
				(char const *)shader_definition_get(material->shader.index);

			if (level.materials[k].drawn && shader && *(short const *)(shader + 36) == 3 &&
				*(long const *)(shader + 608) != NONE)
			{
				level.materials[k].drawn = 0;
				glow++;
			}
		}
		drawn -= glow;
		platform_log("d1matglow: %ld glow materials left to the old draw", glow);
	}
	/* d1-bspsize F4: with the drawn bits settled, the block bytes of the pools
	 * laid for undrawn materials, as the pool loop lays them (base, lightmap
	 * when lit, normals, each aligned) */
	for (k = 0; k < level.material_count; k++)
	{
		struct drawbox_material const *pool = &level.materials[k];

		if (!pool->drawn && pool->base_at != DRAWBOX_NONE)
		{
			undrawn_materials++;
			undrawn_bytes += DRAWBOX_ALIGN(pool->count * DRAWBOX_COMPACT_BYTES) * (pool->lightmap_at != DRAWBOX_NONE ? 2 : 1) +
				DRAWBOX_ALIGN(pool->count * DRAWBOX_NORMAL_BYTES);
		}
	}
	/* d1-heldset: a drawn chunk's piece, were it held alone: its indices (16
	 * bits each) and one copy of each vertex they name, so a vertex two chunks
	 * share is counted in both */
	if (psp_keep("heldset"))
	{
		if (level.cluster_count > DRAWBOX_HELDSET_CLUSTERS)
			platform_log("heldset: bsp %d: clusters %ld past %d, skipped", (int)bsp_index, level.cluster_count,
				DRAWBOX_HELDSET_CLUSTERS);
		else
		{
			unsigned int most = 0, sum = 0, largest = 0;
			unsigned char *seen;
			long c;

			for (k = 0; k < level.material_count; k++)
				if (level.materials[k].base_at != DRAWBOX_NONE && (unsigned int)level.materials[k].count > most)
					most = (unsigned int)level.materials[k].count;
			seen = (unsigned char *)malloc(most / 8 + 1);
			if (!seen)
				platform_log("heldset: bsp %d: no memory for %u vertex bits, skipped", (int)bsp_index, most);
			else
			{
				for (c = 0; c < level.cluster_count; c++)
				{
					struct drawbox_cluster const *cluster = &level.clusters[c];
					unsigned int bytes = 0, f2 = 0, n;
					unsigned int records = cluster->chunk_count * sizeof(struct drawbox_chunk) + sizeof(struct drawbox_cluster);

					for (n = 0; n < cluster->chunk_count && cluster->first_chunk + n < (unsigned int)level.chunk_count; n++)
					{
						struct drawbox_chunk const *chunk = &level.chunks[cluster->first_chunk + n];
						struct drawbox_material const *pool;
						unsigned short const *index;
						unsigned int j, count, distinct = 0, vertex_bytes_here;

						records += chunk->list_words * 4;
						if (chunk->material >= level.material_count)
							continue;
						pool = &level.materials[chunk->material];
						if (!pool->drawn || pool->base_at == DRAWBOX_NONE)
							continue;
						count = (unsigned int)pool->count;
						index = bake_indices(chunk);
						memset(seen, 0, most / 8 + 1);
						for (j = 0; j < chunk->index_count; j++)
							if (index[j] < count && !(seen[index[j] / 8] & (1 << (index[j] % 8))))
							{
								seen[index[j] / 8] |= 1 << (index[j] % 8);
								distinct++;
							}
						vertex_bytes_here = distinct *
							(DRAWBOX_COMPACT_BYTES * (pool->lightmap_at != DRAWBOX_NONE ? 2 : 1) + DRAWBOX_NORMAL_BYTES);
						bytes += chunk->index_count * 2 + vertex_bytes_here;
						f2 += chunk->index_count * (distinct <= 256 ? 1 : 2) + vertex_bytes_here;
					}
					heldset_kb[c] = bytes;
					heldset_f2[c] = f2;
					heldset_records[c] = records;
					sum += bytes;
					if (bytes > largest)
						largest = bytes;
				}
				DRAWBOX_FREE(seen);
				s1noblock_drop(); /* s1f-blockdel: heldset read them last */
				if (psp_keep("s1span"))
				{
					/* s1form (1): from the pack, or baked and written there
					 * (never baked with no block to bake from) */
					if (!s1form_bake(bsp_index, bake_start) && !no_block)
						s1span_print(bsp_index);
					/* s1-step (2): only over kept spans (s1draw's) */
					if (level.spans && psp_keep("s1step"))
					{
						s1step_neighbours(bsp, bsp_index);
						if (s1blockdel_on())
							s1blockdel_free(bsp_index);
						s1step_begin(bsp_index);
					}
				}
				heldset_most.clusters = heldset_most.kb = 0;
				heldset_on = 1;
				platform_log("heldset: bsp %d: clusters %ld, sum %u KB, largest cluster %u KB", (int)bsp_index,
					level.cluster_count, sum / 1024, largest / 1024);
				/* d1-heldpvs: past PSP_PORTAL_STEPS a frame draws the camera
				 * cluster's whole PVS, so each cluster's PVS is a held set the
				 * game can draw: the largest of them, no route needed */
				{
					unsigned int pvs_most = 0, pvs_clusters = 0;
					long a, b, at = 0;

					for (a = 0; a < level.cluster_count; a++)
					{
						unsigned int pvs_bytes = 0, seen_clusters = 0;

						for (b = 0; b < level.cluster_count; b++)
							if (scenario_test_pvs((short)a, (short)b))
							{
								pvs_bytes += heldset_kb[b];
								seen_clusters++;
							}
						if (pvs_bytes > pvs_most)
						{
							pvs_most = pvs_bytes;
							pvs_clusters = seen_clusters;
							at = a;
						}
					}
					platform_log("heldset: bsp %d: pvs most %u KB at cluster %ld (%u clusters), self in pvs %c", (int)bsp_index,
						pvs_most / 1024, at, pvs_clusters,
						level.cluster_count > 0 && scenario_test_pvs((short)at, (short)at) ? 'Y' : 'N');
				}
				/* d1-stepunion (C): across every portal, A to its neighbour N,
				 * the most the two PVSs hold together (F2 bytes) */
				{
					struct drawbox_vis_cluster const *vis = (struct drawbox_vis_cluster const *)bsp->clusters.address;
					struct drawbox_vis_portal const *portals = (struct drawbox_vis_portal const *)bsp->cluster_portals.address;
					unsigned int worst = 0, worst_records = 0, worst_pvs = 0, records_most = 0, records_sum = 0, records;
					long a, p, from = -1, to = -1;

					for (a = 0; a < level.cluster_count; a++)
					{
						records_sum += heldset_records[a];
						if (heldset_records[a] > records_most)
							records_most = heldset_records[a];
						if (!vis || !portals || a >= bsp->clusters.count || !vis[a].portal_indices.address)
							continue;
						for (p = 0; p < vis[a].portal_indices.count; p++)
						{
							short portal_index = ((short const *)vis[a].portal_indices.address)[p];
							struct drawbox_vis_portal const *portal;
							long n;
							unsigned int bytes;

							if (portal_index < 0 || portal_index >= bsp->cluster_portals.count)
								continue;
							portal = &portals[portal_index];
							n = portal->cluster_indices[0] == a ? portal->cluster_indices[1] : portal->cluster_indices[0];
							if (n < 0 || n >= level.cluster_count)
								continue;
							bytes = stepunion_bytes(a, n, &records);
							if (bytes > worst)
							{
								worst = bytes;
								worst_records = records;
								from = a;
								to = n;
							}
						}
					}
					if (from >= 0)
						worst_pvs = stepunion_bytes(from, from, &records);
					platform_log("stepunion: bsp %d: worst union %u KB F2 (pieces), records %u KB, at %ld->%ld, delta %u KB over "
						"pvs(%ld) %u KB; records most a cluster %u KB, sum %u KB", (int)bsp_index, worst / 1024,
						worst_records / 1024, from, to, (worst - worst_pvs) / 1024, from, worst_pvs / 1024, records_most / 1024,
						records_sum / 1024);
					stepunion_camera = -1;
				}
			}
		}
	}
	s1noblock_drop(); /* (heldset got no memory) */
	if (no_block && !(level.spans && level.span_parts && s1step.form))
	{
		platform_log("s1blockdel: bsp %d: no block and no spans from the pack, level freed", (int)bsp_index);
		drawbox_level_free();
		return;
	}
	if (groundcount.block && level.block) /* s1f-blockdel: it reads the indices */
		groundcount_own();
	if (psp_keep("d1matlog"))
		FOR_EACH_MATERIAL(bsp, k, material)
		{
			struct drawbox_material const *pool = &level.materials[k];
			struct shader *shader = material->shader.index == NONE ? NULL : shader_definition_get(material->shader.index);

			platform_log("d1matlog: material %ld: shader type %d, pass %d, drawn %d, pooled %d, step x%d, base %d, lightmap %d, detail %d %d, alpha %d, vertices %ld",
				k, shader ? (int)shader->base.type : -1, material_pass(material), (int)pool->drawn,
				pool->base_at != DRAWBOX_NONE, (int)(pool->step / DRAWBOX_COMPACT_STEP), pool->base_key != 0,
				pool->lightmap_at != DRAWBOX_NONE, pool->detail_slot_at[0] != DRAWBOX_NONE,
				pool->detail_slot_at[1] != DRAWBOX_NONE, (int)pool->alpha_tested, (long)material->vertices.count);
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
	if (level.block)
		sceKernelDcacheWritebackRange(level.block, level.bytes);
	if (level.records_bytes)
		sceKernelDcacheWritebackRange(level.records, level.records_bytes);
	if (steps)
		platform_log("bakesteps: written back");
	s1block_line();
	s1bdp_since = 0;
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
		{
			unsigned int bake_end = sceKernelGetSystemTimeLow();

			platform_log("drawbox level: bsp %d: undrawn pools %ld materials %u KB; bake %u us", (int)bsp_index,
				undrawn_materials, undrawn_bytes / 1024, bake_end - bake_start);
			if (psp_keep("heldset"))
				platform_log("bakeparts: bsp %d: %u/%u/%u/%u/%u/%u/%u us (sort/count/block/pools/chunks/lists/rest)",
					(int)bsp_index, part_at[0] - bake_start, part_at[1] - part_at[0], part_at[2] - part_at[1],
					part_at[3] - part_at[2], part_at[4] - part_at[3], part_at[5] - part_at[4], bake_end - part_at[5]);
		}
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

	{
		void psp_stick_who_push(int who);
		void psp_stick_who_pop(void);
		int got;

		psp_stick_who_push(1); /* "stickwho": a box light lookup */
		got = psp_geo_pack_read(at + offset, out, size);
		psp_stick_who_pop();
		return got == (int)size;
	}
}

/* "lightsum"(s1f-src round 8, H16: after the reload the whole view darkens,
 * characters too, with the frame-wide state equal): what object lighting got
 * since the last shot. The level's vertex data it read (object_lights.c via
 * the two lookups below) and the lighting it gave each model, each as a count
 * and a 32-bit sum of per-item hashes, so the order doesn't matter */
static struct
{
	unsigned long lookups, failed, models;
	unsigned int level_sum, model_sum;
} lightsum;

static int lightsum_on(void)
{
	static int on = -1;

	if (on < 0)
		on = psp_keep("lightsum") != 0;
	return on;
}

static unsigned int lightsum_hash(unsigned int hash, void const *data, unsigned int bytes)
{
	unsigned char const *at = (unsigned char const *)data;

	while (bytes--)
		hash = (hash ^ *at++) * 16777619u;
	return hash;
}

void drawbox_level_lightsum_model(float const *ambient, int light_count, float const *light0, float const *light1)
{
	unsigned int hash = 2166136261u;

	if (!lightsum_on())
		return;
	if (ambient)
		hash = lightsum_hash(hash, ambient, 3 * sizeof(float));
	if (light_count > 0 && light0)
		hash = lightsum_hash(hash, light0, 6 * sizeof(float));
	if (light_count > 1 && light1)
		hash = lightsum_hash(hash, light1, 6 * sizeof(float));
	lightsum.models++;
	lightsum.model_sum += hash;
}

void drawbox_level_lightsum_log(long now)
{
	if (!lightsum_on())
		return;
	platform_log("lightsum: game %ld bsp %d level lookups %lu failed %lu sum %08x models %lu sum %08x", now,
		(int)level.bsp_index, lightsum.lookups, lightsum.failed, lightsum.level_sum, lightsum.models, lightsum.model_sum);
	memset(&lightsum, 0, sizeof(lightsum));
	if (drawbox_filled_with >= 0)
		platform_log("s1fill: game %ld 0x%02x mallocs filled %lu bytes %lu", now, drawbox_filled_with,
			drawbox_filled_mallocs, drawbox_filled_bytes);
}

/* a miss reads everything either reader asks: the base record's normal (at 12)
 * and uv (its last 8 bytes) in one read where they're 20 bytes apart or less,
 * and a vertex-lit material's 8-byte lightmap record (radiosity, then uv) */
static int lightcache_fill(struct drawbox_material const *material, int vertex_index, struct lightcache_entry *entry)
{
	unsigned int stride = psp_geo_level_stride();
	unsigned int base[5]; /* bytes 12 to stride: 12 of them at stride 24, 20 at 32 */
	unsigned int light[2];

	memset(entry, 0, sizeof(*entry));
	if (stride >= 20)
	{
		if (!vertex_words(material, vertex_index, 12, base, stride - 12, 0))
			return 0;
		entry->normal = base[0];
		memcpy(entry->base_uv, (char const *)base + (stride - 20), 8);
	}
	else if (!vertex_words(material, vertex_index, 12, &entry->normal, 4, 0) ||
		!vertex_words(material, vertex_index, stride - 8, entry->base_uv, 8, 0))
		return 0;
	if (material->vertex_lit)
	{
		if (!vertex_words(material, vertex_index, 0, light, 8, 1))
			return 0;
		entry->radiosity = light[0];
		memcpy(entry->lightmap_uv, &light[1], 4);
	}
	entry->vertex_address = material->vertex_address;
	entry->vertex_index = (unsigned int)vertex_index;
	entry->valid = 1;
	return 1;
}

/* "lightcachecheck": a hit also reads the stick as the readers did before the
 * cache and counts the words apart; a line every 300 frames */
unsigned int psp_ge_stream_frame_now(void);

static int lightcache_check = -1;
static unsigned int lightcache_window = 0;
static struct
{
	unsigned long lookups, hits, fills, mismatches;
} lightcache_counts;

static int lightcache_checking(void)
{
	if (lightcache_check < 0)
		lightcache_check = psp_keep("lightcachecheck") != 0;
	return lightcache_check;
}

/* every call of either reader, found or not */
static void lightcache_count(void)
{
	unsigned int frame;

	if (!lightcache_checking())
		return;
	lightcache_counts.lookups++;
	frame = psp_ge_stream_frame_now();
	if (frame - lightcache_window < 300)
		return;
	platform_log("lightcache: frame %u: lookups %lu hits %lu fills %lu mismatches %lu", frame, lightcache_counts.lookups,
		lightcache_counts.hits, lightcache_counts.fills, lightcache_counts.mismatches);
	memset(&lightcache_counts, 0, sizeof(lightcache_counts));
	lightcache_window = frame;
}

static unsigned int lightcache_set(unsigned int address, unsigned int index)
{
	unsigned int hash = address ^ index * 2654435761u;

	hash ^= hash >> 16;
	hash *= 0x7FEB352Du;
	hash ^= hash >> 15;
	return hash % LIGHTCACHE_SETS;
}

/* s1f-fetch (3), keep word "s1fetch": the ground cells around the camera
 * (drawbox_ground.c's node, at most 384 entries or one full-depth leaf) read
 * off the game thread into buffer, then put into the light cache. An up entry
 * fills a whole cache entry; a class entry has no uvs, so it's valid 2,
 * lighting only: the texcoords reader takes it as a miss.
 * The line's counts: every cache lookup is a hit, or a miss while the camera
 * node isn't in yet (pending), of one of its vertices (miss-in, or miss-class
 * where only its lighting is held) or of another (miss-out: units', piece 4b) */
#define S1FETCH_BYTES 9216 /* 384 x 24; a full-depth leaf's 255 x 24 + 255 x 12 is less */
static struct
{
	char *allocated, *buffer; /* buffer: 64-aligned */
	int on, slot, filled;     /* slot: the read in flight, -1 none */
	unsigned long window;
	unsigned long lookups, hits, miss_in, miss_out, pending, reads, read_bytes;
	/* miss_class (not in miss-in): one of the node's vertices, there but
	 * lighting only, and uvs were asked. miss-in by cause: miss_cleared, not
	 * there and the cache was emptied since the node landed; the rest, not
	 * there: evicted, or never kept. put_lost:
	 * entries not in the cache right after their own node's puts (over 4 in a
	 * set). clears: lookups with no material that emptied a used cache */
	unsigned long miss_class, miss_cleared, put_lost, clears;
	int cleared; /* emptied since the held node landed */
} s1fetch;

/* (the camera's x, y: drawbox_level_held, psp_ge.c's held origin, ge_eye, so
 * the camera to within a held cell) */
static void s1fetch_put(unsigned char const *from, int up)
{
	struct lightcache_entry *set, entry;
	unsigned int words[6], k, index, address;
	int way;

	memcpy(words, from, up ? 24 : 12);
	k = words[0] >> 20;
	index = words[0] & 0xfffffu;
	if (k >= (unsigned int)level.material_count || index >= (unsigned int)level.materials[k].vertex_count)
		return;
	address = level.materials[k].vertex_address;
	set = lightcache[lightcache_set(address, index)];
	for (way = 0; way < LIGHTCACHE_WAYS; way++)
		if (set[way].valid && set[way].vertex_address == address && set[way].vertex_index == index)
			break;
	if (way < LIGHTCACHE_WAYS && set[way].valid == 1 && !up)
		entry = set[way]; /* held whole already: only made the most recent */
	else
	{
		memset(&entry, 0, sizeof(entry));
		entry.vertex_address = address;
		entry.vertex_index = index;
		entry.normal = words[1];
		entry.radiosity = words[2];
		if (up)
		{
			memcpy(entry.base_uv, &words[3], 8);
			memcpy(entry.lightmap_uv, &words[5], 4);
		}
		entry.valid = up ? 1 : 2;
		if (way == LIGHTCACHE_WAYS)
			way--;
	}
	for (; way > 0; way--)
		set[way] = set[way - 1];
	set[0] = entry;
	lightcache_used = 1;
}

/* after the node's puts: count each of its entries the cache doesn't hold */
static void s1fetch_kept(unsigned char const *from, int up)
{
	struct lightcache_entry const *set;
	unsigned int word, k, index, address;
	int way;

	(void)up;
	memcpy(&word, from, 4);
	k = word >> 20;
	index = word & 0xfffffu;
	if (k >= (unsigned int)level.material_count || index >= (unsigned int)level.materials[k].vertex_count)
		return;
	address = level.materials[k].vertex_address;
	set = lightcache[lightcache_set(address, index)];
	for (way = 0; way < LIGHTCACHE_WAYS; way++)
		if (set[way].valid && set[way].vertex_address == address && set[way].vertex_index == index)
			return;
	s1fetch.put_lost++;
}

/* the read in flight, once done, into the cache */
static void s1fetch_land(void)
{
	int state;

	if (s1fetch.slot < 0 || !(state = s1reader_slot_state(s1fetch.slot)))
		return;
	s1fetch.slot = -1;
	if (state < 0)
	{
		ground_fetch_drop();
		return;
	}
	ground_fetch_entries(s1fetch.buffer, s1fetch_put);
	ground_fetch_entries(s1fetch.buffer, s1fetch_kept);
	s1fetch.cleared = 0;
	s1fetch.filled = 1;
}

/* one read when the camera has left the held node (and none is in flight) */
static void s1fetch_ask(void)
{
	unsigned int at, bytes;

	if (s1fetch.slot >= 0 || !ground_fetch_node(drawbox_level_held[0], drawbox_level_held[1], &at, &bytes))
		return;
	s1fetch.filled = !bytes; /* an empty node is in as it stands */
	if (!bytes)
		return;
	if (s1step.open_state < 0)
		s1step.open_state = psp_s1form_open();
	if (s1step.open_state && bytes <= S1FETCH_BYTES)
	{
		sceKernelDcacheWritebackInvalidateRange(s1fetch.buffer, S1FETCH_BYTES);
		s1fetch.slot = s1reader_ask(at, bytes, s1fetch.buffer, S1READER_GROUND, NULL);
	}
	if (s1fetch.slot < 0)
	{
		ground_fetch_drop(); /* asked again next frame */
		return;
	}
	s1fetch.reads++;
	s1fetch.read_bytes += bytes;
}

/* at the bsp's load, its index held: the camera's node read and put in before
 * the first frame (the one place that waits for it) */
static void s1fetch_load(void)
{
	s1fetch.allocated = (char *)malloc(S1FETCH_BYTES + 63);
	if (!s1fetch.allocated)
	{
		platform_log("s1fetch: no memory for the node's buffer");
		return;
	}
	s1fetch.buffer = (char *)(((unsigned int)s1fetch.allocated + 63u) & ~63u);
	s1fetch.slot = -1;
	s1fetch.on = 1;
	s1fetch.window = pass_counts.frames;
	s1step.open_state = -1;
	s1fetch_ask();
	if (s1fetch.slot >= 0)
		psp_s1form_wait_idle();
	s1fetch_land();
}

/* a frame, beside s1form_poll */
static void s1fetch_frame(void)
{
	if (!s1fetch.on)
		return;
	s1fetch_land();
	s1fetch_ask();
	if (pass_counts.frames - s1fetch.window < 300)
		return;
	s1fetch.window = pass_counts.frames;
	platform_log("s1fetch: frame %lu lookups %lu hits %lu miss-in %lu miss-out %lu pending %lu reads %lu bytes %lu"
		" miss-class %lu miss-cleared %lu put-lost %lu clears %lu",
		(unsigned long)pass_counts.frames, s1fetch.lookups, s1fetch.hits, s1fetch.miss_in, s1fetch.miss_out,
		s1fetch.pending, s1fetch.reads, s1fetch.read_bytes, s1fetch.miss_class, s1fetch.miss_cleared,
		s1fetch.put_lost, s1fetch.clears);
	s1fetch.lookups = s1fetch.hits = s1fetch.miss_in = s1fetch.miss_out = 0;
	s1fetch.pending = s1fetch.reads = s1fetch.read_bytes = 0;
	s1fetch.miss_class = s1fetch.miss_cleared = s1fetch.put_lost = s1fetch.clears = 0;
}

static int s1fetch_reading(void)
{
	return s1fetch.on && s1fetch.slot >= 0;
}

static void s1fetch_free(void)
{
	if (s1fetch.allocated)
	{
		psp_s1form_wait_idle();
		DRAWBOX_FREE(s1fetch.allocated);
	}
	memset(&s1fetch, 0, sizeof(s1fetch));
}

/* the vertex's entry, filled on a miss; NULL where there's no material or a
 * read failed. *material and *hit are set when it isn't NULL */
static struct lightcache_entry const *lightcache_get(unsigned int key, int vertex_index,
	struct drawbox_material const **material, int *hit, int uvs)
{
	struct lightcache_entry *set, entry;
	unsigned int address, index = (unsigned int)vertex_index;
	int way;

	*material = material_of_key(key, vertex_index);
	if (!*material)
	{
		if (s1fetch.on && lightcache_used)
		{
			s1fetch.clears++;
			s1fetch.cleared = 1;
		}
		lightcache_clear();
		return NULL;
	}
	address = (*material)->vertex_address;
	set = lightcache[lightcache_set(address, index)];
	for (way = 0; way < LIGHTCACHE_WAYS; way++)
		if (set[way].valid && set[way].vertex_address == address && set[way].vertex_index == index)
			break;
	/* s1f-fetch: a lighting-only entry (valid 2) has no uvs: a miss to the
	 * texcoords reader, filled whole in its own way */
	*hit = way < LIGHTCACHE_WAYS && !(uvs && set[way].valid == 2);
	if (s1fetch.on)
	{
		s1fetch.lookups++;
		if (*hit)
			s1fetch.hits++;
		else if (!s1fetch.filled)
			s1fetch.pending++;
		else if (ground_fetch_has(s1fetch.buffer, ((unsigned int)(*material - level.materials) << 20) | index))
		{
			/* there but lighting only: the cells hold no uvs for it, by
			 * design, so it's counted apart and not as miss-in */
			if (way < LIGHTCACHE_WAYS)
				s1fetch.miss_class++;
			else
			{
				s1fetch.miss_in++;
				if (s1fetch.cleared)
					s1fetch.miss_cleared++;
			}
		}
		else
			s1fetch.miss_out++;
	}
	if (*hit)
	{
		lightcache_counts.hits++;
		if (way == 0)
			return set;
		entry = set[way];
	}
	else
	{
		if (!lightcache_fill(*material, vertex_index, &entry))
			return NULL;
		lightcache_counts.fills++;
		lightcache_used = 1;
		if (way == LIGHTCACHE_WAYS)
			way--;
	}
	for (; way > 0; way--)
		set[way] = set[way - 1];
	set[0] = entry;
	return set;
}

static int get_texcoords(unsigned int key, int vertex_index, float *uv, float *lightmap_uv)
{
	struct drawbox_material const *material;
	int hit;
	struct lightcache_entry const *entry = lightcache_get(key, vertex_index, &material, &hit, 1);

	if (entry && hit && lightcache_checking())
	{
		float base[2];
		short texcoord[2];

		if (!vertex_words(material, vertex_index, psp_geo_level_stride() - 8, base, 8, 0) ||
			memcmp(base, entry->base_uv, 8) != 0 ||
			(material->vertex_lit && (!vertex_words(material, vertex_index, 4, texcoord, 4, 1) ||
			memcmp(texcoord, entry->lightmap_uv, 4) != 0)))
			lightcache_counts.mismatches++;
	}
	lightcache_count();
	if (!entry)
		return 0;
	if (material->vertex_lit)
	{
		lightmap_uv[0] = (entry->lightmap_uv[0] * 2.0f + 1.0f) * (1.0f / 65535.0f);
		lightmap_uv[1] = (entry->lightmap_uv[1] * 2.0f + 1.0f) * (1.0f / 65535.0f);
	}
	else
		lightmap_uv[0] = lightmap_uv[1] = 0.0f;
	uv[0] = entry->base_uv[0];
	uv[1] = entry->base_uv[1];
	return 1;
}

int drawbox_level_get_texcoords(unsigned int key, int vertex_index, float *uv, float *lightmap_uv)
{
	int got = get_texcoords(key, vertex_index, uv, lightmap_uv);

	if (lightsum_on())
	{
		unsigned int hash = lightsum_hash(2166136261u, &vertex_index, sizeof(vertex_index));

		if (got)
			hash = lightsum_hash(lightsum_hash(hash, uv, 8), lightmap_uv, 8);
		lightsum.lookups++;
		lightsum.failed += !got;
		lightsum.level_sum += hash;
	}
	return got;
}

static int get_vertex_lighting(unsigned int key, int vertex_index, unsigned int *normal, unsigned int *radiosity)
{
	struct drawbox_material const *material;
	int hit;
	struct lightcache_entry const *entry = lightcache_get(key, vertex_index, &material, &hit, 0);

	if (groundcount.block && material)
		groundcount_ask((long)(material - level.materials), vertex_index);
	if (entry && hit && lightcache_checking())
	{
		unsigned int word, light = 0;

		if (!vertex_words(material, vertex_index, 12, &word, 4, 0) || word != entry->normal ||
			(material->vertex_lit && !vertex_words(material, vertex_index, 0, &light, 4, 1)) ||
			light != entry->radiosity)
			lightcache_counts.mismatches++;
	}
	lightcache_count();
	/* s1f-fetch base (merge of s1f-cells and ramlight2048): the cells' hook
	 * sees the cache's answer words (a fill read them, a hit kept them; no
	 * second read), as s1f-cells passed the reads' words */
	if (ground_on && material && ground_ask((long)(material - level.materials), vertex_index, pass_counts.frames,
		entry != NULL, entry ? entry->normal : 0u, entry ? entry->radiosity : 0u) && ground_notup_on)
	{
		/* s1-notup: the asked vertex's n.z, from the answer's normal */
		float n[3] = {0.0f, 0.0f, 0.0f};

		if (entry)
			unpack_normal(entry->normal, n);
		ground_notup((long)(material - level.materials), entry != NULL, n[2]);
	}
	if (!entry)
		return 0;
	*normal = entry->normal;
	*radiosity = entry->radiosity;
	return 1;
}

int drawbox_level_get_vertex_lighting(unsigned int key, int vertex_index, unsigned int *normal, unsigned int *radiosity)
{
	int got = get_vertex_lighting(key, vertex_index, normal, radiosity);

	if (lightsum_on())
	{
		unsigned int hash = lightsum_hash(2166136261u ^ 1u, &vertex_index, sizeof(vertex_index));

		if (got)
			hash = lightsum_hash(lightsum_hash(hash, normal, 4), radiosity, 4);
		lightsum.lookups++;
		lightsum.failed += !got;
		lightsum.level_sum += hash;
	}
	return got;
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
/* s1-readers (3): pool vertex index's compact copy in a held span, by the home
 * table (s1-readers (2)): span_parts[2 chunk] + slot x COMPACT_BYTES, the
 * span's vertex part (the base half when lit); NULL when no held span has it,
 * or with no table (home_at is unset without one: level.homes is tested first).
 * s1-readers (4): the see, shadow and light readers run on the ME under gemeon,
 * whose cache may hold an older frame's lines of the table, the parts or a
 * page a span left: all three read through the uncached view (the main CPU
 * writes each back: s1readers_home, s1span_place, s1step_evict) */
static char const *s1readers_home_vertex(struct drawbox_material const *material, unsigned int index)
{
	unsigned int word, chunk, vertices;

	if (!level.homes || !level.span_parts || material->home_at == DRAWBOX_NONE ||
		index >= (unsigned int)material->count)
		return NULL;
	word = ((unsigned int const *)((unsigned int)level.homes | 0x40000000u))[material->home_at + index];
	if (word == DRAWBOX_NONE)
		return NULL;
	chunk = word >> 16;
	if (chunk >= (unsigned int)level.chunk_count)
		return NULL;
	vertices = ((unsigned int const *)((unsigned int)level.span_parts | 0x40000000u))[2 * chunk];
	if (!vertices)
		return NULL;
	return (char const *)((vertices | 0x40000000u) + (word & 0xffffu) * DRAWBOX_COMPACT_BYTES);
}

/* s1-readers (4): 1 under "s1block3b" (with "s1block"): psp_ge.c's readers
 * skip the bake swap and drawboxcmp, and take their pool from a compact copy */
int drawbox_level_s1readers(void)
{
	return s1readers_on();
}

/* s1-readers (8): 1 when this material's vertices live in held spans: under
 * s1block3b, a drawn material (s1readers_homes_take homes only those). A
 * drawn-0 one the see and answer readers are handed (s1readers-emu4) keeps
 * the engine's path, its block pool, as before s1block3b */
int drawbox_level_s1readers_for(struct drawbox_material const *material)
{
	return s1readers_on() && material && material->drawn && !s1seeblock;
}

int drawbox_level_material_drawn(struct drawbox_material const *material)
{
	return material && material->drawn;
}

int drawbox_level_decode(struct drawbox_material const *material, int index, float out[5])
{
	short const *c;
	int axis;

	if (!material || material->base_at == DRAWBOX_NONE || index < 0 || index >= material->count)
		return 0;
	if (s1readers_on() && material->drawn && !s1seeblock) /* s1-readers (8): drawn 0 reads its block pool; (9) */
	{
		/* s1-readers (3): from its home in a held span, never the block */
		c = (short const *)s1readers_home_vertex(material, (unsigned int)index);
		if (!c)
			return 0;
	}
	else if (!level.block) /* s1f-blockdel */
		return 0;
	else
		c = (short const *)(level.block + material->base_at) + 5 * index;
	out[0] = (float)c[0] * (1.0f / 32768.0f) * material->uv_scale[0];
	out[1] = (float)c[1] * (1.0f / 32768.0f) * material->uv_scale[1];
	for (axis = 0; axis < 3; axis++)
		out[2 + axis] = material->compact_origin[axis] + (float)c[2 + axis] * material->step - level.origin[axis];
	return 1;
}

/* d1-rd-see: the see-through queue's level-1 draw words (drawbox_level.h) */
int drawbox_level_draw_words(struct drawbox_material const *material, const void **pool, float uv_scale[2],
	const unsigned int **matrix_words)
{
	if (!material || material->base_at == DRAWBOX_NONE)
		return 0;
	/* s1f-blockdel: with no block, a material with homes still answers (its
	 * readers draw their own compact copy and take only the count, scale and
	 * matrix words from here); any other has nothing to draw from */
	if (!level.block && !drawbox_level_s1readers_for(material))
		return 0;
	*pool = level.block ? level.block + material->base_at : NULL;
	uv_scale[0] = material->uv_scale[0];
	uv_scale[1] = material->uv_scale[1];
	*matrix_words = (const unsigned int *)(level.records + material->matrix_at);
	return (int)material->count;
}

/* s1-readers (3): pool vertices lowest..highest (both in) copied, compact
 * words as the pool holds them, from their homes into room (the caller's,
 * (highest - lowest + 1) x DRAWBOX_COMPACT_BYTES: its list_take), so a draw
 * whose pool is room - lowest x COMPACT_BYTES reads the engine's indices
 * unchanged. An unheld vertex (no held span has it, or no table) is left
 * zero and counted; returns that count (all of the range when the material
 * isn't pooled or the range is outside its pool) */
int drawbox_level_compact_copy(struct drawbox_material const *material, int lowest, int highest, void *room)
{
	char *to = (char *)room;
	int index, unheld = 0;

	if (highest < lowest)
		return 0;
	memset(room, 0, (unsigned int)(highest - lowest + 1) * DRAWBOX_COMPACT_BYTES);
	if (!material || material->base_at == DRAWBOX_NONE || lowest < 0 || highest >= material->count)
		return highest - lowest + 1;
	for (index = lowest; index <= highest; index++, to += DRAWBOX_COMPACT_BYTES)
	{
		char const *home = s1readers_home_vertex(material, (unsigned int)index);

		if (home)
			memcpy(to, home, DRAWBOX_COMPACT_BYTES);
		else
			unheld++;
	}
	return unheld;
}

/* s1-readers (5): a range copy's unheld vertices may be gaps no index names
 * (a chunk's vertices are sparse in its material's range): only those the
 * stream's indices name stop it */
int drawbox_level_unheld_used(struct drawbox_material const *material, const unsigned short *indices, long index_count,
	int reader)
{
	long i;
	int unheld = 0;

	for (i = 0; i < index_count; i++)
		if (!material || !s1readers_home_vertex(material, indices[i]))
		{
			unheld++;
			s1owners_sort(material, indices[i], reader); /* s1-readers (6), (7): reader 0 see 1 answer 2 shadow 3 light */
		}
	return unheld;
}

void drawbox_level_origin(float origin[3])
{
	origin[0] = level.origin[0];
	origin[1] = level.origin[1];
	origin[2] = level.origin[2];
}

/* d1-normals: a pooled vertex's normal word; 0 when the material isn't pooled
 * or the index is past its pool. d1-heapB: decoded from its 2 B */
unsigned int drawbox_level_normal(struct drawbox_material const *material, int index)
{
	/* s1bd-parting (probe, never for play; keep s1bdnorm): with the block
	 * gone, an up normal instead of none. The black walls lit again would
	 * place them on this reader's 0 */
	static int up_on = -1;

	if (up_on < 0)
		up_on = psp_keep("s1bdnorm") ? 1 : 0;
	if (up_on && material && !level.block)
	{
		static float const up[3] = {0.0f, 0.0f, 1.0f};

		return pack_normal(up);
	}
	if (!material || !level.block || material->normals_at == DRAWBOX_NONE || index < 0 || index >= material->count)
		return 0; /* (!level.block: s1f-blockdel, spans carry no normals) */
	return normal_decode(((unsigned short const *)(level.block + material->normals_at))[index]);
}

/* d1-rd-shadow: a pooled material's lattice origin (compact_origin, in the
 * world): its pool's position s/32768 is compact_origin + s * COMPACT_STEP,
 * minus LEVEL's held origin after its matrix words. 0 when not pooled */
int drawbox_level_compact_origin(struct drawbox_material const *material, float origin[3], float *step)
{
	if (!material || material->base_at == DRAWBOX_NONE)
		return 0;
	*step = material->step; /* d1-wide */
	origin[0] = material->compact_origin[0];
	origin[1] = material->compact_origin[1];
	origin[2] = material->compact_origin[2];
	return 1;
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
