// Copyright (c) rAthena Dev Teams - Licensed under GNU GPL
// For more information, see LICENCE in the main folder

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "cashshop.hpp"
#include "clif.hpp"
#include "itemdb.hpp"
#include "log.hpp"
#include "pc.hpp"
#include "pet.hpp"
#include "valid_views.hpp"

#include <common/cbasetypes.hpp>
#include <common/malloc.hpp>
#include <common/showmsg.hpp>

// ============================================================
//  CashShop generator - generation automatique item_cash.yml
// ============================================================

// -------------------------------------------------------------
//  CONFIGURATION
// -------------------------------------------------------------

#define SPRITE_BLACKLIST_FILE  "conf/cashshop_sprite_blacklist.txt"
#define POMMES_LIST_FILE       "conf/cashshop_pommes.txt"
#define ITEM_CASH_OUTPUT       "db/import/item_cash.yml"
#define CASH_PRICE  1

// -------------------------------------------------------------
//  CATEGORIES (noms imposés par l'engine rAthena)
//
//  New         = costumes head TOP, nameid source >= 400000
//  Hot         = costumes head TOP, 20000 <= nameid source < 400000
//  Limited     = costumes head MID uniquement
//  Rental      = costumes head LOW uniquement
//  Permanent   = costumes head TOP, nameid source < 20000
//  Scrolls     = TOUS les items avec BMP manquant (pommes) - priorité absolue
//  Consumables = costume garment (wings, capes...)
//  Other       = coiffures/accessoires coiffure (liste manuelle, dédup par View ID)
//  Consumables = garments (wings/capes) + hateffects (view=0)
//
//  Règles de tri :
//  - classify_item reçoit le SOURCE item (original non-costume) pour
//    préserver la logique des slots et du nameid d'origine.
//  - Le bucket stocke l'ID et le nom du COSTUME effectif.
//  - Scrolls a priorité absolue : un item pomme va toujours en Scrolls
//    quelle que soit sa catégorie naturelle.
// -------------------------------------------------------------
enum CashCategory {
	CAT_NEW = 0,
	CAT_HOT,
	CAT_LIMITED,
	CAT_RENTAL,
	CAT_PERMANENT,
	CAT_SCROLLS,
	CAT_CONSUMABLES,
	CAT_OTHER,
	CAT_COUNT
};

static const char* category_tab_name[CAT_COUNT] = {
	"New", "Hot", "Limited", "Rental",
	"Permanent", "Scrolls", "Consumables", "Other"
};

// -------------------------------------------------------------
//  BLACKLIST
// -------------------------------------------------------------
static std::unordered_set<t_itemid>* get_blacklist()
{
	static std::unordered_set<t_itemid> bl;
	static bool loaded = false;
	if (loaded) return &bl;

	std::ifstream f(SPRITE_BLACKLIST_FILE);
	if (f.is_open()) {
		std::string line;
		while (std::getline(f, line)) {
			if (!line.empty() && line.back() == '\r') line.pop_back();
			if (line.empty() || line[0] == '#') continue;
			try { bl.insert(static_cast<t_itemid>(std::stoul(line))); }
			catch (...) {}
		}
	}

	loaded = true;
	if (!bl.empty())
		ShowInfo("CashShop: %zu item(s) en blacklist.\n", bl.size());
	return &bl;
}

// -------------------------------------------------------------
//  POMMES (BMP collection manquant -> Scrolls)
//
//  La liste peut contenir des IDs d'items originaux (non-costume)
//  ET des IDs de costumes directs — les deux sont gérés.
// -------------------------------------------------------------
static std::unordered_set<t_itemid>* get_pommes()
{
	static std::unordered_set<t_itemid> pommes;
	static bool loaded = false;
	if (loaded) return &pommes;

	std::ifstream f(POMMES_LIST_FILE);
	if (!f.is_open()) {
		ShowWarning("CashShop: '%s' introuvable - aucune pomme en Scrolls.\n",
			POMMES_LIST_FILE);
		loaded = true;
		return &pommes;
	}

	std::string line;
	while (std::getline(f, line)) {
		if (!line.empty() && line.back() == '\r') line.pop_back();
		if (line.empty() || line[0] == '#') continue;
		try { pommes.insert(static_cast<t_itemid>(std::stoul(line))); }
		catch (...) {}
	}

	loaded = true;
	ShowInfo("CashShop: %zu item(s) pommes charges (-> Scrolls).\n", pommes.size());
	return &pommes;
}


// -------------------------------------------------------------
//  VIEWS VALIDES CLIENT
//
//  Chargé depuis conf/cashshop_valid_views.txt
//  (extrait de accessoryid.lub - views connus du client)
//  Tout item avec view absent de cette liste = sprite invisible.
//  Les costumes avec view=0 (hateffect) restent toujours valides.
// -------------------------------------------------------------
#define VALID_VIEWS_FILE  "conf/cashshop_valid_views.txt"

static const std::unordered_set<uint16>& get_valid_views()
{
	static std::unordered_set<uint16> views;
	static bool loaded = false;
	if (loaded) return views;

	std::ifstream f(VALID_VIEWS_FILE);
	if (!f.is_open()) {
		ShowWarning("CashShop: '%s' introuvable - aucun filtre view applique.\n",
			VALID_VIEWS_FILE);
		loaded = true;
		return views;
	}

	std::string line;
	uint32 count = 0;
	while (std::getline(f, line)) {
		if (!line.empty() && line.back() == '\r') line.pop_back();
		if (line.empty() || line[0] == '#') continue;
		try {
			uint16 v = static_cast<uint16>(std::stoul(line));
			views.insert(v);
			count++;
		}
		catch (...) {}
	}

	loaded = true;
	ShowInfo("CashShop: %u views valides charges depuis '%s'.\n", count, VALID_VIEWS_FILE);
	return views;
}

