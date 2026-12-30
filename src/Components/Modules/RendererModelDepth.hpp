#pragma once

#include "RendererSceneDepth.hpp"

// The depth of everything that can move by itself: figures, weapons and doors. The engine draws them into
// its depth texture together with the world, here they are drawn a second time into a texture of their own.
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
	inline bool isOpen = false; // While the engine draws the depth
	inline bool isDrawn = false; // In this frame

	inline void Release()
	{
		if (surface) surface->Release();
		if (texture) texture->Release();

		surface = nullptr;
		texture = nullptr;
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
			|| FAILED(texture->GetSurfaceLevel(0, &surface))))
		{
			Release();
			return false;
		}

		return SUCCEEDED(device->ColorFill(surface, nullptr, 0));
	}

	inline void DrawDepth(int target, void* viewInfo)
	{
		isDrawn = isOpen = isWanted() && Prepare(*Game::dx_device);
		reinterpret_cast<void(*)(int, void*)>(Utils::Hook::Rebase(RB_DrawDepth))(target, viewInfo);
		isOpen = false;
	}

	template <std::size_t Index>
	void Draw(void* context, void** list)
	{
		const auto draw = reinterpret_cast<DrawList>(Utils::Hook::Rebase(slots[Index].function));
		void* again[] = { list[0], list[1] }; // Where the list goes on and where it ends
		draw(context, list);

		if (!isOpen)
		{
			return;
		}

		auto* const device = *Game::dx_device;
		IDirect3DSurface9* target = nullptr;
		D3DVIEWPORT9 viewport{};
		RECT scissor{};
		DWORD compare = 0;

		if (FAILED(device->GetRenderState(D3DRS_ZFUNC, &compare)) || FAILED(device->GetViewport(&viewport)) || FAILED(device->GetScissorRect(&scissor))
			|| FAILED(device->GetRenderTarget(0, &target)))
		{
			return;
		}

		// Changing the target resets the part of it that is drawn to
		const auto drawTo = [&](IDirect3DSurface9* to)
		{
			const bool isSet = SUCCEEDED(device->SetRenderTarget(0, to));
			device->SetViewport(&viewport);
			device->SetScissorRect(&scissor);
			return isSet;
		};

		if (drawTo(surface))
		{
			device->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
			draw(context, again);
			device->SetRenderState(D3DRS_ZFUNC, compare);
		}

		drawTo(target);
		target->Release();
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
