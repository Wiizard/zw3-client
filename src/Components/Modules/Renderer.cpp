#include "STDInclude.hpp"

#include "Renderer.hpp"
#include "Dedicated.hpp"
#include "Events.hpp"
#include "Logger.hpp"
#include "RawMouse.hpp"
#include "Scheduler.hpp"
#include "RendererDepthBias.hpp"
#include "RendererSceneCopy.hpp"
#include "RendererUpgrades.hpp"
#include "RendererQuality.hpp"
#include "RendererPicmip.hpp"
#include "RendererReflections.hpp"
#include "RendererMaterials.hpp"
#include "RendererShadowSampler.hpp"
#include "RendererShadowSize.hpp"
#include "RendererShadowSoftness.hpp"
#include "RendererSunShadow.hpp"
#include "RendererTextureFilter.hpp"
#include "RendererArchitecture.hpp"
#include "FxSpotlight.hpp"
#include "Remix/Remix.hpp"

extern "C"
{
	void BackendFrameStub();

	std::uintptr_t Renderer_SwapChainIndex = 0;

	void Renderer_BackendFrameHandler()
	{
		Components::Renderer::BackendFrameHandler();
	}
}

namespace Components
{
	std::vector<std::function<Renderer::BackendCallback>> Renderer::backendFrameSignal;
	std::vector<std::function<Renderer::BackendCallback>> Renderer::singleBackendFrameSignal;

	std::vector<std::function<Renderer::Callback>> Renderer::endRecoverDeviceSignal;
	std::vector<std::function<Renderer::Callback>> Renderer::beginRecoverDeviceSignal;

	constexpr std::uintptr_t vidConfig_displaySize = 0x148CCC908;

	constexpr std::uintptr_t RB_EndFrame_SwapBuffers = 0x14004FD20;
	constexpr std::uintptr_t swapChainIndex = 0x148CCA144;
	static const std::uint8_t swapChainIndexLoad[] = { 0x48, 0x63, 0x05, 0x1D, 0xA4, 0xC7, 0x08 };

	constexpr std::uintptr_t R_RecoverLostDevice_BeginCall = 0x1400336DB;
	constexpr std::uintptr_t R_RecoverLostDevice_EndCall = 0x1400339B7;
	constexpr std::uintptr_t DB_BeginRecoverLostDevice = 0x14012CF30;
	constexpr std::uintptr_t DB_EndRecoverLostDevice = 0x14012D1B0;

	// R_RecoverLostDevice's per-image reload ends in Com_Error(ERR_DROP) for
	// an image without a texture that it cannot load from disk.
	constexpr std::uintptr_t R_ReloadLostImage_NoFileJump = 0x140037E87;
	constexpr std::uintptr_t R_ReloadLostImage_NoWayJump = 0x140037EA1;
	constexpr std::uintptr_t Com_Error = 0x1401F38F0;

	constexpr std::uintptr_t CL_Vid_Restart_f_ShutdownCall = 0x1400FDCCC;
	constexpr std::uintptr_t CL_Vid_Restart_f_InitRendererCall = 0x1400FDE77;
	constexpr std::uintptr_t R_Shutdown = 0x140032C10;
	constexpr std::uintptr_t CL_InitRenderer = 0x1400FBD60;

	constexpr std::uintptr_t gfxDrawMethod_baseTechType = 0x14913B404;

	constexpr std::uintptr_t gfxCmdBufSourceState = 0x148F0DA20;
	constexpr std::size_t codeImages = 0x12C0;
	constexpr std::size_t codeImageSamplerStates = 0x1398;
	constexpr std::size_t codeImageCount = 27;
	constexpr std::size_t imageName = 0x20;

	struct BudgetSite
	{
		std::uintptr_t address;
		std::uint8_t immediateOffset;
		std::uint32_t stock;
	};

	constexpr std::uint32_t budgetScale = 4;

	static const BudgetSite budgetSites[] =
	{
		{ 0x140038D2A, 3, 0x480000 },
		{ 0x140038D46, 1, 0x480000 },
		{ 0x140038D78, 1, 0x480000 },
		{ 0x140038DA7, 1, 0x480000 },
		{ 0x140065331, 1, 0x480000 },
		{ 0x140065471, 1, 0x480000 },
		{ 0x140038DCF, 6, 0x100000 },
		{ 0x140038ECC, 3, 0x100000 },
		{ 0x140038E07, 1, 0x200000 },
		{ 0x140038E90, 1, 0x200000 },
		{ 0x140038EE4, 1, 0x200000 },
		{ 0x140038F83, 1, 0x200000 },
	};

