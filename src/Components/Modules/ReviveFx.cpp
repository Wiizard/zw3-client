#include "STDInclude.hpp"

#include "ReviveFx.hpp"
#include "ReviveFxShaders.hpp"
#include "Dedicated.hpp"
#include "Events.hpp"
#include "Logger.hpp"
#include "Renderer.hpp"
#include "Scheduler.hpp"
#include "Remix/Remix.hpp"

namespace Components
{
	Dvar::Var ReviveFx::r_reviveFX_enable;
	Dvar::Var ReviveFx::r_reviveFX_edgeColorTemp;
	Dvar::Var ReviveFx::r_reviveFX_edgeSaturation;
	Dvar::Var ReviveFx::r_reviveFX_edgeMaskAdjust;
	Dvar::Var ReviveFx::r_reviveFX_edgeAmount;
	Dvar::Var ReviveFx::r_reviveFX_blendTime;

	// RB_Draw3D draws each lit view, then runs the view's own 2D commands (its HUD) through
	// this call
	constexpr std::uintptr_t RB_Draw3D_RB_DrawView2DCall = 0x14005010B;
	constexpr std::uintptr_t RB_DrawView2D = 0x140073350;

	// RB_Draw3D reads the frame's back end data through this pointer and draws the views only
	// when the draw type asks for 3D
	constexpr std::uintptr_t backEndDataPointer = 0x148F0F7D8;
	constexpr std::size_t backEndData_viewInfoCount = 0x41A34;
	constexpr std::size_t backEndData_drawType = 0x41A60;
	constexpr std::uint8_t drawType3D = 2;
	static const std::uint8_t backEndDataLoad[] = { 0x48, 0x8B, 0x1D, 0x5B, 0xF7, 0xEB, 0x08 };
	constexpr std::uintptr_t RB_Draw3D_BackEndDataLoad = 0x140050076;

	// The 2D material the map's converter makes of BO2's revivefx; it carries the edge mask
	// gfx_fullscreen_revive_im
	constexpr const char* maskMaterialName = "revivefx";

	// The blurred scene of the source pass (its postEffect0) at a quarter of the screen size
	constexpr UINT blurDivisor = 4;

	// The source builds its matrix from these; 6500 K is white
	constexpr float neutralColorTemp = 6500.0f;
	constexpr float luminance[3] = { 0.2125f, 0.7154f, 0.0721f };

	struct QuadVertex
	{
		float x, y, z, rhw;
		float u, v;
	};

	struct Resources
	{
		IDirect3DDevice9* device = nullptr;
		IDirect3DTexture9* scene = nullptr;
		IDirect3DTexture9* blur[2] = {};
		IDirect3DPixelShader9* blurShader = nullptr;
		IDirect3DPixelShader9* compositeShader = nullptr;
		IDirect3DStateBlock9* state = nullptr;
		UINT width = 0;
		UINT height = 0;
		D3DFORMAT format = D3DFMT_UNKNOWN;
		bool failed = false;
	};

	static Resources resources;
	static std::atomic<Game::GfxImage*> maskImage = nullptr;
	static float weight = 0.0f;
	static std::chrono::steady_clock::time_point lastFrame{};
	static Utils::Hook view2DHook;

	template <typename T>
	static void SafeRelease(T*& object)
	{
		if (object)
		{
			object->Release();
			object = nullptr;
		}
	}

	static void ReleaseResources()
	{
		SafeRelease(resources.scene);
		SafeRelease(resources.blur[0]);
		SafeRelease(resources.blur[1]);
		SafeRelease(resources.blurShader);
		SafeRelease(resources.compositeShader);
		SafeRelease(resources.state);
		resources = {};
	}

