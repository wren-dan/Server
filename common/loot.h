#ifndef CODE_LOOT_H
#define CODE_LOOT_H

#include <list>
#include <string>
#include "types.h"

struct LootItem {
	uint32  item_id;
	int16   equip_slot;
	int8    charges;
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

#endif
