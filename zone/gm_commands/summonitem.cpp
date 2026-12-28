#include "../client.h"
#include "../tierprobe.h"

#include <cstdio>
#include <cstring>
#include <memory>

// ---------------------------------------------------------------------------
// HEROIC_PHASE2A: tierprobe for item 5500.
//
// Creates independently named/damaged instances of base item 5500 to test
// whether an unmodified Mac client can display, move and equip three variants
// of the same item ID. GM-only, fixed table, operates only on the invoking
// GM. Item creation goes through the shared tierprobe helper in ../tierprobe.h
// (CreateTierprobeItem), which delegates to the single authoritative
// implementation (SharedDatabase::CreateTieredItem) also used by inventory
// reconstruction and the tier-aware item link inspection in client_packet.cpp.
// Only Name and Damage are changed; Delay is copied from the base definition.
// The stored tier is persisted in character_inventory.item_tier (Phase 2A),
// so tiered items survive zoning, relog, banking and server restarts.
// ---------------------------------------------------------------------------
namespace {

	constexpr const char *tierprobe_base_name = "Short Sword of the Ykesha";

	// Maps the GM command's mode token to a tier. Names and damage live in the
	// common tier table (see common/item_tier.h), not repeated here.
	struct TierprobeMode {
		const char *mode;
		ItemTier tier;
	};

	// Delay is intentionally not varied: the base definition (delay 24) is copied as-is.
	const TierprobeMode tierprobe_modes[] = {
		{ "normal",    ItemTier::Normal },
		{ "heroic",    ItemTier::Heroic },
		{ "legendary", ItemTier::Legendary },
	};

	// Display name for a stored numeric tier value. Unrecognized values are
	// shown as "Unknown" (never silently normalized; the stored value is
	// preserved by the load/save paths and reported as-is).
	const char *tierprobe_tier_name(uint32 item_id, uint8 tier_value)
	{
		const auto tier = static_cast<EQ::ItemTier>(tier_value);
		const char *name = EQ::ItemTierName(item_id, tier);
		return name ? name : "Unknown";
	}

