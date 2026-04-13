#include "pc.hpp"
#include "map.hpp"
#include "mob.hpp"
#include "battle.hpp"
#include "clif.hpp"
#include "unit.hpp"
#include "skill.hpp"
#include "status.hpp"
#include "log.hpp"
#include <common/showmsg.hpp>
#include <common/timer.hpp>
#include <common/utils.hpp>
#include <cmath>
#include "autoattack.hpp"

static std::unordered_map<uint32, autoattack_state> aa_states;

static bool aa_zone_blocked(map_session_data* sd) {
	return map_getmapflag(sd->m, MF_PVP)
		|| map_getmapflag(sd->m, MF_GVG)
		|| map_getmapflag(sd->m, MF_BATTLEGROUND)
		|| map_getmapdata(sd->m)->instance_id > 0;
}

static int aa_get_hp_threshold(map_session_data* sd) {
	int val = pc_readaccountreg(sd, add_str("#AA_HP_THR"));
	return (val >= 10 && val <= 90) ? val : AA_HP_POTION_THR;
}
static int aa_get_sp_threshold(map_session_data* sd) {
	int val = pc_readaccountreg(sd, add_str("#AA_SP_THR"));
	return (val >= 10 && val <= 90) ? val : AA_SP_POTION_THR;
}

// Sit/stand via clif (sync client+serveur)
static void aa_do_sit(map_session_data* sd) {
	if (!pc_issit(sd))
		clif_parse_ActionRequest_sub(*sd, DMG_SIT_DOWN, sd->id, gettick());
}
static void aa_do_stand(map_session_data* sd) {
	if (pc_issit(sd))
		clif_parse_ActionRequest_sub(*sd, DMG_STAND_UP, sd->id, gettick());
}

// ============================================================
//  Timer 1h/jour
// ============================================================
static int aa_get_time_used(map_session_data* sd) {
	return (int)pc_readaccountreg(sd, add_str("#AA_TIME_USED"));
}
static void aa_set_time_used(map_session_data* sd, int seconds) {
	pc_setaccountreg(sd, add_str("#AA_TIME_USED"), seconds);
}
static void aa_check_timer(map_session_data* sd) {
	autoattack_state& state = aa_states[sd->id];
	int64 now = gettick();
	if (DIFF_TICK(now, state.last_time_save) < AA_SAVE_INTERVAL) return;
	int elapsed_sec = (int)(DIFF_TICK(now, state.session_start) / 1000);
	int total_used = aa_get_time_used(sd) + elapsed_sec;
	aa_set_time_used(sd, total_used);
	state.session_start = now;
	state.last_time_save = now;
	if (total_used >= AA_MAX_SECONDS) {
		clif_displaymessage(sd->fd, "[ Autoattack ] Temps AFK epuise pour aujourd'hui.");
		autoattack_toggle(sd, false);
		int idx = pc_search_inventory(sd, AA_ITEM_ID);
		if (idx >= 0) pc_delitem(sd, idx, 1, 0, 0, LOG_TYPE_CONSUME);
	}
}

// ============================================================
//  Skills — auto-detection
// ============================================================
void autoattack_get_buff_skills(map_session_data* sd, std::vector<uint16>& out) {
	out.clear();
	for (int i = 0; i < MAX_SKILL; i++) {
		uint16 skill_id = sd->status.skill[i].id;
		uint8  skill_lv = sd->status.skill[i].lv;
		if (skill_id == 0 || skill_lv == 0) continue;
		int inf = skill_get_inf(skill_id);
		if (inf & INF_PASSIVE_SKILL) continue;
		if ((inf & INF_SELF_SKILL) || (inf & INF_SUPPORT_SKILL)) {
			out.push_back(skill_id);
			if (out.size() >= AA_MAX_SKILLS) break;
		}
	}
}

