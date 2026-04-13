#include "pc.hpp"
#include "map.hpp"
#include "mob.hpp"
#include "battle.hpp"
#include "clif.hpp"
#include "unit.hpp"
#include <common/showmsg.hpp>
#include <common/timer.hpp>
#include <common/utils.hpp>
#include <cmath>
#include "autoattack.hpp"

static std::unordered_map<uint32, autoattack_state> aa_states;

static bool aa_zone_blocked(map_session_data* sd) {
	return map_getmapflag(sd->m, MF_PVP)
		|| map_getmapflag(sd->m, MF_GVG)
		|| map_getmapflag(sd->m, MF_BATTLEGROUND);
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

static int aa_get_hp_threshold(map_session_data* sd) {
	int val = pc_readaccountreg(sd, add_str("#AA_HP_THR"));
	return (val >= 10 && val <= 90) ? val : AA_HP_POTION_THR;
}
static int aa_get_sp_threshold(map_session_data* sd) {
	int val = pc_readaccountreg(sd, add_str("#AA_SP_THR"));
	return (val >= 10 && val <= 90) ? val : AA_SP_POTION_THR;
}
static void aa_use_potion(map_session_data* sd, const std::vector<int>& ids) {
	for (int item_id : ids) {
		int idx = pc_search_inventory(sd, item_id);
		if (idx >= 0) { pc_useitem(sd, idx); return; }
	}
}
static void aa_check_potions(map_session_data* sd) {
	autoattack_state& state = aa_states[sd->id];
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
//  Roaming autour de l'origine
// ============================================================
static void aa_roam(map_session_data* sd) {
	autoattack_state& state = aa_states[sd->id];
	int64 now = gettick();

	if (unit_is_walking(reinterpret_cast<block_list*>(sd)))
		return;

	if (DIFF_TICK(now, state.roam_last_move) < AA_ROAM_DELAY)
		return;

	struct map_data* mapdata = map_getmapdata(sd->m);
	if (!mapdata) return;

	// Tentative 1 : autour de l'origine avec distance min/max
	for (int attempt = 0; attempt < 20; attempt++) {
		int dist = AA_ROAM_MIN + (rnd() % (AA_ROAM_RANGE - AA_ROAM_MIN + 1));
		double angle = (rnd() % 360) * 3.14159265 / 180.0;
		int rx = state.origin_x + (int)(dist * cos(angle));
		int ry = state.origin_y + (int)(dist * sin(angle));

		if (rx < 1 || ry < 1) continue;
		if (rx >= mapdata->xs || ry >= mapdata->ys) continue;
		if (!map_getcell(sd->m, (int16)rx, (int16)ry, CELL_CHKPASS)) continue;

		unit_walktoxy(reinterpret_cast<block_list*>(sd), (int16)rx, (int16)ry, 0);
		state.roam_last_move = now;
		return;
	}

	// Tentative 2 : autour de la position courante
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

	// Tentative 3 : fallback — n'importe quelle case walkable dans un grand rayon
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
		state.timer_id = add_timer(gettick() + AA_TICK_MS, autoattack_tick, sd->id, 0);
		return 0;
	}
	if (pc_ishiding(sd) || sd->npc_id != 0 || sd->state.trading || sd->state.vending)
		goto reschedule;

	aa_check_potions(sd);
	aa_loot(sd);

	{
		block_list* sd_bl = reinterpret_cast<block_list*>(sd);
		int64 now = gettick();
		struct mob_data* target = aa_find_closest_mob(sd);

		if (target) {
			// Detection de blocage seulement quand on a une cible
			if (sd->x != state.last_x || sd->y != state.last_y) {
				state.last_x = sd->x;
				state.last_y = sd->y;
				state.last_move_tick = now;
			}
			if (state.last_move_tick > 0 &&
				DIFF_TICK(now, state.last_move_tick) > AA_STUCK_TIMEOUT) {
				state.roam_last_move = 0;
				aa_roam(sd);
				state.last_move_tick = now;
				goto reschedule;
			}

			block_list* mob_bl = reinterpret_cast<block_list*>(target);
			int dist = distance_bl(sd_bl, mob_bl);
			int range = sd->battle_status.rhw.range + 1;
			if (dist <= range) {
				unit_attack(sd_bl, target->id, 1);
			}
			else {
				unit_stop_attack(sd_bl);
				unit_walktobl(sd_bl, mob_bl, range, 1);
			}
		}
		else {
			// Pas de mob — reset timer blocage et roam/loot
			state.last_move_tick = now;
			state.last_x = sd->x;
			state.last_y = sd->y;

			struct flooritem_data* loot = aa_find_closest_loot(sd);
			if (loot) {
				int loot_dist = distance_bl(sd_bl, reinterpret_cast<block_list*>(loot));
				if (loot_dist > 1)
					unit_walktobl(sd_bl, reinterpret_cast<block_list*>(loot), 1, 1);
			}
			else {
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
		int64 now = gettick();
		state.active = true;
		state.buff_last_check = (int)now;
		state.hp_potion_last_use = now;
		state.sp_potion_last_use = now;
		state.roam_last_move = 0;
		state.last_move_tick = now;
		state.origin_x = sd->x;
		state.origin_y = sd->y;
		state.last_x = sd->x;
		state.last_y = sd->y;
		state.timer_id = add_timer(now + AA_TICK_MS, autoattack_tick, sd->id, 0);
		clif_displaymessage(sd->fd, "[ Autoattack ] Active. Bon farming !");
	}
	else {
		if (state.timer_id != INVALID_TIMER) {
			delete_timer(state.timer_id, autoattack_tick);
			state.timer_id = INVALID_TIMER;
		}
		state.active = false;
		unit_stop_walking(reinterpret_cast<block_list*>(sd), USW_FIXPOS);
		unit_stop_attack(reinterpret_cast<block_list*>(sd));
		clif_displaymessage(sd->fd, "[ Autoattack ] Desactive.");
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
	if (it->second.timer_id != INVALID_TIMER)
		delete_timer(it->second.timer_id, autoattack_tick);
	aa_states.erase(it);
}
