#pragma once

#include <string_view>

namespace Components::Remix
{
	inline bool IsSkyTextureMaterial(const std::string_view name, const std::string_view techniqueSet,
		const int sortKey)
	{
		if (techniqueSet == "sky" || techniqueSet.ends_with("_sky"))
		{
			return true;
		}

		const bool isUnlit = techniqueSet.find("unlit") != std::string_view::npos;
		const bool hasSkyName = name.find("sky") != std::string_view::npos
			|| name.find("dome") != std::string_view::npos || name.find("pano") != std::string_view::npos;

		// Converted maps also use sort 2 for lit walls. Sorting alone must never remove their occlusion.
		return isUnlit && ((sortKey == 2 && hasSkyName) || name.starts_with("wc/bg_facades"));
	}

	// World surfaces that close the sky of a converted Black Ops map: their technique sets carry a name of their own
	// (smc_t6_env2_bo1sky_<hash>, wc_t7_sky_rgbm), so the "_sky" ending of the stock maps never matches them.
	inline bool IsConvertedSkyMaterial(const std::string_view name, const std::string_view techniqueSet)
	{
		if ((techniqueSet.starts_with("smc_") && techniqueSet.find("sky_") != std::string_view::npos)
			|| techniqueSet.find("t7_sky_rgbm") != std::string_view::npos)
		{
			return true;
		}

		const bool isUnlit = techniqueSet.find("unlit") != std::string_view::npos;
		return isUnlit && (name.starts_with("wc/sky") || name.find("skybox") != std::string_view::npos);
	}

	inline bool IsPackedLightTechniqueSet(const std::string_view techniqueSet)
	{
		return techniqueSet.starts_with("smc_t6/") && techniqueSet.find("/lighting/") != std::string_view::npos;
	}

	// Black Ops 2 walls get a pass of their own for the reflection of their lowest layer. Remix reflects by itself.
	inline bool IsReflectionPassMaterial(const std::string_view name)
	{
		return name.ends_with("__sac_t6_layer0_reflection");
	}

	// The moon of converted Black Ops 1 maps is a sprite of its own that the sky covers. Remix puts the sky behind
	// everything, so the sprite stood in front of it, lit by the lamps of the map.
	inline bool IsMoonSpriteMaterial(const std::string_view name)
	{
		return name.find("fxt_moon_zombie") != std::string_view::npos || name.find("fxt_moon_glow") != std::string_view::npos;
	}

	inline bool IsVertexLitModelMaterial(const std::string_view name)
	{
		return name.starts_with("mlv/");
	}

	// The tree canopies of Black Ops 1 maps keep the wind groups of their leaves in the vertex colours.
	inline bool IsWindModelTechniqueSet(const std::string_view techniqueSet)
	{
		return techniqueSet.find("_sac_wind_") != std::string_view::npos || techniqueSet.find("_sac_clip") != std::string_view::npos;
	}
}
