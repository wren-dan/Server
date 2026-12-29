/*	EQMacEmu: Everquest Server Emulator
	Copyright (C) 2026 EQMacEmu Development Team (http://eqemulator.net)

	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; version 2 of the License.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY except by those people which sell it, which
	are required to give you total support for your newly bought product;
	without even the implied warranty of MERCHANTABILITY or FITNESS FOR
	A PARTICULAR PURPOSE. See the GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program; if not, write to the Free Software
	Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
*/

// ---------------------------------------------------------------------------
// HEROIC_PHASE3: shared test fixtures.
//
// The base definitions mirror the live database rows used by the Phase 3
// acceptance tests (verified against takp-base-12-24-2026.sql), and the seed
// rows mirror utils/sql/git/required/2026_12_28_item_tier_config.sql. The
// catalog is built through the production ItemTierCatalog::Build, so the
// fixtures exercise the real validation and evaluation paths without a
// database. A changed local base definition should produce a clear failure
// here rather than a silent mismatch (the seed-result tests pin the exact
// expected values).
// ---------------------------------------------------------------------------

#ifndef __EQEMU_TESTS_ITEM_TIER_FIXTURE_H
#define __EQEMU_TESTS_ITEM_TIER_FIXTURE_H

#include "../common/item_tier.h"

#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace ItemTierFixture {

// Stand-in for the live shared-memory definition of item 5500
// (Short Sword of the Ykesha): damage 8, delay 24, 1H slash, unlimited use.
// The live dump's raw Stackable_ is 3 (an effect flag), but MaxCharges -1
// keeps the server's IsStackable() false -- the documented fixture warning.
inline EQ::ItemData MakeSwordBase()
{
	EQ::ItemData item{};
	item.ID = 5500;
	std::snprintf(item.Name, sizeof(item.Name), "%s", "Short Sword of the Ykesha");
	std::snprintf(item.Lore, sizeof(item.Lore), "%s", "Short Sword of the Ykesha");
	item.Damage = 8;
	item.Delay = 24;
	item.ItemClass = EQ::item::ItemClassCommon;
	item.ItemType = EQ::item::ItemType1HSlash;
	item.MaxCharges = -1;
	item.Slots = 24576;
	item.Stackable_ = 3;
	return item;
}

// Stand-in for item 4309 (Mithril Breastplate): AC 17, HP 30, AAgility 15,
// lore armor.
inline EQ::ItemData MakeMithrilBreastplateBase()
{
	EQ::ItemData item{};
	item.ID = 4309;
	std::snprintf(item.Name, sizeof(item.Name), "%s", "Mithril Breastplate");
	std::snprintf(item.Lore, sizeof(item.Lore), "%s", "*Mithril Breastplate");
	item.AC = 17;
	item.HP = 30;
	item.AAgi = 15;
	item.ItemClass = EQ::item::ItemClassCommon;
	item.ItemType = EQ::item::ItemTypeArmor;
	item.MaxCharges = 0;
	item.Slots = 131072;
	return item;
}

// Stand-in for item 3151 (Breastplate of Ro): AC 20, AStr 4, lore armor.
// The live dump's raw Stackable_ is 3, but MaxCharges 0 makes the server
// treat it as non-stackable (Quantity_Normal via MaxCharges < 1).
inline EQ::ItemData MakeBreastplateOfRoBase()
{
	EQ::ItemData item{};
	item.ID = 3151;
	std::snprintf(item.Name, sizeof(item.Name), "%s", "Breastplate of Ro");
	std::snprintf(item.Lore, sizeof(item.Lore), "%s", "*Breastplate of Ro");
	item.AC = 20;
	item.AStr = 4;
	item.ItemClass = EQ::item::ItemClassCommon;
	item.ItemType = EQ::item::ItemTypeArmor;
	item.MaxCharges = 0;
	item.Slots = 131072;
	item.Stackable_ = 3;
	return item;
}

