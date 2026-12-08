/*
PSP_MEMORY.C

Xbox contiguous memory (XPhysicalAlloc) for the PSP; replaces
port/linux/src/xbox_memory.c.

The game asks for its game state and tag cache at fixed addresses
(physical_memory_map.c). On the PSP those are blocks of user RAM taken at
exactly that address from the kernel (PSP_SMEM_Addr), the same way
halo_loadtest reserved the tag window. Everything else comes from the C
heap, except (build 107) what fits in user RAM's free space outside it
(outside_alloc). There is no memory protection on the PSP; the protection the game
asks for is remembered per 4 KB page so XQueryMemoryProtect answers as the
Xbox would.
*/

#include "platform.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <pspsysmem.h>

/* newlib's; the port's own <malloc.h> stands in front of it */
void *memalign(size_t alignment, size_t size);
void free(void *pointer);

#define USER_RAM_BASE 0x08800000UL
#ifdef PSP_RECON_64MB
#define USER_RAM_END 0x0C000000UL /* build 44: 64 MB recon variant (psp_build.py) */
#else
#define USER_RAM_END 0x0A000000UL
#endif
#define PAGE_SIZE_BYTES 0x1000UL
#define USER_PAGE_COUNT ((USER_RAM_END - USER_RAM_BASE) / PAGE_SIZE_BYTES)
#define MAXIMUM_PLACED_BLOCKS 16

/* build 68: a byte a page (the PAGE_ values are under 0x100): 6 KB, not 24 */
static unsigned char page_protection[USER_PAGE_COUNT];
static struct
{
	unsigned long address;
	SceUID block;
	unsigned long size; /* upb3-d5: what was asked, for memstamp */
} placed_blocks[MAXIMUM_PLACED_BLOCKS];
static pthread_mutex_t memory_lock = PTHREAD_MUTEX_INITIALIZER;

static BOOL in_user_ram(unsigned long address)
{
	return address >= USER_RAM_BASE && address < USER_RAM_END;
}

/* up-b3 round 5 (upb3-d5), debug words, log only (guardw also moves the
placed blocks' kernel blocks by GUARD_BYTES each side):
"memstamp" (H2): every contiguous block's start and end as it is given out,
flagged where it runs past user RAM, into the program image or into another
placed block; at the first tag load, the tag window first (the 63d04074
window: 0x09600000 + PSP_TAG_CACHE_SIZE, which the game clears whole) against
the placed block the game asked for there, then the heap and every placed
block.
"guardw" (H6): each placed block (the game state, the tag window) is taken
with GUARD_BYTES more below and above, filled with a known word; the
heartbeat checks every guard (psp_memguard_check) and names the first one
broken, so the first broken one names the region written past.
up-b3 round 6 (upb3-e6; upb3-d5: a writer ran up from the 96 KB vertex
buffer at 0x092e7f00, D3DDevice_CreateVertexBuffer):
"vbstamp" (H7): each vertex buffer made (length, usage, FVF, storage, the
game's caller) and its first two locks; any lock reaching past the storage's
length, LOCK PAST END, with both callers (psp_fixups.py's d3d8_resources.c).
"vbguard" (H8): each vertex buffer's storage is taken GUARD_BYTES longer and
the guard after it checked with guardw's (each heartbeat and tick, and at
each free); a broken one names the buffer and who made it */
extern int psp_keep(const char *word);
extern int psp_keep_loaded(void);
extern char _end[];
extern char *__malloc_sbrk_base;
extern int sce_newlib_heap_kb_size;
#define GUARD_BYTES 0x100UL
#define GUARD_WORD(address) (0x6A7D0000UL ^ ((unsigned long)(address) >> 2 & 0xFFFFUL))
static int memstamp_word = -1, guardw_word = -1, vbstamp_word = -1, vbguard_word = -1;
/* up-heap5 (lead 2026-12-08 13:0x, heap cut (3)): vbstamp and vbguard, their
table and their guard slots (26,752 B .bss) only in a PSP_VBWATCH=1 build */
#ifdef PSP_VBWATCH
#define VB_GUARDS 512
#else
#define VB_GUARDS 0
#endif
/* up-heap10 (up-b3-rounds.md:109): guardw's placed-block guard slots and
their code only in a PSP_GUARDW=1 build; the guard table and its check stay
while either watch is built (vbguard shares them) */
#ifdef PSP_GUARDW
#define PLACED_GUARDS (2 * MAXIMUM_PLACED_BLOCKS)
#else
#define PLACED_GUARDS 0
#endif
#if defined(PSP_GUARDW) || defined(PSP_VBWATCH)
#define PSP_MEMGUARDS 1
static struct
{
	unsigned long address, block_start, block_end; /* the block between the guards */
	int broken; /* 1 broken (said), 2 its block freed (the slot free again) */
	void *creator; /* vbguard: the vertex buffer's maker */
} guards[PLACED_GUARDS + VB_GUARDS];
static int guard_count = 0;
#endif

