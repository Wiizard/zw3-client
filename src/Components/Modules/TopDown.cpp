#include "STDInclude.hpp"

#include "TopDown.hpp"
#include "Events.hpp"

namespace Components
{
	Dvar::Var TopDown::zw3_topdown;
	Dvar::Var TopDown::zw3_topdown_yaw;

	constexpr float radiansPerDegree = 3.14159265f / 180.0f;
	constexpr float maxMove = 127.0f;

	void TopDown::RotateMovement(Game::usercmd_s* cmd)
	{
		if (!zw3_topdown.Get<bool>() || (!cmd->forwardmove && !cmd->rightmove))
		{
			return;
		}

		const auto* const cg = Game::CL_GetLocalClientGlobals(0);

		if (!cg)
		{
			return;
		}

		// The keys say where to go on the screen; the engine takes them relative to the aim.
		const float turn = (cg->predictedPlayerState.viewangles[1] - zw3_topdown_yaw.Get<float>()) * radiansPerDegree;
		const auto up = static_cast<float>(cmd->forwardmove);
		const auto right = static_cast<float>(cmd->rightmove);

		const float forwardMove = up * std::cos(turn) - right * std::sin(turn);
		const float rightMove = up * std::sin(turn) + right * std::cos(turn);

		// Two keys at once exceed the range of one axis after the turn; keep the direction.
		const float scale = std::min(1.0f, maxMove / std::max({ std::fabs(forwardMove), std::fabs(rightMove), 1.0f }));

		cmd->forwardmove = static_cast<char>(std::lround(forwardMove * scale));
		cmd->rightmove = static_cast<char>(std::lround(rightMove * scale));
	}

	TopDown::TopDown()
	{
		Events::OnDvarInit([]
		{
			zw3_topdown = Dvar::Register("zw3_topdown", false, Game::DVAR_NONE, "Move relative to the screen while the server shows the game from above");
			zw3_topdown_yaw = Dvar::Register("zw3_topdown_yaw", 0.0f, -360.0f, 360.0f, Game::DVAR_NONE, "Yaw of the camera above the players");
		});

		Events::OnCLDisconnected([](bool)
		{
			zw3_topdown.Set(false);
		});

		Events::OnClientKeyMove(RotateMovement);
	}
}