// -------------------------------------------------------------
//  VALIDATION DU LOOK
//
//  look=0 sur costume = effet hateffect valide -> inclus
//  look=0 sur non-costume = invisible -> exclu
//  look>0 mais absent de valid_views = sprite manquant -> exclu
// -------------------------------------------------------------
static bool look_is_valid(const std::shared_ptr<item_data>& item)
{
	uint32 equip = item->equip;
	bool is_costume = (equip & (EQP_COSTUME_HEAD_TOP | EQP_COSTUME_HEAD_MID |
		EQP_COSTUME_HEAD_LOW | EQP_COSTUME_GARMENT)) != 0;

	// Costumes avec look=0 = hateffect -> valide
	if (item->look == 0)
		return is_costume;

	// look > 0 : vérifier que le client connait ce view
	const auto& valid_views = get_valid_views();
	if (!valid_views.empty() && valid_views.count(item->look) == 0)
		return false;  // sprite absent du client -> invisible

	return true;
}

// -------------------------------------------------------------
//  INDEX COSTUME : (slot_mask, look) -> costume item
//
//  Construit une seule fois au boot.
//  Permet de trouver le costume équivalent d'un non-costume
//  via la clé (slots costume cibles, look).
// -------------------------------------------------------------
struct CostumeKey {
	uint32 slot_mask;   // EQP_COSTUME_* flags
	uint16 look;

	bool operator==(const CostumeKey& o) const {
		return slot_mask == o.slot_mask && look == o.look;
	}
};

struct CostumeKeyHash {
	std::size_t operator()(const CostumeKey& k) const {
		return std::hash<uint64_t>()(((uint64_t)k.slot_mask << 32) | k.look);
	}
};

static uint32 to_costume_slot(uint32 equip)
{
	uint32 result = 0;
	if (equip & EQP_HEAD_TOP)  result |= EQP_COSTUME_HEAD_TOP;
	if (equip & EQP_HEAD_MID)  result |= EQP_COSTUME_HEAD_MID;
	if (equip & EQP_HEAD_LOW)  result |= EQP_COSTUME_HEAD_LOW;
	if (equip & EQP_GARMENT)   result |= EQP_COSTUME_GARMENT;
	return result;
}

static const std::unordered_map<CostumeKey, std::shared_ptr<item_data>, CostumeKeyHash>&
get_costume_index()
{
	static std::unordered_map<CostumeKey, std::shared_ptr<item_data>, CostumeKeyHash> idx;
	static bool built = false;
	if (built) return idx;

	uint32 count = 0;
	for (auto it = item_db.begin(); it != item_db.end(); ++it) {
		const std::shared_ptr<item_data>& item = it->second;
		if (!item) continue;

		uint32 equip = item->equip;
		bool is_costume_head = (equip & (EQP_COSTUME_HEAD_TOP |
			EQP_COSTUME_HEAD_MID |
			EQP_COSTUME_HEAD_LOW)) != 0;
		bool is_costume_garm = (equip & EQP_COSTUME_GARMENT) != 0;
		if (!is_costume_head && !is_costume_garm) continue;

		uint32 slot_mask = equip & (EQP_COSTUME_HEAD_TOP | EQP_COSTUME_HEAD_MID |
			EQP_COSTUME_HEAD_LOW | EQP_COSTUME_GARMENT);
		CostumeKey key{ slot_mask, item->look };

		// Doublon (même view + même slot) : garder le plus petit nameid
		auto existing = idx.find(key);
		if (existing == idx.end() || item->nameid < existing->second->nameid) {
			idx[key] = item;
			count++;
		}
	}

	built = true;
	ShowInfo("CashShop: index costume construit - %u entrees.\n", count);
	return idx;
}

static std::shared_ptr<item_data> find_costume_equivalent(
	const std::shared_ptr<item_data>& item)
{
	uint32 slot_mask = to_costume_slot(item->equip);
	if (slot_mask == 0)
		return nullptr;

	CostumeKey key{ slot_mask, item->look };

	const auto& idx = get_costume_index();
	auto it = idx.find(key);
	if (it != idx.end())
		return it->second;

	return nullptr;
}

