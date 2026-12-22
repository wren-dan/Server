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

#include "invocations.h"

#include "../common/classes.h"

#include <cctype>

const InvocationDefinition invocation_definitions[] = {
	{
		InvocationEmpower, "empower", "Empower",
		"Damage and healing effects increased 40% (including damage over time), at the cost of 20% more mana.",
		{ Class::Cleric, Class::Druid, Class::Enchanter, Class::Magician, Class::Necromancer, Class::Shaman, Class::Wizard },
		7,
		40,   // damage
		40,   // healing
		20,   // mana cost
		0,    // cast time reduction
		0,    // resist adjust
		0     // mana regen
	},
	{
		InvocationArcaneMastery, "arcanemastery", "Arcane Mastery",
		"Spell cast times reduced 50%.",
		{ Class::Enchanter, Class::Magician, Class::Necromancer, Class::ShadowKnight, Class::Wizard },
		5,
		0,    // damage
		0,    // healing
		0,    // mana cost
		50,   // cast time reduction
		0,    // resist adjust
		0     // mana regen
	},
	{
		InvocationOverchannel, "overchannel", "Overchannel",
		"Offensive spells have a -150 resist adjust.",
		{ Class::Bard, Class::Beastlord, Class::Paladin, Class::Cleric, Class::Druid, Class::Enchanter, Class::Magician, Class::Necromancer, Class::Ranger, Class::ShadowKnight, Class::Shaman, Class::Wizard },
		12,
		0,    // damage
		0,    // healing
		0,    // mana cost
		0,    // cast time reduction
		-150, // resist adjust
		0     // mana regen
	},
	{
		InvocationRecovery, "recovery", "Recovery",
		"You regenerate mana twice as fast and spells have a 10% reduced mana cost.",
		{ Class::Bard, Class::Beastlord, Class::Paladin, Class::Cleric, Class::Druid, Class::Enchanter, Class::Magician, Class::Necromancer, Class::Ranger, Class::ShadowKnight, Class::Shaman, Class::Wizard },
		12,
		0,    // damage
		0,    // healing
		-10,  // mana cost
		0,    // cast time reduction
		0,    // resist adjust
		100   // mana regen
	},
};

const int invocation_definition_count = static_cast<int>(sizeof(invocation_definitions) / sizeof(invocation_definitions[0]));

const InvocationDefinition *GetInvocationDefinition(uint8 id)
{
	for (int i = 0; i < invocation_definition_count; ++i) {
		if (invocation_definitions[i].id == id)
			return &invocation_definitions[i];
	}
	return nullptr;
}

static std::string NormalizeInvocationName(const std::string &in)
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

const InvocationDefinition *GetInvocationDefinitionByName(const std::string &name)
{
	std::string norm = NormalizeInvocationName(name);
	if (norm.empty())
		return nullptr;
	for (int i = 0; i < invocation_definition_count; ++i) {
		if (norm == NormalizeInvocationName(invocation_definitions[i].name))
			return &invocation_definitions[i];
	}
	return nullptr;
}

bool IsInvocationAllowedForClass(const InvocationDefinition *invocation, uint8 class_id)
{
	if (!invocation)
		return false;
	// An empty class list means the invocation is available to every class.
	if (invocation->allowed_class_count == 0)
		return true;
	for (uint8 i = 0; i < invocation->allowed_class_count; ++i) {
		if (invocation->allowed_classes[i] == class_id)
			return true;
	}
	return false;
}

// ---------------------------------------------------------------------------
// Pure invocation effect helpers (no Client/server state, unit-testable)
// ---------------------------------------------------------------------------

int32 InvocationDamagePct(uint8 invocation_id)
{
	const InvocationDefinition *invocation = GetInvocationDefinition(invocation_id);
	return invocation ? invocation->damage_pct : 0;
}

int32 InvocationHealingPct(uint8 invocation_id)
{
	const InvocationDefinition *invocation = GetInvocationDefinition(invocation_id);
	return invocation ? invocation->healing_pct : 0;
}

int32 InvocationManaCostPct(uint8 invocation_id)
{
	const InvocationDefinition *invocation = GetInvocationDefinition(invocation_id);
	return invocation ? invocation->mana_cost_pct : 0;
}

int32 InvocationCastTimeReductionPct(uint8 invocation_id)
{
	const InvocationDefinition *invocation = GetInvocationDefinition(invocation_id);
	return invocation ? invocation->cast_time_reduction_pct : 0;
}

int32 InvocationResistAdjust(uint8 invocation_id)
{
	const InvocationDefinition *invocation = GetInvocationDefinition(invocation_id);
	return invocation ? invocation->resist_adjust : 0;
}

int32 InvocationManaRegenPct(uint8 invocation_id)
{
	const InvocationDefinition *invocation = GetInvocationDefinition(invocation_id);
	return invocation ? invocation->mana_regen_pct : 0;
}