static int keep_word(int *word, const char *name)
{
	if (*word < 0 && psp_keep_loaded())
		*word = psp_keep(name) != 0;
	return *word > 0;
}

int psp_memstamp_on(void)
{
	return keep_word(&memstamp_word, "memstamp");
}

int psp_guardw_on(void)
{
#ifdef PSP_GUARDW
	return keep_word(&guardw_word, "guardw");
#else
	/* off: a keep word asking for it says so once, and nothing more */
	void platform_log(const char *format, ...);

	if (guardw_word < 0 && psp_keep_loaded())
	{
		guardw_word = 0;
		if (psp_keep("guardw"))
			platform_log("guardw: not built");
	}
	return 0;
#endif
}

#ifndef PSP_VBWATCH
/* off: a keep word asking for one says so once, and nothing more */
static int vbwatch_off(int *word, const char *name)
{
	void platform_log(const char *format, ...);

	if (*word < 0 && psp_keep_loaded())
	{
		*word = 0;
		if (psp_keep(name))
			platform_log("%s: needs PSP_VBWATCH=1 in the build; off", name);
	}
	return 0;
}
#endif

int psp_vbstamp_on(void)
{
#ifdef PSP_VBWATCH
	return keep_word(&vbstamp_word, "vbstamp");
#else
	return vbwatch_off(&vbstamp_word, "vbstamp");
#endif
}

int psp_vbguard_on(void)
{
#ifdef PSP_VBWATCH
	return keep_word(&vbguard_word, "vbguard");
#else
	return vbwatch_off(&vbguard_word, "vbguard");
#endif
}

#ifdef PSP_VBWATCH
/* vbstamp's table: each vertex buffer's storage (virtual), length, maker */
#define VB_TABLE 1024
static struct
{
	unsigned long storage, length, locks;
	void *creator;
} vb_table[VB_TABLE];
static int vb_count = 0, vb_made = 0;
/* vbguard: the next contiguous block this thread takes is a vertex buffer's */
static int vb_pending = 0;
static pthread_t vb_pending_thread;
static void *vb_pending_creator = NULL;

/* (D3DDevice_CreateVertexBuffer, before it takes its storage) */
void psp_vb_making(void *creator)
{
	if (!psp_vbguard_on())
		return;
	pthread_mutex_lock(&memory_lock);
	vb_pending = 1;
	vb_pending_thread = pthread_self();
	vb_pending_creator = creator;
	pthread_mutex_unlock(&memory_lock);
}

/* (D3DDevice_CreateVertexBuffer, once made) */
void psp_vb_made(unsigned long storage, unsigned long length, unsigned long usage, unsigned long fvf, void *creator)
{
	void platform_log(const char *format, ...);
	static int said_full;
	int k, slot = -1;

	if (!psp_vbstamp_on())
		return;
	pthread_mutex_lock(&memory_lock);
	for (k = 0; k < vb_count && slot < 0; k++)
		if (!vb_table[k].storage)
			slot = k;
	if (slot < 0 && vb_count < VB_TABLE)
		slot = vb_count++;
	if (slot >= 0)
	{
		vb_table[slot].storage = storage;
		vb_table[slot].length = length;
		vb_table[slot].locks = 0;
		vb_table[slot].creator = creator;
	}
	vb_made++;
	pthread_mutex_unlock(&memory_lock);
	platform_log("vbstamp: made %lu B usage 0x%lx fvf 0x%lx at 0x%08lx-0x%08lx for %p (%d made)%s", length, usage, fvf,
		storage, storage + length, creator, vb_made, slot < 0 && !said_full++ ? "; the table is full, not followed" : "");
}