// -------------------------------------------------------------
//  COIFFURES (liste des item IDs costumes -> onglet Other)
//
//  Ces items sont identifiés manuellement comme coiffures/
//  accessoires de coiffure et sont placés dans Other.
//  La déduplication par View ID est gérée dans generate_item_cash_yaml.
// -------------------------------------------------------------
static bool is_hairstyle_item(t_itemid nameid)
{
	static const std::unordered_set<t_itemid> hairstyles = {
		19158,
		19289,
		19787,
		19912,
		20340,
		20341,
		20342,
		20479,
		31071,
		31072,
		31073,
		31074,
		31075,
		31076,
		31077,
		31078,
		31079,
		31080,
		31081,
		31082,
		31083,
		31084,
		31085,
		31086,
		31149,
		31265,
		31266,
		31267,
		31268,
		31270,
		31271,
		31272,
		31273,
		31274,
		31275,
		31276,
		31278,
		31279,
		31280,
		31281,
		31282,
		31283,
		31284,
		31286,
		31287,
		31288,
		31301,
		31329,
		31383,
		31398,
		31405,
		31406,
		31407,
		31450,
		31469,
		31474,
		31477,
		31478,
		31493,
		31510,
		31511,
		31540,
		31544,
		31563,
		31575,
		31599,
		31605,
		31615,
		31635,
		31636,
		31637,
		31638,
		31639,
		31640,
		31641,
		31642,
		31643,
		31644,
		31670,
		31672,
		31681,
		31684,
		31685,
		31699,
		31707,
		31716,
		31717,
		31730,
		31738,
		31739,
		31740,
		31741,
		31742,
		31743,
		31744,
		31745,
		31788,
		31797,
		31817,
		31833,
		31846,
		31847,
		31856,
		31857,
		31858,
		31859,
		31860,
		31861,
		31862,
		31863,
		31864,
		31865,
		31874,
		31875,
		31876,
		31877,
		31879,
		31880,
		31881,
		31900,
		31905,
		31915,
		31921,
		31922,
		31924,
		31933,
		31934,
		31938,
		31944,
		31946,
		31959,
		31960,
		31961,
		31962,
		31963,
		31964,
		31965,
		31966,
		31967,
		31968,
		31969,
		31970,
		31971,
		400056,
		400057,
		400100,
		400148,
		400205,
		400206,
		400207,
		400208,
		400209,
		400210,
		400211,
		400212,
		400258,
		400327,
		400427,
		400767,
		410030,
		410031,
		410032,
		410033,
		410034,
		410035,
		410036,
		410037,
		410038,
		410039,
		410040,
		410041,
		410042,
		410043,
		410044,
		410045,
		410049,
		410062,
		410111,
		410112,
		410113,
		410114,
		410115,
		410116,
		410117,
		410118,
		410122,
		410170,
		410220,
		410278,
		410297,
		410320,
		410353,
		410371,
		410384,
		410430,
		410456,
		410457,
		420014,
		420025,
		420027,
		420033,
		420034,
		420035,
		420036,
		420037,
		420038,
		420039,
		420040,
		420041,
		420042,
		420043,
		420048,
		420050,
		420057,
		420058,
		420059,
		420060,
		420061,
		420062,
		420067,
		420072,
		420079,
		420082,
		420084,
		420085,
		420086,
		420091,
		420092,
		420104,
		420107,
		420111,
		420113,
		420114,
		420115,
		420116,
		420117,
		420118,
		420119,
		420120,
		420121,
		420122,
		420123,
		420124,
		420125,
		420126,
		420127,
		420128,
		420133,
		420140,
		420150,
		420156,
		420161,
		420162,
		420170,
		420172,
		420191,
		420197,
		420201,
		420204,
		420207,
		420208,
		420218,
		420221,
		420224,
		420233,
		420241,
		420255,
		420264,
		420273,
		420274,
		420275,
		420276,
		420277,
		420278,
		420279,
		420280,
		420281,
		420282,
		420283,
		420284,
		420285,
		420286,
		420287,
		420288,
		420289,
		420290,
		420291,
		420292,
		420293,
		420294,
		420295,
		420296,
		420297,
		420298,
		420299,
		420300,
		420307,
		420317,
		420321,
		420325,
		420333,
		420341,
		420345,
		420346,
		420353,
		420360,
		420366,
		420376,
		420377,
		420383,
		420393,
		420394,
		420395,
		420396,
		420397,
		420398,
		420399,
		420400,
		420401,
		420402,
		420403,
		420404,
		420405,
		420406,
		420407,
		420408,
		420409,
		420410,
		420411,
		420412,
		420413,
		420414,
		420415,
		420416,
		420426,
		420433,
		420434,
		420440,
		420448,
		420449,
		420499,
		420500,
		420514,
		420515,
		420524,
		420525,
		420553,
		420554,
		420570,
		420571,
		420575,
		480271,
		480272,
		480273,
		480274,
		490242
	};
	return hairstyles.count(nameid) > 0;
}

// -------------------------------------------------------------
//  CATEGORISATION
//
//  Reçoit le SOURCE item (original) pour le tri.
//  Scrolls a priorité absolue sur toute autre catégorie.
// -------------------------------------------------------------
static CashCategory classify_item(const std::shared_ptr<item_data>& source_item,
	bool is_pomme)
{
	// Scrolls : priorité absolue - BMP manquant
	if (is_pomme)
		return CAT_SCROLLS;

	uint32 equip = source_item->equip;
	uint16 look = source_item->look;

	// Garment (costume ou non) -> Consumables (Wings)
	if (equip & (EQP_GARMENT | EQP_COSTUME_GARMENT))
		return CAT_CONSUMABLES;

	// Détecter les slots head présents (supporte source costume ET non-costume)
	bool has_top = (equip & (EQP_HEAD_TOP | EQP_COSTUME_HEAD_TOP)) != 0;
	bool has_mid = (equip & (EQP_HEAD_MID | EQP_COSTUME_HEAD_MID)) != 0;
	bool has_low = (equip & (EQP_HEAD_LOW | EQP_COSTUME_HEAD_LOW)) != 0;

	int slot_count = (has_top ? 1 : 0) + (has_mid ? 1 : 0) + (has_low ? 1 : 0);

	// Multi-slots (combos) -> Permanent
	if (slot_count > 1)
		return CAT_PERMANENT;

	// Hateffect (view=0) -> Consumables (fusionné avec garments)
	if (look == 0)
		return CAT_CONSUMABLES;

	// Coiffures identifiées manuellement -> Other
	if (is_hairstyle_item(source_item->nameid))
		return CAT_OTHER;

	// Mid seul -> Limited
	if (has_mid)
		return CAT_LIMITED;

	// Low seul -> Rental
	if (has_low)
		return CAT_RENTAL;

	// Top seul -> tri par view ID
	//   view > 1646 = nouveaux sprites (étendus) -> New
	//   view <= 1646 = sprites originaux         -> Hot
	if (has_top) {
		if (look > 1646) return CAT_NEW;
		return CAT_HOT;
	}

	return CAT_CONSUMABLES;
}

