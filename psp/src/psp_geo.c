/* psp_geo.c - the geometry cache

Why: a campaign map's tags are 14-17 MB against the PSP-1000's 9 MB tag
window, and 4.5-5.4 MB of that is model vertex and index data, plus 2-4 MB
of the level's render vertices in the BSP. None of it is read by the game's
logic: the renderer draws it, and object lighting looks up three vertices'
texture coordinates now and then. So the map is built without it (the
Invader fork's -G option): the data goes to ms0:/halo/maps/<map>.pgeo, and
every pointer to it in the tags is 0x0C000000 + its offset in that file.

This cache turns such a pointer back into bytes in RAM: psp_geo_lock(address,
size) answers with a resident copy, or NULL and a read queued. Reads are
asynchronous (sceIoReadAsync: the Memory Stick's DMA fills the block while
the CPU goes on; halo_bench v10 on a PSP-1000: a 1 MB read in 65 ms with
97% of the CPU kept, as long as the file's async priority sits above the
game thread's, or the completion never runs). A block that isn't there yet
is skipped for a frame, as the Xbox's texture cache skipped a texture.

The arena is carved from the texture RAM cache (the volatile partition:
reloadable data, given back before the PSP sleeps). Blocks are evicted
oldest first, never one locked this frame or last.

What the renderer must know: a block's address can be reused for another
range after an eviction, so anything it worked out about the bytes there
(the in-place conversion of model vertices, a skinning plan) is tagged with
psp_geo_generation(), which changes with every load into the block. */
#include <pspkernel.h>
#include <pspiofilemgr.h>
#include <stdio.h>
#include <stdlib.h>
#include <malloc.h>
#include <string.h>
#include "psp_me.h" /* psp_on_me */
#include "psp_paths.h"   /* ms0:/halo or ms0:/halomp, and the maps */
#include "psp_metrics.h"
#include "s1pack.h"      /* "s1pack": S1's pack, written and read back */
#include "psp_geo.h"     /* "s1form": the reader's ask, as the draw box's step takes it */

void platform_log(const char *format, ...);
int psp_keep(const char *name);
int psp_keep_number(const char *prefix, int fallback);
/* the animation cache, this pack's second reader (psp_anim.c) */
void psp_anim_close(void);
void psp_anim_map_opened(unsigned int bytes, unsigned int first, unsigned int end, unsigned int page,
	unsigned int window_at, unsigned int window_bytes, int carve_from_textures);
void psp_anim_suspend(void);
void psp_anim_report(void);
void psp_anim_frame_end(void);
unsigned int psp_anim_window_end(void);

#define EXTERNAL_BASE 0x0C000000u
#define HEADER_BYTES 64
#define GEO_ENTRIES 512
#define GEO_PENDING 48
#define RECENT_FRAMES 2
#ifndef ARENA_BYTES
#define ARENA_BYTES (1024 * 1024)
#endif
#define ASYNC_PRIORITY 0x10 /* above the game thread's 0x20 and the audio thread's 0x12 */

struct geo_entry
{
	unsigned int address; /* external */
	unsigned int size;
	unsigned int at; /* resident or loading block, 0 if neither */
	unsigned int last_frame;
	unsigned int generation;
	unsigned char state; /* 0 nothing, 1 queued, 2 loading, 3 resident */
	unsigned char pad[3];
};

static SceUID pack = -1;
static unsigned int pack_size = 0;
static char pack_name[64];
static unsigned int arena_start = 0, arena_end = 0, arena_next = 0;
/* a second stretch of the ring, 0 to 0 when there is none: with "soundgeo",
the main RAM the sound cache no longer takes (psp_dsound.c); otherwise, with
"geowindow", the part of the tag window the map never uses past what the
animation cache took (psp_geo_window). Both are per map, and many maps have
no window part, so the cache never counts on it: without it the cache is the
arena above */
static unsigned int extra_start = 0, extra_end = 0;

/* the end of the stretch that holds start (0 if neither does) */
static unsigned int stretch_end(unsigned int start)
{
	if (start >= arena_start && start < arena_end)
		return arena_end;
	if (start >= extra_start && start < extra_end)
		return extra_end;
	return 0;
}

static unsigned int largest_stretch(void)
{
	return arena_end - arena_start > extra_end - extra_start ? arena_end - arena_start : extra_end - extra_start;
}

static int in_cache(unsigned int a)
{
	return stretch_end(a) != 0;
}

/* the cache's addresses, for "gereads" (psp_ge.c) */
void psp_geo_range(unsigned int *start, unsigned int *end)
{
	*start = arena_start;
	*end = arena_end;
}

int psp_geo_holds(unsigned int address)
{
	return in_cache(address);
}
/* the cache's size when it is carved from the texture RAM cache (a
campaign map): 1 MB, or 1.5 / 2 MB with "geo15" / "geo2" (launch menu). At
1 MB a walk through the Library loaded 1,899 blocks on the PSP, 375 frames
missed one, and the area ahead flashed in and out at transitions
(docs/overnight_b102.md). The asset track's smaller textures leave the
texture cache room to give */
static unsigned int arena_bytes = ARENA_BYTES;
static struct geo_entry entries[GEO_ENTRIES];
static int entry_count = 0;
static unsigned short pending[GEO_PENDING];
static int pending_count = 0;
static int inflight = -1;
static unsigned int frame = 1, generation_counter = 0;
static unsigned long hits = 0, misses = 0, loads = 0, load_bytes = 0, evictions = 0, too_big = 0, failures = 0,
	miss_frames = 0, queue_full = 0, no_room = 0;
static int frame_missed = 0;

#ifdef PSP_RECON
/* "geocluster" (PSP_RECON=1; docs/plan_measurement_round.md, the new
counters): the misses by where the camera was, its BSP and cluster
(structure_visibility_compute names it each frame, psp_fixups.py
FIXES_RECON #geocluster), so a stretch's churn can be put on the map: the
places whose geometry doesn't fit the cache together with their
neighbours' */
#define GEO_PLACES 64
static struct { short bsp, cluster; unsigned long frames, misses, bytes; } geo_places[GEO_PLACES];
static int geo_place = -1, geo_cluster_on = -1;

void psp_geo_camera(short bsp, short cluster)
{
	unsigned int k, n;

	if (geo_cluster_on < 0)
		geo_cluster_on = psp_keep("geocluster") != 0;
	if (!geo_cluster_on)
		return;
	geo_place = -1;
	k = ((unsigned int)(unsigned short)cluster * 31u + (unsigned int)(unsigned short)bsp) % GEO_PLACES;
	for (n = 0; n < GEO_PLACES; n++, k = (k + 1) % GEO_PLACES)
	{
		if (!geo_places[k].frames && !geo_places[k].misses)
		{
			geo_places[k].bsp = bsp;
			geo_places[k].cluster = cluster;
		}
		if (geo_places[k].bsp == bsp && geo_places[k].cluster == cluster)
		{
			geo_place = (int)k;
			geo_places[k].frames++;
			return;
		}
	}
}

static void geo_places_report(void)
{
	char line[480];
	int length, shown, k;

	if (geo_cluster_on <= 0)
		return;
	length = snprintf(line, sizeof(line), "geometry by the camera's place (geocluster; bsp:cluster misses, KB asked, frames there), the most missed first:");
	for (shown = 0; shown < 12 && length < (int)sizeof(line) - 40; shown++)
	{
		int best = -1;

		for (k = 0; k < GEO_PLACES; k++)
			if (geo_places[k].frames && (best < 0 || geo_places[k].misses > geo_places[best].misses))
				best = k;
		if (best < 0 || !geo_places[best].misses)
			break;
		length += snprintf(line + length, sizeof(line) - length, " %d:%d %lu %lu %lu;", geo_places[best].bsp, geo_places[best].cluster,
			geo_places[best].misses, geo_places[best].bytes / 1024, geo_places[best].frames);
		geo_places[best].frames = 0; /* shown: out of the running */
	}
	platform_log("%s", line);
	memset(geo_places, 0, sizeof(geo_places));
	geo_place = -1;
}
#endif
static unsigned int read_start_us = 0;
static unsigned long read_us = 0, read_worst_us = 0;
extern volatile unsigned long psp_stick_read_us; /* build 126: every blocking Memory Stick read's time (psp_frametrace.c) */

int psp_geo_open_count(void) { return pack >= 0; }

/* the open map's bake formats (its pack's header word 10; 0 for a
map without a pack): which tag blocks are already in the PSP's slim layouts
(psp_tag_layouts.c) */
static unsigned long map_formats = 0;

unsigned long psp_geo_map_formats(void) { return map_formats; }

/* bit 4: the level's rendered vertices are packed without the binormal and
tangent, which the port never reads (tools/levelslim.py): 24 bytes each, the
uv right after the normal */
#define PGEO_LEVEL_SLIM 0x10u

/* ---------- PRECONVERT (tools/modelconvert.py, docs/plan_preconvert.md):
the models' vertex buffers in the GE's form, past the pack's data. Header
words 11-15: the region's start (from the data's start), its bytes, its
table's offset, its entries, and 'PCV1'. A part's vertex_buffer pad (in the
map) holds its buffer's table index + 1; the table, one block address each
and one more that ends the last, is read at the map's open into the heap.
An older build reads only up to word 3 and never sees the region; this build
reads the region only for the version it knows */
#define PCV_VERSION 0x31564350u /* 'PCV1' */
static unsigned int *pcv_table = NULL;
static unsigned int pcv_entries = 0, pcv_start = 0, pcv_end = 0;
/* read by the renderer on either CPU: set at a map's open only */
int psp_pcv_on = 0;

/* SSPR (docs/sspr_bake.md): the lower levels the bake made for the models
that had one level of detail, in a region of their own after the baked
buffers, found by the 'SSP1' trailer at the pack's end. Under the keep word
sspr: the directory (a level block's address and bytes for levels 0-3 of
each baked buffer) is read through
the cache as the lock needs it, and the listed models' cutoffs are made here
from each level's error and the pixel budget (ssprhalf, sspr2: 0.5 and 2
pixels; 1 otherwise) */
#define SSPR_MAGIC 0x31505353u /* 'SSP1' */
#define PCV_LEVEL 4u
struct sspr_model
{
	unsigned int tag;
	float cutoff[5]; /* detail_cutoff_pixels as the engine's pick reads them */
};
static struct sspr_model *sspr_models = NULL;
static unsigned int sspr_model_count = 0, sspr_start = 0, sspr_end = 0, sspr_directory = 0;
static unsigned long sspr_swaps = 0, sspr_levels_drawn[4];
static float sspr_e = 1.0f;
/* The far levels (docs/box_far_level.md): a model's far level as one part,
baked by tools/farlevel.py into a region of its own, found by the 'FAR1'
trailer at the pack's end, or just before sspr's 'SSP1' when that is last.
Under the keep word farlevel the directory (each model's tag, its block's
address and bytes, its diameter) is read here at the map's open; the blocks
are read through the cache as any external block, as they're drawn */
#define FAR_MAGIC 0x31524146u /* 'FAR1' */
struct far_model
{
	unsigned int tag, address, bytes;
	float diameter;
};
static struct far_model *far_models = NULL;
static unsigned int far_model_count = 0;
/* the far region's version: from 3 a group's word 15 is its permutation key */
unsigned int psp_far_version = 0;
/* the level render_model picked for the model it draws (FIXES_SSPR): 4, the
top, outside it */
int psp_model_level = 4;
/* the blocks are a strip variant's ("skinstrip"): read by the renderer on
either CPU, set at a map's open only */
int psp_pcv_strips = 0;
/* the variant regions (tools/modelconvert.py --skin-variants): the same
buffers with their plans made otherwise, after a directory that follows the
first region: 'PCVV', the count, then each one's bits (1: "skinw2", first-fit
slots; 2: "skinstrip", strips where shorter), start, bytes, table offset and
entries, as header words 11-14 hold the first's. A keep word that asks for a
variant the pack lacks leaves the baked buffers unused, so a run never
measures the first region by mistake */
#define PCV_VARIANTS 0x56564350u /* 'PCVV' */
static int pcv_check = 0;
static PSP_MAIN_SIDE unsigned long pcv_locks = 0, pcv_loads = 0, pcv_load_bytes = 0, pcv_fallbacks = 0;
int psp_ge_pcv_relocate(void *block, unsigned int size);
int psp_ge_pcv_check(void *block, const void *raw, unsigned int raw_bytes, const unsigned short *indices);
void psp_ge_pcv_report(void);
void psp_ge_pcv_locked(void *block);
static unsigned long pcv_checked = 0, pcv_check_differed = 0;

/* a block just read: its plan's offsets made addresses (main CPU, before the
completion's write-back, which then covers what this writes) */
static void pcv_loaded(struct geo_entry *e)
{
	if (!pcv_table || ((e->address < pcv_start || e->address >= pcv_end) &&
		(e->address < sspr_start || e->address >= sspr_end)))
		return;
	psp_ge_pcv_relocate((void *)e->at, e->size);
	pcv_loads++;
	pcv_load_bytes += e->size;
}

/* the bytes of one of the level's rendered vertices in the pack */
unsigned int psp_geo_level_stride(void) { return map_formats & PGEO_LEVEL_SLIM ? 24u : 32u; }

/* the map's layout, from its first model part's vertex descriptor: a map
built with its geometry outside (invader-build -G) keeps 6 bytes a level
vertex in the tags (three int16 about the material's centroid, times a scale
in the unused uncompressed vertex data's size field), its leaf surface
references as two u16 and its surface index lists as u16; one built as
before keeps the Xbox's 32-byte vertices and 32-bit indices. Read by the
game's own readers of level data (structures.c, structure_visibility.c,
object_lights.c; psp_fixups.py). Set at map open whether or not the pack
file is there */
long psp_structure_vertex_stride = 32;

