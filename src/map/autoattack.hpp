#ifndef AUTOATTACK_HPP
#define AUTOATTACK_HPP

#include <unordered_map>
#include <vector>
#include <cmath>

#define AA_TICK_MS         500
#define AA_MOB_RANGE       20
#define AA_LOOT_RANGE      4
#define AA_HP_POTION_THR   70
#define AA_SP_POTION_THR   30
#define AA_BUFF_CHECK_MS   5000
#define AA_ITEM_ID         50000
#define AA_POTION_COOLDOWN 500
#define AA_ROAM_RANGE      15
#define AA_ROAM_MIN        5
#define AA_ROAM_DELAY      500
#define AA_STUCK_TIMEOUT   3000
#define AA_MAX_SECONDS     3600
#define AA_SAVE_INTERVAL   60000
#define AA_MAX_SKILLS      50
#define AA_MOB_SCAN_RANGE  30   // Rayon scan mode 2

struct autoattack_state {
	bool  active;
	bool  is_resting;
	int   timer_id;
	int   buff_timer_id;
	int   last_hp;           // HP du tick precedent (detection attaque en sit)
	int64 hp_potion_last_use;
	int64 sp_potion_last_use;
	int64 roam_last_move;
	int64 last_move_tick;
	int64 session_start;
	int64 last_time_save;
	int16 origin_x;
	int16 origin_y;
	int16 last_x;
	int16 last_y;
	int16 roam_center_x;     // Centre dynamique mode 2
	int16 roam_center_y;
	autoattack_state()
		: active(false), is_resting(false), timer_id(-1), buff_timer_id(-1),
		  last_hp(0),
		  hp_potion_last_use(0), sp_potion_last_use(0),
		  roam_last_move(0), last_move_tick(0),
		  session_start(0), last_time_save(0),
		  origin_x(0), origin_y(0), last_x(0), last_y(0),
		  roam_center_x(0), roam_center_y(0) {}
};

void autoattack_init();
void autoattack_toggle(map_session_data* sd, bool enable);
bool autoattack_is_active(map_session_data* sd);
void autoattack_cleanup(map_session_data* sd);

void autoattack_get_buff_skills(map_session_data* sd, std::vector<uint16>& out);
void autoattack_get_atk_skills(map_session_data* sd, std::vector<uint16>& out);
bool autoattack_skill_enabled(map_session_data* sd, uint16 skill_id, bool is_buff);
void autoattack_skill_toggle(map_session_data* sd, uint16 skill_id, bool is_buff, bool enable);

#endif // AUTOATTACK_HPP