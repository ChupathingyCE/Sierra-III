/* s1-ground (the lab's briefs/d1_bspform.md 'Ground cell grain'): the ground
 * cells, keep word "s1ground", prints only. drawbox_ground.c; drawbox_level.c
 * calls these from its bake's pool loop, its frees and the light lookup. */

#ifndef DRAWBOX_GROUND_H
#define DRAWBOX_GROUND_H

extern int ground_on; /* set by ground_begin while the bsp's cells are held */

void ground_begin(int bsp_index, long materials);
void ground_add(long k, long i, float x, float y);
void ground_end(void);
void ground_ask(long k, int vertex_index, unsigned long frame);
void ground_free(void);

#endif