/* (D3DVertexBuffer_Lock, once *data is set; size 0 is the whole buffer) */
void psp_vb_locked(unsigned long storage, unsigned long offset, unsigned long size, unsigned long flags, void *caller)
{
	void platform_log(const char *format, ...);
	extern long psp_game_time_peek(void);
	static int said_unknown, said_past;
	int k;

	if (!psp_vbstamp_on())
		return;
	for (k = 0; k < vb_count; k++)
	{
		unsigned long lock;
		int past;

		if (vb_table[k].storage != storage)
			continue;
		lock = ++vb_table[k].locks;
		past = offset > vb_table[k].length || (size && offset + size > vb_table[k].length);
		if (lock <= 2 || (past && said_past < 64))
		{
			said_past += past;
			platform_log("vbstamp: lock%s 0x%08lx +%lu, %lu B (flags 0x%lx) of %lu B made by %p, by %p, lock %lu, game time %ld",
				past ? " PAST END" : "", storage, offset, size, flags, vb_table[k].length, vb_table[k].creator, caller,
				lock, psp_game_time_peek());
		}
		return;
	}
	if (said_unknown++ < 8)
		platform_log("vbstamp: lock of storage 0x%08lx not in the table +%lu, %lu B, by %p", storage, offset, size, caller);
}
#else
/* off: psp_fixups.py's d3d8_resources.c still calls these */
void psp_vb_making(void *creator)
{
	(void)creator;
	psp_vbguard_on();
}

void psp_vb_made(unsigned long storage, unsigned long length, unsigned long usage, unsigned long fvf, void *creator)
{
	(void)storage, (void)length, (void)usage, (void)fvf, (void)creator;
	psp_vbstamp_on();
}

void psp_vb_locked(unsigned long storage, unsigned long offset, unsigned long size, unsigned long flags, void *caller)
{
	(void)storage, (void)offset, (void)size, (void)flags, (void)caller;
}
#endif

#ifdef PSP_VBWATCH
/* (platform_contiguous_free, under memory_lock) */
static void vb_forget(unsigned long address)
{
	void psp_memguard_check(const char *where);
	int k;

	for (k = 0; k < vb_count; k++)
		if (vb_table[k].storage == address)
			vb_table[k].storage = 0;
	for (k = 0; k < guard_count; k++)
		if (guards[k].creator && guards[k].block_start == address && guards[k].broken != 2)
		{
			psp_memguard_check("free");
			guards[k].broken = 2;
		}
}
#endif

/* what [start, end) runs into, for a memstamp line; skip: a placed block's
own index, or -1 */
static const char *memstamp_flags(unsigned long start, unsigned long end, long skip, char *text, int size)
{
	long index;
	int length = 0;

	text[0] = 0;
	if (in_user_ram(start) && end > USER_RAM_END)
		length += snprintf(text + length, size - length, " PAST USER RAM");
	if (start < (unsigned long)_end && end > USER_RAM_BASE)
		length += snprintf(text + length, size - length, " INTO THE IMAGE (ends 0x%08lx)", (unsigned long)_end);
	for (index = 0; index < MAXIMUM_PLACED_BLOCKS && length < size - 40; index++)
	{
		unsigned long other = placed_blocks[index].address;

		if (index != skip && other && placed_blocks[index].size && start < other + placed_blocks[index].size &&
			other < end)
			length += snprintf(text + length, size - length, " OVERLAPS placed 0x%08lx-0x%08lx", other,
				other + placed_blocks[index].size);
	}
	return text;
}

static void memstamp_block(const char *kind, unsigned long address, unsigned long size, long skip, void *caller)
{
	void platform_log(const char *format, ...);
	char flags[160];

	platform_log("memstamp: %s %lu KB at 0x%08lx-0x%08lx for %p%s", kind, size / 1024, address, address + size, caller,
		memstamp_flags(address, address + size, skip, flags, sizeof(flags)));
}

