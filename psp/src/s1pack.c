/* s1pack.c - bspform S1's pack writer and index (s1pack.h has the form).

One handle, read and write, opened at map open and closed with the geometry
cache; S1's async reader (psp_geo.c, "s1reader") reads the spans on its own
handle. A bsp's section goes at the pack's end, written synchronously, and its
slot in the header is written only after it, so a write cut off (a crash, the
power) leaves the slot as it was. A bsp's table is read once, on its first
s1pack_span, and kept until the close. */
#include <pspkernel.h>
#include <pspiofilemgr.h>
#include <stdio.h>
#include <stdlib.h>
#include <malloc.h>
#include <string.h>
#include "s1pack.h"

int psp_keep(const char *name);
void platform_log(const char *format, ...);

#define S1PACK_MAGIC 0x4B503153 /* 'S1PK' */

struct s1pack_slot
{
	unsigned int version, map_crc, bsp, offset, bytes, clusters;
};

struct s1pack_header
{
	unsigned int magic, version, map_crc;
	struct s1pack_slot slot[S1PACK_BSPS];
	unsigned char pad[52]; /* to 832, a multiple of 64 */
};

typedef char s1pack_header_bytes[(sizeof(struct s1pack_header) % S1PACK_ALIGN) == 0 ? 1 : -1];

static SceUID s1pack_file = -1;
static struct s1pack_header s1pack_head;
static unsigned int s1pack_crc, s1pack_end_at; /* the file's end: the next section's start, aligned */
/* each bsp's table, {offset, bytes} a cluster, once read or written */
static unsigned int *s1pack_table[S1PACK_BSPS];
/* the write in hand (s1pack_begin to s1pack_end) */
static int s1pack_writing = 0, s1pack_failed;
static unsigned int s1pack_bsp, s1pack_clusters, s1pack_next, s1pack_at, s1pack_section, s1pack_started;
static unsigned int *s1pack_new_table;
/* s1f-fetch (5): the bytes written ahead (their pen, 0 none), and the next
section's placed span (cluster + 1, 0 none) */
static unsigned int s1pack_ahead_at, s1pack_placed, s1pack_placed_offset, s1pack_placed_bytes;
/* "s1form" (lead 03:5x, open per step read): the path s1pack_open took, for
s1pack_reopen; empty until an open made or found the pack */
static char s1pack_kept_path[128];

/* s1p-device: the sum line's crc over a bsp's span bytes, slot by slot in
cluster order, unpadded (tools/s1packbake.py --sum prints the host pack's). The
bytes written ahead take their own, joined in at their slot */
static unsigned int s1pack_sum, s1pack_sum_bytes, s1pack_ahead_sum, s1pack_ahead_bytes;

/* zlib's crc32, chained as Python's zlib.crc32(data, crc) */
static unsigned int s1pack_crc32(unsigned int crc, const void *data, unsigned int bytes)
{
	static const unsigned int nibble[16] = {
		0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4, 0x4db26158, 0x5005713c,
		0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c, 0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c};
	const unsigned char *byte = (const unsigned char *)data;

	crc = ~crc;
	while (bytes--)
	{
		crc ^= *byte++;
		crc = (crc >> 4) ^ nibble[crc & 15];
		crc = (crc >> 4) ^ nibble[crc & 15];
	}
	return ~crc;
}

/* a times b modulo the crc's polynomial, bits reflected (a not 0) */
static unsigned int s1pack_crc_times(unsigned int a, unsigned int b)
{
	unsigned int bit, product = 0;

	for (bit = 0x80000000u; bit; bit >>= 1)
	{
		if (a & bit)
			product ^= b;
		b = b & 1 ? (b >> 1) ^ 0xedb88320u : b >> 1;
	}
	return product;
}

/* the crc of A then B, from A's, B's and B's length (zlib's crc32_combine) */
static unsigned int s1pack_crc_join(unsigned int first, unsigned int second, unsigned int second_bytes)
{
	unsigned int shift = 0x80000000u, power = 0x00800000u; /* 1, and x^8 */

	for (; second_bytes; second_bytes >>= 1)
	{
		if (second_bytes & 1)
			shift = s1pack_crc_times(power, shift);
		power = s1pack_crc_times(power, power);
	}
	return s1pack_crc_times(shift, first) ^ second;
}

/* the version this run writes and takes (s1pack.h) */
static unsigned int s1pack_version(void)
{
	return S1PACK_VERSION | (psp_keep("s1block") ? S1PACK_RECORDS_APART : 0) |
		(psp_keep("s1block") && psp_keep("s1block3b") ? S1PACK_POOL_NUMBERS : 0) |
		(psp_keep("s1block") && psp_keep("s1block3b") && psp_keep("s1undrawn") ? S1PACK_UNDRAWN : 0);
}

