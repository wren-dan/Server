#include "../client.h"
#include "../tierprobe.h"

#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <string>

// ---------------------------------------------------------------------------
// HEROIC_PHASE3: tierprobe for enrolled items (legacy default: item 5500).
//
// Tier definitions are database-driven: the catalog built from item_tiers /
// item_tier_eligibility / item_tier_modifiers / item_tier_overrides
// (common/item_tier.h) is the single source of truth. Item creation goes
// through the shared tierprobe helper in ../tierprobe.h (CreateTierprobeItem),
// which delegates to the single authoritative implementation
// (SharedDatabase::CreateTieredItem) also used by inventory reconstruction,
// corpse recovery and the tier-aware item link inspection in client_packet.cpp.
// GM-only, operates only on the invoking GM. The stored tier is persisted in
// character_inventory.item_tier (Phase 2A), so tiered items survive zoning,
// relog, banking and server restarts.
//
// Grammar:
//   #summonitem tierprobe                             -> usage
//   #summonitem tierprobe <mode>                      -> mode, default item
//   #summonitem tierprobe <mode> <item id>            -> mode, explicit item
//   #summonitem tierprobe lootroll <npc type id> <item id>
//                                                     -> read-only effective
//                                                        tier distribution for
//                                                        one loot rule pair
//   modes: normal | heroic | legendary | show | preview
//
// show/preview are display-only and never create items; preview compares
// tiers of a lore item even when the character already owns one. Creation
// (normal/heroic/legendary) keeps the Phase 2A guards: quantity, MinStatus,
// GMFlag, empty cursor and lore conflict, plus catalog enrollment and the
// new-grant flags (which gate NEW grants only -- existing copies are never
// degraded and reconstruction never consults them).
// ---------------------------------------------------------------------------
namespace {

	// Maps the GM command's mode token to a tier. Names and stats come from
	// the loaded catalog (common/item_tier.h), not repeated here.
	struct TierprobeMode {
		const char *mode;
		ItemTier tier;
	};

	// Delay is intentionally not varied by the tier system: it is copied from
	// the base definition (Delay is not part of the fixed stat map).
	const TierprobeMode tierprobe_modes[] = {
		{ "normal",    ItemTier::Normal },
		{ "heroic",    ItemTier::Heroic },
		{ "legendary", ItemTier::Legendary },
	};

	// Display name for a stored numeric tier value. Unrecognized values are
	// shown as "Unknown" (never silently normalized; the stored value is
	// preserved by the load/save paths and reported as-is).
	std::string tierprobe_tier_name(uint32 item_id, uint8 tier_value)
	{
		return TierprobeItemName(item_id, static_cast<EQ::ItemTier>(tier_value));
	}

	// Strict parse of a bounded positive decimal token (digits only, no
	// narrowing wrap, no truncated Seperator view). Used for the lootroll
	// npc_type_id argument; item ids keep the stricter
	// EQ::ParseEnrollableItemId range check.
	bool tierprobe_parse_bounded_id(const char *raw, uint64 max_value, uint32 &out, std::string &error)
	{
		if (!raw || !*raw || strlen(raw) >= 100) {
			error = "id argument is empty or too long";
			return false;
		}
		uint64 value = 0;
		for (const char *p = raw; *p; ++p) {
			if (*p < '0' || *p > '9') {
				error = "id argument must be digits only";
				return false;
			}
			value = value * 10 + static_cast<uint64>(*p - '0');
			if (value > max_value) {
				error = "id argument is out of range";
				return false;
			}
		}
		if (value < 1) {
			error = "id argument must be positive";
			return false;
		}
		out = static_cast<uint32>(value);
		return true;
	}