	// The skinned cache has a copy of its normals beside it, 8 bytes for each
	// vertex of 32, one block for each of the two frames in the image's own data.
	// It has to grow with the cache: past its end lie the renderer's source state
	// and the worker commands, which a crowd of zombies overwrote.
	constexpr std::uintptr_t skinnedCacheNormals = 0x148CCCE64;
	constexpr std::size_t skinnedCacheNormalsSize = 0x480000 / 32 * 8;
	static const Utils::Hook::LeaSite skinnedCacheNormalsLea = { 0x14001BCEE, Utils::Hook::leaRdx, skinnedCacheNormals };

	// Both frames find their block with index * 9 << 17.
	static const std::uintptr_t skinnedCacheNormalsShifts[] = { 0x14001BD04, 0x14001BD21 };
	static const std::uint8_t skinnedCacheNormalsShiftBytes[][4] = { { 0x48, 0xC1, 0xE1, 0x11 }, { 0x48, 0xC1, 0xE0, 0x11 } };
	constexpr std::uint8_t budgetScaleShift = 2;
	static_assert(budgetScale == 1 << budgetScaleShift);
	static_assert(skinnedCacheNormalsSize == 9 << 17);

	static bool RaiseSkinnedCacheNormals()
	{
		if (!Utils::Hook::IsLeaIntact(skinnedCacheNormalsLea))
		{
			return false;
		}

		for (std::size_t i = 0; i < std::size(skinnedCacheNormalsShifts); ++i)
		{
			if (!Utils::Hook::MatchesBytes(skinnedCacheNormalsShifts[i], skinnedCacheNormalsShiftBytes[i], sizeof(skinnedCacheNormalsShiftBytes[i])))
			{
				return false;
			}
		}

		auto* const block = Utils::Hook::AllocateDataNear(skinnedCacheNormalsLea.address, 2 * skinnedCacheNormalsSize * budgetScale);

		if (!block || !Utils::Hook::CanLeaReach(skinnedCacheNormalsLea, block))
		{
			return false;
		}

		for (std::size_t i = 0; i < std::size(skinnedCacheNormalsShifts); ++i)
		{
			Utils::Hook::Set<std::uint8_t>(skinnedCacheNormalsShifts[i] + 3, skinnedCacheNormalsShiftBytes[i][3] + budgetScaleShift);
		}

		Utils::Hook::PointLeaAt(skinnedCacheNormalsLea, block);
		return true;
	}

	static bool RaiseRenderBudgets()
	{
		for (const BudgetSite& site : budgetSites)
		{
			if (Utils::Hook::Get<std::uint32_t>(site.address + site.immediateOffset) != site.stock)
			{
				return false;
			}
		}

		if (!RaiseSkinnedCacheNormals())
		{
			return false;
		}

		for (const BudgetSite& site : budgetSites)
		{
			Utils::Hook::Set<std::uint32_t>(site.address + site.immediateOffset, site.stock * budgetScale);
		}

		return true;
	}

	Dvar::Var Renderer::r_forceTechnique;
	Dvar::Var Renderer::r_listSamplers;

	static Utils::Hook hooks[7];

	void Renderer::BackendFrameHandler()
	{
		IDirect3DDevice9* device = *Game::dx_device;

		if (device)
		{
			device->AddRef();

			for (const auto& callback : backendFrameSignal)
			{
				callback(device);
			}

			const auto copy = std::move(singleBackendFrameSignal);
			singleBackendFrameSignal.clear();

			for (const auto& callback : copy)
			{
				callback(device);
			}

			device->Release();
		}
	}

	void Renderer::OnNextBackendFrame(const std::function<BackendCallback>& callback)
	{
		singleBackendFrameSignal.push_back(callback);
	}

	void Renderer::OnTextureLoaded(const Game::GfxImageLoadDef* loadDef, const Game::GfxImage* image)
	{
		RendererReflections::OnTextureLoaded(loadDef, image);
	}

	void Renderer::OnBackendFrame(const std::function<BackendCallback>& callback)
	{
		backendFrameSignal.push_back(callback);
	}

	void Renderer::OnDeviceRecoveryEnd(const std::function<Callback>& callback)
	{
		endRecoverDeviceSignal.push_back(callback);
	}

	void Renderer::OnDeviceRecoveryBegin(const std::function<Callback>& callback)
	{
		beginRecoverDeviceSignal.push_back(callback);
	}