static int alignment(unsigned int size)
{
	return (size + 63) & ~63u;
}

/* ---------- "memcensus" (docs/memory_census.md): what size would stop the
churn. Two counts, read at each 300-frame report:
- the working set: the bytes of every block wanted in the last 1, 5, 10 and
  30 s of frames (an entry's last_frame), whether or not it is resident;
- each read of a block read before, by the bytes the cache read between its
  last read and this one. The arena is used as a ring, so a block survives
  until about the cache's size has been read after it: a re-read at distance
  d would have been a hit with a cache larger than d. Re-reads under the
  cache's own size were lost to its gaps and the blocks it may not evict
  (the policy's share, not the size's).
Off: one test per read from the Memory Stick */
static int census_on = -1;
#define CENSUS_BUCKETS 7
static unsigned int census_read_at[GEO_ENTRIES]; /* load_bytes + 1 at an entry's last read; 0: never read */
static unsigned long census_rereads[CENSUS_BUCKETS], census_first = 0, census_forgotten = 0;
static const char *const census_bucket_names[CENSUS_BUCKETS] = {
	"under the cache's size", "+256 KB", "+512 KB", "+1 MB", "+2 MB", "+4 MB", "more" };

/* the entries by external address, chained in buckets (the
emulator's PC samples: 3% of b30's beach fight in finding an entry, a scan
of the 300-odd resident ones for each of the frame's few hundred locks) */
#define GEO_HASH 1024
static short hash_head[GEO_HASH]; /* an entry's index + 1, 0: none */
static short hash_next[GEO_ENTRIES];
/* the entry psp_geo_lock handed out last: psp_geo_generation and
psp_geo_address_of are asked about it right after, by the renderer */
static int last_locked = -1;

static unsigned int hash_of(unsigned int address)
{
	return ((address >> 6) * 2654435761u) >> 22;
}

static void hash_insert(int index)
{
	unsigned int bucket = hash_of(entries[index].address);

	hash_next[index] = hash_head[bucket];
	hash_head[bucket] = (short)(index + 1);
}

static void hash_remove(int index)
{
	short *link = &hash_head[hash_of(entries[index].address)];

	while (*link)
	{
		if (*link == index + 1)
		{
			*link = hash_next[index];
			return;
		}
		link = &hash_next[*link - 1];
	}
}

static struct geo_entry *find(unsigned int address)
{
	short at = hash_head[hash_of(address)];

	while (at)
	{
		if (entries[at - 1].address == address)
			return &entries[at - 1];
		at = hash_next[at - 1];
	}
	return NULL;
}

void psp_ge_show3_reuse(int kind, unsigned int stamp); /* psp_ge.c: geshow3check */

/* the frame counter, for geshow3check's stamps (psp_ge.c) */
unsigned int psp_geo_frame_now(void)
{
	return frame;
}

static int protected_entry(const struct geo_entry *e)
{
	return e->state == 2 || (e->at && e->last_frame + RECENT_FRAMES > frame);
}

/* room in the arena for size bytes: at the ring position, the start, or
after a protected block; whatever unprotected lies in the chosen space is
evicted. 0 if nothing fits */
static int fits(unsigned int start, unsigned int size)
{
	unsigned int end = start + size;
	int index;

	if (end > stretch_end(start))
		return 0;
	for (index = 0; index < entry_count; index++)
	{
		const struct geo_entry *e = &entries[index];

		if (e->at && protected_entry(e) && e->at < end && e->at + alignment(e->size) > start)
			return 0;
	}
	return 1;
}

/* The ring passes over blocks drawn in the last geo_keep_frames frames (a
second chance), up to GEO_SKIP_STEPS times, before it evicts by position
alone. Without it the ring evicted whatever it reached, oldest loaded first
however often drawn: once a level's working set neared the cache's size,
each wrap of the ring (about every 20 s on a10 and b30 on the PSP-1000)
threw out blocks still in view, read them again within frames, and drew
them late (0.7-1.6 MB a wrap). "geofifo" (or "geokeep0"): as before */
#define GEO_SKIP_STEPS 16
static int geo_keep_frames = -1;
static unsigned long skips = 0, skip_fallbacks = 0;

static int kept_entry(const struct geo_entry *e)
{
	return protected_entry(e) || (e->at && e->last_frame + (unsigned int)geo_keep_frames > frame);
}

/* where the ring goes on once at has passed its stretch: from the arena to
the second stretch when there is one, else back to the arena's start */
static unsigned int ring_after(unsigned int at)
{
	if (extra_start && at >= arena_start && at <= arena_end)
		return extra_start;
	return arena_start;
}

static unsigned int allocate_skipping(unsigned int size)
{
	unsigned int at = arena_next;
	int steps, index;

	for (steps = 0; steps < GEO_SKIP_STEPS; steps++)
	{
		unsigned int past = 0;

		/* past a stretch's end the ring goes on at the other's start, as
		allocate's does; a block no stretch holds is left to allocate */
		if (!stretch_end(at) || at + size > stretch_end(at))
			at = ring_after(at);
		if (at + size > stretch_end(at))
			at = ring_after(at);
		if (at + size > stretch_end(at))
			break;
		for (index = 0; index < entry_count; index++)
		{
			const struct geo_entry *e = &entries[index];
			unsigned int end;

			if (!e->at || e->at >= at + size || e->at + alignment(e->size) <= at || !kept_entry(e))
				continue;
			end = e->at + alignment(e->size);
			if (end > past)
				past = end;
		}
		if (!past)
			return at;
		skips++;
		at = past;
	}
	skip_fallbacks++;
	return 0;
}

static unsigned int allocate(unsigned int size)
{
	unsigned int start = 0;
	int index;

	if (!arena_start || size > largest_stretch())
		return 0;
	if (geo_keep_frames < 0)
		geo_keep_frames = psp_keep("geofifo") ? 0 : psp_keep_number("geokeep", 60);
	if (geo_keep_frames > 0)
		start = allocate_skipping(size);
	if (start)
		;
	/* the ring runs on from the end of one stretch to the start of the other */
	else if (fits(arena_next, size))
		start = arena_next;
	else if (extra_start && arena_next >= arena_start && arena_next <= arena_end && fits(extra_start, size))
		start = extra_start;
	else if (fits(arena_start, size))
		start = arena_start;
	else if (extra_start && fits(extra_start, size))
		start = extra_start;
	else
		for (index = 0; index < entry_count && !start; index++)
		{
			unsigned int candidate;

			if (!entries[index].at || !protected_entry(&entries[index]))
				continue;
			candidate = entries[index].at + alignment(entries[index].size);
			if (fits(candidate, size))
				start = candidate;
		}
	if (!start)
		return 0;
	for (index = 0; index < entry_count; index++)
	{
		struct geo_entry *e = &entries[index];

		if (e->at && e->at < start + size && e->at + alignment(e->size) > start)
		{
			psp_ge_show3_reuse(2, e->last_frame); /* geshow3check */
			e->at = 0;
			e->state = 0;
			evictions++;
		}
	}
	arena_next = start + size;
	return start;
}

static unsigned int cache_bytes(void)
{
	return (arena_end - arena_start) + (extra_end - extra_start);
}

/* a block has been read (before load_bytes counts it) */
static void census_read(const struct geo_entry *e)
{
	int index = (int)(e - entries), bucket;
	unsigned int distance, size;

	if (census_on <= 0)
		return;
	if (!census_read_at[index])
		census_first++;
	else
	{
		distance = (unsigned int)load_bytes - (census_read_at[index] - 1);
		size = cache_bytes();
		bucket = distance < size ? 0 : distance < size + 256 * 1024 ? 1 : distance < size + 512 * 1024 ? 2 :
			distance < size + 1024 * 1024 ? 3 : distance < size + 2048 * 1024 ? 4 : distance < size + 4096 * 1024 ? 5 : 6;
		census_rereads[bucket]++;
	}
	census_read_at[index] = (unsigned int)load_bytes + 1;
}

/* the read in flight has finished with this result */
static void complete(SceInt64 result)
{
	struct geo_entry *e;

	e = &entries[inflight];
	inflight = -1;
	read_us += sceKernelGetSystemTimeLow() - read_start_us;
	if ((unsigned int)result == e->size && e->at)
	{
		/* whichever way the kernel filled the block (the card's DMA, or a copy
		through the cache), the CPU's view is made to agree with memory */
		pcv_loaded(e);
		sceKernelDcacheWritebackInvalidateRange((void *)e->at, e->size);
		e->state = 3;
		e->generation = ++generation_counter;
		e->last_frame = frame;
		census_read(e);
		loads++;
		load_bytes += e->size;
	}
	else
	{
		if (failures++ < 8)
			platform_log("geometry: reading %u bytes at %08x failed (%ld)", e->size, e->address, (long)result);
		e->at = 0;
		e->state = 0;
	}
}

/* the read in flight, if it has finished */
static void poll(void)
{
	SceInt64 result = 0;

	if (inflight < 0)
		return;
	if (sceIoPollAsync(pack, &result) != 0)
		return;
	complete(result);
}

/* a synchronous read of size bytes at an external address, for
the animation cache (psp_anim.c), whose data shares this pack (invader-build
-M). On the game thread, like the geometry cache's own reads; a geometry read
in flight ("geoasync") is finished first. The bytes read, or a negative error */
/* the seek and its read under one hold of the stick's lock (psp_trace.c);
"geolockeach": the lock taken per call, as before */
void psp_stick_hold(SceUID fd);
void psp_stick_release(void);
static int geo_lock_each = -1;
static int geo_holding = 0;

static void stick_hold_begin(void)
{
	if (geo_lock_each < 0)
		geo_lock_each = psp_keep("geolockeach") != 0;
	geo_holding = !geo_lock_each;
	if (geo_holding)
		psp_stick_hold(pack);
}

static void stick_hold_end(void)
{
	if (geo_holding)
		psp_stick_release();
	geo_holding = 0;
}

int psp_geo_pack_read(unsigned int address, void *to, unsigned int size)
{
	if (pack < 0 || address < EXTERNAL_BASE || address - EXTERNAL_BASE + size > pack_size)
		return -1;
	if (inflight >= 0)
	{
		SceInt64 result = 0;

		sceIoWaitAsync(pack, &result);
		complete(result);
	}
	{
		int got;

		stick_hold_begin();
		got = sceIoLseek32(pack, HEADER_BYTES + (address - EXTERNAL_BASE), PSP_SEEK_SET) < 0 ? -1 :
			sceIoRead(pack, to, size);
		stick_hold_end();
		return got;
	}
}

/* starts the next queued read, if none is in flight and the block has room */
/* synchronous reads unless keep.txt says "geoasync"; at most
SYNC_FRAME_BUDGET bytes a frame (about 12 ms at the Memory Stick's measured
16 MB/s) */
static int async_reads = 0;
static void *heap_arena = NULL;
/* the arena carved from the texture RAM cache (campaign maps) */
static int arena_carved = 0;
/* the texture caches' size: VRAM 1,216 KB and RAM 4,096 KB */
#define TEXTURE_CACHES_BYTES (5312 * 1024)
static unsigned long window_reads = 0, window_us = 0, window_worst_us = 0;
#define SYNC_FRAME_BUDGET (192 * 1024)
static unsigned int frame_read_bytes = 0;
static unsigned long frame_read_us = 0, frame_read_worst_us = 0;

/* R4: a draw whose geometry isn't resident is read for at once, past the
frame's share, while the frame has read under twice the share. Left out
instead, an object vanishes for a frame or two as it comes into view (seen
on the PSP approaching b30's landing pad: docs/hardware_b116.md, test 1),
and the Xbox never leaves one out. The frame pays for the read instead: at
the 1.7 MB/s the PSP read geometry in that run, the second share is up to
~110 ms [M, U]. Keep word "geoshare": such a draw is left out for the frame */
#define SYNC_FRAME_CAP (2 * SYNC_FRAME_BUDGET)
static int geo_share_only = -1;
static unsigned long past_share_reads = 0, past_share_bytes = 0;

static void pending_remove(int k)
{
	memmove(pending + k, pending + k + 1, (pending_count - k - 1) * sizeof(pending[0]));
	pending_count--;
}

/* reads entry e into the arena now, on this thread: 1 when it is resident
after, 0 when there was no room (it stays as it was), -1 when the read
failed (it goes back to state 0) */
static int read_entry_now(struct geo_entry *e)
{
	unsigned int at = allocate(alignment(e->size)), start, took;
	int got;

	if (!at)
	{
		no_room++;
		return 0;
	}
	/* the previous tenant's lines, if any are still dirty in the cache, go
	back to memory now rather than over the new bytes later */
	sceKernelDcacheWritebackInvalidateRange((void *)at, alignment(e->size));
	start = sceKernelGetSystemTimeLow();
	{
		void psp_stick_who_push(int who);
		void psp_stick_who_pop(void);

		psp_stick_who_push(2); /* "stickwho": a geometry page */
		stick_hold_begin();
		got = sceIoLseek32(pack, HEADER_BYTES + (e->address - EXTERNAL_BASE), PSP_SEEK_SET) < 0 ? -1 :
			sceIoRead(pack, (void *)at, e->size);
		stick_hold_end();
		psp_stick_who_pop();
	}
	if (got != (int)e->size)
	{
		if (failures++ < 8)
			platform_log("geometry: reading %u bytes at %08x failed (%d)", e->size, e->address, got);
		e->state = 0;
		return -1;
	}
	e->at = at;
	pcv_loaded(e);
	sceKernelDcacheWritebackInvalidateRange((void *)at, e->size);
	e->state = 3;
	e->generation = ++generation_counter;
	e->last_frame = frame;
	census_read(e);
	loads++;
	load_bytes += e->size;
	frame_read_bytes += e->size;
	took = sceKernelGetSystemTimeLow() - start;
	read_us += took;
	frame_read_us += took;
	psp_stick_read_us += took; /* build 126: frametrace (the asynchronous reads, which overlap other work, aren't counted) */
	window_reads++;
	window_us += took;
	if (took > window_worst_us)
		window_worst_us = took;
	PSP_METRICS_STICK(PSP_METRICS_GEOMETRY, e->size, took);
	return 1;
}