	// HEROIC_PHASE4: read-only effective-distribution report for one
	// (npc_type_id, item_id) pair. Uses the production resolver over all
	// 10000 draws with the CURRENT catalog grant flags, so suppressed grants
	// are visible. Never spawns items and never consumes gameplay RNG.
	void tierprobe_lootroll(Client *c, uint32 npc_type_id, uint32 item_id)
	{
		const auto rules = database.GetItemTierLootRules();
		if (!rules) {
			c->Message(Chat::White, "tierprobe lootroll: no loot rules are loaded for this process; automatic rolls are disabled.");
			return;
		}

		const EQ::ItemTierLootRule *rule = rules->Find(npc_type_id, item_id);
		if (!rule) {
			c->Message(
				Chat::White,
				"tierprobe lootroll: no rule for NPC type %u / item %u (exact pairs only; no wildcards).",
				npc_type_id,
				item_id
			);
			return;
		}

		c->Message(
			Chat::White,
			"tierprobe lootroll: NPC type %u / item %u: enabled=%s heroic_bp=%u legendary_bp=%u (sum=%u).",
			npc_type_id,
			item_id,
			rule->enabled ? "yes" : "no",
			rule->heroic_bp,
			rule->legendary_bp,
			rule->heroic_bp + rule->legendary_bp
		);

		if (!rule->enabled) {
			c->Message(Chat::White, "tierprobe lootroll: rule is disabled; no rolls occur for this pair.");
			return;
		}

		const auto catalog = database.GetItemTierCatalog();
		if (!catalog) {
			c->Message(Chat::White, "tierprobe lootroll: the item tier catalog is not loaded; rolls cannot be evaluated.");
			return;
		}

		if (!catalog->IsEnrolled(item_id)) {
			c->Message(Chat::White, "tierprobe lootroll: item %u is not enrolled in the item tier catalog; rolls fall to Normal.", item_id);
			return;
		}

		const bool heroic_grant = catalog->AllowsNewGrant(item_id, static_cast<uint8>(EQ::ItemTier::Heroic));
		const bool legendary_grant = catalog->AllowsNewGrant(item_id, static_cast<uint8>(EQ::ItemTier::Legendary));

		// Effective distribution over every draw with the production resolver.
		uint32 counts[3] = { 0, 0, 0 };
		for (uint32 draw = 0; draw < 10000; ++draw) {
			counts[static_cast<unsigned>(EQ::ResolveItemTierLootRoll(draw, rule->heroic_bp, rule->legendary_bp, heroic_grant, legendary_grant))]++;
		}

		// Percentages of 10000 draws at two decimal places: integer division
		// would truncate a single-basis-point rate (0.01%) to a misleading 0%.
		char pct_normal[16] = { 0 };
		char pct_heroic[16] = { 0 };
		char pct_legendary[16] = { 0 };
		std::snprintf(pct_normal, sizeof(pct_normal), "%.2f", counts[0] / 100.0);
		std::snprintf(pct_heroic, sizeof(pct_heroic), "%.2f", counts[1] / 100.0);
		std::snprintf(pct_legendary, sizeof(pct_legendary), "%.2f", counts[2] / 100.0);

		c->Message(
			Chat::White,
			"tierprobe lootroll: grants heroic=%s legendary=%s; distribution of 10000 draws: Normal=%u (%s%%), Heroic=%u (%s%%), Legendary=%u (%s%%).",
				heroic_grant ? "allowed" : "disabled",
				legendary_grant ? "allowed" : "disabled",
			counts[0], pct_normal,
			counts[1], pct_heroic,
			counts[2], pct_legendary
		);

		if (!heroic_grant || !legendary_grant) {
			c->Message(
				Chat::White,
				"tierprobe lootroll: disabled tier probabilities fall to Normal and are never redistributed; new grants are refused while the flags stay off."
			);
		}
	}

	// Compact "relevant effective stats" line: weapon damage/delay plus armor
	// AC/HP/mana. Covers both weapons and armor for the same report.
	std::string tierprobe_stats(const EQ::ItemData *item)
	{
		return fmt::format(
			"damage {}, delay {}, AC {}, HP {}, mana {}",
			static_cast<unsigned>(item->Damage),
			static_cast<unsigned>(item->Delay),
			item->AC,
			item->HP,
			item->Mana
		);
	}

	// Non-zero attribute/save stats as "STR 4, AGI 2, saves MR 3", or an
	// empty string when the item has none.
	std::string tierprobe_attribute_stats(const EQ::ItemData *item)
	{
		struct Field {
			int8 value;
			const char *name;
		};
		const Field attributes[] = {
			{ item->AStr, "STR" }, { item->ASta, "STA" }, { item->AAgi, "AGI" },
			{ item->ADex, "DEX" }, { item->ACha, "CHA" }, { item->AInt, "INT" },
			{ item->AWis, "WIS" },
		};
		const Field saves[] = {
			{ item->MR, "MR" }, { item->FR, "FR" }, { item->CR, "CR" },
			{ item->DR, "DR" }, { item->PR, "PR" },
		};

		std::string out;
		for (const auto &field : attributes) {
			if (field.value != 0) {
				if (!out.empty()) {
					out += ", ";
				}
				out += fmt::format("{} {}", field.name, static_cast<int>(field.value));
			}
		}
		for (const auto &field : saves) {
			if (field.value != 0) {
				if (!out.empty()) {
					out += ", ";
				}
				out += fmt::format("saves {} {}", field.name, static_cast<int>(field.value));
			}
		}
		return out;
	}

