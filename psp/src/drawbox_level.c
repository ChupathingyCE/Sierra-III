/* The draw box's level unit (PSP_DRAWBOX=1; psp_build.py builds it only then).
 * Empty until D1: the level's lists baked at map load and the accessors
 * (drawbox_level_get_*) the staying readers of the level copies use.
 * drawbox_poison.h comes after every other include. */

#include "drawbox_level.h"
#include "drawbox_poison.h"

static unsigned long drawbox_level_hops;

void drawbox_level_origin_hop(const float held_at[3])
{
	/* TODO(d1-pass): rewrite the material matrix table (d1-bake's) relative
	 * to held_at once d1-pass draws the level from it; until then this only
	 * counts (task d1-origin) */
	(void)held_at;
	drawbox_level_hops++;
}

unsigned long drawbox_level_hop_count(void)
{
	return drawbox_level_hops;
}