static void pump(void)
{
	while (inflight < 0 && pending_count > 0)
	{
		struct geo_entry *e = &entries[pending[0]];
		unsigned int at;

		if (e->state != 1)
		{
			/* dropped meanwhile */
			pending_remove(0);
			continue;
		}
		/* this frame's read share first, then the room: allocating first
		(evicting) and only then finding the share spent would evict a
		block for nothing on each further miss that frame */
		if (!async_reads && frame_read_bytes >= SYNC_FRAME_BUDGET)
			return;
		if (!async_reads)
		{
			/* read now, on this thread. With these reads asynchronous, every
			frame took 2.5 or 5 s on the PSP, all of it in the frame's end
			(render_frame_present 97%), where the texture cache's own reads
			(synchronous, the same Memory Stick) wait behind them
			(docs/streaming.md §2). "geoasync" in keep.txt brings the
			asynchronous reads back */
			if (read_entry_now(e) == 0)
				return; /* everything is in use this frame: try again next frame */
			pending_remove(0);
			continue;
		}
		at = allocate(alignment(e->size));
		if (!at)
		{
			/* everything is in use this frame: try again next frame */
			no_room++;
			return;
		}
		pending_remove(0);
		/* the previous tenant's lines, if any are still dirty in the cache,
		go back to memory now rather than over the new bytes later */
		sceKernelDcacheWritebackInvalidateRange((void *)at, alignment(e->size));
		if (sceIoLseek32(pack, HEADER_BYTES + (e->address - EXTERNAL_BASE), PSP_SEEK_SET) < 0 ||
			sceIoReadAsync(pack, (void *)at, e->size) < 0)
		{
			if (failures++ < 8)
				platform_log("geometry: couldn't start reading %u bytes at %08x", e->size, e->address);
			e->state = 0;
			continue;
		}
		e->at = at;
		e->state = 2;
		inflight = (int)(e - entries);
		read_start_us = sceKernelGetSystemTimeLow();
	}
}

/* R4: e, wanted by a draw this frame and not read by the pump,
read now past the frame's share; 1 when it is resident after */
static int read_past_share(struct geo_entry *e)
{
	int k;

	if (geo_share_only < 0)
		geo_share_only = psp_keep("geoshare");
	if (geo_share_only || async_reads || frame_read_bytes >= SYNC_FRAME_CAP || (e->state != 0 && e->state != 1))
		return 0;
	if (read_entry_now(e) != 1)
		return 0;
	for (k = 0; k < pending_count; k++)
		if (pending[k] == (unsigned short)(e - entries))
		{
			pending_remove(k);
			break;
		}
	past_share_reads++;
	past_share_bytes += e->size;
	return 1;
}

static struct geo_entry *entry_new(unsigned int address, unsigned int size)
{
	struct geo_entry *e = NULL;
	int index;

	if (entry_count < GEO_ENTRIES)
		e = &entries[entry_count++];
	else
	{
		/* the entry least recently used that isn't loading or queued */
		for (index = 0; index < GEO_ENTRIES; index++)
		{
			struct geo_entry *candidate = &entries[index];

			if (candidate->state == 1 || candidate->state == 2)
				continue;
			if (!e || candidate->last_frame < e->last_frame)
				e = candidate;
		}
		if (!e)
			return NULL;
		if (e->at)
		{
			psp_ge_show3_reuse(2, e->last_frame); /* geshow3check */
			evictions++;
		}
		hash_remove((int)(e - entries));
		if (census_on > 0 && census_read_at[e - entries])
			census_forgotten++; /* its next read will look like a first one */
	}
	census_read_at[e - entries] = 0;
	memset(e, 0, sizeof(*e));
	e->address = address;
	e->size = size;
	hash_insert((int)(e - entries));
	if (last_locked == (int)(e - entries))
		last_locked = -1;
	return e;
}

void *psp_geo_lock(unsigned int address, unsigned int size)
{
	struct geo_entry *e;

	if (pack < 0 || address < EXTERNAL_BASE || address - EXTERNAL_BASE + size > pack_size || !size)
		return NULL;
	e = find(address);
	if (e && e->state == 3 && e->size >= size)
	{
		e->last_frame = frame;
		hits++;
		last_locked = (int)(e - entries);
		return (void *)e->at;
	}
	if (e && e->size < size && (e->state == 3 || e->state == 0))
	{
		/* asked for more than was read (a material's lightmap vertices after
		its own, say): read again, the longer way */
		if (e->state == 3)
			evictions++;
		e->at = 0;
		e->state = 0;
		e->size = size;
	}
	misses++;
	frame_missed = 1;
#ifdef PSP_RECON
	if (geo_place >= 0)
	{
		geo_places[geo_place].misses++;
		geo_places[geo_place].bytes += size;
	}
#endif
	if (inflight >= 0)
	{
		/* it may be the one just read */
		poll();
		if (e && e->state == 3)
		{
			e->last_frame = frame;
			last_locked = (int)(e - entries);
			return (void *)e->at;
		}
	}
	if (alignment(size) > largest_stretch())
	{
		if (too_big++ < 8)
			platform_log("geometry: %u bytes at %08x is more than the cache's %u", size, address, largest_stretch());
		return NULL;
	}
	if (!e)
		e = entry_new(address, size);
	if (!e)
		return NULL;
	if (e->state == 1 && e->size < size)
		e->size = size; /* still queued: read the longer way */
	if (e->state == 0)
	{
		if (pending_count >= GEO_PENDING)
		{
			if (read_past_share(e))
			{
				last_locked = (int)(e - entries);
				return (void *)e->at;
			}
			queue_full++;
			return NULL;
		}
		pending[pending_count++] = (unsigned short)(e - entries);
		e->state = 1;
		e->last_frame = frame;
	}
	pump();
	if (!async_reads && e->state == 1)
		read_past_share(e); /* R4: still queued after the pump */
	if (!async_reads && e->state == 3 && e->size >= size)
	{
		e->last_frame = frame;
		last_locked = (int)(e - entries);
		return (void *)e->at;
	}
	return NULL;
}

/* the resident entry holding ptr, or -1. The renderer asks this for every
model part it draws (psp_geo_generation, psp_geo_address_of), so a scan of
every entry each time is too slow: scanning, the emulator's cache model put
6% of the drawing phase's data misses on the 12 KB entry table (b30's beach,
docs/overnight_b108.md). So: the last block locked, then a small table by address (64 slots: the parts
of a frame mostly repeat), then the scan, which fills the table. A slot is
checked before it is believed (the entry may have been evicted or reused
since), and only one resident block holds any arena address, so the answer
is the scan's */
#define AT_SLOTS 64
/* one table a CPU, each on cache lines of its own. The renderer
asks this from the Media Engine too (gemeoverlap), while the main CPU locks
blocks for the next calls; a table both wrote would share cache lines with
the main CPU's words, and the ME's write-back would undo the main CPU's */
static short at_slot_cpu[2][AT_SLOTS] __attribute__((aligned(64))); /* an entry's index + 1, 0: none */

static int entry_holds(int index, unsigned int at)
{
	const struct geo_entry *e = &entries[index];

	return e->at && e->state == 3 && at >= e->at && at < e->at + e->size;
}

/* The resident blocks in address order, searched by halving when the slot
table doesn't know a pointer. A frame asks about more pointers than the 64
slots hold (each pass of each part, its vertices and its indices: b30 draws
~300 parts a frame), so most questions used to end in the scan, ~350 entries
of 24 bytes: the drawing phase's most-missed data in the cache model
(docs/ge_audit.md). Each key is a block's start in 64-byte units above the
arena (blocks are aligned to 64) over its entry's index, so the 2 KB of keys
stay in a few cache lines and the search reads no entry until its answer.
The keys are a snapshot, made again only after the resident set has changed
(a load or an eviction moves the stamp), at most once a frame. An answer is
believed only once entry_holds confirms it, so a stale snapshot can only
send a question on to the scan, never give a wrong entry: the same answers
as the scan. Main CPU only (the ME's work keeps the scan). "geoscan": the
scan as before; "geoindexcheck": both, answers compared in the report */
#define PLACE_INDEX_BITS 9 /* GEO_ENTRIES = 512 */
static unsigned int by_place[GEO_ENTRIES];
static int by_place_count = -1, place_index_on = -1, place_index_check = 0;
/* "geoindexme": the Media Engine's lookups read the index too (by_place_find_me) */
static int __attribute__((aligned(64))) place_index_me[16] = { -1 };
static unsigned int by_place_stamp = 0, by_place_frame = 0;
static unsigned long place_slot_answers = 0, place_index_answers = 0, place_scans = 0, place_builds = 0,
	place_checked = 0, place_differed = 0;

static unsigned int place_stamp(void)
{
	return generation_counter * 2654435761u + (unsigned int)evictions * 40503u + (unsigned int)entry_count;
}

static void by_place_build(void)
{
	int index, n = 0, gap, i, j;

	for (index = 0; index < entry_count; index++)
		if (entries[index].at && entries[index].state == 3)
			by_place[n++] = ((entries[index].at - arena_start) >> 6) << PLACE_INDEX_BITS | (unsigned int)index;
	/* Shell sort (Ciura's gaps): no calls, no heap */
	{
		static const int gaps[] = { 132, 57, 23, 10, 4, 1 };
		int g;

		for (g = 0; g < (int)(sizeof(gaps) / sizeof(gaps[0])); g++)
			for (gap = gaps[g], i = gap; i < n; i++)
			{
				unsigned int key = by_place[i];

				for (j = i; j >= gap && by_place[j - gap] > key; j -= gap)
					by_place[j] = by_place[j - gap];
				by_place[j] = key;
			}
	}
	by_place_count = n;
	by_place_stamp = place_stamp();
	by_place_frame = frame;
	place_builds++;
}

/* the entry whose block starts last at or before at, if it holds at; -1 to scan */
static int by_place_find(unsigned int at)
{
	unsigned int units = (at - arena_start) >> 6;
	int low = 0, high, index;

	if (by_place_count < 0 || by_place_stamp != place_stamp())
	{
		if (by_place_count >= 0 && by_place_frame == frame)
			return -1;
		by_place_build();
	}
	high = by_place_count - 1;
	if (high < 0 || (by_place[0] >> PLACE_INDEX_BITS) > units)
		return -1;
	while (low < high)
	{
		int middle = (low + high + 1) >> 1;

		if ((by_place[middle] >> PLACE_INDEX_BITS) <= units)
			low = middle;
		else
			high = middle - 1;
	}
	index = (int)(by_place[low] & ((1u << PLACE_INDEX_BITS) - 1));
	return entry_holds(index, at) ? index : -1;
}

/* geoindexme: the Media Engine's search of the index, reading only. The
main CPU may be making the index again meanwhile (in place: by_place_build)
or the ME's cache may hold an older copy of it, so what it finds is a
candidate: entry_holds_for (blocks a published record uses, which can't be
evicted meanwhile) decides, and anything else is a miss, which scans as
before. Live blocks don't overlap, so a candidate that holds the address is
the entry the scan finds. It writes nothing of the index's */
static int entry_holds_for(int index, unsigned int at, int me);

static int by_place_find_me(unsigned int at)
{
	unsigned int units = (at - arena_start) >> 6;
	int count = by_place_count, low = 0, high, index;

	if (count <= 0 || count > GEO_ENTRIES)
		return -1;
	high = count - 1;
	if ((by_place[0] >> PLACE_INDEX_BITS) > units)
		return -1;
	while (low < high)
	{
		int middle = (low + high + 1) >> 1;

		if ((by_place[middle] >> PLACE_INDEX_BITS) <= units)
			low = middle;
		else
			high = middle - 1;
	}
	index = (int)(by_place[low] & ((1u << PLACE_INDEX_BITS) - 1));
	return index < entry_count && entry_holds_for(index, at, 1) ? index : -1;
}

/* mechunk: the Media Engine looks blocks up while the main CPU still loads
for the frame it replays, rewriting the entries of blocks it evicts. A block
any published record uses is protected (used in the last RECENT_FRAMES
frames, so never evicted meanwhile), and an entry being reused belonged to
an unprotected one; so the ME takes only protected entries, and a half
rewritten entry it reads can't pass for the block it wants */
/* the ME's own count of the entries it refused for that (its line, apart
from the main CPU's words; read at the frame's end, after its work); with
geoindexme, [1] its answers from the index, [2] its scans, [3] and [4]
geoindexcheck's compared and differed */
static unsigned long me_unprotected[16] __attribute__((aligned(64)));
static unsigned long me_unprotected_logged = 0;

static int entry_holds_for(int index, unsigned int at, int me)
{
	if (!entry_holds(index, at))
		return 0;
	if (me && entries[index].last_frame + RECENT_FRAMES <= frame)
	{
		me_unprotected[0]++;
		return 0;
	}
	return 1;
}

