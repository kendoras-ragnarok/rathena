// Copyright (c) rAthena Dev Teams - Licensed under GNU GPL
// For more information, see LICENCE in the main folder
#include "../map/pc.hpp"
#include "../map/autoattack.hpp"
/**
 * Custom Script Commands
 * Place the body of custom script commands in this file.
 * Format:
 *	BUILDIN_FUNC(command_name)
 *	{
 *		<code>;
 *	}
 **/

//BUILDIN_FUNC(example)
//{
//	ShowInfo("buildin_example: It works!\n");
//	script_pushint(st,1);
//	return 0;
//}
BUILDIN_FUNC(aa_toggle)
{
    map_session_data* sd;
    if (!script_rid2sd(sd)) {
        ShowInfo("aa_toggle: script_rid2sd FAILED\n");
        return SCRIPT_CMD_FAILURE;
    }
    ShowInfo("aa_toggle: sd=%d calling autoattack_toggle\n", sd->id);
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