static unsigned int s1pack_round(unsigned int at)
{
	return (at + S1PACK_ALIGN - 1) & ~(S1PACK_ALIGN - 1u);
}

/* zeros from at up to the next 64 bytes, the pen at `at` */
static int s1pack_pad(unsigned int at)
{
	static const unsigned char zeros[S1PACK_ALIGN];
	unsigned int gap = s1pack_round(at) - at;

	return !gap || sceIoWrite(s1pack_file, zeros, gap) == (int)gap;
}

void s1pack_path(const char *pgeo_path, char *path, unsigned int size)
{
	const char *dot = strrchr(pgeo_path, '.');
	unsigned int stem = dot ? (unsigned int)(dot - pgeo_path) : (unsigned int)strlen(pgeo_path);

	snprintf(path, size, "%.*s.s1p", (int)stem, pgeo_path);
}

void s1pack_close(void)
{
	int k;

	if (s1pack_file >= 0)
	{
		sceIoClose(s1pack_file);
		s1pack_file = -1;
	}
	/* (the drawbox heap stops on free(NULL): lesson free-null-any-close) */
	for (k = 0; k < S1PACK_BSPS; k++)
		if (s1pack_table[k])
		{
			free(s1pack_table[k]);
			s1pack_table[k] = NULL;
		}
	if (s1pack_new_table)
		free(s1pack_new_table);
	s1pack_new_table = NULL;
	s1pack_writing = 0;
	s1pack_ahead_at = s1pack_placed = 0;
}

int s1pack_ahead_begin(unsigned int *offset)
{
	if (psp_keep("s1packonly") || s1pack_file < 0 || s1pack_writing ||
		sceIoLseek32(s1pack_file, (int)s1pack_end_at, PSP_SEEK_SET) < 0)
		return 0;
	s1pack_ahead_sum = s1pack_ahead_bytes = 0;
	*offset = s1pack_ahead_at = s1pack_end_at;
	return 1;
}

int s1pack_ahead_put(const void *data, unsigned int bytes)
{
	if (!s1pack_ahead_at || s1pack_file < 0 ||
		(bytes && sceIoWrite(s1pack_file, data, bytes) != (int)bytes))
	{
		s1pack_ahead_at = 0;
		return 0;
	}
	s1pack_ahead_at += bytes;
	s1pack_ahead_sum = s1pack_crc32(s1pack_ahead_sum, data, bytes);
	s1pack_ahead_bytes += bytes;
	return 1;
}

int s1pack_ahead_end(void)
{
	unsigned int at = s1pack_ahead_at;

	s1pack_ahead_at = 0;
	if (!at || s1pack_file < 0 || !s1pack_pad(at))
		return 0;
	s1pack_end_at = s1pack_round(at);
	return 1;
}

void s1pack_place(unsigned int cluster, unsigned int offset, unsigned int bytes)
{
	s1pack_placed = cluster + 1;
	s1pack_placed_offset = offset;
	s1pack_placed_bytes = bytes;
}

int s1pack_fd(void)
{
	return (int)s1pack_file;
}

/* "s1form": the handle let go, the header and tables kept (this map's, which
only this file writes); s1pack_reopen takes it again without a read or a line */
void s1pack_release(void)
{
	if (s1pack_file >= 0 && !s1pack_writing)
	{
		sceIoClose(s1pack_file);
		s1pack_file = -1;
	}
}

int s1pack_reopen(void)
{
	if (s1pack_file >= 0)
		return 1;
	if (!s1pack_kept_path[0])
		return 0;
	s1pack_file = sceIoOpen(s1pack_kept_path, PSP_O_RDWR, 0);
	return s1pack_file >= 0;
}

