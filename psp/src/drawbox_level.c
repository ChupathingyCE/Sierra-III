/* The draw box's level unit (PSP_DRAWBOX=1; psp_build.py builds it only then).
 * Empty until D1: the level's lists baked at map load and the accessors
 * (drawbox_level_get_*) the staying readers of the level copies use.
 * drawbox_poison.h comes after every other include. */

#include "drawbox_poison.h"
