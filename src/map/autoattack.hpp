#ifndef AUTOATTACK_HPP
#define AUTOATTACK_HPP

#include <unordered_map>
#include <vector>
#include <cmath>

#define AA_TICK_MS         500
#define AA_MOB_RANGE       15
#define AA_LOOT_RANGE      4
#define AA_HP_POTION_THR   70
#define AA_SP_POTION_THR   30
#define AA_BUFF_CHECK_MS   5000
#define AA_ITEM_ID         50000
#define AA_POTION_COOLDOWN 3000
#define AA_ROAM_RANGE      10
#define AA_ROAM_MIN        5
#define AA_ROAM_DELAY      500
#define AA_STUCK_TIMEOUT   3000

struct autoattack_state {
	bool  active;
	int   timer_id;
	int   buff_last_check;
	int64 hp_potion_last_use;
	int64 sp_potion_last_use;
	int64 roam_last_move;
	int64 last_move_tick;
	int16 origin_x;
	int16 origin_y;
	int16 last_x;
	int16 last_y;
	autoattack_state()
		: active(false), timer_id(-1), buff_last_check(0),
		  hp_potion_last_use(0), sp_potion_last_use(0),
		  roam_last_move(0), last_move_tick(0),
		  origin_x(0), origin_y(0), last_x(0), last_y(0) {}
};

void autoattack_init();
void autoattack_toggle(map_session_data* sd, bool enable);
bool autoattack_is_active(map_session_data* sd);
void autoattack_cleanup(map_session_data* sd);

#endif // AUTOATTACK_HPP