	// First mapped-stat mismatch between two definitions, or nullptr when the
	// tier-relevant fields all match. Used by the creation readback.
	const char *tierprobe_stat_mismatch(const EQ::ItemData *a, const EQ::ItemData *b)
	{
		if (strcmp(a->Name, b->Name) != 0) return "name";
		if (a->Damage != b->Damage) return "damage";
		if (a->Delay != b->Delay) return "delay";
		if (a->AC != b->AC) return "AC";
		if (a->HP != b->HP) return "HP";
		if (a->Mana != b->Mana) return "mana";
		if (a->AStr != b->AStr) return "AStr";
		if (a->ASta != b->ASta) return "ASta";
		if (a->AAgi != b->AAgi) return "AAgi";
		if (a->ADex != b->ADex) return "ADex";
		if (a->ACha != b->ACha) return "ACha";
		if (a->AInt != b->AInt) return "AInt";
		if (a->AWis != b->AWis) return "AWis";
		if (a->MR != b->MR) return "MR";
		if (a->FR != b->FR) return "FR";
		if (a->CR != b->CR) return "CR";
		if (a->DR != b->DR) return "DR";
		if (a->PR != b->PR) return "PR";
		return nullptr;
	}

	// Report one matching instance found in a top-level slot, including the
	// controlled base-damage computation for equipped weapons. The client is
	// passed as a valid defender; GetBaseDamage dereferences it, so it must
	// never be null. No damage is dealt.
	void tierprobe_report_slot(Client *c, EQ::ItemInstance *inst, int16 slot, const char *label, uint32 wanted_item_id, int &matches)
	{
		const EQ::ItemData *item = inst->GetItem();
		if (!item || item->ID != wanted_item_id) {
			return;
		}

		++matches;
		const uint8 tier_value = inst->GetItemTier();
		const std::string tier_name = tierprobe_tier_name(item->ID, tier_value);
		c->Message(
			Chat::White,
			"tierprobe: slot %d (%s), ID %u, serial %d, stored tier %u (%s), name '%s', %s.",
			static_cast<int>(slot),
			label,
			item->ID,
			inst->GetSerialNumber(),
			static_cast<unsigned>(tier_value),
			tier_name.c_str(),
			item->Name,
			tierprobe_stats(item).c_str()
		);

		const std::string attributes = tierprobe_attribute_stats(item);
		if (!attributes.empty()) {
			c->Message(
				Chat::White,
				"tierprobe: slot %d (%s) attributes: %s.",
				static_cast<int>(slot),
				label,
				attributes.c_str()
			);
		}

		if (slot == EQ::invslot::slotPrimary || slot == EQ::invslot::slotSecondary) {
			c->Message(
				Chat::White,
				"tierprobe: slot %d (%s) base damage (controlled computation): %d.",
				static_cast<int>(slot),
				label,
				c->GetBaseDamage(c, slot)
			);
		}
	}

	// Report one matching item inside a bag container. Bag contents are stored
	// in character_inventory under CalcSlotId(parent_slot, bag_idx) and are
	// reconstructed with their tier like any other inventory item.
	void tierprobe_report_bag_slot(Client *c, EQ::ItemInstance *inst, int16 parent_slot, const char *parent_label, uint8 bag_idx, uint32 wanted_item_id, int &matches)
	{
		const EQ::ItemData *item = inst->GetItem();
		if (!item || item->ID != wanted_item_id) {
			return;
		}

		++matches;
		const uint8 tier_value = inst->GetItemTier();
		const std::string tier_name = tierprobe_tier_name(item->ID, tier_value);
		c->Message(
			Chat::White,
			"tierprobe: slot %d (%s), bag slot %u, ID %u, serial %d, stored tier %u (%s), name '%s', %s.",
			static_cast<int>(parent_slot),
			parent_label,
			static_cast<unsigned>(bag_idx),
			item->ID,
			inst->GetSerialNumber(),
			static_cast<unsigned>(tier_value),
			tier_name.c_str(),
			item->Name,
			tierprobe_stats(item).c_str()
		);

		const std::string attributes = tierprobe_attribute_stats(item);
		if (!attributes.empty()) {
			c->Message(
				Chat::White,
				"tierprobe: slot %d (%s), bag slot %u attributes: %s.",
				static_cast<int>(parent_slot),
				parent_label,
				static_cast<unsigned>(bag_idx),
				attributes.c_str()
			);
		}
	}

