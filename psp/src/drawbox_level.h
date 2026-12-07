/* The draw box's level unit, as psp_ge.c calls it (PSP_DRAWBOX=1 only). */

#ifndef DRAWBOX_LEVEL_H
#define DRAWBOX_LEVEL_H

/* the held origin moved to held_at (a point of the 8-unit grid; also called
 * once when it is first set): the level's material matrix table is relative
 * to it and is rewritten here */
void drawbox_level_origin_hop(const float held_at[3]);
/* calls of drawbox_level_origin_hop since the map began, for the 300-frame line */
unsigned long drawbox_level_hop_count(void);

#endif
