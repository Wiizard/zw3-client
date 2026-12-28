#pragma once

#include "Dvar.hpp"

namespace Components
{
	// Controls for modes the server shows from above (ZW3's Dead Ops Arcade): the movement keys
	// follow the screen instead of the direction the player aims at. A command only carries eight
	// directions relative to the aim, so the keys travel as they are and are turned in pmove, on
	// the server and in the client's prediction alike.
	class TopDown : public Component
	{
	public:
		TopDown();

		static void BeginPmove(Game::pmove_s* pm);
		static void EndPmove(Game::pmove_s* pm);

	private:
		// Both are set by the server's script, for itself and for its clients. The mode
		// ends with the map, even when the connection drops before the script can take them back.
		static Dvar::Var zw3_topdown;
		static Dvar::Var zw3_topdown_yaw;
	};
}