/* the tag window first, then the image, the heap and each placed block
(psp_geo.c at each tag load, with the window psp_fixups.py's cache_files.c
passes: tag_cache_base_address + PSP_TAG_CACHE_SIZE) */
void psp_memstamp_map(unsigned long tag_data_end, unsigned long window_end)
{
	void platform_log(const char *format, ...);
	char flags[160];
	long index, window = -1;
	unsigned long heap_end;

	if (!psp_memstamp_on())
		return;
	for (index = 0; index < MAXIMUM_PLACED_BLOCKS; index++)
		if (placed_blocks[index].address == 0x09600000UL)
			window = index;
	platform_log("memstamp: tag window 0x09600000-0x%08lx (%lu KB), tag data to 0x%08lx; the game's block there: %s 0x%08lx-0x%08lx (%lu KB)%s%s",
		window_end, (window_end - 0x09600000UL) / 1024, tag_data_end, window >= 0 ? "taken" : "NONE",
		window >= 0 ? placed_blocks[window].address : 0ul,
		window >= 0 ? placed_blocks[window].address + placed_blocks[window].size : 0ul,
		window >= 0 ? placed_blocks[window].size / 1024 : 0ul,
		window >= 0 && placed_blocks[window].address + placed_blocks[window].size < window_end ?
			" SHORTER THAN THE WINDOW" : "",
		memstamp_flags(0x09600000UL, window_end, window, flags, sizeof(flags)));
	heap_end = __malloc_sbrk_base == (char *)-1 ? 0 :
		(unsigned long)__malloc_sbrk_base + (unsigned long)sce_newlib_heap_kb_size * 1024;
	platform_log("memstamp: image 0x%08lx-0x%08lx; heap 0x%08lx-0x%08lx (%d KB), taken to 0x%08lx%s; free %d KB, largest %d KB",
		USER_RAM_BASE, (unsigned long)_end, (unsigned long)__malloc_sbrk_base, heap_end, sce_newlib_heap_kb_size,
		(unsigned long)sbrk(0), memstamp_flags((unsigned long)__malloc_sbrk_base, heap_end, -1, flags, sizeof(flags)),
		sceKernelTotalFreeMemSize() / 1024, sceKernelMaxFreeMemSize() / 1024);
	for (index = 0; index < MAXIMUM_PLACED_BLOCKS; index++)
		if (placed_blocks[index].address)
			memstamp_block("placed now", placed_blocks[index].address, placed_blocks[index].size, index, NULL);
}

/* guardw: the first guard broken, once each; where: who checks */
#ifndef PSP_MEMGUARDS
/* off: psp_platform.c's tick and heartbeat still call it */
void psp_memguard_check(const char *where)
{
	(void)where;
}
#else
void psp_memguard_check(const char *where)
{
	void platform_log(const char *format, ...);
	extern long psp_game_time_peek(void);
	int k;

	for (k = 0; k < guard_count; k++)
	{
		const unsigned long *word = (const unsigned long *)guards[k].address;
		unsigned long w;

		if (guards[k].broken)
			continue;
		for (w = 0; w < GUARD_BYTES / 4; w++)
			if (word[w] != GUARD_WORD(&word[w]))
				break;
		if (w == GUARD_BYTES / 4)
			continue;
		guards[k].broken = 1;
		platform_log("guardw: BROKEN %s the %s 0x%08lx-0x%08lx (made by %p): first at 0x%08lx (%08lx, wanted %08lx), at %s, game time %ld; there: %08lx %08lx %08lx %08lx %08lx %08lx %08lx %08lx",
			guards[k].address < guards[k].block_start ? "below" : "above",
			guards[k].creator ? "vertex buffer" : "block", guards[k].block_start, guards[k].block_end, guards[k].creator,
			(unsigned long)&word[w], word[w], GUARD_WORD(&word[w]), where, psp_game_time_peek(),
			word[w & ~7ul], word[(w & ~7ul) + 1], word[(w & ~7ul) + 2], word[(w & ~7ul) + 3],
			word[(w & ~7ul) + 4], word[(w & ~7ul) + 5], word[(w & ~7ul) + 6], word[(w & ~7ul) + 7]);
	}
}

