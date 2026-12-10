/* s1-ground (the lab's briefs/d1_bspform.md 'Ground cell grain', lead
 * 2026-12-10 02:0x rule 2), keep word "s1ground": prints only. The bsp's up
 * vertices (unpacked normal z >= 0.7, as d1-groundcount counts them) in an
 * x-y quadtree: a node holding more than 8 splits into four (x-lo y-lo, x-hi
 * y-lo, x-lo y-hi, x-hi y-hi), down to depth 16, where a leaf keeps what it
 * has and counts as deep. Leaves in Morton order, each entry 24 B (vertex id,
 * pool k << 20 | i, then the 20 B ground answer, zero here); the RAM index a
 * leaf: its 4 B Morton key and a 1 B count. The key is the leaf's path left
 * aligned in 32 bits (2 bits a level, x the low bit), so the leaves tile the
 * key line in order and the leaf's depth is its span to the next key: the
 * walk from the root is a search for the last key at or below the point's.
 *
 * Scratch kept only for this test, outside E and I: the vertex map (2 B a
 * vertex: entry + 1, 0 not up), each entry's x, y (the asking vertex's in the
 * real form) and each leaf's first entry. All malloc + memset, freed under
 * if (pointer) (the drawbox heap stops on free(NULL)).
 *
 * s1f-cells (lead 02:0x rule 2, 03:5x not-up ruling; row s1notup_cells): the
 * cells hold the asked class, n.z >= GROUND_CLASS_NZ (-0.3), with real answers
 * from the bake's pack read at the light lookups' offsets. Up entries (n.z >=
 * 0.7) 24 B: id, normal word, radiosity, base uv (2 floats), lightmap uv (2
 * shorts); class entries (-0.3 <= n.z < 0.7) 12 B: id, normal word,
 * radiosity. A node splits past 8 entries of either kind (depth cap 16); a
 * leaf's entries up first, then class. The index's count byte is split 4+4
 * bits (up high, class low), each saturating at 15 (only a depth-capped leaf
 * can pass 15; counted as over15). Scratch also holds each leaf's byte offset
 * and true counts; the vertex map is 4 B a vertex (the class passes 65534). */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "drawbox_ground.h"

void platform_log(char const *format, ...);
#define GROUND_LEAF_MOST 8
#define GROUND_DEPTH_MOST 16
#define GROUND_UP_BYTES 24
#define GROUND_CLASS_BYTES 12
#define GROUND_UP_NZ 0.7f
#define GROUND_CLASS_NZ (-0.3f)
#define GROUND_INDEX_BYTES 5
/* s1f-fetch: after the pack index's leaves, the codes' frame: low x, y and
 * scale x, y (ground_code's), 4 floats; a load from the pack has no cells */
#define GROUND_FRAME_BYTES 16
/* s1f-fetch (3): the camera's node holds at most this many entries */
#define GROUND_NODE_MOST 384
/* (the drawbox heap stops on free(NULL)) */
#define GROUND_FREE(p) do { if (p) free(p); } while (0)
#define GROUND_CALLERS 8
/* s1f-fetch (5): the ranges are the quadtree's nodes down to this depth that
 * hold at most ground_stream_most vertices; the index grows and the entries
 * leave by these steps */
#define GROUND_RANGE_DEPTH 6
#define GROUND_BINS (1u << (2 * GROUND_RANGE_DEPTH))
#define GROUND_INDEX_STEP 8192u
#define GROUND_OUT_BYTES 8192u

/* the bake's adds, in chunks of 2048 records a kind (no doubling block): class
 * records 20 B, up records 32 B (s1fcells-emu: the one 36 B array grew to a
 * 2.36 MB block on c20 bsp2 and failed at 64 MB). A sort record's at names
 * one: bit 31 set for class, the rest its place in that kind's list. */
#define GROUND_CHUNK_SHIFT 11
#define GROUND_CHUNK (1L << GROUND_CHUNK_SHIFT)
#define GROUND_CHUNKS_MOST 512
#define GROUND_AT_CLASS 0x80000000u
struct ground_add_record
{
	unsigned int id;
	float x, y;
	unsigned int normal, radiosity;
};
struct ground_up_record
{
	struct ground_add_record add;
	float uv[2];
	unsigned int lightmap_uv;
};
struct ground_list { void **chunk; long count; unsigned int size; };
struct ground_sort_record { unsigned int code, at; };

int ground_on;

static struct
{
	int bsp;
	long materials;
	long *pool_count;   /* materials: the pool's highest up vertex + 1 */
	long *pool_offset;  /* materials: its first slot in the vertex map */
	struct ground_list up_adds, class_adds;
	long up_count, failed;
	/* after ground_end */
	unsigned char *entries;      /* 24 x up + 12 x class */
	unsigned int *entry_code;    /* E: ground_code(x, y), by the order written (scratch) */
	unsigned int *vertex_map;    /* vertices: that order + 1, 0 not in the class (scratch) */
	unsigned int *leaf_key;      /* L */
	unsigned char *leaf_count;   /* L: up << 4 | class, each at most 15 */
	unsigned int *leaf_first;    /* L: byte offset in entries (scratch) */
	unsigned short *leaf_up, *leaf_class; /* L: true counts (scratch) */
	long leaves, vertices, entry_count, written, over15;
	unsigned long entry_bytes;
	float low[2], scale[2];
	int depth, deep, most, most_up, most_class;
	unsigned long last_frame, asked, found, lost, not_up, mismatch;
	/* s1-notup (keep word "s1notup"): n.z buckets 0 up (>= 0.7), 1 0.3..0.7,
	 * 2 -0.3..0.3, 3 below -0.3, 4 normal unread; per material 8 counts:
	 * the bake's vertices in buckets 0-3, then the not-up asks in 0-3 */
	unsigned long *notup_material; /* materials * 8 */
	unsigned char *notup_lit;      /* materials: vertex_lit */
	unsigned long bake[4], ask_bucket[5], caller_other;
	unsigned int caller_at[GROUND_CALLERS];
	unsigned long caller_count[GROUND_CALLERS];
	/* s1f-fetch (1): the pack's index span, and the entries span when a leaf
	 * was refused (else the span is entries itself) */
	unsigned char *pack_index, *pack_entries;
} ground;

/* s1-notup: psp_ge_level_vertex_lighting's return address, stored before it
 * asks drawbox_level_get_vertex_lighting (the engine's caller, not psp_ge's) */
unsigned int ground_caller;
int ground_notup_on; /* ground_notup_begin's counts are held */

static void ground_list_free(struct ground_list *l)
{
	long c;

	if (l->chunk)
	{
		for (c = 0; c < GROUND_CHUNKS_MOST; c++)
			GROUND_FREE(l->chunk[c]);
		free(l->chunk);
	}
	l->chunk = NULL;
	l->count = 0;
}

static void *ground_list_at(struct ground_list const *l, long n)
{
	return (char *)l->chunk[n >> GROUND_CHUNK_SHIFT] + (unsigned int)(n & (GROUND_CHUNK - 1)) * l->size;
}

