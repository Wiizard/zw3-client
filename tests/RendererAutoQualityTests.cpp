#include <cstdio>
#include <cstdlib>

#include "../src/Components/Modules/RendererAutoQuality.hpp"

using namespace Components::RendererAutoQuality;

#define CHECK(condition) do { if (!(condition)) { std::printf("line %d: %s\n", __LINE__, #condition); std::exit(1); } } while (false)

// Plays at a steady rate and tells after how many seconds the level changed, or -1
static double Play(Governor& governor, const double rate, const double seconds, const double limit = 0.0)
{
	for (double time = 0.0; time < seconds; time += 1.0 / rate)
	{
		if (governor.AddFrame(1.0 / rate, limit))
		{
			return time;
		}
	}

	return -1.0;
}

static Governor Playing(const Level start)
{
	Governor governor;
	governor.Start(start);
	governor.Rest(0.0);
	return governor;
}

int main()
{
	// Fast enough: nothing happens, a limit of 60 or 58 does not count as slow either
	auto governor = Playing(Level::Full);
	CHECK(Play(governor, 144.0, 300.0) < 0.0);
	CHECK(Play(governor, 59.9, 300.0, 60.0) < 0.0);
	CHECK(Play(governor, 58.0, 300.0) < 0.0);
	CHECK(governor.GetLevel() == Level::Full);

	// The player's own limit of 30 is not the card's fault, but missing it is
	CHECK(Play(governor, 30.0, 300.0, 30.0) < 0.0);
	CHECK(Play(governor, 25.0, 60.0, 30.0) > 0.0);
	CHECK(governor.GetLevel() == Level::Light);

	// Always a little slow: light first, then off, and then it stays that way
	governor = Playing(Level::Full);
	const double first = Play(governor, 48.0, 60.0);
	CHECK(first > 7.0 && first < 10.0);
	CHECK(governor.GetLevel() == Level::Light);
	CHECK(Play(governor, 53.0, 60.0) > 0.0);
	CHECK(governor.GetLevel() == Level::Off);
	CHECK(Play(governor, 60.0, 15.0) < 0.0);
	CHECK(Play(governor, 40.0, 300.0) < 0.0);

	// The processor holds the frames up: no level helps, so the picture stays whole and is left alone for a while
	governor = Playing(Level::Full);
	CHECK(Play(governor, 48.0, 60.0) > 0.0);
	CHECK(governor.GetLevel() == Level::Light);
	const double back = Play(governor, 49.0, 60.0);
	CHECK(back > 9.0 && back < 13.0);
	CHECK(governor.GetLevel() == Level::Full);
	const double second = Play(governor, 48.0, 900.0);
	CHECK(second > 300.0 && second < 320.0);
	CHECK(Play(governor, 48.0, 60.0) > 0.0);
	CHECK(governor.GetLevel() == Level::Full);
	CHECK(Play(governor, 48.0, 900.0) > 600.0);

	// The same far below the wanted rate, where a menu in between does not spoil the comparison
	governor = Playing(Level::Full);
	CHECK(Play(governor, 30.0, 60.0) > 0.0);
	CHECK(governor.GetLevel() == Level::Off);
	CHECK(Play(governor, 30.0, 6.0) < 0.0);
	governor.Rest(loadSeconds);
	CHECK(Play(governor, 30.0, 60.0) > 10.0);
	CHECK(governor.GetLevel() == Level::Full);

	// Far too slow: off at once
	governor = Playing(Level::Full);
	CHECK(Play(governor, 30.0, 60.0) > 0.0);
	CHECK(governor.GetLevel() == Level::Off);

	// With plenty to spare it comes back, but not to the level that was too much
	CHECK(Play(governor, 70.0, 300.0) < 0.0);
	CHECK(Play(governor, 120.0, 300.0) > 40.0);
	CHECK(governor.GetLevel() == Level::Light);
	CHECK(Play(governor, 200.0, 600.0) < 0.0);

	// A chip that started light may get everything
	governor = Playing(Level::Light);
	CHECK(Play(governor, 120.0, 300.0) > 40.0);
	CHECK(governor.GetLevel() == Level::Full);

	// Short drops and hitches are not constant
	governor = Playing(Level::Full);

	for (int i = 0; i < 40; ++i)
	{
		CHECK(Play(governor, 35.0, 4.0) < 0.0);
		CHECK(Play(governor, 90.0, 4.0) < 0.0);
		CHECK(!governor.AddFrame(1.5, 0.0));
	}

	// Loading and menus do not count
	for (int i = 0; i < 40; ++i)
	{
		CHECK(Play(governor, 20.0, 6.0) < 0.0);
		governor.Rest(loadSeconds);
	}

	CHECK(governor.GetLevel() == Level::Full);
	std::puts("RendererAutoQualityTests passed");
	return 0;
}