// -------------------------------------------------------------
//  FONCTION PRINCIPALE
// -------------------------------------------------------------
void generate_item_cash_yaml()
{
	// map<categorie, map<nameid_costume, aegisname_costume>>
	// std::map trie automatiquement par nameid -> ordre chronologique
	// Tri par (view_id, nameid) pour regrouper les apparences similaires
	std::map<int, std::map<std::pair<uint16, t_itemid>, std::string>> buckets;

	std::unordered_set<t_itemid>* blacklist = get_blacklist();
	std::unordered_set<t_itemid>* pommes = get_pommes();

	// Pré-construire l'index costume
	get_costume_index();

	// Éviter les doublons : un même costume peut être atteint via
	// plusieurs non-costumes différents (même view, même slot)
	std::unordered_set<t_itemid> already_added;
	std::unordered_set<uint16> seen_other_views;  // dédup View ID pour CAT_OTHER

	uint32 total_ok = 0;
	uint32 n_blacklist = 0;
	uint32 n_excluded = 0;
	uint32 n_pommes = 0;
	uint32 n_substituted = 0;
	uint32 n_no_costume = 0;

	for (auto it = item_db.begin(); it != item_db.end(); ++it) {
		const std::shared_ptr<item_data>& item = it->second;
		if (!item) continue;

		uint32 equip = item->equip;

		// -- Filtre : uniquement hats et garments -------------------------
		bool is_hat = (equip & (
			EQP_HEAD_TOP | EQP_HEAD_MID | EQP_HEAD_LOW |
			EQP_COSTUME_HEAD_TOP | EQP_COSTUME_HEAD_MID | EQP_COSTUME_HEAD_LOW |
			EQP_COSTUME_GARMENT | EQP_GARMENT)) != 0;
		if (!is_hat) continue;

		// -- Nom valide ---------------------------------------------------
		const std::string& name = item->name;
		if (name.empty() || name == "Unknown Item")
			continue;
		if (name.find("TEST") != std::string::npos ||
			name.find("DUMMY") != std::string::npos ||
			name.find("NPC") != std::string::npos)
			continue;

		// -- Blacklist ----------------------------------------------------
		if (blacklist->count(item->nameid)) {
			n_blacklist++;
			continue;
		}

		// -- Validation look ----------------------------------------------
		if (!look_is_valid(item)) {
			n_excluded++;
			continue;
		}

		// -----------------------------------------------------------------
		//  SUBSTITUTION : non-costume -> costume équivalent
		//
		//  source_item = item original -> utilisé pour classify_item
		//  effective_item = costume    -> utilisé pour le bucket (ID + nom)
		// -----------------------------------------------------------------
		bool is_costume = (equip & (EQP_COSTUME_HEAD_TOP | EQP_COSTUME_HEAD_MID |
			EQP_COSTUME_HEAD_LOW | EQP_COSTUME_GARMENT)) != 0;

		const std::shared_ptr<item_data>& source_item = item;
		std::shared_ptr<item_data> costume_item;
		const std::shared_ptr<item_data>* effective_item = &item;

		if (!is_costume) {
			costume_item = find_costume_equivalent(item);
			if (!costume_item) {
				// Pas de costume disponible -> exclu du shop
				n_no_costume++;
				continue;
			}
			effective_item = &costume_item;
			n_substituted++;
		}

		// -- Pomme : vérifier sur l'original ET sur le costume -----------
		// La liste pommes est mixte (IDs originaux + IDs costumes directs)
		bool is_pomme = pommes->count(source_item->nameid) > 0 ||
			pommes->count((*effective_item)->nameid) > 0;
		if (is_pomme) n_pommes++;

		// -- Déduplication ------------------------------------------------
		t_itemid effective_id = (*effective_item)->nameid;
		if (already_added.count(effective_id))
			continue;
		already_added.insert(effective_id);

		// -- Catégoriser sur SOURCE, écrire EFFECTIVE ---------------------
		CashCategory cat = classify_item(source_item, is_pomme);

		// -- Déduplication View ID pour CAT_OTHER (coiffures) -------------
		// Un seul item par View ID dans Other pour éviter les doublons visuels
		if (cat == CAT_OTHER) {
			uint16 vid = (*effective_item)->look;
			if (seen_other_views.count(vid))
				continue;
			seen_other_views.insert(vid);
		}
		buckets[static_cast<int>(cat)][{(*effective_item)->look, effective_id}] = (*effective_item)->name;
		total_ok++;
	}

	// -- Ecriture YAML ----------------------------------------------------
	std::ofstream file(ITEM_CASH_OUTPUT);
	if (!file.is_open()) {
		ShowError("CashShop: impossible d'ouvrir '%s'.\n", ITEM_CASH_OUTPUT);
		return;
	}

	file << "Header:\n";
	file << "  Type: ITEM_CASH_DB\n";
	file << "  Version: 1\n\n";
	file << "Body:\n";

	for (int c = 0; c < CAT_COUNT; ++c) {
		auto& items = buckets[c];
		if (items.empty()) continue;
		file << "  - Tab: " << category_tab_name[c] << "\n";
		file << "    Items:\n";
		for (const auto& kv : items) {
			file << "      - Item: " << kv.second << "\n";
			file << "        Price: " << CASH_PRICE << "\n";
		}
		file << "\n";
	}

	file.close();

	ShowStatus("CashShop: YAML genere - %u items total\n"
		"  New(top>1646) | Hot(top<=1646) | Limited(mid) | Rental(low)\n"
		"  Permanent(combos) | Consumables(garment) | Other(hateffect) | Scrolls(pommes: %u)\n"
		"  (%u blacklistes | %u look invalide"
		" | %u substitues | %u sans costume exclus).\n",
		total_ok, n_pommes,
		n_blacklist, n_excluded, n_substituted, n_no_costume);
}