int s1pack_open(const char *pgeo_path, unsigned int map_crc)
{
	char path[128];
	const char *why = NULL;
	SceOff end;
	int k, kept = 0;

	s1pack_close();
	s1pack_kept_path[0] = 0;
	if (!psp_keep("s1pack"))
		return 0;
	s1pack_path(pgeo_path, path, sizeof(path));
	snprintf(s1pack_kept_path, sizeof(s1pack_kept_path), "%s", path);
	s1pack_crc = map_crc;
	s1pack_file = sceIoOpen(path, PSP_O_RDWR, 0);
	if (s1pack_file < 0)
		why = "no pack";
	else if (sceIoRead(s1pack_file, &s1pack_head, sizeof(s1pack_head)) != (int)sizeof(s1pack_head))
		why = "short header";
	else if (s1pack_head.magic != S1PACK_MAGIC)
		why = "magic";
	else if (s1pack_head.version != s1pack_version())
		why = "version";
	else if (s1pack_head.map_crc != map_crc)
		why = "map crc";
	if (why && psp_keep("s1packonly"))
	{
		/* s1p-device: only a pack made elsewhere is taken, never rebuilt */
		if (s1pack_file >= 0)
			sceIoClose(s1pack_file);
		s1pack_file = -1;
		s1pack_kept_path[0] = 0;
		platform_log("s1pack: only: %s (%s)", why, path);
		return 0;
	}
	if (why)
	{
		if (s1pack_file >= 0)
			sceIoClose(s1pack_file);
		s1pack_file = sceIoOpen(path, PSP_O_RDWR | PSP_O_CREAT | PSP_O_TRUNC, 0777);
		memset(&s1pack_head, 0, sizeof(s1pack_head));
		s1pack_head.magic = S1PACK_MAGIC;
		s1pack_head.version = s1pack_version();
		s1pack_head.map_crc = map_crc;
		if (s1pack_file >= 0 &&
			sceIoWrite(s1pack_file, &s1pack_head, sizeof(s1pack_head)) != (int)sizeof(s1pack_head))
		{
			sceIoClose(s1pack_file);
			s1pack_file = -1;
		}
		if (s1pack_file < 0)
		{
			platform_log("s1pack: %s can't be made (%s)", path, why);
			s1pack_kept_path[0] = 0;
			return 0;
		}
		platform_log("s1pack: rebuilt: %s (%s, version %d, crc %08x)", why, path, (int)s1pack_version(), map_crc);
		s1pack_end_at = sizeof(s1pack_head);
		return 1;
	}
	end = sceIoLseek(s1pack_file, 0, PSP_SEEK_END);
	s1pack_end_at = s1pack_round((unsigned int)end);
	for (k = 0; k < S1PACK_BSPS; k++)
		kept += s1pack_has((unsigned int)k);
	platform_log("s1pack: open %s: %d bsps kept, %u KB", path, kept, s1pack_end_at / 1024);
	return 1;
}

int s1pack_has(unsigned int bsp)
{
	const struct s1pack_slot *slot;

	if (s1pack_file < 0 || bsp >= S1PACK_BSPS)
		return 0;
	slot = &s1pack_head.slot[bsp];
	return slot->version == s1pack_version() &&slot->map_crc == s1pack_crc && slot->bsp == bsp && slot->bytes &&
		slot->clusters;
}

unsigned int s1pack_spans(unsigned int bsp)
{
	return s1pack_has(bsp) ? s1pack_head.slot[bsp].clusters : 0;
}

int s1pack_read(unsigned int offset, unsigned int bytes, void *dest)
{
	return s1pack_file >= 0 && !s1pack_writing && sceIoLseek32(s1pack_file, (int)offset, PSP_SEEK_SET) >= 0 &&
		sceIoRead(s1pack_file, dest, bytes) == (int)bytes;
}

int s1pack_begin(unsigned int bsp, unsigned int cluster_count, unsigned int const *bytes)
{
	unsigned int c, at, table_bytes = cluster_count * 2 * sizeof(unsigned int);

	/* ("s1packonly": nothing is ever written) */
	if (psp_keep("s1packonly") || s1pack_file < 0 || s1pack_writing || bsp >= S1PACK_BSPS || !cluster_count)
		return 0;
	s1pack_new_table = malloc(table_bytes);
	if (!s1pack_new_table)
	{
		platform_log("s1pack: bsp %u: no room for a table of %u clusters", bsp, cluster_count);
		return 0;
	}
	s1pack_section = s1pack_end_at;
	at = s1pack_round(s1pack_section + table_bytes);
	for (c = 0; c < cluster_count; c++)
	{
		if (s1pack_placed == c + 1)
		{
			s1pack_new_table[2 * c] = s1pack_placed_offset;
			s1pack_new_table[2 * c + 1] = s1pack_placed_bytes;
			continue;
		}
		s1pack_new_table[2 * c] = at;
		s1pack_new_table[2 * c + 1] = bytes[c];
		at = s1pack_round(at + bytes[c]);
	}
	s1pack_writing = 1;
	s1pack_bsp = bsp;
	s1pack_clusters = cluster_count;
	s1pack_next = 0;
	s1pack_sum = s1pack_sum_bytes = 0;
	s1pack_started = sceKernelGetSystemTimeLow();
	s1pack_failed = sceIoLseek32(s1pack_file, (int)s1pack_section, PSP_SEEK_SET) < 0 ||
		sceIoWrite(s1pack_file, s1pack_new_table, table_bytes) != (int)table_bytes ||
		!s1pack_pad(s1pack_section + table_bytes);
	s1pack_at = s1pack_round(s1pack_section + table_bytes);
	return !s1pack_failed;
}