static struct ground_add_record const *ground_add_at(unsigned int at)
{
	if (at & GROUND_AT_CLASS)
		return (struct ground_add_record const *)ground_list_at(&ground.class_adds, (long)(at & ~GROUND_AT_CLASS));
	return &((struct ground_up_record const *)ground_list_at(&ground.up_adds, (long)at))->add;
}

/* add e of the whole: the up list's first, then the class list's */
static unsigned int ground_at_of(long e)
{
	return e < ground.up_adds.count ? (unsigned int)e : (unsigned int)(e - ground.up_adds.count) | GROUND_AT_CLASS;
}

/* s1f-fetch (2): the held bsp's index read from the pack at its load (a leaf
 * 6 B: key, up, class), each leaf's byte offset in the entries span (the
 * prefix of 24 x up + 12 x class; leaves + 1), and that span's place */
static struct
{
	int bsp;
	unsigned char *index;
	unsigned int *offset;
	long leaves, refused;
	unsigned int entries_at, entries_bytes;
	/* (3): the codes' frame, and the held camera node: its leaves [from, to),
	 * the codes whose bits above mask are key */
	float low[2], scale[2];
	int node_held;
	unsigned int node_key, node_mask;
	long node_from, node_to;
} fetch;

/* s1f-fetch (5): the streamed bake (ground_stream_begin). pass 0 finds the
 * box, 1 counts the vertices by their code's top bits, 2 on each hold one
 * range's vertices: records, then sorted, then written as leaves */
struct ground_material_box { float low[2], high[2]; long count; };
static struct
{
	int on, done, pass, failed_put;
	int bsp;
	long materials, passes, ranges;
	int (*put)(void const *data, unsigned int bytes);
	struct ground_material_box *box; /* materials */
	unsigned int *bins;              /* GROUND_BINS */
	struct ground_up_record *records;
	struct ground_sort_record *sorted;
	long room, held;                 /* records' */
	unsigned int bin, bin_count;     /* the range in hand */
	unsigned int most;               /* a range's cap this bake */
	float high[2];
	unsigned char *index;            /* 6 B a leaf, the frame after them at the end */
	unsigned int index_room, index_bytes;
	unsigned char *out;              /* GROUND_OUT_BYTES */
	unsigned int out_held, entry_bytes;
	long up, class_n, leaves, refused, over15;
	unsigned long failed;
	unsigned int taken, peak;
} stream;
unsigned int ground_stream_most = 8192;
static void ground_stream_free(void);
static void ground_stream_add(long k, long i, float x, float y, float nz, unsigned int normal,
	unsigned int radiosity, float const *uv, unsigned int lightmap_uv);

static void ground_fetch_free(void)
{
	GROUND_FREE(fetch.index);
	GROUND_FREE(fetch.offset);
	memset(&fetch, 0, sizeof(fetch));
}

void ground_free(void)
{
	ground_fetch_free();
	ground_stream_free();
	GROUND_FREE(ground.pool_count);
	GROUND_FREE(ground.pool_offset);
	ground_list_free(&ground.up_adds);
	ground_list_free(&ground.class_adds);
	GROUND_FREE(ground.entries);
	GROUND_FREE(ground.entry_code);
	GROUND_FREE(ground.vertex_map);
	GROUND_FREE(ground.leaf_key);
	GROUND_FREE(ground.leaf_count);
	GROUND_FREE(ground.leaf_first);
	GROUND_FREE(ground.leaf_up);
	GROUND_FREE(ground.leaf_class);
	GROUND_FREE(ground.notup_material);
	GROUND_FREE(ground.notup_lit);
	GROUND_FREE(ground.pack_index);
	GROUND_FREE(ground.pack_entries);
	memset(&ground, 0, sizeof(ground));
	ground_on = 0;
	ground_notup_on = 0;
}

/* the heap's only: never user RAM outside it (lead 2026-12-10 04:5x) */
static void *ground_take(unsigned int bytes)
{
	void *p = malloc(bytes ? bytes : 4);

	if (p)
		memset(p, 0, bytes ? bytes : 4);
	return p;
}

static void ground_give_up(char const *what, unsigned int bytes)
{
	platform_log("s1ground: bsp %d: no memory for %s, %u bytes, skipped", ground.bsp, what, bytes);
	ground_free();
}

void ground_begin(int bsp_index, long materials)
{
	ground_free();
	ground.bsp = bsp_index;
	ground.materials = materials;
	ground.pool_count = (long *)ground_take((unsigned int)materials * sizeof(long));
	ground.pool_offset = (long *)ground_take((unsigned int)materials * sizeof(long));
	ground.up_adds.size = (unsigned int)sizeof(struct ground_up_record);
	ground.class_adds.size = (unsigned int)sizeof(struct ground_add_record);
	ground.up_adds.chunk = (void **)ground_take(GROUND_CHUNKS_MOST * sizeof(void *));
	ground.class_adds.chunk = (void **)ground_take(GROUND_CHUNKS_MOST * sizeof(void *));
	if (!ground.pool_count || !ground.pool_offset || !ground.up_adds.chunk || !ground.class_adds.chunk)
	{
		ground_give_up("the pools and adds", (unsigned int)(materials * 8 + 2 * GROUND_CHUNKS_MOST * sizeof(void *)));
		return;
	}
	ground_on = 1;
}

void ground_add(long k, long i, float x, float y, float nz, unsigned int normal, unsigned int radiosity,
	float const *uv, unsigned int lightmap_uv)
{
	struct ground_list *l;
	struct ground_add_record *a;
	long c;
	int up;

	if (stream.on)
	{
		ground_stream_add(k, i, x, y, nz, normal, radiosity, uv, lightmap_uv);
		return;
	}
	if (!ground_on || nz < GROUND_CLASS_NZ)
		return;
	if (k < 0 || k >= ground.materials || i < 0 || i >= (1L << 20))
	{
		/* the words are the bake's checked pack read: only an id past its bits fails */
		ground.failed++;
		return;
	}
	up = nz >= GROUND_UP_NZ;
	l = up ? &ground.up_adds : &ground.class_adds;
	c = l->count >> GROUND_CHUNK_SHIFT;
	if (c >= GROUND_CHUNKS_MOST)
	{
		ground.failed++;
		return;
	}
	if (!l->chunk[c])
	{
		l->chunk[c] = ground_take((unsigned int)GROUND_CHUNK * l->size);
		if (!l->chunk[c])
		{
			ground_give_up("the adds", (unsigned int)GROUND_CHUNK * l->size);
			return;
		}
	}
	a = (struct ground_add_record *)ground_list_at(l, l->count++);
	a->id = ((unsigned int)k << 20) | (unsigned int)i;
	a->x = x;
	a->y = y;
	a->normal = normal;
	a->radiosity = radiosity;
	if (up)
	{
		struct ground_up_record *u = (struct ground_up_record *)a;

		u->uv[0] = uv[0];
		u->uv[1] = uv[1];
		u->lightmap_uv = lightmap_uv;
		ground.up_count++;
	}
	if (i + 1 > ground.pool_count[k])
		ground.pool_count[k] = i + 1;
}

