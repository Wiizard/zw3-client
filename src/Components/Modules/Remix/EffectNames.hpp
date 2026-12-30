#pragma once

#include <initializer_list>
#include <string_view>

#include "EffectSurfaces.hpp"

namespace Components::Remix
{
	inline bool ContainsAnyPart(const std::string_view name, const std::initializer_list<std::string_view> parts)
	{
		for (const std::string_view part : parts)
		{
			if (name.find(part) != std::string_view::npos)
			{
				return true;
			}
		}

		return false;
	}

	// The glow cards of lamps. Path tracing lights the lamps themselves, so these stay hidden on effects of the map.
	inline bool IsLampGlowMaterial(const std::string_view name, const std::string_view techniqueSet,
		const bool isAdditiveOrScreen)
	{
		if (ContainsAnyPart(name, { "muzzle", "muz_", "flash", "impact", "spark", "explosion", "explo", "blood", "bullet",
				"shell", "tracer", "fire", "flame", "smoke", "debris", "dust", "wind_", "eyeglow", "eye_glow", "phosphor",
				"_trail", "thermal" }))
		{
			return false;
		}

		return ContainsAnyPart(name, { "flare", "lensflare", "lenseflare", "corona", "halo", "sun_flare", "spotlight_beam",
				   "floodlight", "lightglow", "light_godray", "godray_dim", "long_ray" })
			|| (isAdditiveOrScreen && techniqueSet.find("falloff") != std::string_view::npos
				&& name.find("wind") == std::string_view::npos);
	}

	inline bool IsEyeEffectName(const std::string_view name)
	{
		// The imported normal-zombie eyes have a hashed asset name instead of an eye-related prefix.
		return name == "smc_t6/zm_prison/fx/c85ed9d7224fff72062bb1d6bdb279fc"
			|| name.starts_with("misc/aircraft_light_wingtip")
			|| name.starts_with("zombie/eye_glow")
			|| (name.starts_with("zw3/") && name.find("eye") != std::string_view::npos);
	}

	inline bool IsProtectedScriptEffectName(const std::string_view name)
	{
		return IsEyeEffectName(name) || name.starts_with("zw3/")
			|| name.starts_with("misc/glow_weapon")
			|| name == "maps/mp_maps/fx_mp_ash_falling_large";
	}

	inline ScriptEffectKind ClassifyScriptEffectName(const std::string_view name)
	{
		// This oriented sprite lies on the floor. Soft-particle intersection fading
		// erases the poison pool precisely where it touches that floor.
		if (name == "zw3/poison_lake")
		{
			return ScriptEffectKind::Ground;
		}

		if (IsEyeEffectName(name))
		{
			return ScriptEffectKind::Eye;
		}

		return IsProtectedScriptEffectName(name) ? ScriptEffectKind::Particle : ScriptEffectKind::None;
	}
}
