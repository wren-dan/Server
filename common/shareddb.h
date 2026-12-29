#ifndef SHAREDDB_H_
#define SHAREDDB_H_

#define MAX_ITEM_ID				200000

#include "database.h"
#include "skills.h"
#include "spdat.h"
#include "item_instance.h"
#include "item_tier_loot.h"
#include "fixed_memory_hash_set.h"
#include "fixed_memory_variable_hash_set.h"
#include "say_link.h"
#include "repositories/command_subsettings_repository.h"

#include <list>
#include <memory>
#include <mutex>


struct NPCFactionList;
struct Faction;
namespace EQ {
	struct ItemData;
	class ItemInstance;
	class InventoryProfile;
	class MemoryMappedFile;
}

/*
 * This object is inherited by world and zone's DB object,
 * and is mainly here to facilitate shared memory, and other
 * things which only world and zone need.
 */
class SharedDatabase : public Database {
public:
	SharedDatabase();
	SharedDatabase(const char* host, const char* user, const char* passwd, const char* database,uint32 port);
	virtual ~SharedDatabase();

	/*
	* General Character Related Stuff
	*/
	bool	SetGMSpeed(uint32 account_id, uint8 gmspeed);
	uint8	GetGMSpeed(uint32 account_id);
	bool	SetHideMe(uint32 account_id, uint8 hideme);
	int32	DeleteStalePlayerCorpses();
	bool	GetCommandSettings(std::map<std::string, std::pair<uint8, std::vector<std::string>>>& command_settings);
	bool	UpdateInjectedCommandSettings(const std::vector<std::pair<std::string, uint8>>& injected);
	bool	UpdateOrphanedCommandSettings(const std::vector<std::string>& orphaned);
	bool	GetCommandSubSettings(std::vector<CommandSubsettingsRepository::CommandSubsettings>& command_subsettings);
	uint32	GetTotalTimeEntitledOnAccount(uint32 AccountID);
	bool	SetGMInvul(uint32 account_id, bool gminvul);
	bool	SetGMFlymode(uint32 account_id, uint8 flymode);
	bool	SetGMIgnoreTells(uint32 account_id, uint8 ignoretells);
	void	SetMailKey(int CharID, int IPAddress, int MailKey);
	std::string	GetMailKey(int CharID, bool key_only = false);

	/*
	* Character InventoryProfile
	*/
	bool	SaveInventory(uint32 char_id, const EQ::ItemInstance* inst, int16 slot_id);
	bool    DeleteInventorySlot(uint32 char_id, int16 slot_id);
	bool    UpdateInventorySlot(uint32 char_id, const EQ::ItemInstance* inst, int16 slot_id);
	bool	GetInventory(uint32 char_id, EQ::InventoryProfile* inv);
	bool	GetInventory(uint32 account_id, char* name, EQ::InventoryProfile* inv);
	bool	SetStartingItems(PlayerProfile_Struct* pp, EQ::InventoryProfile* inv, uint32 si_race, uint32 si_class, uint32 si_deity, uint32 si_current_zone, char* si_name, int admin);

	std::string	GetBook(const char *txtfile);

	/*
	* Item Methods
	*/
	EQ::ItemInstance* CreateItem(uint32 item_id, int8 charges=0);
	EQ::ItemInstance* CreateItem(const EQ::ItemData* item, int8 charges=0);
	// tier is the stored item tier (EQ::ItemTier); defaults to Normal so all
	// existing callers keep their exact behavior. See common/item_tier.h.
	EQ::ItemInstance* CreateBaseItem(const EQ::ItemData* item, int8 charges=0, uint8 tier = static_cast<uint8>(EQ::ItemTier::Normal));
	// Canonical tiered-item creation (HEROIC_PHASE2A, generalized in
	// HEROIC_PHASE3): copies the live base definition by value and applies
	// the catalog-driven tier configuration (generated name, deterministic
	// stat scaling, per-item overrides) from common/item_tier.h. The base
	// definition and shared memory are never modified, so repeated
	// reconstruction cannot accumulate bonuses. Normal returns exactly the
	// legacy CreateBaseItem path. Returns nullptr on a null item, a missing
	// catalog/enrollment/definition or a creation failure.
	EQ::ItemInstance* CreateTieredItem(const EQ::ItemData* item, EQ::ItemTier tier, int8 charges=1);

