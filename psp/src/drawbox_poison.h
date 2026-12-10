/* The names the draw box replaces, poisoned so an old use fails to compile
 * (the draw box spec, section 6). For drawbox_level.c only, included after
 * its other includes. */

#ifndef DRAWBOX_POISON_H
#define DRAWBOX_POISON_H

/* D1 (d1-delete, drawbox_d1.list): the old level path's copies, their arena
 * and the copies' streams, psp_ge.c's statics; LEVEL reads none of them */
#pragma GCC poison level_streams LEVEL_STREAMS
#pragma GCC poison arena_state arena_let_go arena_from_heap arena_room_bytes arena_heap_live arena_largest
#pragma GCC poison arena_squeeze arena_compact_on arena_last_compact arena_seen_from_heap arena_compactions
#pragma GCC poison arena_moved_kb arena_migrated copy_reserve_refused rooms
#pragma GCC poison stream_room stream_room_building stream_room_log_frame stream_asked_count stream_asked_texture
#pragma GCC poison streams_wanted_count streams_wanted_total streams_wanted_dropped
#pragma GCC poison level_pretouches level_pretouch_missed
#pragma GCC poison carve_lost carve_dropping carve_generation carve_given carve_pieces carve_pieces_peak
#pragma GCC poison carve_peak carve_sleeps carve_allowed carve_pack_short carve_most carve_below carve_want
#pragma GCC poison carve_idle carve_steps carve_returns carve_floor carve_share carve_bottom_free
#pragma GCC poison carve_shared_frame carve_shares carve_retakes carve_share_compactions carve_largest

#endif
