#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

// SV_BuildClientSnapshot counts an entity before it looks whether the frame is full. The entity that
// reaches 1024 is counted but not copied, so the last entry of a full frame is whatever the ring of
// snapshot entities holds there. That is an empty entry until the ring has wrapped for the first time
// and an old entity afterwards, on which the client drops with "MSG_ReadEntityIndex: invalid delta".
// These bytes look first and count afterwards, a full frame then holds 1024 copied entities.
namespace Components::SnapshotEntityCount
{
	constexpr std::uintptr_t address = 0x14023F358;
	constexpr std::size_t length = 12;

	constexpr std::array<std::uint8_t, length> stock =
	{
		0x41, 0xFF, 0xC6,                         // inc r14d
		0x41, 0x81, 0xFE, 0x00, 0x04, 0x00, 0x00, // cmp r14d, 1024
		0x74, 0x34,                               // je 0x14023F398, behind the loop
	};

	constexpr std::array<std::uint8_t, length> patched =
	{
		0x41, 0x81, 0xFE, 0x00, 0x04, 0x00, 0x00, // cmp r14d, 1024
		0x74, 0x37,                               // je 0x14023F398
		0x41, 0xFF, 0xC6,                         // inc r14d
	};

	// Both jumps lead to the same place.
	static_assert(length + stock[11] == 9 + patched[8]);

	// ClientSlots writes at most seven bytes at once.
	template <std::size_t first, std::size_t count>
	constexpr std::array<std::uint8_t, 7> Part(const std::array<std::uint8_t, length>& bytes)
	{
		static_assert(count <= 7 && first + count <= length);
		std::array<std::uint8_t, 7> part{};

		for (std::size_t i = 0; i < count; ++i)
		{
			part[i] = bytes[first + i];
		}

		return part;
	}
}
