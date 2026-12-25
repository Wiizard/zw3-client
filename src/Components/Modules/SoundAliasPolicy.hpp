#pragma once

#include <cstdint>
#include <string_view>

namespace Components::SoundPolicy
{
	// The engine skips a sound with this flag while the listener is closer than its distMin. The game's own
	// distant layers want that (weap_large_fardist_1, exp_airstrike_bomb_distant).
	constexpr std::uint32_t onlyFromAfar = 1u << 6;

	// Older exports of the map and weapon converter set the flag on every sound placed in the world, so each of
	// them was silent right where it should be loudest. They are told from the game's own by the channel the
	// converter gave them, 21, or 19 and 1 for the sounds of a map, and by having no other flags.
	inline std::uint32_t AudibleNearbyFlags(const std::string_view name, const std::uint32_t flags)
	{
		constexpr std::uint32_t looping = 1u;
		constexpr std::uint32_t storage = 3u << 7;
		const auto kind = flags & ~(looping | storage);
		const auto isOn = [kind](const std::uint32_t channel) { return kind == (onlyFromAfar | channel << 9); };
		const bool isConverted = isOn(21) || (name.starts_with("sac_map_") && (isOn(19) || isOn(1)));

		return isConverted ? flags & ~onlyFromAfar : flags;
	}

	inline std::uint32_t MapAmbienceFlags(const std::string_view name, const std::uint32_t flags)
	{
		constexpr std::uint32_t channelMask = 0x3Fu << 9;
		constexpr std::uint32_t effectsChannel = 19;
		constexpr std::uint32_t distanceAmbienceChannel = 1;
		const auto storage = (flags >> 7) & 3;
		if (!name.starts_with("sac_map_") || (!name.ends_with("_loop") && !name.ends_with("_point"))
			|| (flags & onlyFromAfar) == 0 || (storage != 1 && storage != 2)
			|| ((flags & channelMask) >> 9) != effectsChannel)
		{
			return flags;
		}

		// Imported ambience must not outrank round cues or compete with weapons as effects1.
		// ambdist1 has lower priority and a bounded voice count in the native sound mixer.
		return (flags & ~channelMask) | (distanceAmbienceChannel << 9);
	}
}
