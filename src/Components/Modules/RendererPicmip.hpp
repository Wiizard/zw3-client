#pragma once

// The engine picks how far it shrinks textures from the card's own video memory: below 450 MB every
// texture loses its largest size, below 900 MB the normal and specular maps do. The limits are of
// 2009, and an integrated GPU always falls below them, because it reports 128 MB of its own and
// takes the rest from system memory. The 32 bit client had to live with it, for full textures did
// not fit its address space.
//
// This client is 64 bit, so textures stay whole wherever the memory Direct3D can really use allows
// it. A choice made by hand (r_picmip_manual) is left alone.
namespace Components::RendererPicmip
{
	constexpr std::uintptr_t R_SetPicmip = 0x140037FF0;
	inline constexpr std::uintptr_t setPicmipCalls[] = { 0x140030DBA, 0x1400677F3 };
	constexpr std::uintptr_t Dvar_SetInt = 0x140287670;

	constexpr std::uintptr_t r_picmip_manual = 0x148CC6B38;
	constexpr std::uintptr_t r_specular = 0x148CC6A88;

	struct Kind
	{
		std::uintptr_t dvar;
		std::uintptr_t used;
	};

	// Colour, normal and specular maps
	inline constexpr Kind kinds[] =
	{
		{ 0x148CC6928, 0x1493D1F38 },
		{ 0x148CC6A50, 0x1493D1F3C },
		{ 0x148CC6980, 0x1493D1F40 },
	};

	constexpr unsigned int neededTextureMemory = 1024;
	constexpr std::uint64_t neededSystemMemory = 6000;

	inline Utils::Hook hooks[std::size(setPicmipCalls)];

	inline void SetPicmip()
	{
		reinterpret_cast<void(*)()>(Utils::Hook::Rebase(R_SetPicmip))();

		const auto* const manual = Utils::Hook::Get<Game::dvar_t*>(r_picmip_manual);
		IDirect3DDevice9* const device = *Game::dx_device;

		if (!RendererUpgrades::IsChosen() || !device || !manual || manual->current.enabled)
		{
			return;
		}

		MEMORYSTATUSEX memory{};
		memory.dwLength = sizeof(memory);
		GlobalMemoryStatusEx(&memory);

		const unsigned int textureMemory = device->GetAvailableTextureMem() >> 20;
		const std::uint64_t systemMemory = memory.ullTotalPhys >> 20;

		if (textureMemory < neededTextureMemory || systemMemory < neededSystemMemory)
		{
			Logger::Print("renderer: {} MB for textures and {} MB of system memory, textures stay at picmip {}\n", textureMemory, systemMemory, Utils::Hook::Get<int>(kinds[0].used));
			return;
		}

		const auto* const specular = Utils::Hook::Get<Game::dvar_t*>(r_specular);

		for (const auto& kind : kinds)
		{
			reinterpret_cast<void(*)(Game::dvar_t*, int)>(Utils::Hook::Rebase(Dvar_SetInt))(Utils::Hook::Get<Game::dvar_t*>(kind.dvar), 0);

			// With specular off the engine keeps those maps at their smallest
			if (&kind != &kinds[2] || !specular || specular->current.enabled)
			{
				*reinterpret_cast<int*>(Utils::Hook::Rebase(kind.used)) = 0;
			}
		}

		Logger::Print("renderer: {} MB for textures and {} MB of system memory, textures at full size\n", textureMemory, systemMemory);
	}

	inline bool Install()
	{
		for (const auto call : setPicmipCalls)
		{
			if (!Utils::Hook::BranchesTo(call, R_SetPicmip, HOOK_CALL))
			{
				return false;
			}
		}

		bool isInstalled = true;

		for (std::size_t i = 0; i < std::size(setPicmipCalls); ++i)
		{
			isInstalled = hooks[i].Initialize(setPicmipCalls[i], reinterpret_cast<void*>(SetPicmip), HOOK_CALL)->Install()->IsInstalled() && isInstalled;
		}

		return isInstalled;
	}
}