// All fixture base definitions, keyed by item id (mirrors the shared items
// mapping the production Build validates against).
inline std::map<uint32, EQ::ItemData> MakeBaseItems()
{
	std::map<uint32, EQ::ItemData> items;
	items[5500] = MakeSwordBase();
	items[4309] = MakeMithrilBreastplateBase();
	items[3151] = MakeBreastplateOfRoBase();
	return items;
}

// Seed rows mirroring the migration's INSERT statements.

inline std::vector<EQ::ItemTierRow> SeedTiers()
{
	return {
		EQ::ItemTierRow{ 1, "Heroic", true },
		EQ::ItemTierRow{ 2, "Legendary", true },
	};
}

inline std::vector<EQ::ItemTierEligibilityRow> SeedEligibility()
{
	return {
		EQ::ItemTierEligibilityRow{ 5500, "weapon", true },
		EQ::ItemTierEligibilityRow{ 4309, "armor", true },
		EQ::ItemTierEligibilityRow{ 3151, "armor", true },
	};
}

inline std::vector<EQ::ItemTierModifierRow> SeedModifiers()
{
	return {
		EQ::ItemTierModifierRow{ "weapon", 1, "Damage", 12500 },
		EQ::ItemTierModifierRow{ "weapon", 2, "Damage", 15000 },
		EQ::ItemTierModifierRow{ "armor",  1, "AC",     12500 },
		EQ::ItemTierModifierRow{ "armor",  2, "AC",     15000 },
		EQ::ItemTierModifierRow{ "armor",  1, "HP",     15000 },
		EQ::ItemTierModifierRow{ "armor",  2, "HP",     20000 },
		EQ::ItemTierModifierRow{ "armor",  1, "AStr",   12500 },
		EQ::ItemTierModifierRow{ "armor",  2, "AStr",   15000 },
	};
}

inline std::vector<EQ::ItemTierOverrideRow> SeedOverrides()
{
	return {
		EQ::ItemTierOverrideRow{ 3151, 2, "AStr", 7 },
	};
}

// Builds a catalog from caller-provided rows over the given base items.
// Returns nullptr and fills error when the production Build rejects the
// configuration (invalid-configuration tests assert on this).
inline std::unique_ptr<EQ::ItemTierCatalog> MakeCatalog(
	const std::vector<EQ::ItemTierRow>& tiers,
	const std::vector<EQ::ItemTierEligibilityRow>& eligibility,
	const std::vector<EQ::ItemTierModifierRow>& modifiers,
	const std::vector<EQ::ItemTierOverrideRow>& overrides,
	const std::map<uint32, EQ::ItemData>& items,
	std::string& error)
{
	EQ::ItemTierItemLookup lookup = [&items](uint32 item_id) -> const EQ::ItemData* {
		auto it = items.find(item_id);
		return it != items.end() ? &it->second : nullptr;
	};

	std::unique_ptr<EQ::ItemTierCatalog> catalog;
	if (!EQ::ItemTierCatalog::Build(tiers, eligibility, modifiers, overrides, lookup, catalog, error)) {
		return nullptr;
	}
	return catalog;
}

// Builds the seeded fixture catalog. A fixture that fails to build is a test
// bug, not a server condition: report it loudly instead of silently weakening
// every downstream assertion.
inline std::unique_ptr<EQ::ItemTierCatalog> MakeSeedCatalogChecked()
{
	std::string error;
	auto catalog = MakeCatalog(SeedTiers(), SeedEligibility(), SeedModifiers(), SeedOverrides(), MakeBaseItems(), error);
	if (!catalog) {
		std::fprintf(stderr, "ITEM TIER FIXTURE: seed catalog build failed: %s\n", error.c_str());
		std::abort();
	}
	return catalog;
}

} // namespace ItemTierFixture

#endif // __EQEMU_TESTS_ITEM_TIER_FIXTURE_H