#include "Components/Modules/SnapshotEntityCount.hpp"

#include <Windows.h>

#include <cstring>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace Fix = Components::SnapshotEntityCount;

static void Require(bool condition, const char* message)
{
	if (!condition) throw std::runtime_error(message);
}

struct Frame { int counted; int copied; };

// The loop of the game around its own bytes: every entity passes the twelve bytes, then the copy.
// int Loop(int entities, int* copied), returns the count that the game stores for the frame.
static Frame Build(const std::array<std::uint8_t, Fix::length>& bytes, int entities)
{
	std::vector<std::uint8_t> code =
	{
		0x41, 0x56,       // push r14
		0x45, 0x31, 0xF6, // xor r14d, r14d
		0x31, 0xC0,       // xor eax, eax: the entity
		0x39, 0xC8,       // cmp eax, ecx
		0x7D, 0x00,       // jge end, set below
	};
	const std::size_t emptyJump = code.size();
	const std::size_t loop = code.size();
	code.insert(code.end(), bytes.begin(), bytes.end());
	const std::size_t behindBytes = code.size();
	code.insert(code.end(), { 0xFF, 0x02 }); // inc dword ptr [rdx]: the copy
	code.insert(code.end(), { 0xFF, 0xC0 }); // inc eax
	code.insert(code.end(), { 0x39, 0xC8 }); // cmp eax, ecx
	code.insert(code.end(), { 0x7C, 0x00 }); // jl loop
	code.back() = static_cast<std::uint8_t>(static_cast<int>(loop) - static_cast<int>(code.size()));

	// The game's jump leads 0x34 bytes behind its own, so the end stands there.
	const std::size_t end = behindBytes + 0x34;
	Require(code.size() <= end, "The test loop does not fit before the jump's target");
	code.insert(code.end(), { 0xEB, static_cast<std::uint8_t>(end - code.size() - 2) }); // jmp end
	code.resize(end, 0xCC);
	code[emptyJump - 1] = static_cast<std::uint8_t>(end - emptyJump);
	code.insert(code.end(), { 0x44, 0x89, 0xF0 }); // mov eax, r14d
	code.insert(code.end(), { 0x41, 0x5E, 0xC3 }); // pop r14, ret

	void* const memory = VirtualAlloc(nullptr, code.size(), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
	Require(memory, "No memory for the test loop");
	std::memcpy(memory, code.data(), code.size());
	DWORD old = 0;
	Require(VirtualProtect(memory, code.size(), PAGE_EXECUTE_READ, &old), "The test loop cannot run");
	FlushInstructionCache(GetCurrentProcess(), memory, code.size());

	Frame frame{};
	frame.counted = reinterpret_cast<int(*)(int, int*)>(memory)(entities, &frame.copied);
	VirtualFree(memory, 0, MEM_RELEASE);
	return frame;
}

int main()
{
	try
	{
		// the fault itself, so that the test is known to see it
		const Frame full = Build(Fix::stock, 1024);
		Require(full.counted == 1024 && full.copied == 1023, "The game's own bytes do not show the fault");

		for (const int entities : { 0, 1, 889, 1022, 1023, 1024, 1025, 1500, 2048 })
		{
			const Frame frame = Build(Fix::patched, entities);
			const int expected = entities < 1024 ? entities : 1024;
			Require(frame.copied == frame.counted, "The frame counts an entity that was not copied");
			Require(frame.counted == expected, "The frame lost an entity or grew beyond its limit");

			if (entities < 1024)
			{
				const Frame before = Build(Fix::stock, entities);
				Require(before.counted == frame.counted && before.copied == frame.copied, "A smaller frame changed");
			}
		}

		// the two pieces that ClientSlots writes put together
		std::array<std::uint8_t, Fix::length> written{};
		const auto first = Fix::Part<0, 7>(Fix::patched);
		const auto second = Fix::Part<7, 5>(Fix::patched);
		std::memcpy(written.data(), first.data(), 7);
		std::memcpy(written.data() + 7, second.data(), 5);
		Require(written == Fix::patched, "The two pieces do not give the whole change");

		std::cout << "Snapshot entity count tests passed\n";
		return 0;
	}
	catch (const std::exception& error)
	{
		std::cerr << error.what() << "\n";
		return 1;
	}
}
