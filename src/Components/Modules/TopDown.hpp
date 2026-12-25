#pragma once

#include "Dvar.hpp"

namespace Components
{
	// Controls for modes the server shows from above (ZW3's Dead Ops Arcade): the movement keys
	// follow the screen instead of the direction the player aims at.
	class TopDown : public Component
	{
	public:
		TopDown();

	private:
		// Both are set by the server's script. The mode ends with the map, even when the
		// connection drops before the script can take the dvars back.
		static Dvar::Var zw3_topdown;
		static Dvar::Var zw3_topdown_yaw;

		static void RotateMovement(Game::usercmd_s* cmd);
	};
}