void autoattack_get_atk_skills(map_session_data* sd, std::vector<uint16>& out) {
	out.clear();
	for (int i = 0; i < MAX_SKILL; i++) {
		uint16 skill_id = sd->status.skill[i].id;
		uint8  skill_lv = sd->status.skill[i].lv;
		if (skill_id == 0 || skill_lv == 0) continue;
		int inf = skill_get_inf(skill_id);
		if (inf & INF_PASSIVE_SKILL) continue;
		if ((inf & INF_ATTACK_SKILL) || (inf & INF_GROUND_SKILL)) {
			out.push_back(skill_id);
			if (out.size() >= AA_MAX_SKILLS) break;
		}
	}
}

bool autoattack_skill_enabled(map_session_data* sd, uint16 skill_id, bool is_buff) {
	char key[32];
	snprintf(key, sizeof(key), is_buff ? "#AAB%d" : "#AAA%d", (int)skill_id);
	return pc_readaccountreg(sd, add_str(key)) == 1;
}

void autoattack_skill_toggle(map_session_data* sd, uint16 skill_id, bool is_buff, bool enable) {
	char key[32];
	snprintf(key, sizeof(key), is_buff ? "#AAB%d" : "#AAA%d", (int)skill_id);
	pc_setaccountreg(sd, add_str(key), enable ? 1 : 0);
}

// ============================================================
//  Buffs automatiques — timer independant
// ============================================================
static void aa_check_buffs(map_session_data* sd) {
	autoattack_state& state = aa_states[sd->id];
	if (state.is_resting) return;
	std::vector<uint16> buffs;
	autoattack_get_buff_skills(sd, buffs);
	for (uint16 skill_id : buffs) {
		if (!autoattack_skill_enabled(sd, skill_id, true)) continue;
		sc_type sc = skill_get_sc(skill_id);
		if (sc != SC_NONE && sd->sc.getSCE(sc) != nullptr) continue;
		uint8 lv = 0;
		for (int i = 0; i < MAX_SKILL; i++) {
			if (sd->status.skill[i].id == skill_id) { lv = sd->status.skill[i].lv; break; }
		}
		if (lv == 0) continue;
		if (sd->battle_status.sp < skill_get_sp(skill_id, lv)) continue;
		unit_skilluse_id(reinterpret_cast<block_list*>(sd), sd->id, skill_id, lv);
	}
}

static TIMER_FUNC(autoattack_buff_tick) {
	map_session_data* sd = map_id2sd(id);
	if (!sd) { aa_states.erase(static_cast<uint32>(id)); return 0; }
	autoattack_state& state = aa_states[sd->id];
	if (!state.active) { state.buff_timer_id = INVALID_TIMER; return 0; }
	if (!aa_zone_blocked(sd) && !pc_ishiding(sd) && sd->npc_id == 0 &&
		!sd->state.trading && !sd->state.vending)
		aa_check_buffs(sd);
	state.buff_timer_id = add_timer(gettick() + AA_BUFF_CHECK_MS, autoattack_buff_tick, sd->id, 0);
	return 0;
}

// ============================================================
//  Skills offensifs
// ============================================================
static void aa_use_atk_skill(map_session_data* sd, struct mob_data* target) {
	std::vector<uint16> atk_skills;
	autoattack_get_atk_skills(sd, atk_skills);
	for (uint16 skill_id : atk_skills) {
		if (!autoattack_skill_enabled(sd, skill_id, false)) continue;
		uint8 lv = 0;
		for (int i = 0; i < MAX_SKILL; i++) {
			if (sd->status.skill[i].id == skill_id) { lv = sd->status.skill[i].lv; break; }
		}
		if (lv == 0) continue;
		if (sd->battle_status.sp < skill_get_sp(skill_id, lv)) continue;
		int inf = skill_get_inf(skill_id);
		if (inf & INF_GROUND_SKILL)
			unit_skilluse_pos(reinterpret_cast<block_list*>(sd), target->x, target->y, skill_id, lv);
		else
			unit_skilluse_id(reinterpret_cast<block_list*>(sd), target->id, skill_id, lv);
		return;
	}
}