/* s1-notup: after ground_begin, the per-material counts */
void ground_notup_begin(void)
{
	if (!ground_on)
		return;
	ground.notup_material = (unsigned long *)ground_take((unsigned int)ground.materials * 8 * sizeof(unsigned long));
	ground.notup_lit = (unsigned char *)ground_take((unsigned int)ground.materials);
	if (!ground.notup_material || !ground.notup_lit)
	{
		ground_give_up("the not-up counts", (unsigned int)ground.materials * (8 * sizeof(unsigned long) + 1));
		return;
	}
	ground_notup_on = 1;
}

static int ground_bucket(float nz)
{
	return nz >= 0.7f ? 0 : nz >= 0.3f ? 1 : nz >= -0.3f ? 2 : 3;
}

/* s1-notup: each raw vertex of pool k at the bake, by its unpacked n.z */
void ground_bake_normal(long k, float nz, int lit)
{
	int b;

	if (!ground_notup_on || k < 0 || k >= ground.materials)
		return;
	b = ground_bucket(nz);
	ground.bake[b]++;
	ground.notup_material[k * 8 + b]++;
	ground.notup_lit[k] = (unsigned char)(lit != 0);
}

/* s1-notup: a not-up ask (ground_ask returned 1), its n.z if read (have) and
 * the engine caller ground_caller holds */
void ground_notup(long k, int have, float nz)
{
	int b = have ? ground_bucket(nz) : 4, c;

	if (!ground_notup_on)
		return;
	ground.ask_bucket[b]++;
	if (b < 4 && k >= 0 && k < ground.materials)
		ground.notup_material[k * 8 + 4 + b]++;
	for (c = 0; c < GROUND_CALLERS; c++)
		if (ground.caller_at[c] == ground_caller || !ground.caller_count[c])
		{
			ground.caller_at[c] = ground_caller;
			ground.caller_count[c]++;
			return;
		}
	ground.caller_other++;
}

/* s1-notup: three lines beside s1ground's frame line, at the same counts.
 * Classes: verts = asked materials' not-up vertices; tight = theirs only in
 * the buckets they were asked in */
static void ground_notup_print(unsigned long frame)
{
	char text[440];
	int c, n = 0, top;
	long k, materials_asked = 0;
	unsigned long verts = 0, tight = 0;
	long best[8];

	if (!ground_notup_on)
		return;
	n += snprintf(text + n, sizeof(text) - (size_t)n, "s1notup: frame %lu: not-up %lu callers", frame, ground.not_up);
	for (c = 0; c < GROUND_CALLERS && ground.caller_count[c] && n < 380; c++)
		n += snprintf(text + n, sizeof(text) - (size_t)n, " 0x%08x:%lu", ground.caller_at[c], ground.caller_count[c]);
	platform_log("%s other %lu; n.z 0.3-0.7 %lu -0.3-0.3 %lu below %lu up %lu unread %lu", text, ground.caller_other,
		ground.ask_bucket[1], ground.ask_bucket[2], ground.ask_bucket[3], ground.ask_bucket[0], ground.ask_bucket[4]);
	for (top = 0; top < 8; top++)
		best[top] = -1;
	for (k = 0; k < ground.materials; k++)
	{
		unsigned long const *m = &ground.notup_material[k * 8];
		unsigned long asks = m[4] + m[5] + m[6] + m[7];
		int b;

		if (!asks)
			continue;
		materials_asked++;
		verts += m[1] + m[2] + m[3];
		for (b = 0; b < 4; b++)
			if (m[4 + b])
				tight += m[b];
		for (top = 0; top < 8; top++)
		{
			unsigned long const *o = best[top] < 0 ? NULL : &ground.notup_material[best[top] * 8];

			if (!o || asks > o[4] + o[5] + o[6] + o[7])
			{
				memmove(&best[top + 1], &best[top], (size_t)(7 - top) * sizeof(best[0]));
				best[top] = k;
				break;
			}
		}
	}
	platform_log("s1notup: frame %lu: bsp %d materials-asked %ld class verts %lu tight %lu", frame, ground.bsp,
		materials_asked, verts, tight);
	n = snprintf(text, sizeof(text), "s1notup: frame %lu: top (k lit asks/0.3-0.7,-0.3-0.3,below verts)", frame);
	for (top = 0; top < 8 && best[top] >= 0 && n < 380; top++)
	{
		unsigned long const *m = &ground.notup_material[best[top] * 8];

		n += snprintf(text + n, sizeof(text) - (size_t)n, " %ld %d %lu,%lu,%lu/%lu,%lu,%lu", best[top],
			ground.notup_lit[best[top]], m[5], m[6], m[7], m[1], m[2], m[3]);
	}
	platform_log("%s", text);
}

/* the point's full-depth Morton code: x and y over the up vertices' box to
 * 16 bits each, interleaved from the top level down, x the low bit a level */
static unsigned int ground_code_in(float const *low, float const *scale, float x, float y)
{
	float fx = (x - low[0]) * scale[0], fy = (y - low[1]) * scale[1];
	unsigned int qx, qy, code = 0;
	int b;

	qx = fx <= 0.0f ? 0u : fx >= 65535.0f ? 65535u : (unsigned int)fx;
	qy = fy <= 0.0f ? 0u : fy >= 65535.0f ? 65535u : (unsigned int)fy;
	for (b = 15; b >= 0; b--)
		code = (code << 2) | (((qy >> b) & 1u) << 1) | ((qx >> b) & 1u);
	return code;
}

static unsigned int ground_code(float x, float y)
{
	return ground_code_in(ground.low, ground.scale, x, y);
}

static int ground_sort_compare(void const *a, void const *b)
{
	unsigned int ca = ((struct ground_sort_record const *)a)->code, cb = ((struct ground_sort_record const *)b)->code;

	if (ca != cb)
		return ca < cb ? -1 : 1;
	ca = ((struct ground_sort_record const *)a)->at;
	cb = ((struct ground_sort_record const *)b)->at;
	return ca < cb ? -1 : ca > cb;
}

/* the leaves ground_node will write for sorted codes [from, to) at depth:
 * the same split, counting only */
static long ground_leaves_of(struct ground_sort_record const *sorted, long from, long to, int depth)
{
	long n = to - from, up = 0, e, leaves = 0;
	int q, shift = 30 - 2 * depth;

	if (n <= 0)
		return 0;
	for (e = from; e < to; e++)
		up += !(sorted[e].at & GROUND_AT_CLASS);
	if ((up <= GROUND_LEAF_MOST && n - up <= GROUND_LEAF_MOST) || depth == GROUND_DEPTH_MOST)
		return 1;
	for (q = 0; q < 4; q++)
	{
		long end = from;

		while (end < to && (long)((sorted[end].code >> shift) & 3u) == q)
			end++;
		leaves += ground_leaves_of(sorted, from, end, depth + 1);
		from = end;
	}
	return leaves;
}

/* sorted codes [from, to) under the node at depth with path key: a leaf, or
 * its four quadrants in order */