	int Renderer::Width()
	{
		return reinterpret_cast<LPPOINT>(Utils::Hook::Rebase(vidConfig_displaySize))->x;
	}

	int Renderer::Height()
	{
		return reinterpret_cast<LPPOINT>(Utils::Hook::Rebase(vidConfig_displaySize))->y;
	}

	void Renderer::ForceTechnique()
	{
		const auto forceTechnique = r_forceTechnique.Get<int>();

		if (forceTechnique > 0)
		{
			*reinterpret_cast<int*>(Utils::Hook::Rebase(gfxDrawMethod_baseTechType)) = forceTechnique;
		}
	}

	void Renderer::ListSamplers()
	{
		if (!r_listSamplers.Get<bool>())
		{
			return;
		}

		const auto source = Utils::Hook::Rebase(gfxCmdBufSourceState);

		auto* font = Game::R_RegisterFont("fonts/smallFont", 0);
		const auto height = Game::R_TextHeight(font);
		const auto scale = 1.0f;
		float color[] = { 0.0f, 1.0f, 0.0f, 1.0f };

		for (std::size_t i = 0; i < codeImageCount; ++i)
		{
			const auto* image = *reinterpret_cast<const std::uint8_t* const*>(source + codeImages + i * sizeof(void*));
			const auto samplerState = *reinterpret_cast<const std::uint8_t*>(source + codeImageSamplerStates + i);

			const char* name = "---";

			if (image == nullptr)
			{
				color[0] = 1.f;
			}
			else
			{
				color[0] = 0.f;
				name = *reinterpret_cast<const char* const*>(image + imageName);
			}

			const auto* str = Utils::String::Format("{}/{:#X} => {} {}", i, i, name, std::to_string(samplerState));

			Game::R_AddCmdDrawText(str, std::numeric_limits<int>::max(), font, 15.0f, (height * scale + 1) * (i + 1) + 14.0f, scale, scale, 0.0f, color, 0);
		}
	}

	static std::atomic_bool isDeviceRecoveryActive = false;
	static std::atomic_bool isDeviceRecoveryComplete = true;

	bool Renderer::IsDeviceRecoveryActive()
	{
		return isDeviceRecoveryActive.load(std::memory_order_acquire);
	}

	void Renderer::FinishLoading()
	{
		if (!isDeviceRecoveryComplete.load(std::memory_order_acquire))
		{
			return;
		}

		isDeviceRecoveryActive.store(false, std::memory_order_release);
	}

	void Renderer::PreVidRestart()
	{
		isDeviceRecoveryComplete.store(false, std::memory_order_release);
		isDeviceRecoveryActive.store(true, std::memory_order_release);
		RawMouse::SuspendMouseInput();

		if (!Game::Sys_IsRenderThread())
		{
			Game::R_SyncRenderThread();
		}

		for (const auto& callback : beginRecoverDeviceSignal)
		{
			callback();
		}
	}

	void Renderer::PostVidRestart()
	{
		isDeviceRecoveryComplete.store(true, std::memory_order_release);
		isDeviceRecoveryActive.store(false, std::memory_order_release);

		for (const auto& callback : endRecoverDeviceSignal)
		{
			callback();
		}
	}

	void Renderer::DB_BeginRecoverLostDevice_Hk()
	{
		isDeviceRecoveryComplete.store(false, std::memory_order_release);
		isDeviceRecoveryActive.store(true, std::memory_order_release);
		RawMouse::SuspendMouseInput();

		reinterpret_cast<void(*)()>(Utils::Hook::Rebase(DB_BeginRecoverLostDevice))();

		for (const auto& callback : beginRecoverDeviceSignal)
		{
			callback();
		}
	}

	void Renderer::DB_EndRecoverLostDevice_Hk()
	{
		reinterpret_cast<void(*)()>(Utils::Hook::Rebase(DB_EndRecoverLostDevice))();

		isDeviceRecoveryComplete.store(true, std::memory_order_release);
		isDeviceRecoveryActive.store(false, std::memory_order_release);

		for (const auto& callback : endRecoverDeviceSignal)
		{
			callback();
		}
	}

