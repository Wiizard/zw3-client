#pragma once

#include <dxgi.h>
#pragma comment(lib, "dxgi.lib")

#include "Dvar.hpp"

// Whether the upgrades should go easy on the graphics chip. The effects cost a chip without memory of
// its own about half as much time again as the engine's picture, a card for games hardly notices them.
namespace Components::RendererQuality
{
	enum Quality
	{
		AUTOMATIC,
		LIGHT,
		FULL,
	};

	// Chips in the processor report far less, and cards this small are no faster than those
	constexpr std::uint64_t smallMemory = 2ull << 30;

	inline Dvar::Var r_zw3Quality;

	// Only the thread that draws the frame touches these
	inline IDirect3DDevice9* judged = nullptr;
	inline bool isChipWeak = false;

	inline void Register()
	{
		r_zw3Quality = Dvar::Register("r_zw3Quality", AUTOMATIC, AUTOMATIC, FULL, Game::DVAR_ARCHIVE, "How much the graphics upgrades of ZW3 may cost: 0 fits it to the graphics chip, 1 is light, 2 is full");
	}

	// The memory of the card that runs the game. Direct3D 9 only tells it together with borrowed memory
	inline std::optional<std::uint64_t> DedicatedMemory(const D3DADAPTER_IDENTIFIER9& card)
	{
		IDXGIFactory* factory = nullptr;

		if (FAILED(CreateDXGIFactory(__uuidof(IDXGIFactory), reinterpret_cast<void**>(&factory))))
		{
			return std::nullopt;
		}

		std::optional<std::uint64_t> memory;
		IDXGIAdapter* adapter = nullptr;

		for (UINT i = 0; !memory && SUCCEEDED(factory->EnumAdapters(i, &adapter)); ++i)
		{
			DXGI_ADAPTER_DESC desc{};

			if (SUCCEEDED(adapter->GetDesc(&desc)) && desc.VendorId == card.VendorId && desc.DeviceId == card.DeviceId)
			{
				memory = desc.DedicatedVideoMemory;
			}

			adapter->Release();
		}

		factory->Release();
		return memory;
	}

	inline void Judge(IDirect3DDevice9* device)
	{
		if (!device || device == judged)
		{
			return;
		}

		judged = device;
		isChipWeak = false;

		IDirect3D9* direct3D = nullptr;
		D3DDEVICE_CREATION_PARAMETERS parameters{};
		D3DADAPTER_IDENTIFIER9 card{};

		if (FAILED(device->GetDirect3D(&direct3D)) || !direct3D)
		{
			return;
		}

		const bool isKnown = SUCCEEDED(device->GetCreationParameters(&parameters)) && SUCCEEDED(direct3D->GetAdapterIdentifier(parameters.AdapterOrdinal, 0, &card));
		direct3D->Release();

		// A card nobody can tell anything about keeps the full quality
		if (const auto memory = isKnown ? DedicatedMemory(card) : std::nullopt)
		{
			isChipWeak = *memory <= smallMemory;
			Logger::Print("renderer: {} with {} MB of its own, {} quality fits it\n", card.Description, *memory >> 20, isChipWeak ? "light" : "full");
		}
	}

	inline bool IsLight()
	{
		const int quality = r_zw3Quality.IsValid() ? r_zw3Quality.Get<int>() : AUTOMATIC;
		return quality == LIGHT || (quality == AUTOMATIC && isChipWeak);
	}
}