static void ground_node(struct ground_sort_record const *sorted, long from, long to, int depth, unsigned int key)
{
	long n = to - from, up = 0, e;
	int q;

	if (n <= 0)
		return;
	for (e = from; e < to; e++)
		up += !(sorted[e].at & GROUND_AT_CLASS);
	if ((up <= GROUND_LEAF_MOST && n - up <= GROUND_LEAF_MOST) || depth == GROUND_DEPTH_MOST)
	{
		long l = ground.leaves++, class_n = n - up;
		int pass;

		ground.leaf_key[l] = key;
		ground.leaf_count[l] = (unsigned char)((up > 15 ? 15 : up) << 4 | (class_n > 15 ? 15 : class_n));
		ground.leaf_first[l] = (unsigned int)ground.entry_bytes;
		ground.leaf_up[l] = (unsigned short)(up > 65535 ? 65535 : up);
		ground.leaf_class[l] = (unsigned short)(class_n > 65535 ? 65535 : class_n);
		/* up entries first, then class, each in Morton order */
		for (pass = 1; pass >= 0; pass--)
			for (e = from; e < to; e++)
			{
				int a_up = !(sorted[e].at & GROUND_AT_CLASS);
				struct ground_add_record const *a;
				unsigned char *entry = ground.entries + ground.entry_bytes;
				long kk, i;

				if (a_up != pass)
					continue;
				a = ground_add_at(sorted[e].at);
				kk = (long)(a->id >> 20);
				i = (long)(a->id & 0xfffffu);
				memcpy(entry, &a->id, 4);
				memcpy(entry + 4, &a->normal, 4);
				memcpy(entry + 8, &a->radiosity, 4);
				if (a_up)
				{
					struct ground_up_record const *u = (struct ground_up_record const *)a;

					memcpy(entry + 12, u->uv, 8);
					memcpy(entry + 20, &u->lightmap_uv, 4);
				}
				ground.entry_bytes += a_up ? GROUND_UP_BYTES : GROUND_CLASS_BYTES;
				ground.entry_code[ground.written] = sorted[e].code;
				ground.vertex_map[ground.pool_offset[kk] + i] = (unsigned int)(++ground.written);
			}
		if (up > GROUND_LEAF_MOST || class_n > GROUND_LEAF_MOST)
			ground.deep++;
		if (up > 15 || class_n > 15)
			ground.over15++;
		if (n > ground.most)
			ground.most = (int)n;
		if (up > ground.most_up)
			ground.most_up = (int)up;
		if (class_n > ground.most_class)
			ground.most_class = (int)class_n;
		if (depth > ground.depth)
			ground.depth = depth;
		return;
	}
	{
		int shift = 30 - 2 * depth;
		long at = from;

		for (q = 0; q < 4; q++)
		{
			long end = at;

			while (end < to && (long)((sorted[end].code >> shift) & 3u) == q)
				end++;
			ground_node(sorted, at, end, depth + 1, key | ((unsigned int)q << shift));
			at = end;
		}
	}
}

void ground_end(void)
{
	long e, k, count, total = 0;
	struct ground_sort_record *sorted;
	float high[2];
	unsigned int bytes;
	long class_count, leaves;
	unsigned long index_bytes;

	if (!ground_on)
		return;
	if (ground_notup_on)
		platform_log("s1notup: bsp %d: vertices %lu up %lu n.z 0.3-0.7 %lu -0.3-0.3 %lu below %lu", ground.bsp,
			ground.bake[0] + ground.bake[1] + ground.bake[2] + ground.bake[3], ground.bake[0], ground.bake[1],
			ground.bake[2], ground.bake[3]);
	count = ground.up_adds.count + ground.class_adds.count;
	for (k = 0; k < ground.materials; k++)
	{
		ground.pool_offset[k] = total;
		total += ground.pool_count[k];
	}
	ground.vertices = total;
	ground.low[0] = ground.low[1] = 1e30f;
	high[0] = high[1] = -1e30f;
	for (e = 0; e < count; e++)
	{
		struct ground_add_record const *a = ground_add_at(ground_at_of(e));

		if (a->x < ground.low[0]) ground.low[0] = a->x;
		if (a->x > high[0]) high[0] = a->x;
		if (a->y < ground.low[1]) ground.low[1] = a->y;
		if (a->y > high[1]) high[1] = a->y;
	}
	ground.scale[0] = high[0] > ground.low[0] ? 65536.0f / (high[0] - ground.low[0]) : 0.0f;
	ground.scale[1] = high[1] > ground.low[1] ? 65536.0f / (high[1] - ground.low[1]) : 0.0f;
	bytes = (unsigned int)count * sizeof(*sorted);
	sorted = (struct ground_sort_record *)ground_take(bytes);
	class_count = count - ground.up_count;
	if (!sorted)
	{
		ground_give_up("the cells' sort", bytes);
		return;
	}
	for (e = 0; e < count; e++)
	{
		struct ground_add_record const *a;

		sorted[e].at = ground_at_of(e);
		a = ground_add_at(sorted[e].at);
		sorted[e].code = ground_code(a->x, a->y);
	}
	ground.entry_count = count;
	qsort(sorted, (size_t)count, sizeof(*sorted), ground_sort_compare);
	/* the leaf arrays are taken at the true leaf count, not one an entry
	 * (s1fcells-emu2: c20 bsp 2's leaf_up at count x 2 failed at 64 MB) */
	leaves = ground_leaves_of(sorted, 0, count, 0);
	ground.entries = (unsigned char *)ground_take((unsigned int)(ground.up_count * GROUND_UP_BYTES +
		class_count * GROUND_CLASS_BYTES));
	ground.entry_code = (unsigned int *)ground_take((unsigned int)count * 4);
	ground.vertex_map = (unsigned int *)ground_take((unsigned int)total * 4);
	ground.leaf_key = (unsigned int *)ground_take((unsigned int)leaves * 4);
	ground.leaf_count = (unsigned char *)ground_take((unsigned int)leaves);
	ground.leaf_first = (unsigned int *)ground_take((unsigned int)leaves * 4);
	ground.leaf_up = (unsigned short *)ground_take((unsigned int)leaves * 2);
	ground.leaf_class = (unsigned short *)ground_take((unsigned int)leaves * 2);
	if (!ground.entries || !ground.entry_code || !ground.vertex_map || !ground.leaf_key || !ground.leaf_count ||
		!ground.leaf_first || !ground.leaf_up || !ground.leaf_class)
	{
		GROUND_FREE(sorted);
		ground_give_up("the cells", bytes + (unsigned int)(ground.up_count * GROUND_UP_BYTES + class_count *
			GROUND_CLASS_BYTES + count * 4 + leaves * 13) + (unsigned int)total * 4);
		return;
	}
	/* the leaves write the entries, the map and the x, y */
	ground_node(sorted, 0, count, 0, 0u);
	GROUND_FREE(sorted);
	ground_list_free(&ground.up_adds);
	ground_list_free(&ground.class_adds);
	index_bytes = (unsigned long)ground.leaves * GROUND_INDEX_BYTES;
	/* the class's bound as text: GROUND_CLASS_NZ, no float printf */
	platform_log("s1ground: bsp %d: class n.z>=-0.3 entries up %ld class %ld leaves %ld KB %lu index KB %lu depth %d "
		"deep %d largest-leaf %d (up %d class %d) over15 %ld words failed %ld written %ld", ground.bsp, ground.up_count, class_count, ground.leaves, (ground.entry_bytes + index_bytes + 1023) / 1024,
		(index_bytes + 1023) / 1024, ground.depth, ground.deep, ground.most, ground.most_up, ground.most_class,
		ground.over15, ground.failed, ground.written);
}

