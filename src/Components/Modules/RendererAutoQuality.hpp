#pragma once

#include <algorithm>

// Finds out how much of the graphics upgrades a computer can take, from the frames it really shows.
// A game that stays below the wanted frame rate gives up a level, one with plenty to spare gets it
// back. A level that was too much once is not tried again before the next start. Giving one up only
// helps where the card is what the frames wait for: when the processor holds them up the rate stays as
// it was, and then the picture gets its level back.
namespace Components::RendererAutoQuality
{
	enum class Level
	{
		Off,
		Light,
		Full,
	};

	// A little below 60, so that a limit of 58 or a display of 59.94 Hz does not count as slow
	constexpr double wantedRate = 55.0;
	// Under a limit of the player's own this share of it has to be reached
	constexpr double limitShare = 0.9;
	// So far below the wanted rate the light level would not be enough either
	constexpr double hopelessShare = 2.0 / 3.0;
	// The upgrades cost a slow chip half a frame's time again, so there has to be more than that to spare
	constexpr double spareShare = 1.6;
	// A lower level has to raise the rate by at least this much to be worth the poorer picture
	constexpr double helpfulShare = 1.1;

	constexpr int slowSeconds = 8;
	constexpr int spareSeconds = 45;
	constexpr int trialSeconds = 8;
	// How long a level that was given back for nothing is left alone, twice as long after every try
	constexpr int patienceSeconds = 300;
	constexpr double settleSeconds = 3.0;
	constexpr double loadSeconds = 10.0;
	// Longer frames are a hitch from loading something, not the cost of the picture
	constexpr double hitchSeconds = 0.25;

	class Governor
	{
	public:
		void Start(const Level start)
		{
			level = start;
			ceiling = Level::Full;
			trial = patience = 0;
			nextPatience = patienceSeconds;
			Rest(loadSeconds);
		}

		// Menus, loading and a game in the background say nothing about the picture
		void Rest(const double seconds)
		{
			restSeconds = seconds;
			slow = hopeless = spare = 0;
			slowRates = trialRates = 0.0;
			trial = trial ? trialSeconds : 0;
			ClearSecond();
		}

		// Tells whether the level has changed. A limit of 0 is none
		bool AddFrame(const double seconds, const double limit)
		{
			if (seconds <= 0.0)
			{
				return false;
			}

			if (restSeconds > 0.0)
			{
				restSeconds -= std::min(seconds, hitchSeconds);
				return false;
			}

			if (seconds > hitchSeconds)
			{
				ClearSecond();
				return false;
			}

			time += seconds;
			++frames;

			if (time < 1.0)
			{
				return false;
			}

			const double rate = frames / time;
			const double wanted = limit > 0.0 ? std::min(wantedRate, limit * limitShare) : wantedRate;
			ClearSecond();

			if (trial)
			{
				trialRates += rate;

				if (--trial || trialRates / trialSeconds >= rateBefore * helpfulShare)
				{
					return false;
				}

				level = levelBefore;
				ceiling = ceilingBefore;
				patience = nextPatience;
				nextPatience *= 2;
				Rest(settleSeconds);
				return true;
			}

			if (patience)
			{
				--patience;
				return false;
			}

			if (rate < wanted)
			{
				++slow;
				slowRates += (rate - slowRates) / slow;
				hopeless += rate < wanted * hopelessShare;
			}
			else if ((slow -= 2) <= 0)
			{
				slow = hopeless = 0;
				slowRates = 0.0;
			}

			spare = rate >= wanted * spareShare ? spare + 1 : 0;

			if (slow >= slowSeconds && level != Level::Off)
			{
				levelBefore = level;
				ceilingBefore = ceiling;
				rateBefore = slowRates;
				trial = trialSeconds;
				ceiling = level == Level::Full ? Level::Light : Level::Off;
				level = hopeless * 2 > slow ? Level::Off : ceiling;
				Rest(settleSeconds);
				return true;
			}

			if (spare >= spareSeconds && level < ceiling)
			{
				level = level == Level::Off ? Level::Light : Level::Full;
				Rest(settleSeconds);
				return true;
			}

			return false;
		}

		Level GetLevel() const
		{
			return level;
		}

	private:
		void ClearSecond()
		{
			time = 0.0;
			frames = 0;
		}

		Level level = Level::Full;
		Level ceiling = Level::Full;
		double restSeconds = loadSeconds;
		double time = 0.0;
		int frames = 0;
		int slow = 0;
		int hopeless = 0;
		int spare = 0;
		// The average of the slow seconds, and of those since a level was given up
		double slowRates = 0.0;
		double trialRates = 0.0;
		// What a lower level is measured against, and the seconds left until it has to have helped
		double rateBefore = 0.0;
		Level levelBefore = Level::Full;
		Level ceilingBefore = Level::Full;
		int trial = 0;
		int patience = 0;
		int nextPatience = patienceSeconds;
	};
}
