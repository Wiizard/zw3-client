#pragma once

#include "PostFxShaders.hpp"
#include "RendererSceneDepth.hpp"
#include "RendererShadowSampler.hpp"

// The depth of everything that can move by itself: figures, weapons and doors. The engine draws them into
// its depth texture together with the world. Here they leave a mark in the stencil buffer on the way, and the
// world takes it away again where it is in front. What is still marked is copied into a texture of its own.
// Where both hold the same distance, such a thing is what is seen there.
namespace Components::RendererModelDepth
{
	constexpr std::uintptr_t drawDepthCall = 0x140073714;
	constexpr std::uintptr_t RB_DrawDepth = 0x140079BD0;

	using DrawList = void(*)(void*, void**);

	// The engine's list of functions that draw one kind of surface each
	struct Slot
	{
		std::uintptr_t place;
		std::uintptr_t function;
	};

	inline constexpr Slot slots[] =
	{
		{ 0x1403CEF90, 0x140077690 }, // Doors and other parts of the map
		{ 0x1403CEF98, 0x140075960 }, // Models without bones that bend
		{ 0x1403CEFA0, 0x140075C90 },
		{ 0x1403CEFA8, 0x140075240 },
	};

	using Predicate = bool(*)();

	inline Utils::Hook hook;
	inline Predicate isWanted = nullptr;
	inline IDirect3DTexture9* texture = nullptr;
	inline IDirect3DSurface9* surface = nullptr;
	inline IDirect3DVertexShader9* quad = nullptr;
	inline IDirect3DPixelShader9* copy = nullptr;
	inline IDirect3DStateBlock9* state = nullptr;
	inline IDirect3DSurface9* marks = nullptr; // The depth buffer of the engine's depth, once something is marked in it
	inline bool isOpen = false; // While the engine draws the depth
	inline bool isDrawn = false; // In this frame

	// From the first mark on everything that is drawn leaves its reference behind: 0 is the world, 1 what moves by itself
	inline constexpr std::pair<D3DRENDERSTATETYPE, DWORD> markStates[] =
	{
		{ D3DRS_STENCILENABLE, FALSE }, { D3DRS_TWOSIDEDSTENCILMODE, FALSE }, { D3DRS_STENCILFUNC, D3DCMP_ALWAYS }, { D3DRS_STENCILREF, 0 },
		{ D3DRS_STENCILMASK, 0xFF }, { D3DRS_STENCILWRITEMASK, 0xFF }, { D3DRS_STENCILPASS, D3DSTENCILOP_REPLACE },
		{ D3DRS_STENCILZFAIL, D3DSTENCILOP_KEEP }, { D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP },
	};

	template <typename T>
	void Drop(T*& object)
	{
		if (object) object->Release();
		object = nullptr;
	}

	inline void Release()
	{
		Drop(marks);
		Drop(state);
		Drop(copy);
		Drop(quad);
		Drop(surface);
		Drop(texture);
		isOpen = isDrawn = false;
	}

	inline bool Prepare(IDirect3DDevice9* device)
	{
		auto* const scene = Utils::Hook::Get<IDirect3DSurface9*>(RendererSceneDepth::floatZSurface);
		D3DSURFACE_DESC wanted{}, present{};

		if (!device || !scene || FAILED(scene->GetDesc(&wanted)))
		{
			return false;
		}

		if (surface && (FAILED(surface->GetDesc(&present)) || present.Width != wanted.Width || present.Height != wanted.Height))
		{
			Release();
		}

		if (!surface && (FAILED(device->CreateTexture(wanted.Width, wanted.Height, 1, D3DUSAGE_RENDERTARGET, wanted.Format, D3DPOOL_DEFAULT, &texture, nullptr))
			|| FAILED(texture->GetSurfaceLevel(0, &surface))
			|| FAILED(device->CreateVertexShader(reinterpret_cast<const DWORD*>(PostFxShaders::quad), &quad))
			|| FAILED(device->CreatePixelShader(reinterpret_cast<const DWORD*>(PostFxShaders::modelDepth), &copy))
			|| FAILED(device->CreateStateBlock(D3DSBT_ALL, &state))))
		{
			Release();
			return false;
		}

		return SUCCEEDED(device->ColorFill(surface, nullptr, 0));
	}