unsigned int ground_sum(unsigned int h, void const *data, unsigned int bytes)
{
	unsigned char const *x = (unsigned char const *)data;
	unsigned int b;

	for (b = 0; b < bytes; b++)
		h = (h ^ x[b]) * 16777619u;
	return h;
}

/* s1f-fetch (5): a take counted in the peak; given back by ground_stream_give */
static void *ground_stream_take(unsigned int bytes)
{
	void *p = ground_take(bytes);

	if (p)
	{
		stream.taken += bytes;
		if (stream.taken > stream.peak)
			stream.peak = stream.taken;
	}
	return p;
}

static void ground_stream_give(void *p, unsigned int bytes)
{
	if (p)
	{
		free(p);
		stream.taken -= bytes;
	}
}

/* the scratch back; the index span stays for ground_stream_spans */
static void ground_stream_scratch_free(void)
{
	ground_stream_give(stream.box, (unsigned int)stream.materials * sizeof(*stream.box));
	ground_stream_give(stream.bins, GROUND_BINS * 4);
	ground_stream_give(stream.records, (unsigned int)stream.room * sizeof(*stream.records));
	ground_stream_give(stream.sorted, (unsigned int)stream.room * sizeof(*stream.sorted));
	ground_stream_give(stream.out, GROUND_OUT_BYTES);
	stream.box = NULL;
	stream.bins = NULL;
	stream.records = NULL;
	stream.sorted = NULL;
	stream.out = NULL;
	stream.room = 0;
}

static void ground_stream_free(void)
{
	ground_stream_scratch_free();
	GROUND_FREE(stream.index);
	memset(&stream, 0, sizeof(stream));
}

static void ground_stream_give_up(char const *what, unsigned int bytes)
{
	platform_log("s1ground: bsp %d: no memory for %s, %u bytes, skipped (peak %u bytes)", stream.bsp, what, bytes,
		stream.peak);
	ground_stream_free();
}

int ground_stream_begin(int bsp_index, long materials, unsigned int outside,
	int (*put)(void const *data, unsigned int bytes))
{
	long k;

	ground_free();
	stream.bsp = bsp_index;
	stream.materials = materials;
	stream.put = put;
	stream.taken = stream.peak = outside;
	stream.pass = -1;
	stream.box = (struct ground_material_box *)ground_stream_take((unsigned int)materials * sizeof(*stream.box));
	stream.bins = (unsigned int *)ground_stream_take(GROUND_BINS * 4);
	stream.out = (unsigned char *)ground_stream_take(GROUND_OUT_BYTES);
	if (!stream.box || !stream.bins || !stream.out)
	{
		ground_stream_give_up("the ranges", (unsigned int)materials * sizeof(*stream.box) + GROUND_BINS * 4 +
			GROUND_OUT_BYTES);
		return 0;
	}
	for (k = 0; k < materials; k++)
	{
		stream.box[k].low[0] = stream.box[k].low[1] = 1e30f;
		stream.box[k].high[0] = stream.box[k].high[1] = -1e30f;
	}
	ground.low[0] = ground.low[1] = 1e30f;
	stream.high[0] = stream.high[1] = -1e30f;
	stream.on = 1;
	return 1;
}

static void ground_stream_add(long k, long i, float x, float y, float nz, unsigned int normal,
	unsigned int radiosity, float const *uv, unsigned int lightmap_uv)
{
	unsigned int code;
	int up;

	if (nz < GROUND_CLASS_NZ)
		return;
	if (k < 0 || k >= stream.materials || i < 0 || i >= (1L << 20))
	{
		if (!stream.pass)
			stream.failed++;
		return;
	}
	up = nz >= GROUND_UP_NZ;
	if (!stream.pass)
	{
		struct ground_material_box *b = &stream.box[k];

		b->count++;
		if (x < b->low[0]) b->low[0] = x;
		if (x > b->high[0]) b->high[0] = x;
		if (y < b->low[1]) b->low[1] = y;
		if (y > b->high[1]) b->high[1] = y;
		if (x < ground.low[0]) ground.low[0] = x;
		if (x > stream.high[0]) stream.high[0] = x;
		if (y < ground.low[1]) ground.low[1] = y;
		if (y > stream.high[1]) stream.high[1] = y;
		if (up)
			stream.up++;
		else
			stream.class_n++;
		return;
	}
	code = ground_code(x, y);
	if (stream.pass == 1)
	{
		stream.bins[code >> (32 - 2 * GROUND_RANGE_DEPTH)]++;
		return;
	}
	if ((code >> (32 - 2 * GROUND_RANGE_DEPTH)) - stream.bin >= stream.bin_count || stream.held >= stream.room)
		return;
	{
		struct ground_up_record *r = &stream.records[stream.held];

		r->add.id = ((unsigned int)k << 20) | (unsigned int)i;
		r->add.x = x;
		r->add.y = y;
		r->add.normal = normal;
		r->add.radiosity = radiosity;
		if (up)
		{
			r->uv[0] = uv[0];
			r->uv[1] = uv[1];
			r->lightmap_uv = lightmap_uv;
		}
		/* sorted by code, then as ground_end's: up before class, each in
		 * the order added */
		stream.sorted[stream.held].code = code;
		stream.sorted[stream.held].at = (unsigned int)stream.held | (up ? 0u : GROUND_AT_CLASS);
		stream.held++;
	}
}

/* the next range from stream.bin on that holds vertices: the largest node
 * starting there with at most most of them (or the deepest). 0: none left */
static int ground_stream_range(unsigned int most, unsigned int *count)
{
	while (stream.bin < GROUND_BINS)
	{
		unsigned int size = GROUND_BINS, n, b;

		for (;;)
		{
			if (!(stream.bin % size))
			{
				for (n = 0, b = 0; b < size; b++)
					n += stream.bins[stream.bin + b];
				if (n <= most || size == 1)
					break;
			}
			size /= 4;
		}
		stream.bin_count = size;
		if (n)
		{
			*count = n;
			return 1;
		}
		stream.bin += size;
	}
	return 0;
}

static void ground_stream_flush(void)
{
	if (stream.out_held && !stream.failed_put && !stream.put(stream.out, stream.out_held))
		stream.failed_put = 1;
	stream.out_held = 0;
}

/* a leaf's 6 index bytes; room kept for the frame after the last */
static int ground_stream_index(unsigned int key, unsigned int up, unsigned int class_n)
{
	unsigned char *x;

	if (stream.index_bytes + 6 + GROUND_FRAME_BYTES > stream.index_room)
	{
		unsigned int room = stream.index_room + GROUND_INDEX_STEP;
		unsigned char *grown = (unsigned char *)ground_stream_take(room);

		if (!grown)
			return 0;
		if (stream.index_bytes)
			memcpy(grown, stream.index, stream.index_bytes);
		ground_stream_give(stream.index, stream.index_room);
		stream.index = grown;
		stream.index_room = room;
	}
	x = stream.index + stream.index_bytes;
	memcpy(x, &key, 4);
	x[4] = (unsigned char)up;
	x[5] = (unsigned char)class_n;
	stream.index_bytes += 6;
	return 1;
}