	// Scan the contents of one bag for matching items. Nested bags are scanned
	// too; depth guards against pathological nesting.
	void tierprobe_scan_bag(Client *c, EQ::ItemInstance *bag, int16 parent_slot, const char *parent_label, uint32 wanted_item_id, int &matches, int depth)
	{
		if (!bag || depth > 4) {
			return;
		}

		for (uint8 idx = EQ::invbag::SLOT_BEGIN; idx <= EQ::invbag::SLOT_END; ++idx) {
			EQ::ItemInstance *sub = bag->GetItem(idx);
			if (!sub) {
				continue;
			}

			tierprobe_report_bag_slot(c, sub, parent_slot, parent_label, idx, wanted_item_id, matches);

			if (sub->IsClassBag()) {
				tierprobe_scan_bag(c, sub, parent_slot, parent_label, wanted_item_id, matches, depth + 1);
			}
		}
	}

	// Scan one top-level slot (and its bag contents, if it holds a bag).
	void tierprobe_scan_slot(Client *c, EQ::InventoryProfile &inv, int16 slot, const char *label, uint32 wanted_item_id, int &matches)
	{
		EQ::ItemInstance *inst = inv.GetItem(slot);
		if (!inst) {
			return;
		}

		tierprobe_report_slot(c, inst, slot, label, wanted_item_id, matches);

		if (inst->IsClassBag() && EQ::InventoryProfile::SupportsContainers(slot)) {
			tierprobe_scan_bag(c, inst, slot, label, wanted_item_id, matches, 0);
		}
	}

	// Read-only slot report for the requested item. Covers top-level slots,
	// equipped slots, bank slots, the cursor queue and bag contents.
	void tierprobe_show(Client *c, uint32 item_id)
	{
		const EQ::ItemData *base = database.GetItem(item_id);
		if (!base) {
			c->Message(Chat::Red, "tierprobe: item %u does not exist in the database.", item_id);
			return;
		}

		c->Message(
			Chat::White,
			"tierprobe base: item %u, name '%s', %s.",
			item_id,
			base->Name,
			tierprobe_stats(base).c_str()
		);

		// Enrollment / tier configuration status (display only; show never
		// implies a grant).
		const auto catalog = database.GetItemTierCatalog();
		if (!catalog || !catalog->IsEnrolled(item_id)) {
			c->Message(
				Chat::White,
				"tierprobe: item %u is not enrolled; tier configuration does not apply.",
				item_id
			);
		} else {
			for (uint8 tier_value = 1; tier_value <= 2; ++tier_value) {
				if (!catalog->HasDefinition(item_id, tier_value)) {
					continue;
				}
				std::string tier_name;
				catalog->TryGetTierName(item_id, tier_value, tier_name);
				c->Message(
					Chat::White,
					"tierprobe: item %u tier %u is configured as '%s' (new grants: %s).",
					item_id,
					static_cast<unsigned>(tier_value),
					tier_name.c_str(),
					catalog->AllowsNewGrant(item_id, tier_value) ? "allowed" : "disabled"
				);
			}
		}

		EQ::InventoryProfile &inv = c->GetInv();
		int matches = 0;

		// Cursor queue: the front of the queue is slotCursor; queued items
		// follow (stored under CURSOR_QUEUE_BEGIN..CURSOR_QUEUE_END).
		int cursor_index = 0;
		for (auto it = inv.cursor_cbegin(); it != inv.cursor_cend(); ++it, ++cursor_index) {
			EQ::ItemInstance *inst = *it;
			if (!inst) {
				continue;
			}

			char label[32];
			if (cursor_index == 0) {
				std::snprintf(label, sizeof(label), "%s", "cursor");
			} else {
				std::snprintf(label, sizeof(label), "cursor+%d", cursor_index);
			}

			tierprobe_report_slot(c, inst, cursor_index == 0 ? EQ::invslot::slotCursor : static_cast<int16>(EQ::invslot::CURSOR_QUEUE_BEGIN + cursor_index), label, item_id, matches);

			if (cursor_index == 0 && inst->IsClassBag()) {
				tierprobe_scan_bag(c, inst, EQ::invslot::slotCursor, "cursor", item_id, matches, 0);
			}
		}

		// Equipped slots (including primary/secondary, which also report the
		// controlled base-damage computation).
		for (int16 slot = EQ::invslot::EQUIPMENT_BEGIN; slot <= EQ::invslot::EQUIPMENT_END; ++slot) {
			tierprobe_scan_slot(c, inv, slot, EQ::invslot::GetInvSlotName(EQ::invtype::typePossessions, slot), item_id, matches);
		}

		// Personal inventory slots and their bag contents.
		for (int16 slot = EQ::invslot::GENERAL_BEGIN; slot <= EQ::invslot::GENERAL_END; ++slot) {
			tierprobe_scan_slot(c, inv, slot, EQ::invslot::GetInvSlotName(EQ::invtype::typePossessions, slot), item_id, matches);
		}

		// Bank slots and their bag contents.
		for (int16 slot = EQ::invslot::BANK_BEGIN; slot <= EQ::invslot::BANK_END; ++slot) {
			char label[32];
			std::snprintf(label, sizeof(label), "bank+%d", static_cast<int>(slot - EQ::invslot::BANK_BEGIN));
			tierprobe_scan_slot(c, inv, slot, label, item_id, matches);
		}

		if (!matches) {
			c->Message(Chat::White, "tierprobe: no matching items in the checked slots.");
		}
	}

