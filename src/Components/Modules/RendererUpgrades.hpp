#pragma once

#include "Dvar.hpp"
#include "RendererQuality.hpp"

// One switch for everything this client adds to the engine's picture: the post processing, whole
// textures and finer shadow maps. Off is the engine's picture as it was.
namespace Components::RendererUpgrades
{
	inline Dvar::Var r_zw3Graphics;

	inline void Register()
	{
		r_zw3Graphics = Dvar::Register("r_zw3Graphics", true, Game::DVAR_ARCHIVE, "All graphics upgrades of ZW3. The effects follow at once, textures and shadow maps after vid_restart");
	}

	// What the player has chosen. Whole textures follow this one, they cost no frame rate
	inline bool IsChosen()
	{
		return r_zw3Graphics.IsValid() && r_zw3Graphics.Get<bool>();
	}

	// The automatic quality takes the effects away from a computer that is too slow for them
	inline bool IsOn()
	{
		return IsChosen() && !RendererQuality::IsOff();
	}
}