static void guard_fill(unsigned long address, unsigned long block_start, unsigned long block_end, void *creator)
{
	void platform_log(const char *format, ...);
	static int said_full;
	unsigned long *word = (unsigned long *)address, w;
	int k, slot = -1;

	/* vbguard: a freed vertex buffer's slot is taken again */
	for (k = 0; k < guard_count && slot < 0; k++)
		if (guards[k].broken == 2)
			slot = k;
	if (slot < 0)
	{
		if (guard_count >= (int)(sizeof(guards) / sizeof(guards[0])))
		{
			if (!said_full++)
				platform_log("guardw: the guard table is full (%d): 0x%08lx-0x%08lx and later blocks unguarded", guard_count,
					block_start, block_end);
			return;
		}
		slot = guard_count;
	}
	for (w = 0; w < GUARD_BYTES / 4; w++)
		word[w] = GUARD_WORD(&word[w]);
	guards[slot].address = address;
	guards[slot].block_start = block_start;
	guards[slot].block_end = block_end;
	guards[slot].creator = creator;
	guards[slot].broken = 0;
	if (slot == guard_count)
		guard_count++;
}
#endif

static void set_protection(unsigned long address, unsigned long size, DWORD protect)
{
	unsigned long page, last;

	/* build 89: size 0 at the start of user RAM made "last" wrap to the top
	of the table and the loop wrote a megabyte past it (review) */
	if (!in_user_ram(address) || !size)
		return;
	if (address + size > USER_RAM_END)
		size = USER_RAM_END - address;
	last = (address + size - 1 - USER_RAM_BASE) / PAGE_SIZE_BYTES;
	for (page = (address - USER_RAM_BASE) / PAGE_SIZE_BYTES; page <= last; page++)
		page_protection[page] = (unsigned char)protect;
}

/* build 107: a contiguous request that fits in user RAM's free space
outside the heap goes there, as long as OUTSIDE_RESERVE stays free for what
is made later (threads' stacks, the blackbox: b104 took 32 KB more after the
load). That space, about 550 KB in two pieces near the top of user RAM, sat
idle: the display list's 384 KB fits in neither piece (b106 on the PSP: 543 KB
free, the largest piece 276 KB), so it comes from the heap. The rasterizer's
start-up buffers (64 to 128 KB each) fit, and each one there is heap given
back. Only once the two placed blocks (game state, tag window) are taken: a
block taken earlier can land where the tag window must go (build 105's
display list) */
#define OUTSIDE_RESERVE (160 * 1024)
#define OUTSIDE_LEAST (16 * 1024)
static unsigned long outside_bytes = 0;

static void *outside_alloc(unsigned long size, unsigned long alignment)
{
	void platform_log(const char *format, ...);
	long index, placed = 0, empty = -1;
	unsigned long slack = alignment > 64 ? alignment : 64, address;
	SceUID block;

	for (index = 0; index < MAXIMUM_PLACED_BLOCKS; index++)
	{
		if (placed_blocks[index].address)
			placed++;
		else if (empty < 0)
			empty = index;
	}
	if (placed < 2 || empty < 0 || size < OUTSIDE_LEAST ||
		(unsigned long)sceKernelMaxFreeMemSize() < size + slack ||
		(unsigned long)sceKernelTotalFreeMemSize() < size + slack + OUTSIDE_RESERVE)
		return NULL;
	block = sceKernelAllocPartitionMemory(2, "halo outside the heap", PSP_SMEM_High, size + slack, NULL);
	if (block < 0)
		return NULL;
	address = ((unsigned long)sceKernelGetBlockHeadAddr(block) + slack - 1) & ~(slack - 1);
	placed_blocks[empty].address = address;
	placed_blocks[empty].block = block;
	placed_blocks[empty].size = size;
	outside_bytes += size;
	platform_log("heap: contiguous %lu KB outside the heap instead, at 0x%08lx (%lu KB there so far; %d KB still free there)",
		size / 1024, address, outside_bytes / 1024, sceKernelTotalFreeMemSize() / 1024);
	return (void *)address;
}

/* nothing is protected on the PSP, so nothing needs the Linux layer's
special handling of "contiguous" memory (reads bounced through a staging
buffer, write tracking) */
BOOL platform_is_contiguous(const void *address)
{
	(void)address;
	return FALSE;
}

