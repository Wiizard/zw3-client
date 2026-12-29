#pragma once

// Draws the shadow maps of the sun and the spot lights with more texels. The engine works everything
// else out from the size of a map (texel offsets, view ports, the ground one texel covers), so the
// area stays the same and its shadows get sharper. The sizes stand in the code that creates the two
// maps and in the code that chooses one for a light, and they have to agree.
namespace Components::RendererShadowSize
{
	constexpr std::uintptr_t R_InitShadowmapRenderTarget = 0x140052530;
	inline constexpr std::uintptr_t createCalls[] = { 0x140052928, 0x140052942 };

	struct Size
	{
		// A mov of the size into r13d or r11d
		std::uintptr_t place;
		std::uint8_t code[2];
		std::uint32_t texels;
	};

	inline constexpr Size sizes[] =
	{
		{ 0x1400216D8, { 0x41, 0xBD }, 1024 },
		{ 0x140021928, { 0x41, 0xBD }, 512 },
		{ 0x140061D06, { 0x41, 0xBB }, 1024 },
		{ 0x140061D25, { 0x41, 0xBB }, 512 },
	};

	inline Utils::Hook hooks[std::size(createCalls)];
	inline Dvar::Var sm_mapScale;

	// The first of the two calls of every device settles the scale for both maps
	inline std::uint32_t scale = 1;

	inline void InitShadowmapRenderTarget(int map, std::uint32_t texels, std::uint32_t parts, void* target)
	{
		if (map == 0)
		{
			// Before the first frame nobody has asked yet what this computer can take
			RendererQuality::Prepare(*Game::dx_device);
			scale = RendererUpgrades::IsOn() ? static_cast<std::uint32_t>(std::max(sm_mapScale.Get<int>(), 1)) : 1;

			D3DCAPS9 caps{};
			IDirect3DDevice9* const device = *Game::dx_device;

			if (!device || FAILED(device->GetDeviceCaps(&caps)))
			{
				scale = 1;
			}

			while (scale > 1 && texels * parts * scale > caps.MaxTextureHeight)
			{
				--scale;
			}

			for (const auto& size : sizes)
			{
				Utils::Hook::Set<std::uint32_t>(size.place + sizeof(size.code), size.texels * scale);
			}

			Logger::Print("renderer: shadow maps of {} texels\n", texels * scale);
		}

		reinterpret_cast<void(*)(int, std::uint32_t, std::uint32_t, void*)>(Utils::Hook::Rebase(R_InitShadowmapRenderTarget))(map, texels * scale, parts, target);
	}

	inline bool Install()
	{
		for (const auto call : createCalls)
		{
			if (!Utils::Hook::BranchesTo(call, R_InitShadowmapRenderTarget, HOOK_CALL))
			{
				return false;
			}
		}

		for (const auto& size : sizes)
		{
			if (!Utils::Hook::MatchesBytes(size.place, size.code, sizeof(size.code))
				|| Utils::Hook::Get<std::uint32_t>(size.place + sizeof(size.code)) != size.texels)
			{
				return false;
			}
		}

		Events::OnDvarInit([]
		{
			sm_mapScale = Dvar::Register("sm_mapScale", 2, 1, 4, Game::DVAR_ARCHIVE | Game::DVAR_LATCH, "Texels of the shadow maps, 1 is the original 1024 (needs vid_restart)");
		});

		bool isInstalled = true;

		for (std::size_t i = 0; i < std::size(createCalls); ++i)
		{
			isInstalled = hooks[i].Initialize(createCalls[i], reinterpret_cast<void*>(InitShadowmapRenderTarget), HOOK_CALL)->Install()->IsInstalled() && isInstalled;
		}

		return isInstalled;
	}
}