	// An image a zone names whose file never loaded has no texture before the
	// device is lost either, and the engine drops with Com_Error when it cannot
	// reload it. That error leaves R_RecoverLostDevice between
	// DB_BeginRecoverLostDevice and DB_EndRecoverLostDevice: the database stays
	// flagged as recovering, the next zone load waits for that flag forever and
	// the next vid_restart (switching out of full screen) deadlocks on it. The
	// image stays without a texture, as it was, and recovery runs to its end.
	static void R_ReloadLostImage_Error_Hk(int, const char* format, const char* name)
	{
		static std::mutex reportedMutex;
		static std::unordered_set<std::string> reported;

		const std::string imageName = name ? name : "";

		{
			std::lock_guard lock(reportedMutex);

			if (!reported.insert(imageName).second)
			{
				return;
			}
		}

		Logger::Warning("renderer: {}, it stays without a texture as before the device was lost\n", Utils::String::VA(format, imageName.data()));
	}

	void Renderer::R_Shutdown_Hk(int destroyWindow)
	{
		PreVidRestart();
		reinterpret_cast<void(*)(int)>(Utils::Hook::Rebase(R_Shutdown))(destroyWindow);
	}

	void Renderer::CL_InitRenderer_Hk()
	{
		reinterpret_cast<void(*)()>(Utils::Hook::Rebase(CL_InitRenderer))();
		PostVidRestart();
	}