int s1pack_put(unsigned int cluster, const void *span)
{
	unsigned int bytes;

	if (!s1pack_writing || s1pack_failed || cluster != s1pack_next)
	{
		s1pack_failed = 1;
		return 0;
	}
	if (s1pack_placed == cluster + 1)
	{
		/* (written ahead) */
		s1pack_sum = s1pack_crc_join(s1pack_sum, s1pack_ahead_sum, s1pack_ahead_bytes);
		s1pack_sum_bytes += s1pack_ahead_bytes;
		s1pack_next++;
		return 1;
	}
	bytes = s1pack_new_table[2 * cluster + 1];
	s1pack_sum = s1pack_crc32(s1pack_sum, span, bytes);
	s1pack_sum_bytes += bytes;
	if ((bytes && sceIoWrite(s1pack_file, span, bytes) != (int)bytes) || !s1pack_pad(s1pack_at + bytes))
		s1pack_failed = 1;
	s1pack_at = s1pack_round(s1pack_at + bytes);
	s1pack_next++;
	return !s1pack_failed;
}

int s1pack_end(void)
{
	struct s1pack_slot *slot;
	unsigned int ms;

	/* (a begin that failed before writing still ends here) */
	s1pack_placed = 0;
	if (!s1pack_writing)
		return 0;
	s1pack_writing = 0;
	slot = &s1pack_head.slot[s1pack_bsp];
	if (!s1pack_failed && s1pack_next == s1pack_clusters)
	{
		/* the spans are down: now the slot, after them */
		slot->version = s1pack_version();
		slot->map_crc = s1pack_crc;
		slot->bsp = s1pack_bsp;
		slot->offset = s1pack_section;
		slot->bytes = s1pack_at - s1pack_section;
		slot->clusters = s1pack_clusters;
		s1pack_failed = sceIoLseek32(s1pack_file, (int)((const unsigned char *)slot - (const unsigned char *)&s1pack_head),
			PSP_SEEK_SET) < 0 || sceIoWrite(s1pack_file, slot, sizeof(*slot)) != (int)sizeof(*slot);
	}
	else
		s1pack_failed = 1;
	ms = (sceKernelGetSystemTimeLow() - s1pack_started) / 1000;
	if (s1pack_failed)
	{
		/* (whatever the slot held in memory is dropped: the file's copy is the old one) */
		memset(slot, 0, sizeof(*slot));
		free(s1pack_new_table);
		s1pack_new_table = NULL;
		platform_log("s1pack: bsp %u not written (%u of %u spans, in ms %u)", s1pack_bsp, s1pack_next, s1pack_clusters, ms);
		return 0;
	}
	if (s1pack_table[s1pack_bsp])
		free(s1pack_table[s1pack_bsp]);
	s1pack_table[s1pack_bsp] = s1pack_new_table;
	s1pack_new_table = NULL;
	s1pack_end_at = s1pack_at;
	platform_log("s1pack: bsp %u written %u spans KB %u in ms %u", s1pack_bsp, s1pack_clusters, slot->bytes / 1024, ms);
	platform_log("s1pack: bsp %u sum slots %u bytes %u crc %08x", s1pack_bsp, s1pack_clusters, s1pack_sum_bytes,
		s1pack_sum);
	return 1;
}

int s1pack_write_bsp(unsigned int bsp, unsigned int cluster_count, void const *const *spans, unsigned int const *bytes)
{
	unsigned int c;

	if (!s1pack_begin(bsp, cluster_count, bytes))
	{
		s1pack_end();
		return 0;
	}
	for (c = 0; c < cluster_count; c++)
		if (!s1pack_put(c, spans[c]))
			break;
	return s1pack_end();
}

int s1pack_span(unsigned int bsp, unsigned int cluster, unsigned int *offset, unsigned int *bytes)
{
	const struct s1pack_slot *slot;

	if (!s1pack_has(bsp))
		return 0;
	slot = &s1pack_head.slot[bsp];
	if (cluster >= slot->clusters)
		return 0;
	if (!s1pack_table[bsp])
	{
		unsigned int table_bytes = slot->clusters * 2 * sizeof(unsigned int);
		unsigned int *table = malloc(table_bytes);

		if (!table)
			return 0;
		if (sceIoLseek32(s1pack_file, (int)slot->offset, PSP_SEEK_SET) < 0 ||
			sceIoRead(s1pack_file, table, table_bytes) != (int)table_bytes)
		{
			free(table);
			platform_log("s1pack: bsp %u's table couldn't be read", bsp);
			return 0;
		}
		s1pack_table[bsp] = table;
	}
	*offset = s1pack_table[bsp][2 * cluster];
	*bytes = s1pack_table[bsp][2 * cluster + 1];
	return 1;
}