/* ground_node over the range's sorted records, written out: the same split,
 * the same leaves and bytes (a leaf over 255 refused, as ground_pack_spans) */
static int ground_stream_node(long from, long to, int depth, unsigned int key)
{
	struct ground_sort_record const *sorted = stream.sorted;
	long n = to - from, up = 0, e, class_n;
	int q, pass, gone;

	if (n <= 0)
		return 1;
	for (e = from; e < to; e++)
		up += !(sorted[e].at & GROUND_AT_CLASS);
	class_n = n - up;
	if (!((up <= GROUND_LEAF_MOST && class_n <= GROUND_LEAF_MOST) || depth == GROUND_DEPTH_MOST))
	{
		int shift = 30 - 2 * depth;
		long at = from;

		for (q = 0; q < 4; q++)
		{
			long end = at;

			while (end < to && (long)((sorted[end].code >> shift) & 3u) == q)
				end++;
			if (!ground_stream_node(at, end, depth + 1, key | ((unsigned int)q << shift)))
				return 0;
			at = end;
		}
		return 1;
	}
	gone = up > 255 || class_n > 255;
	if (!ground_stream_index(key, gone ? 0u : (unsigned int)up, gone ? 0u : (unsigned int)class_n))
		return 0;
	stream.leaves++;
	stream.refused += gone;
	for (pass = 1; pass >= 0 && !gone; pass--)
		for (e = from; e < to; e++)
		{
			int a_up = !(sorted[e].at & GROUND_AT_CLASS);
			struct ground_up_record const *r;
			unsigned char *entry;

			if (a_up != pass)
				continue;
			r = &stream.records[sorted[e].at & ~GROUND_AT_CLASS];
			if (stream.out_held + GROUND_UP_BYTES > GROUND_OUT_BYTES)
				ground_stream_flush();
			entry = stream.out + stream.out_held;
			memcpy(entry, &r->add.id, 4);
			memcpy(entry + 4, &r->add.normal, 4);
			memcpy(entry + 8, &r->add.radiosity, 4);
			if (a_up)
			{
				memcpy(entry + 12, r->uv, 8);
				memcpy(entry + 20, &r->lightmap_uv, 4);
			}
			stream.out_held += a_up ? GROUND_UP_BYTES : GROUND_CLASS_BYTES;
			stream.entry_bytes += a_up ? GROUND_UP_BYTES : GROUND_CLASS_BYTES;
		}
	if (up > GROUND_LEAF_MOST || class_n > GROUND_LEAF_MOST)
		ground.deep++;
	if (up > 15 || class_n > 15)
		stream.over15++;
	if (n > ground.most)
		ground.most = (int)n;
	if (up > ground.most_up)
		ground.most_up = (int)up;
	if (class_n > ground.most_class)
		ground.most_class = (int)class_n;
	if (depth > ground.depth)
		ground.depth = depth;
	return 1;
}

/* the counts are in: the ranges' buffers at the largest range's size, the cap
 * halved while the heap can't give them */
static int ground_stream_buffers(void)
{
	unsigned int most;

	for (most = ground_stream_most; most; most /= 2)
	{
		unsigned int n, largest = 0;
		long ranges = 0;

		for (stream.bin = 0; ground_stream_range(most, &n); stream.bin += stream.bin_count, ranges++)
			if (n > largest)
				largest = n;
		stream.records = (struct ground_up_record *)ground_stream_take(largest * sizeof(*stream.records));
		stream.sorted = (struct ground_sort_record *)ground_stream_take(largest * sizeof(*stream.sorted));
		stream.room = (long)largest;
		if (stream.records && stream.sorted)
		{
			stream.most = most;
			stream.ranges = ranges;
			stream.bin = 0;
			return 1;
		}
		ground_stream_give(stream.records, largest * sizeof(*stream.records));
		ground_stream_give(stream.sorted, largest * sizeof(*stream.sorted));
		stream.records = NULL;
		stream.sorted = NULL;
		stream.room = 0;
		if (most <= 512)
			break;
	}
	return 0;
}

int ground_stream_pass(void)
{
	unsigned int n;

	if (!stream.on)
		return 0;
	if (stream.pass < 0)
	{
		stream.pass = 0;
		stream.passes = 1;
		return 1;
	}
	if (!stream.pass)
	{
		if (!(stream.up + stream.class_n))
		{
			platform_log("s1ground: bsp %d: no vertices in the class", stream.bsp);
			ground_stream_free();
			return 0;
		}
		ground.scale[0] = stream.high[0] > ground.low[0] ? 65536.0f / (stream.high[0] - ground.low[0]) : 0.0f;
		ground.scale[1] = stream.high[1] > ground.low[1] ? 65536.0f / (stream.high[1] - ground.low[1]) : 0.0f;
		stream.pass = 1;
		stream.passes++;
		return 1;
	}
	if (stream.pass == 1)
	{
		if (!ground_stream_buffers() || !ground_stream_range(stream.most, &n))
		{
			ground_stream_give_up("a range", ground_stream_most * (unsigned int)(sizeof(*stream.records) +
				sizeof(*stream.sorted)));
			return 0;
		}
		stream.pass = 2;
		stream.passes++;
		stream.held = 0;
		return 1;
	}
	/* a range's vertices are all in */
	qsort(stream.sorted, (size_t)stream.held, sizeof(*stream.sorted), ground_sort_compare);
	{
		/* the range's node: its depth and path key */
		unsigned int size = stream.bin_count;
		int depth = GROUND_RANGE_DEPTH;

		for (; size > 1; size /= 4)
			depth--;
		if (!ground_stream_node(0, stream.held, depth, stream.bin << (32 - 2 * GROUND_RANGE_DEPTH)))
		{
			ground_stream_give_up("the index", stream.index_room + GROUND_INDEX_STEP);
			return 0;
		}
	}
	stream.bin += stream.bin_count;
	if (ground_stream_range(stream.most, &n))
	{
		stream.passes++;
		stream.held = 0;
		return 1;
	}
	ground_stream_flush();
	stream.on = 0;
	if (stream.failed_put)
	{
		platform_log("s1ground: bsp %d: the pack didn't take the entries", stream.bsp);
		ground_stream_free();
		return 0;
	}
	memcpy(stream.index + stream.index_bytes, ground.low, 8);
	memcpy(stream.index + stream.index_bytes + 8, ground.scale, 8);
	stream.index_bytes += GROUND_FRAME_BYTES;
	stream.done = 1;
	platform_log("s1ground: bsp %d: class n.z>=-0.3 entries up %ld class %ld leaves %ld KB %lu index KB %lu depth %d "
		"deep %ld largest-leaf %d (up %d class %d) over15 %ld words failed %lu written %ld", stream.bsp, stream.up,
		stream.class_n, stream.leaves,
		((unsigned long)stream.entry_bytes + (unsigned long)stream.leaves * GROUND_INDEX_BYTES + 1023) / 1024,
		((unsigned long)stream.leaves * GROUND_INDEX_BYTES + 1023) / 1024, ground.depth, (long)ground.deep,
		ground.most, ground.most_up, ground.most_class, stream.over15, stream.failed, stream.up + stream.class_n);
	ground_stream_scratch_free();
	platform_log("s1ground: bsp %d peak %u bytes (ranges %ld, passes %ld, range cap %u)", stream.bsp, stream.peak,
		stream.ranges, stream.passes, stream.most);
	return 0;
}

