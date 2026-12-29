#include "item_tier_loot.h"

#include "crc32.h"
#include "database.h"

#include <cerrno>
#include <cstdlib>
#include <fmt/format.h>

// HEROIC_PHASE4 implementation: rule validation, the immutable bulk-loaded
// ruleset, the pure draw resolver plumbing and the per-entry roll loop.
// No logging here -- callers (SharedDatabase) log the returned errors.

namespace {

// Parse a SQL integer column value (char* from MySQL) into a range-checked
// int64. Returns false when the text is not a well-formed integer.
// (Same convention as the Phase 3 loader in common/item_tier.cpp.)
bool ParseSqlInt(const char* text, int64& out)
{
	if (!text || !*text) {
		return false;
	}
	char* end = nullptr;
	errno = 0;
	long long value = std::strtoll(text, &end, 10);
	if (errno != 0 || !end || *end != '\0') {
		return false;
	}
	out = static_cast<int64>(value);
	return true;
}

} // namespace

namespace EQ {

bool ValidateItemTierLootRule(
	int64 npc_type_id,
	int64 item_id,
	int64 heroic_bp,
	int64 legendary_bp,
	int64 enabled,
	std::string& error)
{
	if (npc_type_id < 1 || npc_type_id > static_cast<int64>(UINT32_MAX)) {
		error = fmt::format("item_tier_loot_rules: npc_type_id [{}] must be a positive id", npc_type_id);
		return false;
	}
	if (item_id < 1 || item_id > static_cast<int64>(ItemTierLootMaxItemId)) {
		error = fmt::format("item_tier_loot_rules (npc {}): item_id [{}] must be in [1, {}]", npc_type_id, item_id, ItemTierLootMaxItemId);
		return false;
	}
	if (heroic_bp < 0 || heroic_bp > 10000) {
		error = fmt::format("item_tier_loot_rules (npc {} item {}): heroic_bp [{}] must be in [0, 10000]", npc_type_id, item_id, heroic_bp);
		return false;
	}
	if (legendary_bp < 0 || legendary_bp > 10000) {
		error = fmt::format("item_tier_loot_rules (npc {} item {}): legendary_bp [{}] must be in [0, 10000]", npc_type_id, item_id, legendary_bp);
		return false;
	}
	if (heroic_bp + legendary_bp > 10000) {
		error = fmt::format("item_tier_loot_rules (npc {} item {}): heroic_bp + legendary_bp [{}] exceeds 10000", npc_type_id, item_id, heroic_bp + legendary_bp);
		return false;
	}
	if (enabled < 0 || enabled > 1) {
		error = fmt::format("item_tier_loot_rules (npc {} item {}): enabled [{}] must be 0 or 1", npc_type_id, item_id, enabled);
		return false;
	}
	return true;
}

bool ItemTierLootRules::Build(
	const std::vector<ItemTierLootRule>& rules,
	const ItemTierCatalog& catalog,
	std::unique_ptr<ItemTierLootRules>& out,
	std::string& error)
{
	ItemTierLootRules candidate;

	for (const auto& rule : rules) {
		// Defensive revalidation of the typed row (the SQL loader already
		// wide-validated; a programmatically built row must not slip through).
		if (rule.npc_type_id < 1) {
			error = fmt::format("item_tier_loot_rules: npc_type_id [{}] must be a positive id", rule.npc_type_id);
			return false;
		}
		if (rule.item_id < 1 || rule.item_id > ItemTierLootMaxItemId) {
			error = fmt::format("item_tier_loot_rules (npc {}): item_id [{}] must be in [1, {}]", rule.npc_type_id, rule.item_id, ItemTierLootMaxItemId);
			return false;
		}
		if (rule.heroic_bp > 10000 || rule.legendary_bp > 10000 ||
			static_cast<uint64>(rule.heroic_bp) + rule.legendary_bp > 10000) {
			error = fmt::format("item_tier_loot_rules (npc {} item {}): rates [{}/{}] must each be in [0, 10000] and sum to at most 10000",
				rule.npc_type_id, rule.item_id, rule.heroic_bp, rule.legendary_bp);
			return false;
		}

		const auto key = std::make_pair(rule.npc_type_id, rule.item_id);
		if (candidate.m_rules.find(key) != candidate.m_rules.end()) {
			error = fmt::format("item_tier_loot_rules (npc {} item {}): duplicate rule", rule.npc_type_id, rule.item_id);
			return false;
		}

		// Enabled rules must reference items enrolled in the Phase 3 catalog.
		// A defined tier with grants disabled is valid configuration (the
		// grant flags are rechecked at roll time); only enrollment is required
		// here, so disabling new grants never invalidates existing rules.
		if (rule.enabled && !catalog.IsEnrolled(rule.item_id)) {
			error = fmt::format("item_tier_loot_rules (npc {} item {}): enabled rule references item [{}] which is not enrolled in the item tier catalog",
				rule.npc_type_id, rule.item_id, rule.item_id);
			return false;
		}

		candidate.m_rules[key] = rule;
	}

	// Fingerprint over the canonical, key-ordered serialization.
	{
		std::string canonical;
		for (const auto& [key, rule] : candidate.m_rules) {
			canonical += fmt::format("L|{}|{}|{}|{}|{}\n", key.first, key.second, rule.heroic_bp, rule.legendary_bp, rule.enabled ? 1 : 0);
		}
		uint32 crc = CRC32::Generate(reinterpret_cast<const uint8*>(canonical.data()), static_cast<uint32>(canonical.size()));
		candidate.m_fingerprint = fmt::format("{:08X}", crc);
	}

	out = std::move(std::unique_ptr<ItemTierLootRules>(new ItemTierLootRules(std::move(candidate))));
	return true;
}

const ItemTierLootRule* ItemTierLootRules::Find(uint32 npc_type_id, uint32 item_id) const
{
	auto it = m_rules.find(std::make_pair(npc_type_id, item_id));
	return it != m_rules.end() ? &it->second : nullptr;
}

size_t ItemTierLootRules::ActiveCount() const
{
	size_t count = 0;
	for (const auto& [key, rule] : m_rules) {
		if (rule.enabled) {
			++count;
		}
	}
	return count;
}

bool QueryItemTierLootRules(
	Database& db,
	std::vector<ItemTierLootRule>& rules,
	std::string& error)
{
	auto results = db.QueryDatabase(
		"SELECT `npc_type_id`, `item_id`, `heroic_bp`, `legendary_bp`, `enabled` FROM `item_tier_loot_rules` ORDER BY `npc_type_id`, `item_id`");
	if (!results.Success()) {
		error = fmt::format("SELECT from item_tier_loot_rules failed: {} (is the Phase 4 migration applied?)", results.ErrorMessage());
		return false;
	}

	for (auto row = results.begin(); row != results.end(); ++row) {
		int64 npc_type_id = 0;
		int64 item_id = 0;
		int64 heroic_bp = 0;
		int64 legendary_bp = 0;
		int64 enabled = 0;
		if (!ParseSqlInt(row[0], npc_type_id)) {
			error = fmt::format("item_tier_loot_rules: npc_type_id is not a valid integer");
			return false;
		}
		if (!ParseSqlInt(row[1], item_id)) {
			error = fmt::format("item_tier_loot_rules (npc {}): item_id is not a valid integer", npc_type_id);
			return false;
		}
		if (!ParseSqlInt(row[2], heroic_bp)) {
			error = fmt::format("item_tier_loot_rules (npc {} item {}): heroic_bp is not a valid integer", npc_type_id, item_id);
			return false;
		}
		if (!ParseSqlInt(row[3], legendary_bp)) {
			error = fmt::format("item_tier_loot_rules (npc {} item {}): legendary_bp is not a valid integer", npc_type_id, item_id);
			return false;
		}
		if (!ParseSqlInt(row[4], enabled)) {
			error = fmt::format("item_tier_loot_rules (npc {} item {}): enabled is not a valid integer", npc_type_id, item_id);
			return false;
		}

		// Wide-type validation before any narrowing.
		if (!ValidateItemTierLootRule(npc_type_id, item_id, heroic_bp, legendary_bp, enabled, error)) {
			return false;
		}

		ItemTierLootRule parsed;
		parsed.npc_type_id = static_cast<uint32>(npc_type_id);
		parsed.item_id = static_cast<uint32>(item_id);
		parsed.heroic_bp = static_cast<uint32>(heroic_bp);
		parsed.legendary_bp = static_cast<uint32>(legendary_bp);
		parsed.enabled = (enabled != 0);
		rules.push_back(std::move(parsed));
	}

	return true;
}

void RollNpcLootItemTiers(
	LootItems& items,
	uint32 npc_type_id,
	const ItemTierLootRules* rules,
	const ItemTierCatalog* catalog,
	const ItemTierLootDrawProvider& draw,
	const ItemTierLootRollReporter* report)
{
	if (!rules || !catalog || !draw) {
		return;
	}

	for (auto* item : items) {
		// Ineligible entries: never looked up, never drawn, never assigned.
		if (!item) {
			continue;
		}
		if (item->quest || item->pet) {
			continue;
		}
		if (!item->from_loot_table) {
			continue;
		}
		if (item->item_tier != static_cast<uint8>(ItemTier::Normal)) {
			continue;
		}

		const ItemTierLootRule* rule = rules->Find(npc_type_id, item->item_id);
		if (!rule || !rule->enabled) {
			continue;
		}

		ItemTier result = ItemTier::Normal;
		bool has_draw = false;
		uint32 draw_value = 0;
		bool heroic_grants_disabled = false;
		bool legendary_grants_disabled = false;
		bool suppressed = false;

		// Zero-chance rule: the outcome is deterministically Normal, so no
		// gameplay RNG is consumed.
		if (rule->heroic_bp > 0 || rule->legendary_bp > 0) {
			draw_value = draw();
			has_draw = true;
			heroic_grants_disabled = !catalog->AllowsNewGrant(item->item_id, static_cast<uint8>(ItemTier::Heroic));
			legendary_grants_disabled = !catalog->AllowsNewGrant(item->item_id, static_cast<uint8>(ItemTier::Legendary));
			result = ResolveItemTierLootRoll(draw_value, rule->heroic_bp, rule->legendary_bp, !heroic_grants_disabled, !legendary_grants_disabled);
			if (result == ItemTier::Normal) {
				// A drawn tier fell into a suppressed range (never redistributed).
				const bool in_legendary_range = draw_value < rule->legendary_bp;
				const bool in_heroic_range = draw_value >= rule->legendary_bp && draw_value < rule->legendary_bp + rule->heroic_bp;
				suppressed = (in_legendary_range && legendary_grants_disabled) || (in_heroic_range && heroic_grants_disabled);
			}
		}

		// Single assignment point: every outcome, including Normal, lands here
		// exactly once per entry.
		item->item_tier = static_cast<uint8>(result);

		if (report) {
			ItemTierLootRollLog log;
			log.npc_type_id = npc_type_id;
			log.item_id = item->item_id;
			log.heroic_bp = rule->heroic_bp;
			log.legendary_bp = rule->legendary_bp;
			log.has_draw = has_draw;
			log.draw = draw_value;
			log.result = result;
			log.heroic_grants_disabled = heroic_grants_disabled;
			log.legendary_grants_disabled = legendary_grants_disabled;
			log.suppressed = suppressed;
			(*report)(log);
		}
	}
}

} // namespace EQ