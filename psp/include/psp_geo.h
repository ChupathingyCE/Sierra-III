/* psp_geo.h - what psp_geo.c's S1 pack reader ("s1reader") offers the draw
box's step under "s1form" (bspform S1's PSP form, task s1f-src): an ask, a
slot's state, an idle test, and the pack's handle taken for a step's reads and
let go after them (lead 2026-12-10 03:5x: open, read a step, close) */
#ifndef PSP_GEO_H
#define PSP_GEO_H

#define S1READER_GROUND 0
#define S1READER_DELTA 1
#define S1READER_SLOTS 32

/* the game thread's ask: bytes from offset into dest (64-byte aligned), read
off the game thread; the request's slot, or -1 (the ring's head still
waiting, or no reader). pieces: NULL for a run from offset */
int s1reader_ask(unsigned int offset, unsigned int bytes, void *dest, int class, const unsigned int *pieces);
/* slot's request: 0 still reading, 1 read whole, -1 cut short (a failed read) */
int s1reader_slot_state(int slot);
/* 1 when the reader has nothing asked left to read (or isn't running) */
int s1reader_idle(void);
/* "s1form" on at this map's open (the pack open, the reader on its handle) */
int psp_s1form_on(void);
/* the pack's handle for a step's reads: 1 when open; a refused open is
counted and answers 0 (the step tries again next frame) */
int psp_s1form_open(void);
/* the handle let go, only if the reader is idle */
void psp_s1form_close(void);
/* waits for the reader to be idle (a bake's pack calls, a free of the pages
it reads into) */
void psp_s1form_wait_idle(void);
/* opens taken, refused, their us in all and the worst, since the map opened */
void psp_s1form_counts(unsigned int *opens, unsigned int *refused, unsigned int *us, unsigned int *worst_us);

#endif