// ============================================================
//  Mob detection
// ============================================================
struct aa_mob_search {
	map_session_data* sd;
	struct mob_data* closest;
	int               closest_dist;
};
static int aa_mob_iterator(struct block_list* bl, va_list ap) {
	aa_mob_search* ctx = va_arg(ap, aa_mob_search*);
	struct mob_data* md = reinterpret_cast<struct mob_data*>(bl);
	if (md->status.hp <= 0) return 0;
	int dist = distance_bl(reinterpret_cast<block_list*>(ctx->sd), bl);
	if (ctx->closest == nullptr || dist < ctx->closest_dist) {
		ctx->closest = md; ctx->closest_dist = dist;
	}
	return 0;
}
static struct mob_data* aa_find_closest_mob(map_session_data* sd) {
	aa_mob_search ctx = { sd, nullptr, AA_MOB_RANGE + 1 };
	map_foreachinrange(aa_mob_iterator, reinterpret_cast<block_list*>(sd), AA_MOB_RANGE, BL_MOB, &ctx);
	return ctx.closest;
}

// Scan zone dense de mobs pour mode 2
struct aa_mob_density_search {
	int best_x, best_y, best_count;
};
static int aa_mob_density_iterator(struct block_list* bl, va_list ap) {
	aa_mob_density_search* ctx = va_arg(ap, aa_mob_density_search*);
	struct mob_data* md = reinterpret_cast<struct mob_data*>(bl);
	if (md->status.hp <= 0) return 0;
	// Compte les mobs autour de ce mob
	int count = 0;
	// On utilise le mob comme centre potentiel
	// On va juste garder la position avec le plus de mobs autour
	// Le vrai comptage se fait apres
	(void)ctx;
	return 0;
}

struct aa_mob_count_ctx {
	int x, y, count;
};
static int aa_mob_count_iterator(struct block_list* bl, va_list ap) {
	aa_mob_count_ctx* ctx = va_arg(ap, aa_mob_count_ctx*);
	struct mob_data* md = reinterpret_cast<struct mob_data*>(bl);
	if (md->status.hp > 0) ctx->count++;
	return 0;
}

// Trouve le centre avec la plus haute densite de mobs
static void aa_find_dense_center(map_session_data* sd, int16& out_x, int16& out_y) {
	// Scan tous les mobs dans un grand rayon
	struct aa_mob_list_ctx {
		std::vector<std::pair<int16, int16>> positions;
	} mob_list;

	// Collecte les positions de mobs
	auto collect = [](struct block_list* bl, va_list ap) -> int {
		aa_mob_list_ctx* ctx = va_arg(ap, aa_mob_list_ctx*);
		struct mob_data* md = reinterpret_cast<struct mob_data*>(bl);
		if (md->status.hp > 0) {
			block_list* bl = reinterpret_cast<block_list*>(md);
			ctx->positions.push_back(std::make_pair((int16)bl->x, (int16)bl->y));
		}
		return 0;
		};
	map_foreachinrange(collect, reinterpret_cast<block_list*>(sd), AA_MOB_SCAN_RANGE, BL_MOB, &mob_list);

	if (mob_list.positions.empty()) {
		out_x = sd->x;
		out_y = sd->y;
		return;
	}

	// Trouve la position avec le plus de mobs dans un rayon de AA_MOB_RANGE
	int best_count = 0;
	int16 best_x = sd->x, best_y = sd->y;

	for (auto& pos : mob_list.positions) {
		int count = 0;
		for (auto& other : mob_list.positions) {
			int dx = pos.first - other.first;
			int dy = pos.second - other.second;
			if (dx * dx + dy * dy <= AA_MOB_RANGE * AA_MOB_RANGE)
				count++;
		}
		if (count > best_count) {
			best_count = count;
			best_x = pos.first;
			best_y = pos.second;
		}
	}

	out_x = best_x;
	out_y = best_y;
}