void *platform_contiguous_alloc(unsigned long size, unsigned long alignment,
	unsigned long physical_address, DWORD protect)
{
	void *result = NULL;
	long index;
#ifdef PSP_MULTIPLAYER
	long placed = 0;
	int placed_now;
#endif

	if (size >= 0x10000)
	{
		void platform_log(const char *format, ...);

		platform_log("heap: contiguous %lu KB for %p, %p", size / 1024, __builtin_return_address(0),
			__builtin_return_address(1));
	}
	protect &= ~(PAGE_WRITECOMBINE | PAGE_NOCACHE);
	if (!protect)
		protect = PAGE_READWRITE;
	size = (size + PAGE_SIZE_BYTES - 1) & ~(PAGE_SIZE_BYTES - 1);
	if (!size)
		size = PAGE_SIZE_BYTES;

	pthread_mutex_lock(&memory_lock);
	if (in_user_ram(physical_address))
	{
		for (index = 0; index < MAXIMUM_PLACED_BLOCKS && placed_blocks[index].address; index++)
			;
		if (index < MAXIMUM_PLACED_BLOCKS)
		{
			SceUID block = -1;
			int guarded = 0;

#ifdef PSP_GUARDW
			/* guardw (upb3-d5): the block with GUARD_BYTES each side, or
			as before where that room isn't free */
			if (psp_guardw_on())
			{
				block = sceKernelAllocPartitionMemory(2, "halo placed guarded", PSP_SMEM_Addr, size + 2 * GUARD_BYTES,
					(void *)(physical_address - GUARD_BYTES));
				if (block >= 0 && (unsigned long)sceKernelGetBlockHeadAddr(block) == physical_address - GUARD_BYTES)
					guarded = 1;
				else
				{
					platform_log("guardw: no room for guards round 0x%08lx-0x%08lx (0x%08x): unguarded", physical_address,
						physical_address + size, (unsigned)block);
					if (block >= 0)
						sceKernelFreePartitionMemory(block);
					block = -1;
				}
			}
#endif
			if (!guarded)
				block = sceKernelAllocPartitionMemory(2, "halo placed", PSP_SMEM_Addr, size, (void *)physical_address);
			if (block >= 0 && (guarded || (unsigned long)sceKernelGetBlockHeadAddr(block) == physical_address))
			{
				placed_blocks[index].address = physical_address;
				placed_blocks[index].block = block;
				placed_blocks[index].size = size;
				result = (void *)physical_address;
#ifdef PSP_GUARDW
				if (guarded)
				{
					guard_fill(physical_address - GUARD_BYTES, physical_address, physical_address + size, NULL);
					guard_fill(physical_address + size, physical_address, physical_address + size, NULL);
					platform_log("guardw: guards round 0x%08lx-0x%08lx, %lu bytes each side", physical_address,
						physical_address + size, GUARD_BYTES);
				}
#endif
			}
			else
			{
				platform_log("XPhysicalAlloc: can't take %lu KB at 0x%08lx (0x%08x); free: %d KB, largest %d KB",
					size / 1024, physical_address, (unsigned)block,
					sceKernelTotalFreeMemSize() / 1024, sceKernelMaxFreeMemSize() / 1024);
				if (block >= 0)
					sceKernelFreePartitionMemory(block);
			}
		}
	}
	else
	{
		/* vbguard (upb3-e6): a vertex buffer's storage, GUARD_BYTES longer
		for the guard after it */
		unsigned long extra = 0;
#ifdef PSP_VBWATCH
		void *creator = NULL;

		if (vb_pending && pthread_equal(vb_pending_thread, pthread_self()))
		{
			extra = GUARD_BYTES;
			creator = vb_pending_creator;
			vb_pending = 0;
		}
#endif
		result = outside_alloc(size + extra, alignment);
		if (!result)
			result = memalign(alignment > 64 ? alignment : 64, size + extra);
		if (!result)
			platform_log("XPhysicalAlloc: no %lu KB on the heap", size / 1024);
#ifdef PSP_VBWATCH
		else if (extra)
		{
			static int vbguard_said;

			guard_fill((unsigned long)result + size, (unsigned long)result, (unsigned long)result + size, creator);
			/* the expect line: the first 4 guarded vertex buffers */
			if (vbguard_said < 4)
			{
				vbguard_said++;
				platform_log("vbguard: guarding 0x%08lx-0x%08lx, %lu B after it, made by %p", (unsigned long)result,
					(unsigned long)result + size, (unsigned long)GUARD_BYTES, creator);
			}
		}
#endif
	}
	if (result)
	{
		memset(result, 0, size);
		set_protection((unsigned long)result, size, protect);
		if (psp_memstamp_on())
		{
			long own = -1;

			for (index = 0; index < MAXIMUM_PLACED_BLOCKS; index++)
				if (placed_blocks[index].address == (unsigned long)result)
					own = index;
			memstamp_block(in_user_ram(physical_address) ? "placed" : own >= 0 ? "outside" : "heap",
				(unsigned long)result, size, own, __builtin_return_address(0));
		}
	}
#ifdef PSP_MULTIPLAYER
	placed_now = result && in_user_ram(physical_address);
	for (index = 0; index < MAXIMUM_PLACED_BLOCKS; index++)
		placed += placed_blocks[index].address != 0;
#endif
	pthread_mutex_unlock(&memory_lock);
#ifdef PSP_MULTIPLAYER
	/* the multiplayer build: once the game state and the tag window have
	their places, the network stack starts (psp_net.c). Its modules take
	user RAM outside the heap: first, they take it before the caches that
	also go there (outside_alloc), and can't land where those two blocks
	must go */
	if (placed_now && placed >= 2)
	{
		extern void psp_net_start(void);

		psp_net_start();
	}
#endif
	return result;
}