#if PACKETVER_SUPPORTS_SALES
struct sale_item_db sale_items;
#endif

extern char sales_table[32];

const std::string CashShopDatabase::getDefaultLocation() {
	return std::string(db_path) + "/import/item_cash.yml";
}

uint64 CashShopDatabase::parseBodyNode(const ryml::NodeRef& node) {
	std::string name;

	if (!this->asString(node, "Tab", name)) {
		return 0;
	}

	std::string tab_constant = "CASHSHOP_TAB_" + name;
	int64 constant;

	if (!script_get_constant(tab_constant.c_str(), &constant)) {
		this->invalidWarning(node["Tab"], "Invalid tab %s, skipping.\n", tab_constant.c_str());
		return 0;
	}

	if (constant < CASHSHOP_TAB_NEW || constant >= CASHSHOP_TAB_MAX) {
		this->invalidWarning(node["Tab"], "Tab %" PRId64 " is out of range, skipping.\n", constant);
		return 0;
	}

	e_cash_shop_tab tab = static_cast<e_cash_shop_tab>(constant);

	std::shared_ptr<s_cash_item_tab> entry = this->find(static_cast<uint16>(tab));
	bool exists = entry != nullptr;

	if (!exists) {
		if (!this->nodesExist(node, { "Items" })) {
			return 0;
		}

		entry = std::make_shared<s_cash_item_tab>();
		entry->tab = tab;
	}

	for (const ryml::NodeRef& it : node["Items"]) {
		std::string item_name;

		if (!this->asString(it, "Item", item_name)) {
			return 0;
		}

		std::shared_ptr<item_data> item = item_db.search_aegisname(item_name.c_str());

		if (item == nullptr) {
			this->invalidWarning(it["Item"], "Cash item %s does not exist, skipping.\n", item_name.c_str());
			continue;
		}

		std::shared_ptr<s_cash_item> cash_item = nullptr;
		bool cash_item_exists = false;

		for (std::shared_ptr<s_cash_item> cash_it : entry->items) {
			if (cash_it->nameid == item->nameid) {
				cash_item = cash_it;
				cash_item_exists = true;
				break;
			}
		}

		if (!cash_item_exists) {
			cash_item = std::make_shared<s_cash_item>();
			cash_item->nameid = item->nameid;
		}

		uint32 price;

		if (!this->asUInt32(it, "Price", price)) {
			return 0;
		}

		if (price == 0) {
			this->invalidWarning(it["Price"], "Price has to be greater than zero.");
			return 0;
		}

		if (price > MAX_CASHPOINT) {
			this->invalidWarning(it["Price"], "Price has to be lower than MAX_CASHPOINT(%d).", MAX_CASHPOINT);
			return 0;
		}

		cash_item->price = price;

		if (!cash_item_exists) {
			entry->items.push_back(cash_item);
		}
	}

	if (!exists) {
		this->put(static_cast<uint16>(tab), entry);
	}

	return 1;
}

std::shared_ptr<s_cash_item> CashShopDatabase::findItemInTab(e_cash_shop_tab tab, t_itemid nameid) {
	std::shared_ptr<s_cash_item_tab> cash_tab = this->find(static_cast<uint16>(tab));

	if (cash_tab == nullptr) {
		return nullptr;
	}

	for (std::shared_ptr<s_cash_item> cash_it : cash_tab->items) {
		if (cash_it->nameid == nameid) {
			return cash_it;
		}
	}

	return nullptr;
}

CashShopDatabase cash_shop_db;

#if PACKETVER_SUPPORTS_SALES
static bool sale_parse_dbrow(char* fields[], int32 columns, int32 current) {
	t_itemid nameid = strtoul(fields[0], nullptr, 10);
	int32 start = atoi(fields[1]), end = atoi(fields[2]), amount = atoi(fields[3]);
	time_t now = time(nullptr);
	struct sale_item_data* sale_item = nullptr;

	if (!item_db.exists(nameid)) {
		ShowWarning("sale_parse_dbrow: Invalid ID %u in line '%d', skipping...\n", nameid, current);
		return false;
	}

	// Check if the item exists in the sales tab
	if (cash_shop_db.findItemInTab(CASHSHOP_TAB_SALE, nameid) == nullptr) {
		ShowWarning("sale_parse_dbrow: ID %u is not registered in the Sale tab in line '%d', skipping...\n", nameid, current);
		return false;
	}

	// Check if the end is after the start
	if (start >= end) {
		ShowWarning("sale_parse_dbrow: Sale for item %u was ignored, because the timespan was not correct.\n", nameid);
		return false;
	}

	// Check if it is already in the past
	if (end < now) {
		ShowWarning("sale_parse_dbrow: An outdated sale for item %u was ignored.\n", nameid);
		return false;
	}

	// Check if there is already an entry
	sale_item = sale_find_item(nameid, false);

	if (sale_item == nullptr) {
		RECREATE(sale_items.item, struct sale_item_data*, ++sale_items.count);
		CREATE(sale_items.item[sale_items.count - 1], struct sale_item_data, 1);
		sale_item = sale_items.item[sale_items.count - 1];
	}

	sale_item->nameid = nameid;
	sale_item->start = start;
	sale_item->end = end;
	sale_item->amount = amount;
	sale_item->timer_start = INVALID_TIMER;
	sale_item->timer_end = INVALID_TIMER;

	return true;
}