	// Report one matching instance found in a top-level slot, including the
	// controlled base-damage computation for equipped weapons. The client is
	// passed as a valid defender; GetBaseDamage dereferences it, so it must
	// never be null. No damage is dealt.
	void tierprobe_report_slot(Client *c, EQ::ItemInstance *inst, int16 slot, const char *label, int &matches)
	{
		const EQ::ItemData *item = inst->GetItem();
		if (!item || item->ID != tierprobe_item_id) {
			return;
		}

		++matches;
		const uint8 tier_value = inst->GetItemTier();
		c->Message(
			Chat::White,
			"tierprobe: slot %d (%s), ID %u, serial %d, stored tier %u (%s), name '%s', damage %u, delay %u.",
			static_cast<int>(slot),
			label,
			item->ID,
			inst->GetSerialNumber(),
			static_cast<unsigned>(tier_value),
			tierprobe_tier_name(item->ID, tier_value),
			item->Name,
			static_cast<unsigned>(item->Damage),
			static_cast<unsigned>(item->Delay)
		);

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
	void tierprobe_report_bag_slot(Client *c, EQ::ItemInstance *inst, int16 parent_slot, const char *parent_label, uint8 bag_idx, int &matches)
	{
		const EQ::ItemData *item = inst->GetItem();
		if (!item || item->ID != tierprobe_item_id) {
			return;
		}

		++matches;
		const uint8 tier_value = inst->GetItemTier();
		c->Message(
			Chat::White,
			"tierprobe: slot %d (%s), bag slot %u, ID %u, serial %d, stored tier %u (%s), name '%s', damage %u, delay %u.",
			static_cast<int>(parent_slot),
			parent_label,
			static_cast<unsigned>(bag_idx),
			item->ID,
			inst->GetSerialNumber(),
			static_cast<unsigned>(tier_value),
			tierprobe_tier_name(item->ID, tier_value),
			item->Name,
			static_cast<unsigned>(item->Damage),
			static_cast<unsigned>(item->Delay)
		);
	}

	// Scan the contents of one bag for matching items. Nested bags are scanned
	// too; depth guards against pathological nesting.
	void tierprobe_scan_bag(Client *c, EQ::ItemInstance *bag, int16 parent_slot, const char *parent_label, int &matches, int depth)
	{
		if (!bag || depth > 4) {
			return;
		}

		for (uint8 idx = EQ::invbag::SLOT_BEGIN; idx <= EQ::invbag::SLOT_END; ++idx) {
			EQ::ItemInstance *sub = bag->GetItem(idx);
			if (!sub) {
				continue;
			}

			tierprobe_report_bag_slot(c, sub, parent_slot, parent_label, idx, matches);

			if (sub->IsClassBag()) {
				tierprobe_scan_bag(c, sub, parent_slot, parent_label, matches, depth + 1);
			}
		}
	}

	// Scan one top-level slot (and its bag contents, if it holds a bag).
	void tierprobe_scan_slot(Client *c, EQ::InventoryProfile &inv, int16 slot, const char *label, int &matches)
	{
		EQ::ItemInstance *inst = inv.GetItem(slot);
		if (!inst) {
			return;
		}

		tierprobe_report_slot(c, inst, slot, label, matches);

		if (inst->IsClassBag() && EQ::InventoryProfile::SupportsContainers(slot)) {
			tierprobe_scan_bag(c, inst, slot, label, matches, 0);
		}
	}

	// Read-only slot report for the probe weapon. Covers top-level slots,
	// equipped slots, bank slots, the cursor queue and bag contents.
	void tierprobe_show(Client *c)
	{
		const EQ::ItemData *base = database.GetItem(tierprobe_item_id);
		if (!base) {
			c->Message(Chat::Red, "tierprobe: item %u does not exist in the database.", tierprobe_item_id);
			return;
		}

		c->Message(
			Chat::White,
			"tierprobe base: item %u, name '%s', damage %u, delay %u.",
			tierprobe_item_id,
			base->Name,
			static_cast<unsigned>(base->Damage),
			static_cast<unsigned>(base->Delay)
		);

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

			tierprobe_report_slot(c, inst, cursor_index == 0 ? EQ::invslot::slotCursor : static_cast<int16>(EQ::invslot::CURSOR_QUEUE_BEGIN + cursor_index), label, matches);

			if (cursor_index == 0 && inst->IsClassBag()) {
				tierprobe_scan_bag(c, inst, EQ::invslot::slotCursor, "cursor", matches, 0);
			}
		}

		// Equipped slots (including primary/secondary, which also report the
		// controlled base-damage computation).
		for (int16 slot = EQ::invslot::EQUIPMENT_BEGIN; slot <= EQ::invslot::EQUIPMENT_END; ++slot) {
			tierprobe_scan_slot(c, inv, slot, EQ::invslot::GetInvSlotName(EQ::invtype::typePossessions, slot), matches);
		}

		// Personal inventory slots and their bag contents.
		for (int16 slot = EQ::invslot::GENERAL_BEGIN; slot <= EQ::invslot::GENERAL_END; ++slot) {
			tierprobe_scan_slot(c, inv, slot, EQ::invslot::GetInvSlotName(EQ::invtype::typePossessions, slot), matches);
		}

		// Bank slots and their bag contents.
		for (int16 slot = EQ::invslot::BANK_BEGIN; slot <= EQ::invslot::BANK_END; ++slot) {
			char label[32];
			std::snprintf(label, sizeof(label), "bank+%d", static_cast<int>(slot - EQ::invslot::BANK_BEGIN));
			tierprobe_scan_slot(c, inv, slot, label, matches);
		}

		if (!matches) {
			c->Message(Chat::White, "tierprobe: no matching items in the checked slots.");
		}
	}