	// Before the first thing that moves. What the world has left in the stencil buffer until then was 0 anyway
	inline bool BeginMarks(IDirect3DDevice9* device)
	{
		if (marks)
		{
			return true;
		}

		D3DSURFACE_DESC desc{};

		if (FAILED(device->GetDepthStencilSurface(&marks)) || !marks || FAILED(marks->GetDesc(&desc)) || desc.Format != D3DFMT_D24S8
			|| FAILED(device->Clear(0, nullptr, D3DCLEAR_STENCIL, 0, 1.0f, 0)))
		{
			// Without marks nobody knows what moves by itself in this frame
			Drop(marks);
			isOpen = isDrawn = false;
			return false;
		}

		return SUCCEEDED(device->SetRenderState(D3DRS_STENCILENABLE, TRUE));
	}

	// Copies the depth of what is still marked. The engine finds its own states unchanged afterwards
	inline void CopyMarked(IDirect3DDevice9* device)
	{
		auto* const depth = Utils::Hook::Get<const Game::GfxImage*>(RendererSceneDepth::floatZImage);
		IDirect3DSurface9 *target = nullptr, *depthStencil = nullptr;
		D3DSURFACE_DESC size{};

		if (!depth || FAILED(surface->GetDesc(&size)) || FAILED(device->GetRenderTarget(0, &target)))
		{
			return;
		}

		device->GetDepthStencilSurface(&depthStencil);
		state->Capture();

		constexpr std::pair<D3DRENDERSTATETYPE, DWORD> states[] =
		{
			{ D3DRS_ZENABLE, D3DZB_FALSE }, { D3DRS_ZWRITEENABLE, FALSE }, { D3DRS_ALPHABLENDENABLE, FALSE }, { D3DRS_ALPHATESTENABLE, FALSE },
			{ D3DRS_CULLMODE, D3DCULL_NONE }, { D3DRS_CLIPPLANEENABLE, 0 }, { D3DRS_SCISSORTESTENABLE, FALSE }, { D3DRS_SRGBWRITEENABLE, FALSE },
			{ D3DRS_FILLMODE, D3DFILL_SOLID }, { D3DRS_COLORWRITEENABLE, 0xF }, { D3DRS_STENCILREF, 1 }, { D3DRS_STENCILFUNC, D3DCMP_EQUAL },
			{ D3DRS_STENCILPASS, D3DSTENCILOP_KEEP },
		};
		constexpr std::pair<D3DSAMPLERSTATETYPE, DWORD> samplers[] =
		{
			{ D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP }, { D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP }, { D3DSAMP_MINFILTER, D3DTEXF_POINT },
			{ D3DSAMP_MAGFILTER, D3DTEXF_POINT }, { D3DSAMP_MIPFILTER, D3DTEXF_NONE }, { D3DSAMP_SRGBTEXTURE, FALSE },
			{ D3DSAMP_MIPMAPLODBIAS, 0 }, { D3DSAMP_MAXMIPLEVEL, 0 },
		};

		for (const auto& [name, value] : states) device->SetRenderState(name, value);
		for (const auto& [name, value] : samplers) device->SetSamplerState(0, name, value);

		device->SetVertexShader(quad);
		device->SetPixelShader(copy);
		device->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1);
		device->SetStreamSourceFreq(0, 1);
		device->SetStreamSourceFreq(1, 1);
		device->SetTexture(0, nullptr);