	static bool PrepareResources(IDirect3DDevice9* device, const D3DSURFACE_DESC& target)
	{
		if (resources.device == device && resources.width == target.Width && resources.height == target.Height && resources.format == target.Format)
		{
			return !resources.failed;
		}

		ReleaseResources();
		resources.device = device;
		resources.width = target.Width;
		resources.height = target.Height;
		resources.format = target.Format;

		const UINT blurWidth = std::max(1u, target.Width / blurDivisor);
		const UINT blurHeight = std::max(1u, target.Height / blurDivisor);

		const bool created = SUCCEEDED(device->CreateTexture(target.Width, target.Height, 1, D3DUSAGE_RENDERTARGET, target.Format, D3DPOOL_DEFAULT, &resources.scene, nullptr))
			&& SUCCEEDED(device->CreateTexture(blurWidth, blurHeight, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &resources.blur[0], nullptr))
			&& SUCCEEDED(device->CreateTexture(blurWidth, blurHeight, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &resources.blur[1], nullptr))
			&& SUCCEEDED(device->CreatePixelShader(reinterpret_cast<const DWORD*>(ReviveFxShaders::reviveFxBlur), &resources.blurShader))
			&& SUCCEEDED(device->CreatePixelShader(reinterpret_cast<const DWORD*>(ReviveFxShaders::reviveFxComposite), &resources.compositeShader))
			&& SUCCEEDED(device->CreateStateBlock(D3DSBT_ALL, &resources.state));

		if (!created)
		{
			// Kept failed until the next device recovery, so it is not retried every frame
			const auto width = resources.width;
			const auto height = resources.height;
			ReleaseResources();
			resources.device = device;
			resources.width = width;
			resources.height = height;
			resources.format = target.Format;
			resources.failed = true;
			Logger::Print("revivefx: could not create the pass for a {}x{} target of format {}, no revive pass\n", width, height, static_cast<int>(target.Format));
		}

		return created;
	}

	// The source's colour temperature, as an RGB tint that is white at 6500 K
	static void ColorTempTint(float kelvin, float* tint)
	{
		const auto rgb = [](float temperature, float* out)
		{
			const float t = std::clamp(temperature, 1000.0f, 40000.0f) / 100.0f;

			out[0] = t <= 66.0f ? 255.0f : 329.698727446f * std::pow(t - 60.0f, -0.1332047592f);
			out[1] = t <= 66.0f ? 99.4708025861f * std::log(t) - 161.1195681661f : 288.1221695283f * std::pow(t - 60.0f, -0.0755148492f);
			out[2] = t >= 66.0f ? 255.0f : (t <= 19.0f ? 0.0f : 138.5177312231f * std::log(t - 10.0f) - 305.0447927307f);

			for (int i = 0; i < 3; ++i)
			{
				out[i] = std::clamp(out[i], 0.0f, 255.0f);
			}
		};

		float color[3];
		float white[3];
		rgb(kelvin, color);
		rgb(neutralColorTemp, white);

		for (int i = 0; i < 3; ++i)
		{
			tint[i] = color[i] / white[i];
		}
	}

	// Rows of the source's 3x4 edge colour matrix: the saturation about luminance, then the tint
	static void EdgeColorMatrix(float kelvin, float saturation, float (*rows)[4])
	{
		float tint[3];
		ColorTempTint(kelvin, tint);

		for (int row = 0; row < 3; ++row)
		{
			for (int column = 0; column < 3; ++column)
			{
				const float identity = row == column ? 1.0f : 0.0f;
				rows[row][column] = tint[row] * (saturation * identity + (1.0f - saturation) * luminance[column]);
			}

			rows[row][3] = 0.0f;
		}
	}