// ============================================================
//  Loot
// ============================================================
struct aa_loot_search {
	map_session_data* sd;
	struct flooritem_data* closest;
	int closest_dist;
};
static int aa_loot_check_iterator(struct block_list* bl, va_list ap) {
	aa_loot_search* ctx = va_arg(ap, aa_loot_search*);
	struct flooritem_data* fi = reinterpret_cast<struct flooritem_data*>(bl);
	if (fi->first_get_charid != 0 && fi->first_get_charid != ctx->sd->status.char_id)
		if (DIFF_TICK(gettick(), fi->first_get_tick) < (int64)battle_config.item_first_get_time)
			return 0;
	int dist = distance_bl(reinterpret_cast<block_list*>(ctx->sd), bl);
	if (ctx->closest == nullptr || dist < ctx->closest_dist) {
		ctx->closest = fi; ctx->closest_dist = dist;
	}
	return 0;
}
static int aa_loot_iterator(struct block_list* bl, va_list ap) {
	map_session_data* sd = va_arg(ap, map_session_data*);
	struct flooritem_data* fi = reinterpret_cast<struct flooritem_data*>(bl);
	if (fi->first_get_charid != 0 && fi->first_get_charid != sd->status.char_id)
		if (DIFF_TICK(gettick(), fi->first_get_tick) < (int64)battle_config.item_first_get_time)
			return 0;
	pc_takeitem(sd, fi);
	return 0;
}
static void aa_loot(map_session_data* sd) {
	map_foreachinrange(aa_loot_iterator, reinterpret_cast<block_list*>(sd), AA_LOOT_RANGE, BL_ITEM, sd);
}
static struct flooritem_data* aa_find_closest_loot(map_session_data* sd) {
	aa_loot_search ctx = { sd, nullptr, AA_LOOT_RANGE + 1 };
	map_foreachinrange(aa_loot_check_iterator, reinterpret_cast<block_list*>(sd), AA_LOOT_RANGE, BL_ITEM, &ctx);
	return ctx.closest;
}

// ============================================================
//  Potions
// ============================================================
static const std::vector<int> aa_hp_potions = { 547, 646, 645, 504, 503, 502, 501 };
static const std::vector<int> aa_sp_potions = { 525, 526, 505 };

static void aa_use_potion(map_session_data* sd, const std::vector<int>& ids) {
	for (int item_id : ids) {
		int idx = pc_search_inventory(sd, item_id);
		if (idx >= 0) { pc_useitem(sd, idx); return; }
	}
}
static void aa_check_potions(map_session_data* sd) {
	autoattack_state& state = aa_states[sd->id];
	if (state.is_resting) return;
	if (!pc_readaccountreg(sd, add_str("#AA_AUTOPOT"))) return;
	int64 now = gettick();
	int hp_pct = (sd->battle_status.hp * 100) / sd->battle_status.max_hp;
	int sp_pct = (sd->battle_status.max_sp > 0) ? (sd->battle_status.sp * 100) / sd->battle_status.max_sp : 100;
	if (hp_pct < aa_get_hp_threshold(sd) &&
		DIFF_TICK(now, state.hp_potion_last_use) >= AA_POTION_COOLDOWN) {
		aa_use_potion(sd, aa_hp_potions);
		state.hp_potion_last_use = now;
		return;
	}
	if (sp_pct < aa_get_sp_threshold(sd) &&
		DIFF_TICK(now, state.sp_potion_last_use) >= AA_POTION_COOLDOWN) {
		aa_use_potion(sd, aa_sp_potions);
		state.sp_potion_last_use = now;
	}
}

