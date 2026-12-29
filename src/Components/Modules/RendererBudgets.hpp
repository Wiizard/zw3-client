#pragma once

#include "RenderBudgetPolicy.hpp"

namespace Components::RendererBudgets
{
	struct Patch
	{
		std::uintptr_t address;
		std::vector<std::uint8_t> expected;
		std::size_t offset;
		std::int64_t value;
		std::size_t width = 4;
	};

	// Validate and unlock every page before changing any instruction. A mismatch
	// leaves the complete budget group stock, including its backing storage.
	inline bool Commit(const std::vector<Patch>& patches)
	{
		SYSTEM_INFO info{};
		GetSystemInfo(&info);
		std::map<std::uintptr_t, DWORD> pages;
		for (const auto& patch : patches)
		{
			if ((patch.width != 1 && patch.width != 4) || patch.offset + patch.width > patch.expected.size()
				|| (patch.width == 4 && (patch.value < INT32_MIN || patch.value > INT32_MAX))
				|| (patch.width == 1 && (patch.value < 0 || patch.value > UINT8_MAX))
				|| !Utils::Hook::MatchesBytes(patch.address, patch.expected.data(), patch.expected.size()))
			{
				return false;
			}
			const auto begin = Utils::Hook::Rebase(patch.address);
			const auto end = begin + patch.expected.size() - 1;
			for (auto page = begin & ~(std::uintptr_t(info.dwPageSize) - 1); page <= end; page += info.dwPageSize)
			{
				pages.try_emplace(page, 0);
			}
		}
		for (auto& [page, protection] : pages)
		{
			if (!VirtualProtect(reinterpret_cast<void*>(page), info.dwPageSize, PAGE_EXECUTE_READWRITE, &protection))
			{
				for (auto& [priorPage, priorProtection] : pages)
				{
					if (!priorProtection) continue;
					DWORD unused;
					VirtualProtect(reinterpret_cast<void*>(priorPage), info.dwPageSize, priorProtection, &unused);
				}
				return false;
			}
		}
		for (const auto& patch : patches)
		{
			const auto value = static_cast<std::int32_t>(patch.value);
			std::memcpy(reinterpret_cast<void*>(Utils::Hook::Rebase(patch.address) + patch.offset), &value, patch.width);
		}
		for (auto& [page, protection] : pages)
		{
			DWORD unused;
			FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(page), info.dwPageSize);
			VirtualProtect(reinterpret_cast<void*>(page), info.dwPageSize, protection, &unused);
		}
		return true;
	}

	inline Patch Rip(std::uintptr_t address, std::initializer_list<std::uint8_t> bytes, std::uintptr_t target)
	{
		return { address, bytes, 3, static_cast<std::int64_t>(target) - static_cast<std::int64_t>(Utils::Hook::Rebase(address) + bytes.size()) };
	}

	inline std::uint32_t lightingPatchCapacity = 4096;

	inline unsigned AppendNativeFloatLightingModel(unsigned modelIndex, unsigned lod,
		std::uint16_t* models, unsigned* counts)
	{
		using NativeMethod = unsigned(*)(unsigned, unsigned, std::uint16_t*, unsigned*);
		const auto original = reinterpret_cast<NativeMethod>(Utils::Hook::Rebase(0x14005FBC0));
		const auto height = *reinterpret_cast<const unsigned*>(Utils::Hook::Rebase(0x1494409E0));
		if (height <= 256) return original(modelIndex, lod, models, counts);
		// The transformed-vertex cache stores lighting coordinates in bytes. Its Y
		// coordinate aliases above 4096 atlas slots. Use the engine's ordinary rigid
		// or deformed model methods instead: they pass full-precision c8 to TEXCOORD6.
		// This is the exact noncached branch of the guarded native method selector.
		const auto dpvs = *reinterpret_cast<const std::uint8_t* const*>(Utils::Hook::Rebase(0x148CCC9B0));
		const auto draws = *reinterpret_cast<const std::uint8_t* const*>(dpvs + 0x88);
		const auto model = *reinterpret_cast<const void* const*>(draws + std::size_t(modelIndex) * 0x58 + 0x38);
		const void* surfaces = nullptr;
		using NativeSurfaces = unsigned(*)(const void*, const void**, unsigned);
		const auto count = reinterpret_cast<NativeSurfaces>(Utils::Hook::Rebase(0x1402BC1D0))(model, &surfaces, lod);
		unsigned method = lod * 4;
		for (unsigned i = 0; i < count; ++i)
		{
			if (static_cast<const std::uint8_t*>(surfaces)[std::size_t(i) * 0x58 + 1])
			{
				++method;
				break;
			}
		}
		const auto slot = counts[method]++;
		models[std::size_t(method) * 128 + slot] = static_cast<std::uint16_t>(modelIndex);
		return method;
	}

	inline std::intptr_t sceneSurfaceOffset = 0x42980;

	inline bool RaiseStaticLightingAndSceneSurfaces()
	{
		using namespace RenderBudgetPolicy;
		auto* const storage = static_cast<std::uint8_t*>(Utils::Hook::AllocateDataNear(0x14003D466, cacheBytes));
		if (!storage) return false;
		const auto base = reinterpret_cast<std::uintptr_t>(storage);
		const auto image = Utils::Hook::Rebase(0x140000000);
		auto* const patchStorage = static_cast<std::uint8_t*>(Utils::Hook::AllocateDataNear(0x14003D418, lightingPatchStorageBytes));
		if (!patchStorage)
		{
			VirtualFree(storage, 0, MEM_RELEASE);
			return false;
		}
		// Both native frame buffers retain their original address and spacing.
		// Relocate only the list: frontEnd + displacement selects the matching list
		// for both producers and the backend consumer, without sharing frames.
		const auto patchDisplacement = reinterpret_cast<std::int64_t>(patchStorage)
			- static_cast<std::int64_t>(Utils::Hook::Rebase(0x149145900));
		auto* const sceneStorage = static_cast<std::uint8_t*>(Utils::Hook::AllocateDataNear(0x140028D50, 2 * backEndDataStride));
		if (!sceneStorage)
		{
			VirtualFree(storage, 0, MEM_RELEASE);
			VirtualFree(patchStorage, 0, MEM_RELEASE);
			return false;
		}
		const auto sceneDisplacement = reinterpret_cast<std::int64_t>(sceneStorage)
			- static_cast<std::int64_t>(Utils::Hook::Rebase(0x149145900));
		std::vector<Patch> patches =
		{
			Rip(0x14003D466, {0x4c,0x8d,0x05,0x93,0x36,0x40,0x09}, base),
			Rip(0x14003D582, {0x4c,0x8d,0x05,0x77,0x35,0x40,0x09}, base),
			Rip(0x140021EDC, {0x48,0x8d,0x0d,0x1d,0x24,0x42,0x09}, base + modelBits),
			Rip(0x14003DD13, {0x48,0x8d,0x35,0xe6,0x65,0x40,0x09}, base + modelBits),
			{0x14001BBD8, {0x2b,0x84,0x8b,0x00,0x9b,0x44,0x09}, 3, static_cast<std::int64_t>(base + frameStamps) - static_cast<std::int64_t>(image)},
			{0x14001BBEA, {0x66,0x89,0x8c,0x43,0x00,0x0b,0x44,0x09}, 4, static_cast<std::int64_t>(base) - static_cast<std::int64_t>(image)},
			{0x14003D4C1, {0x41,0x3b,0x94,0xa8,0x00,0x90,0x00,0x00}, 4, frameStamps},
			{0x14003D4CB, {0x41,0x0f,0xb7,0x84,0x68,0x00,0x58,0x00,0x00}, 5, modelIds},
			{0x14003D5AE, {0x66,0x45,0x89,0xa4,0x40,0x00,0x58,0x00,0x00}, 5, modelIds},
			{0x14003D5D1, {0x09,0x82,0x00,0x38,0x00,0x00}, 2, modelBits},
			{0x14003D5E9, {0x41,0x89,0x84,0x88,0x00,0x90,0x00,0x00}, 4, frameStamps},
			{0x14003E477, {0x81,0xfa,0x00,0x08,0x00,0x00}, 2, minimumStaticLighting},
			{0x14003E497, {0x81,0xfa,0x00,0x08,0x00,0x00}, 2, minimumStaticLighting},
			{0x14003D401, {0x48,0x81,0xff,0x00,0x10,0x00,0x00}, 3, lightingPatchEntries},
			{0x14003DC12, {0x49,0x81,0xfe,0x00,0x10,0x00,0x00}, 3, lightingPatchEntries},
			{0x14003D418, {0x48,0x81,0xc3,0xa8,0x96,0x10,0x00}, 3, patchDisplacement},
			{0x14003DC35, {0x48,0x8d,0x93,0xa8,0x96,0x10,0x00}, 3, patchDisplacement},
			{0x14004FC74, {0x48,0x8d,0x8a,0xa8,0x96,0x10,0x00}, 3, patchDisplacement},
		};
		// Every native producer and consumer uses the same relocated frame arena.
		// Preserve the ushort token in four-byte units; no record format is widened.
		const std::vector<Patch> scenePatches =
		{
			{0x1400200E1, {0x49,0x81,0xc1,0x88,0x29,0x04,0x00}, 3, sceneDisplacement + 0x8},
			{0x1400201DE, {0x48,0x81,0xc6,0x80,0x29,0x04,0x00}, 3, sceneDisplacement},
			{0x1400203B7, {0x49,0x81,0xc6,0x80,0x29,0x04,0x00}, 3, sceneDisplacement},
			{0x14002840C, {0x49,0x81,0xc2,0x88,0x29,0x04,0x00}, 3, sceneDisplacement + 0x8},
			{0x140028571, {0x49,0x81,0xc2,0x88,0x29,0x04,0x00}, 3, sceneDisplacement + 0x8},
			{0x140028D50, {0x4c,0x8d,0x9a,0x80,0x29,0x04,0x00}, 3, sceneDisplacement},
			{0x140028D7A, {0x81,0xe9,0x80,0x29,0x04,0x00}, 2, sceneDisplacement},
			{0x1400302CB, {0x48,0x05,0x80,0x29,0x04,0x00}, 2, sceneDisplacement},
			{0x140065535, {0x48,0x81,0xc7,0x80,0x29,0x04,0x00}, 3, sceneDisplacement},
			{0x1400759C6, {0x0f,0xb7,0x84,0x8a,0x92,0x29,0x04,0x00}, 4, sceneDisplacement + 0x12},
			{0x140075E86, {0x43,0x0f,0xb7,0x84,0xbe,0x92,0x29,0x04,0x00}, 5, sceneDisplacement + 0x12},
			{0x140076029, {0x43,0x0f,0xb7,0x8c,0xbe,0x94,0x29,0x04,0x00}, 5, sceneDisplacement + 0x14},
			{0x1400760A0, {0x43,0x0f,0xb6,0x84,0xbe,0x98,0x29,0x04,0x00}, 5, sceneDisplacement + 0x18},
			{0x1400760AD, {0x43,0x0f,0xb6,0x84,0xbe,0x99,0x29,0x04,0x00}, 5, sceneDisplacement + 0x19},
			{0x1400760BD, {0x43,0x0f,0xb6,0x84,0xbe,0x9a,0x29,0x04,0x00}, 5, sceneDisplacement + 0x1A},
			{0x1400760D1, {0x43,0x0f,0xb6,0x84,0xbe,0x9b,0x29,0x04,0x00}, 5, sceneDisplacement + 0x1B},
			{0x1400762F3, {0x43,0x0f,0x10,0x84,0xbe,0xac,0x29,0x04,0x00}, 5, sceneDisplacement + 0x2C},
			{0x14007630E, {0xf2,0x43,0x0f,0x10,0x8c,0xbe,0xbc,0x29,0x04,0x00}, 6, sceneDisplacement + 0x3C},
			{0x140076320, {0x43,0x8b,0x84,0xbe,0xc4,0x29,0x04,0x00}, 4, sceneDisplacement + 0x44},
			{0x14007632E, {0xf3,0x43,0x0f,0x10,0x84,0xbe,0xa8,0x29,0x04,0x00}, 6, sceneDisplacement + 0x28},
			{0x140076422, {0x4b,0x8b,0x94,0xbe,0xa0,0x29,0x04,0x00}, 4, sceneDisplacement + 0x20},
			{0x140077954, {0x48,0x8b,0x94,0x9e,0x80,0x29,0x04,0x00}, 4, sceneDisplacement},
			{0x14007797A, {0x48,0x8b,0x9c,0x9e,0x88,0x29,0x04,0x00}, 4, sceneDisplacement + 0x8},
			{0x14007BD98, {0x49,0x8d,0xbd,0x80,0x29,0x04,0x00}, 3, sceneDisplacement},
			{0x14007C116, {0x48,0x8d,0x3c,0x8d,0x80,0x29,0x04,0x00}, 4, sceneDisplacement},
			{0x14007C2C4, {0x4b,0x8b,0x9c,0xb7,0xa0,0x29,0x04,0x00}, 4, sceneDisplacement + 0x20},
			{0x14007C344, {0x43,0x2b,0x84,0xb7,0x80,0x29,0x04,0x00}, 4, sceneDisplacement},
			{0x14007C356, {0x49,0x8d,0xb7,0xc4,0x29,0x04,0x00}, 3, sceneDisplacement + 0x44},
			{0x14007C455, {0xf3,0x43,0x0f,0x10,0xb4,0xb7,0xa8,0x29,0x04,0x00}, 6, sceneDisplacement + 0x28},
			// These consumers add the arena base before scaling ushort tokens by four.
			{0x1400752E2, {0x48,0x05,0x60,0x0a,0x01,0x00}, 2, sceneDisplacement / 4},
			{0x14007561A, {0x49,0x81,0xc4,0x60,0x0a,0x01,0x00}, 3, sceneDisplacement / 4},
			{0x1400756E9, {0x48,0x81,0xc2,0x60,0x0a,0x01,0x00}, 3, sceneDisplacement / 4},
			{0x1400758E5, {0x48,0x81,0xc2,0x60,0x0a,0x01,0x00}, 3, sceneDisplacement / 4},
			{0x14007B713, {0x48,0x81,0xc6,0x60,0x0a,0x01,0x00}, 3, sceneDisplacement / 4},
			{0x14007BC0F, {0x48,0x81,0xc6,0x60,0x0a,0x01,0x00}, 3, sceneDisplacement / 4},
			// Native pointer-to-token encoders subtract the arena offset modulo 18 bits.
			// Use the complete signed displacement; their final ushort cast preserves the ABI.
			{0x1400206E7, {0x48,0x81,0xe9,0x80,0x29,0x00,0x00}, 3, sceneDisplacement},
			{0x1400208D3, {0x48,0x81,0xea,0x80,0x29,0x00,0x00}, 3, sceneDisplacement},
			{0x140028D26, {0x3d,0x00,0x00,0x02,0x00}, 1, sceneSurfaceBytes},
			{0x140030290, {0x3d,0x00,0x00,0x02,0x00}, 1, sceneSurfaceBytes},
			{0x140065417, {0x3d,0x00,0x00,0x02,0x00}, 1, sceneSurfaceBytes},
		};
		patches.insert(patches.end(), scenePatches.begin(), scenePatches.end());

		const std::pair<std::uintptr_t, std::array<std::uint8_t, 5>> methodCalls[] =
		{
			{0x140060753, {0xe8,0x68,0xf4,0xff,0xff}},
			{0x140060C30, {0xe8,0x8b,0xef,0xff,0xff}},
			{0x140061207, {0xe8,0xb4,0xe9,0xff,0xff}},
			{0x14006195B, {0xe8,0x60,0xe2,0xff,0xff}},
		};
		const auto relay = Utils::Hook::Trampoline(Utils::Hook::Rebase(methodCalls[0].first),
			reinterpret_cast<std::uintptr_t>(AppendNativeFloatLightingModel));
		if (!relay)
		{
			VirtualFree(storage, 0, MEM_RELEASE);
			VirtualFree(patchStorage, 0, MEM_RELEASE);
			VirtualFree(sceneStorage, 0, MEM_RELEASE);
			return false;
		}
		for (const auto& [address, bytes] : methodCalls)
		{
			patches.push_back({address, {bytes.begin(), bytes.end()}, 1,
				static_cast<std::int64_t>(relay) - static_cast<std::int64_t>(Utils::Hook::Rebase(address) + 5)});
		}

		if (!Commit(patches))
		{
			VirtualFree(storage, 0, MEM_RELEASE);
			VirtualFree(patchStorage, 0, MEM_RELEASE);
			VirtualFree(sceneStorage, 0, MEM_RELEASE);
			return false;
		}
		sceneSurfaceOffset = static_cast<std::intptr_t>(sceneDisplacement);
		lightingPatchCapacity = lightingPatchEntries;
		// Keep native capacity, frame counters, texture sizing and cache invalidation.
		// The native initializer sizes the GPU atlas from the new minimum as before.
		return true;
	}

	inline bool RaiseWorkerQueues()
	{
		using namespace RenderBudgetPolicy;
		auto* const storage = static_cast<std::uint8_t*>(Utils::Hook::AllocateDataNear(0x1400473DE, worker9Bytes + worker11Bytes));
		if (!storage) return false;
		const auto base = reinterpret_cast<std::uintptr_t>(storage);
		const std::vector<Patch> patches =
		{
			Rip(0x1400473DE, {0x48,0x8d,0x05,0x4b,0x98,0x42,0x09}, base),
			Rip(0x140047416, {0x48,0x8d,0x05,0x13,0xc0,0x42,0x09}, base + worker9Bytes),
			{0x1400474F9, {0xc7,0x05,0x1d,0x91,0x42,0x09,0x00,0x18,0x00,0x00}, 6, worker9Bytes},
			{0x140047549, {0xc7,0x05,0xcd,0x91,0x42,0x09,0x00,0x20,0x00,0x00}, 6, worker11Bytes},
		};
		if (!Commit(patches))
		{
			VirtualFree(storage, 0, MEM_RELEASE);
			return false;
		}
		// Native initialization derives maximum command counts from bytes / stride.
		// Command payload layouts and all producer/consumer synchronization stay stock.
		return true;
	}

	struct ModelCommandStream
	{
		std::uint32_t kind;
		std::uint32_t padding;
		std::uint8_t* data;
		std::uint32_t used;
		std::uint32_t capacity;
	};
	static_assert(sizeof(ModelCommandStream) == 24 && offsetof(ModelCommandStream, used) == 16);
	inline std::uint8_t* modelCommandStorage = nullptr;
	inline std::atomic_uint modelCommandPeakRecords = 0;
	inline std::atomic_uint modelCommandRejectedStreams = 0;

	inline unsigned AppendModelCommand(void* model, unsigned lod, const std::uint16_t* models,
		unsigned count, ModelCommandStream* stream, unsigned* flags, std::uint16_t* token)
	{
		using namespace RenderBudgetPolicy;
		const auto original = Utils::Hook::Rebase(0x149145900);
		const auto address = reinterpret_cast<std::uintptr_t>(stream->data);
		if (!stream->used && address >= original && address < original + 2 * backEndDataStride)
		{
			const auto frame = (address - original) / backEndDataStride;
			const auto offset = (address - original) % backEndDataStride;
			if (offset >= 0xD2F80 && offset < 0x1096A8 && (offset - 0xD2F80) % 0x800 == 0)
			{
				const auto pass = frame * 128 + (offset - 0xD2F80) / 0x800;
				stream->data = modelCommandStorage + pass * modelCommandPassBytes;
				stream->capacity = modelCommandPassBytes;
			}
		}
		const auto data = reinterpret_cast<std::uintptr_t>(stream->data);
		const auto pool = reinterpret_cast<std::uintptr_t>(modelCommandStorage);
		// All known native producers use the two original frame arenas. Refuse an
		// unknown layout rather than mixing byte offsets with record-index tokens.
		if (!pool || data < pool || data >= pool + modelCommandStorageBytes
			|| (data - pool) % modelCommandPassBytes || stream->used % modelCommandSlotBytes
			|| count > (modelCommandSlotBytes - 13) / 2)
		{
			++modelCommandRejectedStreams;
			reinterpret_cast<void(*)(int)>(Utils::Hook::Rebase(0x14003EAE0))(14);
			return 0;
		}
		const auto slot = static_cast<std::uint32_t>(stream->used / modelCommandSlotBytes);
		// Native construction still handles cached/noncached records, their model
		// IDs, surface pointers and the original overflow warning at full capacity.
		const auto result = reinterpret_cast<unsigned(*)(void*, unsigned, const std::uint16_t*, unsigned,
			ModelCommandStream*, unsigned*, std::uint16_t*)>(Utils::Hook::Rebase(0x14005ED40))
			(model, lod, models, count, stream, flags, token);
		if (result)
		{
			*token = static_cast<std::uint16_t>(slot * 4);
			stream->used = static_cast<std::uint32_t>((slot + 1) * modelCommandSlotBytes);
			auto peak = modelCommandPeakRecords.load();
			while (peak < slot + 1 && !modelCommandPeakRecords.compare_exchange_weak(peak, slot + 1)) {}
		}
		return result;
	}

	inline bool RaiseModelCommands()
	{
		using namespace RenderBudgetPolicy;
		const std::pair<std::uintptr_t, std::array<std::uint8_t, 5>> calls[] =
		{
			{0x14005F369, {0xe8,0xd2,0xf9,0xff,0xff}},
			{0x14005F4C0, {0xe8,0x7b,0xf8,0xff,0xff}},
			{0x14005F663, {0xe8,0xd8,0xf6,0xff,0xff}},
			{0x14005F7C1, {0xe8,0x7a,0xf5,0xff,0xff}},
			{0x14005F9AD, {0xe8,0x8e,0xf3,0xff,0xff}},
			{0x14005FB78, {0xe8,0xc3,0xf1,0xff,0xff}},
		};
		std::vector<Patch> patches =
		{
			{0x14007672E, {0xc1,0xe2,0x02}, 2, modelCommandSlotShift, 1},
			{0x140076803, {0x41,0xc1,0xe4,0x02}, 3, modelCommandSlotShift, 1},
			{0x140076B2F, {0xc1,0xe2,0x02}, 2, modelCommandSlotShift, 1},
			{0x14007B159, {0xc1,0xe3,0x02}, 2, modelCommandSlotShift, 1},
			{0x14007B33F, {0xc1,0xe2,0x02}, 2, modelCommandSlotShift, 1},
			{0x14007B4B2, {0x41,0xc1,0xe0,0x02}, 3, modelCommandSlotShift, 1},
		};
		for (const auto& patch : patches)
		{
			if (!Utils::Hook::MatchesBytes(patch.address, patch.expected.data(), patch.expected.size())) return false;
		}
		for (const auto& [address, bytes] : calls)
		{
			if (!Utils::Hook::MatchesBytes(address, bytes.data(), bytes.size())) return false;
		}
		auto* storage = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, modelCommandStorageBytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
		if (!storage) return false;
		const auto relay = Utils::Hook::Trampoline(Utils::Hook::Rebase(calls[0].first), reinterpret_cast<std::uintptr_t>(AppendModelCommand));
		if (!relay)
		{
			VirtualFree(storage, 0, MEM_RELEASE);
			return false;
		}
		for (const auto& [address, bytes] : calls)
		{
			patches.push_back({address, {bytes.begin(), bytes.end()}, 1,
				static_cast<std::int64_t>(relay) - static_cast<std::int64_t>(Utils::Hook::Rebase(address) + 5)});
		}
		if (!Commit(patches))
		{
			VirtualFree(storage, 0, MEM_RELEASE);
			return false;
		}
		modelCommandStorage = storage;
		return true;
	}

	struct MaterialStream
	{
		std::uint32_t key;
		std::uint32_t padding;
		std::uint16_t* header;
		std::uint32_t count;
		std::uint32_t padding2;
		std::uint16_t* begin;
		std::uint16_t* cursor;
		std::uint16_t* end;
	};
	static_assert(sizeof(MaterialStream) == 0x30);
	static_assert(offsetof(MaterialStream, begin) == 0x18 && offsetof(MaterialStream, end) == 0x28);

	struct StreamStorage
	{
		std::unique_ptr<std::uint16_t[]> words;
		std::size_t count = 0;
	};

	inline std::mutex streamMutex;
	inline std::map<std::uintptr_t, StreamStorage> streams;
	inline std::size_t streamBytes = 0;
	inline std::atomic_uint streamFallbacks = 0;
	constexpr std::size_t streamMemoryLimit = 128 * 1024 * 1024;
	constexpr std::size_t materialStreamScale = 16;

	inline void GrowMaterialStream(MaterialStream* stream)
	{
		// Native front-end buffers are double-buffered. Key storage by the original
		// stream address, not by a stack descriptor or a render-thread/frame guess.
		// It is reused only when the engine reuses that same original buffer.
		if (stream->cursor != stream->begin || stream->header || stream->count
			|| stream->key != UINT32_MAX || !stream->begin)
		{
			return;
		}
		const auto begin = reinterpret_cast<std::uintptr_t>(stream->begin);
		const auto end = reinterpret_cast<std::uintptr_t>(stream->end);
		if (end <= begin || (end - begin) % sizeof(std::uint16_t) || end - begin > 0x8000)
		{
			++streamFallbacks;
			return;
		}
		const auto count = (end - begin) / sizeof(std::uint16_t) * materialStreamScale;
		std::lock_guard lock(streamMutex);
		auto entry = streams.find(begin);
		const auto oldCount = entry == streams.end() ? 0 : entry->second.count;
		if (count > oldCount)
		{
			const auto extra = (count - oldCount) * sizeof(std::uint16_t);
			if (extra > streamMemoryLimit - streamBytes)
			{
				++streamFallbacks;
				return;
			}
			auto words = std::unique_ptr<std::uint16_t[]>(new (std::nothrow) std::uint16_t[count]);
			if (!words)
			{
				++streamFallbacks;
				return;
			}
			if (entry == streams.end())
			{
				try { entry = streams.try_emplace(begin).first; }
				catch (const std::bad_alloc&)
				{
					++streamFallbacks;
					return;
				}
			}
			entry->second.words = std::move(words);
			entry->second.count = count;
			streamBytes += extra;
		}
		stream->begin = entry->second.words.get();
		stream->cursor = stream->begin;
		stream->end = stream->begin + entry->second.count;
	}

	inline void AppendMaterial(MaterialStream* stream, std::uint32_t key, std::uint16_t model)
	{
		GrowMaterialStream(stream);
		// Preserve native packing, ordering, delayed-material handling and warnings.
		reinterpret_cast<void(*)(MaterialStream*, std::uint32_t, std::uint16_t)>(Utils::Hook::Rebase(0x14005EFE0))(stream, key, model);
	}

	inline bool RaiseMaterialStreams()
	{
		const std::pair<std::uintptr_t, std::array<std::uint8_t, 5>> calls[] =
		{
			{0x14005F1BD, {0xe8,0x1e,0xfe,0xff,0xff}},
			{0x14005F424, {0xe8,0xb7,0xfb,0xff,0xff}},
			{0x14005F6E5, {0xe8,0xf6,0xf8,0xff,0xff}},
			{0x14005FA59, {0xe8,0x82,0xf5,0xff,0xff}},
			{0x14005FACE, {0xe8,0x0d,0xf5,0xff,0xff}},
			{0x1400605E3, {0xe8,0xf8,0xe9,0xff,0xff}},
			{0x140060D51, {0xe8,0x8a,0xe2,0xff,0xff}},
			{0x140061312, {0xe8,0xc9,0xdc,0xff,0xff}},
			{0x140061A61, {0xe8,0x7a,0xd5,0xff,0xff}},
		};
		for (const auto& [address, bytes] : calls)
		{
			if (!Utils::Hook::MatchesBytes(address, bytes.data(), bytes.size())) return false;
		}
		const auto relay = Utils::Hook::Trampoline(Utils::Hook::Rebase(calls[0].first), reinterpret_cast<std::uintptr_t>(AppendMaterial));
		if (!relay) return false;
		std::vector<Patch> patches;
		for (const auto& [address, bytes] : calls)
		{
			patches.push_back({address, {bytes.begin(), bytes.end()}, 1,
				static_cast<std::int64_t>(relay) - static_cast<std::int64_t>(Utils::Hook::Rebase(address) + 5)});
		}
		return Commit(patches);
	}

	// Surfaces whose sort key differs from their pass (decals, lettering, blended parts of
	// static models) wait in a second list on the stack of the pass, 128 or 256 entries long.
	struct DelayedStream
	{
		std::uint32_t lowestKey;
		std::uint32_t padding;
		std::uint64_t* entries;
		std::uint32_t count;
		std::uint32_t capacity;
	};
	static_assert(sizeof(DelayedStream) == 0x18 && offsetof(DelayedStream, entries) == 0x8
		&& offsetof(DelayedStream, count) == 0x10 && offsetof(DelayedStream, capacity) == 0x14);

	constexpr std::uint32_t delayedStreamLimit = 65536;
	inline std::atomic_uint delayedStreamPeak = 0;

	// Called when a list is full. Every reader follows the entry pointer, so the list may move.
	// The storage is keyed by the list's place on this thread's stack: a pass that uses the same
	// place again has already left the earlier one.
	inline bool GrowDelayedStream(DelayedStream* stream)
	{
		thread_local std::map<const DelayedStream*, std::vector<std::uint64_t>> storage;

		if (!stream->entries || stream->count != stream->capacity || stream->capacity >= delayedStreamLimit)
		{
			return false;
		}

		try
		{
			auto& entries = storage[stream];
			const auto capacity = std::min<std::uint32_t>(std::max<std::uint32_t>(stream->capacity * 4, 2048), delayedStreamLimit);

			if (stream->entries == entries.data())
			{
				entries.resize(capacity);
			}
			else
			{
				if (entries.size() < capacity) entries.resize(capacity);
				std::memcpy(entries.data(), stream->entries, stream->count * sizeof(std::uint64_t));
			}

			stream->entries = entries.data();
			stream->capacity = static_cast<std::uint32_t>(entries.size());
		}
		catch (const std::bad_alloc&)
		{
			return false;
		}

		auto peak = delayedStreamPeak.load();
		while (peak < stream->capacity && !delayedStreamPeak.compare_exchange_weak(peak, stream->capacity)) {}
		return true;
	}

	// Seats a call in place of the "too many delayed materials" warning of each producer. Carry
	// clear means the list has room now, and the producer goes on with its append.
	inline bool RaiseDelayedStreams()
	{
		struct Site { std::uintptr_t address; std::array<std::uint8_t, 10> stock; std::uint8_t append; std::uint8_t kind; };
		const Site sites[] =
		{
			// jump distances from behind the two-byte jump to the append itself
			{0x14005F438, {0xb9,0x10,0x00,0x00,0x00,0xe8,0x9e,0xf6,0xfd,0xff}, 8, 0},
			{0x14005F72B, {0xb9,0x10,0x00,0x00,0x00,0xe8,0xab,0xf3,0xfd,0xff}, 8, 1},
			{0x14005FA6D, {0xb9,0x10,0x00,0x00,0x00,0xe8,0x69,0xf0,0xfd,0xff}, 8, 2},
			{0x14005FADF, {0xb9,0x10,0x00,0x00,0x00,0xe8,0xf7,0xef,0xfd,0xff}, 5, 3},
		};
		for (const auto& site : sites)
		{
			if (!Utils::Hook::MatchesBytes(site.address, site.stock.data(), site.stock.size())) return false;
		}

		// lea rcx, <list> for each producer, whose registers hold the pass in different places
		const std::vector<std::uint8_t> lists[] =
		{
			{0x48,0x8d,0x4e,0x48},             // [rsi+48h]
			{0x49,0x8d,0x4c,0xcd,0x48},        // [r13+rcx*8+48h]
			{0x48,0x8d,0x4d,0x48},             // [rbp+48h]
			{0x48,0x8d,0x48,0x30},             // [rax+30h]
		};
		constexpr std::size_t stubBytes = 256;
		auto* const code = static_cast<std::uint8_t*>(Utils::Hook::AllocateDataNear(sites[0].address, stubBytes * std::size(sites)));
		if (!code) return false;

		std::vector<Patch> patches;
		for (const auto& site : sites)
		{
			std::vector<std::uint8_t> stub =
			{
				0x55,                               // push rbp
				0x50, 0x51, 0x52,                   // push rax, rcx, rdx
				0x41,0x50, 0x41,0x51,               // push r8, r9
				0x41,0x52, 0x41,0x53,               // push r10, r11
			};
			stub.insert(stub.end(), lists[site.kind].begin(), lists[site.kind].end());
			const auto target = reinterpret_cast<std::uintptr_t>(&GrowDelayedStream);
			const std::uint8_t middle[] =
			{
				0x48,0x89,0xe5,                     // mov rbp, rsp
				0x48,0x81,0xec,0x80,0x00,0x00,0x00, // sub rsp, 80h
				0x48,0x83,0xe4,0xf0,                // and rsp, -16
				0x0f,0x29,0x44,0x24,0x20,           // movaps [rsp+20h], xmm0
				0x0f,0x29,0x4c,0x24,0x30,           // movaps [rsp+30h], xmm1
				0x0f,0x29,0x54,0x24,0x40,           // movaps [rsp+40h], xmm2
				0x0f,0x29,0x5c,0x24,0x50,           // movaps [rsp+50h], xmm3
				0x0f,0x29,0x64,0x24,0x60,           // movaps [rsp+60h], xmm4
				0x0f,0x29,0x6c,0x24,0x70,           // movaps [rsp+70h], xmm5
				0x48,0xb8,                          // mov rax, GrowDelayedStream
			};
			stub.insert(stub.end(), std::begin(middle), std::end(middle));
			const auto* const raw = reinterpret_cast<const std::uint8_t*>(&target);
			stub.insert(stub.end(), raw, raw + sizeof(target));
			const std::uint8_t tail[] =
			{
				0xff,0xd0,                          // call rax
				0x3c,0x01,                          // cmp al, 1 (carry set when it did not grow)
				0x0f,0x28,0x44,0x24,0x20,           // movaps xmm0..xmm5 back
				0x0f,0x28,0x4c,0x24,0x30,
				0x0f,0x28,0x54,0x24,0x40,
				0x0f,0x28,0x5c,0x24,0x50,
				0x0f,0x28,0x64,0x24,0x60,
				0x0f,0x28,0x6c,0x24,0x70,
				0x48,0x8d,0x65,0x00,                // lea rsp, [rbp]
				0x41,0x5b, 0x41,0x5a,               // pop r11, r10
				0x41,0x59, 0x41,0x58,               // pop r9, r8
				0x5a, 0x59, 0x58,                   // pop rdx, rcx, rax
				0x5d,                               // pop rbp
				0xc3,                               // ret
			};
			stub.insert(stub.end(), std::begin(tail), std::end(tail));
			if (stub.size() > stubBytes)
			{
				VirtualFree(code, 0, MEM_RELEASE);
				return false;
			}
			auto* const place = code + site.kind * stubBytes;
			std::memcpy(place, stub.data(), stub.size());

			// call stub; jnc append; nop
			const auto distance = reinterpret_cast<std::int64_t>(place) - static_cast<std::int64_t>(Utils::Hook::Rebase(site.address) + 5);
			if (distance < INT32_MIN || distance > INT32_MAX)
			{
				VirtualFree(code, 0, MEM_RELEASE);
				return false;
			}
			const auto call = static_cast<std::uint32_t>(static_cast<std::int32_t>(distance));
			const std::uint8_t bytes[] = {0xe8, std::uint8_t(call), std::uint8_t(call >> 8), std::uint8_t(call >> 16), std::uint8_t(call >> 24),
				0x73, site.append, 0x90, 0x90, 0x90};
			for (std::size_t i = 0; i < std::size(bytes); ++i)
			{
				patches.push_back({site.address + i, {site.stock[i]}, 0, bytes[i], 1});
			}
		}
		DWORD protection;
		if (!VirtualProtect(code, stubBytes * std::size(sites), PAGE_EXECUTE_READ, &protection)
			|| !FlushInstructionCache(GetCurrentProcess(), code, stubBytes * std::size(sites)) || !Commit(patches))
		{
			VirtualFree(code, 0, MEM_RELEASE);
			return false;
		}
		return true;
	}
}