	void tierprobe_create(Client *c, ItemTier tier)
	{
		// Operates only on the invoking GM: all state below belongs to c.

		const EQ::ItemData *base = database.GetItem(tierprobe_item_id);
		if (!base) {
			c->Message(Chat::Red, "tierprobe: item %u does not exist in the database.", tierprobe_item_id);
			return;
		}

		// Verify the live definition against the expected probe base.
		if (strcmp(base->Name, tierprobe_base_name) != 0 ||
			base->Damage != 8 ||
			base->Delay != 24) {
			c->Message(
				Chat::Red,
				"tierprobe: item %u does not match the expected probe base (name '%s', damage %u, delay %u).",
				tierprobe_item_id,
				base->Name,
				static_cast<unsigned>(base->Damage),
				static_cast<unsigned>(base->Delay)
			);
			return;
		}

		// Reject stacked or charge-based definitions. ItemQuantityType() alone is
		// not sufficient: it reports Quantity_Normal for stackable lore items with
		// MaxCharges == 1 (see ZoneDatabase::ItemQuantityType), so check IsStackable()
		// and MaxCharges explicitly as well.
		if (base->IsStackable() || base->MaxCharges > 0 ||
			database.ItemQuantityType(static_cast<int16>(tierprobe_item_id)) != EQ::item::Quantity_Normal) {
			c->Message(Chat::Red, "tierprobe: item %u is stacked or charge-based; probe refused.", tierprobe_item_id);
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
			c->Message(Chat::Red, "tierprobe: a lore conflict exists for item %u; probe refused.", tierprobe_item_id);
			return;
		}

		// Build the tiered instance with the shared helper. It copies the base
		// definition by value, applies the tier name/damage and returns an
		// independently owned instance; the database definition and shared
		// memory are never modified.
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
		if (strcmp(stored_item->Name, inst->GetItem()->Name) != 0) {
			c->Message(Chat::Red, "tierprobe: readback name mismatch (created '%s', stored '%s').", inst->GetItem()->Name, stored_item->Name);
			mismatch = true;
		}
		if (stored_item->Damage != inst->GetItem()->Damage) {
			c->Message(Chat::Red, "tierprobe: readback damage mismatch (created %u, stored %u).", inst->GetItem()->Damage, stored_item->Damage);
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

		// Clickable link generated from the stored instance; do not recreate by ID.
		EQ::SayLinkEngine linker;
		linker.SetLinkType(EQ::saylink::SayLinkItemInst);
		linker.SetItemInst(stored);

		const std::string &item_link = linker.GenerateLink();

		// Consolidated report: created instance ID, serial, stored name, stored
		// damage, stored delay, cursor slot and the discrepancy flag, plus the link.
		c->Message(
			Chat::White,
			"tierprobe: created item %u (serial %d) as '%s', damage %u, delay %u, cursor slot %d, discrepancies: %s. Link: %s",
			stored_item->ID,
			stored->GetSerialNumber(),
			stored_item->Name,
			static_cast<unsigned>(stored_item->Damage),
			static_cast<unsigned>(stored_item->Delay),
			static_cast<int>(EQ::invslot::slotCursor),
			mismatch ? "yes" : "none",
			item_link.c_str()
		);
	}

} // namespace

void command_summonitem(Client *c, const Seperator *sep)
{
	// HEROIC_PHASE1 diagnostic: exact subcommand, handled before the existing
	// link and numeric parsing so no probe invocation can fall through.
	// Seperator stores the command name in arg[0] and the arguments in
	// arg[1..argnum]; the final unquoted token is written to arg[argnum]
	// WITHOUT incrementing argnum. So "#summonitem tierprobe normal" yields
	// argnum == 2 (mode in arg[2]), a bare "#summonitem tierprobe" yields
	// argnum == 1, and an extra token yields argnum == 3. A valid probe has
	// exactly argnum == 2.
	if (sep->argnum >= 1 && strcmp(sep->arg[1], "tierprobe") == 0) {
		// Command permissions can be configured, so require QuestMaster here too.
		if (c->Admin() < AccountStatus::QuestMaster) {
			c->Message(Chat::Red, "tierprobe: your status is not high enough to use this command.");
			return;
		}

		// Exactly two arguments ("tierprobe" + mode). argnum == 1 is the bare
		// command and argnum > 2 means extra tokens; reject both without creating.
		if (sep->argnum != 2) {
			c->Message(Chat::White, "Usage: #summonitem tierprobe [normal|heroic|legendary|show]");
			return;
		}

		if (strcmp(sep->arg[2], "show") == 0) {
			tierprobe_show(c);
			return;
		}

		for (const auto &m : tierprobe_modes) {
			if (strcmp(sep->arg[2], m.mode) == 0) {
				tierprobe_create(c, m.tier);
				return;
			}
		}

		c->Message(Chat::White, "Usage: #summonitem tierprobe [normal|heroic|legendary|show]");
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