	static void DrawQuad(IDirect3DDevice9* device, float width, float height)
	{
		const QuadVertex vertices[] =
		{
			{ -0.5f, -0.5f, 0.0f, 1.0f, 0.0f, 0.0f },
			{ width - 0.5f, -0.5f, 0.0f, 1.0f, 1.0f, 0.0f },
			{ -0.5f, height - 0.5f, 0.0f, 1.0f, 0.0f, 1.0f },
			{ width - 0.5f, height - 0.5f, 0.0f, 1.0f, 1.0f, 1.0f },
		};

		device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, vertices, sizeof(QuadVertex));
	}

	static void SetPassStates(IDirect3DDevice9* device)
	{
		device->SetVertexShader(nullptr);
		device->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1);
		device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
		device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
		device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
		device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
		device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
		device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
		device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
		device->SetRenderState(D3DRS_FOGENABLE, FALSE);
		device->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
		device->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);

		for (DWORD sampler = 0; sampler < 3; ++sampler)
		{
			device->SetSamplerState(sampler, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
			device->SetSamplerState(sampler, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
			device->SetSamplerState(sampler, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
			device->SetSamplerState(sampler, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
			device->SetSamplerState(sampler, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
			device->SetSamplerState(sampler, D3DSAMP_SRGBTEXTURE, FALSE);
		}

		// the edge mask keeps its mips, as the source samples it
		device->SetSamplerState(2, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);
	}

	static void BlurInto(IDirect3DDevice9* device, IDirect3DTexture9* source, IDirect3DTexture9* target, float stepX, float stepY)
	{
		IDirect3DSurface9* surface = nullptr;

		if (FAILED(target->GetSurfaceLevel(0, &surface)))
		{
			return;
		}

		D3DSURFACE_DESC desc;
		surface->GetDesc(&desc);

		device->SetRenderTarget(0, surface);
		device->SetTexture(0, source);

		const float step[4] = { stepX, stepY, 0.0f, 0.0f };
		device->SetPixelShaderConstantF(4, step, 1);
		DrawQuad(device, static_cast<float>(desc.Width), static_cast<float>(desc.Height));

		surface->Release();
	}

	struct PassSettings
	{
		float edgeColorTemp;
		float edgeSaturation;
		float edgeMaskAdjust;
		float edgeAmount;
	};

	static void DrawPass(IDirect3DDevice9* device, IDirect3DBaseTexture9* mask, const PassSettings& settings)
	{
		IDirect3DSurface9* target = nullptr;

		if (FAILED(device->GetRenderTarget(0, &target)) || !target)
		{
			return;
		}

		D3DSURFACE_DESC desc;
		target->GetDesc(&desc);

		IDirect3DSurface9* scene = nullptr;
		IDirect3DSurface9* blur = nullptr;

		if (PrepareResources(device, desc)
			&& SUCCEEDED(resources.scene->GetSurfaceLevel(0, &scene))
			&& SUCCEEDED(resources.blur[0]->GetSurfaceLevel(0, &blur))
			&& SUCCEEDED(resources.state->Capture()))
		{
			device->StretchRect(target, nullptr, scene, nullptr, D3DTEXF_NONE);
			device->StretchRect(scene, nullptr, blur, nullptr, D3DTEXF_LINEAR);

			SetPassStates(device);
			device->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA);
			device->SetPixelShader(resources.blurShader);

			D3DSURFACE_DESC blurDesc;
			blur->GetDesc(&blurDesc);
			BlurInto(device, resources.blur[0], resources.blur[1], 1.0f / static_cast<float>(blurDesc.Width), 0.0f);
			BlurInto(device, resources.blur[1], resources.blur[0], 0.0f, 1.0f / static_cast<float>(blurDesc.Height));

			float constants[4][4];
			EdgeColorMatrix(settings.edgeColorTemp, settings.edgeSaturation, constants);
			constants[3][0] = settings.edgeMaskAdjust;
			constants[3][1] = settings.edgeAmount;
			constants[3][2] = 0.0f;
			constants[3][3] = 0.0f;

			device->SetRenderTarget(0, target);
			device->SetTexture(0, resources.scene);
			device->SetTexture(1, resources.blur[0]);
			device->SetTexture(2, mask);
			device->SetPixelShaderConstantF(0, &constants[0][0], 4);
			device->SetPixelShader(resources.compositeShader);
			// the source writes no alpha the scene could need
			device->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE);
			DrawQuad(device, static_cast<float>(desc.Width), static_cast<float>(desc.Height));

			resources.state->Apply();
		}

		SafeRelease(blur);
		SafeRelease(scene);
		target->Release();
	}

	void ReviveFx::RB_DrawView2D_Hk(void* viewInfo)
	{
		DrawBefore2D();
		reinterpret_cast<void(*)(void*)>(Utils::Hook::Rebase(RB_DrawView2D))(viewInfo);
	}

	void ReviveFx::DrawBefore2D()
	{
		// The source fades the pass in and out with the vision transition
		const auto now = std::chrono::steady_clock::now();
		const float elapsed = lastFrame == std::chrono::steady_clock::time_point{} ? 0.0f : std::chrono::duration<float>(now - lastFrame).count();
		lastFrame = now;

		const float blendTime = r_reviveFX_blendTime.Get<float>();
		const float goal = r_reviveFX_enable.Get<bool>() ? 1.0f : 0.0f;
		const float step = blendTime > 0.0f ? std::min(elapsed, 0.25f) / blendTime : 1.0f;
		weight = goal > weight ? std::min(goal, weight + step) : std::max(goal, weight - step);

		if (weight <= 0.0f)
		{
			return;
		}

		const auto backEndData = *reinterpret_cast<const std::uint8_t* const*>(Utils::Hook::Rebase(backEndDataPointer));

		if (!backEndData
			|| (backEndData[backEndData_drawType] & drawType3D) == 0
			|| *reinterpret_cast<const std::uint32_t*>(backEndData + backEndData_viewInfoCount) == 0)
		{
			return;
		}

		const auto* const image = maskImage.load(std::memory_order_acquire);
		IDirect3DDevice9* const device = *Game::dx_device;

		if (!image || !image->texture.basemap || !device || Renderer::IsDeviceRecoveryActive())
		{
			return;
		}

		const PassSettings settings
		{
			r_reviveFX_edgeColorTemp.Get<float>(),
			r_reviveFX_edgeSaturation.Get<float>(),
			r_reviveFX_edgeMaskAdjust.Get<float>(),
			r_reviveFX_edgeAmount.Get<float>() * weight,
		};

		DrawPass(device, image->texture.basemap, settings);
	}

	void ReviveFx::TrackMask()
	{
		Game::GfxImage* image = nullptr;

		if (Game::CL_IsCgameInitialized(0))
		{
			if (const auto* const entry = Game::DB_FindXAssetEntry(Game::ASSET_TYPE_MATERIAL, maskMaterialName))
			{
				const auto* const material = entry->asset.header.material;

				if (material && material->textureCount > 0 && material->textureTable)
				{
					image = material->textureTable[0].u.image;
				}
			}
		}
		else if (r_reviveFX_enable.Get<bool>())
		{
			// a pass the last game's afterlife left on ends with it
			r_reviveFX_enable.Set(false);
		}

		maskImage.store(image, std::memory_order_release);
	}

	void ReviveFx::RegisterDvars()
	{
		// The values of BO2's zm_afterlife vision, which the afterlife script sets for its ghost
		r_reviveFX_enable = Dvar::Register("r_reviveFX_enable", false, Game::DVAR_NONE, "Draw the revive post pass (set by the server)");
		r_reviveFX_edgeColorTemp = Dvar::Register("r_reviveFX_edgeColorTemp", 6500.0f, 1000.0f, 40000.0f, Game::DVAR_NONE, "Colour temperature of the revive pass edges, in Kelvin");
		r_reviveFX_edgeSaturation = Dvar::Register("r_reviveFX_edgeSaturation", 0.665f, 0.0f, 10.0f, Game::DVAR_NONE, "Saturation of the revive pass edges");
		r_reviveFX_edgeMaskAdjust = Dvar::Register("r_reviveFX_edgeMaskAdjust", 0.1f, -1.0f, 1.0f, Game::DVAR_NONE, "Added to the revive pass edge mask");
		r_reviveFX_edgeAmount = Dvar::Register("r_reviveFX_edgeAmount", 1.0f, 0.0f, 1.0f, Game::DVAR_NONE, "Strength of the revive pass");
		r_reviveFX_blendTime = Dvar::Register("r_reviveFX_blendTime", 1.0f, 0.0f, 60.0f, Game::DVAR_NONE, "Seconds the revive pass takes to fade in or out");
	}

	ReviveFx::ReviveFx()
	{
		if (Dedicated::IsEnabled() || Remix::Remix::IsActive())
		{
			return;
		}

		if (!Utils::Hook::BranchesTo(RB_Draw3D_RB_DrawView2DCall, RB_DrawView2D, HOOK_CALL)
			|| !Utils::Hook::MatchesBytes(RB_Draw3D_BackEndDataLoad, backEndDataLoad, sizeof(backEndDataLoad)))
		{
			Logger::Error("revivefx: RB_Draw3D does not read as expected, no revive pass\n");
			return;
		}

		if (!view2DHook.Initialize(RB_Draw3D_RB_DrawView2DCall, reinterpret_cast<void*>(RB_DrawView2D_Hk), HOOK_CALL)->Install()->IsInstalled())
		{
			Logger::Error("revivefx: could not seat the view 2D hook, no revive pass\n");
			return;
		}

		Events::OnDvarInit([]
		{
			RegisterDvars();
		});

		Scheduler::Loop(TrackMask, Scheduler::Pipeline::CLIENT, std::chrono::milliseconds(100));

		// the device drops its render targets, shaders and state blocks
		Renderer::OnDeviceRecoveryBegin([]
		{
			ReleaseResources();
		});
	}
}