	Renderer::Renderer()
	{
		if (Dedicated::IsEnabled())
		{
			return;
		}

		if (!RaiseRenderBudgets())
		{
			Logger::Error("renderer: the dynamic buffers do not read as expected, the skinned cache and index buffers stay stock\n");
		}

		if (!RendererDepthBias::Install())
		{
			Logger::Error("renderer: decal depth-bias calls differ; precise BO3 decal offsets not installed\n");
		}

		if (!RendererSceneCopy::Install())
		{
			Logger::Error("renderer: the draw lists differ; shock waves hide converted water\n");
		}

		if (!RendererSunShadow::Install())
		{
			Logger::Error("renderer: the choice of shadowed lights differs; models lit by the sun flash when no sunlit ground is in view\n");
		}

		Events::OnDvarInit(RendererUpgrades::Register);
		Events::OnDvarInit(RendererQuality::Register);

		if (!RendererPicmip::Install())
		{
			Logger::Error("renderer: the texture size calls differ; the engine picks picmip from the card's own memory\n");
		}

		if (!RendererShadowSize::Install())
		{
			Logger::Error("renderer: the shadow map sizes differ; shadows stay at the original size\n");
		}

		if (!RendererShadowSoftness::Install())
		{
			Logger::Error("renderer: the shadow set-up differs; shadow edges stay as hard as they were\n");
		}

		if (RendererTextureFilter::Install())
		{
			Events::OnDvarInit(RendererTextureFilter::Register);
			OnBackendFrame(RendererTextureFilter::Watch);
		}
		else
		{
			Logger::Error("renderer: the texture filter calls differ; floors stay as blurred as r_texFilterAnisoMin says\n");
		}

		if (!Remix::Remix::IsActive())
		{
			OnBackendFrame([](IDirect3DDevice9* device) { RendererQuality::Watch(device, RendererUpgrades::IsChosen()); });
			Events::OnDvarInit(RendererRepeats::Register);
			OnBackendFrame(RendererRepeats::Watch);
			OnBackendFrame(RendererShadowSampler::Watch);
			OnDeviceRecoveryBegin(RendererShadowSampler::Release);

			if (RendererMaterials::Install())
			{
				Events::OnDvarInit(RendererMaterials::Register);
				OnBackendFrame(RendererMaterials::Report);
				OnBackendFrame(RendererMaterials::PrepareGrain);
				OnDeviceRecoveryBegin(RendererMaterials::ReleaseGrain);
			}
			else
			{
				Logger::Error("renderer: the shader calls differ; models and walls keep the engine's materials\n");
			}

			if (RendererReflections::Install())
			{
				OnBackendFrame(RendererReflections::Choose);
			}
			else
			{
				Logger::Error("renderer: the image upload differs; the reflections of converted maps stay as bright as they came\n");
			}
		}

		if (!FxSpotlight::Install())
		{
			Logger::Error("renderer: spotlight spawn calls differ; BO3 spotlight lifecycle correction not installed\n");
		}

		// Apply the same general cull policy as the converter to existing BO3
		// exports. The completed backend frame owns these loaded world arrays.
		static std::atomic_bool refreshArchitecture{true};
		Events::OnCGameInit([] { refreshArchitecture.store(true); });
		Events::OnCLDisconnected([](bool) { refreshArchitecture.store(true); });
		OnBackendFrame([](IDirect3DDevice9*)
		{
			static Game::GfxWorld* previousWorld = nullptr;
			static Game::GfxStaticModelDrawInst* previousDraws = nullptr;
			auto* world = Utils::Hook::Get<Game::GfxWorld*>(RendererDepthBias::worldAddress);
			auto* draws = world ? world->dpvs.smodelDrawInsts : nullptr;
			const bool refresh = refreshArchitecture.exchange(false);
			if (!refresh && world == previousWorld && draws == previousDraws) return;
			previousWorld = world;
			previousDraws = draws;
			const auto result = RendererArchitecture::Raise(world, RendererDepthBias::IsConvertedWorld());
			if (result.changed) Logger::Print("renderer: preserved BO3 static-object draw distance for {} instances ({} clusters)\n", result.changed, result.clusters);
		});

		const bool isExpected = Utils::Hook::MatchesBytes(RB_EndFrame_SwapBuffers, swapChainIndexLoad, sizeof(swapChainIndexLoad))
			&& Utils::Hook::BranchesTo(R_RecoverLostDevice_BeginCall, DB_BeginRecoverLostDevice, false)
			&& Utils::Hook::BranchesTo(R_RecoverLostDevice_EndCall, DB_EndRecoverLostDevice, false)
			&& Utils::Hook::BranchesTo(CL_Vid_Restart_f_ShutdownCall, R_Shutdown, false)
			&& Utils::Hook::BranchesTo(CL_Vid_Restart_f_InitRendererCall, CL_InitRenderer, false)
			&& Utils::Hook::BranchesTo(R_ReloadLostImage_NoFileJump, Com_Error, true)
			&& Utils::Hook::BranchesTo(R_ReloadLostImage_NoWayJump, Com_Error, true);

		if (!isExpected)
		{
			Logger::Error("renderer: the renderer does not read as expected, no renderer hooks\n");
			return;
		}

		Renderer_SwapChainIndex = Utils::Hook::Rebase(swapChainIndex);

		bool isSeated = hooks[0].Initialize(RB_EndFrame_SwapBuffers, BackendFrameStub, HOOK_CALL)->Install()->IsInstalled();
		isSeated = hooks[1].Initialize(R_RecoverLostDevice_BeginCall, reinterpret_cast<void*>(DB_BeginRecoverLostDevice_Hk), HOOK_CALL)->Install()->IsInstalled() && isSeated;
		isSeated = hooks[2].Initialize(R_RecoverLostDevice_EndCall, reinterpret_cast<void*>(DB_EndRecoverLostDevice_Hk), HOOK_CALL)->Install()->IsInstalled() && isSeated;
		isSeated = hooks[3].Initialize(CL_Vid_Restart_f_ShutdownCall, reinterpret_cast<void*>(R_Shutdown_Hk), HOOK_CALL)->Install()->IsInstalled() && isSeated;
		isSeated = hooks[4].Initialize(CL_Vid_Restart_f_InitRendererCall, reinterpret_cast<void*>(CL_InitRenderer_Hk), HOOK_CALL)->Install()->IsInstalled() && isSeated;
		isSeated = hooks[5].Initialize(R_ReloadLostImage_NoFileJump, reinterpret_cast<void*>(R_ReloadLostImage_Error_Hk), HOOK_JUMP)->Install()->IsInstalled() && isSeated;
		isSeated = hooks[6].Initialize(R_ReloadLostImage_NoWayJump, reinterpret_cast<void*>(R_ReloadLostImage_Error_Hk), HOOK_JUMP)->Install()->IsInstalled() && isSeated;

		if (!isSeated)
		{
			for (auto& hook : hooks)
			{
				hook.Uninstall();
			}

			Logger::Error("renderer: could not seat every renderer hook\n");
			return;
		}

		Utils::Hook::Nop(RB_EndFrame_SwapBuffers + 5, sizeof(swapChainIndexLoad) - 5);

		Scheduler::Loop([]
		{
			if (Game::CL_IsCgameInitialized(0))
			{
				ForceTechnique();
				ListSamplers();
			}
		}, Scheduler::Pipeline::RENDERER);

		Events::OnDvarInit([]
		{
			r_forceTechnique = Game::Dvar_RegisterInt("r_forceTechnique", 0, 0, 14, Game::DVAR_NONE, "Force a base technique on the renderer");
			r_listSamplers = Game::Dvar_RegisterBool("r_listSamplers", false, Game::DVAR_NONE, "List samplers & sampler states");
		});
	}
}
