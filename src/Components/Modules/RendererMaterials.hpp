#pragma once

#include "FloorReflection.hpp"
#include "ModelMaterial.hpp"
#include "RendererUpgrades.hpp"
#include "SoftEffects.hpp"
#include "SurfaceDetail.hpp"
#include "WallMaterial.hpp"

// Keeps an improved copy next to every shader that lights a model or a wall or draws an effect, and draws with the one asked for
namespace Components::RendererMaterials
{
	inline Dvar::Var r_zw3Materials;
	inline Dvar::Var r_zw3SurfaceDetail;
	inline Dvar::Var r_zw3SoftEffects;

	enum class Kind { Model, Wall, Effect };

	// Only the thread that draws the frame touches these
	inline IDirect3DTexture9* grain = nullptr;
	inline IDirect3DTexture9* noGrain = nullptr;
	inline bool isGrainReady = false;
	// What the last frame's floors mirrored, null when nothing looked for it
	inline IDirect3DTexture9* floorReflections = nullptr;

	// The switches as they stood when the frame began. The engine sets a shader thousands of times in one
	struct Wanted
	{
		bool materials = false;
		bool surfaceDetail = false;
		bool softEffects = false;
	};

	inline Wanted wanted;

	// What the engine holds in place of its shader. Both go when it lets go of this one.
	class Pair final : public IDirect3DPixelShader9
	{
	public:
		// Takes over the references. The third is for a floor that reflects, the fourth for a shiny wall
		// that keeps the highlights of the engine. Both may be missing.
		Pair(IDirect3DPixelShader9* original_, IDirect3DPixelShader9* improved_, IDirect3DPixelShader9* reflecting_, IDirect3DPixelShader9* grainOnly_, Kind kind_, bool readsGrain_)
			: kind(kind_), readsGrain(readsGrain_), original(original_), improved(improved_), reflecting(reflecting_), grainOnly(grainOnly_)
		{
			methods = MethodsOf(this);
		}

		// Tells a pair from a shader of the device. No two classes share their table of methods
		static bool Is(const IDirect3DPixelShader9* shader)
		{
			return MethodsOf(shader) == methods.load(std::memory_order_acquire);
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

		IDirect3DPixelShader9* GetReflecting() const { return reflecting; }

		IDirect3DPixelShader9* GetGrainOnly() const { return grainOnly; }

		const Kind kind;
		const bool readsGrain;

	private:
		~Pair()
		{
			if (grainOnly) grainOnly->Release();
			if (reflecting) reflecting->Release();
			improved->Release();
			original->Release();
		}

		static const void* MethodsOf(const IDirect3DPixelShader9* shader)
		{
			return *reinterpret_cast<const void* const*>(shader);
		}

		inline static std::atomic<const void*> methods = nullptr;

		std::atomic_ulong references = 1;
		IDirect3DPixelShader9* original;
		IDirect3DPixelShader9* improved;
		IDirect3DPixelShader9* reflecting;
		IDirect3DPixelShader9* grainOnly;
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

	inline std::atomic_uint models = 0, walls = 0, effects = 0;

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
		bool readsGrain = true;

		if (auto model = ModelMaterial::Improve(tokens, count))
		{
			code = SurfaceDetail::Improve(model->tokens.data(), model->tokens.size(), true);

			if (!code)
			{
				code = std::move(model->tokens);
				readsGrain = false;
			}
		}
		else if (auto wall = SurfaceDetail::Improve(tokens, count))
		{
			code = std::move(wall);
			kind = Kind::Wall;
		}
		else
		{
			code = SoftEffects::Improve(tokens, count);
			kind = Kind::Effect;
			readsGrain = false;
		}

		const auto create = [device](const ModelMaterial::Tokens& from)
		{
			IDirect3DPixelShader9* created = nullptr;
			return SUCCEEDED(device->CreatePixelShader(reinterpret_cast<const DWORD*>(from.data()), &created)) ? created : nullptr;
		};

		if (code)
		{
			improved = create(*code);
		}

		if (improved)
		{
			IDirect3DPixelShader9 *reflecting = nullptr, *grainOnly = nullptr;

			if (kind == Kind::Wall)
			{
				const auto floor = FloorReflection::Improve(code->data(), code->size());

				// The highlight of a lamp belongs to the still picture, so the mirror comes first
				if (const auto shiny = WallMaterial::Improve(code->data(), code->size()))
				{
					if (auto* const withGloss = create(shiny->tokens))
					{
						grainOnly = std::exchange(improved, withGloss);
						const auto mirror = floor ? WallMaterial::Improve(floor->data(), floor->size()) : std::nullopt;
						if (mirror) reflecting = create(mirror->tokens);
					}
				}

				if (floor && !grainOnly) reflecting = create(*floor);
			}

			*shader = new Pair(*shader, improved, reflecting, grainOnly, kind, readsGrain);
			++(kind == Kind::Wall ? walls : kind == Kind::Model ? models : effects);
		}

		return status;
	}

