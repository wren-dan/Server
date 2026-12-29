#ifndef CODE_LOOT_H
#define CODE_LOOT_H

#include <list>
#include <string>
#include "types.h"

struct LootItem {
	uint32  item_id;
	int16   equip_slot;
	int8    charges;
	// HEROIC_PHASE4: provenance flag -- set only for ordinary, non-global
	// loot-table selection (NPC::AddLootDropTable reached via AddLootTable with
	// is_global = false, including the unrestricted/limited branches and
	// multiplier copies, and preserved by MoveItemToGeneralInventory). Every
	// other producer (hand-ins, scripted/direct AddItem, quest/pet loot,
	// merchants, trading restocks) keeps the default 0. Declared here to fill
	// the existing trailing alignment padding after `charges`, so the struct
	// stays 16 bytes, trivially copyable and layout-compatible with the
	// CharacterCorpseEntry items[] buffer (asserted below).
	uint8   from_loot_table;
	uint16  lootslot;
	uint8   min_level;
	uint8   max_level;
	uint8   quest;
	uint8   pet;
	bool    forced;
	// HEROIC_PHASE2B: stored item tier for player corpse entries (raw uint8,
	// EQ::ItemTier values; see common/item_tier.h). Must be zero for every
	// ordinary producer (NPC loot, legacy rows, pre-migration corpses) so they
	// behave exactly as before. Producers that do not zero-initialize the
	// struct must zero this field explicitly (zone/loot.cpp, Corpse::AddItem).
	// Appended after `forced`: the struct keeps its 16-byte size (the field
	// fills existing trailing padding) and stays trivially copyable, so the
	// CharacterCorpseEntry items[] buffer layout is unchanged.
	uint8   item_tier;
};

typedef std::list<LootItem*> LootItems;

// HEROIC_PHASE4: the struct must stay 16 bytes -- the CharacterCorpseEntry
// items[] buffer and its raw memcpy copies (Corpse::Save /
// LoadCharacterCorpseEntity) are layout-pinned by sizeof(LootItem).
static_assert(sizeof(LootItem) == 16, "LootItem must remain 16 bytes (corpse buffer layout)");

#endif
