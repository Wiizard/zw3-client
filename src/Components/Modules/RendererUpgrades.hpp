#pragma once

#include "Dvar.hpp"

// One switch for everything this client adds to the engine's picture: the post processing, whole
// textures and finer shadow maps. Off is the engine's picture as it was.
namespace Components::RendererUpgrades
{
	inline Dvar::Var r_zw3Graphics;

	inline void Register()
	{
		r_zw3Graphics = Dvar::Register("r_zw3Graphics", true, Game::DVAR_ARCHIVE, "All graphics upgrades of ZW3. The effects follow at once, textures and shadow maps after vid_restart");
	}

	inline bool IsOn()
	{
		return r_zw3Graphics.IsValid() && r_zw3Graphics.Get<bool>();
	}
}
