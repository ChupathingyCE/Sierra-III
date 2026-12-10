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
 * if (pointer) (the drawbox heap stops on free(NULL)). */

#include <stdlib.h>
#include <string.h>

#include "drawbox_ground.h"

void platform_log(char const *format, ...);

#define GROUND_LEAF_MOST 8
#define GROUND_DEPTH_MOST 16
#define GROUND_ENTRY_BYTES 24
#define GROUND_FREE(p) do { if (p) free(p); } while (0)

struct ground_add_record { unsigned int id; float x, y; };
struct ground_sort_record { unsigned int code, at; };

int ground_on;

static struct
{
	int bsp;
	long materials;
	long *pool_count;   /* materials: the pool's highest up vertex + 1 */
	long *pool_offset;  /* materials: its first slot in the vertex map */
	struct ground_add_record *adds;
	long add_count, add_room;
	/* after ground_end */
	unsigned char *entries;      /* E * 24 */
	float *entry_xy;             /* E * 2 (scratch) */
	unsigned short *vertex_map;  /* vertices (scratch) */
	unsigned int *leaf_key;      /* L */
	unsigned char *leaf_count;   /* L */
	unsigned int *leaf_first;    /* L (scratch) */
	long leaves, vertices, entry_count;
	float low[2], scale[2];
	int depth, deep, most;
	unsigned long last_frame, asked, found, lost, not_up;
} ground;

void ground_free(void)
{
	GROUND_FREE(ground.pool_count);
	GROUND_FREE(ground.pool_offset);
	GROUND_FREE(ground.adds);
	GROUND_FREE(ground.entries);
	GROUND_FREE(ground.entry_xy);
	GROUND_FREE(ground.vertex_map);
	GROUND_FREE(ground.leaf_key);
	GROUND_FREE(ground.leaf_count);
	GROUND_FREE(ground.leaf_first);
	memset(&ground, 0, sizeof(ground));
	ground_on = 0;
}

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
	ground.add_room = 4096;
	ground.adds = (struct ground_add_record *)ground_take((unsigned int)ground.add_room * sizeof(struct ground_add_record));
	if (!ground.pool_count || !ground.pool_offset || !ground.adds)
	{
		ground_give_up("the pools and adds", (unsigned int)(materials * 8 + ground.add_room * sizeof(struct ground_add_record)));
		return;
	}
	ground_on = 1;
}

void ground_add(long k, long i, float x, float y)
{
	struct ground_add_record *a;

	if (!ground_on || k < 0 || k >= ground.materials || i < 0 || i >= (1L << 20))
		return;
	if (ground.add_count == ground.add_room)
	{
		long room = ground.add_room * 2;
		struct ground_add_record *grown =
			(struct ground_add_record *)ground_take((unsigned int)room * sizeof(struct ground_add_record));

		if (!grown)
		{
			ground_give_up("the adds", (unsigned int)room * sizeof(struct ground_add_record));
			return;
		}
		memcpy(grown, ground.adds, (unsigned int)ground.add_count * sizeof(struct ground_add_record));
		GROUND_FREE(ground.adds);
		ground.adds = grown;
		ground.add_room = room;
	}
	a = &ground.adds[ground.add_count++];
	a->id = ((unsigned int)k << 20) | (unsigned int)i;
	a->x = x;
	a->y = y;
	if (i + 1 > ground.pool_count[k])
		ground.pool_count[k] = i + 1;
}

/* the point's full-depth Morton code: x and y over the up vertices' box to
 * 16 bits each, interleaved from the top level down, x the low bit a level */
