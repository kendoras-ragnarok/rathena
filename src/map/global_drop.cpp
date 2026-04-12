// Copyright (c) rAthena Dev Teams - Licensed under GNU GPL
// For more information, see LICENCE in the main folder

#include "global_drop.hpp"

#include <common/cbasetypes.hpp>
#include <common/database.hpp>
#include <common/showmsg.hpp>
#include <common/random.hpp>

#include "itemdb.hpp"
#include "map.hpp"
#include "mob.hpp"

using namespace rathena;

GlobalDropDatabase global_drop_db;

const std::string GlobalDropDatabase::getDefaultLocation() {
	return "db/global_drop.yml";
}

uint64 GlobalDropDatabase::parseBodyNode( const ryml::NodeRef& node ) {
	static uint64 auto_id = 0;

	s_global_drop entry = {};
	entry.rate   = 1.0f;
	entry.mob_id = 0;

	uint32 parsed_itemid;
	if ( !this->asUInt32( node, "ItemId", parsed_itemid ) )
		return 0;

	if ( !itemdb_exists( parsed_itemid ) ) {
		this->invalidWarning( node, "ItemId %u does not exist, skipping.\n", parsed_itemid );
		return 0;
	}
	entry.item_id = parsed_itemid;

	if ( this->nodeExists( node, "Rate" ) ) {
		double rate;
		if ( !this->asDouble( node, "Rate", rate ) )
			return 0;
		entry.rate = (float)rate;
	}

	if ( this->nodeExists( node, "MobId" ) ) {
		uint32 mob_id;
		if ( !this->asUInt32( node, "MobId", mob_id ) )
			return 0;
		entry.mob_id = (int)mob_id;
	}

	if ( this->nodeExists( node, "Map" ) ) {
		std::string mapname;
		if ( !this->asString( node, "Map", mapname ) )
			return 0;
		entry.map = mapname;
	}

	uint64 id = ++auto_id;
	this->put( id, std::make_shared<s_global_drop>( entry ) );

	return 1;
}