/* does pool k have a vertex the pass in hand takes: all in pass 0; in a
 * range's, its x, y box over the range's square */
int ground_stream_wants(long k)
{
	struct ground_material_box const *b;
	unsigned int low, high, key, side, kx = 0, ky = 0, qx0, qx1, qy0, qy1, size;
	int bit, depth = GROUND_RANGE_DEPTH;

	if (!stream.on || k < 0 || k >= stream.materials)
		return 0;
	if (!stream.pass)
		return 1;
	b = &stream.box[k];
	if (!b->count)
		return 0;
	if (stream.pass == 1)
		return 1;
	/* the box's corners as codes (x the even bits, y the odd) */
	low = ground_code(b->low[0], b->low[1]);
	high = ground_code(b->high[0], b->high[1]);
	for (size = stream.bin_count; size > 1; size /= 4)
		depth--;
	key = stream.bin << (32 - 2 * GROUND_RANGE_DEPTH);
	side = depth ? 0x10000u >> depth : 0x10000u;
	qx0 = qx1 = qy0 = qy1 = 0;
	for (bit = 15; bit >= 0; bit--)
	{
		kx |= ((key >> (2 * bit)) & 1u) << bit;
		ky |= ((key >> (2 * bit + 1)) & 1u) << bit;
		qx0 |= ((low >> (2 * bit)) & 1u) << bit;
		qy0 |= ((low >> (2 * bit + 1)) & 1u) << bit;
		qx1 |= ((high >> (2 * bit)) & 1u) << bit;
		qy1 |= ((high >> (2 * bit + 1)) & 1u) << bit;
	}
	return qx1 >= kx && qx0 < kx + side && qy1 >= ky && qy0 < ky + side;
}

int ground_stream_spans(int bsp_index, void const **index, unsigned int *index_bytes, unsigned int *entry_bytes,
	unsigned long *refused)
{
	if (!stream.done || stream.bsp != bsp_index)
		return 0;
	*index = stream.index;
	*index_bytes = stream.index_bytes;
	*entry_bytes = stream.entry_bytes;
	*refused = (unsigned long)stream.refused;
	return 1;
}

/* s1f-fetch (1): bsp's two pack spans from ground_end's cells. The index, a
 * leaf {4 B Morton key, 1 B up count, 1 B class count} with true counts; the
 * entries as ground_end laid them (a leaf's up 24 B, then its class 12 B), so
 * a leaf's byte offset is the prefix of 24 x up + 12 x class. A leaf with
 * more than 255 of either kind is refused: indexed with counts 0 and its
 * entries left out (a copy without them, taken only then), and counted. sum:
 * FNV-1a over the index then the entries. 0: bsp has no cells */
int ground_pack_spans(int bsp_index, void const **index, unsigned int *index_bytes, void const **entries,
	unsigned int *entry_bytes, unsigned long *refused, unsigned int *sum)
{
	long l, gone = 0;
	unsigned int kept = 0, at, h = 2166136261u, b;
	unsigned char *x;

	*refused = 0;
	if (!ground.entries || ground.bsp != bsp_index || ground.leaves <= 0)
		return 0;
	GROUND_FREE(ground.pack_index);
	GROUND_FREE(ground.pack_entries);
	ground.pack_index = NULL;
	ground.pack_entries = NULL;
	ground.pack_index = (unsigned char *)ground_take((unsigned int)ground.leaves * 6 + GROUND_FRAME_BYTES);
	if (!ground.pack_index)
		return 0;
	for (l = 0; l < ground.leaves; l++)
	{
		unsigned int up = ground.leaf_up[l], class_n = ground.leaf_class[l];

		x = ground.pack_index + 6 * l;
		memcpy(x, &ground.leaf_key[l], 4);
		if (up > 255 || class_n > 255)
		{
			gone++;
			up = class_n = 0;
		}
		x[4] = (unsigned char)up;
		x[5] = (unsigned char)class_n;
		kept += up * GROUND_UP_BYTES + class_n * GROUND_CLASS_BYTES;
	}
	if (gone)
	{
		/* the kept leaves' entries in order, from each leaf's first byte */
		ground.pack_entries = (unsigned char *)ground_take(kept);
		if (!ground.pack_entries)
		{
			GROUND_FREE(ground.pack_index);
			ground.pack_index = NULL;
			return 0;
		}
		for (l = 0, at = 0; l < ground.leaves; l++)
		{
			unsigned int bytes = ground.pack_index[6 * l + 4] * GROUND_UP_BYTES +
				ground.pack_index[6 * l + 5] * GROUND_CLASS_BYTES;

			memcpy(ground.pack_entries + at, ground.entries + ground.leaf_first[l], bytes);
			at += bytes;
		}
	}
	*index = ground.pack_index;
	memcpy(ground.pack_index + 6 * ground.leaves, ground.low, 8);
	memcpy(ground.pack_index + 6 * ground.leaves + 8, ground.scale, 8);
	*index_bytes = (unsigned int)ground.leaves * 6 + GROUND_FRAME_BYTES;
	*entries = gone ? ground.pack_entries : ground.entries;
	*entry_bytes = kept;
	*refused = (unsigned long)gone;
	/* (the leaves only, not the frame after them) */
	for (x = ground.pack_index, b = 0; b < (unsigned int)ground.leaves * 6; b++)
		h = (h ^ x[b]) * 16777619u;
	for (x = (unsigned char *)*entries, b = 0; b < kept; b++)
		h = (h ^ x[b]) * 16777619u;
	*sum = h;
	return 1;
}

/* s1f-fetch (2), at the bsp's load (from the pack or just baked): the cells,
 * their scratch and any held index freed (ground_ask then answers nothing),
 * and a buffer for the index span taken; NULL when it can't be had */
void *ground_fetch_begin(int bsp_index, unsigned int index_bytes)
{
	ground_free();
	fetch.bsp = bsp_index;
	if (index_bytes <= GROUND_FRAME_BYTES || (index_bytes - GROUND_FRAME_BYTES) % 6)
		return NULL;
	fetch.index = (unsigned char *)ground_take(index_bytes);
	if (fetch.index)
		fetch.leaves = (long)((index_bytes - GROUND_FRAME_BYTES) / 6);
	return fetch.index;
}

/* read: the index came whole. The leaves' offsets made and checked against
 * the entries span's size; prints 's1fetch: bsp B index KB X leaves N refused
 * F' (refused: a leaf indexed 0/0, as no kept leaf is empty), else 'no cells'.
 * 1 when the index is held */