static void sale_read_db_sql(void) {
	uint32 lines = 0, count = 0;

	if (SQL_ERROR == Sql_Query(mmysql_handle, "SELECT `nameid`, UNIX_TIMESTAMP(`start`), UNIX_TIMESTAMP(`end`), `amount` FROM `%s` WHERE `end` > now()", sales_table)) {
		Sql_ShowDebug(mmysql_handle);
		return;
	}

	while (SQL_SUCCESS == Sql_NextRow(mmysql_handle)) {
		char* str[4];
		char dummy[256] = "";
		int32 i;

		lines++;

		for (i = 0; i < 4; i++) {
			Sql_GetData(mmysql_handle, i, &str[i], nullptr);

			if (str[i] == nullptr) {
				str[i] = dummy;
			}
		}

		if (!sale_parse_dbrow(str, 4, lines)) {
			ShowError("sale_read_db_sql: Cannot process table '%s' at line '%d', skipping...\n", sales_table, lines);
			continue;
		}

		count++;
	}

	Sql_FreeResult(mmysql_handle);

	ShowStatus("Done reading '" CL_WHITE "%u" CL_RESET "' entries in '" CL_WHITE "%s" CL_RESET "'.\n", count, sales_table);
}

static TIMER_FUNC(sale_end_timer) {
	struct sale_item_data* sale_item = (struct sale_item_data*)data;

	// Remove the timer so the sale end is not sent out again
	delete_timer(sale_item->timer_end, sale_end_timer);
	sale_item->timer_end = INVALID_TIMER;

	clif_sale_end(sale_item, nullptr, ALL_CLIENT);

	sale_remove_item(sale_item->nameid);

	return 1;
}

static TIMER_FUNC(sale_start_timer) {
	struct sale_item_data* sale_item = (struct sale_item_data*)data;

	clif_sale_start(sale_item, nullptr, ALL_CLIENT);
	clif_sale_amount(sale_item, nullptr, ALL_CLIENT);

	// Clear the start timer
	if (sale_item->timer_start != INVALID_TIMER) {
		delete_timer(sale_item->timer_start, sale_start_timer);
		sale_item->timer_start = INVALID_TIMER;
	}

	// Init sale end
	sale_item->timer_end = add_timer(gettick() + (uint32)(sale_item->end - time(nullptr)) * 1000, sale_end_timer, 0, (intptr_t)sale_item);

	return 1;
}

enum e_sale_add_result sale_add_item(t_itemid nameid, int32 count, time_t from, time_t to) {
	// Check if the item exists in the sales tab
	if (cash_shop_db.findItemInTab(CASHSHOP_TAB_SALE, nameid) == nullptr) {
		return SALE_ADD_FAILED;
	}

	// Adding a sale in the past is not possible
	if (from < time(nullptr)) {
		return SALE_ADD_FAILED;
	}

	// The end has to be after the start
	if (from >= to) {
		return SALE_ADD_FAILED;
	}

	// Amount has to be positive - this should be limited from the client too
	if (count == 0) {
		return SALE_ADD_FAILED;
	}

	// Check if a sale of this item already exists
	if (sale_find_item(nameid, false)) {
		return SALE_ADD_DUPLICATE;
	}

	if (SQL_ERROR == Sql_Query(mmysql_handle, "INSERT INTO `%s`(`nameid`,`start`,`end`,`amount`) VALUES ( '%u', FROM_UNIXTIME(%d), FROM_UNIXTIME(%d), '%d' )", sales_table, nameid, (uint32)from, (uint32)to, count)) {
		Sql_ShowDebug(mmysql_handle);
		return SALE_ADD_FAILED;
	}

	RECREATE(sale_items.item, struct sale_item_data*, ++sale_items.count);
	CREATE(sale_items.item[sale_items.count - 1], struct sale_item_data, 1);
	struct sale_item_data* sale_item = sale_items.item[sale_items.count - 1];

	sale_item->nameid = nameid;
	sale_item->start = from;
	sale_item->end = to;
	sale_item->amount = count;
	sale_item->timer_start = add_timer(gettick() + (uint32)(from - time(nullptr)) * 1000, sale_start_timer, 0, (intptr_t)sale_item);
	sale_item->timer_end = INVALID_TIMER;

	return SALE_ADD_SUCCESS;
}

bool sale_remove_item(t_itemid nameid) {
	struct sale_item_data* sale_item;
	int32 i;

	// Check if there is an entry for this item id
	sale_item = sale_find_item(nameid, false);

	if (sale_item == nullptr) {
		return false;
	}

	// Delete it from the database
	if (SQL_ERROR == Sql_Query(mmysql_handle, "DELETE FROM `%s` WHERE `nameid` = '%u'", sales_table, nameid)) {
		Sql_ShowDebug(mmysql_handle);
		return false;
	}

	if (sale_item->timer_start != INVALID_TIMER) {
		delete_timer(sale_item->timer_start, sale_start_timer);
		sale_item->timer_start = INVALID_TIMER;
	}

	// Check if the sale is currently running
	if (sale_item->timer_end != INVALID_TIMER) {
		delete_timer(sale_item->timer_end, sale_end_timer);
		sale_item->timer_end = INVALID_TIMER;

		// Notify all clients that the sale has ended
		clif_sale_end(sale_item, nullptr, ALL_CLIENT);
	}

	// Find the original pointer in the array
	ARR_FIND(0, sale_items.count, i, sale_items.item[i] == sale_item);

	// Is there still any entry left?
	if (--sale_items.count > 0) {
		// fill the hole by moving the rest
		for (; i < sale_items.count; i++) {
			memcpy(sale_items.item[i], sale_items.item[i + 1], sizeof(struct sale_item_data));
		}

		aFree(sale_items.item[i]);

		RECREATE(sale_items.item, struct sale_item_data*, sale_items.count);
	}
	else {
		aFree(sale_items.item[0]);
		aFree(sale_items.item);
		sale_items.item = nullptr;
	}

	return true;
}