static int resident_entry(const void *ptr)
{
	unsigned int at = (unsigned int)ptr, slot = (at >> 6) % AT_SLOTS;
	int me = PSP_ME_WORK();
	short *at_slot = at_slot_cpu[me ? 1 : 0]; /* (the emulator's simulated ME work too, for its write trace) */
	int index, found = -1;

	if (!in_cache(at))
		return -1;
	if (last_locked >= 0 && entry_holds_for(last_locked, at, me))
		return last_locked;
	if (at_slot[slot] && entry_holds_for(at_slot[slot] - 1, at, me))
	{
		if (!me)
			place_slot_answers++;
		return at_slot[slot] - 1;
	}
	if (place_index_on < 0 && !me)
	{
		place_index_on = !psp_keep("geoscan") && arena_end - arena_start <= (65536u << 6);
		place_index_check = psp_keep("geoindexcheck");
		place_index_me[0] = place_index_on && psp_keep("geoindexme");
		place_index_me[1] = place_index_check;
		sceKernelDcacheWritebackRange(place_index_me, sizeof(place_index_me));
	}
	if (me && place_index_me[0] > 0)
	{
		found = by_place_find_me(at);
		if (found >= 0)
		{
			me_unprotected[1]++;
			if (!place_index_me[1])
			{
				at_slot[slot] = (short)(found + 1);
				return found;
			}
		}
		me_unprotected[2]++;
	}
	if (place_index_on && !me)
	{
		found = by_place_find(at);
		if (found >= 0)
		{
			place_index_answers++;
			if (!place_index_check)
			{
				at_slot[slot] = (short)(found + 1);
				return found;
			}
		}
	}
	if (!me)
		place_scans++;
	for (index = 0; index < entry_count; index++)
		if (entry_holds_for(index, at, me))
		{
			if (found >= 0 && me)
			{
				me_unprotected[3]++;
				if (found != index)
					me_unprotected[4]++;
			}
			else if (found >= 0)
			{
				place_checked++;
				if (found != index)
					place_differed++;
			}
			at_slot[slot] = (short)(index + 1);
			return index;
		}
	if (found >= 0 && !me)
	{
		place_checked++;
		place_differed++;
	}
	else if (found >= 0)
	{
		me_unprotected[3]++;
		me_unprotected[4]++;
	}
	return -1;
}

/* the generation of the block holding ptr: changes with every load into
it, so the renderer knows whether what it worked out about the bytes there
still holds. 0: not the cache's (tag data as before) */
unsigned int psp_geo_generation(const void *ptr)
{
	int index = resident_entry(ptr);

	return index >= 0 ? entries[index].generation : 0;
}

/* the external address of the resident bytes at ptr (the lasting identity
of what's there), 0 if ptr isn't the cache's */
unsigned int psp_geo_address_of(const void *ptr)
{
	int index = resident_entry(ptr);

	return index >= 0 ? entries[index].address + ((unsigned int)ptr - entries[index].at) : 0;
}

int psp_geo_external(unsigned int address)
{
	return pack >= 0 && address >= EXTERNAL_BASE && address < EXTERNAL_BASE + pack_size;
}

static void __attribute__((noinline, cold)) census_report(void)
{
	/* frames: about 1, 5, 10 and 30 s at 30 fps; at the frame rates the
	PSP draws the busy maps (5-15 fps) they span 2-6 times as long */
	static const unsigned int spans[4] = { 30, 150, 300, 900 };
	unsigned int set[4] = { 0, 0, 0, 0 };
	char line[400];
	int index, k, at;

	for (index = 0; index < entry_count; index++)
		for (k = 0; k < 4; k++)
			if (entries[index].last_frame && entries[index].last_frame + spans[k] > frame)
				set[k] += alignment(entries[index].size);
	platform_log("memcensus: geometry working set, KB wanted in the last frames: %u KB in 30 frames; %u KB in 150 frames; %u KB in 300 frames; %u KB in 900 frames (the cache %u KB; %d entries of %d)",
		set[0] / 1024, set[1] / 1024, set[2] / 1024, set[3] / 1024, cache_bytes() / 1024, entry_count, GEO_ENTRIES);
	at = snprintf(line, sizeof(line), "memcensus: geometry re-reads by bytes read since the block was last read (beyond the cache's size):");
	for (k = 0; k < CENSUS_BUCKETS && at < (int)sizeof(line) - 1; k++)
		at += snprintf(line + at, sizeof(line) - at, " %s: %lu;", census_bucket_names[k], census_rereads[k]);
	if (at < (int)sizeof(line) - 1)
		snprintf(line + at, sizeof(line) - at, " first reads %lu, entries forgotten %lu (since the map began)", census_first, census_forgotten);
	platform_log("%s", line);
}

/* "stickwho" (psp_trace.c): the frames so far, and the cache's size, what it
holds and the blocks it has evicted */
unsigned long psp_geo_frames(void)
{
	return frame;
}

void psp_geo_cache_state(unsigned int *cap_kb, unsigned int *resident_kb, unsigned long *evicted)
{
	unsigned int resident_bytes = 0;
	int index;

	for (index = 0; index < entry_count; index++)
		if (entries[index].state == 3)
			resident_bytes += entries[index].size;
	*cap_kb = cache_bytes() / 1024;
	*resident_kb = resident_bytes / 1024;
	*evicted = evictions;
}

/* "stickprobe" (bspform S1's risk r1): how fast the Memory Stick reads while
the game plays. Every 150 frames a thread of its own makes the worst portal
step's reads, 38 of 64 KB spread across the pack, on its own handle, and
psp_geo_frame_end prints how long the burst took. The bytes are thrown away:
no game state is touched. Without the word nothing here is made */
#define STICKPROBE_READS 38
#define STICKPROBE_BYTES (64 * 1024)
#define STICKPROBE_STRIDE (1600 * 1024)
#define STICKPROBE_FRAMES 150

static SceUID stickprobe_thread = -1, stickprobe_file = -1;
static void *stickprobe_buffer = NULL;
static unsigned int stickprobe_file_bytes = 0;
static volatile int stickprobe_go = 0, stickprobe_stop = 0, stickprobe_done = 0;
static volatile unsigned int stickprobe_frame, stickprobe_us, stickprobe_worst_us, stickprobe_read_bytes;

static int stickprobe_run(SceSize size, void *argument)
{
	(void)size;
	(void)argument;
	while (!stickprobe_stop)
	{
		unsigned int started, worst = 0, bytes = 0;
		int k;

		if (!stickprobe_go)
		{
			sceKernelDelayThread(10 * 1000);
			continue;
		}
		started = sceKernelGetSystemTimeLow();
		for (k = 0; k < STICKPROBE_READS && !stickprobe_stop; k++)
		{
			unsigned int at = ((unsigned int)k * STICKPROBE_STRIDE % (stickprobe_file_bytes - STICKPROBE_BYTES)) &
				~(STICKPROBE_BYTES - 1u);
			unsigned int before = sceKernelGetSystemTimeLow(), took;
			SceInt64 result = 0;

			if (sceIoLseek32(stickprobe_file, at, PSP_SEEK_SET) >= 0 &&
				sceIoReadAsync(stickprobe_file, stickprobe_buffer, STICKPROBE_BYTES) >= 0 &&
				sceIoWaitAsync(stickprobe_file, &result) >= 0 && result > 0)
				bytes += (unsigned int)result;
			took = sceKernelGetSystemTimeLow() - before;
			if (took > worst)
				worst = took;
		}
		stickprobe_us = sceKernelGetSystemTimeLow() - started;
		stickprobe_worst_us = worst;
		stickprobe_read_bytes = bytes;
		stickprobe_done = !stickprobe_stop;
		stickprobe_go = 0;
	}
	return 0;
}

/* (these three out of line: their callers are placed by the text layout) */
static __attribute__((noinline)) void stickprobe_close(void)
{
	if (stickprobe_thread >= 0)
	{
		stickprobe_stop = 1;
		sceKernelWaitThreadEnd(stickprobe_thread, NULL);
		sceKernelDeleteThread(stickprobe_thread);
		stickprobe_thread = -1;
		platform_log("stickprobe: stopped");
	}
	if (stickprobe_file >= 0)
	{
		sceIoClose(stickprobe_file);
		stickprobe_file = -1;
	}
	/* (every map close comes here, word or no word, and the drawbox heap stops
	on free(NULL)) */
	if (stickprobe_buffer)
		free(stickprobe_buffer);
	stickprobe_buffer = NULL;
	stickprobe_go = stickprobe_done = 0;
}

static __attribute__((noinline)) void stickprobe_open(const char *path)
{
	SceOff file_bytes = 0;

	if (!psp_keep("stickprobe"))
		return;
	stickprobe_file = sceIoOpen(path, PSP_O_RDONLY, 0);
	if (stickprobe_file >= 0)
		file_bytes = sceIoLseek(stickprobe_file, 0, PSP_SEEK_END);
	/* (aligned to a cache line, as the read writes past the cache) */
	if (file_bytes > STICKPROBE_BYTES)
		stickprobe_buffer = memalign(64, STICKPROBE_BYTES);
	if (stickprobe_buffer)
	{
		stickprobe_file_bytes = (unsigned int)file_bytes;
		sceIoChangeAsyncPriority(stickprobe_file, ASYNC_PRIORITY);
		stickprobe_stop = 0;
		/* (0x1f, above the game's 0x20: a finished read wakes the probe at once,
		so its time is the stick's and not the game's CPU slices) */
		stickprobe_thread = sceKernelCreateThread("stickprobe", stickprobe_run, 0x1f, 0x2000, 0, NULL);
		if (stickprobe_thread >= 0 && sceKernelStartThread(stickprobe_thread, 0, NULL) < 0)
		{
			sceKernelDeleteThread(stickprobe_thread);
			stickprobe_thread = -1;
		}
	}
	if (stickprobe_thread < 0)
	{
		platform_log("stickprobe: not started (handle %d, %u KB, buffer %s)", (int)stickprobe_file,
			(unsigned int)(file_bytes / 1024), stickprobe_buffer ? "made" : "none");
		stickprobe_close();
		return;
	}
	platform_log("stickprobe: on: %d reads of %d KB every %d frames from %u KB", STICKPROBE_READS,
		STICKPROBE_BYTES / 1024, STICKPROBE_FRAMES, stickprobe_file_bytes / 1024);
}

static __attribute__((noinline)) void stickprobe_frame_end(void)
{
	if (stickprobe_thread < 0)
		return;
	if (stickprobe_done)
	{
		platform_log("stickprobe: frame %u: %d reads %u KB in %u ms (worst %u ms)", stickprobe_frame, STICKPROBE_READS,
			stickprobe_read_bytes / 1024, stickprobe_us / 1000, stickprobe_worst_us / 1000);
		stickprobe_done = 0;
	}
	/* (a burst still running is left to finish) */
	if (!stickprobe_go && frame && frame % STICKPROBE_FRAMES == 0)
	{
		stickprobe_frame = (unsigned int)frame;
		stickprobe_go = 1;
	}
}

/* "s1reader" (bspform S1's pack reader): a thread with its own handle on the
pack, as stickprobe's, serving a ring of requests the game thread fills with
s1reader_ask. A request is read in 64 KB pieces, and between pieces the oldest
ground request goes before any delta: at most 4 ground requests start a frame,
and at most 6 while a delta is open. A done request's slot is reused once the
ring comes round to it. dest must be aligned to a cache line. Without the word
nothing here is made.

The same word drives a probe of it: every 150 frames one delta of 38 pieces at
stickprobe's offsets and 4 ground reads of 1 KB, each checked against a
synchronous read of the same bytes once the thread is idle */
/* (S1READER_SLOTS, _GROUND, _DELTA: psp_geo.h, the draw box's step asks too) */
#define S1READER_PIECE (64 * 1024)
#define S1READER_GROUND_A_FRAME 4
#define S1READER_GROUND_A_DELTA 6
#define S1PROBE_GROUND 4
#define S1PROBE_GROUND_BYTES 1024
#define S1PROBE_DELTA_BYTES (STICKPROBE_READS * S1READER_PIECE)
/* the delta, the ground reads, then a piece for the synchronous read */
#define S1PROBE_BUFFER (S1PROBE_DELTA_BYTES + S1PROBE_GROUND * S1PROBE_GROUND_BYTES + S1READER_PIECE)

struct s1reader_request
{
	unsigned int offset, bytes;
	/* NULL: the bytes run on from offset. Else piece k is read from pieces[k] */
	const unsigned int *pieces;
	unsigned char *dest;
	unsigned int asked, us; /* us: from the ask to the last piece */
	unsigned int got;       /* bytes taken so far; short of `bytes` if a read failed */
	unsigned char class;
	volatile unsigned char waiting, done;
};

static SceUID s1reader_thread = -1, s1reader_file = -1;
static struct s1reader_request *s1reader_ring = NULL;
static unsigned char *s1probe_buffer = NULL;
static unsigned int s1reader_file_bytes = 0;
static volatile int s1reader_stop = 0;
/* each written by one thread only: a delta is open while the asks are past the done */
static volatile unsigned int s1reader_delta_asks;
static volatile int s1reader_ground_this_frame = 0, s1reader_ground_this_delta = 0;
static unsigned int s1reader_head = 0; /* the next slot to fill: the oldest */
static unsigned int s1reader_asks, s1reader_full;
static volatile unsigned int s1reader_done, s1reader_done_class[2], s1reader_read_bytes, s1reader_worst_us;
static unsigned int s1probe_pieces[STICKPROBE_READS];
static int s1probe_slot[1 + S1PROBE_GROUND], s1probe_slots = 0;
static unsigned int s1probe_ground_k, s1probe_unequal;
/* "s1pack" on at this map's open: its probe (below) takes the place of this one */
static int s1pack_probe_on = 0;
/* round 4 (s1pack-emu4: the log's batch open failed MFILE, pack and reader each
held a handle all map): under s1pack the reader reads through the pack's own
handle (s1pack_fd) and never closes it. The pack's main-thread file calls
(s1pack_span's table read, a write) run only while the reader is idle: the
probe asks one span at a time */
static int s1reader_shared = 0;
/* "s1form" (task s1f-src; lead 03:5x): the step's spans read from the pack.
The pack is opened at map open for the bake's writer, and after that taken
for a step's reads and let go once the reader is idle (psp_s1form_open,
_close); neither probe runs. The reader shares the pack's handle, -1 between
steps, which it never reads while it has nothing asked */
static int s1form_on = 0;
static unsigned int s1form_opens, s1form_refused, s1form_open_us, s1form_open_worst;