int ground_fetch_end(int read, unsigned int entries_at, unsigned int entries_bytes)
{
	long l;
	unsigned int at = 0;

	if (fetch.index && read && !fetch.offset)
		fetch.offset = (unsigned int *)ground_take((unsigned int)(fetch.leaves + 1) * 4);
	if (!fetch.offset)
	{
		platform_log("s1fetch: bsp %d no cells (index %s)", fetch.bsp, !fetch.index ? "none" : read ? "no memory" :
			"not read");
		ground_fetch_free();
		return 0;
	}
	for (l = 0; l < fetch.leaves; l++)
	{
		unsigned char const *x = fetch.index + 6 * l;

		fetch.offset[l] = at;
		at += x[4] * GROUND_UP_BYTES + x[5] * GROUND_CLASS_BYTES;
		fetch.refused += !x[4] && !x[5];
	}
	fetch.offset[fetch.leaves] = at;
	memcpy(fetch.low, fetch.index + 6 * fetch.leaves, 8);
	memcpy(fetch.scale, fetch.index + 6 * fetch.leaves + 8, 8);
	fetch.entries_at = entries_at;
	fetch.entries_bytes = entries_bytes;
	if (at != entries_bytes)
	{
		platform_log("s1fetch: bsp %d no cells (index sums %u bytes, entries span %u)", fetch.bsp, at, entries_bytes);
		ground_fetch_free();
		return 0;
	}
	platform_log("s1fetch: bsp %d index KB %u leaves %ld refused %ld", fetch.bsp,
		(unsigned int)(fetch.leaves * 6 + 1023) / 1024, fetch.leaves, fetch.refused);
	return 1;
}

/* the first leaf whose key is at or above code (leaves: none) */
static long ground_fetch_first(unsigned int code)
{
	long lo = 0, hi = fetch.leaves;

	while (lo < hi)
	{
		long mid = (lo + hi) / 2;
		unsigned int key;

		memcpy(&key, fetch.index + 6 * mid, 4);
		if (key < code)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo;
}

/* s1f-fetch (3): the camera at x, y. 0: no index, or still in the held node.
 * 1: a new node is held, the largest around the camera with at most
 * GROUND_NODE_MOST entries (the full-depth node whatever it holds); its
 * leaves are one key range, so its entries are *bytes (0 when empty) at *at in
 * the pack */
int ground_fetch_node(float x, float y, unsigned int *at, unsigned int *bytes)
{
	unsigned int code;
	int depth;

	if (!fetch.offset)
		return 0;
	code = ground_code_in(fetch.low, fetch.scale, x, y);
	if (fetch.node_held && (code & ~fetch.node_mask) == fetch.node_key)
		return 0;
	/* from the full depth up, while the node's entries stay under the most */
	for (depth = GROUND_DEPTH_MOST; depth >= 0; depth--)
	{
		unsigned int mask = depth ? (1u << (32 - 2 * depth)) - 1u : 0xffffffffu;
		unsigned int key = code & ~mask;
		long from = ground_fetch_first(key), l, n = 0;
		long to = (key | mask) == 0xffffffffu ? fetch.leaves : ground_fetch_first((key | mask) + 1u);

		for (l = from; l < to && n <= GROUND_NODE_MOST; l++)
			n += fetch.index[6 * l + 4] + fetch.index[6 * l + 5];
		if (n > GROUND_NODE_MOST && depth < GROUND_DEPTH_MOST)
			break;
		fetch.node_key = key;
		fetch.node_mask = mask;
		fetch.node_from = from;
		fetch.node_to = to;
	}
	fetch.node_held = 1;
	*at = fetch.entries_at + fetch.offset[fetch.node_from];
	*bytes = fetch.offset[fetch.node_to] - fetch.offset[fetch.node_from];
	return 1;
}

/* the held node let go (its read not asked, or failed): asked again */
void ground_fetch_drop(void)
{
	fetch.node_held = 0;
}

/* the held node's entries, read whole into node, in order: each one given to
 * each (when not NULL); 1 when one of them is vertex id's */
static int ground_fetch_walk(void const *node, unsigned int id, void (*each)(unsigned char const *entry, int up))
{
	unsigned char const *entry = (unsigned char const *)node;
	long l;
	int e;

	for (l = fetch.node_from; fetch.node_held && l < fetch.node_to; l++)
	{
		int up = fetch.index[6 * l + 4], n = up + fetch.index[6 * l + 5];

		for (e = 0; e < n; e++)
		{
			if (each)
				each(entry, e < up);
			else
			{
				unsigned int word;

				memcpy(&word, entry, 4);
				if (word == id)
					return 1;
			}
			entry += e < up ? GROUND_UP_BYTES : GROUND_CLASS_BYTES;
		}
	}
	return 0;
}

void ground_fetch_entries(void const *node, void (*each)(unsigned char const *entry, int up))
{
	ground_fetch_walk(node, 0u, each);
}

int ground_fetch_has(void const *node, unsigned int id)
{
	return ground_fetch_walk(node, id, NULL);
}

/* the light lookup asks pool k's vertex: found in the leaf the walk ends
 * in, lost (the walk ends in a leaf without it) or not in the class (returns
 * 1). Found, the entry's normal and radiosity (bytes 4-11 in both sizes) are
 * compared with the live lookup's, when it read them (have) */
int ground_ask(long k, int vertex_index, unsigned long frame, int have, unsigned int normal, unsigned int radiosity)
{
	unsigned int id, code, slot;
	long lo, hi, leaf;

	if (!ground.entries)
		return 0;
	if (frame != ground.last_frame && frame / 300 != ground.last_frame / 300)
	{
		platform_log("s1ground: frame %lu: asked %lu found %lu lost %lu not-in-class %lu mismatch %lu", frame,
			ground.asked, ground.found, ground.lost, ground.not_up, ground.mismatch);
		ground_notup_print(frame);
	}
	ground.last_frame = frame;
	ground.asked++;
	if (k < 0 || k >= ground.materials || vertex_index < 0 || vertex_index >= ground.pool_count[k] ||
		!(slot = ground.vertex_map[ground.pool_offset[k] + vertex_index]))
	{
		ground.not_up++;
		return 1;
	}
	id = ((unsigned int)k << 20) | (unsigned int)vertex_index;
	code = ground.entry_code[slot - 1];
	/* the last leaf whose key is at or below the point's code */
	lo = 0;
	hi = ground.leaves - 1;
	leaf = -1;
	while (lo <= hi)
	{
		long mid = (lo + hi) / 2;

		if (ground.leaf_key[mid] <= code)
		{
			leaf = mid;
			lo = mid + 1;
		}
		else
			hi = mid - 1;
	}
	if (leaf >= 0)
	{
		/* the leaf's true counts (the index's nibbles stop at 15): up entries,
		 * then class */
		unsigned char const *entry = ground.entries + ground.leaf_first[leaf];
		long e, n = (long)ground.leaf_up[leaf] + ground.leaf_class[leaf];

		for (e = 0; e < n; e++)
		{
			unsigned int words[3];

			memcpy(words, entry, 12);
			if (words[0] == id)
			{
				ground.found++;
				if (have && (words[1] != normal || words[2] != radiosity))
					ground.mismatch++;
				return 0;
			}
			entry += e < ground.leaf_up[leaf] ? GROUND_UP_BYTES : GROUND_CLASS_BYTES;
		}
	}
	ground.lost++;
	return 0;
}
