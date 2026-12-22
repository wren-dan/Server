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
#include "../invocations.h"

#include "../../common/classes.h"

#include <algorithm>
#include <strings.h>
#include <string>

static std::string InvocationAllowedClasses(const InvocationDefinition *invocation)
{
	if (invocation->allowed_class_count == 0)
		return "All classes";
	std::string out;
	for (uint8 i = 0; i < invocation->allowed_class_count; ++i) {
		if (i > 0)
			out += " ";
		out += GetPlayerClassAbbreviation(invocation->allowed_classes[i]);
	}
	return out;
}

static void SendInvocationList(Client *c)
{
	c->Message(Chat::Yellow, "Invocations - #invocation <name>, #invocation off:");

	const uint8 my_class = c->GetClass();
	for (int i = 0; i < invocation_definition_count; ++i) {
		const InvocationDefinition *inv = &invocation_definitions[i];
		const bool allowed = IsInvocationAllowedForClass(inv, my_class);
		const bool active = (c->GetActiveInvocation() == inv->id);

		c->Message(Chat::White, "%s%s - %s [%s]",
			inv->display_name,
			active ? " (active)" : "",
			inv->description,
			InvocationAllowedClasses(inv).c_str());

		if (!allowed) {
			c->Message(Chat::Red, "  (your class cannot use this invocation)");
		}
	}

	c->Message(Chat::White, "Only one invocation may be active at a time, alongside your stance. Switching invocations has a 6 second cooldown.");
}

void command_invocation(Client *c, const Seperator *sep)
{
	if (sep->arg[1][0] == '\0') {
		SendInvocationList(c);
		return;
	}

	const std::string first = sep->arg[1];

	if (strcasecmp(first.c_str(), "off") == 0 ||
		strcasecmp(first.c_str(), "none") == 0 ||
		strcasecmp(first.c_str(), "clear") == 0) {
		if (c->GetActiveInvocation() == InvocationNone) {
			c->Message(Chat::White, "You have no invocation active.");
			return;
		}
		if (c->IsCasting()) {
			c->Message(Chat::White, "You cannot change invocations while casting.");
			return;
		}
		c->ClearInvocation();
		c->Message(Chat::White, "Your invocation fades.");
		return;
	}

	if (strcasecmp(first.c_str(), "list") == 0 ||
		strcasecmp(first.c_str(), "help") == 0) {
		SendInvocationList(c);
		return;
	}

	// Join all remaining tokens so multi-word names resolve the same way
	// #stance resolves multi-word stance names.
	std::string name;
	const uint16 last_arg = std::min(sep->argnum, sep->GetMaxArgNum());
	for (uint16 i = 1; i <= last_arg; ++i) {
		if (i > 1)
			name += " ";
		name += sep->arg[i];
	}

	const InvocationDefinition *invocation = GetInvocationDefinitionByName(name);
	if (!invocation) {
		c->Message(Chat::Red, "Unknown invocation '%s'.", name.c_str());
		SendInvocationList(c);
		return;
	}

	c->ActivateInvocation(invocation->id);
}