/* where piece k of a request starts in the pack */
static unsigned int s1reader_piece_at(const struct s1reader_request *request, unsigned int k)
{
	return request->pieces ? request->pieces[k] : request->offset + k * S1READER_PIECE;
}

static int s1reader_delta_open(void)
{
	return s1reader_delta_asks != s1reader_done_class[S1READER_DELTA];
}

/* the request to read a piece of next: the oldest ground one the caps allow,
else the oldest delta */
static struct s1reader_request *s1reader_next(void)
{
	struct s1reader_request *delta = NULL;
	unsigned int i;

	for (i = 0; i < S1READER_SLOTS; i++)
	{
		struct s1reader_request *request = &s1reader_ring[(s1reader_head + i) % S1READER_SLOTS];

		if (!request->waiting)
			continue;
		if (request->class == S1READER_DELTA)
		{
			if (!delta)
				delta = request;
		}
		else if (request->got || (s1reader_ground_this_frame < S1READER_GROUND_A_FRAME &&
			(!s1reader_delta_open() || s1reader_ground_this_delta < S1READER_GROUND_A_DELTA)))
			return request;
	}
	return delta;
}

static int s1reader_run(SceSize size, void *argument)
{
	(void)size;
	(void)argument;
	while (!s1reader_stop)
	{
		struct s1reader_request *request = s1reader_next();
		unsigned int want;
		SceInt64 result = 0;
		int failed;

		if (!request)
		{
			/* (a wakeup sent before this sleep is kept, so none is lost) */
			sceKernelSleepThread();
			continue;
		}
		if (!request->got && request->class == S1READER_GROUND)
		{
			s1reader_ground_this_frame++;
			if (s1reader_delta_open())
				s1reader_ground_this_delta++;
		}
		want = request->bytes - request->got;
		if (want > S1READER_PIECE)
			want = S1READER_PIECE;
		failed = sceIoLseek32(s1reader_file, s1reader_piece_at(request, request->got / S1READER_PIECE), PSP_SEEK_SET) < 0 ||
			sceIoReadAsync(s1reader_file, request->dest + request->got, want) < 0 ||
			sceIoWaitAsync(s1reader_file, &result) < 0 || result != (SceInt64)want;
		if (!failed)
		{
			request->got += want;
			s1reader_read_bytes += want;
		}
		if (failed || request->got >= request->bytes)
		{
			request->us = sceKernelGetSystemTimeLow() - request->asked;
			if (request->us > s1reader_worst_us)
				s1reader_worst_us = request->us;
			if (request->class == S1READER_DELTA)
			{
				s1reader_ground_this_delta = 0;
			}
			s1reader_done_class[request->class]++;
			s1reader_done++;
			request->waiting = 0;
			request->done = 1;
		}
	}
	return 0;
}

/* the game thread's ask: the request's slot, or -1 with the ring full
(exported for "s1form": psp_geo.h) */
__attribute__((noinline)) int s1reader_ask(unsigned int offset, unsigned int bytes, void *dest, int class,
	const unsigned int *pieces)
{
	int slot = (int)s1reader_head;
	struct s1reader_request *request;

	if (s1reader_thread < 0 || !bytes)
		return -1;
	request = &s1reader_ring[slot];
	if (request->waiting)
	{
		s1reader_full++;
		return -1;
	}
	request->offset = offset;
	request->bytes = bytes;
	request->pieces = pieces;
	request->dest = dest;
	request->class = (unsigned char)class;
	request->got = request->us = 0;
	request->done = 0;
	request->asked = sceKernelGetSystemTimeLow();
	s1reader_head = (s1reader_head + 1) % S1READER_SLOTS;
	s1reader_asks++;
	/* (the thread is above this one: it may run from the wakeup on, so the
	request is whole before it's marked waiting) */
	if (class == S1READER_DELTA)
		s1reader_delta_asks++;
	__asm__ volatile("" ::: "memory");
	request->waiting = 1;
	sceKernelWakeupThread(s1reader_thread);
	return slot;
}

int s1reader_slot_state(int slot)
{
	const struct s1reader_request *request;

	if (!s1reader_ring || slot < 0 || slot >= S1READER_SLOTS)
		return -1;
	request = &s1reader_ring[slot];
	if (!request->done)
		return 0;
	return request->got >= request->bytes ? 1 : -1;
}

int s1reader_idle(void)
{
	return s1reader_thread < 0 || s1reader_done == s1reader_asks;
}

int psp_s1form_on(void)
{
	return s1form_on;
}

int psp_s1form_open(void)
{
	unsigned int at, us;

	if (!s1form_on)
		return 0;
	if (s1pack_fd() >= 0)
		return 1;
	at = sceKernelGetSystemTimeLow();
	if (!s1pack_reopen())
	{
		s1form_refused++;
		return 0;
	}
	us = sceKernelGetSystemTimeLow() - at;
	s1form_opens++;
	s1form_open_us += us;
	if (us > s1form_open_worst)
		s1form_open_worst = us;
	/* (the reader is idle: it reads only what's asked after this) */
	s1reader_file = (SceUID)s1pack_fd();
	return 1;
}

void psp_s1form_close(void)
{
	if (!s1form_on || s1pack_fd() < 0 || !s1reader_idle())
		return;
	s1pack_release();
	s1reader_file = (SceUID)s1pack_fd();
}

void psp_s1form_wait_idle(void)
{
	while (!s1reader_idle())
		sceKernelDelayThread(500);
}

void psp_s1form_counts(unsigned int *opens, unsigned int *refused, unsigned int *us, unsigned int *worst_us)
{
	*opens = s1form_opens;
	*refused = s1form_refused;
	*us = s1form_open_us;
	*worst_us = s1form_open_worst;
}

static void s1reader_report(const char *when)
{
	platform_log("s1reader: %s %d: asks %u done %u ground %u delta %u KB %u worst us %u queue-full %u unequal %u queued %u",
		when, (int)frame, s1reader_asks, s1reader_done, s1reader_done_class[S1READER_GROUND],
		s1reader_done_class[S1READER_DELTA], s1reader_read_bytes / 1024, s1reader_worst_us, s1reader_full,
		s1probe_unequal, s1reader_asks - s1reader_done);
}

/* one probe request against a synchronous read on the same handle; only with
the thread idle */
static int s1probe_equal(const struct s1reader_request *request)
{
	unsigned char *scratch = s1probe_buffer + S1PROBE_BUFFER - S1READER_PIECE;
	unsigned int at;

	if (request->got != request->bytes)
		return 0;
	for (at = 0; at < request->bytes; at += S1READER_PIECE)
	{
		unsigned int want = request->bytes - at < S1READER_PIECE ? request->bytes - at : S1READER_PIECE;

		if (sceIoLseek32(s1reader_file, s1reader_piece_at(request, at / S1READER_PIECE), PSP_SEEK_SET) < 0 ||
			sceIoRead(s1reader_file, scratch, want) != (int)want || memcmp(scratch, request->dest + at, want))
			return 0;
	}
	return 1;
}

static void s1probe_ask(void)
{
	int slot, k;

	slot = s1reader_ask(s1probe_pieces[0], S1PROBE_DELTA_BYTES, s1probe_buffer, S1READER_DELTA, s1probe_pieces);
	if (slot >= 0)
		s1probe_slot[s1probe_slots++] = slot;
	for (k = 0; k < S1PROBE_GROUND; k++, s1probe_ground_k++)
	{
		/* (k * 977 KB mod the pack, k running on; kept inside 32 bits) */
		unsigned int at = (s1probe_ground_k % 4096) * (977u * 1024u) % (s1reader_file_bytes - S1PROBE_GROUND_BYTES);

		slot = s1reader_ask(at, S1PROBE_GROUND_BYTES, s1probe_buffer + S1PROBE_DELTA_BYTES + k * S1PROBE_GROUND_BYTES,
			S1READER_GROUND, NULL);
		if (slot >= 0)
			s1probe_slot[s1probe_slots++] = slot;
	}
}

/* (these three out of line, as stickprobe's) */
static __attribute__((noinline)) void s1reader_close(void)
{
	if (s1reader_thread >= 0)
	{
		s1reader_stop = 1;
		sceKernelWakeupThread(s1reader_thread);
		sceKernelWaitThreadEnd(s1reader_thread, NULL);
		sceKernelDeleteThread(s1reader_thread);
		s1reader_thread = -1;
		s1reader_report("stopped at frame");
	}
	if (s1reader_file >= 0)
	{
		/* (a shared handle is s1pack_close's) */
		if (!s1reader_shared)
			sceIoClose(s1reader_file);
		s1reader_file = -1;
	}
	s1reader_shared = 0;
	s1form_on = 0;
	/* (the drawbox heap stops on free(NULL)) */
	if (s1reader_ring)
		free(s1reader_ring);
	s1reader_ring = NULL;
	if (s1probe_buffer)
		free(s1probe_buffer);
	s1probe_buffer = NULL;
	s1probe_slots = 0;
}

/* shared_fd >= 0: read through that handle, not a new one (s1pack's) */
static __attribute__((noinline)) void s1reader_open(const char *path, int shared_fd)
{
	SceOff file_bytes = 0;
	int k;

	if (!psp_keep("s1reader"))
		return;
	s1reader_shared = shared_fd >= 0;
	s1reader_file = s1reader_shared ? (SceUID)shared_fd : sceIoOpen(path, PSP_O_RDONLY, 0);
	if (s1reader_file >= 0)
		file_bytes = sceIoLseek(s1reader_file, 0, PSP_SEEK_END);
	/* ("s1form": a pack just made is a header only, and grows with the bake) */
	if (file_bytes > S1READER_PIECE || (s1form_on && s1reader_file >= 0))
	{
		s1reader_ring = calloc(S1READER_SLOTS, sizeof(*s1reader_ring));
		if (!s1pack_probe_on && !s1form_on)
			s1probe_buffer = memalign(64, S1PROBE_BUFFER);
	}
	if (s1reader_ring && (s1probe_buffer || s1pack_probe_on || s1form_on))
	{
		s1reader_file_bytes = (unsigned int)file_bytes;
		for (k = 0; k < STICKPROBE_READS && !s1form_on; k++)
			s1probe_pieces[k] = ((unsigned int)k * STICKPROBE_STRIDE % (s1reader_file_bytes - S1READER_PIECE)) &
				~(S1READER_PIECE - 1u);
		sceIoChangeAsyncPriority(s1reader_file, ASYNC_PRIORITY);
		s1reader_stop = 0;
		s1reader_ground_this_frame = s1reader_ground_this_delta = 0;
		s1reader_delta_asks = 0;
		s1reader_head = s1reader_asks = s1reader_full = 0;
		s1reader_done = s1reader_done_class[0] = s1reader_done_class[1] = 0;
		s1reader_read_bytes = s1reader_worst_us = 0;
		s1probe_slots = 0;
		s1probe_ground_k = s1probe_unequal = 0;
		s1reader_thread = sceKernelCreateThread("s1reader", s1reader_run, 0x1f, 0x2000, 0, NULL);
		if (s1reader_thread >= 0 && sceKernelStartThread(s1reader_thread, 0, NULL) < 0)
		{
			sceKernelDeleteThread(s1reader_thread);
			s1reader_thread = -1;
		}
	}
	if (s1reader_thread < 0)
	{
		platform_log("s1reader: not started (handle %d, %u KB, buffer %s)", (int)s1reader_file,
			(unsigned int)(file_bytes / 1024), s1probe_buffer ? "made" : "none");
		s1reader_close();
		return;
	}
	platform_log("s1reader: on: %d slots, pieces of %d KB, pack %u KB", S1READER_SLOTS, S1READER_PIECE / 1024,
		s1reader_file_bytes / 1024);
}

/* "s1pack"'s probe, in place of s1reader's: at map open bsp 0, if the pack
hasn't it, is written as 24 made-up spans of 1, 7, 64, 130 and 497 KB in turn
(497 KB is s1span_largest's), each built in turn in one 497 KB buffer; word w
of span c is (w*4) ^ (c*0x9e3779b9) ^ map_crc. A second open of the same map
finds it kept. Then every 150 frames one span, in turn, is asked through
s1reader as a delta into the same buffer, and on done its words are checked.
The counts run on across loads */
#define S1PACKPROBE_SPANS 24
#define S1PACKPROBE_LARGEST (497 * 1024)
static const unsigned short s1packprobe_kb[5] = {1, 7, 64, 130, 497};
/* (the buffer is held only while a write or a read is in hand: 497 KB held
for the whole map stopped the 32 MB build, s1pack-emu2) */
static unsigned int *s1packprobe_buffer = NULL;
static int s1packprobe_live = 0;
static unsigned int s1packprobe_crc, s1packprobe_next, s1packprobe_cluster;
static int s1packprobe_slot = -1, s1packprobe_dry = 0;
int psp_log_flush_open(int *fails);     /* psp_platform.c */
unsigned int psp_heap_top_kb(void);     /* psp_platform.c */
static unsigned int s1packprobe_read, s1packprobe_unequal, s1packprobe_written, s1packprobe_kept, s1packprobe_noroom;

