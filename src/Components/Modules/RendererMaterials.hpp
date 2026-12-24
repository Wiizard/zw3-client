#pragma once

#include <shared_mutex>
#include <unordered_set>

#include "ModelMaterial.hpp"
#include "RendererUpgrades.hpp"

// Keeps an improved copy next to every shader that lights a model and draws with the one asked for
namespace Components::RendererMaterials
{
	inline Dvar::Var r_zw3Materials;

	inline std::shared_mutex mutex;
	inline std::unordered_set<const IDirect3DPixelShader9*> pairs;

	// What the engine holds in place of its shader. Both go when it lets go of this one.
	class Pair final : public IDirect3DPixelShader9
	{
	public:
		// Takes over both references
		Pair(IDirect3DPixelShader9* original_, IDirect3DPixelShader9* improved_) : original(original_), improved(improved_)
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

	inline std::atomic_uint created = 0;

	inline HRESULT WINAPI CreatePixelShader(IDirect3DDevice9* device, const DWORD* function, IDirect3DPixelShader9** shader)
	{
		const HRESULT status = device->CreatePixelShader(function, shader);

		if (FAILED(status) || !function || !shader || !*shader)
		{
			return status;
		}

		IDirect3DPixelShader9* improved = nullptr;
		const auto* const tokens = reinterpret_cast<const std::uint32_t*>(function);
		const auto result = ModelMaterial::Improve(tokens, ModelMaterial::Count(tokens));

		if (result && SUCCEEDED(device->CreatePixelShader(reinterpret_cast<const DWORD*>(result->tokens.data()), &improved)))
		{
			*shader = new Pair(*shader, improved);
			++created;
		}

		return status;
	}

	// The device knows nothing of pairs, it always gets one of the two
	inline HRESULT WINAPI SetPixelShader(IDirect3DDevice9* device, IDirect3DPixelShader9* shader)
	{
		if (shader)
		{
			const std::shared_lock lock(mutex);

			if (pairs.contains(shader))
			{
				shader = static_cast<const Pair*>(shader)->Get(RendererUpgrades::IsOn() && r_zw3Materials.IsValid() && r_zw3Materials.Get<bool>());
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

		const unsigned int count = created;
		frames = count == last ? frames + 1 : 0;
		last = count;

		if (count && frames >= quietFrames)
		{
			created -= count;
			last = 0;
			Logger::Print("renderer: {} shaders of models have an improved copy\n", count);
		}
	}

	inline void Register()
	{
		r_zw3Materials = Dvar::Register("r_zw3Materials", true, Game::DVAR_ARCHIVE, "Highlights and reflections of models by how rough they are and by the light around them");
	}
}
