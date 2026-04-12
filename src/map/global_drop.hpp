#ifndef GLOBAL_DROP_HPP
#define GLOBAL_DROP_HPP

#include <string>
#include <memory>

#include <common/cbasetypes.hpp>
#include <common/database.hpp>
#include <common/showmsg.hpp>

struct s_global_drop {
	uint32      item_id;  // t_itemid remplacé par uint32
	float       rate;
	int         mob_id;
	std::string map;
};
class GlobalDropDatabase : public TypesafeYamlDatabase<uint64, s_global_drop> {
public:
	GlobalDropDatabase() : TypesafeYamlDatabase( "GLOBAL_DROP_DB", 1 ) {}
	const std::string getDefaultLocation() override;
	uint64 parseBodyNode( const ryml::NodeRef& node ) override;
};

extern GlobalDropDatabase global_drop_db;

#endif