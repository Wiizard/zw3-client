#pragma once

#include <shared_mutex>
#include <unordered_set>

#include "ModelMaterial.hpp"
#include "RendererUpgrades.hpp"
#include "SurfaceDetail.hpp"

// Keeps an improved copy next to every shader that lights a model or a wall and draws with the one asked for
namespace Components::RendererMaterials
{
	inline Dvar::Var r_zw3Materials;
	inline Dvar::Var r_zw3SurfaceDetail;

	enum class Kind { Model, Wall };

	// Only the thread that draws the frame touches these
	inline IDirect3DTexture9* grain = nullptr;
	inline bool isGrainReady = false;

	inline std::shared_mutex mutex;
	inline std::unordered_set<const IDirect3DPixelShader9*> pairs;

	// What the engine holds in place of its shader. Both go when it lets go of this one.
	class Pair final : public IDirect3DPixelShader9
	{
	public:
		// Takes over both references
		Pair(IDirect3DPixelShader9* original_, IDirect3DPixelShader9* improved_, Kind kind_) : kind(kind_), original(original_), improved(improved_)
		{
			const std::unique_lock lock(mutex);
			pairs.insert(this);
		}

		HRESULT WINAPI QueryInterface(REFIID id, void** object) override
		{
			if (!object)
			{
				return E_POINTER;
			}

			if (id == __uuidof(IUnknown) || id == __uuidof(IDirect3DPixelShader9))
			{
				AddRef();
				*object = this;
				return S_OK;
			}

			*object = nullptr;
			return E_NOINTERFACE;
		}

		ULONG WINAPI AddRef() override
		{
			return ++references;
		}

		ULONG WINAPI Release() override
		{
			const ULONG left = --references;

			if (!left)
			{
				delete this;
			}

			return left;
		}

		HRESULT WINAPI GetDevice(IDirect3DDevice9** device) override { return original->GetDevice(device); }
		HRESULT WINAPI GetFunction(void* data, UINT* size) override { return original->GetFunction(data, size); }

		IDirect3DPixelShader9* Get(bool isImproved) const { return isImproved ? improved : original; }

		const Kind kind;

	private:
		~Pair()
		{
			{
				const std::unique_lock lock(mutex);
				pairs.erase(this);
			}

			improved->Release();
			original->Release();
		}

		std::atomic_ulong references = 1;
		IDirect3DPixelShader9* original;
		IDirect3DPixelShader9* improved;
	};

	// The engine's own calls into the device. Everything else, this client included, uses its own shaders.
	struct DeviceCall
	{
		std::uintptr_t site;
		std::array<std::uint8_t, 7> code;
		std::size_t length;
	};

	// call [r9+350h], for the shaders of a fastfile
	constexpr DeviceCall createCalls[] =
	{
		{ 0x140019E9D, { 0x41, 0xFF, 0x91, 0x50, 0x03, 0x00, 0x00 }, 7 },
		{ 0x14001A546, { 0x41, 0xFF, 0x91, 0x50, 0x03, 0x00, 0x00 }, 7 },
	};

	// call [rax+358h]. A third one at 0x14003A51A only takes the shader away.
	constexpr DeviceCall setCalls[] =
	{
		{ 0x14003CA9E, { 0xFF, 0x90, 0x58, 0x03, 0x00, 0x00 }, 6 },
		{ 0x14006BE0F, { 0xFF, 0x90, 0x58, 0x03, 0x00, 0x00 }, 6 },
	};

	inline std::atomic_uint models = 0, walls = 0;

	inline HRESULT WINAPI CreatePixelShader(IDirect3DDevice9* device, const DWORD* function, IDirect3DPixelShader9** shader)
	{
		const HRESULT status = device->CreatePixelShader(function, shader);

		if (FAILED(status) || !function || !shader || !*shader)
		{
			return status;
		}

		IDirect3DPixelShader9* improved = nullptr;
		const auto* const tokens = reinterpret_cast<const std::uint32_t*>(function);
		const auto count = ModelMaterial::Count(tokens);
		std::optional<ModelMaterial::Tokens> code;
		auto kind = Kind::Model;

		if (auto model = ModelMaterial::Improve(tokens, count))
		{
			code = std::move(model->tokens);
		}
		else
		{
			code = SurfaceDetail::Improve(tokens, count);
			kind = Kind::Wall;
		}

		if (code && SUCCEEDED(device->CreatePixelShader(reinterpret_cast<const DWORD*>(code->data()), &improved)))
		{
			*shader = new Pair(*shader, improved, kind);
			++(kind == Kind::Wall ? walls : models);
		}

		return status;
	}

