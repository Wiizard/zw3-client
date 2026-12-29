#pragma once

#include <dxgi.h>
#pragma comment(lib, "dxgi.lib")

#include "Dvar.hpp"
#include "RendererAutoQuality.hpp"
#include "Scheduler.hpp"
#include "Window.hpp"

// How much the upgrades may cost. The effects cost a chip without memory of its own about half as much
// time again as the engine's picture, so it starts with the light ones. From there on the frame rate
// decides: a game that stays slow gives up the upgrades step by step, down to the engine's picture.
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
	// What the automatic quality found out, and the card and size of the picture it holds for
	inline Dvar::Var r_zw3AutoQuality;

	// Only the thread that draws the frame touches these
	inline IDirect3DDevice9* judged = nullptr;
	inline bool isChipWeak = false;
	inline std::uint64_t cardKey = 0;
	inline std::string picture;
	inline RendererAutoQuality::Governor governor;

	inline std::atomic<RendererAutoQuality::Level> automatic = RendererAutoQuality::Level::Full;

	inline void Register()
	{
		r_zw3Quality = Dvar::Register("r_zw3Quality", AUTOMATIC, AUTOMATIC, FULL, Game::DVAR_ARCHIVE, "How much the graphics upgrades of ZW3 may cost: 0 fits it to the graphics chip and the frame rate, 1 is light, 2 is full");
		r_zw3AutoQuality = Dvar::Register("r_zw3AutoQuality", "", Game::DVAR_ARCHIVE, "Set by the game: what r_zw3Quality 0 has settled on, for which card and size of the picture");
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
		cardKey = 0;

		IDirect3D9* direct3D = nullptr;
		D3DDEVICE_CREATION_PARAMETERS parameters{};
		D3DADAPTER_IDENTIFIER9 card{};

		if (FAILED(device->GetDirect3D(&direct3D)) || !direct3D)
		{
			return;
		}

		const bool isKnown = SUCCEEDED(device->GetCreationParameters(&parameters)) && SUCCEEDED(direct3D->GetAdapterIdentifier(parameters.AdapterOrdinal, 0, &card));
		direct3D->Release();
		cardKey = isKnown ? static_cast<std::uint64_t>(card.VendorId) << 32 | card.DeviceId : 0;

		// A card nobody can tell anything about keeps the full quality
		if (const auto memory = isKnown ? DedicatedMemory(card) : std::nullopt)
		{
			isChipWeak = *memory <= smallMemory;
			Logger::Print("renderer: {} with {} MB of its own, starting with {} quality\n", card.Description, *memory >> 20, isChipWeak ? "light" : "full");
		}
	}

	inline bool IsAutomatic()
	{
		return !r_zw3Quality.IsValid() || r_zw3Quality.Get<int>() == AUTOMATIC;
	}

	inline bool IsLight()
	{
		return IsAutomatic() ? automatic == RendererAutoQuality::Level::Light : r_zw3Quality.Get<int>() == LIGHT;
	}

	// The automatic quality can do without all of the effects
	inline bool IsOff()
	{
		return IsAutomatic() && automatic == RendererAutoQuality::Level::Off;
	}

	inline RendererAutoQuality::Level StartLevel()
	{
		return isChipWeak ? RendererAutoQuality::Level::Light : RendererAutoQuality::Level::Full;
	}

	// The player's limit or the display's, 0 without one
	inline double FrameLimit(IDirect3DDevice9* device)
	{
		static const Dvar::Var com_maxfps("com_maxfps");
		static const Dvar::Var r_vsync("r_vsync");

		double limit = com_maxfps.Get<int>();
		D3DDISPLAYMODE mode{};

		if (r_vsync.Get<bool>() && SUCCEEDED(device->GetDisplayMode(0, &mode)) && mode.RefreshRate > 1)
		{
			limit = limit > 0.0 ? std::min<double>(limit, mode.RefreshRate) : mode.RefreshRate;
		}

		return limit;
	}

	inline std::string PictureKey(IDirect3DDevice9* device)
	{
		IDirect3DSurface9* backBuffer = nullptr;
		D3DSURFACE_DESC size{};

		if (SUCCEEDED(device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &backBuffer)) && backBuffer)
		{
			backBuffer->GetDesc(&size);
			backBuffer->Release();
		}

		return std::format("{:x} {}x{}", cardKey, size.Width, size.Height);
	}

	inline void Remember()
	{
		Scheduler::Once([value = std::format("{} {}", static_cast<int>(governor.GetLevel()), picture)]
		{
			r_zw3AutoQuality.Set(value);
		}, Scheduler::Pipeline::MAIN);
	}

	// What an earlier game with this card and size of the picture has settled on
	inline RendererAutoQuality::Level Recall()
	{
		const auto known = r_zw3AutoQuality.Get<std::string>();

		if (known.size() > 2 && known[0] >= '0' && known[0] <= '2' && known.substr(2) == picture)
		{
			return static_cast<RendererAutoQuality::Level>(known[0] - '0');
		}

		return StartLevel();
	}

	// Another card or size of the picture has its own answer
	inline void Prepare(IDirect3DDevice9* device)
	{
		if (!device || !r_zw3AutoQuality.IsValid())
		{
			return;
		}

		Judge(device);

		if (auto current = PictureKey(device); current != picture)
		{
			picture = std::move(current);
			governor.Start(Recall());
			automatic = governor.GetLevel();
		}
	}

	// Called for every frame that has been drawn
	inline void Watch(IDirect3DDevice9* device, const bool areUpgradesChosen)
	{
		using Clock = std::chrono::steady_clock;

		static Clock::time_point last{};
		static double untilLook = 0.0;
		static double limit = 0.0;
		static bool wasAutomatic = true;

		const auto now = Clock::now();
		const double seconds = std::chrono::duration<double>(now - last).count();
		last = now;

		if (!areUpgradesChosen || !IsAutomatic())
		{
			wasAutomatic = false;
			return;
		}

		if ((untilLook -= seconds) <= 0.0)
		{
			untilLook = 1.0;
			limit = FrameLimit(device);
			Prepare(device);
		}

		if (!wasAutomatic)
		{
			// The player has asked for it anew
			wasAutomatic = true;
			governor.Start(StartLevel());
			automatic = governor.GetLevel();
			Remember();
		}

		if (!Game::CL_IsCgameInitialized(0) || Game::CL_GetLocalClientConnectionState(0) != Game::CA_ACTIVE || !Window::HasFocus())
		{
			governor.Rest(RendererAutoQuality::loadSeconds);
		}

		if (governor.AddFrame(seconds, limit))
		{
			constexpr const char* names[] = { "off", "light", "full" };

			automatic = governor.GetLevel();
			Remember();
			Logger::Print("renderer: the frame rate asks for another quality, the graphics upgrades are now {}\n", names[static_cast<int>(governor.GetLevel())]);
		}
	}
}