	// The device drops everything here when it is reset
	inline void ReleaseGrain()
	{
		isGrainReady = false;

		for (auto* const texture : { &grain, &noGrain })
		{
			if (*texture)
			{
				(*texture)->Release();
				*texture = nullptr;
			}
		}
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
				ReleaseGrain();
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

		D3DLOCKED_RECT locked{};

		if (FAILED(device->CreateTexture(1, 1, 1, D3DUSAGE_DYNAMIC, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &noGrain, nullptr)) || FAILED(noGrain->LockRect(0, &locked, nullptr, 0)))
		{
			ReleaseGrain();
			return false;
		}

		*static_cast<std::uint32_t*>(locked.pBits) = SurfaceDetail::neutral;
		noGrain->UnlockRect(0);
		return true;
	}

	// Called for every frame. A new device starts without the grain and with its own idea of a filter.
	inline void PrepareGrain(IDirect3DDevice9* device)
	{
		static bool hasFailed = false;

		const auto isWanted = [](const Dvar::Var& dvar) { return dvar.IsValid() && dvar.Get<bool>() && RendererUpgrades::IsOn(); };
		wanted = { isWanted(r_zw3Materials), isWanted(r_zw3SurfaceDetail), isWanted(r_zw3SoftEffects) };

		if (!device || hasFailed || (!grain && !RendererUpgrades::IsOn()))
		{
			return;
		}

		if (!grain && !CreateGrain(device))
		{
			// Walls and models keep the engine's shaders then
			hasFailed = true;
			Logger::Print("renderer: no texture for the grain of surfaces\n");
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
			const bool isAddress = state == D3DSAMP_ADDRESSU || state == D3DSAMP_ADDRESSV;
			device->SetSamplerState(FloorReflection::unit, state, isAddress ? D3DTADDRESS_CLAMP : state == D3DSAMP_MIPFILTER ? D3DTEXF_NONE : value);
		}

		isGrainReady = true;
	}

	// The device knows nothing of pairs, it always gets one of the two
	inline HRESULT WINAPI SetPixelShader(IDirect3DDevice9* device, IDirect3DPixelShader9* shader)
	{
		if (shader && Pair::Is(shader))
		{
			const auto* const pair = static_cast<const Pair*>(shader);
			const bool isWall = pair->kind == Kind::Wall;
			const bool hasGrain = wanted.surfaceDetail;
			const bool hasGloss = wanted.materials && (!isWall || pair->GetGrainOnly());
			const bool isImproved = pair->kind == Kind::Effect ? wanted.softEffects : isGrainReady && (hasGloss || (isWall && hasGrain));
			const bool isGrainOnly = isWall && !hasGloss && pair->GetGrainOnly();

			if (isImproved && isWall && !isGrainOnly && floorReflections && pair->GetReflecting())
			{
				device->SetTexture(SurfaceDetail::unit, hasGrain ? grain : noGrain);
				device->SetTexture(FloorReflection::unit, floorReflections);
				return device->SetPixelShader(pair->GetReflecting());
			}

			if (isImproved && pair->readsGrain)
			{
				// The engine may have emptied the unit since the last one
				device->SetTexture(SurfaceDetail::unit, hasGrain ? grain : noGrain);
			}

			shader = isImproved && isGrainOnly ? pair->GetGrainOnly() : pair->Get(isImproved);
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

		const unsigned int modelCount = models, wallCount = walls, effectCount = effects, count = modelCount + wallCount + effectCount;
		frames = count == last ? frames + 1 : 0;
		last = count;

		if (count && frames >= quietFrames)
		{
			models -= modelCount;
			walls -= wallCount;
			effects -= effectCount;
			last = 0;
			Logger::Print("renderer: {} shaders of models, {} of walls and {} of effects have an improved copy\n", modelCount, wallCount, effectCount);
		}
	}

	inline void Register()
	{
		r_zw3Materials = Dvar::Register("r_zw3Materials", true, Game::DVAR_ARCHIVE, "Highlights and reflections of models, walls and floors by how rough they are and by the light around them");
		r_zw3SurfaceDetail = Dvar::Register("r_zw3SurfaceDetail", true, Game::DVAR_ARCHIVE, "A fine grain on walls, floors and models up close");
		r_zw3SoftEffects = Dvar::Register("r_zw3SoftEffects", true, Game::DVAR_ARCHIVE, "Smoke, fog and fire fade out more softly where they meet a surface");
	}
}