		if (SUCCEEDED(device->SetRenderTarget(0, surface)) && SUCCEEDED(device->SetDepthStencilSurface(marks)))
		{
			// The centres of pixels lie half a pixel off those of texels
			const float x = 1.0f / static_cast<float>(size.Width), y = 1.0f / static_cast<float>(size.Height);
			const float corners[4][5] =
			{
				{ -1.0f - x, 1.0f + y, 0.0f, 0.0f, 0.0f }, { 1.0f - x, 1.0f + y, 0.0f, 1.0f, 0.0f },
				{ -1.0f - x, -1.0f + y, 0.0f, 0.0f, 1.0f }, { 1.0f - x, -1.0f + y, 0.0f, 1.0f, 1.0f },
			};

			device->SetTexture(0, depth->texture.map);
			device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, corners, sizeof(corners[0]));
			device->SetTexture(0, nullptr);
		}

		device->SetRenderTarget(0, target);
		device->SetDepthStencilSurface(depthStencil);
		state->Apply();
		RendererShadowSampler::Resync(device);
		target->Release();
		if (depthStencil) depthStencil->Release();
	}

	inline void DrawDepth(int target, void* viewInfo)
	{
		auto* const device = *Game::dx_device;
		const auto draw = reinterpret_cast<void(*)(int, void*)>(Utils::Hook::Rebase(RB_DrawDepth));
		isDrawn = isOpen = isWanted() && Prepare(device);

		if (!isOpen)
		{
			draw(target, viewInfo);
			return;
		}

		DWORD before[std::size(markStates)]{};

		for (std::size_t n = 0; n < std::size(markStates); ++n)
		{
			device->GetRenderState(markStates[n].first, &before[n]);
			device->SetRenderState(markStates[n].first, markStates[n].second);
		}

		draw(target, viewInfo);
		isOpen = false;

		if (marks)
		{
			CopyMarked(device);
			Drop(marks);
		}

		for (std::size_t n = 0; n < std::size(markStates); ++n)
		{
			device->SetRenderState(markStates[n].first, before[n]);
		}
	}

	template <std::size_t Index>
	void Draw(void* context, void** list)
	{
		const auto draw = reinterpret_cast<DrawList>(Utils::Hook::Rebase(slots[Index].function));
		auto* const device = *Game::dx_device;
		const bool isMarking = isOpen && BeginMarks(device);

		if (isMarking) device->SetRenderState(D3DRS_STENCILREF, 1);
		draw(context, list);
		if (isMarking) device->SetRenderState(D3DRS_STENCILREF, 0);
	}

	inline constexpr DrawList draws[] = { Draw<0>, Draw<1>, Draw<2>, Draw<3> };

	// Null when this frame has none
	inline IDirect3DTexture9* Texture()
	{
		return isDrawn ? texture : nullptr;
	}

	inline bool Install(const Predicate predicate)
	{
		isWanted = predicate;

		for (const auto& slot : slots)
		{
			if (Utils::Hook::Get<std::uintptr_t>(slot.place) != Utils::Hook::Rebase(slot.function))
			{
				return false;
			}
		}

		if (!Utils::Hook::BranchesTo(drawDepthCall, RB_DrawDepth, HOOK_CALL)
			|| !hook.Initialize(drawDepthCall, reinterpret_cast<void*>(DrawDepth), HOOK_CALL)->Install()->IsInstalled())
		{
			return false;
		}

		for (std::size_t n = 0; n < std::size(slots); ++n)
		{
			Utils::Hook::Set<DrawList>(slots[n].place, draws[n]);
		}

		return true;
	}

	// Path tracing draws these surfaces itself and takes the same places in the engine's list, but only while they hold
	// the engine's own functions. It is known only once the device exists, long after this was installed.
	inline void Remove()
	{
		for (std::size_t n = 0; n < std::size(slots); ++n)
		{
			if (Utils::Hook::Get<DrawList>(slots[n].place) == draws[n])
			{
				Utils::Hook::Set<std::uintptr_t>(slots[n].place, Utils::Hook::Rebase(slots[n].function));
			}
		}

		hook.Uninstall();
		Release();
	}
}
