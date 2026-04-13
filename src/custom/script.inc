// Copyright (c) rAthena Dev Teams - Licensed under GNU GPL
// For more information, see LICENCE in the main folder
#include "../map/pc.hpp"
#include "../map/autoattack.hpp"

BUILDIN_FUNC(aa_toggle)
{
	map_session_data* sd;
	if (!script_rid2sd(sd)) return SCRIPT_CMD_FAILURE;
	autoattack_toggle(sd, !autoattack_is_active(sd));
	return SCRIPT_CMD_SUCCESS;
}

BUILDIN_FUNC(aa_isactive)
{
	map_session_data* sd = nullptr;
	script_rid2sd(sd);
	script_pushint(st, (sd && autoattack_is_active(sd)) ? 1 : 0);
	return SCRIPT_CMD_SUCCESS;
}

// Nombre de buff skills detectes
BUILDIN_FUNC(aa_getbuffcount)
{
	map_session_data* sd;
	if (!script_rid2sd(sd)) { script_pushint(st, 0); return SCRIPT_CMD_SUCCESS; }
	std::vector<uint16> skills;
	autoattack_get_buff_skills(sd, skills);
	script_pushint(st, (int)skills.size());
	return SCRIPT_CMD_SUCCESS;
}

// Skill ID buff a l'index donne
BUILDIN_FUNC(aa_getbuffskill)
{
	map_session_data* sd;
	if (!script_rid2sd(sd)) { script_pushint(st, 0); return SCRIPT_CMD_SUCCESS; }
	int idx = script_getnum(st, 2);
	std::vector<uint16> skills;
	autoattack_get_buff_skills(sd, skills);
	if (idx < 0 || idx >= (int)skills.size()) { script_pushint(st, 0); return SCRIPT_CMD_SUCCESS; }
	script_pushint(st, (int)skills[idx]);
	return SCRIPT_CMD_SUCCESS;
}

// Nombre de atk skills detectes
BUILDIN_FUNC(aa_getatkcount)
{
	map_session_data* sd;
	if (!script_rid2sd(sd)) { script_pushint(st, 0); return SCRIPT_CMD_SUCCESS; }
	std::vector<uint16> skills;
	autoattack_get_atk_skills(sd, skills);
	script_pushint(st, (int)skills.size());
	return SCRIPT_CMD_SUCCESS;
}

// Skill ID atk a l'index donne
BUILDIN_FUNC(aa_getatkskill)
{
	map_session_data* sd;
	if (!script_rid2sd(sd)) { script_pushint(st, 0); return SCRIPT_CMD_SUCCESS; }
	int idx = script_getnum(st, 2);
	std::vector<uint16> skills;
	autoattack_get_atk_skills(sd, skills);
	if (idx < 0 || idx >= (int)skills.size()) { script_pushint(st, 0); return SCRIPT_CMD_SUCCESS; }
	script_pushint(st, (int)skills[idx]);
	return SCRIPT_CMD_SUCCESS;
}

// Verifie si un skill est active
BUILDIN_FUNC(aa_skillenabled)
{
	map_session_data* sd;
	if (!script_rid2sd(sd)) { script_pushint(st, 0); return SCRIPT_CMD_SUCCESS; }
	uint16 skill_id = (uint16)script_getnum(st, 2);
	bool   is_buff  = script_getnum(st, 3) != 0;
	script_pushint(st, autoattack_skill_enabled(sd, skill_id, is_buff) ? 1 : 0);
	return SCRIPT_CMD_SUCCESS;
}

// Toggle un skill
BUILDIN_FUNC(aa_skilltoggle)
{
	map_session_data* sd;
	if (!script_rid2sd(sd)) return SCRIPT_CMD_FAILURE;
	uint16 skill_id = (uint16)script_getnum(st, 2);
	bool   is_buff  = script_getnum(st, 3) != 0;
	bool   enable   = script_getnum(st, 4) != 0;
	autoattack_skill_toggle(sd, skill_id, is_buff, enable);
	return SCRIPT_CMD_SUCCESS;
}

// MVP check
static int aa_mvp_iterator(struct block_list* bl, va_list ap) {
	int* found = va_arg(ap, int*);
	struct mob_data* md = reinterpret_cast<struct mob_data*>(bl);
	if (md->status.hp > 0 && md->db->mexp > 0) {
		*found = 1;
		return 1;
	}
	return 0;
}
BUILDIN_FUNC(aa_mvpcheck)
{
	map_session_data* sd;
	if (!script_rid2sd(sd)) { script_pushint(st, 0); return SCRIPT_CMD_SUCCESS; }
	int found = 0;
	map_foreachinmap(aa_mvp_iterator, sd->m, BL_MOB, &found);
	script_pushint(st, found);
	return SCRIPT_CMD_SUCCESS;
}
BUILDIN_FUNC(aa_getskillname)
{
    uint16 skill_id = (uint16)script_getnum(st, 2);
    const char* name = skill_get_name(skill_id);
    script_pushstr(st, aStrdup(name ? name : "Unknown"));
    return SCRIPT_CMD_SUCCESS;
}

