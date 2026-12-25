#include "STDInclude.hpp"

#include "TopDown.hpp"
#include "Bots.hpp"
#include "Events.hpp"

namespace Components
{
	Dvar::Var TopDown::zw3_topdown;
	Dvar::Var TopDown::zw3_topdown_yaw;

	constexpr float radiansPerDegree = 3.14159265f / 180.0f;
	constexpr float degreesPerShort = 360.0f / 65536.0f;
	constexpr float maxMove = 127.0f;

	// The keys of the command in pmove. The client predicts on another thread than the server runs.
	static thread_local char forwardMove = 0;
	static thread_local char rightMove = 0;

	void TopDown::BeginPmove(Game::pmove_s* pm)
	{
		auto& cmd = pm->cmd;

		forwardMove = cmd.forwardmove;
		rightMove = cmd.rightmove;

		// Bots choose their way relative to their view already.
		if ((!forwardMove && !rightMove) || !zw3_topdown.Get<bool>() || Bots::IsBotClient(pm->ps->clientNum))
		{
			return;
		}

		// The angles pmove gives the player for this command.
		const float viewYaw = static_cast<float>(static_cast<short>(cmd.angles[1])) * degreesPerShort + pm->ps->delta_angles[1];
		const float turn = (viewYaw - zw3_topdown_yaw.Get<float>()) * radiansPerDegree;
		const auto up = static_cast<float>(forwardMove);
		const auto right = static_cast<float>(rightMove);

		const float forward = up * std::cos(turn) - right * std::sin(turn);
		const float side = up * std::sin(turn) + right * std::cos(turn);

		// Pmove takes the speed from the longer axis: at full length it is the same in every direction.
		const float scale = maxMove / std::max(std::fabs(forward), std::fabs(side));

		cmd.forwardmove = static_cast<char>(std::lround(forward * scale));
		cmd.rightmove = static_cast<char>(std::lround(side * scale));
	}

	void TopDown::EndPmove(Game::pmove_s* pm)
	{
		// Pmove runs a long command in several steps, each of them turns the keys again.
		pm->cmd.forwardmove = forwardMove;
		pm->cmd.rightmove = rightMove;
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

		Events::OnCGameInit([]
		{
			zw3_topdown.Set(false);
		});
	}
}
