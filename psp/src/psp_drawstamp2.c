/* "drawstamp2" (keep word; the lab's briefs/draw_main.md task dm-e,
findings/case_dmd_2026-11-28.md section 2): the main CPU's drawing in the
objects' walk (A1-A8), the shadow pass (S1-S9) and the level's per-material
walk (C1-C7), timed. A log only.

The clock pairs are placed by psp_fixups.py (drawstamp2_cut), on
sceKernelGetSystemTimeLow as drawsplit's are, in whole microseconds. Times
are inclusive: a part's remainder is a subtraction. Each pair holds about one
clock read of its own, so each id's pairs are logged to take it off. A7 is in
every render_model call (lit, shadow and any other caller's); A5 counts the
lit pass's loop only (S2 holds the shadow pass's). A7L (dm-j) is A7 inside
A6's lit calls only, its pair nested in A7's; it ends the A line.

Every 300 frames, a frame's means, a line each of A, S and C:
  drawstamp2: A1 U us N calls; A2 U us N calls; ...
With the word off each hook is a flag's test, and the frame's end one more. */

#include <stdio.h>

int psp_keep(const char *name);
void platform_log(const char *format, ...);

#define WINDOW 300
#define IDS 25 /* psp_fixups.py's DS2_IDS: A1-A8, S1-S9, C1-C7, A7L */
#define A7L 24 /* A7 under a lit render_model only (dm-j): A6 sets psp_ds2_lit round its call */

int psp_ds2_on = 0, psp_ds2_lit = 0;
unsigned int psp_ds2_us[IDS], psp_ds2_n[IDS];

/* litwhy (dm-k): a lit render_model's ends, counted by psp_fixups.py's
DS2_LW edits: C calls; X the detail cutoff's if false; R the RSO reuse's
return; B at the model's begin (A7L's N); of B, F far, L rloop, P
render_model_parts; of B, Z with no rasterizer_model_draw (psp_lw_draws,
bumped at its entry under a lit call), split G no region with geometry at
the level, K geometry there; O any other end. C = X+R+B+O, Z = G+K */
#define LW 11
unsigned int psp_lw_n[LW], psp_lw_draws;

/* the ids from first, parts of one letter, on one line; the A line ends with A7L */
static void line(char letter, int first, int parts)
{
	char text[480];
	int used = 0, k;

	for (k = 0; k < parts && used < (int)sizeof(text); k++)
		used += snprintf(text + used, sizeof(text) - used, "%s%c%d %.1f us %.1f calls", k ? "; " : "", letter, k + 1,
			psp_ds2_us[first + k] / (double)WINDOW, psp_ds2_n[first + k] / (double)WINDOW);
	if (letter == 'A' && used < (int)sizeof(text))
		snprintf(text + used, sizeof(text) - used, "; A7L %.1f us %.1f calls",
			psp_ds2_us[A7L] / (double)WINDOW, psp_ds2_n[A7L] / (double)WINDOW);
	platform_log("drawstamp2: %s", text);
}

/* a frame has been drawn (psp_frame_account) */
void psp_drawstamp2_frame(void)
{
	static int word = -1;
	static unsigned int frames = 0;
	int k;

	if (word < 0)
	{
		word = psp_keep("drawstamp2");
		psp_ds2_on = word;
		if (word)
			platform_log("drawstamp2: on (the objects' walk, the shadow pass, the level's per-material walk; a line each of A, S, C every %d frames)",
				WINDOW);
		return;
	}
	if (!word || ++frames < WINDOW)
		return;
	line('A', 0, 8);
	line('S', 8, 9);
	line('C', 17, 7);
#define M(k) (psp_lw_n[k] / (double)WINDOW)
	platform_log("LIT: calls %.2f cut %.2f rso %.2f begun %.2f (far %.2f rl %.2f parts %.2f) nodraw %.2f (nogeo %.2f culled %.2f) other %.2f",
		M(0), M(1), M(2), M(3), M(4), M(5), M(6), M(7), M(8), M(9), M(10));
#undef M
	frames = 0;
	for (k = 0; k < IDS; k++)
		psp_ds2_us[k] = psp_ds2_n[k] = 0;
	for (k = 0; k < LW; k++)
		psp_lw_n[k] = 0;
}