// ============================================================
//  Roaming
// ============================================================
static void aa_roam(map_session_data* sd) {
	autoattack_state& state = aa_states[sd->id];
	int64 now = gettick();
	if (unit_is_walking(reinterpret_cast<block_list*>(sd))) return;
	if (DIFF_TICK(now, state.roam_last_move) < AA_ROAM_DELAY) return;

	struct map_data* mapdata = map_getmapdata(sd->m);
	if (!mapdata) return;

	int roam_mode = (int)pc_readaccountreg(sd, add_str("#AA_ROAM_MODE"));
	if (roam_mode < 1 || roam_mode > 2) roam_mode = 1;

	int16 cx, cy;
	if (roam_mode == 2) {
		// Mode 2 — cherche la zone la plus dense et se deplace vers elle
		aa_find_dense_center(sd, cx, cy);
		state.roam_center_x = cx;
		state.roam_center_y = cy;
	}
	else {
		// Mode 1 — centre fixe = point d'origine
		cx = state.origin_x;
		cy = state.origin_y;
	}

	for (int attempt = 0; attempt < 20; attempt++) {
		int dist = AA_ROAM_MIN + (rnd() % (AA_ROAM_RANGE - AA_ROAM_MIN + 1));
		double angle = (rnd() % 360) * 3.14159265 / 180.0;
		int rx = cx + (int)(dist * cos(angle));
		int ry = cy + (int)(dist * sin(angle));
		if (rx < 1 || ry < 1) continue;
		if (rx >= mapdata->xs || ry >= mapdata->ys) continue;
		if (!map_getcell(sd->m, (int16)rx, (int16)ry, CELL_CHKPASS)) continue;
		unit_walktoxy(reinterpret_cast<block_list*>(sd), (int16)rx, (int16)ry, 0);
		state.roam_last_move = now;
		return;
	}
	for (int attempt = 0; attempt < 20; attempt++) {
		int dist = AA_ROAM_MIN + (rnd() % (AA_ROAM_RANGE - AA_ROAM_MIN + 1));
		double angle = (rnd() % 360) * 3.14159265 / 180.0;
		int rx = sd->x + (int)(dist * cos(angle));
		int ry = sd->y + (int)(dist * sin(angle));
		if (rx < 1 || ry < 1) continue;
		if (rx >= mapdata->xs || ry >= mapdata->ys) continue;
		if (!map_getcell(sd->m, (int16)rx, (int16)ry, CELL_CHKPASS)) continue;
		unit_walktoxy(reinterpret_cast<block_list*>(sd), (int16)rx, (int16)ry, 0);
		state.roam_last_move = now;
		return;
	}
	for (int attempt = 0; attempt < 50; attempt++) {
		int rx = sd->x + (rnd() % 21) - 10;
		int ry = sd->y + (rnd() % 21) - 10;
		if (rx < 1 || ry < 1) continue;
		if (rx >= mapdata->xs || ry >= mapdata->ys) continue;
		if (!map_getcell(sd->m, (int16)rx, (int16)ry, CELL_CHKPASS)) continue;
		unit_walktoxy(reinterpret_cast<block_list*>(sd), (int16)rx, (int16)ry, 0);
		state.roam_last_move = now;
		return;
	}
}

