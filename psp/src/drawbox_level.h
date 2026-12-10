/* The draw box's level unit's interface (PSP_DRAWBOX=1 only): LEVEL, the
 * level's vertices, indices and GE lists baked at BSP load (the lab's
 * briefs/d1_cut.md). psp_ge.c and drawbox_level.c include it. */
#ifndef DRAWBOX_LEVEL_H
#define DRAWBOX_LEVEL_H

/* psp_ge.c's vertex forms: struct ge_vertex (u, v, x, y, z floats) and
 * struct compact_vertex (u, v, x, y, z shorts, build 87's lattice); psp_ge.c
 * checks both sizes */
#define DRAWBOX_GE_VERTEX_BYTES 20
#define DRAWBOX_COMPACT_BYTES 10

/* compact_build's fit and encode (psp_ge.c, COMPACT_FIT and COMPACT_ENCODE),
 * split from its alloc for LEVEL's own blocks. fit: the lattice origin and
 * texture scale from the bounds and vertices; 0 when wider than the lattice
 * reaches (the material stays in floats). encode: snaps the float vertices'
 * positions (and the lightmap's, which may be NULL) to the lattice and writes
 * the 16-bit vertices; out and out_lightmap hold count * DRAWBOX_COMPACT_BYTES */
int psp_ge_compact_fit(const float low[3], const float high[3], const float *base_uvxyz, int count,
	float compact_origin[3], float uv_scale[2], float step);
void psp_ge_compact_encode(float *base_uvxyz, float *lightmap_uvxyz, int count, const float origin[3],
	const float compact_origin[3], const float uv_scale[2], float step, short *out, short *out_lightmap);

/* LEVEL, one block a BSP (drawbox_level.c): baked as the BSP is made current
 * (psp_fixups.py, FIXES_DRAWBOX), freed by drawbox_level_free (map unload).
 * d1-bspbake: drawbox_level_release, at a switch or reload inside a map,
 * drops the BSP's contents and holds the block for the next bake */
struct structure_bsp;
void drawbox_level_bake(struct structure_bsp *bsp, short bsp_index);
void drawbox_level_free(void);
void drawbox_level_release(void);
/* the run's exit (psp_ge_exit_drain): under s1step, the bsp's lines once more,
 * as an exit is neither a bsp's leave nor a 300th frame */
void drawbox_level_exit(void);
/* the material matrix table rewritten from a new held origin (spec section 4) */
void drawbox_level_matrices(float const origin[3]);

/* the level pass (d1-pass; spec section 1, step 2): CALLs the opaque chunks'
 * baked lists of the frame's visible clusters (rendered_clusters' indices) */
void drawbox_level_pass(short const *clusters, long cluster_count);
/* the pass's bind slots and lightmap switches brought up to date, on the main
 * CPU as the pass is written down (psp_ge_level_pass), never in the replay */
void drawbox_level_pass_prepare(short const *clusters, long cluster_count);
/* frames, clusters drawn, list CALLs, clusters skipped, slots rewritten bound,
 * slot asks finding the texture not resident, lightmap switches flipped,
 * chunks whose box crosses (needs the cut), the most crossing in one window,
 * since the map began; then (d1-detail) detail slots rewritten bound, chunks
 * given detail passes, detail map draws, chunks past the fade's far end */
void drawbox_level_pass_counts(unsigned long counts[13]);
/* psp_ge.c: build 66's box test on a world box, 1 when it needs the near,
 * guard-band or far cut (d1-pass round 3) */
int psp_ge_box_crosses(const float low[3], const float high[3]);
/* psp_ge.c: a crossing chunk cut as the level draw cuts (d1-pass round 3
 * (2b)), where the pass runs, into the frame's list memory: the kept indices
 * and the pieces' float vertices (u, v, x, y, z) for the base pool and the
 * lightmap pool (NULL: none); 0 when the list has no room. narrow: indices
 * are bytes (a span's), else 16-bit; the kept ones are always 16-bit */
int psp_ge_level_chunk_cut(const void *indices, unsigned int index_count, const void *base_pool,
	const void *lightmap_pool, const float compact_origin[3], float step, unsigned short **kept_out, unsigned int *kept_count,
	void *corners_out[2], unsigned int *corner_count, int narrow);
/* psp_ge.c: display list memory for the frame (list_take), NULL when full */
void *psp_ge_list_take(int bytes);
/* 1 when the level pass draws the material whose vertex buffer this is (the
 * old lightmap draw's &material->vertices), so the old draw skips it (d1-pass
 * step 4b) */
int drawbox_level_drawn(void const *vertex_buffer);
/* d1-delete: 1 when an address (uncached bit cleared) lies in LEVEL's block
 * (gereads' GR_LEVEL, the old arena's room_of in gr_place) */
int drawbox_level_holds(unsigned int address);
/* psp_ge.c: the pass as the GE layer's call, written down with the frame's
 * other draws (gedefer) and carried out in their order (d1-pass step 4b) */
