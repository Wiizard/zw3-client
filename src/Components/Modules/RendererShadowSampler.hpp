#pragma once

#include "RendererRepeatsHooks.hpp"

// The Intel drivers run Direct3D 9 on Microsoft's D3D9On12. It notes for every texture unit that a
// shadow map is bound there and compiles the shaders for a depth comparison, but it only looks again
// when the next texture comes, not when the unit is emptied. A model that brings no normal map then
// gets a comparison with a coordinate its shader does not have, and dxilconv.dll dies on that (seen
// with the right arm of Richtofen). So a unit that loses its shadow map gets a flat normal map in
// place of nothing. This stays on without r_zw3Graphics, the crash is not one of its effects.
namespace Components::RendererShadowSampler
{
	// Entries of the render target table, the first field of each points to the target's image
	constexpr std::uintptr_t shadowMapLarge = 0x14913B3C0;
	constexpr std::uintptr_t shadowMapSmall = 0x14913B3E0;

	constexpr DWORD unitCount = 16;
	constexpr std::size_t setTextureMethod = 65;

	using SetTexture = HRESULT(WINAPI*)(IDirect3DDevice9*, DWORD, IDirect3DBaseTexture9*);
	inline SetTexture setTexture = nullptr;

	// Units with a shadow map. Only the thread that draws the frame touches these.
	inline std::uint32_t shadowUnits = 0;
	inline IDirect3DTexture9* flatNormal = nullptr;

	inline bool IsShadowMap(const IDirect3DBaseTexture9* texture)
	{
		for (const auto target : { shadowMapLarge, shadowMapSmall })
		{
			const auto* const image = Utils::Hook::Get<const Game::GfxImage*>(target);

			if (texture && image && image->texture.basemap == texture)
			{
				return true;
			}
		}

		return false;
	}

	inline HRESULT WINAPI SetTexture_Hk(IDirect3DDevice9* device, DWORD unit, IDirect3DBaseTexture9* texture)
	{
		if (unit < unitCount)
		{
			const std::uint32_t bit = 1u << unit;

			if (!texture && shadowUnits & bit)
			{
				texture = flatNormal;
			}

			if (texture)
			{
				shadowUnits = IsShadowMap(texture) ? shadowUnits | bit : shadowUnits & ~bit;
			}
		}

		const bool isReady = RendererRepeats::IsReady();

		if (isReady && RendererRepeats::known.HasTexture(unit, texture))
		{
			return D3D_OK;
		}

		const HRESULT result = setTexture(device, unit, texture);

		if (isReady && FAILED(result))
		{
			RendererRepeats::known.ForgetTexture(unit);
		}

		return result;
	}

	// Called for every frame, a new device may bring other methods
	inline void Watch(IDirect3DDevice9* device)
	{
		if (!device)
		{
			return;
		}

		if (!flatNormal)
		{
			D3DLOCKED_RECT locked{};

			if (SUCCEEDED(device->CreateTexture(1, 1, 1, D3DUSAGE_DYNAMIC, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &flatNormal, nullptr))
				&& SUCCEEDED(flatNormal->LockRect(0, &locked, nullptr, D3DLOCK_DISCARD)))
			{
				*static_cast<DWORD*>(locked.pBits) = 0x80808080;
				flatNormal->UnlockRect(0);
			}
		}

		auto** const methods = *reinterpret_cast<void***>(device);

		if (methods[setTextureMethod] != reinterpret_cast<void*>(&SetTexture_Hk))
		{
			setTexture = reinterpret_cast<SetTexture>(methods[setTextureMethod]);
			Utils::Hook::Set<void*>(&methods[setTextureMethod], reinterpret_cast<void*>(&SetTexture_Hk));
		}
	}

	// A state block binds textures without SetTexture. Call this after applying one.
	inline void Resync(IDirect3DDevice9* device)
	{
		RendererRepeats::Forget();

		for (DWORD unit = 0; unit < unitCount; ++unit)
		{
			IDirect3DBaseTexture9* texture = nullptr;

			if (SUCCEEDED(device->GetTexture(unit, &texture)) && texture)
			{
				shadowUnits = IsShadowMap(texture) ? shadowUnits | 1u << unit : shadowUnits & ~(1u << unit);
				texture->Release();
			}
		}
	}

	// The device drops everything here when it is reset
	inline void Release()
	{
		if (flatNormal)
		{
			flatNormal->Release();
			flatNormal = nullptr;
		}

		shadowUnits = 0;
	}
}