// ============================================================
//  Tick principal
// ============================================================
static TIMER_FUNC(autoattack_tick) {
	map_session_data* sd = map_id2sd(id);
	if (!sd) { aa_states.erase(static_cast<uint32>(id)); return 0; }
	autoattack_state& state = aa_states[sd->id];
	if (!state.active) { state.timer_id = INVALID_TIMER; return 0; }

	if (aa_zone_blocked(sd)) {
		if (state.is_resting) { state.is_resting = false; aa_do_stand(sd); }
		state.timer_id = add_timer(gettick() + AA_TICK_MS, autoattack_tick, sd->id, 0);
		return 0;
	}
	if (pc_ishiding(sd) || sd->npc_id != 0 || sd->state.trading || sd->state.vending)
		goto reschedule;

	aa_check_timer(sd);
	if (!state.active) return 0;

	{
		block_list* sd_bl = reinterpret_cast<block_list*>(sd);
		int hp_pct = (sd->battle_status.hp * 100) / sd->battle_status.max_hp;
		int sp_pct = (sd->battle_status.max_sp > 0) ? (sd->battle_status.sp * 100) / sd->battle_status.max_sp : 100;
		int hp_thr = aa_get_hp_threshold(sd);
		int sp_thr = aa_get_sp_threshold(sd);
		bool sit_rest = pc_readaccountreg(sd, add_str("#AA_SIT_REST")) == 1;
		bool roam_on = pc_readaccountreg(sd, add_str("#AA_ROAM")) != 0;
		int cur_hp = (int)sd->battle_status.hp;

		// ---- MODE REPOS ----
		if (state.is_resting) {
			// Detection attaque : HP a baisse depuis le dernier tick
			bool under_attack = (state.last_hp > 0 && cur_hp < state.last_hp);

			if (hp_pct >= hp_thr && sp_pct >= sp_thr) {
				// Seuils atteints — se lever
				state.is_resting = false;
				aa_do_stand(sd);
			}
			else if (under_attack) {
				// Attaque detectee — se lever et riposter
				state.is_resting = false;
				aa_do_stand(sd);
				// Continuer en mode normal ci-dessous
			}
			else {
				// Rester assis
				state.last_hp = cur_hp;
				aa_do_sit(sd);
				goto reschedule;
			}
		}

		state.last_hp = cur_hp;

		// ---- MODE NORMAL ----
		struct mob_data* target = aa_find_closest_mob(sd);

		if (target) {
			aa_loot(sd);
			aa_check_potions(sd);

			int64 now = gettick();
			if (sd->x != state.last_x || sd->y != state.last_y) {
				state.last_x = sd->x;
				state.last_y = sd->y;
				state.last_move_tick = now;
			}
			if (state.last_move_tick > 0 &&
				DIFF_TICK(now, state.last_move_tick) > AA_STUCK_TIMEOUT) {
				state.roam_last_move = 0;
				if (roam_on) aa_roam(sd);
				state.last_move_tick = now;
				goto reschedule;
			}

			block_list* mob_bl = reinterpret_cast<block_list*>(target);
			int dist = distance_bl(sd_bl, mob_bl);
			int range = sd->battle_status.rhw.range + 1;
			if (dist <= range) {
				aa_use_atk_skill(sd, target);
				unit_attack(sd_bl, target->id, 1);
			}
			else {
				unit_stop_attack(sd_bl);
				unit_walktobl(sd_bl, mob_bl, range, 1);
			}
		}
		else {
			int64 now = gettick();
			state.last_move_tick = now;
			state.last_x = sd->x;
			state.last_y = sd->y;

			bool need_rest = (hp_pct < hp_thr || sp_pct < sp_thr);
			if (sit_rest && need_rest) {
				unit_stop_walking(sd_bl, USW_FIXPOS);
				unit_stop_attack(sd_bl);
				state.is_resting = true;
				state.last_hp = cur_hp;
				aa_loot(sd);
				aa_do_sit(sd);
				goto reschedule;
			}

			aa_check_potions(sd);
			aa_loot(sd);

			struct flooritem_data* loot = aa_find_closest_loot(sd);
			if (loot) {
				int loot_dist = distance_bl(sd_bl, reinterpret_cast<block_list*>(loot));
				if (loot_dist > 1)
					unit_walktobl(sd_bl, reinterpret_cast<block_list*>(loot), 1, 1);
			}
			else if (roam_on) {
				aa_roam(sd);
			}
		}
	}

reschedule:
	state.timer_id = add_timer(gettick() + AA_TICK_MS, autoattack_tick, sd->id, 0);
	return 0;
}

// ============================================================
//  API publique
// ============================================================
void autoattack_init() {
	ShowInfo("[ Autoattack ] Systeme initialise (V1 - rAthena 2025)\n");
}

