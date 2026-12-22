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

#include "../client.h"
#include "../stances.h"

#include "../../common/classes.h"

#include <algorithm>
#include <strings.h>
#include <string>

static std::string StanceAllowedClasses(const StanceDefinition *stance)
{
	if (stance->allowed_class_count == 0)
		return "All classes";
	std::string out;
	for (uint8 i = 0; i < stance->allowed_class_count; ++i) {
		if (i > 0)
			out += " ";
		out += GetPlayerClassAbbreviation(stance->allowed_classes[i]);
	}
	return out;
}

static void SendStanceList(Client *c)
{
	c->Message(Chat::Yellow, "Stances - #stance <name>, #stance off:");

	const uint8 my_class = c->GetClass();
	for (int i = 0; i < stance_definition_count; ++i) {
		const StanceDefinition *st = &stance_definitions[i];
		const bool allowed = IsStanceAllowedForClass(st, my_class);
		const bool active = (c->GetActiveStance() == st->id);

		c->Message(Chat::White, "%s%s - %s [%s]",
			st->display_name,
			active ? " (active)" : "",
			st->description,
			StanceAllowedClasses(st).c_str());

		if (!allowed) {
			c->Message(Chat::Red, "  (your class cannot use this stance)");
		}
	}

	c->Message(Chat::White, "Only one stance may be active at a time. Switching stances has a 6 second cooldown.");
}

void command_stance(Client *c, const Seperator *sep)
{
	if (sep->arg[1][0] == '\0') {
		SendStanceList(c);
		return;
	}

	const std::string first = sep->arg[1];

	if (strcasecmp(first.c_str(), "off") == 0 ||
		strcasecmp(first.c_str(), "none") == 0 ||
		strcasecmp(first.c_str(), "clear") == 0) {
		if (c->GetActiveStance() == StanceNone) {
			c->Message(Chat::White, "You are not in any stance.");
			return;
		}
		c->ClearStance();
		c->Message(Chat::White, "You return to a neutral stance.");
		return;
	}

	if (strcasecmp(first.c_str(), "list") == 0 ||
		strcasecmp(first.c_str(), "help") == 0) {
		SendStanceList(c);
		return;
	}

	// Join all remaining tokens so "mage hunter", "mage-hunter" and
	// "magehunter" all resolve to the same stance.
	std::string name;
	const uint16 last_arg = std::min(sep->argnum, sep->GetMaxArgNum());
	for (uint16 i = 1; i <= last_arg; ++i) {
		if (i > 1)
			name += " ";
		name += sep->arg[i];
	}

	const StanceDefinition *stance = GetStanceDefinitionByName(name);
	if (!stance) {
		c->Message(Chat::Red, "Unknown stance '%s'.", name.c_str());
		SendStanceList(c);
		return;
	}

	c->ActivateStance(stance->id);
}