void psp_ge_level_pass(short const *clusters, long cluster_count);
/* d1-access-a: object lighting's two lookups, answered from LEVEL's material
 * table and the pack (psp_ge_level_vertex_texcoords and _lighting's answers):
 * 1 with the words, 0 when the key or index isn't LEVEL's */
int drawbox_level_get_texcoords(unsigned int key, int vertex_index, float *uv, float *lightmap_uv);
int drawbox_level_get_vertex_lighting(unsigned int key, int vertex_index, unsigned int *normal, unsigned int *radiosity);
/* "lightsum": each model's lighting as the game gave it; the line at a shot */
void drawbox_level_lightsum_model(float const *ambient, int light_count, float const *light0, float const *light1);
void drawbox_level_lightsum_log(long now);
/* d1-lookup: the copy's pointer readers' material by the vertices pointer
 * they hold (level_stream_find's key; NULL if none), and a pooled vertex
 * decoded on the CPU: u v x y z, positions from the held origin; 0 when the
 * material isn't pooled or the index is past its pool */
struct drawbox_material;
struct drawbox_material const *drawbox_level_find(const void *vertices);
int drawbox_level_decode(struct drawbox_material const *material, int index, float out[5]);
/* d1-rd-see: a pooled material's draw words (its compact vertices,
 * DRAWBOX_COMPACT_BYTES each; the texture scale compact_begin's sceGuTexScale
 * takes; its DRAWBOX_MATRIX_WORDS model matrix words, CALLed) and its vertex
 * count: 0 when the material isn't pooled. And LEVEL's held origin, the one
 * drawbox_level_decode's positions are given from (0 until d1-origin) */
int drawbox_level_draw_words(struct drawbox_material const *material, const void **pool, float uv_scale[2],
	const unsigned int **matrix_words);
/* s1-readers (3): under "s1block3b", pool vertices lowest..highest (both in)
 * copied from their homes in held spans into room ((highest - lowest + 1) x
 * DRAWBOX_COMPACT_BYTES); returns how many no held span had (left zero) */
int drawbox_level_compact_copy(struct drawbox_material const *material, int lowest, int highest, void *room);
/* s1-readers (5): how many of a stream's index_count indices name a vertex no
 * held span has (a range's gaps, which no triangle draws, don't count);
 * s1-readers (7): reader, for s1owners' lines: 0 see 1 answer 2 shadow 3 light */
int drawbox_level_unheld_used(struct drawbox_material const *material, const unsigned short *indices, long index_count,
	int reader);
/* s1-readers (4): 1 under "s1block3b" (with "s1block"): psp_ge.c's readers
 * take their pool from such a copy, and skip the bake swap and drawboxcmp */
int drawbox_level_s1readers(void);
/* s1-readers (8): 1 when that material reads held spans (s1block3b and drawn);
 * a drawn-0 material the see and answer readers get keeps its block pool */
int drawbox_level_s1readers_for(struct drawbox_material const *material);
/* "s1listkind": 1 when the material is a drawn one, s1block3b or not */
int drawbox_level_material_drawn(struct drawbox_material const *material);
/* psp_ge.c: the 's1readers:' line at a bsp's end, its reader counts zeroed */
void psp_ge_s1readers_line(int bsp, unsigned long home_bytes, unsigned long number_bytes, unsigned long home_far,
	unsigned long rehomed);
void drawbox_level_origin(float origin[3]);
/* d1-origin: the held origin moved to held_at (a point of the 8-unit grid;
 * also called once when it is first set): the level's material matrix table
 * is relative to it and is rewritten here (drawbox_level_matrices) */
void drawbox_level_origin_hop(const float held_at[3]);
/* calls of drawbox_level_origin_hop since the map began, for the 300-frame line */
unsigned long drawbox_level_hop_count(void);
/* d1-normals: a pooled vertex's normal, the pack's word as the copy keeps it
 * (stream->normals, psp_ge.c's level_stream_get); 0 when the material isn't
 * pooled or the index is past its pool. d1-heapB: LEVEL holds it as 2 B
 * octahedral (8:8) and returns it decoded, as pack_normal's 11:11:10 word,
 * so it is the copy's word to within the encoding's angle, not bit for bit */
unsigned int drawbox_level_normal(struct drawbox_material const *material, int index);
/* d1-rd-shadow: a pooled material's lattice origin, in the world (its pool's
 * vertex word s is at origin + s / 256 in the world); 0 when not pooled */
int drawbox_level_compact_origin(struct drawbox_material const *material, float origin[3], float *step);
#define DRAWBOX_NORMAL_BYTES 2
/* psp_ge.c's Halo normal word (11:11:10) to floats and back, exported for
 * PSP_DRAWBOX=1 (d1-heapB) */
void unpack_normal(unsigned int packed, float *normal);
unsigned int pack_normal(const float *n);

#endif
