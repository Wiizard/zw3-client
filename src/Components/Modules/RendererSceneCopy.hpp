#pragma once

#include "RendererDepthBias.hpp"

// Distortion materials read a copy of the scene that the engine makes once, before it draws the first
// of them. Converted water is a distortion material too, so the copy has no water in it, and an
// explosion's shock wave drawn over the water showed the bare ground below. The effects get a new
// copy when water has been drawn since.
namespace Components::RendererSceneCopy
{
	struct DrawContext
	{
		void* source;
		std::uint8_t* state;
	};

	using DrawList_t = bool(*)(DrawContext* context, std::uint8_t* lists);

	constexpr Utils::Hook::LeaSite worldDraw{ 0x14004A559, { 0x48, 0x8D, 0x05 }, 0x140050800 };
	constexpr Utils::Hook::LeaSite effectDraw{ 0x14004A8CB, { 0x48, 0x8D, 0x05 }, 0x140051150 };

	constexpr std::uintptr_t worldMaterials = 0x148CCC9B0;
	// lea r10, g_drawConsts, which AssetHandler moves together with the sort keys behind it
	constexpr std::uintptr_t drawConstsLea = 0x14004A574;
	constexpr std::uintptr_t renderTargetSurfaces = 0x14913B288;
	constexpr std::uintptr_t sceneCopyImage = 0x14913B2E0;

	constexpr std::size_t worldMaterialTable = 0x90;
	constexpr std::size_t materialSortKeys = 0x100;
	constexpr std::size_t effectList = 0xC8;
	constexpr std::size_t stateDevice = 0xD0;
	constexpr std::size_t stateRenderTarget = 0xB98;
	constexpr std::size_t renderTargetSize = 32;

	// Only the thread that draws the frame touches it
	inline bool isCopyOutdated = false;

	// Runs before each list of effects, when all that is solid has been drawn
	using Callback = void(*)();
	inline Callback onEffects = nullptr;

	inline unsigned int EffectSortKey(const std::uint16_t materialIndex)
	{
		const auto* const drawConsts = reinterpret_cast<const std::uint8_t*>(Utils::Hook::Rebase(drawConstsLea + 7)) + Utils::Hook::Get<std::int32_t>(drawConstsLea + 3);
		return drawConsts[materialSortKeys + (materialIndex & 0x7FFF)];
	}

	inline bool IsDistortion(const unsigned int sortKey)
	{
		const auto* world = Utils::Hook::Get<Game::GfxWorld*>(RendererDepthBias::worldAddress);
		return world && sortKey == world->sortKeyDistortion;
	}

	inline void CopyScene(const DrawContext* context)
	{
		auto* const device = *reinterpret_cast<IDirect3DDevice9**>(context->state + stateDevice);
		const int target = *reinterpret_cast<const int*>(context->state + stateRenderTarget);
		auto* const scene = Utils::Hook::Get<IDirect3DSurface9*>(renderTargetSurfaces + target * renderTargetSize);
		auto* const* const image = Utils::Hook::Get<IDirect3DTexture9**>(sceneCopyImage);

		if (!device || !scene || !image || !*image)
		{
			return;
		}

		IDirect3DSurface9* copy = nullptr;

		if (SUCCEEDED((*image)->GetSurfaceLevel(0, &copy)) && copy)
		{
			device->StretchRect(scene, nullptr, copy, nullptr, D3DTEXF_LINEAR);
			copy->Release();
		}
	}

	inline bool DrawWorld(DrawContext* context, std::uint8_t* lists)
	{
		const auto* const surface = *reinterpret_cast<const std::uint16_t* const*>(lists);
		const auto* const materials = *reinterpret_cast<const std::uint64_t* const*>(Utils::Hook::Get<std::uint8_t*>(worldMaterials) + worldMaterialTable);

		if (IsDistortion((materials[surface[1]] >> 57) & 0x3F))
		{
			isCopyOutdated = true;
		}

		return reinterpret_cast<DrawList_t>(Utils::Hook::Rebase(worldDraw.target))(context, lists);
	}

	inline bool DrawEffects(DrawContext* context, std::uint8_t* lists)
	{
		if (onEffects)
		{
			onEffects();
		}

		if (isCopyOutdated)
		{
			const auto* const surface = *reinterpret_cast<const std::uint16_t* const*>(lists + effectList);

			if (IsDistortion(EffectSortKey(surface[0])))
			{
				CopyScene(context);
				isCopyOutdated = false;
			}
		}

		return reinterpret_cast<DrawList_t>(Utils::Hook::Rebase(effectDraw.target))(context, lists);
	}

	inline bool Install()
	{
		if (!Utils::Hook::IsLeaIntact(worldDraw) || !Utils::Hook::IsLeaIntact(effectDraw))
		{
			return false;
		}

		const auto* const world = reinterpret_cast<const void*>(Utils::Hook::Trampoline(Utils::Hook::Rebase(worldDraw.address), reinterpret_cast<std::uintptr_t>(DrawWorld)));
		const auto* const effects = reinterpret_cast<const void*>(Utils::Hook::Trampoline(Utils::Hook::Rebase(effectDraw.address), reinterpret_cast<std::uintptr_t>(DrawEffects)));

		if (!world || !effects || !Utils::Hook::CanLeaReach(worldDraw, world) || !Utils::Hook::CanLeaReach(effectDraw, effects))
		{
			return false;
		}

		Utils::Hook::PointLeaAt(worldDraw, world);
		Utils::Hook::PointLeaAt(effectDraw, effects);
		return true;
	}
}