	// Display-only tier comparison for one item id. Nothing is created and no
	// cursor/lore checks apply, so tiers of a lore item can be compared even
	// when the character already owns one. Uses the production evaluator.
	void tierprobe_preview(Client *c, uint32 item_id)
	{
		const EQ::ItemData *base = database.GetItem(item_id);
		if (!base) {
			c->Message(Chat::Red, "tierprobe: item %u does not exist in the database.", item_id);
			return;
		}

		c->Message(
			Chat::White,
			"tierprobe preview base: item %u, name '%s', %s.",
			item_id,
			base->Name,
			tierprobe_stats(base).c_str()
		);

		const auto catalog = database.GetItemTierCatalog();
		if (!catalog) {
			c->Message(Chat::Red, "tierprobe: item tier catalog not loaded.");
			return;
		}
		if (!catalog->IsEnrolled(item_id)) {
			c->Message(
				Chat::White,
				"tierprobe: item %u is not enrolled; no tier definitions to preview.",
				item_id
			);
			return;
		}

		for (uint8 tier_value = 1; tier_value <= 2; ++tier_value) {
			if (!catalog->HasDefinition(item_id, tier_value)) {
				continue;
			}

			EQ::ItemData variant;
			std::string error;
			if (!EQ::EvaluateItemTier(*catalog, *base, tier_value, variant, error)) {
				c->Message(
					Chat::Red,
					"tierprobe: preview evaluation failed for item %u tier %u: %s.",
					item_id,
					static_cast<unsigned>(tier_value),
					error.c_str()
				);
				continue;
			}

			// Which mapped stats the tier changes vs the base, marking exact
			// overrides. Fixed stat order keeps the report deterministic.
			std::map<EQ::ItemTierStat, int32> overrides;
			catalog->GetOverrides(item_id, tier_value, overrides);

			std::string changed;
			for (size_t i = 0; i < EQ::ItemTierStatCount; ++i) {
				const auto stat = static_cast<EQ::ItemTierStat>(i);
				const int64 base_value = EQ::ReadItemTierStatValue(*base, stat);
				const int64 variant_value = EQ::ReadItemTierStatValue(variant, stat);
				if (base_value == variant_value) {
					continue;
				}
				if (!changed.empty()) {
					changed += ", ";
				}
				changed += fmt::format(
					"{} {} -> {}{}",
					EQ::ItemTierStatName(stat),
					base_value,
					variant_value,
					overrides.count(stat) ? " (override)" : ""
				);
			}
			if (changed.empty()) {
				changed = "no stat changes";
			}

			std::string tier_name;
			catalog->TryGetTierName(item_id, tier_value, tier_name);

			c->Message(
				Chat::White,
				"tierprobe preview: item %u tier %u: name '%s', %s, changed: %s, new grants: %s.",
				item_id,
				static_cast<unsigned>(tier_value),
				tier_name.c_str(),
				tierprobe_stats(&variant).c_str(),
				changed.c_str(),
				catalog->AllowsNewGrant(item_id, tier_value) ? "allowed" : "disabled"
			);
		}
	}