static __attribute__((noinline)) int s1packprobe_take(unsigned int bytes)
{
	s1packprobe_buffer = memalign(64, bytes);
	if (s1packprobe_buffer)
		return 1;
	/* (logged the first time, then counted on the frame line) */
	if (!s1packprobe_noroom++)
		platform_log("s1pack: no room for the probe's %u KB", bytes / 1024);
	return 0;
}

static void s1packprobe_drop(void)
{
	if (s1packprobe_buffer)
		free(s1packprobe_buffer);
	s1packprobe_buffer = NULL;
}

static unsigned int s1packprobe_word(unsigned int cluster, unsigned int w)
{
	return (w * 4) ^ (cluster * 0x9e3779b9u) ^ s1packprobe_crc;
}

static __attribute__((noinline)) void s1packprobe_close(void)
{
	/* (after s1reader_close: the thread reads into the buffer) */
	s1packprobe_drop();
	s1packprobe_slot = -1;
	s1packprobe_live = 0;
}

static __attribute__((noinline)) void s1packprobe_open(unsigned int map_crc)
{
	unsigned int bytes[S1PACKPROBE_SPANS], c, w;

	s1packprobe_close();
	s1packprobe_crc = map_crc;
	s1packprobe_next = 0;
	s1packprobe_live = 1;
	/* "s1packdry" (s1pack-emu3 round 3): the pack opened, but the probe neither
	writes nor reads (its frame line stays) */
	s1packprobe_dry = psp_keep("s1packdry") != 0;
	if (s1packprobe_dry)
	{
		platform_log("s1pack: probe dry: no write, no reads");
		return;
	}
	if (s1pack_has(0))
	{
		s1packprobe_kept++;
		platform_log("s1pack: bsp 0 kept");
		return;
	}
	if (!s1packprobe_take(S1PACKPROBE_LARGEST))
		return;
	for (c = 0; c < S1PACKPROBE_SPANS; c++)
		bytes[c] = s1packprobe_kb[c % 5] * 1024u;
	if (s1pack_begin(0, S1PACKPROBE_SPANS, bytes))
		for (c = 0; c < S1PACKPROBE_SPANS; c++)
		{
			for (w = 0; w < bytes[c] / 4; w++)
				s1packprobe_buffer[w] = s1packprobe_word(c, w);
			if (!s1pack_put(c, s1packprobe_buffer))
				break;
		}
	if (s1pack_end())
		s1packprobe_written += S1PACKPROBE_SPANS;
	s1packprobe_drop();
}

static __attribute__((noinline)) void s1packprobe_frame_end(void)
{
	if (!s1packprobe_live)
		return;
	if (s1packprobe_slot >= 0 && s1reader_ring[s1packprobe_slot].done)
	{
		const struct s1reader_request *request = &s1reader_ring[s1packprobe_slot];
		unsigned int w, words = request->bytes / 4, same = request->got == request->bytes;

		for (w = 0; same && w < words; w++)
			same = s1packprobe_buffer[w] == s1packprobe_word(s1packprobe_cluster, w);
		s1packprobe_read++;
		s1packprobe_unequal += !same;
		s1packprobe_slot = -1;
		s1packprobe_drop();
	}
	if (frame && frame % 300 == 0)
	{
		/* (round 3: H1 the heap, H2 a file call on the log's handle) */
		int log_fails, log_open = psp_log_flush_open(&log_fails);

		platform_log("s1pack: frame %d: spans read %u unequal %u written %u kept %u no room %u; "
			"free %d KB heap top %u KB; fd pack %d reader %d log %d (opens failed %d)", (int)frame,
			s1packprobe_read, s1packprobe_unequal, s1packprobe_written, s1packprobe_kept, s1packprobe_noroom,
			(int)(sceKernelTotalFreeMemSize() / 1024), psp_heap_top_kb(), s1pack_fd(), (int)s1reader_file,
			log_open, log_fails);
	}
	if (!s1packprobe_dry && s1packprobe_slot < 0 && frame && frame % STICKPROBE_FRAMES == 0)
	{
		unsigned int cluster = s1packprobe_next % S1PACKPROBE_SPANS, offset, bytes;

		if (s1pack_span(0, cluster, &offset, &bytes) && s1packprobe_take(bytes))
		{
			s1packprobe_slot = s1reader_ask(offset, bytes, s1packprobe_buffer, S1READER_DELTA, NULL);
			if (s1packprobe_slot >= 0)
			{
				s1packprobe_cluster = cluster;
				s1packprobe_next++;
			}
			else
				s1packprobe_drop();
		}
	}
}

static __attribute__((noinline)) void s1reader_frame_end(void)
{
	int k;

	if (s1reader_thread < 0)
		return;
	s1reader_ground_this_frame = 0;
	/* (all done: the thread has nothing to read, so the handle is free) */
	if (s1probe_slots && s1reader_done == s1reader_asks)
	{
		for (k = 0; k < s1probe_slots; k++)
			if (!s1probe_equal(&s1reader_ring[s1probe_slot[k]]))
				s1probe_unequal++;
		s1probe_slots = 0;
	}
	if (frame && frame % 300 == 0)
		s1reader_report("frame");
	/* (a batch still being read is left to finish) */
	if (s1pack_probe_on)
		s1packprobe_frame_end();
	else if (!s1form_on && !s1probe_slots && frame && frame % STICKPROBE_FRAMES == 0)
		s1probe_ask();
	/* (a ground request held by the frame's cap can start now) */
	if (s1reader_done != s1reader_asks)
		sceKernelWakeupThread(s1reader_thread);
}

void psp_geo_frame_end(void)
{
	stickprobe_frame_end();
	s1reader_frame_end();
	if (me_unprotected[0] != me_unprotected_logged && frame % 300 == 0)
	{
		platform_log("geometry: the Media Engine's lookups refused %lu blocks that weren't protected (mechunk; %lu in all)",
			me_unprotected[0] - me_unprotected_logged, me_unprotected[0]);
		me_unprotected_logged = me_unprotected[0];
	}
	if (place_index_me[0] > 0 && frame % 300 == 0)
	{
		/* (differences: the line is the ME's, never written here) */
		static unsigned long logged[2];

		platform_log("geometry: geoindexme: the Media Engine's lookups past its slot table: by the index %lu, scanned %lu; geoindexcheck: %lu compared, %lu differed (since the map began)",
			me_unprotected[1] - logged[0], me_unprotected[2] - logged[1], me_unprotected[3], me_unprotected[4]);
		logged[0] = me_unprotected[1];
		logged[1] = me_unprotected[2];
	}
	if (async_reads)
		poll();
	frame_read_bytes = 0;
	pump();
	if (frame_read_us > frame_read_worst_us)
		frame_read_worst_us = frame_read_us;
	frame_read_us = 0;
	if (frame_missed)
		miss_frames++;
	frame_missed = 0;
	psp_anim_frame_end();
	if (pack >= 0 && frame % 300 == 0)
	{
		unsigned int resident = 0, resident_bytes = 0;
		int index;

		for (index = 0; index < entry_count; index++)
			if (entries[index].state == 3)
			{
				resident++;
				resident_bytes += entries[index].size;
			}
		/* R4: the draws left out for a frame because their
		vertices weren't read yet (psp_fixups.py, psp_geometry_missing): a
		far object that vanishes for a few frames as you approach */
		extern unsigned long psp_geometry_draws_missed;

		platform_log("geometry: %lu hits, %lu misses (%lu frames missed something, %lu draws left out); %lu loaded (%lu KB), %lu evicted, %lu waited for room, %lu for the queue; %u blocks resident (%u KB of %u); reading %lu ms in all, worst frame %lu ms (%s); read past the frame's share for a draw %lu (%lu KB)",
			hits, misses, miss_frames, psp_geometry_draws_missed, loads, load_bytes / 1024, evictions, no_room, queue_full,
			resident, resident_bytes / 1024, cache_bytes() / 1024, read_us / 1000, frame_read_worst_us / 1000,
			async_reads ? "asynchronous" : "synchronous", past_share_reads, past_share_bytes / 1024);
		if (census_on > 0)
			census_report();
		platform_log("geometry: resident lookups (the renderer's) by the slot table %lu, by the index %lu, scanned %lu; index made %lu times (%s); geoindexcheck: %lu compared, %lu differed",
			place_slot_answers, place_index_answers, place_scans, place_builds,
			place_index_on > 0 ? "on" : place_index_on == 0 ? "off: geoscan" : "not asked yet", place_checked, place_differed);
#ifdef PSP_RECON
		geo_places_report();
#endif
		platform_log("geometry: the ring passed %lu blocks drawn in the last %d frames, and %lu times found none older",
			skips, geo_keep_frames, skip_fallbacks);
		if (pcv_table)
		{
			platform_log("geometry: preconvert: %lu draws locked a baked buffer, %lu blocks read (%lu KB), %lu fell back to the raw buffer",
				pcv_locks, pcv_loads, pcv_load_bytes / 1024, pcv_fallbacks);
			if (sspr_model_count)
				platform_log("geometry: sspr: %lu draws took a level made at bake (levels 0-3: %lu %lu %lu %lu)",
					sspr_swaps, sspr_levels_drawn[0], sspr_levels_drawn[1], sspr_levels_drawn[2], sspr_levels_drawn[3]);
			if (pcv_check)
				platform_log("geometry: preconvertcheck: %lu blocks checked against the run-time conversion, %lu differed",
					pcv_checked, pcv_check_differed);
			psp_ge_pcv_report();
		}
		psp_anim_report();
	}
	frame++;
}

static void forget_all(void)
{
	int index;

	if (inflight >= 0)
	{
		SceInt64 result;

		sceIoWaitAsync(pack, &result);
		inflight = -1;
	}
	for (index = 0; index < entry_count; index++)
	{
		entries[index].at = 0;
		entries[index].state = 0;
	}
	pending_count = 0;
	entry_count = 0;
	arena_next = arena_start;
	memset(hash_head, 0, sizeof(hash_head));
	memset(at_slot_cpu, 0, sizeof(at_slot_cpu));
	last_locked = -1;
	by_place_count = -1;
}

void psp_geo_close(void)
{
	stickprobe_close();
	s1reader_close();
	s1packprobe_close();
	s1pack_close();
	psp_anim_close();
	if (pack >= 0)
	{
		forget_all();
		sceIoClose(pack);
		pack = -1;
		platform_log("geometry: %s closed", pack_name);
	}
	pack_size = 0;
	arena_start = arena_end = arena_next = 0;
	extra_start = extra_end = 0;
	free(pcv_table);
	pcv_table = NULL;
	pcv_entries = pcv_start = pcv_end = 0;
	free(sspr_models);
	sspr_models = NULL;
	sspr_model_count = sspr_start = sspr_end = sspr_directory = 0;
	free(far_models);
	far_models = NULL;
	far_model_count = 0;
	psp_model_level = 4;
	psp_pcv_on = 0;
	psp_pcv_strips = 0;
	sceKernelDcacheWritebackRange(&psp_pcv_on, sizeof(psp_pcv_on));
	sceKernelDcacheWritebackRange(&psp_pcv_strips, sizeof(psp_pcv_strips));
}

/* the tag window's part the map never uses, past what the animation cache
took: "geowindow" makes it the cache's second stretch (64 KB or more) unless
"soundgeo" has it; the census says where it lies either way */
static void psp_geo_window(unsigned int window_at, unsigned int window_bytes, unsigned int tag_data_end, unsigned int window_end)
{
	unsigned int animation_end = psp_anim_window_end(), start, end;

	start = animation_end > window_at ? animation_end : window_at;
	start = (start + 63) & ~63u;
	end = window_bytes ? (window_at + window_bytes) & ~63u : 0;
	if (census_on > 0)
		platform_log("memcensus: tag window: the tags end at %08x (%u KB into it), the window at %08x; the span no BSP of this map uses %u KB at %08x; the animation cache took %u KB of it; free span %u KB",
			tag_data_end, (tag_data_end - 0x09600000u) / 1024, window_end, window_bytes / 1024, window_at,
			animation_end > window_at ? (animation_end - window_at) / 1024 : 0, end > start ? (end - start) / 1024 : 0);
	if (end <= start || end - start < 64 * 1024 || !psp_keep("geowindow"))
		return;
	/* the ring has one second stretch, and "soundgeo" took it first */
	if (extra_end > extra_start)
	{
		platform_log("geometry: geowindow: %u KB at %08x not used: the cache's second stretch is soundgeo's",
			(end - start) / 1024, start);
		return;
	}
	extra_start = start;
	extra_end = end;
	platform_log("geometry: geowindow: %u KB more at %08x (the tag window's part this map never uses): the cache %u KB",
		(end - start) / 1024, start, cache_bytes() / 1024);
}

