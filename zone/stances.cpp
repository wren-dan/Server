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

#include "../common/features.h"

#include "stances.h"

#include "../common/classes.h"
#include "../common/spdat.h"

#include <cctype>

const StanceDefinition stance_definitions[] = {
	{
		StanceBalanced, "balanced", "Balanced",
		"All incoming damage reduced 10%, chance to hit increased 10%, health regen increased 100%.",
		{ Class::Bard, Class::Beastlord, Class::Monk, Class::Paladin, Class::Ranger, Class::Rogue, Class::ShadowKnight, Class::Warrior },
		8,
		10, 0, 0, 0,   // incoming: all, melee, spell, physical
		10,            // hit chance
		100,           // hp regen
		0, 0           // outgoing melee / range
	},
	{
		StanceOffensive, "offensive", "Offensive",
		"Outgoing melee damage increased 100%, chance to hit increased 25%.",
		{ Class::Bard, Class::Beastlord, Class::Monk, Class::Paladin, Class::Ranger, Class::Rogue, Class::ShadowKnight, Class::Warrior },
		8,
		0, 0, 0, 0,    // incoming: all, melee, spell, physical
		25,            // hit chance
		0,             // hp regen
		100, 0         // outgoing melee / range
	},
	{
		StanceDefensive, "defensive", "Defensive",
		"Incoming melee damage reduced 50%, incoming spell damage reduced 20%.",
		{ Class::Paladin, Class::ShadowKnight, Class::Warrior },
		3,
		0, 50, 20, 0,  // incoming: all, melee, spell, physical
		0, 0,          // hit chance / hp regen
		0, 0           // outgoing melee / range
	},
	{
		StanceMageHunter, "magehunter", "Mage-Hunter",
		"Incoming spell damage reduced 50%, incoming physical damage reduced 20%.",
		{ Class::Paladin, Class::ShadowKnight },
		2,
		0, 0, 50, 20,  // incoming: all, melee, spell, physical
		0, 0,          // hit chance / hp regen
		0, 0           // outgoing melee / range
	},
	{
		StanceRanged, "ranged", "Ranged",
		"Range damage increased 150%, chance to hit increased 25%.",
		{ Class::Monk, Class::Ranger, Class::Rogue },
		3,
		0, 0, 0, 0,    // incoming: all, melee, spell, physical
		25,            // hit chance
		0,             // hp regen
		0, 150         // outgoing melee / range
	},
	{
		StanceEvasive, "evasive", "Evasive",
		"75% chance to evade all incoming attacks.",
		{ Class::Bard, Class::Beastlord, Class::Monk, Class::Ranger, Class::Rogue },
		5,
		0, 0, 0, 0,    // incoming: all, melee, spell, physical
		0, 0,          // hit chance / hp regen
		0, 0,          // outgoing melee / range
		75             // incoming evade chance
	},
};

const int stance_definition_count = static_cast<int>(sizeof(stance_definitions) / sizeof(stance_definitions[0]));

const StanceDefinition *GetStanceDefinition(uint8 id)
{
	for (int i = 0; i < stance_definition_count; ++i) {
		if (stance_definitions[i].id == id)
			return &stance_definitions[i];
	}
	return nullptr;
}

static std::string NormalizeStanceName(const std::string &in)
{
	std::string out;
	out.reserve(in.size());
	for (char ch : in) {
		if (ch == ' ' || ch == '-' || ch == '_' || ch == '\t')
			continue;
		out += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
	}
	return out;
}

const StanceDefinition *GetStanceDefinitionByName(const std::string &name)
{
	std::string norm = NormalizeStanceName(name);
	if (norm.empty())
		return nullptr;
	for (int i = 0; i < stance_definition_count; ++i) {
		if (norm == NormalizeStanceName(stance_definitions[i].name))
			return &stance_definitions[i];
	}
	return nullptr;
}

bool IsStanceAllowedForClass(const StanceDefinition *stance, uint8 class_id)
{
	if (!stance)
		return false;
	// An empty class list means the stance is available to every class.
	if (stance->allowed_class_count == 0)
		return true;
	for (uint8 i = 0; i < stance->allowed_class_count; ++i) {
		if (stance->allowed_classes[i] == class_id)
			return true;
	}
	return false;
}

// ---------------------------------------------------------------------------
// Pure stance effect helpers (no Client/server state, unit-testable)
// ---------------------------------------------------------------------------

int32 StanceHitChancePct(uint8 stance_id)
{
	const StanceDefinition *stance = GetStanceDefinition(stance_id);
	return stance ? stance->hit_chance_pct : 0;
}

int32 StanceHPRegenPct(uint8 stance_id)
{
	const StanceDefinition *stance = GetStanceDefinition(stance_id);
	return stance ? stance->hp_regen_pct : 0;
}

int32 StanceOutgoingDamagePct(uint8 stance_id, EQ::skills::SkillType skill)
{
	const StanceDefinition *stance = GetStanceDefinition(stance_id);
	if (!stance)
		return 0;
	if (EQ::skills::IsMeleeWeaponSkill(skill))
		return stance->outgoing_melee_damage_pct;
	if (skill == EQ::skills::SkillArchery || skill == EQ::skills::SkillThrowing)
		return stance->outgoing_range_damage_pct;
	return 0;
}

int32 StanceIncomingReductionPct(uint8 stance_id, uint16 spell_id, EQ::skills::SkillType attack_skill)
{
	const StanceDefinition *stance = GetStanceDefinition(stance_id);
	if (!stance)
		return 0;

	const bool is_spell = (spell_id != SPELL_UNKNOWN && spell_id != 0);
	const bool is_melee = EQ::skills::IsMeleeWeaponSkill(attack_skill);

	int32 reduction_pct = 0;
	if (is_spell) {
		reduction_pct = stance->incoming_reduction_spell_pct;
		if (reduction_pct == 0)
			reduction_pct = stance->incoming_reduction_all_pct;
	} else {
		if (is_melee)
			reduction_pct = stance->incoming_reduction_melee_pct;
		if (reduction_pct == 0)
			reduction_pct = stance->incoming_reduction_physical_pct;
		if (reduction_pct == 0)
			reduction_pct = stance->incoming_reduction_all_pct;
	}

	return reduction_pct;
}

int32 StanceReduceIncomingDamage(int32 damage, uint8 stance_id, uint16 spell_id, EQ::skills::SkillType attack_skill)
{
	if (damage <= 0 || stance_id == StanceNone)
		return damage;

	const int32 reduction_pct = StanceIncomingReductionPct(stance_id, spell_id, attack_skill);
	if (reduction_pct <= 0)
		return damage;
	if (reduction_pct >= 100)
		return 0;

	return damage - static_cast<int32>(static_cast<int64>(damage) * reduction_pct / 100);
}

int32 StanceEvadeChancePct(uint8 stance_id)
{
	const StanceDefinition *stance = GetStanceDefinition(stance_id);
	return stance ? stance->incoming_evade_chance_pct : 0;
}
