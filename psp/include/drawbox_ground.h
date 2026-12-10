/* s1-ground (the lab's briefs/d1_bspform.md 'Ground cell grain'): the ground
 * cells, keep word "s1ground", prints only. drawbox_ground.c; drawbox_level.c
 * calls these from its bake's pool loop, its frees and the light lookup.
 * s1-notup (keep word "s1notup", with s1ground): the not-up asks' callers and
 * n.z buckets, and the bake's vertices in the same buckets. */

#ifndef DRAWBOX_GROUND_H
#define DRAWBOX_GROUND_H

extern int ground_on; /* set by ground_begin while the bsp's cells are held */
extern unsigned int ground_caller; /* set by psp_ge_level_vertex_lighting */
extern int ground_notup_on; /* set by ground_notup_begin */

void ground_begin(int bsp_index, long materials);
void ground_add(long k, long i, float x, float y);
void ground_end(void);
int ground_ask(long k, int vertex_index, unsigned long frame);
void ground_free(void);
void ground_notup_begin(void);
void ground_bake_normal(long k, float nz, int lit);
void ground_notup(long k, int have, float nz);

#endif