/* a map's tags were loaded: its geometry pack, if it was built with one.
Called before the texture pack opens, so the texture cache's RAM share is
settled first */
/* SSPR's levels, when the pack has them and sspr asks: the trailer read,
the listed models' cutoffs made from their errors, the levels' range added
to the baked range (they're read and relocated as baked blocks) */
static void sspr_open(SceUID file, SceOff file_bytes, unsigned int entries)
{
	unsigned int trailer[16], k;
	const char *why = NULL;

	if (!psp_keep("sspr"))
		return;
	sspr_e = psp_keep("ssprhalf") ? 0.5f : psp_keep("sspr2") ? 2.0f : 1.0f;
	if (file_bytes < 64 || sceIoLseek32(file, (int)(file_bytes - 64), PSP_SEEK_SET) < 0 ||
		sceIoRead(file, trailer, sizeof(trailer)) != (int)sizeof(trailer) || trailer[0] != SSPR_MAGIC)
		why = "the pack has no levels (bake it with --sspr)";
	else if (trailer[4] != entries || trailer[1] % 64 || trailer[3] < trailer[1] ||
		trailer[3] + 32u * entries > trailer[1] + trailer[2] || trailer[5] + 24u * trailer[6] > trailer[1] + trailer[2] ||
		(SceOff)(HEADER_BYTES + trailer[1] + trailer[2]) > file_bytes || trailer[6] > 4096)
		why = "its levels don't fit the pack or its baked buffers";
	if (!why && trailer[6])
	{
		unsigned int words = 6 * trailer[6];
		unsigned int *raw = malloc(4 * words);

		sspr_models = malloc(sizeof(*sspr_models) * trailer[6]);
		if (!raw || !sspr_models || sceIoLseek32(file, HEADER_BYTES + trailer[5], PSP_SEEK_SET) < 0 ||
			sceIoRead(file, raw, 4 * words) != (int)(4 * words))
			why = "its models couldn't be read";
		else
			for (k = 0; k < trailer[6]; k++)
			{
				/* level L is drawn below e x D / error_L pixels: the engine
				steps down from the top while the size is under the cutoff
				at the level it's at, so that value is level L+1's cutoff;
				kept non-increasing downwards, and 0 below a level no part has */
				const float *f = (const float *)&raw[6 * k + 1];
				float diameter = f[0], above = 1e30f;
				int level;

				sspr_models[k].tag = raw[6 * k];
				sspr_models[k].cutoff[0] = 0.0f;
				for (level = 3; level >= 0; level--)
				{
					float error = f[1 + level], cut = error > 0.0f && above > 0.0f ? sspr_e * diameter / error : 0.0f;

					if (cut > above)
						cut = above;
					sspr_models[k].cutoff[level + 1] = cut;
					above = cut;
				}
			}
		free(raw);
	}
	if (why)
	{
		free(sspr_models);
		sspr_models = NULL;
		platform_log("geometry: sspr: not used: %s", why);
		return;
	}
	sspr_model_count = trailer[6];
	sspr_start = EXTERNAL_BASE + trailer[1];
	sspr_end = EXTERNAL_BASE + trailer[3];
	sspr_directory = EXTERNAL_BASE + trailer[3];
	if (trailer[1] + trailer[2] > pack_size)
		pack_size = trailer[1] + trailer[2];
	sspr_swaps = 0;
	memset(sspr_levels_drawn, 0, sizeof(sspr_levels_drawn));
	platform_log("geometry: sspr: %u models with levels made at bake, %u KB; budget %.1f px at 272 lines (rso is off "
		"under sspr: its re-locks don't know the level)", sspr_model_count, (trailer[3] - trailer[1]) / 1024, (double)sspr_e);
}

/* the far levels' directory, when the pack has one and farlevel asks */
static void far_open(SceUID file, SceOff file_bytes)
{
	unsigned int trailer[16];
	SceOff at = file_bytes - 64;
	const char *why = NULL;

	if (!psp_keep("farlevel") && !psp_keep_number("farlevel", 0))
		return;
	if (file_bytes < 128 || sceIoLseek32(file, (int)at, PSP_SEEK_SET) < 0 ||
		sceIoRead(file, trailer, sizeof(trailer)) != (int)sizeof(trailer))
		why = "the pack is too short";
	else if (trailer[0] == SSPR_MAGIC && (sceIoLseek32(file, (int)(at - 64), PSP_SEEK_SET) < 0 ||
		sceIoRead(file, trailer, sizeof(trailer)) != (int)sizeof(trailer)))
		why = "the trailer before sspr's can't be read";
	if (!why && trailer[0] != FAR_MAGIC)
		why = "the pack has no far levels (bake it with --far-level)";
	else if (!why && (trailer[1] % 64 || trailer[3] < trailer[1] || trailer[3] + 16u * trailer[4] > trailer[1] + trailer[2] ||
		(SceOff)(HEADER_BYTES + trailer[1] + trailer[2]) > file_bytes || !trailer[4] || trailer[4] > 4096))
		why = "its trailer doesn't add up";
	if (!why)
	{
		far_models = malloc(sizeof(*far_models) * trailer[4]);
		if (!far_models || sceIoLseek32(file, HEADER_BYTES + trailer[3], PSP_SEEK_SET) < 0 ||
			sceIoRead(file, far_models, sizeof(*far_models) * trailer[4]) != (int)(sizeof(*far_models) * trailer[4]))
			why = "no room for its directory, or it can't be read";
	}
	if (why)
	{
		free(far_models);
		far_models = NULL;
		platform_log("geometry: farlevel: not used: %s", why);
		return;
	}
	far_model_count = trailer[4];
	psp_far_version = trailer[5];
	if (trailer[1] + trailer[2] > pack_size)
		pack_size = trailer[1] + trailer[2];
	platform_log("geometry: farlevel: %u models with a far level, %u KB, made for %u px", far_model_count,
		(trailer[3] - trailer[1]) / 1024, trailer[6]);
}

/* the far block of a model (its tag), or 0: its pack address and bytes */
unsigned int psp_far_block(unsigned long model, unsigned int *bytes)
{
	unsigned int lo = 0, hi = far_model_count;

	while (lo < hi)
	{
		unsigned int mid = (lo + hi) / 2;

		if (far_models[mid].tag < model)
			lo = mid + 1;
		else
			hi = mid;
	}
	if (lo >= far_model_count || far_models[lo].tag != model)
		return 0;
	*bytes = far_models[lo].bytes;
	return far_models[lo].address;
}

/* FIXES_SSPR, after render_model's own pick: the level for a listed model
from its own cutoffs, the engine's for any other (the same loop) */
int psp_sspr_level(unsigned long model, float pixels, int engine_level)
{
	unsigned int lo = 0, hi = sspr_model_count;
	int level;

	while (lo < hi)
	{
		unsigned int mid = (lo + hi) / 2;

		if (sspr_models[mid].tag < model)
			lo = mid + 1;
		else
			hi = mid;
	}
	if (lo >= sspr_model_count || sspr_models[lo].tag != model)
		return engine_level;
	for (level = 4; level > 0 && pixels < sspr_models[lo].cutoff[level]; level--)
		;
	return level;
}

void psp_geo_map_opened(const char *name, unsigned int map_crc, const void *first_vertex_descriptor,
	unsigned int tag_data_end, unsigned int window_end)
{
	char path[128];
	unsigned int header[16];
	void *arena;
	int outside = first_vertex_descriptor && ((const unsigned int *)first_vertex_descriptor)[1] >= EXTERNAL_BASE;

	/* the load trace, from here to two seconds of play (psp_trace.c) */
	{
		extern void psp_trace_start(const char *why);

		psp_trace_start(name);
	}
	psp_geo_close();
	psp_structure_vertex_stride = outside ? 6 : 32;
	/* the bake's formats, from the pack (below) */
	map_formats = 0;
	if (!name || !name[0])
		return;
	{
		/* before any carve below reads it (B29) */
		extern void psp_showcase_refresh(const char *name);

		psp_showcase_refresh(name);
	}
	if (!outside)
		return;
	snprintf(path, sizeof(path), PSP_MAPS_ROOT "/%s.pgeo", name);
	pack = sceIoOpen(path, PSP_O_RDONLY, 0);
	if (pack < 0)
	{
		platform_log("geometry: the map keeps its geometry outside its tags, and there is no %s: nothing will be drawn", path);
		return;
	}
	if (sceIoRead(pack, header, sizeof(header)) != sizeof(header) || header[0] != 0x4F454750 /* PGEO */ || header[1] != 1)
	{
		platform_log("geometry: %s is not a geometry pack", path);
		sceIoClose(pack);
		pack = -1;
		return;
	}
	if (map_crc && header[2] != map_crc)
		platform_log("geometry: %s was built for another version of the map (crc %08x, map %08x): expect garbage",
			path, header[2], map_crc);
	pack_size = header[3];
	/* header word 10, the bake's formats: bits 0-3, the tag
	blocks invader-build -Z made slim (psp_tag_layouts.c) */
	map_formats = header[10];
	platform_log("geometry: %s: bake formats %lx", path, map_formats);
	if (header[15])
	{
		extern int psp_showcase_map;
		const char *why = header[15] != PCV_VERSION ? "a version this build doesn't know" :
			psp_keep("preconvertoff") ? "preconvertoff" : psp_keep("model14") ? "model14 converts at run time" :
			psp_showcase_map ? "the main menu converts at run time" : NULL;
		unsigned int start = header[11], bytes = header[12], table_at = header[13], entries = header[14];
		SceOff file_bytes = sceIoLseek(pack, 0, PSP_SEEK_END);
		unsigned int want = (psp_keep("skinw2") ? 1u : 0u) | (psp_keep("skinstrip") ? 2u : 0u);

		if (!why && want)
		{
			unsigned int directory[32], at = (start + bytes + 63) & ~63u, k, found = 0;

			if ((SceOff)(HEADER_BYTES + at + sizeof(directory)) <= file_bytes &&
				sceIoLseek32(pack, HEADER_BYTES + at, PSP_SEEK_SET) >= 0 &&
				sceIoRead(pack, directory, sizeof(directory)) == (int)sizeof(directory) &&
				directory[0] == PCV_VARIANTS && directory[1] <= 6)
				for (k = 0; k < directory[1]; k++)
					if (directory[2 + 5 * k] == want)
					{
						start = directory[3 + 5 * k];
						bytes = directory[4 + 5 * k];
						table_at = directory[5 + 5 * k];
						entries = directory[6 + 5 * k];
						found = 1;
						platform_log("geometry: preconvert: variant region%s%s", want & 1 ? " skinw2" : "",
							want & 2 ? " skinstrip" : "");
						break;
					}
			/* the words are on by default, so a pack baked without the variants
			keeps its plain region rather than leaving the baked buffers unused;
			the line says so, so an A/B on such a pack isn't read as one */
			if (!found)
			{
				platform_log("geometry: preconvert: no variant region%s%s in this pack: its plain region",
					want & 1 ? " skinw2" : "", want & 2 ? " skinstrip" : "");
				want = 0;
			}
		}

		if (!why && (start < pack_size || start % 64 || table_at < start || !entries || entries > 65535 ||
			table_at + 4 * (entries + 1) > start + bytes || (SceOff)(HEADER_BYTES + start + bytes) > file_bytes))
			why = "its region doesn't fit the pack";
		if (!why)
		{
			pcv_table = malloc(4 * (entries + 1));
			if (!pcv_table)
				why = "no heap for its table";
		}
		if (!why && (sceIoLseek32(pack, HEADER_BYTES + table_at, PSP_SEEK_SET) < 0 ||
			sceIoRead(pack, pcv_table, 4 * (entries + 1)) != (int)(4 * (entries + 1))))
			why = "its table couldn't be read";
		if (why)
		{
			free(pcv_table);
			pcv_table = NULL;
			platform_log("geometry: preconvert: the pack's baked model buffers (%u) not used: %s", entries, why);
		}
		else
		{
			pcv_entries = entries;
			pcv_start = EXTERNAL_BASE + start;
			pcv_end = EXTERNAL_BASE + table_at;
			pack_size = start + bytes;
			pcv_check = psp_keep("preconvertcheck");
			psp_pcv_strips = (want & 2) != 0;
			pcv_locks = pcv_loads = pcv_load_bytes = pcv_fallbacks = pcv_checked = pcv_check_differed = 0;
			psp_pcv_on = 1;
			platform_log("geometry: preconvert: %u model buffers baked in the GE's form, %u KB (table %u KB on the heap)%s",
				entries, (table_at - start) / 1024, (4 * (entries + 1) + 1023) / 1024, pcv_check ? "; preconvertcheck" : "");
			sspr_open(pack, file_bytes, entries);
			far_open(pack, file_bytes);
		}
		sceKernelDcacheWritebackRange(&psp_pcv_on, sizeof(psp_pcv_on));
		sceKernelDcacheWritebackRange(&psp_pcv_strips, sizeof(psp_pcv_strips));
	}
	snprintf(pack_name, sizeof(pack_name), "%s", name);
	async_reads = psp_keep("geoasync");
	if (async_reads)
		sceIoChangeAsyncPriority(pack, ASYNC_PRIORITY);
	frame_read_bytes = 0;
	frame_read_us = frame_read_worst_us = 0;
	/* from the heap, not carved from the texture cache: carved, Blood
	Gulch's 5 MB of textures no longer fit the RAM cache and are read from
	the Memory Stick as drawn, mid-frame, every frame (1.7-5 s a frame at
	the frame's end on the PSP). Blood Gulch's heap has 1.5 MB to spare (its
	peak was 3.4 of 5.0 MB) */
	/* a map whose texture pack is larger than the texture caches (every
campaign map: 9-14 MB against 5.3 MB) streams its textures as drawn anyway,
so the geometry cache takes its 1 MB from the texture RAM cache and leaves
the heap: from the heap, The Library runs out of heap at its first frame. A
pack that fits (Blood Gulch's) keeps the heap's, for the reason above */
	/* the size comes from the pack the textures will actually use (the
	asset track's, when chosen), and a size that can't be had is logged and
	counts as "too big": a wrong guess that way costs texture caching, the
	other way it starves the heap (it has, on the PSP) */
	{
		char texture_path[128];
		long texture_bytes;
		extern void *psp_tex_carve(unsigned int bytes);
		extern long psp_tex_pack_bytes(const char *name, char *path, int size);

		texture_bytes = psp_tex_pack_bytes(name, texture_path, sizeof(texture_path));
		if (texture_bytes < 0)
			platform_log("geometry: couldn't size %s (0x%08x): taken as larger than the texture caches",
				texture_path, (unsigned)texture_bytes);
		arena = NULL;
		if (!psp_keep("geoheap") && (texture_bytes < 0 || texture_bytes > TEXTURE_CACHES_BYTES))
		{
			if (heap_arena)
			{
				free(heap_arena);
				heap_arena = NULL;
			}
			arena_bytes = psp_keep("geo2") ? 2048 * 1024 : psp_keep("geo15") ? 1536 * 1024 : ARENA_BYTES;
#ifndef PSP_MULTIPLAYER
			/* "heaproom256", "heaproomN" (psp_ge.c): the level copies' room
			that leaves the heap is carved below this cache, and comes from
			here as far as it is over 1 MB (the rest from the textures) */
			{
				extern unsigned int psp_heaproom_bytes(void);
				unsigned int room = psp_heaproom_bytes();

				if (arena_bytes > ARENA_BYTES && room)
				{
					unsigned int give = room < arena_bytes - ARENA_BYTES ? room : arena_bytes - ARENA_BYTES;

					arena_bytes -= give;
					if (give < room)
						platform_log("geometry: heaproom: this cache gives %u KB of the %u KB; the textures give the rest",
							give / 1024, room / 1024);
				}
			}
#endif
			/* the main menu, the showcase (CLAUDE.md): its whole pack (ui's
			is about 130 KB) and 64 KB to spare, so the rest of the 1 MB is
			left to the textures it draws at full size */
			{
				extern int psp_showcase_map;
				unsigned int whole = ((pack_size + 0xFFFFu) & ~0xFFFFu) + 0x10000u;

				if (psp_showcase_map && whole < arena_bytes)
					arena_bytes = whole;
			}
			arena = psp_tex_carve(arena_bytes);
			arena_carved = arena != NULL;
		}
		if (!arena)
		{
			if (arena_carved)
			{
				psp_tex_carve(0);
				arena_carved = 0;
			}
			arena_bytes = ARENA_BYTES;
			if (!heap_arena)
				heap_arena = memalign(64, ARENA_BYTES);
			arena = heap_arena;
		}
	}
	if (!arena)
	{
		platform_log("geometry: no RAM for the cache; %s closed", path);
		sceIoClose(pack);
		pack = -1;
		pack_size = 0;
		return;
	}
	arena_start = arena_next = (unsigned int)arena;
	arena_end = arena_start + arena_bytes;
	{
		extern void *psp_sound_spare(unsigned long *bytes);
		extern int psp_showcase_map;
		unsigned long spare_bytes;
		void *spare = psp_sound_spare(&spare_bytes);

		/* (the main menu keeps its cache as it is) */
		if (spare && !psp_showcase_map)
		{
			extra_start = (unsigned int)spare;
			extra_end = extra_start + (unsigned int)spare_bytes;
			platform_log("geometry: and %lu KB at %08x that the sound cache doesn't take (soundgeo)", spare_bytes / 1024, extra_start);
		}
	}
	hits = misses = loads = load_bytes = evictions = too_big = failures = miss_frames = queue_full = no_room = 0;
	if (census_on < 0)
		census_on = psp_keep("memcensus") != 0;
	memset(census_read_at, 0, sizeof(census_read_at));
	memset(census_rereads, 0, sizeof(census_rereads));
	census_first = census_forgotten = 0;
	read_us = read_worst_us = 0;
	platform_log("geometry: %s, %u KB external; cache %u KB at %08x (%s)", path, pack_size / 1024, arena_bytes / 1024, arena_start,
		arena_carved ? "from the texture RAM cache: its textures stream anyway" : "heap");
	{
		/* words 8-9: the tag window's part the map never uses (the bake's
		measure over its BSPs), checked to lie between the tags' end and the
		window's */
		unsigned int window_at = header[8], window_bytes = header[9];

		if (window_bytes && (window_at < tag_data_end || window_at + window_bytes > window_end))
		{
			platform_log("animations: the pack's unused window part (%u KB at %08x) isn't between the tags' end (%08x) and the window's (%08x): not used",
				window_bytes / 1024, window_at, tag_data_end, window_end);
			window_at = window_bytes = 0;
		}
		/* a map built with its animations outside (invader-build -M)
		keeps their frame data at the front of this pack (the header's words 4-7:
		bytes, first and end offsets, the page it is laid out for), read through
		the animation cache, which takes the window's part first */
		if (header[4] && header[6] > header[5] && header[6] <= pack_size)
			psp_anim_map_opened(header[4], header[5], header[6], header[7], window_at, window_bytes, arena_carved);
		psp_geo_window(window_at, window_bytes, tag_data_end, window_end);
	}
	/* after the animation cache's share: the level copies' room past their
	arena, carved below it as this cache's was (psp_ge.c) */
	{
		extern void psp_ge_level_carve(int carve_from_textures);

		psp_ge_level_carve(arena_carved);
	}
	{
		/* the stencil bake, keyed by this pack's addresses */
		extern void psp_ge_stencils_open(const char *name, unsigned int map_crc);

		psp_ge_stencils_open(name, map_crc);
	}
	stickprobe_open(path);
	/* "s1pack": the pack beside the .pgeo is opened (made, or rebuilt on a
	mismatch) and its probe writes bsp 0 before the reader opens it */
	s1pack_probe_on = s1pack_open(path, map_crc);
	/* "s1form": the same pack and one handle, the bake's writer and the
	step's reads in place of the probe (s1pack's bsp 0 is a real bsp's) */
	s1form_opens = s1form_refused = s1form_open_us = s1form_open_worst = 0;
	if (s1pack_probe_on && psp_keep("s1form"))
	{
		s1pack_probe_on = 0;
		s1form_on = 1;
		s1reader_open(NULL, s1pack_fd());
		platform_log("s1form: %s: pack open, reader %s", name, s1reader_thread >= 0 ? "on" : "off");
	}
	else if (s1pack_probe_on)
	{
		char s1p[128];

		s1packprobe_open(map_crc);
		s1pack_path(path, s1p, sizeof(s1p));
		/* (one handle: s1pack-emu4's MFILE) */
		s1reader_open(s1p, s1pack_fd());
	}
	else
		s1reader_open(path, -1);
}