	inline bool CreateGrain(IDirect3DDevice9* device)
	{
		if (FAILED(device->CreateTexture(SurfaceDetail::size, SurfaceDetail::size, SurfaceDetail::levelCount, D3DUSAGE_DYNAMIC, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &grain, nullptr)))
		{
			grain = nullptr;
			return false;
		}

		static const auto levels = SurfaceDetail::Paint();

		for (UINT level = 0; level < SurfaceDetail::levelCount; ++level)
		{
			const std::size_t side = SurfaceDetail::size >> level;
			D3DLOCKED_RECT locked{};

			if (FAILED(grain->LockRect(level, &locked, nullptr, 0)))
			{
				grain->Release();
				grain = nullptr;
				return false;
			}

			for (std::size_t y = 0; y < side; ++y)
			{
				auto* const row = reinterpret_cast<std::uint32_t*>(static_cast<std::uint8_t*>(locked.pBits) + static_cast<std::ptrdiff_t>(y) * locked.Pitch);

				for (std::size_t x = 0; x < side; ++x)
				{
					row[x] = levels[level][y * side + x] * 0x01010101u;
				}
			}

			grain->UnlockRect(level);
		}

		return true;
	}

	// Called for every frame. A new device starts without the grain and with its own idea of a filter.
	inline void PrepareGrain(IDirect3DDevice9* device)
	{
		static bool hasFailed = false;

		if (!device || hasFailed || (!grain && !RendererUpgrades::IsOn()))
		{
			return;
		}

		if (!grain && !CreateGrain(device))
		{
			// Walls keep the engine's shaders then
			hasFailed = true;
			Logger::Print("renderer: no texture for the grain of walls\n");
			return;
		}

		constexpr std::pair<D3DSAMPLERSTATETYPE, DWORD> states[] =
		{
			{ D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP }, { D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP },
			{ D3DSAMP_MINFILTER, D3DTEXF_LINEAR }, { D3DSAMP_MAGFILTER, D3DTEXF_LINEAR }, { D3DSAMP_MIPFILTER, D3DTEXF_LINEAR },
			{ D3DSAMP_MIPMAPLODBIAS, 0 }, { D3DSAMP_MAXMIPLEVEL, 0 }, { D3DSAMP_SRGBTEXTURE, FALSE },
		};

		for (const auto& [state, value] : states)
		{
			device->SetSamplerState(SurfaceDetail::unit, state, value);
		}

		isGrainReady = true;
	}

	// The device drops everything here when it is reset
	inline void ReleaseGrain()
	{
		isGrainReady = false;

		if (grain)
		{
			grain->Release();
			grain = nullptr;
		}
	}

	// The device knows nothing of pairs, it always gets one of the two
	inline HRESULT WINAPI SetPixelShader(IDirect3DDevice9* device, IDirect3DPixelShader9* shader)
	{
		if (shader)
		{
			const std::shared_lock lock(mutex);

			if (pairs.contains(shader))
			{
				const auto* const pair = static_cast<const Pair*>(shader);
				const bool isWall = pair->kind == Kind::Wall;
				const auto& wanted = isWall ? r_zw3SurfaceDetail : r_zw3Materials;
				const bool isImproved = RendererUpgrades::IsOn() && wanted.IsValid() && wanted.Get<bool>() && (!isWall || isGrainReady);

				if (isImproved && isWall)
				{
					// The engine may have emptied the unit since the last wall
					device->SetTexture(SurfaceDetail::unit, grain);
				}

				shader = pair->Get(isImproved);
			}
		}

		return device->SetPixelShader(shader);
	}

	inline bool Install()
	{
		const auto isAsExpected = [](const DeviceCall& call) { return Utils::Hook::MatchesBytes(call.site, call.code.data(), call.length); };

		if (!std::ranges::all_of(createCalls, isAsExpected) || !std::ranges::all_of(setCalls, isAsExpected))
		{
			return false;
		}

		// A pair must never reach a call that does not know it, so those that set come first
		const auto redirect = [](const DeviceCall& call, void* replacement)
		{
			Utils::Hook::Nop(call.site, call.length);
			Utils::Hook(call.site, replacement, HOOK_CALL).Install()->Quick();
		};

		for (const auto& call : setCalls) redirect(call, reinterpret_cast<void*>(SetPixelShader));
		for (const auto& call : createCalls) redirect(call, reinterpret_cast<void*>(CreatePixelShader));
		return true;
	}

	// Tells how many shaders came with a map, once no more have come for a while
	inline void Report(IDirect3DDevice9*)
	{
		constexpr unsigned int quietFrames = 120;
		static unsigned int last = 0, frames = 0;

		const unsigned int modelCount = models, wallCount = walls, count = modelCount + wallCount;
		frames = count == last ? frames + 1 : 0;
		last = count;

		if (count && frames >= quietFrames)
		{
			models -= modelCount;
			walls -= wallCount;
			last = 0;
			Logger::Print("renderer: {} shaders of models and {} of walls have an improved copy\n", modelCount, wallCount);
		}
	}

	inline void Register()
	{
		r_zw3Materials = Dvar::Register("r_zw3Materials", true, Game::DVAR_ARCHIVE, "Highlights and reflections of models by how rough they are and by the light around them");
		r_zw3SurfaceDetail = Dvar::Register("r_zw3SurfaceDetail", true, Game::DVAR_ARCHIVE, "A fine grain on walls and floors up close");
	}
}
