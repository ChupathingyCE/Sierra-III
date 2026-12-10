/* s1-ground (the lab's briefs/d1_bspform.md 'Ground cell grain'): the ground
 * cells, keep word "s1ground", prints only. drawbox_ground.c; drawbox_level.c
 * calls these from its bake's pool loop, its frees and the light lookup.
 * s1-notup (keep word "s1notup", with s1ground): the not-up asks' callers and
 * n.z buckets, and the bake's vertices in the same buckets.
 * s1f-cells: the cells hold the asked class (n.z >= -0.3) and real answers. */

#ifndef DRAWBOX_GROUND_H
#define DRAWBOX_GROUND_H

extern int ground_on; /* set by ground_begin while the bsp's cells are held */
extern unsigned int ground_caller; /* set by psp_ge_level_vertex_lighting */
extern int ground_notup_on; /* set by ground_notup_begin */

void ground_begin(int bsp_index, long materials);
/* s1f-cells: every bake vertex with its lookup words (the bake's pack read at
 * the lookups' offsets); ground_add keeps those with nz >= -0.3 */
void ground_add(long k, long i, float x, float y, float nz, unsigned int normal, unsigned int radiosity,
	float const *uv, unsigned int lightmap_uv);
void ground_end(void);
/* 1: not in the class. have: the live lookup read normal and radiosity */
int ground_ask(long k, int vertex_index, unsigned long frame, int have, unsigned int normal, unsigned int radiosity);
void ground_free(void);
/* s1f-fetch (1): bsp's pack spans, the index (6 B a leaf: key, up, class) and
 * the entries; leaves over 255 refused (counted); sum over both. 0: no cells */
int ground_pack_spans(int bsp_index, void const **index, unsigned int *index_bytes, void const **entries,
	unsigned int *entry_bytes, unsigned long *refused, unsigned int *sum);
/* s1f-fetch (2): at the bsp's load the cells freed and a buffer for its index
 * span taken (NULL: none); then, read or not, the leaves' offsets made and the
 * load line printed (1: the index is held). ground_free drops it */
void *ground_fetch_begin(int bsp_index, unsigned int index_bytes);
int ground_fetch_end(int read, unsigned int entries_at, unsigned int entries_bytes);
/* s1f-fetch (3): 1 when the camera at x, y has left the held node and a new one
 * is held, its entries *bytes at *at in the pack (a node's most: 9216 bytes);
 * drop: ask it again; entries, has: over the held node once read into node */
int ground_fetch_node(float x, float y, unsigned int *at, unsigned int *bytes);
void ground_fetch_drop(void);
void ground_fetch_entries(void const *node, void (*each)(unsigned char const *entry, int up));
int ground_fetch_has(void const *node, unsigned int id);
/* s1f-fetch (5): the same cells made a leaf range at a time, the entries given
 * to put as each range completes, so only one range's vertices are held. After
 * begin, while ground_stream_pass: every material ground_stream_wants, its
 * vertices to ground_add as in the bake (the same each pass). outside: the
 * caller's buffers, counted in the peak line. Then spans gives the index span
 * (held till ground_free) and the entries' size; 0: no cells */
int ground_stream_begin(int bsp_index, long materials, unsigned int outside,
	int (*put)(void const *data, unsigned int bytes));
int ground_stream_pass(void);
int ground_stream_wants(long k);
int ground_stream_spans(int bsp_index, void const **index, unsigned int *index_bytes, unsigned int *entry_bytes,
	unsigned long *refused);
extern unsigned int ground_stream_most; /* a range's most vertices (the host test lowers it) */
/* FNV-1a from h (first GROUND_SUM_START): the sum line's, index leaves then entries */
#define GROUND_SUM_START 2166136261u
unsigned int ground_sum(unsigned int h, void const *data, unsigned int bytes);
void ground_notup_begin(void);
void ground_bake_normal(long k, float nz, int lit);
void ground_notup(long k, int have, float nz);

#endif
