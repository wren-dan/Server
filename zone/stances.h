/*	EQEMu: Everquest Server Emulator
	Copyright (C) 2001-2022 EQEMu Development Team (http://eqemu.org)

	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; version 2 of the License.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program; if not, write to the Free Software
	Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA 02111-1307 USA
*/
#ifndef STANCES_H
#define STANCES_H

#include "../common/types.h"
#include "../common/skills.h"

#include <string>

// Stance identifiers. 0 means no stance active.
enum StanceId : uint8 {
	StanceNone       = 0,
	StanceBalanced   = 1,
	StanceOffensive  = 2,
	StanceDefensive  = 3,
	StanceMageHunter = 4,
	StanceRanged     = 5,
	StanceEvasive    = 6,
};

// Data-driven definition of a stance. All modifiers are expressed as
// whole percentages so they can be applied with integer math at the
// combat hook sites (e.g. 10 == 10%).
struct StanceDefinition {
	uint8 id;
	const char *name;            // canonical lowercase key used by #stance
	const char *display_name;    // human readable name for messages
	const char *description;     // shown by #stance list / #stance help

	// Classes allowed to use this stance (Class:: ids from common/classes.h).
	uint8 allowed_classes[8];
	uint8 allowed_class_count;

	// Incoming damage reduction, by damage category (percent).
	int32 incoming_reduction_all_pct;      // applies to every incoming damage type
	int32 incoming_reduction_melee_pct;    // melee weapon attacks
	int32 incoming_reduction_spell_pct;    // direct damage spells / dots
	int32 incoming_reduction_physical_pct; // any non-spell damage (melee + ranged + etc.)

	// Offensive / defensive modifiers (percent).
	int32 hit_chance_pct;               // bonus to the attacker's chance to hit
	int32 hp_regen_pct;                 // bonus to health regeneration
	int32 outgoing_melee_damage_pct;    // bonus to outgoing melee damage
	int32 outgoing_range_damage_pct;    // bonus to outgoing ranged (archery/throwing) damage

	// Chance (percent) to completely evade an incoming attack. An evaded
	// attack deals no damage and is treated as a dodge. Only physical
	// attacks (melee/ranged/special) can be evaded; 0 = never evades.
	int32 incoming_evade_chance_pct;
};

extern const StanceDefinition stance_definitions[];
extern const int stance_definition_count;

// Lookups. GetStanceDefinitionByName normalizes the input (case-insensitive,
// ignores spaces/hyphens) so "mage-Hunter", "mage hunter" and "magehunter"
// all resolve to the same stance. Returns nullptr when unknown.
const StanceDefinition *GetStanceDefinition(uint8 id);
const StanceDefinition *GetStanceDefinitionByName(const std::string &name);
// Returns true when class_id may use the stance. An empty class list
// (allowed_class_count == 0) means the stance is available to every class.
bool IsStanceAllowedForClass(const StanceDefinition *stance, uint8 class_id);

// Pure stance effect helpers. These take a stance id (StanceNone == no effect)
// and are free of any Client/server state so they can be unit tested. The
// Client::* wrappers in client.cpp call these with the player's active stance.
int32 StanceHitChancePct(uint8 stance_id);
int32 StanceHPRegenPct(uint8 stance_id);
int32 StanceOutgoingDamagePct(uint8 stance_id, EQ::skills::SkillType skill);
int32 StanceIncomingReductionPct(uint8 stance_id, uint16 spell_id, EQ::skills::SkillType attack_skill);
int32 StanceReduceIncomingDamage(int32 damage, uint8 stance_id, uint16 spell_id, EQ::skills::SkillType attack_skill);
int32 StanceEvadeChancePct(uint8 stance_id);

#endif