void autoattack_toggle(map_session_data* sd, bool enable) {
	if (!sd) return;
	autoattack_state& state = aa_states[sd->id];
	if (enable) {
		if (state.active) { clif_displaymessage(sd->fd, "[ Autoattack ] Deja actif."); return; }
		if (aa_zone_blocked(sd)) { clif_displaymessage(sd->fd, "[ Autoattack ] Zone interdite."); return; }
		if (aa_get_time_used(sd) >= AA_MAX_SECONDS) {
			clif_displaymessage(sd->fd, "[ Autoattack ] Temps AFK epuise pour aujourd'hui.");
			return;
		}
		int64 now = gettick();
		state.active = true;
		state.is_resting = false;
		state.last_hp = (int)sd->battle_status.hp;
		state.hp_potion_last_use = now;
		state.sp_potion_last_use = now;
		state.roam_last_move = 0;
		state.last_move_tick = now;
		state.session_start = now;
		state.last_time_save = now;
		state.origin_x = sd->x;
		state.origin_y = sd->y;
		state.roam_center_x = sd->x;
		state.roam_center_y = sd->y;
		state.last_x = sd->x;
		state.last_y = sd->y;
		state.timer_id = add_timer(now + AA_TICK_MS, autoattack_tick, sd->id, 0);
		state.buff_timer_id = add_timer(now + 100, autoattack_buff_tick, sd->id, 0);
		int remaining = AA_MAX_SECONDS - aa_get_time_used(sd);
		char msg[100];
		snprintf(msg, sizeof(msg), "[ Autoattack ] Active. Temps restant : %d min.", remaining / 60);
		clif_displaymessage(sd->fd, msg);
	}
	else {
		if (state.timer_id != INVALID_TIMER) {
			delete_timer(state.timer_id, autoattack_tick);
			state.timer_id = INVALID_TIMER;
		}
		if (state.buff_timer_id != INVALID_TIMER) {
			delete_timer(state.buff_timer_id, autoattack_buff_tick);
			state.buff_timer_id = INVALID_TIMER;
		}
		if (state.session_start > 0) {
			int elapsed = (int)(DIFF_TICK(gettick(), state.session_start) / 1000);
			aa_set_time_used(sd, aa_get_time_used(sd) + elapsed);
			state.session_start = 0;
		}
		if (state.is_resting) aa_do_stand(sd);
		state.is_resting = false;
		state.active = false;
		unit_stop_walking(reinterpret_cast<block_list*>(sd), USW_FIXPOS);
		unit_stop_attack(reinterpret_cast<block_list*>(sd));
		int remaining = AA_MAX_SECONDS - aa_get_time_used(sd);
		if (remaining < 0) remaining = 0;
		char msg[100];
		snprintf(msg, sizeof(msg), "[ Autoattack ] Desactive. Temps restant : %d min.", remaining / 60);
		clif_displaymessage(sd->fd, msg);
	}
}

bool autoattack_is_active(map_session_data* sd) {
	if (!sd) return false;
	auto it = aa_states.find(sd->id);
	return (it != aa_states.end() && it->second.active);
}

void autoattack_cleanup(map_session_data* sd) {
	if (!sd) return;
	auto it = aa_states.find(sd->id);
	if (it == aa_states.end()) return;
	if (it->second.active && it->second.session_start > 0) {
		int elapsed = (int)(DIFF_TICK(gettick(), it->second.session_start) / 1000);
		aa_set_time_used(sd, aa_get_time_used(sd) + elapsed);
	}
	if (it->second.is_resting) aa_do_stand(sd);
	if (it->second.timer_id != INVALID_TIMER)
		delete_timer(it->second.timer_id, autoattack_tick);
	if (it->second.buff_timer_id != INVALID_TIMER)
		delete_timer(it->second.buff_timer_id, autoattack_buff_tick);
	aa_states.erase(it);
}
