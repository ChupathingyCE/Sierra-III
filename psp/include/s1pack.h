/* s1pack.h - bspform S1's pack: the PSP's own bake of a map's bsps, one file
beside the map's .pgeo (the same path with .s1p), keyed by S1PACK_VERSION and
the map's crc (lead 2026-12-10 02:4x, writer B: baked at a bsp's first load,
rebaked on a mismatch). All of it under the keep word "s1pack": without it
nothing is opened and every call is a no-op.

Form: a header {magic 'S1PK', S1PACK_VERSION, map_crc, 32 bsp slots}, padded
to 64 bytes; then per written bsp a section: its table, cluster_count x
{offset, bytes} (offsets from the file's start), then its spans, each span
starting on 64 bytes. */
#ifndef S1PACK_H
#define S1PACK_H

/* bumped by any change to the span form: a pack of another version is rebuilt */
/* 2 (s1f-src): s1pack's probe wrote made-up spans as bsp 0 under 1 */
/* 3 (s1f-src): a list's GE_CALLs are offsets into the block, not its address */
/* 4 (s1f-src): a CALL to the fog slot is a mark (S1SPAN_FOG_MARK), not an offset */
/* 5 (s1f-fetch; the task's "3", which s1f-src took first): under "s1fetch" a
bsp's section holds two more spans after its clusters, the ground index and
entries (cluster_count + 2) */
#define S1PACK_VERSION 5
/* s1-block (3): or'd into the version under "s1block", where a list's CALLs are
offsets into the records' own area: a pack of either form is rebuilt by the
other */
#define S1PACK_RECORDS_APART 0x100
/* s1-readers (1): or'd in under "s1block3b" too, where a pooled chunk's span
carries its pool-number part after the indices */
#define S1PACK_POOL_NUMBERS 0x200
/* s1-undrawn: or'd in under "s1undrawn" too, where every pooled material's
chunk has its parts, drawn or not, and a normals part follows the pool numbers */
#define S1PACK_UNDRAWN 0x400
#define S1PACK_BSPS 32
#define S1PACK_ALIGN 64

/* open the map's pack, or make it; a bad magic, version or map crc truncates
it to a fresh header ('s1pack: rebuilt: <why>'). 1 when open */
int s1pack_open(const char *pgeo_path, unsigned int map_crc);
/* the pack's path for a .pgeo path (the extension swapped for .s1p) */
void s1pack_path(const char *pgeo_path, char *path, unsigned int size);
/* bsp's slot is valid: written whole under this version and map crc */
int s1pack_has(unsigned int bsp);
/* s1f-fetch: the spans bsp's valid slot holds (its clusters, + 2 with the
ground's), 0 when it has none */
unsigned int s1pack_spans(unsigned int bsp);
/* s1f-fetch (2): bytes at offset read synchronously on the pack's handle, on
the main thread while the reader is idle (as s1pack_span's table read); 1 whole */
int s1pack_read(unsigned int offset, unsigned int bytes, void *dest);
/* write a bsp's spans at the pack's end, synchronously; its slot is written
after them, so a bsp cut off mid-write stays invalid */
int s1pack_write_bsp(unsigned int bsp, unsigned int cluster_count, void const *const *spans,
	unsigned int const *bytes);
/* the same write a span at a time, for a writer that builds the spans one
after another in one buffer: begin, then put for clusters 0, 1, ... in order,
then end (1 when the slot is written) */
int s1pack_begin(unsigned int bsp, unsigned int cluster_count, unsigned int const *bytes);
int s1pack_put(unsigned int cluster, const void *span);
int s1pack_end(void);
/* s1f-fetch (5): bytes written at the pack's end ahead of a bsp's section, a
piece at a time (begin gives their offset; end rounds the pack's end past
them; no write of a section may be open). Left unclaimed, they are dead bytes */
int s1pack_ahead_begin(unsigned int *offset);
int s1pack_ahead_put(const void *data, unsigned int bytes);
int s1pack_ahead_end(void);
/* the next section's table points cluster at bytes already written ahead; its
put takes any span and writes nothing */
void s1pack_place(unsigned int cluster, unsigned int offset, unsigned int bytes);
/* where cluster's span lies in the pack; 0 if the bsp or cluster has none */
int s1pack_span(unsigned int bsp, unsigned int cluster, unsigned int *offset, unsigned int *bytes);
void s1pack_close(void);
/* the pack's open handle, or -1 (s1pack-emu3 round 3: beside the log's) */
int s1pack_fd(void);
/* "s1form" (lead 03:5x: S1 opens, reads a step and closes): the handle closed
with the header and tables kept, and taken again (1 when open). s1pack_has and
s1pack_span answer only while it's open */
void s1pack_release(void);
int s1pack_reopen(void);

#endif
