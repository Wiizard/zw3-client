#include "../src/Components/Modules/Remix/PropReach.hpp"

#include <cstdio>

using namespace Components::Remix;

static int failures = 0;

static void Check(bool isRight, const char* what)
{
	if (!isRight)
	{
		std::printf("FAILED: %s\n", what);
		++failures;
	}
}

int main()
{
	ViewCone view;
	view.origin[0] = 100.0f;
	// A 65 degree view on a 16:9 screen, looking along +x.
	view.halfAngle = ViewHalfAngle(1.57f, 2.79f);
	const float reach = 2000.0f;

	const float ahead[3] = { 8100.0f, 0.0f, 0.0f };
	const float behind[3] = { -7900.0f, 0.0f, 0.0f };
	const float near[3] = { -1500.0f, 0.0f, 0.0f };
	const float corner[3] = { 4100.0f, 2300.0f, 1250.0f };
	const float beside[3] = { 100.0f, 6000.0f, 0.0f };

	Check(view.halfAngle > 0.8f && view.halfAngle < 1.1f, "the view reaches past the corners of the screen");
	Check(IsPropNeeded(view, ahead, 300.0f, reach), "a large model in view stays although the engine left it out");
	Check(!IsPropNeeded(view, ahead, 80.0f, reach), "a small hidden model far ahead goes");
	Check(IsPropNeeded(view, corner, 300.0f, reach), "a large model in the corner of the screen stays");
	Check(!IsPropNeeded(view, behind, 80.0f, reach), "a small far model behind the player goes");
	Check(!IsPropNeeded(view, beside, 300.0f, reach), "a small far model beside the screen goes");
	Check(IsPropNeeded(view, near, 80.0f, reach), "a near model behind the player stays");
	Check(IsPropNeeded(view, behind, 2500.0f, reach), "a large model behind the player stays");
	Check(IsPropNeeded(view, behind, 80.0f, 0.0f), "without a reach the whole map stays");
	Check(IsPropNeeded(view, behind, 3.4e38f, reach), "a model of unknown size stays");
	Check(IsPropNeeded(view, view.origin, 0.0f, reach), "a model at the camera stays");

	const float around[6] = { -500.0f, -500.0f, -500.0f, 500.0f, 500.0f, 500.0f };
	const float farBehind[6] = { -9000.0f, -2000.0f, 0.0f, -5000.0f, 2000.0f, 500.0f };
	const float farAhead[6] = { 5000.0f, -2000.0f, 0.0f, 9000.0f, 2000.0f, 500.0f };
	const float reachesNear[6] = { -9000.0f, -2000.0f, 0.0f, -1500.0f, 2000.0f, 500.0f };

	Check(IsPropGroupNeeded(view, around, reach, false), "the piece around the player stays");
	Check(!IsPropGroupNeeded(view, farBehind, reach, true), "a far piece behind the player goes, however wide it is");
	Check(IsPropGroupNeeded(view, farAhead, reach, true), "a far piece on the screen stays");
	Check(!IsPropGroupNeeded(view, farAhead, reach, false), "a far piece with nothing on the screen goes");
	Check(IsPropGroupNeeded(view, reachesNear, reach, false), "a piece that reaches the player stays");
	Check(IsPropGroupNeeded(view, farBehind, 0.0f, false), "without a reach every piece stays");
	Check(BoundsDistance(view.origin, farAhead) == 4900.0f, "the distance ends at the near side of a piece");

	Check(!IsPropNeeded(view, near, 10.0f, reach), "a tiny model behind the player goes even when it is near");
	Check(LargestSharedModel({ 300, 100, 200, 900, 1500 }, 1000, 10000) == 900, "models up to the limit share the buffers");
	Check(LargestSharedModel({ 300, 100, 200, 900, 1500 }, 1000, 700) == 300, "the small ones stay when the room is short");
	Check(LargestSharedModel({ 100, 300, 300, 300 }, 1000, 700) == 100, "models of one size are taken together or not");
	Check(LargestSharedModel({}, 1000, 700) == 0, "a map without models shares nothing");

	const ViewCone unknown;
	Check(IsPropNeeded(unknown, behind, 300.0f, reach), "without a view every direction counts as seen");
	Check(ViewHalfAngle(0.0f, 0.0f) > 3.1f, "a missing projection sees everything");

	std::printf(failures == 0 ? "PropReachTests passed\n" : "PropReachTests: %d failed\n", failures);
	return failures;
}
