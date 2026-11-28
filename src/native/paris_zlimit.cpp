#include <std_include.hpp>
#include "loader/component_loader.hpp"

#include "command.hpp"
#include "scheduler.hpp"
#include "party.hpp"
#include "console/console.hpp"
#include "game/game.hpp"
#include "paris_zlimit.hpp"

// zlimit <n>: how many ordinary zombies may be alive at once, live; zlimit 0 is the maximum the engine records allow.
// The client command relays "cmd zlimit <n>" to the server; the server sets the dvar paris_zombie_cap that paris_rush.gsc reads
// (rush_capacity_cap) and the wave code applies within a quarter of a second.
namespace paris_zlimit
{
	namespace
	{
		int records()
		{
			const auto* capacity = game::Dvar_FindVar("agent_capacity");
			return capacity && capacity->type == game::DVAR_TYPE_INT ? capacity->current.integer : stock_records;
		}

		bool cheats_on()
		{
			const auto* cheats = game::Dvar_FindVar("sv_cheats");
			if (!cheats) return false;
			if (cheats->type == game::DVAR_TYPE_BOOL) return cheats->current.enabled;
			return cheats->type == game::DVAR_TYPE_INT && cheats->current.integer != 0;
		}

		// slot < 0: the server console itself. Returns the text for the player.
		std::string apply(const int slot, const std::string& text)
		{
			int requested = 0;
			if (!parse(text, requested)) return "zlimit <n>: alive zombie cap (1..max), zlimit 0: the maximum";
			const auto set = resolve(requested, records());
			command::execute("set paris_zombie_cap " + std::to_string(set.value), true);
			console::info("[zlimit] slot=%d set=%d max=%d\n", slot, set.value, set.max);
			auto reply = "zlimit: " + std::to_string(set.value) + " alive at once (max " + std::to_string(set.max) + ")";
			if (set.clamped) reply += ", clamped";
			return reply;
		}
	}

	class component final : public component_interface
	{
	public:
		void post_unpack() override
		{
			scheduler::once([]
			{
				if (game::environment::is_dedi())
				{
					command::add("zlimit", [](const command::params& args)
					{
						console::info("%s\n", apply(-1, args.size() >= 2 ? args.get(1) : "").c_str());
					});
					command::add_sv("zlimit", [](const int slot, const command::params_sv& args)
					{
						const auto reply = [slot](const std::string& text)
						{
							game::SV_GameSendServerCommand(slot, game::SV_CMD_RELIABLE, ("f \"" + text + "\"").c_str());
						};
						if (!cheats_on() && !(owner_check && owner_check(slot)))
						{
							console::info("[zlimit] slot=%d refused\n", slot);
							reply("zlimit: owner only");
							return;
						}
						reply(apply(slot, args.size() >= 2 ? args.get(1) : ""));
					});
					return;
				}

				command::add("zlimit", [](const command::params& args)
				{
					int value = 0;
					if (args.size() != 2 || !parse(args.get(1), value))
					{
						console::info("zlimit <n>: alive zombie cap (1..max), zlimit 0: the maximum\n");
						return;
					}
					const auto* connection = party::get_server_connection_state();
					if (!connection || !connection->hostDefined || !game::CL_IsGameClientActive(0))
					{
						console::info("zlimit: join a server first\n");
						return;
					}
					command::execute("cmd zlimit " + std::to_string(value));
				});
			}, scheduler::pipeline::main);
		}
	};
}

REGISTER_COMPONENT(paris_zlimit::component)
