#pragma once

#include <algorithm>
#include <cstdint>

namespace Components::Remix
{
	class SceneWarmup
	{
	public:
		void Reset() { *this = {}; }

		void BeginWorld(const std::uintptr_t identity, const std::uint64_t now)
		{
			if (identity == world) return;
			Reset();
			world = identity;
			entered = now;
		}

		bool ObserveFrame(const std::uint64_t now)
		{
			if (!world || revealing) return false;
			if (frames++ == 0)
			{
				if (now - entered >= firstFrameTimeout)
				{
					// The cover has already expired. Do not bring it back over a late frame.
					revealing = true;
					revealStart = entered;
					return false;
				}
				firstFrame = now;
			}
			if (frames >= 12 && now - firstFrame >= 1500)
			{
				revealing = true;
				revealStart = now;
				return true;
			}
			return false;
		}

		float Opacity(const std::uint64_t now) const
		{
			if (!world) return 0.0f;
			// Leave the game visible if the renderer never produces a recognizable scene.
			if (frames == 0 && now - entered >= firstFrameTimeout) return 0.0f;
			if (!revealing) return 1.0f;
			return 1.0f - std::clamp(static_cast<float>(now - revealStart) / 250.0f, 0.0f, 1.0f);
		}

	private:
		static constexpr std::uint64_t firstFrameTimeout = 3000;
		std::uintptr_t world = 0;
		std::uint64_t entered = 0;
		std::uint64_t firstFrame = 0;
		std::uint64_t revealStart = 0;
		unsigned frames = 0;
		bool revealing = false;
	};
}
