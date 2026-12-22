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
#ifndef INVOCATIONS_H
#define INVOCATIONS_H

#include "../common/types.h"

#include <string>

// Invocation identifiers. 0 means no invocation active. An invocation is
// independent of the stance system: a player may have one stance and one
// invocation active at the same time.
enum InvocationId : uint8 {
	InvocationNone         = 0,
	InvocationEmpower      = 1,
	InvocationArcaneMastery = 2,
	InvocationOverchannel  = 3,
	InvocationRecovery     = 4,
};

// Data-driven definition of an invocation. Most modifiers are expressed as
// whole percentages so they can be applied with integer math at the effect
// hook sites (e.g. 40 == +40%); the resist adjust is a flat value.
struct InvocationDefinition {
	uint8 id;
	const char *name;            // canonical lowercase key used by #invocation
	const char *display_name;    // human readable name for messages
	const char *description;     // shown by #invocation list / #invocation help

	// Classes allowed to use this invocation (Class:: ids from common/classes.h).
	uint8 allowed_classes[16];
	uint8 allowed_class_count;

	// Bonus to damage effects: direct damage spells and damage over time
	// ticks (percent). Damage is stored negative, so a positive percentage
	// here is applied as value += value * pct / 100.
	int32 damage_pct;

	// Bonus to healing effects: instant heals, heals over time and
	// lifetaps (percent).
	int32 healing_pct;

	// Extra mana cost applied to spells cast from gem slots (percent).
	// Negative values reduce the mana cost instead.
	int32 mana_cost_pct;

	// Reduction to spell cast times (percent). Applied as the final cast
	// time modifier, stacking on top of AA/item/buff cast time effects.
	int32 cast_time_reduction_pct;

	// Flat resist adjust added to offensive (detrimental) spell casts.
	// Negative values lower the target's resist chance in CheckResistSpell
	// (resist_chance += resist_modifier), making spells harder to resist.
	// 0 = no adjustment.
	int32 resist_adjust;

	// Bonus to mana regeneration rate (percent). 100 == twice as fast.
	int32 mana_regen_pct;
};

extern const InvocationDefinition invocation_definitions[];
extern const int invocation_definition_count;

// Lookups. GetInvocationDefinitionByName normalizes the input (case-insensitive,
// ignores spaces/hyphens) so "Empower" and "empower" resolve to the same
// invocation. Returns nullptr when unknown.
const InvocationDefinition *GetInvocationDefinition(uint8 id);
const InvocationDefinition *GetInvocationDefinitionByName(const std::string &name);
// Returns true when class_id may use the invocation. An empty class list
// (allowed_class_count == 0) means the invocation is available to every class.
bool IsInvocationAllowedForClass(const InvocationDefinition *invocation, uint8 class_id);

// Pure invocation effect helpers. These take an invocation id (InvocationNone
// == no effect) and are free of any Client/server state so they can be unit
// tested. The Client::* wrappers in client.cpp call these with the player's
// active invocation.
int32 InvocationDamagePct(uint8 invocation_id);
int32 InvocationHealingPct(uint8 invocation_id);
int32 InvocationManaCostPct(uint8 invocation_id);
int32 InvocationCastTimeReductionPct(uint8 invocation_id);
int32 InvocationResistAdjust(uint8 invocation_id);
int32 InvocationManaRegenPct(uint8 invocation_id);

#endif