	// HEROIC_PHASE2B: shared tier-aware item reconstruction. Builds an item
	// instance from a stored (base definition, charges, tier) triple. Used by
	// the character inventory loaders and by player corpse item recovery
	// (loot-window preview, pickup, bag contents, corpse-list links).
	//   stored_tier == Normal        -> exact legacy behavior (CreateBaseItem).
	//   supported tier + definition  -> canonical CreateTieredItem reconstruction.
	//   unrecognized tier / failure  -> base stats, stored tier preserved
	//                                  verbatim, logged with `context`.
	// `context` is a short human-readable label for the logs, e.g.
	// "charid 42 inventory slot 5" or "corpse 17 equip slot 3". Stats always
	// come from the original definition; ownership is never derived from a
	// name, link request or serial number. Returns nullptr only if `item` is
	// null (an unrecognized tier still yields a base-stat instance).
	EQ::ItemInstance* ReconstructItem(const EQ::ItemData* item, int8 charges, uint8 stored_tier, const char* context);

	// HEROIC_PHASE3: database-driven item tier catalog. LoadItemTierCatalog
	// bulk-loads item_tiers / item_tier_eligibility / item_tier_modifiers /
	// item_tier_overrides after the base items are available, validates the
	// whole configuration and publishes it atomically; SQL runs outside the
	// shared-memory mutex. On failure nothing is published and the caller
	// logs the specific error (a previously published catalog stays in
	// place). GetItemTierCatalog hands out an immutable shared_ptr copy:
	// the catalog owns all strings and never points into the items mapping,
	// so a remap swap can never expose stale item pointers.
	bool LoadItemTierCatalog();
	std::shared_ptr<const EQ::ItemTierCatalog> GetItemTierCatalog() const;

	// HEROIC_PHASE4: bulk-load the item_tier_loot_rules configuration (zone
	// processes only) after the Phase 3 catalog is ready, validate it fully
	// and publish it atomically. Unlike the catalog, a failure here is NOT
	// fatal: nothing is published, automatic NPC loot tier rolls are disabled
	// for this process and the caller logs the specific error. An empty table
	// is a successful load with no rules (the shipped default -- the rollout is
	// dark until rules are explicitly enabled).
	bool LoadItemTierLootRules();
	std::shared_ptr<const EQ::ItemTierLootRules> GetItemTierLootRules() const;

		// Web Token Verification
		bool VerifyToken(std::string token, int& status);

		/*
		    Shared Memory crap
		*/

		//items
		void GetItemsCount(int32 &item_count, uint32 &max_id);
		void LoadItems(void *data, uint32 size, int32 items, uint32 max_item_id);
		bool LoadItems(const std::string &prefix);
		const EQ::ItemData* IterateItems(uint32* id);
		const EQ::ItemData* GetItem(uint32 id);
		uint32 GetSharedItemsCount() { return m_shared_items_count; }
		uint32 GetItemsCount();

		//spells
		int GetMaxSpellID();
		bool LoadSpells(const std::string &prefix, int32 *records, const SPDat_Spell_Struct **sp);
		void LoadSpells(void *data, int max_spells);
		void LoadDamageShieldTypes(SPDat_Spell_Struct* sp, int32 iMaxSpellID);
		uint32 GetSharedSpellsCount() { return m_shared_spells_count; }
		uint32 GetSpellsCount();

		std::string CreateItemLink(uint32 item_id) {
			EQ::SayLinkEngine linker;
			linker.SetLinkType(EQ::saylink::SayLinkItemData);
			const EQ::ItemData *item = GetItem(item_id);
			linker.SetItemData(item);
			return linker.GenerateLink();
		}

protected:

		std::unique_ptr<EQ::MemoryMappedFile>                   skill_caps_mmf;
		std::unique_ptr<EQ::MemoryMappedFile>                   items_mmf;
		std::unique_ptr<EQ::FixedMemoryHashSet<EQ::ItemData>>   items_hash;
		std::unique_ptr<EQ::MemoryMappedFile>                   faction_mmf;
		std::unique_ptr<EQ::FixedMemoryHashSet<NPCFactionList>> faction_hash;
		std::unique_ptr<EQ::MemoryMappedFile>                   spells_mmf;

public:
		void SetSharedItemsCount(uint32 shared_items_count);
		void SetSharedSpellsCount(uint32 shared_spells_count);
protected:
		uint32 m_shared_items_count = 0;
		uint32 m_shared_spells_count = 0;

		// HEROIC_PHASE3: immutable item tier catalog (see LoadItemTierCatalog).
		// Guarded by m_item_tier_catalog_mutex; readers hold shared_ptr copies
		// that keep a swapped-out catalog alive across a remap.
		mutable std::mutex                           m_item_tier_catalog_mutex;
		std::shared_ptr<const EQ::ItemTierCatalog>   m_item_tier_catalog;

	// HEROIC_PHASE4: immutable NPC loot tier rules (see LoadItemTierLootRules).
	// Guarded by m_item_tier_loot_rules_mutex; readers hold shared_ptr copies.
	mutable std::mutex                           m_item_tier_loot_rules_mutex;
	std::shared_ptr<const EQ::ItemTierLootRules> m_item_tier_loot_rules;
};

#endif /*SHAREDDB_H_*/