	void tierprobe_create(Client *c, ItemTier tier, uint32 item_id)
	{
		// Operates only on the invoking GM: all state below belongs to c.

		const EQ::ItemData *base = database.GetItem(item_id);
		if (!base) {
			c->Message(Chat::Red, "tierprobe: item %u does not exist in the database.", item_id);
			return;
		}

		const uint8 tier_value = static_cast<uint8>(tier);

		// Catalog enrollment + tier definition + grant flags. Grant flags gate
		// NEW grants only; reconstruction of existing copies never consults
		// them, and a rejected grant never falls back to Normal.
		const auto catalog = database.GetItemTierCatalog();
		if (!catalog) {
			c->Message(Chat::Red, "tierprobe: item tier catalog not loaded.");
			return;
		}
		if (!catalog->HasDefinition(item_id, tier_value)) {
			c->Message(
				Chat::Red,
				"tierprobe: item %u has no tier definition for tier %u; enroll the item (item_tier_eligibility) and define the tier (item_tiers) first.",
				item_id,
				static_cast<unsigned>(tier_value)
			);
			return;
		}
		if (!catalog->AllowsNewGrant(item_id, tier_value)) {
			c->Message(
				Chat::Red,
				"tierprobe: new grants are disabled for item %u tier %u; existing copies are unaffected.",
				item_id,
				static_cast<unsigned>(tier_value)
			);
			return;
		}

		// Reject stacked or charge-based definitions. Catalog enrollment
		// already rejects these; this is the creation-path guard kept from
		// Phase 2A. ItemQuantityType() alone is not sufficient: it reports
		// Quantity_Normal for stackable lore items with MaxCharges == 1 (see
		// ZoneDatabase::ItemQuantityType), so check IsStackable() and
		// MaxCharges explicitly as well.
		if (base->IsStackable() || base->MaxCharges > 0 ||
			database.ItemQuantityType(static_cast<int16>(item_id)) != EQ::item::Quantity_Normal) {
			c->Message(Chat::Red, "tierprobe: item %u is stacked or charge-based; probe refused.", item_id);
			return;
		}

		const uint8 current_status = static_cast<uint8>(c->Admin());

		// Sufficient MinStatus, the same rule as the ordinary summon path.
		if (base->MinStatus > current_status) {
			c->Message(
				Chat::Red,
				"tierprobe: insufficient status to create this item, current status is %d, required status is %d.",
				current_status,
				base->MinStatus
			);
			return;
		}

		// Ordinary GM item restriction.
		if (base->GMFlag == -1 && c->Admin() < RuleI(GM, MinStatusToUseGMItem)) {
			c->Message(Chat::Red, "tierprobe: you are not a GM or do not have the status for a GM-only item.");
			return;
		}

		// The cursor must be empty.
		if (!c->GetInv().CursorEmpty()) {
			c->Message(Chat::Red, "tierprobe: the cursor is not empty. Clear it before retrying.");
			return;
		}

		// Never bypass a lore conflict.
		if (c->CheckLoreConflict(base)) {
			c->Message(Chat::Red, "tierprobe: a lore conflict exists for item %u; probe refused.", item_id);
			return;
		}

		// Build the tiered instance with the shared helper. It copies the base
		// definition by value, applies the catalog configuration to the copy
		// and returns an independently owned instance; the database definition
		// and shared memory are never modified.
		std::unique_ptr<EQ::ItemInstance> inst(CreateTierprobeItem(base, tier));
		if (!inst || !inst->GetItem()) {
			c->Message(Chat::Red, "tierprobe: probe item creation failed.");
			return;
		}

		// PushItemOnCursor clones into inventory, sends a summon packet and saves
		// the cursor. It can return false after insertion: never retry automatically
		// and never send a second summon packet.
		if (!c->PushItemOnCursor(*inst, true)) {
			c->Message(Chat::Red, "Cursor update or save failed. Check cursor before retrying.");
			return;
		}

		// Read back the stored instance and verify it against the created one.
		EQ::ItemInstance *stored = c->GetInv().GetItem(EQ::invslot::slotCursor);
		if (!stored || !stored->GetItem()) {
			c->Message(Chat::Red, "tierprobe: readback failed; no item found on the cursor.");
			return;
		}

		const EQ::ItemData *stored_item = stored->GetItem();
		bool mismatch = false;

		if (stored_item->ID != inst->GetItem()->ID) {
			c->Message(Chat::Red, "tierprobe: readback ID mismatch (created %u, stored %u).", inst->GetItem()->ID, stored_item->ID);
			mismatch = true;
		}
		if (stored->GetSerialNumber() != inst->GetSerialNumber()) {
			c->Message(Chat::Red, "tierprobe: readback serial mismatch (created %d, stored %d).", inst->GetSerialNumber(), stored->GetSerialNumber());
			mismatch = true;
		}
		if (stored->GetItemTier() != inst->GetItemTier()) {
			c->Message(
				Chat::Red,
				"tierprobe: readback tier mismatch (created %u, stored %u).",
				static_cast<unsigned>(inst->GetItemTier()),
				static_cast<unsigned>(stored->GetItemTier())
			);
			mismatch = true;
		}
		const char *stat_mismatch = tierprobe_stat_mismatch(inst->GetItem(), stored_item);
		if (stat_mismatch) {
			c->Message(Chat::Red, "tierprobe: readback stat mismatch (field '%s').", stat_mismatch);
			mismatch = true;
		}

		// Clickable link generated from the stored instance; do not recreate by ID.
		EQ::SayLinkEngine linker;
		linker.SetLinkType(EQ::saylink::SayLinkItemInst);
		linker.SetItemInst(stored);

		const std::string &item_link = linker.GenerateLink();

		// Consolidated report: created instance ID, serial, stored name, stored
		// stats, cursor slot and the discrepancy flag, plus the link.
		c->Message(
			Chat::White,
			"tierprobe: created item %u (serial %d) as '%s', %s, cursor slot %d, discrepancies: %s. Link: %s",
			stored_item->ID,
			stored->GetSerialNumber(),
			stored_item->Name,
			tierprobe_stats(stored_item).c_str(),
			static_cast<int>(EQ::invslot::slotCursor),
			mismatch ? "yes" : "none",
			item_link.c_str()
		);
	}

} // namespace