/* the PSP is about to sleep: the volatile partition goes back to the system
(psp_tex_suspend), and the blocks in it are forgotten */
/* a read in flight finished, so its descriptor can be closed */
void psp_geo_settle(void)
{
	if (pack >= 0 && inflight >= 0)
	{
		SceInt64 result;

		sceIoWaitAsync(pack, &result);
		poll();
	}
}

void psp_geo_suspend(void)
{
	/* (the probes stay off until the next map opens) */
	stickprobe_close();
	s1reader_close();
	s1packprobe_close();
	s1pack_close();
	/* the arena is in the heap, which sleep keeps: only a read in flight is
	finished first */
	psp_geo_settle();
	/* carved from the texture RAM cache, the arena goes back to the
	system with the volatile partition: its blocks are forgotten (the renderer
	re-reads what it draws) */
	if (arena_carved)
		forget_all();
	psp_anim_suspend();
	{
		extern void psp_ge_level_carve_suspend(void);

		psp_ge_level_carve_suspend();
	}
}

void psp_geo_resume(void)
{
}

/* this heartbeat window's Memory Stick reads for geometry, for the
log's io: line (psp_platform.c) */
void psp_geo_io_window(unsigned long *reads, unsigned long *us, unsigned long *worst_us)
{
	*reads = window_reads;
	*us = window_us;
	*worst_us = window_worst_us;
	window_reads = window_us = window_worst_us = 0;
}

/* ---------- the renderer's and object lighting's way in */

struct vertex_buffer
{
	short type;
	unsigned short pad;
	long count;
	long offset;
	void *base_address;
	void *hardware_format;
};
struct triangle_buffer
{
	short type;
	unsigned short pad;
	long count;
	void *base_address;
	void *hardware_format;
};
long rasterizer_geometry_get_vertex_size(short type);

/* a vertex buffer's bytes: the cache's copy when the map keeps them outside,
the tag data otherwise (the D3D shim's lock is Data itself: physical and
virtual addresses are the same on the PSP). NULL: not there this frame */
/* the raw buffer, as the map gives it: for the see-through queue, which
converts its own rigid copy (and for every buffer when nothing is baked) */
void *psp_vertex_lock_raw(const struct vertex_buffer *buffer)
{
	unsigned int address;

	if (!buffer || !buffer->hardware_format)
		return NULL;
	/* the hardware format is the 12-byte descriptor {Common, Data, Lock}; Data
	is the pointer the map gave */
	address = ((const unsigned int *)buffer->hardware_format)[1];
	if (psp_geo_external(address))
		return psp_geo_lock(address, (unsigned int)buffer->count * (unsigned int)rasterizer_geometry_get_vertex_size(buffer->type));
	return (void *)address;
}

/* the block header's words the lock checks (psp_ge.c, struct pcv_header) */
#define PCV_MAGIC 0x31564350u
#define PCV_HEADER_BYTES 64

/* a model's vertex buffer: its baked block's records when the pack has one
(the opaque draws, and rso's re-lock of them), else the raw buffer. A block
whose header names another buffer (a map and pack from different bakes) is
left for the raw buffer */
void *psp_vertex_lock(const struct vertex_buffer *buffer)
{
	unsigned int index, address;
	unsigned int *block;

	if (!pcv_table || !buffer || !buffer->hardware_format || !buffer->pad || buffer->pad > pcv_entries ||
		(buffer->type != 4 && buffer->type != 5) /* the model's two forms */)
		return psp_vertex_lock_raw(buffer);
	index = buffer->pad - 1u;
	address = ((const unsigned int *)buffer->hardware_format)[1];
	/* a skinned block carries its plan too: one the cache can't hold at all
	is drawn from the raw buffer, which may fit */
	if (alignment(pcv_table[index + 1] - pcv_table[index]) > largest_stretch())
	{
		pcv_fallbacks++;
		return psp_vertex_lock_raw(buffer);
	}
	block = psp_geo_lock(pcv_table[index], pcv_table[index + 1] - pcv_table[index]);
	if (!block)
		return NULL;
	if (block[0] != PCV_MAGIC || block[7] != address)
	{
		pcv_fallbacks++;
		return psp_vertex_lock_raw(buffer);
	}
	if (sspr_model_count && psp_model_level < 4)
	{
		/* the level the engine picked, when the bake made one for this
		buffer: its block, whose own triangle list the draw takes
		(psp_ge_draw_model); else the top as before */
		const unsigned int *directory = psp_geo_lock(sspr_directory + 32u * index, 32);
		unsigned int level_at = directory ? directory[2 * psp_model_level] : 0;
		unsigned int bytes = directory ? directory[2 * psp_model_level + 1] : 0;
		unsigned int *level_block = level_at && bytes && (unsigned int)alignment(bytes) <= largest_stretch() ?
			psp_geo_lock(level_at, bytes) : NULL;

		if (level_block && level_block[0] == PCV_MAGIC && (level_block[1] & PCV_LEVEL) && level_block[7] == address)
		{
			{
				sspr_swaps++;
				sspr_levels_drawn[psp_model_level]++;
				pcv_locks++;
				psp_ge_pcv_locked(level_block);
				return (unsigned char *)level_block + PCV_HEADER_BYTES;
			}
		}
		/* the top's block may have gone meanwhile: locked again */
		block = psp_geo_lock(pcv_table[index], pcv_table[index + 1] - pcv_table[index]);
		if (!block)
			return NULL;
	}
	pcv_locks++;
	psp_ge_pcv_locked(block);
	if (pcv_check && !block[13])
	{
		/* the run-time conversion of the same bytes, once a load: the raw
		buffer and its triangles are read here, beside the block */
		unsigned int raw_bytes = (unsigned int)buffer->count * (unsigned int)rasterizer_geometry_get_vertex_size(buffer->type);
		unsigned int index_count = block[4];
		const void *raw = psp_geo_lock(address, raw_bytes);
		const unsigned short *indices = raw && block[14] ? psp_geo_lock(block[14], 2 * index_count) : NULL;

		/* (either may have taken the other's room: both are checked again) */
		if (raw && indices && psp_geo_lock(address, raw_bytes) == raw &&
			psp_geo_lock(pcv_table[index], pcv_table[index + 1] - pcv_table[index]) == block)
		{
			pcv_checked++;
			if (!psp_ge_pcv_check(block, raw, raw_bytes, indices))
				pcv_check_differed++;
			block[13] = 1;
			sceKernelDcacheWritebackRange(block, PCV_HEADER_BYTES);
		}
	}
	return (unsigned char *)block + PCV_HEADER_BYTES;
}

/* a baked block's header when vertices are its records, NULL otherwise; on
either CPU */
const void *psp_geo_baked(const void *vertices)
{
	int index;

	if (!psp_pcv_on)
		return NULL;
	index = resident_entry(vertices);
	if (index < 0 || ((entries[index].address < pcv_start || entries[index].address >= pcv_end) &&
		(entries[index].address < sspr_start || entries[index].address >= sspr_end)) ||
		(unsigned int)vertices != entries[index].at + PCV_HEADER_BYTES)
		return NULL;
	return (const void *)entries[index].at;
}

/* a level vertex buffer's address as the map gives it, in the tags or in the
pack: psp_ge.c's level paths draw from their own copies of a material, and
take the pack's bytes through the cache only while building them */
void *psp_level_vertices(const struct vertex_buffer *buffer)
{
	if (!buffer || !buffer->hardware_format)
		return NULL;
	return (void *)((const unsigned int *)buffer->hardware_format)[1];
}

void *psp_index_lock(const struct triangle_buffer *buffer)
{
	unsigned int address, count;

	if (!buffer || !buffer->hardware_format)
		return NULL;
	address = ((const unsigned int *)buffer->hardware_format)[1];
	count = buffer->type == 1 /* precompiled strip */ ? (unsigned int)buffer->count + 2 : 3 * (unsigned int)buffer->count;
	if (psp_geo_external(address))
		return psp_geo_lock(address, count * 2);
	return (void *)address;
}
