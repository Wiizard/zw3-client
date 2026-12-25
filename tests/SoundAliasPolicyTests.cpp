#include "Components/Modules/SoundAliasPolicy.hpp"

#include <iostream>
#include <stdexcept>

namespace
{
	void Require(const bool condition, const char* message)
	{
		if (!condition) throw std::runtime_error(message);
	}
}

int main()
{
	try
	{
		using Components::SoundPolicy::MapAmbienceFlags;
		// These are the actual streamed ambience flags observed on Theater.
		Require(MapAmbienceFlags("sac_map_21cc0b3969336d517bb2bb33_loop", 0x2741) == 0x341,
			"Theater's looping ambience still uses the effects channel that blocks round cues");
		Require(MapAmbienceFlags("sac_map_fbce591031eb6b9a47e3a784_point", 0x2740) == 0x340,
			"Theater's random ambience still competes with weapon streams");
		Require(MapAmbienceFlags("sac_map_water_loop", 0x26C1) == 0x2C1,
			"Loaded ambience lost its storage class or looping flag");
		Require(MapAmbienceFlags("sac_map_water_loop", 0x8000275F) == 0x8000035F,
			"Channel correction changed unrelated alias flags");
		Require(MapAmbienceFlags("mp_killstreak_choppergunner", 0x1518) == 0x1518,
			"The round start alias was changed");
		Require(MapAmbienceFlags("mp_killstreak_ac130", 0x1518) == 0x1518,
			"The round end alias was changed");
		Require(MapAmbienceFlags("weap_olympia_fire_player", 0x2CC0) == 0x2CC0,
			"The weapon's sound flags were changed");
		for (const auto name : { "sac_map_water", "sac_map_water_loop_extra", "stock_water_loop", "sac_weapon_loop" })
			Require(MapAmbienceFlags(name, 0x2741) == 0x2741, "A non-ambience alias was changed");
		for (const auto flags : { 0x2701u, 0x2641u, 0x27C1u, 0x341u, 0x2B41u })
			Require(MapAmbienceFlags("sac_map_water_loop", flags) == flags,
				"A 2D, unsupported-storage or already configured alias was changed");
		Require(MapAmbienceFlags("sac_map_water_loop", MapAmbienceFlags("sac_map_water_loop", 0x2741)) == 0x341,
			"Reloading an alias changed its channel again");

		using Components::SoundPolicy::AudibleNearbyFlags;
		// Flags of the converted sounds in the mod's packages and in TranZit, Buried, Origins, Die Rise and Moon
		for (const auto flags : { 0x26C0u, 0x26C1u, 0x2740u, 0x2741u, 0x2C0u, 0x2C1u, 0x340u, 0x341u })
			Require(AudibleNearbyFlags("sac_map_478c57750376559eb1d8f0ca", flags) == (flags & ~0x40u),
				"A converted map sound is still silent close by");
		for (const auto name : { "vox_brutus_brutus_lockbox_5", "wpn_waterstaff_raise_npc", "sac_map_d86c96fc7c947187fe5e910b" })
			for (const auto flags : { 0x2AC0u, 0x2AC1u, 0x2B40u })
				Require(AudibleNearbyFlags(name, flags) == (flags & ~0x40u), "A converted world sound is still silent close by");

		// The game's own distant layers, with the flags they have in localized_common_mp
		struct Alias { const char* name; std::uint32_t flags; };
		for (const auto& alias : { Alias{ "weap_large_fardist_1", 0x26C0 }, Alias{ "javelin_fire_npc_dist", 0x26C0 },
			Alias{ "weap_chopgunner_20mm_fire_npc_fardist", 0x26C4 }, Alias{ "car_explode_dist", 0x2744 },
			Alias{ "exp_airstrike_bomb_distant", 0x6C4 }, Alias{ "trophy_explode_distant", 0x6C0 },
			Alias{ "veh_ac130_ext_medium", 0x1765 }, Alias{ "veh_ac130_ext_medium_fade", 0x1744 } })
			Require(AudibleNearbyFlags(alias.name, alias.flags) == alias.flags, "A distant layer of the game plays close by");

		Require(AudibleNearbyFlags("sac_map_water_loop", 0x301) == 0x301 && AudibleNearbyFlags("wpn_npc", 0x2A80) == 0x2A80,
			"A sound of a current export was changed");
		Require(AudibleNearbyFlags("sac_map_water_loop", MapAmbienceFlags("sac_map_water_loop", 0x2741)) == 0x301,
			"An older map's ambience does not end up like a current export's");
		std::cout << "Sound alias policy: converted sounds are heard close by, the game's distant layers stay distant\n";
		std::cout << "Sound alias policy: Theater loop/point priority, loaded/streamed storage, round cues, weapons and flag preservation passed\n";
		return 0;
	}
	catch (const std::exception& error)
	{
		std::cerr << error.what() << '\n';
		return 1;
	}
}