static unsigned int ground_code(float x, float y)
{
	float fx = (x - ground.low[0]) * ground.scale[0], fy = (y - ground.low[1]) * ground.scale[1];
	unsigned int qx, qy, code = 0;
	int b;

	qx = fx <= 0.0f ? 0u : fx >= 65535.0f ? 65535u : (unsigned int)fx;
	qy = fy <= 0.0f ? 0u : fy >= 65535.0f ? 65535u : (unsigned int)fy;
	for (b = 15; b >= 0; b--)
		code = (code << 2) | (((qy >> b) & 1u) << 1) | ((qx >> b) & 1u);
	return code;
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

/* sorted codes [from, to) under the node at depth with path key: a leaf, or
 * its four quadrants in order */
static void ground_node(struct ground_sort_record const *sorted, long from, long to, int depth, unsigned int key)
{
	long n = to - from;
	int q;

	if (n <= 0)
		return;
	if (n <= GROUND_LEAF_MOST || depth == GROUND_DEPTH_MOST)
	{
		long l = ground.leaves++;

		ground.leaf_key[l] = key;
		ground.leaf_count[l] = (unsigned char)(n > 255 ? 255 : n);
		ground.leaf_first[l] = (unsigned int)from;
		if (n > GROUND_LEAF_MOST)
			ground.deep++;
		if (n > ground.most)
			ground.most = (int)n;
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

	if (!ground_on)
		return;
	count = ground.add_count;
	for (k = 0; k < ground.materials; k++)
	{
		ground.pool_offset[k] = total;
		total += ground.pool_count[k];
	}
	ground.vertices = total;
	if (count > 65534)
	{
		platform_log("s1ground: bsp %d: up %ld past the 2 B map, skipped", ground.bsp, count);
		ground_free();
		return;
	}
	ground.low[0] = ground.low[1] = 1e30f;
	high[0] = high[1] = -1e30f;
	for (e = 0; e < count; e++)
	{
		struct ground_add_record const *a = &ground.adds[e];

		if (a->x < ground.low[0]) ground.low[0] = a->x;
		if (a->x > high[0]) high[0] = a->x;
		if (a->y < ground.low[1]) ground.low[1] = a->y;
		if (a->y > high[1]) high[1] = a->y;
	}
	ground.scale[0] = high[0] > ground.low[0] ? 65536.0f / (high[0] - ground.low[0]) : 0.0f;
	ground.scale[1] = high[1] > ground.low[1] ? 65536.0f / (high[1] - ground.low[1]) : 0.0f;
	bytes = (unsigned int)count * sizeof(*sorted);
	sorted = (struct ground_sort_record *)ground_take(bytes);
	ground.entries = (unsigned char *)ground_take((unsigned int)count * GROUND_ENTRY_BYTES);
	ground.entry_xy = (float *)ground_take((unsigned int)count * 8);
	ground.vertex_map = (unsigned short *)ground_take((unsigned int)total * 2);
	/* at most one leaf an entry */
	ground.leaf_key = (unsigned int *)ground_take((unsigned int)count * 4);
	ground.leaf_count = (unsigned char *)ground_take((unsigned int)count);
	ground.leaf_first = (unsigned int *)ground_take((unsigned int)count * 4);
	if (!sorted || !ground.entries || !ground.entry_xy || !ground.vertex_map || !ground.leaf_key || !ground.leaf_count ||
		!ground.leaf_first)
	{
		GROUND_FREE(sorted);
		ground_give_up("the cells", bytes + (unsigned int)count * (GROUND_ENTRY_BYTES + 8 + 9) + (unsigned int)total * 2);
		return;
	}
	for (e = 0; e < count; e++)
	{
		sorted[e].code = ground_code(ground.adds[e].x, ground.adds[e].y);
		sorted[e].at = (unsigned int)e;
	}
	ground.entry_count = count;
	qsort(sorted, (size_t)count, sizeof(*sorted), ground_sort_compare);
	for (e = 0; e < count; e++)
	{
		struct ground_add_record const *a = &ground.adds[sorted[e].at];
		long kk = (long)(a->id >> 20), i = (long)(a->id & 0xfffffu);

		memcpy(ground.entries + e * GROUND_ENTRY_BYTES, &a->id, 4);
		ground.entry_xy[2 * e] = a->x;
		ground.entry_xy[2 * e + 1] = a->y;
		ground.vertex_map[ground.pool_offset[kk] + i] = (unsigned short)(e + 1);
	}
	ground_node(sorted, 0, count, 0, 0u);
	GROUND_FREE(sorted);
	GROUND_FREE(ground.adds);
	ground.adds = NULL;
	ground.add_count = ground.add_room = 0;
	platform_log("s1ground: bsp %d: up %ld leaves %ld entries %ld KB %lu index KB %lu depth %d deep %d most-in-leaf %d",
		ground.bsp, count, ground.leaves, count, (unsigned long)(count * GROUND_ENTRY_BYTES + 1023) / 1024,
		(unsigned long)(ground.leaves * 5 + 1023) / 1024, ground.depth, ground.deep, ground.most);
}

/* the light lookup asks pool k's vertex: found in the leaf the walk ends
 * in, lost (the walk ends in a leaf without it) or not up */
void ground_ask(long k, int vertex_index, unsigned long frame)
{
	unsigned int id, code;
	unsigned short slot;
	long lo, hi, leaf, e, end;

	if (!ground.entries)
		return;
	if (frame != ground.last_frame && frame / 300 != ground.last_frame / 300)
		platform_log("s1ground: frame %lu: asked %lu found %lu lost %lu not-up %lu", frame, ground.asked, ground.found,
			ground.lost, ground.not_up);
	ground.last_frame = frame;
	ground.asked++;
	if (k < 0 || k >= ground.materials || vertex_index < 0 || vertex_index >= ground.pool_count[k] ||
		!(slot = ground.vertex_map[ground.pool_offset[k] + vertex_index]))
	{
		ground.not_up++;
		return;
	}
	id = ((unsigned int)k << 20) | (unsigned int)vertex_index;
	code = ground_code(ground.entry_xy[2 * (slot - 1)], ground.entry_xy[2 * (slot - 1) + 1]);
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
		/* a deep leaf's count byte stops at 255: its end is the next leaf's first */
		e = (long)ground.leaf_first[leaf];
		end = leaf + 1 < ground.leaves ? (long)ground.leaf_first[leaf + 1] : ground.entry_count;
		for (; e < end; e++)
		{
			unsigned int have;

			memcpy(&have, ground.entries + e * GROUND_ENTRY_BYTES, 4);
			if (have == id)
			{
				ground.found++;
				return;
			}
		}
	}
	ground.lost++;
}