void command_summonitem(Client *c, const Seperator *sep)
{
	// HEROIC_PHASE3: exact subcommand, handled before the existing
	// link and numeric parsing so no probe invocation can fall through.
	// Seperator stores the command name in arg[0] and the arguments in
	// arg[1..argnum]; the final unquoted token is written to arg[argnum]
	// WITHOUT incrementing argnum. So "#summonitem tierprobe normal" yields
	// argnum == 2 (mode in arg[2]), "#summonitem tierprobe heroic 4309"
	// yields argnum == 3 (mode in arg[2], item id in arg[3]), a bare
	// "#summonitem tierprobe" yields argnum == 1, and more tokens yield
	// argnum > 3.
	if (sep->argnum >= 1 && strcmp(sep->arg[1], "tierprobe") == 0) {
		// Command permissions can be configured, so require QuestMaster here too.
		if (c->Admin() < AccountStatus::QuestMaster) {
			c->Message(Chat::Red, "tierprobe: your status is not high enough to use this command.");
			return;
		}

		// HEROIC_PHASE4: lootroll takes two explicit ids (npc type, item) and is
		// read-only; handle it before the argnum/parse flow below so its
		// four-token shape never falls through to the item-id path.
		//
		// Seperator counts a trailing delimiter as one extra argument and the
		// final unquoted token is written to arg[argnum] WITHOUT incrementing
		// argnum. So the canonical form yields argnum == 4, while a trailing
		// space ("... 5500 ") or a quoted final id ("... \"5500\"") yields
		// argnum == 5 with the item id still in arg[4] and arg[5] empty. Accept
		// both shapes; any other argnum > 4 (a real extra token) is a usage
		// error.
		if (sep->argnum >= 4 && sep->argnum <= 5 && strcmp(sep->arg[2], "lootroll") == 0) {
			if (sep->argnum == 5 && *sep->arg[5] != 0) {
				c->Message(Chat::White, "Usage: #summonitem tierprobe [normal|heroic|legendary|show|preview] [item id] | tierprobe lootroll <npc type id> <item id>");
				return;
			}
			uint32 npc_type_id = 0;
			uint32 item_id = 0;
			std::string id_error;
			if (!tierprobe_parse_bounded_id(sep->arg[3], UINT32_MAX, npc_type_id, id_error)) {
				c->Message(Chat::White, "tierprobe lootroll: %s", id_error.c_str());
				return;
			}
			// Seperator truncates arg[] tokens to its 100-char arglen, so a
			// longer token may be a truncated view of a longer argument (96
			// leading zeros + 55009 cut to 100 chars parses to the enrolled
			// 5500). Reject any token that reached the boundary rather than
			// validate a partial value -- same check as the tierprobe item-id
			// path below.
			if (strlen(sep->arg[4]) >= 100) {
				c->Message(Chat::White, "tierprobe lootroll: item id argument is too long");
				return;
			}
			if (!EQ::ParseEnrollableItemId(sep->arg[4], item_id, id_error)) {
				c->Message(Chat::White, "tierprobe lootroll: %s", id_error.c_str());
				return;
			}
			tierprobe_lootroll(c, npc_type_id, item_id);
			return;
		}

		if (sep->argnum > 3 || sep->argnum < 2) {
			c->Message(Chat::White, "Usage: #summonitem tierprobe [normal|heroic|legendary|show|preview] [item id] | tierprobe lootroll <npc type id> <item id>");
			return;
		}

		// Item id: optional third token; defaults to the legacy probe item.
		uint32 item_id = tierprobe_item_id;
		if (sep->argnum == 3) {
			// Validate Seperator's fully parsed argument (arg[3]), not a raw
			// rescan of the message. Seperator runs with quote handling, so a
			// quoted argument is a single token even when it contains spaces
			// (an unterminated "4309 999 is one argument); rescanning to the
			// next space would wrongly split it and validate only "4309".
			// arg[3] is the complete parsed argument, whitespace inside quotes
			// included.
			//
			// Seperator truncates arg[] tokens to its 100-char arglen (set by
			// command_realdispatch in zone/command.cpp), so a token that
			// reached that boundary may be a truncated view of a longer
			// argument (a 101-digit number cut to 100 digits can parse to a
			// valid id). Reject it rather than validate a partial value.
			const char *raw = sep->arg[3];
			if (strlen(raw) >= 100) {
				c->Message(Chat::White, "tierprobe: item id argument is too long");
				return;
			}
			// Strict parse: Strings::ToUnsignedInt narrows std::stoul to
			// uint32, so an out-of-range token like "4294971605" (== 2^32 +
			// 4309) would silently wrap to a different, enrolled item. Require
			// a complete positive integer within the enrollable range before
			// any narrowing.
			std::string id_error;
			if (!EQ::ParseEnrollableItemId(raw, item_id, id_error)) {
				c->Message(Chat::White, "tierprobe: %s", id_error.c_str());
				return;
			}
		}

		const char *mode = sep->arg[2];
		if (strcmp(mode, "show") == 0) {
			tierprobe_show(c, item_id);
			return;
		}
		if (strcmp(mode, "preview") == 0) {
			tierprobe_preview(c, item_id);
			return;
		}

		for (const auto &m : tierprobe_modes) {
			if (strcmp(mode, m.mode) == 0) {
				tierprobe_create(c, m.tier, item_id);
				return;
			}
		}

		c->Message(Chat::White, "Usage: #summonitem tierprobe [normal|heroic|legendary|show|preview] [item id] | tierprobe lootroll <npc type id> <item id>");
		return;
	}

	uint32       item_id    = 0;
	int16        charges    = 0;
	const uint16 arguments  = sep->argnum;
	std::string  cmd_msg    = sep->msg;
	size_t       link_open  = cmd_msg.find('\x12');
	size_t       link_close = cmd_msg.find_last_of('\x12');

	if (link_open != link_close && (cmd_msg.length() - link_open) > EQ::constants::SAY_LINK_BODY_SIZE) {
		EQ::SayLinkBody_Struct link_body;
		EQ::saylink::DegenerateLinkBody(link_body, cmd_msg.substr(link_open + 1, EQ::constants::SAY_LINK_BODY_SIZE));
		item_id = link_body.item_id;
	}
	else if (!sep->IsNumber(1)) {
		c->Message(Chat::White, "Usage: #summonitem [item id] [charges], charges are optional");
		return;
	}
	else {
		item_id = Strings::ToUnsignedInt(sep->arg[1]);
	}

	if (!item_id) {
		c->Message(Chat::White, "Enter a valid item ID.");
		return;
	}

	uint8       item_status = 0;
	const uint8 current_status = c->Admin();

	const auto *item = database.GetItem(item_id);
	if (!item) {
		c->Message(
			Chat::White,
			fmt::format(
				"Item ID {} does not exist.",
				item_id
			).c_str()
		);
		return;
	}

	item_status = item->MinStatus;

	if (item_status > current_status || (c->Admin() < 80 && item_id == 2661)) {
		c->Message(
			Chat::White,
			fmt::format(
				"Insufficient status to summon this item, current status is {}, required status is {}.",
				current_status,
				item_status
			).c_str()
		);
		return;
	}

	if (arguments < 2 || sep->IsNumber(2)) {
		if(item && database.ItemQuantityType(item_id) == EQ::item::Quantity_Charges) {
			charges = item->MaxCharges;
		}
		else {
			charges = 0;
		}
	}
	else {
		charges = static_cast<int16>(Strings::ToInt(sep->arg[2]));
	}


	c->SummonItem(
		item_id, 
		charges, 
		0, 
		true
	);

	const auto *new_item = database.CreateItem(
		item_id,
		charges
	);

	EQ::SayLinkEngine linker;
	linker.SetLinkType(EQ::saylink::SayLinkItemInst);
	linker.SetItemInst(new_item);

	const std::string &item_link = linker.GenerateLink();

	c->Message(
		Chat::White,
		fmt::format(
			"You have summoned {}.",
			item_link
		).c_str()
	);

	safe_delete(new_item);
}