struct sale_item_data* sale_find_item(t_itemid nameid, bool onsale) {
	int32 i;
	struct sale_item_data* sale_item;
	time_t now = time(nullptr);

	ARR_FIND(0, sale_items.count, i, sale_items.item[i]->nameid == nameid);

	// No item with the specified item id was found
	if (i == sale_items.count) {
		return nullptr;
	}

	sale_item = sale_items.item[i];

	// No need to check any further
	if (!onsale) {
		return sale_item;
	}

	// The sale is in the future
	if (sale_items.item[i]->start > now) {
		return nullptr;
	}

	// The sale was in the past
	if (sale_items.item[i]->end < now) {
		return nullptr;
	}

	// The amount has been used up already
	if (sale_items.item[i]->amount == 0) {
		return nullptr;
	}

	// Return the sale item
	return sale_items.item[i];
}

void sale_notify_login(map_session_data* sd) {
	int32 i;

	for (i = 0; i < sale_items.count; i++) {
		if (sale_items.item[i]->timer_end != INVALID_TIMER) {
			clif_sale_start(sale_items.item[i], sd, SELF);
			clif_sale_amount(sale_items.item[i], sd, SELF);
		}
	}
}
#endif




static void cashshop_read_db(void) {
	cash_shop_db.load();

#if PACKETVER_SUPPORTS_SALES
	int32 i;
	time_t now = time(nullptr);

	sale_read_db_sql();

	// Clean outdated sales
	if (SQL_ERROR == Sql_Query(mmysql_handle, "DELETE FROM `%s` WHERE `end` < FROM_UNIXTIME(%d)", sales_table, (uint32)now)) {
		Sql_ShowDebug(mmysql_handle);
	}

	// Init next sale start, if there is any
	for (i = 0; i < sale_items.count; i++) {
		struct sale_item_data* it = sale_items.item[i];

		if (it->start > now) {
			it->timer_start = add_timer(gettick() + (uint32)(it->start - time(nullptr)) * 1000, sale_start_timer, 0, (intptr_t)it);
		}
		else {
			sale_start_timer(0, gettick(), 0, (intptr_t)it);
		}
	}
#endif
}

/** Attempts to purchase a cashshop item from the list.
 * Checks if the transaction is valid and if the user has enough inventory space to receive the item.
 * If yes, take cashpoints and give items; else return clif_error.
 * @param sd Player that request to buy item(s)
 * @param kafrapoints
 * @param n Count of item list
 * @param item_list Array of item ID
 * @return true: success, false: fail
 */
