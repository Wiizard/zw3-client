#pragma once

#include "Stage.hpp"
#include "Arcade.hpp"
#include <algorithm>

namespace Components::Menu::BackdropData
{
	inline constexpr array<string_view, 8> default_backdrop_maps{
		"mp_zombie_theater", "mp_zombie_pentagon", "mp_factory_sh",
		"mp_zombie_nuked", "mp_zombie_diner", "mp_zombie_highrise",
		"mp_zombie_transit", "mp_zombie_tomb"
	};

	struct lobby_selection
	{
		bool private_lobby = false;
		bool matchmaking = false;
		bool voting = false;
		string_view matchmaking_state;
		string_view private_map;
		string_view match_map;
		// Dead Ops Arcade: the private lobby's mode, and the page or playlist
		// the online lobby is on.
		bool private_arcade = false;
		bool online_arcade = false;
	};

	struct backdrop_request
	{
		selection choice;
		bool follows_lobby = false;
		bool arcade = false; // Shown as Dead Ops Arcade, from above.
	};

	class backdrop_selector
	{
	public:
		backdrop_request choose(const lobby_selection& lobby)
		{
			const stage* selected = nullptr;
			if (lobby.private_lobby)
			{
				selected = find_stage(lobby.private_map);
				if (selected) private_map_ = selected->map;
			}
			else if (lobby.matchmaking && !lobby.voting)
			{
				constexpr array<string_view, 11> picked_states{
					"MATCH_FOUND", "RESERVING_SERVER",
					"STARTING_SERVER", "SERVER_STARTING", "COUNTDOWN", "JOIN_PREVIEW",
					"CONNECTING", "DIRECT_CONNECTION", "RELAY_CONNECTION", "RESETTING", "POST_MATCH"
				};
				if (std::ranges::find(picked_states, lobby.matchmaking_state) != picked_states.end())
					selected = find_stage(lobby.match_map);
			}
			// Before there is a map, the mode's own.
			if (!selected && !lobby.private_lobby && lobby.matchmaking && lobby.online_arcade)
				selected = find_stage(arcade_map);
			if (selected)
				return {{selection_kind::map, selected}, true, is_arcade_map(selected)
					|| (lobby.private_lobby ? lobby.private_arcade : lobby.online_arcade)};
			// Keep the last private selection throughout this session, even
			// after its lobby closes or a match returns to the main menu.
			if (!private_map_.empty()) return remembered(private_map_);
			if (!default_map_.empty()) return remembered(default_map_);
			return {{selection_kind::random}, false};
		}

		void remember_default(string_view map)
		{
			if (default_map_.empty() && std::ranges::find(default_backdrop_maps, map) != default_backdrop_maps.end())
				default_map_ = map;
		}

		void reject(string_view map)
		{
			if (private_map_ == map) private_map_.clear();
			if (default_map_ == map) default_map_.clear();
		}

	private:
		static bool is_arcade_map(const stage* s) { return s && arcade_map == s->map; }

		static backdrop_request remembered(const string& map)
		{
			const stage* s = find_stage(map);
			return {{selection_kind::map, s}, false, is_arcade_map(s)};
		}

		string private_map_;
		string default_map_;
	};
}
