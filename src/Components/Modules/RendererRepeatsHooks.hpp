#pragma once

#include "RendererRepeats.hpp"

// Puts RendererRepeats in front of the device. RendererShadowSampler asks it about textures, because it may
// still exchange them.
namespace Components::RendererRepeats
{
	enum Method : std::size_t
	{
		RESET = 16,
		CREATE_TEXTURE = 23,
		CREATE_VOLUME_TEXTURE = 24,
		CREATE_CUBE_TEXTURE = 25,
		SET_PIXEL_SHADER_CONSTANT_F = 109,
	};

	inline Dvar::Var r_skipRepeats;
	inline bool isOn = false; // In this frame

	using Reset = HRESULT(WINAPI*)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
	using CreateTexture = HRESULT(WINAPI*)(IDirect3DDevice9*, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DTexture9**, HANDLE*);
	using CreateVolumeTexture = HRESULT(WINAPI*)(IDirect3DDevice9*, UINT, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DVolumeTexture9**, HANDLE*);
	using CreateCubeTexture = HRESULT(WINAPI*)(IDirect3DDevice9*, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DCubeTexture9**, HANDLE*);
	using SetPixelShaderConstantF = HRESULT(WINAPI*)(IDirect3DDevice9*, UINT, const float*, UINT);

	inline Reset reset = nullptr;
	inline CreateTexture createTexture = nullptr;
	inline CreateVolumeTexture createVolumeTexture = nullptr;
	inline CreateCubeTexture createCubeTexture = nullptr;
	inline SetPixelShaderConstantF setPixelShaderConstantF = nullptr;

	// Whether the memory may be asked now
	inline bool IsReady()
	{
		if (GetCurrentThreadId() != drawingThread.load(std::memory_order_relaxed))
		{
			Forget();
			return false;
		}

		if (!isOn)
		{
			return false;
		}

		if (isOutOfDate.load(std::memory_order_relaxed))
		{
			isOutOfDate.store(false, std::memory_order_relaxed);
			std::atomic_thread_fence(std::memory_order_acquire);
			known.Forget();
		}

		return true;
	}

	inline HRESULT WINAPI Reset_Hk(IDirect3DDevice9* device, D3DPRESENT_PARAMETERS* parameters)
	{
		const HRESULT result = reset(device, parameters);
		Forget();
		return result;
	}

	// A new texture may lie where a deleted one was, that is not the one that is set
	inline HRESULT WINAPI CreateTexture_Hk(IDirect3DDevice9* device, UINT width, UINT height, UINT levels, DWORD usage, D3DFORMAT format, D3DPOOL pool, IDirect3DTexture9** texture, HANDLE* handle)
	{
		const HRESULT result = createTexture(device, width, height, levels, usage, format, pool, texture, handle);
		Forget();
		return result;
	}

	inline HRESULT WINAPI CreateVolumeTexture_Hk(IDirect3DDevice9* device, UINT width, UINT height, UINT depth, UINT levels, DWORD usage, D3DFORMAT format, D3DPOOL pool, IDirect3DVolumeTexture9** texture, HANDLE* handle)
	{
		const HRESULT result = createVolumeTexture(device, width, height, depth, levels, usage, format, pool, texture, handle);
		Forget();
		return result;
	}

	inline HRESULT WINAPI CreateCubeTexture_Hk(IDirect3DDevice9* device, UINT edge, UINT levels, DWORD usage, D3DFORMAT format, D3DPOOL pool, IDirect3DCubeTexture9** texture, HANDLE* handle)
	{
		const HRESULT result = createCubeTexture(device, edge, levels, usage, format, pool, texture, handle);
		Forget();
		return result;
	}

	inline HRESULT WINAPI SetPixelShaderConstantF_Hk(IDirect3DDevice9* device, UINT first, const float* values, UINT count)
	{
		const bool isReady = IsReady();

		if (isReady && known.HasConstants(first, values, count))
		{
			return D3D_OK;
		}

		const HRESULT result = setPixelShaderConstantF(device, first, values, count);

		if (isReady && FAILED(result))
		{
			known.ForgetConstants();
		}

		return result;
	}

	template <typename T>
	void Replace(void** const methods, const Method method, T& original, const T replacement)
	{
		if (methods[method] != reinterpret_cast<void*>(replacement))
		{
			original = reinterpret_cast<T>(methods[method]);
			Utils::Hook::Set<void*>(&methods[method], reinterpret_cast<void*>(replacement));
		}
	}

	inline void Register()
	{
		r_skipRepeats = Dvar::Register("r_skipRepeats", true, Game::DVAR_NONE, "Leaves out textures and shader constants that are set already. Looks the same and draws faster");
	}

	// Called for every frame, a new device may bring other methods and an overlay may have drawn in between
	inline void Watch(IDirect3DDevice9* device)
	{
		if (!device)
		{
			return;
		}

		auto** const methods = *reinterpret_cast<void***>(device);
		Replace<Reset>(methods, RESET, reset, Reset_Hk);
		Replace<CreateTexture>(methods, CREATE_TEXTURE, createTexture, CreateTexture_Hk);
		Replace<CreateVolumeTexture>(methods, CREATE_VOLUME_TEXTURE, createVolumeTexture, CreateVolumeTexture_Hk);
		Replace<CreateCubeTexture>(methods, CREATE_CUBE_TEXTURE, createCubeTexture, CreateCubeTexture_Hk);
		Replace<SetPixelShaderConstantF>(methods, SET_PIXEL_SHADER_CONSTANT_F, setPixelShaderConstantF, SetPixelShaderConstantF_Hk);

		isOn = r_skipRepeats.IsValid() && r_skipRepeats.Get<bool>();
		drawingThread.store(GetCurrentThreadId(), std::memory_order_relaxed);
		Forget();
	}
}