bool cashshop_buylist(map_session_data* sd, uint32 kafrapoints, int32 n, const PACKET_CZ_SE_PC_BUY_CASHITEM_LIST_sub* item_list) {
	uint32 totalcash = 0;
	uint32 totalweight = 0;
	int32 i, new_;

	if (sd == nullptr || item_list == nullptr) {
		clif_cashshop_result(sd, 0, CASHSHOP_RESULT_ERROR_UNKNOWN);
		return false;
	}
	else if (sd->state.trading) {
		clif_cashshop_result(sd, 0, CASHSHOP_RESULT_ERROR_PC_STATE);
		return false;
	}

	new_ = 0;

	for (i = 0; i < n; ++i) {
		t_itemid nameid = item_list[i].itemId;
		uint32 quantity = item_list[i].amount;
		uint16 tab = item_list[i].tab;

		if (tab >= CASHSHOP_TAB_MAX) {
			clif_cashshop_result(sd, nameid, CASHSHOP_RESULT_ERROR_UNKNOWN);
			return false;
		}

		std::shared_ptr<s_cash_item> cash_item = cash_shop_db.findItemInTab(static_cast<e_cash_shop_tab>(tab), nameid);

		if (cash_item == nullptr) {
			clif_cashshop_result(sd, nameid, CASHSHOP_RESULT_ERROR_UNKONWN_ITEM);
			return false;
		}


		std::shared_ptr<item_data> id = item_db.find(nameid);

		if (quantity > 99) {
			// Client blocks buying more than 99 items of the same type at the same time, this means someone forged a packet with a higher quantity
			clif_cashshop_result(sd, nameid, CASHSHOP_RESULT_ERROR_UNKNOWN);
			return false;
		}

		if (tab == CASHSHOP_TAB_SALE) {
#if PACKETVER_SUPPORTS_SALES
			struct sale_item_data* sale = sale_find_item(nameid, true);

			if (sale == nullptr) {
				// Client tried to buy an item from sale that was not even on sale
				clif_cashshop_result(sd, nameid, CASHSHOP_RESULT_ERROR_UNKNOWN);
				return false;
			}

			if (sale->amount < quantity) {
				// Client tried to buy a higher quantity than is available
				clif_cashshop_result(sd, nameid, CASHSHOP_RESULT_ERROR_UNKNOWN);
				// Maybe he did not get refreshed in time -> do it now
				clif_sale_amount(sale, sd, SELF);
				return false;
			}
#else
			clif_cashshop_result(sd, nameid, CASHSHOP_RESULT_ERROR_UNKNOWN);
			return false;
#endif
		}

		switch (pc_checkadditem(sd, nameid, quantity)) {
		case CHKADDITEM_EXIST:
			break;

		case CHKADDITEM_NEW:
			new_ += id->inventorySlotNeeded(quantity);
			break;

		case CHKADDITEM_OVERAMOUNT:
			clif_cashshop_result(sd, nameid, CASHSHOP_RESULT_ERROR_OVER_PRODUCT_TOTAL_CNT);
			return false;
		}

		totalcash += cash_item->price * quantity;
		totalweight += itemdb_weight(nameid) * quantity;
	}

	if ((totalweight + sd->weight) > sd->max_weight) {
		clif_cashshop_result(sd, 0, CASHSHOP_RESULT_ERROR_INVENTORY_WEIGHT);
		return false;
	}
	else if (pc_inventoryblank(sd) < new_) {
		clif_cashshop_result(sd, 0, CASHSHOP_RESULT_ERROR_INVENTORY_ITEMCNT);
		return false;
	}

	if (pc_paycash(sd, totalcash, kafrapoints, LOG_TYPE_CASH) <= 0) {
		clif_cashshop_result(sd, 0, CASHSHOP_RESULT_ERROR_SHORTTAGE_CASH);
		return false;
	}

	for (i = 0; i < n; ++i) {
		t_itemid nameid = item_list[i].itemId;
		uint32 quantity = item_list[i].amount;
#if PACKETVER_SUPPORTS_SALES
		uint16 tab = item_list[i].tab;
#endif
		struct item_data* id = itemdb_search(nameid);

		if (!id)
			continue;

		uint16 get_amt = quantity;

		if (id->flag.guid || !itemdb_isstackable2(id))
			get_amt = 1;

#if PACKETVER_SUPPORTS_SALES
		struct sale_item_data* sale = nullptr;

		if (tab == CASHSHOP_TAB_SALE) {
			sale = sale_find_item(nameid, true);

			if (sale == nullptr) {
				// Client tried to buy an item from sale that was not even on sale
				clif_cashshop_result(sd, nameid, CASHSHOP_RESULT_ERROR_UNKNOWN);
				return false;
			}

			if (sale->amount < quantity) {
				// Client tried to buy a higher quantity than is available
				clif_cashshop_result(sd, nameid, CASHSHOP_RESULT_ERROR_UNKNOWN);
				// Maybe he did not get refreshed in time -> do it now
				clif_sale_amount(sale, sd, SELF);
				return false;
			}
		}
#endif

		for (uint32 j = 0; j < quantity; j += get_amt) {
			if (!pet_create_egg(sd, nameid)) {
				struct item item_tmp = { 0 };

				item_tmp.nameid = nameid;
				item_tmp.identify = 1;

				switch (pc_additem(sd, &item_tmp, get_amt, LOG_TYPE_CASH)) {
				case ADDITEM_OVERWEIGHT:
					clif_cashshop_result(sd, nameid, CASHSHOP_RESULT_ERROR_INVENTORY_WEIGHT);
					return false;
				case ADDITEM_OVERITEM:
					clif_cashshop_result(sd, nameid, CASHSHOP_RESULT_ERROR_INVENTORY_ITEMCNT);
					return false;
				case ADDITEM_OVERAMOUNT:
					clif_cashshop_result(sd, nameid, CASHSHOP_RESULT_ERROR_OVER_PRODUCT_TOTAL_CNT);
					return false;
				case ADDITEM_STACKLIMIT:
					clif_cashshop_result(sd, nameid, CASHSHOP_RESULT_ERROR_RUNE_OVERCOUNT);
					return false;
				}
			}

			clif_cashshop_result(sd, nameid, CASHSHOP_RESULT_SUCCESS);

#if PACKETVER_SUPPORTS_SALES
			if (tab == CASHSHOP_TAB_SALE) {
				uint32 new_amount = sale->amount - get_amt;

				if (new_amount == 0) {
					sale_remove_item(sale->nameid);
				}
				else {
					if (SQL_ERROR == Sql_Query(mmysql_handle, "UPDATE `%s` SET `amount` = '%d' WHERE `nameid` = '%u'", sales_table, new_amount, nameid)) {
						Sql_ShowDebug(mmysql_handle);
					}

					sale->amount = new_amount;

					clif_sale_amount(sale, nullptr, ALL_CLIENT);
				}
			}
#endif
		}
	}

	return true;
}

/*
 * Reloads cashshop database by destroying it and reading it again.
 */
void cashshop_reloaddb(void) {
	do_final_cashshop();
	do_init_cashshop();
}

/*
 * Destroys cashshop class.
 * Closes all and cleanup.
 */
void do_final_cashshop(void) {
	cash_shop_db.clear();

#if PACKETVER_SUPPORTS_SALES
	if (sale_items.count > 0) {
		for (int32 i = 0; i < sale_items.count; i++) {
			struct sale_item_data* it = sale_items.item[i];

			if (it->timer_start != INVALID_TIMER) {
				delete_timer(it->timer_start, sale_start_timer);
				it->timer_start = INVALID_TIMER;
			}

			if (it->timer_end != INVALID_TIMER) {
				delete_timer(it->timer_end, sale_end_timer);
				it->timer_end = INVALID_TIMER;
			}

			aFree(it);
		}

		aFree(sale_items.item);

		sale_items.item = nullptr;
		sale_items.count = 0;
	}
#endif
}

/*
 * Initializes cashshop class.
 */
void do_init_cashshop(void) {
	cash_shop_db.load();
}