void platform_contiguous_free(void *address)
{
	long index;

	if (!address)
		return;
	/* the null renderer's render targets live in VRAM (psp_fixups.py) */
	if (((unsigned long)address & 0x1FFFFFFF) >= 0x04000000 && ((unsigned long)address & 0x1FFFFFFF) < 0x04200000)
		return;
	pthread_mutex_lock(&memory_lock);
#ifdef PSP_VBWATCH
	vb_forget((unsigned long)address);
#endif
	for (index = 0; index < MAXIMUM_PLACED_BLOCKS; index++)
	{
		if (placed_blocks[index].address == (unsigned long)address)
		{
			sceKernelFreePartitionMemory(placed_blocks[index].block);
			placed_blocks[index].address = 0;
			pthread_mutex_unlock(&memory_lock);
			return;
		}
	}
	free(address);
	pthread_mutex_unlock(&memory_lock);
}

/* ---------- XAPI */

LPVOID WINAPI XPhysicalAlloc(SIZE_T size, ULONG_PTR physical_address, ULONG_PTR alignment, DWORD protect)
{
	void *result = platform_contiguous_alloc(size, alignment, physical_address, protect);

	if (!result)
		SetLastError(ERROR_NOT_ENOUGH_MEMORY);
	return result;
}

VOID WINAPI XPhysicalFree(LPVOID address)
{
	platform_contiguous_free(address);
}

BOOL WINAPI VirtualProtect(LPVOID address, SIZE_T size, DWORD new_protect, PDWORD old_protect)
{
	unsigned long value = (unsigned long)address;

	if (old_protect)
		*old_protect = in_user_ram(value) && page_protection[(value - USER_RAM_BASE) / PAGE_SIZE_BYTES] ?
			page_protection[(value - USER_RAM_BASE) / PAGE_SIZE_BYTES] : PAGE_READWRITE;
	set_protection(value, size, new_protect & ~(PAGE_WRITECOMBINE | PAGE_NOCACHE));
	return TRUE;
}

VOID WINAPI XPhysicalProtect(LPVOID address, SIZE_T size, DWORD new_protect)
{
	VirtualProtect(address, size, new_protect, NULL);
}

DWORD WINAPI XQueryMemoryProtect(LPVOID address)
{
	unsigned long value = (unsigned long)address;
	DWORD protect = PAGE_READWRITE;

	if (in_user_ram(value) && page_protection[(value - USER_RAM_BASE) / PAGE_SIZE_BYTES])
		protect = page_protection[(value - USER_RAM_BASE) / PAGE_SIZE_BYTES];
	return protect;
}

/* ---------- memory_watch.c's interface: nothing to watch without page
protection, and the null renderer caches nothing */

void memory_watch_initialize(void) {}
void memory_watch_protect(unsigned long address, unsigned long size) { (void)address; (void)size; }
unsigned long memory_watch_generation(unsigned long address, unsigned long size) { (void)address; (void)size; return 0; }
unsigned long memory_watch_serial(void) { return 0; }
void memory_watch_prepare_write(void *address, unsigned long size) { (void)address; (void)size; }
void memory_watch_forget(void *address, unsigned long size) { (void)address; (void)size; }
