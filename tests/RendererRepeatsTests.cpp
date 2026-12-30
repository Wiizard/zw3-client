#include <cstdio>
#include <cstdlib>
#include <limits>

#include "../src/Components/Modules/RendererRepeats.hpp"

using namespace Components::RendererRepeats;

#define CHECK(condition) do { if (!(condition)) { std::printf("line %d: %s\n", __LINE__, #condition); std::exit(1); } } while (false)

static void Textures()
{
	Memory memory;
	const int first = 0, second = 0;

	// Nothing is known at first, not even that a unit is empty
	CHECK(!memory.HasTexture(0, nullptr));
	CHECK(memory.HasTexture(0, nullptr));
	CHECK(!memory.HasTexture(0, &first));
	CHECK(memory.HasTexture(0, &first));
	CHECK(!memory.HasTexture(1, &first));
	CHECK(!memory.HasTexture(0, &second));
	CHECK(!memory.HasTexture(0, &first));
	CHECK(memory.HasTexture(1, &first));

	memory.ForgetTexture(1);
	CHECK(memory.HasTexture(0, &first));
	CHECK(!memory.HasTexture(1, &first));

	memory.Forget();
	CHECK(!memory.HasTexture(0, &first));

	// The units of the vertex shader have numbers far above, they always go through
	CHECK(!memory.HasTexture(257, &first));
	CHECK(!memory.HasTexture(257, &first));
	memory.ForgetTexture(257);
}

static void Constants()
{
	Memory memory;
	float values[Memory::longestRun + 1][4]{};

	for (auto& value : values)
	{
		value[0] = 1.0f;
	}

	CHECK(!memory.HasConstants(3, values[0], 2));
	CHECK(memory.HasConstants(3, values[0], 2));
	CHECK(memory.HasConstants(4, values[0], 1));
	// One of the three is not known yet
	CHECK(!memory.HasConstants(3, values[0], 3));
	CHECK(memory.HasConstants(3, values[0], 3));

	values[1][3] = 2.0f;
	CHECK(!memory.HasConstants(3, values[0], 2));
	CHECK(memory.HasConstants(3, values[0], 2));

	// Plus and minus zero are different values, and no number is equal to itself here
	values[0][1] = -0.0f;
	CHECK(!memory.HasConstants(3, values[0], 1));
	values[0][1] = std::numeric_limits<float>::quiet_NaN();
	CHECK(!memory.HasConstants(3, values[0], 1));
	CHECK(memory.HasConstants(3, values[0], 1));

	// A long run goes through and leaves nothing known behind
	CHECK(!memory.HasConstants(0, values[0], Memory::longestRun + 1));
	CHECK(!memory.HasConstants(0, values[0], Memory::longestRun + 1));
	CHECK(!memory.HasConstants(3, values[0], 1));

	// What the device refuses is left to the device
	CHECK(!memory.HasConstants(Memory::constantCount - 1, values[0], 2));
	CHECK(!memory.HasConstants(Memory::constantCount, values[0], 1));
	CHECK(!memory.HasConstants(0xFFFFFFFF, values[0], 2));
	CHECK(!memory.HasConstants(0, nullptr, 1));
	CHECK(!memory.HasConstants(0, values[0], 0));
	CHECK(!memory.HasConstants(Memory::constantCount - 1, values[0], 1));
	CHECK(memory.HasConstants(Memory::constantCount - 1, values[0], 1));

	memory.Forget();
	CHECK(!memory.HasConstants(Memory::constantCount - 1, values[0], 1));
}

int main()
{
	Textures();
	Constants();
	std::puts("RendererRepeats tests passed");
}
