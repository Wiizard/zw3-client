#include "STDInclude.hpp"

#include "Menu.hpp"
#include "MenuInputState.hpp"

#include "imgui.h"
#include "imgui_impl_dx9.h"
#include "imgui_impl_win32.h"

#include "Api.hpp"
#include "AreaExposure.hpp"
#include "AutoLook.hpp"
#include "Core.hpp"
#include "Culling.hpp"
#include "DebugDraw.hpp"
#include "Device.hpp"
#include "Engine.hpp"
#include "FixedFunction.hpp"
#include "Fog.hpp"
#include "Lights.hpp"
#include "Look.hpp"
#include "MapEditor.hpp"
#include "MapSettings.hpp"
#include "MotionTracker.hpp"
#include "Options.hpp"
#include "Outdoor.hpp"
#include "PbrMaterials.hpp"
#include "Profiler.hpp"
#include "Scene.hpp"
#include "Settings.hpp"
#include "Sky.hpp"
#include "TextureTags.hpp"
#include "Triggers.hpp"
#include "Weather.hpp"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace Components::Remix::Menu
{
	static bool isReady = false;
	static MenuInputState inputState;
	static std::atomic<bool> inputResetRequested{ false };
	static IDirect3DDevice9* deviceIdentity = nullptr;
	static std::string settingsMessage;

	void UnhookWindow();

	static WNDPROC originalFunction = nullptr;
	static HWND hookedWindow = nullptr;
	static HHOOK messageHook = nullptr;

	static std::atomic<bool> menuOwnsInput{ false };

	struct QueuedMessage
	{
		HWND hwnd;
		UINT message;
		WPARAM wparam;
		LPARAM lparam;
	};

	static std::mutex queueMutex;
	static std::vector<QueuedMessage> queue;

	constexpr std::size_t maxQueued = 512;

	static bool ImGuiWants(UINT message)
	{
		if ((message >= WM_MOUSEFIRST && message <= WM_MOUSELAST)
			|| (message >= WM_KEYFIRST && message <= WM_KEYLAST))
		{
			return true;
		}

		switch (message)
		{
		case WM_MOUSELEAVE:
		case WM_NCMOUSELEAVE:
		case WM_SETFOCUS:
		case WM_KILLFOCUS:
		case WM_INPUTLANGCHANGE:
		case WM_CHAR:
			return true;
		default:
			return false;
		}
	}

	static bool IsRelease(UINT message)
	{
		switch (message)
		{
		case WM_KEYUP:
		case WM_SYSKEYUP:
		case WM_LBUTTONUP:
		case WM_RBUTTONUP:
		case WM_MBUTTONUP:
		case WM_XBUTTONUP:
			return true;

		default:
			return false;
		}
	}

	static bool ShouldSwallow(UINT message)
	{
		if (!menuOwnsInput.load(std::memory_order_relaxed))
		{
			return false;
		}

		if (IsRelease(message))
		{
			return false;
		}

		if (message >= WM_MOUSEFIRST && message <= WM_MOUSELAST)
		{
			return true;
		}

		if (message >= WM_KEYFIRST && message <= WM_KEYLAST)
		{
			return true;
		}

		return false;
	}

	static LRESULT CALLBACK WndProcDetour(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
	{

		if (ImGuiWants(message))
		{
			std::lock_guard<std::mutex> lock(queueMutex);

			if (queue.size() >= maxQueued)
			{
				queue.erase(queue.begin());
			}

			queue.push_back({ hwnd, message, wparam, lparam });
		}

		if (ShouldSwallow(message))
		{
			return TRUE;
		}

		return CallWindowProcA(originalFunction, hwnd, message, wparam, lparam);
	}

	static void QueueMessage(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
	{
		std::lock_guard<std::mutex> lock(queueMutex);

		if (queue.size() >= maxQueued)
		{
			queue.erase(queue.begin());
		}

		queue.push_back({ hwnd, message, wparam, lparam });
	}

	static LRESULT CALLBACK GetMessageHook(int code, WPARAM wparam, LPARAM lparam)
	{
		if (code == HC_ACTION && wparam == PM_REMOVE && lparam)
		{
			MSG* message = reinterpret_cast<MSG*>(lparam);

			const bool isOurWindow = message->hwnd == hookedWindow || IsChild(hookedWindow, message->hwnd);

			if (isOurWindow && ImGuiWants(message->message))
			{
				QueueMessage(message->hwnd, message->message, message->wParam, message->lParam);
			}

			if (isOurWindow && ShouldSwallow(message->message))
			{
				if (message->message == WM_KEYDOWN || message->message == WM_SYSKEYDOWN)
				{
					TranslateMessage(message);
				}

				message->message = WM_NULL;
			}
		}

		return CallNextHookEx(messageHook, code, wparam, lparam);
	}

	static bool InstallMessageHook(HWND window)
	{
		const DWORD thread = GetWindowThreadProcessId(window, nullptr);

		messageHook = SetWindowsHookExA(WH_GETMESSAGE, &GetMessageHook, nullptr, thread);

		if (!messageHook)
		{
			LogError() << "overlay: could not hook the game window's message queue, GetLastError=" << GetLastError();
			return false;
		}

		hookedWindow = window;

		Log() << "overlay: reading input from the game window's message queue (Remix mode: Remix replaces the"
				 " window procedure when the device resets)";

		return true;
	}

	struct PolledKey
	{
		int virtualKey;
		ImGuiKey key;
	};

	static const PolledKey polledKeys[] = {
		{ VK_INSERT, ImGuiKey_Insert },
		{ VK_END, ImGuiKey_End },
		{ VK_NEXT, ImGuiKey_PageDown },
		{ VK_PRIOR, ImGuiKey_PageUp },
		{ VK_HOME, ImGuiKey_Home },
		{ VK_F5, ImGuiKey_F5 },
		{ VK_F6, ImGuiKey_F6 },
		{ VK_F7, ImGuiKey_F7 },
		{ VK_F8, ImGuiKey_F8 },
		{ VK_F9, ImGuiKey_F9 },
		{ VK_F10, ImGuiKey_F10 },
		{ VK_F11, ImGuiKey_F11 },
		{ VK_ESCAPE, ImGuiKey_Escape },
		{ VK_RETURN, ImGuiKey_Enter },
		{ VK_TAB, ImGuiKey_Tab },
		{ VK_BACK, ImGuiKey_Backspace },
		{ VK_DELETE, ImGuiKey_Delete },
		{ VK_SPACE, ImGuiKey_Space },
		{ VK_LEFT, ImGuiKey_LeftArrow },
		{ VK_RIGHT, ImGuiKey_RightArrow },
		{ VK_UP, ImGuiKey_UpArrow },
		{ VK_DOWN, ImGuiKey_DownArrow },
		{ VK_LCONTROL, ImGuiKey_LeftCtrl },
		{ VK_RCONTROL, ImGuiKey_RightCtrl },
		{ VK_LSHIFT, ImGuiKey_LeftShift },
		{ VK_RSHIFT, ImGuiKey_RightShift },
		{ VK_LMENU, ImGuiKey_LeftAlt },
		{ VK_RMENU, ImGuiKey_RightAlt },
	};

	static bool wasDown[IM_ARRAYSIZE(polledKeys)] = {};
	static bool wasControl = false;
	static bool wasShift = false;
	static bool wasAlt = false;

	static bool IsHeld(int virtualKey)
	{
		return (GetAsyncKeyState(virtualKey) & 0x8000) != 0;
	}

	static void SendModifier(ImGuiIO& io, ImGuiKey modifier, bool isDown, bool& wasModifierDown)
	{
		if (isDown == wasModifierDown)
		{
			return;
		}

		io.AddKeyEvent(modifier, isDown);
		wasModifierDown = isDown;
	}

	void PollKeyboard()
	{
		if (!hookedWindow || GetForegroundWindow() != GetAncestor(hookedWindow, GA_ROOT))
		{
			return;
		}

		ImGuiIO& io = ImGui::GetIO();

		for (int i = 0; i < IM_ARRAYSIZE(polledKeys); ++i)
		{
			const bool isDown = IsHeld(polledKeys[i].virtualKey);

			if (isDown != wasDown[i])
			{
				io.AddKeyEvent(polledKeys[i].key, isDown);
				wasDown[i] = isDown;
			}
		}

		SendModifier(io, ImGuiMod_Ctrl, IsHeld(VK_CONTROL), wasControl);
		SendModifier(io, ImGuiMod_Shift, IsHeld(VK_SHIFT), wasShift);
		SendModifier(io, ImGuiMod_Alt, IsHeld(VK_MENU), wasAlt);
	}

	void DrainInput()
	{
		std::vector<QueuedMessage> pending;

		{
			std::lock_guard<std::mutex> lock(queueMutex);
			pending.swap(queue);
		}

		for (const QueuedMessage& queued : pending)
		{
			ImGui_ImplWin32_WndProcHandler(queued.hwnd, queued.message, queued.wparam, queued.lparam);
		}
	}

	void SetMenuOwnsInput(bool shouldOwnInput)
	{
		menuOwnsInput.store(shouldOwnInput, std::memory_order_relaxed);
	}

	bool HookWindow(HWND window)
	{
		if ((originalFunction || messageHook) && hookedWindow == window)
		{
			return true;
		}

		if (originalFunction || messageHook)
		{
			UnhookWindow();
		}

		if (!window || !IsWindow(window))
		{
			return false;
		}

		if (Core::IsRemixMode())
		{
			return InstallMessageHook(window);
		}

		originalFunction = reinterpret_cast<WNDPROC>(
			SetWindowLongPtrA(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&WndProcDetour)));

		if (!originalFunction)
		{
			LogError() << "overlay: could not subclass the game window, GetLastError="
					   << GetLastError();
			return false;
		}

		hookedWindow = window;

		Log() << "overlay: window subclassed";

		return true;
	}

	void UnhookWindow()
	{
		if (messageHook)
		{
			UnhookWindowsHookEx(messageHook);
			messageHook = nullptr;
		}

		if (originalFunction && hookedWindow && IsWindow(hookedWindow))
		{
			SetWindowLongPtrA(hookedWindow, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(originalFunction));
		}

		originalFunction = nullptr;
		hookedWindow = nullptr;

		menuOwnsInput.store(false, std::memory_order_relaxed);

		std::lock_guard<std::mutex> lock(queueMutex);
		queue.clear();
	}

	enum class CheckState
	{
		Off,
		Working,
		Problem,
	};

	struct CheckRow
	{
		const char* name;
		CheckState state;
		std::string detail;
	};

	static std::string Format(const char* format, ...)
	{
		char text[1024];

		va_list arguments;
		va_start(arguments, format);
		std::vsnprintf(text, sizeof(text), format, arguments);
		va_end(arguments);

		return text;
	}

	static std::vector<CheckRow> CollectRemixChecks()
	{
		const Core::Config& config = Core::GetConfig();
		std::vector<CheckRow> rows;

		const RemixStats remixStats = GetStats();

		if (!Core::IsRemixLoaded())
		{
			rows.push_back({ "RTX Remix", CheckState::Problem, Format(
				"the runtime did not load from %s (see the console)", config.remixDll.c_str()) });
		}
		else if (!remixStats.isHookInstalled)
		{
			rows.push_back({ "RTX Remix", CheckState::Problem,
				"runtime loaded, but the camera hook is not installed (unmapped build, or see the log)" });
		}
		else if (remixStats.cameraFrames == 0)
		{
			rows.push_back({ "RTX Remix", CheckState::Problem, "runtime loaded and hooked, no 3D scene drawn yet" });
		}
		else
		{
			rows.push_back({ "RTX Remix", CheckState::Working, Format(
				"runtime loaded, camera handed over %llu times (%llu other views), frame composited before"
				" the HUD %llu times, %d of 8 engine patches applied, effect alpha hooked %d, heartbeat sensor"
				" clipped %d; ALT+X opens Remix",
				remixStats.cameraFrames, remixStats.skippedViews, remixStats.injectionFrames,
				remixStats.suppressedPasses, static_cast<int>(remixStats.isEffectAlphaHooked),
				static_cast<int>(remixStats.isMotionTrackerHooked)) });
		}

		switch (GetApiRuntime())
		{
		case ApiRuntime::Plus:
			rows.push_back({ "Remix API", CheckState::Working, Format("Remix Plus runtime, API %d.%d.%d",
				REMIXAPI_VERSION_MAJOR, REMIXAPI_VERSION_MINOR, REMIXAPI_VERSION_PATCH) });
			break;
		case ApiRuntime::Stock:
			rows.push_back({ "Remix API", CheckState::Working,
				"stock NVIDIA runtime, Remix Plus features (physical sky, weather, per-draw material channel) are off" });
			break;
		case ApiRuntime::None:
			break;
		}

		const LightStats lightStats = GetLightStats();

		if (GetLookSettings().isPhysicalSky)
		{
			rows.push_back({ "Physical sky", lightStats.isAtmosphereSun ? CheckState::Working : CheckState::Problem,
				lightStats.isAtmosphereSun
					? Format("sun sent to the atmosphere at elevation %.1f, rotation %.1f, intensity %.2f (below 0 is night)",
						lightStats.atmosphereElevationDeg, lightStats.atmosphereRotationDeg, lightStats.atmosphereIntensity)
					: "on, but no map sun has been sent yet (the atmosphere keeps its own sun)" });
		}

		if (!lightStats.isApiReady)
		{
			rows.push_back({ "Remix lights", CheckState::Problem,
				"the Remix API is not ready (see the console), Remix uses its fallback light" });
		}
		else if (!lightStats.hasSun)
		{
			rows.push_back({ "Remix lights", CheckState::Working, Format(
				"API ready, no sun on this map or stage, %d map lights, %d fixture lights (%d nearest drawn)",
				lightStats.mapLights, lightStats.fixtureLights, lightStats.drawnFixtureLights) });
		}
		else
		{
			rows.push_back({ "Remix lights", CheckState::Working, Format(
				"sun radiance %.2f %.2f %.2f, %d map lights, %d fixture lights (%d nearest drawn), %d dynamic lights now (%llu"
				" updates), submitted %llu frames",
				lightStats.sunRadiance[0], lightStats.sunRadiance[1], lightStats.sunRadiance[2],
				lightStats.mapLights, lightStats.fixtureLights, lightStats.drawnFixtureLights, lightStats.dynamicLights,
				lightStats.dynamicLightUpdates,
				lightStats.submittedFrames) });
		}

		rows.push_back({ "Remix light churn", CheckState::Working, Format(
			"%llu alive (%llu made, %llu freed this session), fixture lights rebuilt %llu times",
			lightStats.lightsCreated - lightStats.lightsDestroyed, lightStats.lightsCreated, lightStats.lightsDestroyed,
			lightStats.fixtureRebuilds) });

		const FogStats fogStats = GetFogStats();

		if (!fogStats.hasMapFog || !fogStats.isEnabled)
		{
			rows.push_back({ "Remix fog", CheckState::Working, Format(
				"no map fog in use (map without fog, r_fog 0 or Map fog off), Remix keeps the light haze from"
				" rtx.conf, %d updates", fogStats.submissions) });
		}
		else
		{
			rows.push_back({ "Remix fog", CheckState::Working, Format(
				"map fog from %.0f units, halfway %.0f, max opacity %.2f, colour %.2f %.2f %.2f, sun fog %d;"
				" Remix haze up to %.0f%% over %.1f m steps, albedo %.2f %.2f %.2f, anisotropy %.2f, %d updates",
				fogStats.start, fogStats.halfway, fogStats.maxOpacity, fogStats.colour[0], fogStats.colour[1],
				fogStats.colour[2], static_cast<int>(fogStats.hasSunFog), fogStats.farOpacity * 100.0f,
				fogStats.distanceMeters, fogStats.albedo[0], fogStats.albedo[1], fogStats.albedo[2],
				fogStats.anisotropy, fogStats.submissions) });
		}

		const OutdoorStats outdoorStats = GetOutdoorStats();

		if (!outdoorStats.hasMap || !outdoorStats.isEnabled)
		{
			rows.push_back({ "Remix rain mask", CheckState::Working, Format(
				"off (no readable outdoor map on this map, or the toggle is off), rain and snow draw everywhere;"
				" %d outdoor cloud materials seen", outdoorStats.maskedMaterials) });
		}
		else
		{
			double culledPercent = 0.0;

			if (outdoorStats.cloudsTested > 0)
			{
				culledPercent = 100.0 * static_cast<double>(outdoorStats.cloudsCulled)
					/ static_cast<double>(outdoorStats.cloudsTested);
			}

			rows.push_back({ "Remix rain mask", CheckState::Working, Format(
				"outdoor map %dx%d (format %u), %d outdoor cloud materials, %llu cloud draws tested, %llu skipped"
				" under cover (%.0f%%), largest cloud scale %.0f",
				outdoorStats.width, outdoorStats.height, outdoorStats.format, outdoorStats.maskedMaterials,
				outdoorStats.cloudsTested, outdoorStats.cloudsCulled, culledPercent, outdoorStats.largestScale) });
		}

		const SkyStats skyStats = GetSkyStats();

		rows.push_back({ "Remix sky", CheckState::Working, Format(
			"sky brightness %.2f (map sky luminance %.3f, read from the sky cube %d, sun elevation %.2f, sky share"
			" of outdoor light %.0f%%), %d updates", skyStats.brightness, skyStats.skyLuminance,
			static_cast<int>(skyStats.didReadSky), skyStats.sunElevation, skyStats.hazeShare * 100.0f,
			skyStats.submissions) });

		const WeatherStats weatherStats = GetWeatherStats();

		rows.push_back({ "Remix weather", CheckState::Working, Format(
			"%llu clouds rebuilt as quads (%llu spark or unreadable clouds left to the engine), %llu flakes drawn,"
			" %llu dropped under cover, %llu faded out near the eye or far away", weatherStats.cloudsDrawn,
			weatherStats.cloudsPassedToEngine, weatherStats.particlesDrawn, weatherStats.particlesUnderCover,
			weatherStats.particlesFaded) });

		const TextureTagStats tagStats = GetTextureTagStats();

		if (tagStats.passes == 0)
		{
			rows.push_back({ "Remix tags", CheckState::Problem, "no texture tagging pass yet" });
		}
		else
		{
			rows.push_back({ "Remix tags", CheckState::Working, Format(
				"%d materials read, %d colour maps without a hash; tagged sky %d, world UI %d, beam %d, decal %d,"
				" particle %d, water %d, UI %d, ignore %d; %d self-lit surfaces glowing; %d restored from earlier"
				" sessions at start-up; %d stale saved tags withdrawn (zw3_remix_textures.conf)",
				tagStats.materials, tagStats.texturesWithoutHash, tagStats.tagged[0], tagStats.tagged[1],
				tagStats.tagged[2], tagStats.tagged[3], tagStats.tagged[4], tagStats.tagged[5], tagStats.tagged[6],
				tagStats.tagged[7], tagStats.selfLit, tagStats.restored, tagStats.withdrawn) });
		}

		const WorldStats worldStats = GetWorldStats();

		if (!worldStats.isHookInstalled)
		{
			rows.push_back({ "Remix world", CheckState::Problem,
				"the world draw hook is not installed (unmapped build, or see the log), the map stays on"
				" vertex capture" });
		}
		else if (worldStats.builds == 0)
		{
			rows.push_back({ "Remix world", CheckState::Problem, "hooked, no map geometry built yet" });
		}
		else
		{
			const char* brushModelState = "not hooked";

			if (worldStats.isBrushModelHookInstalled)
			{
				brushModelState = "hooked";
			}

			const char* skinnedModelState = "not hooked";

			if (worldStats.isSkinnedModelHookInstalled)
			{
				skinnedModelState = "hooked";
			}

			rows.push_back({ "Remix world", CheckState::Working, Format(
				"fixed-function map: %u vertices, %u indices, %u surfaces in the last scene; %llu lists drawn,"
				" %llu sky lists sent to Remix as sky, %llu left to the engine (other views); brush models %s,"
				" %llu lists; %llu terrain blend layers drawn with plain alpha; static models: %llu lists, %u"
				" surfaces built; entity models: %llu lists; skinned models %s, %llu lists, %llu cached surfaces"
				" skipped; %llu scrolling lists; %u camo textures built; %llu cut-out decal lists blended; %llu"
				" dynamic light lists skipped; %u material batches, %llu batch draws; %llu shader tint lists"
				" skipped; %u static model batches from %u baked props, %llu prop batch draws",
				worldStats.vertexCount, worldStats.indexCount, worldStats.lastViewSurfaces,
				worldStats.fixedFunctionLists, worldStats.skyLists, worldStats.passedThroughLists,
				brushModelState, worldStats.brushModelLists, worldStats.blendLayerLists,
				worldStats.staticModelLists, worldStats.staticModelSurfaces, worldStats.entityModelLists,
				skinnedModelState, worldStats.skinnedModelLists, worldStats.cachedSkinnedSurfaces,
				worldStats.scrollingLists, worldStats.camoTextures, worldStats.cutoutDecalLists,
				worldStats.dynamicLightLists, worldStats.materialBatches, worldStats.batchDraws,
				worldStats.shaderTintLists, worldStats.staticModelBatches, worldStats.bakedStaticModels,
				worldStats.staticBatchDraws) });
		}

		rows.push_back({ "Remix prop lists", CheckState::Working, Format(
			"filter hooked %d; last frame %u baked props kept to trigger their batches, %u left out of the"
			" engine's static model lists so big models fit; %u map and %u prop batches the engine culled were"
			" filled in last frame", static_cast<int>(worldStats.isPropListFilterHooked),
			worldStats.keptBakedProps, worldStats.hiddenBakedProps, worldStats.completedWorldBatches,
			worldStats.completedPropBatches) });

		const PbrStats pbrStats = GetPbrStats();

		rows.push_back({ "Remix PBR", CheckState::Working, Format(
			"%d materials in the PBR mod (rtx-remix\\mods\\zw3_pbr), %d to convert on this map, %d converted"
			" this session, %d failed, %d publishes, %d camo aliases, %d glass, %d water, %d glowing, %d skin,"
			" %d foliage, worker running %d", pbrStats.indexedMaterials, pbrStats.candidateMaterials,
			pbrStats.convertedMaterials, pbrStats.failedMaterials, pbrStats.publishes, pbrStats.aliases,
			pbrStats.glassMaterials, pbrStats.waterMaterials, pbrStats.emissiveMaterials, pbrStats.skinMaterials,
			pbrStats.foliageMaterials, static_cast<int>(pbrStats.isWorkerRunning)) });

		const CullingStats cullingStats = GetCullingStats();
		const std::string engineWarnings = DescribeEngineWarnings();
		CheckState cullingState = CheckState::Working;

		if (cullingStats.appliedPatches == 0)
		{
			cullingState = CheckState::Problem;
		}

		rows.push_back({ "Remix culling", cullingState, Format(
			"level %d, %d of 4 fixed patches, radius walk %d, static model LOD %d; engine warnings fired (4 entity"
			" lighting, 13 smodel lighting, 14 too many smodels, 17 surface list full, 51 worker queue): %s",
			static_cast<int>(cullingStats.level), cullingStats.appliedPatches,
			static_cast<int>(cullingStats.isRadiusHooked), static_cast<int>(cullingStats.isLodHooked),
			engineWarnings.c_str()) });

		return rows;
	}

	static void DrawStatusTab()
	{
		if (ImGui::Button("Dump frame"))
		{
			RequestSceneDump();
		}

		ImGui::SetItemTooltip("Writes every world and model draw group of the next 3D frame to"
							  " zw3_remix_frame_<map>_<time>_N.txt. Press it while something looks wrong, then once more"
							  " while it looks right.");

		ImGui::Separator();

		for (const CheckRow& row : CollectRemixChecks())
		{
			ImVec4 colour(0.6f, 0.6f, 0.6f, 1.0f);

			if (row.state == CheckState::Working)
			{
				colour = ImVec4(0.4f, 1.0f, 0.5f, 1.0f);
			}
			else if (row.state == CheckState::Problem)
			{
				colour = ImVec4(1.0f, 0.85f, 0.4f, 1.0f);
			}

			ImGui::TextColored(colour, "%s", row.name);
			ImGui::Indent();
			ImGui::TextWrapped("%s", row.detail.c_str());
			ImGui::Unindent();
		}
	}

	static void DrawLightingTab()
	{
		LookSettings look = GetLookSettings();
		bool isChanged = false;
		ImGui::SeparatorText("Sky");

		float skyScale = GetSkyScale();

		if (ImGui::SliderFloat("Sky brightness", &skyScale, 0.0f, 4.0f, "x%.2f"))
		{
			SetSkyScale(skyScale);
		}

		ImGui::SetItemTooltip("Scales the light and the visible sky the map's sky gives. 0 is a black sky with no sky"
							  " light, so only the sun and lamps light the map.");

		isChanged |= ImGui::Checkbox("Sky follows the world camera", &look.isSkyReprojected);
		ImGui::SetItemTooltip("For maps whose sky slides with the view like a picture: Remix redraws the sky through the world camera (rtx.skyReprojectToMainCameraSpace).");

		isChanged |= ImGui::Checkbox("Converted Black Ops map", &look.isConvertedMap);
		ImGui::SetItemTooltip("Converted Black Ops maps carry their sky as a box or a model that keeps out the sun, and Black Ops 2 maps keep packed light in the wall colours, which tints the walls dark red and purple. Checked, both are read for what they are. Applies when the map loads next.");

		ImGui::BeginDisabled(!IsRemixPlus());
		isChanged |= ImGui::Checkbox("Physical sky (Remix Plus)", &look.isPhysicalSky);
		ImGui::EndDisabled();
		ImGui::SetItemTooltip("Replaces the map's skybox with Remix Plus's simulated atmosphere and clouds, lit by the"
							  " map's sun from the same direction. Shaded outdoor areas get real skylight. It replaces the"
							  " skybox outright, so leave it off on night or painted-sky maps and use Save for this map."
							  " Sun brightness and tint still apply.");

		ImGui::BeginDisabled(!IsRemixPlus() || !look.isPhysicalSky);
		isChanged |= ImGui::Checkbox("Keep the map's sun and shadows", &look.isPhysicalSkyMapSun);
		ImGui::EndDisabled();
		ImGui::SetItemTooltip("With the physical sky, the map is still lit by its own sun (its direction, colour and"
							  " sharp shadows) instead of Remix Plus's sun, which weather clouds can cover. The sky and"
							  " clouds still follow it. Move it with Override sun direction below; turning that off puts"
							  " it back where the map has it.");

		ImGui::SeparatorText("Sun");

		SunSettings sunSettings = GetSunSettings();
		bool isSunChanged = false;

		if (ImGui::SliderFloat("Sun brightness", &sunSettings.brightness, 0.0f, 8.0f, "x%.2f"))
		{
			isSunChanged = true;
		}

		ImGui::SetItemTooltip("Scales the map's sun. The sky dims with it.");

		if (ImGui::Checkbox("Cap sun brightness", &sunSettings.isCapped))
		{
			isSunChanged = true;
		}

		ImGui::SetItemTooltip("Limits only the maps whose sun is brighter than the cap, keeping its colour.");

		if (sunSettings.isCapped)
		{
			if (ImGui::SliderFloat("Sun cap", &sunSettings.maxRadiance, 0.0f, 40.0f, "%.2f"))
			{
				isSunChanged = true;
			}

			ImGui::SetItemTooltip("Highest sun radiance allowed on any channel. The Remix lights row on the Status tab"
								  " list shows the current sun.");
		}

		if (ImGui::ColorEdit3("Sun tint", sunSettings.tint, ImGuiColorEditFlags_NoInputs))
		{
			isSunChanged = true;
		}

		ImGui::SetItemTooltip("Multiplies the map's sun colour. White leaves it as the map made it.");

		const bool wasDirectionOverridden = sunSettings.isDirectionOverridden;

		if (ImGui::Checkbox("Override sun direction", &sunSettings.isDirectionOverridden))
		{
			isSunChanged = true;

			const LightStats sunStats = GetLightStats();

			if (!wasDirectionOverridden && sunStats.hasSun)
			{
				const float radToDeg = 180.0f / 3.14159265f;
				sunSettings.pitchDeg = std::asin(std::clamp(-sunStats.sunDirection[2], -1.0f, 1.0f)) * radToDeg;
				sunSettings.yawDeg = std::atan2(-sunStats.sunDirection[1], -sunStats.sunDirection[0]) * radToDeg;
			}
		}

		ImGui::SetItemTooltip("Moves the sun. Shadows will no longer line up with the map's baked lighting.");

		if (sunSettings.isDirectionOverridden)
		{
			if (ImGui::SliderFloat("Sun yaw", &sunSettings.yawDeg, -180.0f, 180.0f, "%.0f deg"))
			{
				isSunChanged = true;
			}

			if (ImGui::SliderFloat("Sun height", &sunSettings.pitchDeg, -10.0f, 90.0f, "%.0f deg"))
			{
				isSunChanged = true;
			}
		}

		if (ImGui::Button("Reset sun"))
		{
			sunSettings = SunSettings{};
			isSunChanged = true;
		}

		if (isSunChanged)
		{
			SetSunSettings(sunSettings);
		}

		ImGui::SeparatorText("Lights");

		float lightBrightness = GetLightBrightness();

		if (ImGui::SliderFloat("Light brightness", &lightBrightness, 0.0f, 8.0f, "x%.2f"))
		{
			SetLightBrightness(lightBrightness);
		}

		ImGui::SetItemTooltip("Scales the lights the map places and the lights effects cast: fire, glowsticks,"
							  " muzzle flashes and explosions. Converted Black Ops and World at War maps have no map"
							  " lights, so there it only changes effect lights; use Lit fixtures and Glow brightness.");

		float glowBrightness = GetGlowBrightness();

		if (ImGui::SliderFloat("Glow brightness", &glowBrightness, 0.0f, 8.0f, "x%.2f"))
		{
			SetGlowBrightness(glowBrightness);
		}

		ImGui::SetItemTooltip("Scales every glowing surface live: lamps, screens, signs, reticles and fire.");

		isChanged |= ImGui::Checkbox("Lit fixtures", &look.isFixtureLights);
		ImGui::SetItemTooltip("Lamps, fluorescent tubes, signs and screens glow from their bright parts and each cluster"
							  " gets a small real light, so rooms are lit by their fixtures.");

		if (look.isFixtureLights)
		{
			isChanged |= ImGui::SliderFloat("Fixture brightness", &look.fixtureBrightness, 0.0f, 4.0f, "x%.2f");

			isChanged |= ImGui::SliderFloat("Fixture light offset", &look.fixtureOffset, 0.0f, 32.0f, "%.0f units");
			ImGui::SetItemTooltip("Moves each fixture's light out from the lamp into the room. The wall right behind a"
								  " lamp gets far less light (it falls with the square of the distance), so it stops"
								  " bleaching white, while the rest of the room is lit about the same.");

			isChanged |= ImGui::SliderFloat("Fixture light size", &look.fixtureSize, 1.0f, 24.0f, "%.0f units");
			ImGui::SetItemTooltip("A bigger light spreads the same amount of light over a larger glow: softer hot spots and"
								  " shadows near the lamp, the same brightness across the room.");
		}
		isChanged |= ImGui::Checkbox("Laser light", &look.isLaserLights);
		ImGui::SetItemTooltip("The glow along a laser beam becomes a real red light that lights walls and players."
							  " The game draws it as a screen effect Remix cannot see.");

		ImGui::SeparatorText("Time and night");

		isChanged |= ImGui::Checkbox("Time of day", &look.isTimeOfDay);
		ImGui::SetItemTooltip("Moves the sun through the day from the map's own sun direction. Low sun is warm and"
							  " casts long shadows; the sky dims with it. Overrides the sun direction on the Scene tab.");

		if (look.isTimeOfDay)
		{
			isChanged |= ImGui::SliderFloat("Hour", &look.timeOfDayHours, 5.0f, 19.0f, "%.1f h");
			ImGui::SetItemTooltip("6 is sunrise, 12 is noon, 18 is sunset. 17 to 18 is golden hour.");
		}
		isChanged |= ImGui::Checkbox("Night mode", &look.isNight);
		ImGui::SetItemTooltip("No sun and a near black sky. Only the map's lamps, muzzle flashes, tracers and explosions"
							  " light the scene. Lower Brightest adapt under Exposure for a darker night.");

		if (look.isNight)
		{
			isChanged |= ImGui::SliderFloat("Night sky", &look.nightSky, 0.0f, 0.3f, "%.3f");
			ImGui::SetItemTooltip("Moonlight: how much light the sky still gives.");
		}

		if (isChanged)
		{
			SetLookSettings(look);
		}
	}

	// The scene brightness range auto exposure adapts across (rtx.autoExposure.evMinValue / evMaxValue). Both runtimes
	// clamp to it; equal values hold one fixed exposure.
	static bool DrawAdaptRange(LookSettings& look)
	{
		bool isChanged = false;

		isChanged |= ImGui::SliderFloat("Darkest adapt (EV)", &look.exposureMinEv, -8.0f, 0.0f, "%.1f");
		ImGui::SetItemTooltip("The darkest scene auto exposure adapts to. Lower lets it brighten dark rooms and nights"
							  " further; higher keeps them dark.");

		isChanged |= ImGui::SliderFloat("Brightest adapt (EV)", &look.exposureMaxEv, 0.0f, 10.0f, "%.1f");
		ImGui::SetItemTooltip("The brightest scene auto exposure adapts to. Higher lets it darken the picture for a"
							  " bright sky; lower stops the sky in view from turning everything else dark.");

		isChanged |= ImGui::Checkbox("Area exposure", &look.isAreaExposure);
		ImGui::SetItemTooltip("Exposure follows how lit the spot you stand on is, from the map's own baked light grid,"
							  " instead of whatever is on screen, so looking at the floor or the sky no longer swings it."
							  " The middle of the range above is the map's typical area; darker rooms and sunlit yards"
							  " move from there. Works on every map without zones.");

		if (look.isAreaExposure)
		{
			isChanged |= ImGui::SliderFloat("Area strength", &look.areaExposureStrength, 0.0f, 1.0f, "%.2f");
			ImGui::SetItemTooltip("How much of the difference between dark and bright areas is evened out. 0 treats every"
								  " area the same, 1 makes every area equally bright.");

			isChanged |= ImGui::SliderFloat("Sunlit areas (EV)", &look.areaExposureSunlitEv, 0.0f, 3.0f, "%.2f");
			ImGui::SetItemTooltip("Extra exposure step where the map's sun reaches you. The light grid leaves the sun"
								  " out, so this stands in for it; lower if sunny spots look dark.");

			isChanged |= ImGui::SliderFloat("Look-around range (EV)", &look.areaExposureWindowEv, 0.05f, 3.0f, "%.2f");
			ImGui::SetItemTooltip("How far the screen based auto exposure may still move either way around the area's"
								  " value. Small keeps the exposure steady when you look around.");

			const AreaExposureState area = GetAreaExposureState();

			if (!area.hasGrid)
			{
				ImGui::TextDisabled("This map has no light grid; the range above applies as it is.");
			}
			else if (area.isActive)
			{
				ImGui::TextDisabled("Here: %.1f EV against the map's typical area, %.0f%% sunlit, adapting %.2f to %.2f EV",
					area.areaLog - area.mapMedianLog, area.sunlitShare * 100.0f, area.minEv, area.maxEv);
			}
		}

		return isChanged;
	}

	// Remix Plus replaced Remix's tonemapper: no local tonemapper, an operator list instead, and an auto exposure that
	// aims for a target brightness. Values follow rtx_fork_tonemap.h and rtx_auto_exposure.h in the fork.
	static bool DrawPlusTonemapping(LookSettings& look)
	{
		bool isChanged = false;

		if (look.isAutoExposure)
		{
			isChanged |= ImGui::SliderFloat("Target brightness", &look.plusExposureTarget, 0.05f, 0.5f, "%.2f");
			ImGui::SetItemTooltip("The average brightness auto exposure aims for. 0.18 is mid grey; higher brightens"
								  " the image, lower darkens it.");

			isChanged |= DrawAdaptRange(look);

			isChanged |= ImGui::SliderFloat("Adapt speed", &look.exposureSpeed, 0.1f, 10.0f, "%.1f");
			ImGui::SetItemTooltip("How quickly exposure follows the scene, like eyes adjusting after going outside.");
		}

		ImGui::SeparatorText("Tonemapping");

		static const char* operators[] = { "None", "ACES (Hill)", "ACES (Narkowicz)", "Hable filmic", "AgX",
			"Lottes", "Psycho 17 (Remix Plus default)", "Gran Turismo 7", "Neutwo" };
		isChanged |= ImGui::Combo("Tonemapper", &look.plusOperator, operators, IM_ARRAYSIZE(operators));
		ImGui::SetItemTooltip("The curve that turns the path traced light into screen colours. ACES is the film look"
							  " most games use; Psycho 17 is Remix Plus's default, a perceptual curve that bleaches"
							  " very bright colours towards white like the eye does.");

		isChanged |= ImGui::SliderFloat("Exposure (EV)", &look.exposureBiasEv, -5.0f, 5.0f, "%.2f");
		ImGui::SetItemTooltip("Brightens or darkens the whole image in camera stops.");

		if (look.plusOperator == 6)
		{
			isChanged |= ImGui::SliderFloat("Shadows", &look.plusShadows, 0.0f, 3.0f, "%.2f");
			ImGui::SetItemTooltip("Above 1 lifts the shadows.");

			isChanged |= ImGui::SliderFloat("Highlights", &look.plusHighlights, 0.0f, 3.0f, "%.2f");
			ImGui::SetItemTooltip("Above 1 compresses bright areas harder, so lamps and skies keep detail.");
		}

		isChanged |= ImGui::Checkbox("Colour grading", &look.isColourGrading);
		ImGui::SetItemTooltip("Turns on the contrast, saturation and tint below.");

		if (look.isColourGrading)
		{
			isChanged |= ImGui::SliderFloat("Contrast", &look.contrast, 0.0f, 3.0f, "%.2f");

			isChanged |= ImGui::SliderFloat("Saturation", &look.saturation, 0.0f, 5.0f, "%.2f");
			ImGui::SetItemTooltip("0 is black and white, 1 is the original colour, above 1 is oversaturated.");

			isChanged |= ImGui::ColorEdit3("Colour tint", look.colourBalance, ImGuiColorEditFlags_NoInputs);
			ImGui::SetItemTooltip("Tints the final image, white leaves it neutral. Warm for golden hour, cool for night.");
		}

		return isChanged;
	}

	// A known good starting point: exposure held fixed like stock Remix with an EV range of 0 to 0, no extra EV, the
	// ACES film curve, no grading and a white sun. Nothing is saved until Save.
	static void ApplyNeutralLook(LookSettings& look)
	{
		look.isAutoExposure = true;
		look.exposureMinEv = 0.0f;
		look.exposureMaxEv = 0.0f;
		look.exposureSpeed = 1.0f;
		look.exposureBiasEv = 0.0f;
		look.outdoorEv = 0.0f;
		look.shadowLift = 0.0f;

		look.plusExposureTarget = 0.18f;
		look.plusOperator = 1;
		look.plusShadows = 1.0f;
		look.plusHighlights = 1.0f;
		look.tonemapper = 0;
		look.isGlobalAces = true;

		look.isColourGrading = false;
		look.contrast = 1.0f;
		look.saturation = 1.0f;
		look.colourBalance[0] = look.colourBalance[1] = look.colourBalance[2] = 1.0f;

		SunSettings sun = GetSunSettings();
		sun.tint[0] = sun.tint[1] = sun.tint[2] = 1.0f;
		SetSunSettings(sun);
	}

	static void DrawExposureTab()
	{
		LookSettings look = GetLookSettings();
		bool isChanged = false;
		ImGui::SeparatorText("Exposure");

		if (ImGui::Button("Neutral look"))
		{
			ApplyNeutralLook(look);
			isChanged = true;
		}

		ImGui::SetItemTooltip("Starts the look over from a known good point: exposure held fixed (EV range 0 to 0, like"
							  " stock Remix), no extra or outdoor EV, the ACES film curve, no colour grading and a white"
							  " sun. Tune from there, then Save.");

		isChanged |= ImGui::Checkbox("Auto exposure", &look.isAutoExposure);
		ImGui::SetItemTooltip("Remix adapts the exposure like an eye or camera, so the whole image brightens or darkens"
							  " with what is in view. Off (the default) holds a fixed exposure: set it with Exposure (EV)"
							  " and use Save for this map.");

		if (IsRemixPlus())
		{
			isChanged |= DrawPlusTonemapping(look);
		}
		else
		{
			if (look.isAutoExposure)
			{
				isChanged |= DrawAdaptRange(look);

				isChanged |= ImGui::SliderFloat("Adapt speed", &look.exposureSpeed, 0.1f, 10.0f, "%.1f");
				ImGui::SetItemTooltip("How quickly exposure follows the scene, like eyes adjusting after going outside.");
			}

			ImGui::SeparatorText("Tonemapping");

			static const char* tonemappers[] = { "Global (default, colour grading)", "Local" };
			isChanged |= ImGui::Combo("Tonemapper", &look.tonemapper, tonemappers, 2);
			ImGui::SetItemTooltip("Local balances bright and dark areas separately, like an HDR photo. Global is a single"
								  " curve for the whole image and is the one that does contrast, saturation and tint.");

			if (look.tonemapper == 1)
			{
				isChanged |= ImGui::SliderFloat("Exposure", &look.localExposure, 0.0f, 3.0f, "%.2f");
				ImGui::SetItemTooltip("Overall brightness on top of auto exposure.");

				isChanged |= ImGui::SliderFloat("Shadows", &look.localShadows, 0.0f, 6.0f, "%.2f");
				ImGui::SetItemTooltip("Higher lifts the shadows. Lower keeps them deep, closer to a real camera.");

				isChanged |= ImGui::SliderFloat("Highlights", &look.localHighlights, 0.0f, 8.0f, "%.2f");
				ImGui::SetItemTooltip("Higher pulls bright areas down so skies and lamps keep detail.");

				isChanged |= ImGui::Checkbox("Boost local contrast", &look.isLocalContrastBoosted);
				ImGui::SetItemTooltip("Sharper, punchier detail in surfaces.");

				isChanged |= ImGui::Checkbox("Film curve (ACES)", &look.isLocalAces);
				ImGui::SetItemTooltip("Finishes with the ACES film curve used in film and many games.");
			}
			else
			{
				isChanged |= ImGui::SliderFloat("Exposure (EV)", &look.exposureBiasEv, -5.0f, 5.0f, "%.2f");
				ImGui::SetItemTooltip("Brightens or darkens the whole image in camera stops.");

				isChanged |= ImGui::Checkbox("Steady tone curve", &look.isSteadyToneCurve);
				ImGui::SetItemTooltip("On keeps one fixed curve, so the image only changes when the lighting does. Off lets"
									  " Remix rebuild the curve every frame from what is on screen, which can pump and flicker"
									  " as you look around.");

				isChanged |= ImGui::Checkbox("Film curve (ACES)", &look.isGlobalAces);
				ImGui::SetItemTooltip("Finishes with the ACES film curve used in film and many games.");

				isChanged |= ImGui::Checkbox("Colour grading", &look.isColourGrading);
				ImGui::SetItemTooltip("Turns on the contrast, saturation and tint below.");

				if (look.isColourGrading)
				{
					isChanged |= ImGui::SliderFloat("Contrast", &look.contrast, 0.0f, 3.0f, "%.2f");

					isChanged |= ImGui::SliderFloat("Saturation", &look.saturation, 0.0f, 5.0f, "%.2f");
					ImGui::SetItemTooltip("0 is black and white, 1 is the original colour, above 1 is oversaturated.");

					isChanged |= ImGui::ColorEdit3("Colour tint", look.colourBalance, ImGuiColorEditFlags_NoInputs);
					ImGui::SetItemTooltip("Tints the final image, white leaves it neutral. Warm for golden hour, cool"
										  " for night.");
				}
			}
		}

		isChanged |= ImGui::SliderFloat("Outdoor exposure (EV)", &look.outdoorEv, -3.0f, 5.0f, "%+.2f");
		ImGui::SetItemTooltip("Added to the exposure while you stand outdoors, easing in over about a second as you walk"
							  " out. It follows where you are, not where you look, so a dark night yard can be brightened"
							  " without blowing out lit rooms. Uses the map's outdoor mask; Save for this map keeps it.");

		{
			const OutdoorExposureState outdoor = GetOutdoorExposureState();

			if (!outdoor.hasOutdoorMask)
			{
				ImGui::TextDisabled("This map has no outdoor mask, so outdoor exposure cannot tell inside from out.");
			}
			else
			{
				ImGui::TextDisabled("You are %s (outdoor share %.0f%%)", outdoor.isOutdoors ? "outdoors" : "indoors",
					outdoor.blend * 100.0f);
			}
		}

		isChanged |= ImGui::SliderFloat("Shadow lift", &look.shadowLift, 0.0f, 0.5f, "%.2f");
		ImGui::SetItemTooltip("Brightens the dark parts of the picture and leaves the bright parts almost alone, for"
							  " maps that are too dark in places. Keep it low (0.05 to 0.15), high values look washed"
							  " out. More light bounces (Quality tab) is the realistic way to fill dark rooms.");

		ImGui::SeparatorText("Camera effects");

		isChanged |= ImGui::Checkbox("Bloom", &look.isBloom);

		if (look.isBloom)
		{
			isChanged |= ImGui::SliderFloat("Bloom strength", &look.bloomIntensity, 0.0f, 4.0f, "%.2f");

			isChanged |= ImGui::SliderFloat("Bloom threshold", &look.bloomThreshold, 0.0f, 4.0f, "%.2f");
			ImGui::SetItemTooltip("Only light brighter than this glows.");
		}

		isChanged |= ImGui::Checkbox("Vignette", &look.isVignette);

		if (look.isVignette)
		{
			isChanged |= ImGui::SliderFloat("Vignette darkness", &look.vignetteIntensity, 0.0f, 1.0f, "%.2f");
			isChanged |= ImGui::SliderFloat("Vignette size", &look.vignetteRadius, 0.0f, 2.0f, "%.2f");
			isChanged |= ImGui::SliderFloat("Vignette softness", &look.vignetteSoftness, 0.0f, 1.0f, "%.2f");
		}

		isChanged |= ImGui::Checkbox("Chromatic aberration", &look.isChromaticAberration);

		if (look.isChromaticAberration)
		{
			isChanged |= ImGui::SliderFloat("Aberration amount", &look.chromaticAmount, 0.0f, 0.1f, "%.3f");
		}

		isChanged |= ImGui::Checkbox("Motion blur", &look.isMotionBlur);

		if (isChanged)
		{
			SetLookSettings(look);
		}
	}

	static void DrawAtmosphereTab()
	{
		LookSettings look = GetLookSettings();
		bool isChanged = false;
		ImGui::SeparatorText("Fog and haze");

		const FogStats fogStats = GetFogStats();
		bool isMapFogEnabled = fogStats.isEnabled;

		if (ImGui::Checkbox("Map fog", &isMapFogEnabled))
		{
			SetMapFogEnabled(isMapFogEnabled);
		}

		ImGui::SetItemTooltip("Drives Remix's volumetric haze from the fog each map sets. Off keeps the light haze"
							  " from rtx.conf.");

		float fogStrength = fogStats.strength;

		if (ImGui::SliderFloat("Fog strength", &fogStrength, 0.0f, 6.0f, "x%.2f"))
		{
			SetMapFogStrength(fogStrength);
		}

		ImGui::SetItemTooltip("Scales the map fog's density and how opaque the far distance gets.");

		isChanged |= ImGui::Checkbox("Volumetric haze", &look.isHaze);
		ImGui::SetItemTooltip("Light shafts and haze in the air.");
		isChanged |= ImGui::Checkbox("God rays", &look.isGodRays);
		ImGui::SetItemTooltip("Thicker air that scatters sunlight forward, so light shafts show through windows, trees"
							  " and gaps. Turns volumetric haze on.");

		if (look.isGodRays)
		{
			isChanged |= ImGui::SliderFloat("God ray strength", &look.godRayStrength, 1.0f, 6.0f, "x%.1f");
			ImGui::SetItemTooltip("How dense the air is and how brightly the sun lights it.");
		}

		ImGui::SeparatorText("Weather");

		{
			static std::vector<const char*> weatherLabels;

			if (weatherLabels.empty())
			{
				weatherLabels.push_back("Auto (rain where the map rains)");
				weatherLabels.push_back("Off");

				for (const PlusWeatherPreset& preset : plusWeatherPresets)
				{
					weatherLabels.push_back(preset.label);
				}
			}

			ImGui::BeginDisabled(!IsRemixPlus());
			isChanged |= ImGui::Combo("Weather (Remix Plus)", &look.plusWeather, weatherLabels.data(),
				static_cast<int>(weatherLabels.size()));
			ImGui::EndDisabled();
			ImGui::SetItemTooltip("Remix Plus weather: clouds, haze and fog (these need Physical sky). Rain presets rain"
								  " with zw3's streaks and wet the world; snow, blizzard and sandstorm are Remix Plus"
								  " particles. Auto picks Rainstorm where the map rains.");

			ImGui::BeginDisabled(!IsRemixPlus());
			isChanged |= ImGui::Checkbox("Remix Plus rain particles (experimental)", &look.isPlusRainParticles);
			ImGui::EndDisabled();
			ImGui::SetItemTooltip("Uses Remix Plus's GPU rain and snow particles instead of zw3's streaks. Its drops are"
								  " sized for centimetre worlds, so in IW4's inch units they can be too thin to see.");
		}

		bool isWeatherEnabled = IsWeatherEnabled();

		if (ImGui::Checkbox("Weather (rain, snow, dust)", &isWeatherEnabled))
		{
			SetWeatherEnabled(isWeatherEnabled);
		}

		ImGui::SetItemTooltip("Draws the map's rain, snow and dust particle clouds. Off removes them entirely.");

		bool isRainMaskEnabled = GetOutdoorStats().isEnabled;

		if (ImGui::Checkbox("Rain and snow only outdoors", &isRainMaskEnabled))
		{
			SetRainMaskEnabled(isRainMaskEnabled);
		}

		ImGui::SetItemTooltip("Skips rain and snow clouds that the map's outdoor height map puts under a roof,"
							  " which the game does in a pixel shader Remix never runs.");

		isChanged |= ImGui::Checkbox("Rain on any map", &look.isRainEverywhere);
		ImGui::SetItemTooltip("Path traced rain streaks around you on every map, kept outdoors by the map's rain mask."
							  " On Remix Plus they also replace the map's own rain.");

		if (look.isRainEverywhere)
		{
			isChanged |= ImGui::SliderFloat("Rain amount", &look.rainAmount, 0.0f, 16.0f, "%.1f");
			ImGui::SetItemTooltip("1 is a steady shower, 10 is a downpour, 16 is the most (about sixteen thousand"
								  " drops around you). The Rainstorm weather rains at 10 and Thunderstorm at 14.");
		}

		isChanged |= ImGui::Checkbox("Rain drops on screen", &look.isScreenDrops);
		ImGui::SetItemTooltip("Water drops gather on the lens while you are out in the rain, run down and dry off"
							  " indoors. Follows the map's rain and Rain on any map.");
		static const char* wetModes[] = { "Off", "When it rains", "Always" };
		isChanged |= ImGui::Combo("Wet world", &look.wetMode, wetModes, 3);
		ImGui::SetItemTooltip("Wet surfaces are darker and glossier. When it rains follows the map's own rain and Rain"
							  " on any map.");

		if (look.wetMode != 0)
		{
			isChanged |= ImGui::Checkbox("Puddles", &look.isPuddles);
			ImGui::SetItemTooltip("Water collects in the dips of floors and ground (from the exported height maps) as"
								  " mirror smooth puddles. Remix reloads the materials when this changes.");
		}

		if (isChanged)
		{
			SetLookSettings(look);
		}
	}

	static void DrawEffectsTab()
	{
		LookSettings look = GetLookSettings();
		bool isChanged = false;
		ImGui::SeparatorText("Effects Remix draws");

		static const char* effectNames[effectKindCount] = {
			"Effects (smoke, sprites, trails)",
			"Decals (bullet holes, blood, scorch)",
			"Breakable glass",
			"Particle clouds (dust motes)",
			"Spark fountains",
			"Bullet tracers",
		};

		for (int i = 0; i < effectKindCount; ++i)
		{
			const auto kind = static_cast<EffectKind>(i);
			bool isDrawn = IsEffectDrawn(kind);

			if (ImGui::Checkbox(effectNames[i], &isDrawn))
			{
				TrySetEffectDrawn(kind, isDrawn);
			}
		}

		ImGui::SetItemTooltip("Untick to stop the engine drawing that kind of effect, to see which one Remix"
							  " shows as white shards. Tag their textures in ALT+X instead for the real fix.");

		ImGui::SeparatorText("Glow");

		bool areLampFlaresHidden = AreLampFlaresHidden();

		if (ImGui::Checkbox("Hide floating lamp flares", &areLampFlaresHidden))
		{
			SetLampFlaresHidden(areLampFlaresHidden);
		}

		ImGui::SetItemTooltip("Leaves out the glow sprites the game pushes toward your eye (lamp flares), which Remix draws"
							  " floating beside the lamp. The zombie eye glow uses the same kind of sprite: untick to see"
							  " whether it brings the eyes back.");

		isChanged |= ImGui::Checkbox("Steady smoke and fog", &look.isSteadyTransparency);
		ImGui::SetItemTooltip("On blends smoke, fog sheets and other faint see-through effects normally. Off lets Remix"
							  " dither them per pixel (rtx.enableStochasticAlphaBlend), which can flicker, most of all"
							  " with DLSS on Ultra Performance.");

		isChanged |= ImGui::SliderFloat("Effect glow", &look.effectGlow, 0.0f, 5.0f, "%.2f");
		ImGui::SetItemTooltip("How brightly additive and screen-blended effects glow: mist, smoke glows, muzzle flashes, lasers. Remix's default is 0.20 (rtx.emissiveBlendOverrideEmissiveIntensity).");

		isChanged |= ImGui::SliderFloat("Zombie eye brightness", &look.eyeGlowBrightness, 0.0f, 8.0f, "x%.2f");
		ImGui::SetItemTooltip("How bright the zombies' glowing eyes are. Above 1 the glow is drawn several times over, so"
							  " it also lights more strongly through Effect glow.");

		isChanged |= ImGui::SliderFloat("Zombie eye size", &look.eyeGlowSize, 0.25f, 4.0f, "x%.2f");
		ImGui::SetItemTooltip("How big the zombies' eye glow is around each eye.");

		float trackerBrightness = GetTrackerBrightness();

		if (ImGui::SliderFloat("Heartbeat sensor brightness", &trackerBrightness, 0.0f, 255.0f / 186.0f, "x%.2f"))
		{
			SetTrackerBrightness(trackerBrightness);
		}

		ImGui::SetItemTooltip("How bright the heartbeat sensor screen draws, and so how much it glows.");

		ImGui::SeparatorText("Effect lights");

		bool isEffectCullingDisabled = IsEffectCullingDisabled();

		if (ImGui::Checkbox("Effects outside the view", &isEffectCullingDisabled))
		{
			SetEffectCullingDisabled(isEffectCullingDisabled);
		}

		ImGui::SetItemTooltip("Keeps fire, explosions and muzzle flashes behind you alive, so their light and"
							  " reflections reach Remix. Costs more effect draws.");

		bool isAllEffectLights = IsAllEffectLights();

		if (ImGui::Checkbox("Lights from all effects", &isAllEffectLights))
		{
			SetAllEffectLights(isAllEffectLights);
		}

		ImGui::SetItemTooltip("Sends every effect light the game adds (up to its 32), not just the four nearest"
							  " ones inside the view that the engine would light with.");

		if (isChanged)
		{
			SetLookSettings(look);
		}
	}

	static void DrawMaterialsTab()
	{
		LookSettings look = GetLookSettings();
		bool isChanged = false;
		ImGui::SeparatorText("Surfaces");

		isChanged |= ImGui::SliderFloat("Surface brightness", &look.albedoScale, 0.0f, 2.0f, "x%.2f");
		ImGui::SetItemTooltip("Scales every surface's colour. Real world surfaces are darker than most game textures.");

		isChanged |= ImGui::SliderFloat("Roughness", &look.roughnessScale, 0.0f, 2.0f, "x%.2f");
		ImGui::SetItemTooltip("Lower makes surfaces glossier and more reflective, higher makes them matte.");

		isChanged |= ImGui::SliderFloat("Roughness offset", &look.roughnessBias, -0.5f, 0.5f, "%.2f");
		ImGui::SetItemTooltip("Adds or removes roughness evenly on every surface.");

		isChanged |= ImGui::SliderFloat("Metallic", &look.metallicScale, 0.0f, 2.0f, "x%.2f");

		isChanged |= ImGui::SliderFloat("Surface detail (normal maps)", &look.normalIntensity, 0.0f, 4.0f, "x%.2f");
		ImGui::SetItemTooltip("Depth of bumps, grooves and grain on surfaces.");

		isChanged |= ImGui::Checkbox("Clay render (white materials)", &look.isWhiteMaterial);
		ImGui::SetItemTooltip("Draws everything plain white to show only the lighting.");

		isChanged |= ImGui::Checkbox("Parallax depth", &look.isParallax);
		ImGui::SetItemTooltip("Bricks, rubble, bark and ground get real depth from height maps made from the game's"
							  " normal maps. Costs some performance.");

		if (look.isParallax)
		{
			isChanged |= ImGui::SliderFloat("Parallax strength", &look.parallaxDepth, 0.1f, 4.0f, "x%.2f");
		}
		isChanged |= ImGui::Checkbox("Mirror mode", &look.isMirror);
		ImGui::SetItemTooltip("Every surface becomes near mirror smooth, like wet glass.");

		if (look.isMirror)
		{
			isChanged |= ImGui::SliderFloat("Mirror metal", &look.mirrorMetal, 0.0f, 1.0f, "%.2f");
			ImGui::SetItemTooltip("0 keeps surfaces glassy, 1 turns everything to chrome.");
		}

		ImGui::SeparatorText("Map colour");

		bool isMapColourGrade = IsMapColourGrade();

		if (ImGui::Checkbox("Map colour grade", &isMapColourGrade))
		{
			SetMapColourGrade(isMapColourGrade);
		}

		ImGui::SetItemTooltip("Runs the game's own film pass on Remix's frame: each map's vision set, night vision,"
							  " thermal and the pain look. Depth of field, glow and blur stay off.");

		float gradeStrength = GetMapColourGradeStrength();

		if (ImGui::SliderFloat("Map colour grade strength", &gradeStrength, 0.0f, 1.0f, "%.2f"))
		{
			SetMapColourGradeStrength(gradeStrength);
		}

		ImGui::SetItemTooltip("How much of the map's grade lands on Remix's frame. Remix already lights the map with"
							  " its own warm or cold sun, so the full grade doubles the tint.");

		bool isSharedDecalTagged = IsSharedDecalTags();

		if (ImGui::Checkbox("Decal tags on shared wall textures", &isSharedDecalTagged))
		{
			SetSharedDecalTags(isSharedDecalTagged);
		}

		ImGui::SetItemTooltip("Tags a texture as a decal when a wall and a blended layer on top of it share it, so the"
							  " layer does not hide the wall behind it. Save, then restart the game to apply.");

		ImGui::SeparatorText("Neon");

		bool isNeonFoliage = IsNeonFoliage();
		float neonIntensity = GetNeonIntensity();
		bool isNeonChanged = ImGui::Checkbox("Neon foliage", &isNeonFoliage);
		ImGui::SetItemTooltip("Trees, bushes, grass and leaves glow in their own colours and light the area around"
							  " them. Applies within a second.");

		if (isNeonFoliage)
		{
			isNeonChanged |= ImGui::SliderFloat("Neon glow", &neonIntensity, 0.0f, 50.0f, "%.1f",
				ImGuiSliderFlags_Logarithmic);
			ImGui::SetItemTooltip("How bright the foliage glows. Glow brightness on the Scene tab scales it too.");
		}

		if (isNeonChanged)
		{
			SetNeonFoliage(isNeonFoliage, neonIntensity);
		}

		isChanged |= ImGui::Checkbox("Light cache off while neon is on", &look.isNeonCacheOff);
		ImGui::SetItemTooltip("Turns off Remix's emissive light cache (rtx.neeCache.enable) while neon foliage glows, to"
							  " avoid a GPU hang seen with neon on. Other glowing lights may look a little noisier.");

		if (isNeonFoliage)
		{
			NeonPulse pulse = GetNeonPulse();
			bool isPulseChanged = ImGui::Checkbox("Neon pulse", &pulse.isEnabled);
			ImGui::SetItemTooltip("Each kind of plant pulses on its own random rhythm. The leaves brighten and dim with"
								  " their glow.");

			if (pulse.isEnabled)
			{
				isPulseChanged |= ImGui::SliderFloat("Pulse speed", &pulse.speed, 0.05f, 3.0f, "%.2f per second");
				ImGui::SetItemTooltip("Average pulses per second. Each plant varies around this.");

				isPulseChanged |= ImGui::SliderFloat("Pulse depth", &pulse.depth, 0.0f, 1.0f, "%.2f");
				ImGui::SetItemTooltip("How far the glow dims between peaks. 1 fades to dark, low values are a gentle"
									  " shimmer.");
			}

			if (isPulseChanged)
			{
				SetNeonPulse(pulse);
			}

			AlienGlow alien = GetAlienGlow();
			bool isAlienChanged = ImGui::Checkbox("Alien glow", &alien.isEnabled);
			ImGui::SetItemTooltip("Gives every tree and bush its own timing and colour. Draws those plants one by one"
								  " while on, which costs some performance.");

			if (alien.isEnabled)
			{
				static const char* alienStyles[] = { "Each plant on its own timing", "Waves across plants" };
				isAlienChanged |= ImGui::Combo("Alien style", &alien.style, alienStyles, 2);
				ImGui::SetItemTooltip("Own timing pulses every tree and bush separately. Waves sweep the glow from plant"
									  " to plant across the area. Ground cover like grass glows per plant type.");

				isAlienChanged |= ImGui::SliderFloat("Alien speed", &alien.speed, 0.02f, 3.0f, "%.2f");
				isAlienChanged |= ImGui::SliderFloat("Alien depth", &alien.depth, 0.0f, 1.0f, "%.2f");
				ImGui::SetItemTooltip("How dark the dim parts get. 1 goes fully dark between bands.");

				if (alien.style == 1)
				{
					isAlienChanged |= ImGui::SliderFloat("Wave spacing", &alien.scale, 0.1f, 6.0f, "x%.2f",
						ImGuiSliderFlags_Logarithmic);
					ImGui::SetItemTooltip("Higher packs the waves closer together.");
				}

				static const char* alienColours[] = { "Natural", "Single colour", "Random per plant",
					"Shifting rainbow" };
				isAlienChanged |= ImGui::Combo("Glow colours", &alien.colourMode, alienColours, 4);
				ImGui::SetItemTooltip("Natural keeps the leaves' own colours. The others colour the glow and the leaves"
									  " with it. Random picks new colours every map.");

				if (alien.colourMode == 1)
				{
					isAlienChanged |= ImGui::ColorEdit3("Glow colour", alien.tint, ImGuiColorEditFlags_NoInputs);
				}

				if (alien.colourMode == 2 && ImGui::Button("New colours"))
				{
					RerollAlienColours();
				}
			}

			if (isAlienChanged)
			{
				SetAlienGlow(alien);
			}
		}

		if (isChanged)
		{
			SetLookSettings(look);
		}
	}

	static void DrawWeaponsTab()
	{
		LookSettings look = GetLookSettings();
		bool isChanged = false;

		ImGui::SeparatorText("First person weapon");
		ImGui::TextWrapped("Only the weapon and arms in your hands: zw3 notes the textures drawn in the viewmodel depth"
						   " range (%d so far) and gives them their own normal, roughness and metal maps with these"
						   " baked in. A change shows about a second after you let go, once Remix reloads the mod.",
			GetViewmodelTextureCount());

		isChanged |= ImGui::Checkbox("Weapon depth", &look.isWeaponDepth);
		ImGui::SetItemTooltip("Real depth on the weapon from height maps made from its normal maps (Remix displacement,"
							  " the same as Parallax depth for the world, which this turns on).");

		isChanged |= ImGui::SliderFloat("Weapon roughness", &look.weaponRoughness, 0.25f, 2.0f, "x%.2f");
		ImGui::SetItemTooltip("Lower is glossier and shows sharper reflections, higher is more matte.");

		isChanged |= ImGui::SliderFloat("Weapon metal", &look.weaponMetal, 0.0f, 1.0f, "%.2f");
		ImGui::SetItemTooltip("Turns the shiny parts of the weapon (where its specular map reflects) more metallic."
							  " Wood, grips and paint are left as they are.");

		isChanged |= ImGui::SliderFloat("Weapon surface detail", &look.weaponNormal, 0.0f, 3.0f, "x%.2f");
		ImGui::SetItemTooltip("Depth of scratches, grain and machining on the weapon's normal maps.");

		if (ImGui::Button("Default weapon look"))
		{
			const LookSettings defaults{};
			look.isWeaponDepth = defaults.isWeaponDepth;
			look.weaponRoughness = defaults.weaponRoughness;
			look.weaponMetal = defaults.weaponMetal;
			look.weaponNormal = defaults.weaponNormal;
			isChanged = true;
		}

		ImGui::TextDisabled("Each setting you settle on keeps its own files in rtx-remix\\mods\\zw3_pbr\\textures.");

		if (isChanged)
		{
			SetLookSettings(look);
		}
	}

	static void DrawAutoLookSection()
	{
		const MapTraits traits = GetMapTraits();
		Core::Config& config = Core::MutableConfig();

		ImGui::Checkbox("Automatic look for maps without a file", &config.remixAutoLook);
		ImGui::SetItemTooltip("On a map with no zw3_remix\\maps\\<map>.ini, zw3 reads its sun, sky, fog and how much of"
							  " it is sun lit, and starts from a look for day, dusk or night, indoor or outdoor and fog."
							  " Save for this map keeps it; a saved map file always wins. Takes effect on the next map.");

		if (!traits.isKnown)
		{
			ImGui::TextDisabled("Reading this map...");
		}
		else
		{
			ImGui::TextWrapped("This map: %s", traits.summary.c_str());
			ImGui::TextDisabled(traits.isApplied ? "The automatic look is in use (not saved yet)."
				: "Not applied: this map has its own file, or the automatic look is off.");
		}
	}

	static void DrawQualityTab()
	{
		LookSettings look = GetLookSettings();
		bool isChanged = false;
		if (ImGui::Button("Lightweight"))
		{
			look.maxBounces = 2;
			look.isGlassShadows = false;
			look.isSkinScattering = false;
			look.isParallax = false;
			look.isGodRays = false;
			look.isMotionBlur = false;
			look.isChromaticAberration = false;
			look.isHaze = false;
			look.isLaserLights = false;
			look.isRainEverywhere = false;
			look.isPuddles = false;
			look.isMirror = false;
			look.isPlayerShadowCopies = false;
			look.isPlayerVirtualInstances = false;

			isChanged = true;

			SetEffectCullingDisabled(false);
			SetAllEffectLights(false);
			SetOffscreenWorldEnabled(false);
			SetEntityCullingDisabled(false);

			AlienGlow alien = GetAlienGlow();

			if (alien.isEnabled)
			{
				alien.isEnabled = false;
				SetAlienGlow(alien);
			}
		}

		ImGui::SetItemTooltip("Cheaper path tracing that keeps the look: 2 light bounces, and off: haze, laser"
							  " light, rain on any map, puddles, mirror mode, alien glow, coloured glass"
							  " shadows, skin scattering, parallax, god rays, motion blur, chromatic aberration, effects"
							  " outside the view, lights from all effects, off-screen world and players behind you. Lit fixtures"
							  " and view culling are left alone, converted maps get their light from them. For upscaling (DLSS mode) use ALT+X. Save keeps it.");

		if (ImGui::Button("Reset look"))
		{
			look = LookSettings{};
			SetSkyScale(1.0f);
			isChanged = true;
		}

		isChanged |= ImGui::Checkbox("Opacity micromaps", &look.isOpacityMicromaps);
		ImGui::SetItemTooltip("Remix's faster tracing of see-through cut-outs (fences, cloth, leaves). Off by default: on"
							  " converted maps it baked block-shaped holes into curtains and flags. On is a little faster"
							  " on maps with lots of foliage.");

		isChanged |= ImGui::Checkbox("Back-face culling", &look.isBackfaceCulling);
		ImGui::SetItemTooltip("Remix leaves out the back of one-sided walls, as the game does. Untick if you can see"
							  " the sky through a wall from one side (converted maps sometimes have walls only built to be"
							  " seen from the front). Save for this map keeps it.");

		ImGui::SeparatorText("Speed");

		ImGui::BeginDisabled(!IsRemixPlus());
		isChanged |= ImGui::Checkbox("Sparse rendering (Remix Plus)", &look.isSparseRendering);
		ImGui::EndDisabled();
		ImGui::SetItemTooltip("Lights only part of the pixels each frame and lets DLSS Ray Reconstruction fill in the"
							  " rest: a large frame rate gain on heavy maps for some softness in motion. Needs Ray"
							  " Reconstruction on in the Remix menu (ALT+X).");

		if (look.isSparseRendering)
		{
			isChanged |= ImGui::SliderFloat("Pixels lit per frame", &look.sparseRate, 0.25f, 1.0f, "%.2f");
			ImGui::SetItemTooltip("0.5 lights half the pixels each frame. Below about 0.3 it gets unstable.");
		}

		ImGui::SeparatorText("CPU");

		Core::Config& threadConfig = Core::MutableConfig();

		if (ImGui::Checkbox("Multi-threaded renderer (experimental)", &threadConfig.remixThreadedRenderer))
		{
			ApplyThreadedRenderer(threadConfig.remixThreadedRenderer);
		}

		ImGui::SetItemTooltip("Draws each frame on its own thread while the game builds the next one, which raises the"
							  " frame rate when the CPU is the limit. Remix is not built for this, so it can crash: untick"
							  " if the game crashes or freezes. Save keeps it.");

		if (!IsRenderFrameLocked())
		{
			ImGui::TextDisabled("Not available: the render thread hooks did not install (see the log)");
		}

		ImGui::SeparatorText("Path tracing");

		// SHARC is Remix Plus's own radiance cache (IntegrateIndirectMode::Sharc = 3); stock has only the first three.
		static const char* indirectModes[] = { "Reference (noisiest)", "ReSTIR GI", "Neural radiance cache (NRC)",
			"SHARC radiance cache (Remix Plus)" };
		isChanged |= ImGui::Combo("Bounced light", &look.indirectMode, indirectModes, IsRemixPlus() ? 4 : 3);
		ImGui::SetItemTooltip("How light bouncing between surfaces is traced. NRC allows unlimited bounces and is usually"
							  " closest to a real photo. ReSTIR GI is cleaner than Reference.");

		isChanged |= ImGui::SliderInt("Light bounces", &look.maxBounces, 0, 15, "%d", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SetItemTooltip("More bounces fill rooms and shadows with realistic light. Costs performance.");

		isChanged |= ImGui::Checkbox("Indirect light", &look.isBounceLight);
		ImGui::SetItemTooltip("Off lights surfaces only directly, for a harsh, high contrast look.");

		isChanged |= ImGui::Checkbox("Coloured shadows through glass and water", &look.isGlassShadows);
		ImGui::SetItemTooltip("Glass and water tint the light passing through them.");

		isChanged |= ImGui::Checkbox("Skin light scattering", &look.isSkinScattering);
		ImGui::SetItemTooltip("Light passes into skin and softens it, the way real skin looks.");

		ImGui::SeparatorText("What stays drawn");

		static const char* cullingNames[cullingLevelCount] = {
			"Engine (default, the map batches keep walls and roofs)",
			"Nearby rooms whole (props can drop on open maps)",
			"Plus props at any distance",
			"Whole map every frame (slowest)",
		};

		int cullingLevel = static_cast<int>(GetCullingStats().level);

		if (ImGui::Combo("View culling", &cullingLevel, cullingNames, cullingLevelCount))
		{
			TrySetCullingLevel(static_cast<CullingLevel>(cullingLevel));
		}

		ImGui::SetItemTooltip("How much the engine keeps out of view. Remix only lights what is drawn, so less"
							  " culling means steadier light and shadows, at a frame rate cost.");

		Core::Config& distanceConfig = Core::MutableConfig();

		if (ImGui::SliderFloat("Draw distance", &distanceConfig.remixDrawDistance, 0.0f, 20000.0f,
				distanceConfig.remixDrawDistance > 0.0f ? "%.0f units" : "whole map"))
		{
			SetDrawDistance(distanceConfig.remixDrawDistance);
		}

		ImGui::SetItemTooltip("How far the map is sent to Remix. 0 sends the whole map. Lower keeps big maps (TranZit"
							  " diner) light: the map is cut into 4096 unit pieces and pieces past this are left out,"
							  " and the game stops drawing models and effects there too (r_zfar). Past it is the sky,"
							  " so keep it beyond what you can see on open maps. Save for this map keeps it.");

		if (ImGui::SliderFloat("Models outside the view", &distanceConfig.remixPropReach, 0.0f, 10000.0f,
				distanceConfig.remixPropReach > 0.0f ? "up to %.0f units" : "whole map"))
		{
			SetPropReach(distanceConfig.remixPropReach);
		}

		ImGui::SetItemTooltip("How far around you the map's models behind and beside the screen stay in reflections, shadows"
							  " and bounced light. What you see and what is large for its distance is always there."
							  " Sending all of them (0) can halve the frame rate on maps with thousands of models.");

		bool isOffscreenWorldEnabled = IsOffscreenWorldEnabled();

		if (ImGui::Checkbox("Off-screen world for reflections", &isOffscreenWorldEnabled))
		{
			SetOffscreenWorldEnabled(isOffscreenWorldEnabled);
		}

		ImGui::SetItemTooltip("Redraws the map surfaces and props the engine culled this frame, so reflections and"
							  " shadows still see them. Off draws only what the engine drew.");

		bool isEntityCullingDisabled = IsEntityCullingDisabled();

		if (ImGui::Checkbox("Players and vehicles behind you", &isEntityCullingDisabled))
		{
			SetEntityCullingDisabled(isEntityCullingDisabled);
		}

		ImGui::SetItemTooltip("Stops the engine leaving out players, vehicles, doors and script models outside the"
							  " view, so they cast shadows and show in reflections. Costs CPU skinning.");

		bool isSteadyModelDetail = IsSteadyModelDetail();

		if (ImGui::Checkbox("Steady model detail when aiming", &isSteadyModelDetail))
		{
			SetSteadyModelDetail(isSteadyModelDetail);
		}

		ImGui::SetItemTooltip("Keeps model detail at the hip-fire level while zoomed, so aiming does not swap every"
							  " model's geometry and throw away Remix's history.");

		bool isPlayerBodyShadow = IsPlayerBodyShadow();

		if (ImGui::Checkbox("Your shadow and reflection", &isPlayerBodyShadow))
		{
			SetPlayerBodyShadow(isPlayerBodyShadow);
		}

		ImGui::SetItemTooltip("Draws your own body for Remix as a player model: hidden from the camera, but it casts"
							  " a shadow and shows in reflections.");

		if (isPlayerBodyShadow)
		{
			LookSettings playerLook = GetLookSettings();
			bool isPlayerLookChanged = ImGui::Checkbox("Remix player model shadows", &playerLook.isPlayerShadowCopies);
			ImGui::SetItemTooltip("rtx.playerModel.enablePrimaryShadows. Untick to test whether it moves the sky.");

			isPlayerLookChanged |= ImGui::Checkbox("Remix player model copies", &playerLook.isPlayerVirtualInstances);
			ImGui::SetItemTooltip("rtx.playerModel.enableVirtualInstances. Untick to test whether it moves the sky.");

			if (isPlayerLookChanged)
			{
				SetLookSettings(playerLook);
			}
		}

		if (isChanged)
		{
			SetLookSettings(look);
		}
	}

	static void DrawPhotoSection()
	{
		LookSettings look = GetLookSettings();
		bool isChanged = false;
		isChanged |= ImGui::Checkbox("Photo mode", &look.isPhotoMode);
		ImGui::SetItemTooltip("Remix's free camera, starting at your eye: numpad 8 4 5 6 move, 7 and 9 down and up, 0"
							  " faster, arrow keys turn. The match keeps running, so stand still somewhere safe.");

		if (look.isPhotoMode)
		{
			isChanged |= ImGui::Checkbox("Accumulate (noise free still)", &look.isPhotoAccumulate);
			ImGui::SetItemTooltip("Averages frames while the camera holds still for a clean photo. Moving things"
								  " smear, like a long exposure.");

			isChanged |= ImGui::Checkbox("Lock photo camera", &look.isPhotoLocked);
		}

		if (isChanged)
		{
			SetLookSettings(look);
		}
	}

	static std::string mapEditorMessage;
	static bool isLabellingLights = false;
	static int editedLightIndex = -1;
	static std::uint64_t editedFixtureHash = 0;
	static LightOverride editedLight;
	static AuthoredLight newLight;
	static int newMarkerId = 1;
	static float newAreaHalfSize[3] = { 512.0f, 512.0f, 256.0f };
	static float newAreaRadius = 3000.0f;

	struct NearbyLight
	{
		MapLightInfo info;
		float distance = 0.0f;
	};

	static std::vector<NearbyLight> CollectNearbyLights(const float* camera, std::size_t count)
	{
		std::vector<NearbyLight> nearby;

		for (const MapLightInfo& info : GetMapLightInfo())
		{
			const float offset[3] = { info.origin[0] - camera[0], info.origin[1] - camera[1], info.origin[2] - camera[2] };

			NearbyLight light;
			light.info = info;
			light.distance = std::sqrt(offset[0] * offset[0] + offset[1] * offset[1] + offset[2] * offset[2]);
			nearby.push_back(light);
		}

		std::sort(nearby.begin(), nearby.end(), [](const NearbyLight& left, const NearbyLight& right)
		{
			return left.distance < right.distance;
		});

		if (nearby.size() > count)
		{
			nearby.resize(count);
		}

		return nearby;
	}

	static void DrawLightLabels(const std::vector<NearbyLight>& nearby)
	{
		const ImVec2 display = ImGui::GetIO().DisplaySize;
		ImDrawList* drawList = ImGui::GetBackgroundDrawList();

		for (const NearbyLight& light : nearby)
		{
			float screen[2];

			if (!TryProjectToScreen(light.info.origin, display.x, display.y, screen))
			{
				continue;
			}

			char label[64];
			std::snprintf(label, sizeof(label), "0x%016llX", static_cast<unsigned long long>(light.info.hash));

			ImU32 colour = IM_COL32(255, 220, 60, 255);

			if (light.info.isFixture)
			{
				std::snprintf(label, sizeof(label), "fx %04llX (%.0f)%s",
					static_cast<unsigned long long>(light.info.hash & 0xFFFF), light.distance,
					light.info.isIgnored ? " off" : "");
				colour = IM_COL32(255, 150, 40, 255);

				if (light.info.isIgnored)
				{
					colour = IM_COL32(255, 40, 40, 255);
				}
				else if (light.info.isChanged)
				{
					colour = IM_COL32(60, 120, 255, 255);
				}

				if (light.info.hash == editedFixtureHash)
				{
					colour = IM_COL32(255, 255, 255, 255);
				}
			}
			else if (light.info.isAuthored)
			{
				colour = IM_COL32(60, 255, 90, 255);
			}
			else if (light.info.isIgnored)
			{
				colour = IM_COL32(255, 40, 40, 255);
			}
			else if (light.info.isChanged)
			{
				colour = IM_COL32(60, 120, 255, 255);
			}

			drawList->AddText(ImVec2(screen[0] + 1.0f, screen[1] + 1.0f), IM_COL32(0, 0, 0, 255), label);
			drawList->AddText(ImVec2(screen[0], screen[1]), colour, label);
		}
	}

	static void DrawMapEditor(const float* camera, bool hasCamera)
	{
		MapDraft& draft = GetMapDraft();

		if (!hasCamera)
		{
			ImGui::TextWrapped("The editor needs a map loaded and the camera handed to Remix.");
			return;
		}

		const std::vector<NearbyLight> nearby = CollectNearbyLights(camera, 12);

		ImGui::Checkbox("Label nearby lights", &isLabellingLights);
		ImGui::SetItemTooltip("Writes each nearby light's id on screen and stays on with the menu closed. Orange labels"
							  " are lit fixtures (fx id and distance): blue once changed, red when switched off, white"
							  " while you edit it.");

		if (ImGui::BeginTable("nearby lights", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
		{
			for (int row = 0; row < static_cast<int>(nearby.size()); ++row)
			{
				const NearbyLight& light = nearby[row];
				ImGui::PushID(row);
				ImGui::TableNextRow();

				ImGui::TableNextColumn();
				ImGui::Text("0x%016llX", static_cast<unsigned long long>(light.info.hash));

				ImGui::TableNextColumn();

				if (light.info.isFixture)
				{
					ImGui::Text("fx %04llX%s", static_cast<unsigned long long>(light.info.hash & 0xFFFF),
						light.info.isIgnored ? " off" : "");
				}
				else if (light.info.isAuthored)
				{
					ImGui::TextUnformatted("added");
				}
				else if (light.info.isSpot)
				{
					ImGui::TextUnformatted("spot");
				}
				else
				{
					ImGui::TextUnformatted("omni");
				}

				ImGui::TableNextColumn();
				ImGui::Text("%.0f", light.distance);

				ImGui::TableNextColumn();

				if (light.info.isFixture)
				{
					if (ImGui::SmallButton("Edit"))
					{
						editedFixtureHash = light.info.hash;
					}
				}
				else if (!light.info.isAuthored)
				{
					if (ImGui::SmallButton("Ignore"))
					{
						draft.ignoredLights.push_back(light.info.hash);
					}

					ImGui::SameLine();

					if (ImGui::SmallButton("Change"))
					{
						editedLightIndex = row;
						editedLight = LightOverride{};
						editedLight.hash = light.info.hash;
						editedLight.brightness = 1.0f;
					}
				}

				ImGui::PopID();
			}

			ImGui::EndTable();
		}

		if (ImGui::Button("Edit nearest fixture"))
		{
			for (const NearbyLight& light : nearby)
			{
				if (light.info.isFixture)
				{
					editedFixtureHash = light.info.hash;
					break;
				}
			}
		}

		ImGui::SetItemTooltip("Lit fixtures are edited live: every change shows at once. Save to map file keeps it for"
							  " the next time the map loads.");

		if (editedFixtureHash != 0)
		{
			ImGui::SeparatorText("Edit fixture (live)");
			ImGui::Text("fx %04llX   0x%016llX%s", static_cast<unsigned long long>(editedFixtureHash & 0xFFFF),
				static_cast<unsigned long long>(editedFixtureHash), HasLiveFixtureEdit(editedFixtureHash) ? "  (edited)" : "");

			FixtureEdit edit = GetFixtureEdit(editedFixtureHash);
			bool isEditChanged = ImGui::Checkbox("Light on##fx", &edit.isOn);
			isEditChanged |= ImGui::SliderFloat("Brightness##fx", &edit.brightness, 0.0f, 16.0f, "x%.2f");
			isEditChanged |= ImGui::Checkbox("Replace colour##fx", &edit.hasColour);

			if (edit.hasColour)
			{
				isEditChanged |= ImGui::ColorEdit3("Colour##fx", edit.colour, ImGuiColorEditFlags_NoInputs);
			}

			isEditChanged |= ImGui::SliderFloat("Size##fx", &edit.size, 0.5f, 64.0f, "%.1f");
			ImGui::SetItemTooltip("The size of the glowing sphere. Bigger gives softer shadows; the light's total"
								  " brightness stays the same.");

			if (isEditChanged)
			{
				SetFixtureEdit(editedFixtureHash, edit);
			}

			if (ImGui::Button("Save to map file##fx"))
			{
				if (!edit.isOn)
				{
					draft.ignoredLights.push_back(editedFixtureHash);
				}
				else
				{
					LightOverride change;
					change.hash = editedFixtureHash;
					change.brightness = edit.brightness;
					change.hasColour = edit.hasColour;
					std::memcpy(change.colour, edit.colour, sizeof(change.colour));
					change.radius = edit.size;
					draft.lightOverrides.push_back(change);
				}

				mapEditorMessage = "Added to the draft below; Add to map file writes it.";
			}

			ImGui::SameLine();

			if (ImGui::Button("Undo edit##fx"))
			{
				ForgetFixtureEdit(editedFixtureHash);
			}

			ImGui::SameLine();

			if (ImGui::Button("Done##fx"))
			{
				editedFixtureHash = 0;
			}
		}

		if (editedLightIndex >= 0)
		{
			ImGui::SeparatorText("Change light");
			ImGui::Text("0x%016llX", static_cast<unsigned long long>(editedLight.hash));

			float brightness = editedLight.brightness.value_or(1.0f);

			if (ImGui::SliderFloat("Brightness##edit", &brightness, 0.0f, 16.0f, "x%.2f"))
			{
				editedLight.brightness = brightness;
			}

			ImGui::Checkbox("Replace colour##edit", &editedLight.hasColour);

			if (editedLight.hasColour)
			{
				ImGui::ColorEdit3("Colour##edit", editedLight.colour, ImGuiColorEditFlags_NoInputs);
			}

			float radius = editedLight.radius.value_or(4.0f);

			if (ImGui::SliderFloat("Size##edit", &radius, 0.5f, 32.0f, "%.1f"))
			{
				editedLight.radius = radius;
			}

			float volumetric = editedLight.volumetric.value_or(1.0f);

			if (ImGui::SliderFloat("Volumetric##edit", &volumetric, 0.0f, 8.0f, "x%.2f"))
			{
				editedLight.volumetric = volumetric;
			}

			if (ImGui::Button("Keep change"))
			{
				draft.lightOverrides.push_back(editedLight);
				editedLightIndex = -1;
			}

			ImGui::SameLine();

			if (ImGui::Button("Cancel"))
			{
				editedLightIndex = -1;
			}
		}

		ImGui::SeparatorText("Zones");

		{
			LookSettings zoneLook = GetLookSettings();

			if (ImGui::Checkbox("Use map zones", &zoneLook.isMapZones))
			{
				SetLookSettings(zoneLook);
			}

			ImGui::SetItemTooltip("The map file's [[zones]]: per-room exposure, shadow lift, effect glow, colour grade and"
								  " lamp colours. Off uses your own menu values everywhere; the zones stay in the file.");
		}

		{
			const ZoneState zoneState = GetZoneState();
			ImGui::Text("Camera cell %d, zone: %s", zoneState.cell,
				zoneState.zoneName.empty() ? "none (global settings)" : zoneState.zoneName.c_str());
			ImGui::TextDisabled("now: exposure %+.2f EV on the map's, shadow lift %.2f, effect glow %.2f",
				zoneState.exposureEv, zoneState.shadowLift, zoneState.effectGlow);

			{
				const LightStats lampStats = GetLightStats();
				ImGui::TextDisabled("lamps: %d of %d placed in a cell (zone lamp settings apply to those)",
					lampStats.fixturesInCells, lampStats.fixtureLights);
			}

			if (zoneState.isGrading)
			{
				ImGui::TextDisabled("grade: contrast %.2f, saturation %.2f, tint %.2f %.2f %.2f (global tonemapper)",
					zoneState.contrast, zoneState.saturation, zoneState.tint[0], zoneState.tint[1], zoneState.tint[2]);
			}

			if (ImGui::Button("Add zone for this cell") && zoneState.cell >= 0)
			{
				const LookSettings current = GetLookSettings();
				MapZone zone;
				zone.name = "cell_" + std::to_string(zoneState.cell);
				zone.cells.push_back(zoneState.cell);
				zone.exposureEv = 0.0f;
				zone.shadowLift = current.shadowLift;
				zone.effectGlow = current.effectGlow;
				draft.zones.push_back(zone);
				mapEditorMessage = "Zone for cell " + std::to_string(zoneState.cell)
					+ " added to the draft with the current Shadow lift and Effect glow; set exposure_ev (stops"
					  " brighter or darker than the rest of the map) in the draft or the map file.";
			}

			ImGui::SetItemTooltip("Set Shadow lift and Effect glow for this room first (outside any zone), then add: the zone"
								  " keeps them for this cell, with exposure_ev = 0 to raise or lower in stops. Add to map"
								  " file writes it; Reload map file applies an edited file.");

			ImGui::SameLine();

			if (ImGui::Button("Survey map"))
			{
				TryWriteMapSurvey(mapEditorMessage);
			}

			ImGui::SetItemTooltip("Writes zw3_remix_survey_<map>.txt in the game folder: every cell with its size,"
								  " neighbours, materials, models, fixtures and how much of it is outdoors.");
		}

		ImGui::SeparatorText("Add at the camera");

		ImGui::ColorEdit3("Light colour", newLight.colour, ImGuiColorEditFlags_NoInputs);
		ImGui::SliderFloat("Light intensity", &newLight.intensity, 0.0f, 500.0f, "%.1f");
		ImGui::SliderFloat("Light size", &newLight.radius, 0.5f, 32.0f, "%.1f");
		ImGui::Checkbox("Point down", &newLight.hasDirection);

		if (newLight.hasDirection)
		{
			ImGui::SliderFloat("Cone", &newLight.coneDeg, 1.0f, 179.0f, "%.0f deg");
			ImGui::SliderFloat("Softness", &newLight.softness, 0.0f, 1.0f, "%.2f");
		}

		if (ImGui::Button("Add light here"))
		{
			AuthoredLight light = newLight;
			std::copy(camera, camera + 3, light.position);
			light.direction[0] = 0.0f;
			light.direction[1] = 0.0f;
			light.direction[2] = -1.0f;
			draft.addedLights.push_back(light);
		}

		ImGui::InputInt("Marker id", &newMarkerId);

		if (ImGui::Button("Add marker here"))
		{
			MapMarker marker;
			marker.id = newMarkerId;
			std::copy(camera, camera + 3, marker.position);
			draft.markers.push_back(marker);
			++newMarkerId;
		}

		ImGui::SetItemTooltip("A small quad with its own Remix hash, for hanging toolkit replacements or lights on.");

		ImGui::InputFloat3("Area half size", newAreaHalfSize, "%.0f");
		ImGui::SliderFloat("Area culling radius", &newAreaRadius, 0.0f, 20000.0f, "%.0f");

		if (ImGui::Button("Add culling area here"))
		{
			CullingArea area;

			for (int axis = 0; axis < 3; ++axis)
			{
				area.boxMin[axis] = camera[axis] - newAreaHalfSize[axis];
				area.boxMax[axis] = camera[axis] + newAreaHalfSize[axis];
			}

			area.radius = newAreaRadius;
			draft.cullingAreas.push_back(area);
		}

		if (IsMapDraftEmpty())
		{
			ImGui::TextDisabled("Nothing changed yet.");
		}
		else
		{
			const std::string toml = BuildMapDraftToml();
			ImGui::InputTextMultiline("##draft", const_cast<char*>(toml.c_str()), toml.size() + 1,
				ImVec2(-1.0f, ImGui::GetTextLineHeight() * 10.0f), ImGuiInputTextFlags_ReadOnly);

			if (ImGui::Button("Copy"))
			{
				if (TryCopyToClipboard(toml))
				{
					mapEditorMessage = "Copied.";
				}
				else
				{
					mapEditorMessage = "Could not open the clipboard.";
				}
			}

			ImGui::SameLine();

			if (ImGui::Button("Add to map file"))
			{
				TryAppendMapDraft(mapEditorMessage);
			}

			ImGui::SameLine();

			if (ImGui::Button("Clear"))
			{
				ClearMapDraft();
				mapEditorMessage.clear();
			}
		}

		if (!mapEditorMessage.empty())
		{
			ImGui::TextWrapped("%s", mapEditorMessage.c_str());
		}
	}

	static void DrawRemixTab()
	{
		float camera[3] = {};
		const bool hasCamera = TryGetCameraOrigin(camera);
		const MapSettings& mapSettings = GetMapSettings();

		ImGui::SeparatorText("Map file");

		if (mapSettings.mapName.empty())
		{
			ImGui::TextDisabled("No map loaded.");
		}
		else
		{
			ImGui::Text("zw3_remix\\maps\\%s.toml", mapSettings.mapName.c_str());

			if (!mapSettings.loadError.empty())
			{
				ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "Did not parse:");
				ImGui::TextWrapped("%s", mapSettings.loadError.c_str());
			}
			else if (!mapSettings.hasFile)
			{
				ImGui::TextDisabled("No file for this map, the editor below can start one.");
			}
			else
			{
				ImGui::Text("%d Remix options, %d lights ignored, %d changed, %d added, %d attached, %d markers, %d triggers",
					static_cast<int>(mapSettings.remixOptions.size()), static_cast<int>(mapSettings.ignoredLights.size()),
					static_cast<int>(mapSettings.lightOverrides.size()), static_cast<int>(mapSettings.addedLights.size()),
					static_cast<int>(mapSettings.attachedLights.size()), static_cast<int>(mapSettings.markers.size()),
					static_cast<int>(mapSettings.triggers.size()));
			}

			if (ImGui::Button("Reload map file"))
			{
				ReloadMapSettings();
			}

			ImGui::SetItemTooltip("Files also reload by themselves a second after they are saved.");
		}

		if (ImGui::CollapsingHeader("Light tuning"))
		{
			LightTuning tuning = GetLightTuning();
			bool isTuningChanged = false;

			isTuningChanged |= ImGui::SliderFloat("Spot lights", &tuning.spotBrightness, 0.0f, 8.0f, "x%.2f");
			isTuningChanged |= ImGui::SliderFloat("Omni lights", &tuning.omniBrightness, 0.0f, 8.0f, "x%.2f");
			isTuningChanged |= ImGui::SliderFloat("Light size", &tuning.sphereRadius, 0.5f, 32.0f, "%.1f");
			ImGui::SetItemTooltip("Radius of each map light's sphere. Bigger gives softer shadows; brightness is kept.");
			isTuningChanged |= ImGui::SliderFloat("Cone offset", &tuning.coneOffsetDeg, -45.0f, 45.0f, "%.1f deg");
			isTuningChanged |= ImGui::SliderFloat("Cone softness", &tuning.softnessOffset, -1.0f, 1.0f, "%.2f");
			isTuningChanged |= ImGui::SliderFloat("Cone focus", &tuning.focusExponent, 0.0f, 8.0f, "%.2f");
			isTuningChanged |= ImGui::SliderFloat("Light volumetrics", &tuning.volumetric, 0.0f, 8.0f, "x%.2f");
			ImGui::SetItemTooltip("How much map lights light the haze.");
			isTuningChanged |= ImGui::SliderFloat("Skip dim lights", &tuning.dimLightCutoff, 0.0f, 2.0f, "%.2f");
			ImGui::SetItemTooltip("Leaves out map lights dimmer than this, the filler lights mappers add for baked light.");

			if (isTuningChanged)
			{
				SetLightTuning(tuning);
			}

			int samples = GetDiSampleCount();

			if (ImGui::SliderInt("Light samples", &samples, 0, 32, "%d"))
			{
				SetDiSampleCount(samples);
			}

			ImGui::SetItemTooltip("rtx.di.initialSampleCount, re-sent every second because Remix resets it. More samples"
								  " help many small lights. 0 leaves it to Remix.");
		}

		if (ImGui::CollapsingHeader("Culling"))
		{
			CullingTuning tuning = GetCullingTuning();
			bool isCullingChanged = false;

			isCullingChanged |= ImGui::SliderFloat("Culling radius", &tuning.radius, 0.0f, 20000.0f, "%.0f");
			ImGui::SetItemTooltip("How far outside the view the world is kept once view culling is raised.");
			isCullingChanged |= ImGui::SliderFloat("Prop distance", &tuning.propDistanceScale, 0.1f, 20.0f, "x%.2f");
			ImGui::SetItemTooltip("Keeps props out to this many times the distance the map culls them at.");

			if (isCullingChanged)
			{
				SetCullingTuning(tuning);
			}

			const CullingStats cullingStats = GetCullingStats();
			ImGui::Text("Applied radius %.0f, prop distance x%.2f, %d models kept by the map file",
				cullingStats.appliedRadius, cullingStats.appliedPropScale, cullingStats.keptModels);

			if (cullingStats.isInCullingArea)
			{
				ImGui::TextUnformatted("The camera is in a culling area.");
			}

			if (IsCullingLevelFromMap())
			{
				ImGui::TextDisabled("This map's file sets the culling level.");
			}
		}

		if (ImGui::CollapsingHeader("Debug view"))
		{
			DebugDrawSettings debug = GetDebugDrawSettings();
			bool isDebugChanged = false;

			isDebugChanged |= ImGui::Checkbox("Show lights", &debug.isLights);
			ImGui::SetItemTooltip("Yellow map lights, red ignored, blue changed, green added.");
			isDebugChanged |= ImGui::Checkbox("Show markers", &debug.isMarkers);
			isDebugChanged |= ImGui::Checkbox("Show trigger areas", &debug.isTriggers);
			isDebugChanged |= ImGui::Checkbox("Show culling areas", &debug.isCullingAreas);
			isDebugChanged |= ImGui::SliderFloat("Line width", &debug.lineWidth, 0.1f, 8.0f, "%.1f");
			isDebugChanged |= ImGui::SliderFloat("Light range", &debug.lightRange, 100.0f, 20000.0f, "%.0f");

			if (isDebugChanged)
			{
				SetDebugDrawSettings(debug);
			}

			ImGui::Text("%d debug lines", GetDebugDrawStats().lines);
		}

		if (ImGui::CollapsingHeader("Map editor"))
		{
			DrawMapEditor(camera, hasCamera);
		}

		if (ImGui::CollapsingHeader("Remix options"))
		{
			const OptionStats optionStats = GetOptionStats();
			ImGui::Text("%d options known, %d from rtx.conf, %d ours, %d overridden by %d layers, %d blending",
				optionStats.knownOptions, optionStats.fileOptions, optionStats.ownOptions, optionStats.overriddenOptions,
				optionStats.layers, optionStats.blendingOptions);
			ImGui::Text("%d conf files in zw3_remix\\conf", optionStats.confFiles);

			if (optionStats.unrestorableOptions > 0)
			{
				ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f),
					"%d options had no value to go back to (not ours, not in rtx.conf)", optionStats.unrestorableOptions);
			}

			if (ImGui::Button("Reset changed options"))
			{
				ResetModifiedOptions();
			}

			ImGui::SetItemTooltip("Drops every conf file, map file and trigger change until the map or files reload.");
			ImGui::SameLine();

			if (ImGui::Button("Reload conf files"))
			{
				ReloadConfFiles();
			}

			for (const auto& [name, value] : DescribeOverriddenOptions())
			{
				ImGui::BulletText("%s = %s", name.c_str(), value.c_str());
			}
		}

		if (ImGui::CollapsingHeader("Triggers"))
		{
			const TriggerStats triggerStats = GetTriggerStats();
			ImGui::Text("Vision set: %s", triggerStats.visionName.c_str());

			if (triggerStats.hasOutdoorMap && triggerStats.isCameraOutdoors)
			{
				ImGui::TextUnformatted("Camera is outdoors");
			}
			else if (triggerStats.hasOutdoorMap)
			{
				ImGui::TextUnformatted("Camera is indoors");
			}
			else
			{
				ImGui::TextDisabled("This map has no outdoor mask, indoors and outdoors triggers stay off.");
			}

			if (!triggerStats.isSoundHooked)
			{
				ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "Sound hook not installed, sound triggers stay off");
			}

			ImGui::Text("%llu sounds heard", triggerStats.soundsHeard);

			for (const TriggerState& state : GetTriggerStates())
			{
				const char* status = "idle";

				if (state.isActive)
				{
					status = "active";
				}

				const char* scope = "";

				if (state.isGlobal)
				{
					scope = " (all maps)";
				}

				ImGui::BulletText("%s%s: %s (%llu times)", state.name.c_str(), scope, status, state.activations);
			}

			if (ImGui::TreeNode("Recent sounds"))
			{
				for (const std::string& sound : GetRecentSounds())
				{
					ImGui::TextUnformatted(sound.c_str());
				}

				ImGui::TreePop();
			}
		}

		if (ImGui::CollapsingHeader("Timing"))
		{
			if (ImGui::BeginTable("timing", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
			{
				ImGui::TableSetupColumn("Section");
				ImGui::TableSetupColumn("Last ms");
				ImGui::TableSetupColumn("Median");
				ImGui::TableSetupColumn("Peak");
				ImGui::TableSetupColumn("Spikes");
				ImGui::TableHeadersRow();

				for (const SectionTiming& timing : GetProfile())
				{
					ImGui::TableNextRow();
					ImGui::TableNextColumn();
					ImGui::TextUnformatted(timing.name);
					ImGui::TableNextColumn();
					ImGui::Text("%.3f", timing.lastMs);
					ImGui::TableNextColumn();
					ImGui::Text("%.3f", timing.medianMs);
					ImGui::TableNextColumn();
					ImGui::Text("%.3f", timing.peakMs);
					ImGui::TableNextColumn();
					ImGui::Text("%llu (%.2f)", timing.spikes, timing.spikeMs);
				}

				ImGui::EndTable();
			}
		}
	}

	constexpr std::uintptr_t in_mouseActive = 0x146786F6C;

	static int& GameMouseActive()
	{
		return *reinterpret_cast<int*>(Engine::RebaseAddress(in_mouseActive));
	}

	static bool IsRemixChordHeld()
	{
		return hookedWindow && GetForegroundWindow() == GetAncestor(hookedWindow, GA_ROOT)
			&& IsHeld(VK_MENU) && IsHeld('X');
	}

	static void ResetInput()
	{
		inputState.Reset(GameMouseActive(), IsRemixChordHeld());
		SetMenuOwnsInput(false);
		if (ImGui::GetCurrentContext())
		{
			auto& io = ImGui::GetIO();
			io.MouseDrawCursor = false;
			io.ClearEventsQueue();
			io.ClearInputKeys();
			io.ClearInputMouse();
		}
		std::lock_guard lock(queueMutex);
		queue.clear();
	}

	static void DrawSettingsButtons(Core::Config& config)
	{
		if (ImGui::Button(Core::HasMapConfig() ? "Save map settings" : "Save global defaults"))
		{
			Core::SaveConfig(settingsMessage);
		}

		ImGui::SetItemTooltip(Core::HasMapConfig()
			? "Saves a complete profile for this map, including exposure. It is restored after restarting the game."
			: "Saves the global defaults. Use Save for this map to keep a separate, complete map profile.");

		ImGui::SameLine();

		if (ImGui::Button("Reload"))
		{
			Core::ReloadConfig();
			ApplyConfig(Core::GetConfig());
			settingsMessage = Core::HasMapConfig() ? "Reloaded the saved settings for " + Core::GetActiveMap()
				: "Reloaded the global settings from zw3_remix\\remix.ini";
		}

		ImGui::SetItemTooltip("Throws away menu changes since the last save.");

		ImGui::SameLine();

		if (ImGui::Button("Reset all"))
		{
			ImGui::OpenPopup("Reset all settings?");
		}

		ImGui::SetItemTooltip("Every Remix setting back to the built-in defaults.");

		if (ImGui::BeginPopupModal("Reset all settings?", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
		{
			ImGui::TextUnformatted("Every Remix setting goes back to the built-in defaults.\n"
								   "Nothing is saved until you press Save.");

			if (ImGui::Button("Reset"))
			{
				Core::ResetAllSettings(config);
				ApplyConfig(config);
				settingsMessage = "All settings reset to defaults (not saved yet)";
				ImGui::CloseCurrentPopup();
			}

			ImGui::SameLine();

			if (ImGui::Button("Cancel"))
			{
				ImGui::CloseCurrentPopup();
			}

			ImGui::EndPopup();
		}

		const std::string& mapName = Core::GetActiveMap();

		if (!mapName.empty() && Core::HasMapConfig())
		{
			ImGui::SameLine();

			if (ImGui::Button("Use global on this map"))
			{
				Core::ForgetMapConfig(settingsMessage);
				ApplyConfig(Core::GetConfig());
			}

			ImGui::SetItemTooltip("Deletes this map's own settings file; the map goes back to the global settings.");
			ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.5f, 1.0f), "Settings for %s (Save writes zw3_remix\\maps\\%s.ini)",
				mapName.c_str(), mapName.c_str());
		}
		else if (!mapName.empty())
		{
			ImGui::SameLine();

			if (ImGui::Button("Save for this map"))
			{
				Core::SaveMapConfig(settingsMessage);
			}

			ImGui::SetItemTooltip("Saves every current setting for this map, including values equal to the global defaults."
				" The complete profile is restored each time the map loads, including after restarting the game.");
			ImGui::TextDisabled("Global settings on %s (Save writes zw3_remix\\remix.ini)", mapName.c_str());
		}

		if (Core::HasUnsavedChanges())
		{
			ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f), "Unsaved changes -- Save keeps them for next launch");
		}

		if (!settingsMessage.empty())
		{
			ImGui::TextWrapped("%s", settingsMessage.c_str());
		}

		ImGui::Separator();
	}

	static void DrawWindow()
	{
		Core::Config& config = Core::MutableConfig();
		CaptureConfig(config);

		static Core::MenuWindow savedWindow{};
		static bool hasReadWindow = false;

		if (!hasReadWindow)
		{
			hasReadWindow = true;
			const ImVec2 display = ImGui::GetIO().DisplaySize;

			if (!Core::TryReadMenuWindow(savedWindow))
			{
				savedWindow = { 60.0f, 60.0f, 720.0f, 700.0f };
			}

			// A window saved on a bigger screen still has to fit this one.
			savedWindow.width = std::min(savedWindow.width, std::max(display.x, 200.0f));
			savedWindow.height = std::min(savedWindow.height, std::max(display.y, 200.0f));
			savedWindow.x = std::clamp(savedWindow.x, 0.0f, std::max(display.x - savedWindow.width, 0.0f));
			savedWindow.y = std::clamp(savedWindow.y, 0.0f, std::max(display.y - savedWindow.height, 0.0f));

			ImGui::SetNextWindowPos(ImVec2(savedWindow.x, savedWindow.y));
			ImGui::SetNextWindowSize(ImVec2(savedWindow.width, savedWindow.height));
		}

		ImGui::Begin("zw3 RTX Remix (INSERT)");

		DrawSettingsButtons(config);

		if (ImGui::BeginTabBar("tabs"))
		{
			if (ImGui::BeginTabItem("Lighting"))
			{
				DrawLightingTab();
				ImGui::EndTabItem();
			}

			if (ImGui::BeginTabItem("Exposure"))
			{
				DrawExposureTab();
				ImGui::EndTabItem();
			}

			if (ImGui::BeginTabItem("Atmosphere"))
			{
				DrawAtmosphereTab();
				ImGui::EndTabItem();
			}

			if (ImGui::BeginTabItem("Effects"))
			{
				DrawEffectsTab();
				ImGui::EndTabItem();
			}

			if (ImGui::BeginTabItem("Materials"))
			{
				DrawMaterialsTab();
				ImGui::EndTabItem();
			}

			if (ImGui::BeginTabItem("Quality"))
			{
				DrawQualityTab();
				ImGui::EndTabItem();
			}

			if (ImGui::BeginTabItem("Weapons"))
			{
				DrawWeaponsTab();
				ImGui::EndTabItem();
			}

			if (ImGui::BeginTabItem("Map"))
			{
				ImGui::SeparatorText("Automatic look");
				DrawAutoLookSection();
				DrawRemixTab();
				ImGui::SeparatorText("Photo mode");
				DrawPhotoSection();
				ImGui::EndTabItem();
			}

			if (ImGui::BeginTabItem("Status"))
			{
				DrawStatusTab();
				ImGui::EndTabItem();
			}
			ImGui::EndTabBar();
		}

		// Written once a move or resize is let go, so a drag doesn't rewrite the file every frame.
		if (!ImGui::IsWindowCollapsed() && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
		{
			const ImVec2 position = ImGui::GetWindowPos();
			const ImVec2 size = ImGui::GetWindowSize();
			const Core::MenuWindow current{ position.x, position.y, size.x, size.y };

			if (std::fabs(current.x - savedWindow.x) >= 1.0f || std::fabs(current.y - savedWindow.y) >= 1.0f
				|| std::fabs(current.width - savedWindow.width) >= 1.0f || std::fabs(current.height - savedWindow.height) >= 1.0f)
			{
				savedWindow = current;
				Core::WriteMenuWindow(current);
			}
		}

		ImGui::End();
	}

	static bool Attach(IDirect3DDevice9* device, HWND window)
	{
		if (!device || !window)
		{
			return false;
		}

		IMGUI_CHECKVERSION();
		ImGui::CreateContext();

		ImGuiIO& io = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.LogFilename = nullptr;

		ImGui::StyleColorsDark();

		if (!ImGui_ImplWin32_Init(window))
		{
			LogError() << "remix: ImGui_ImplWin32_Init failed, no menu";
			ImGui::DestroyContext();
			return false;
		}

		if (!ImGui_ImplDX9_Init(device))
		{
			LogError() << "remix: ImGui_ImplDX9_Init failed, no menu";
			ImGui_ImplWin32_Shutdown();
			ImGui::DestroyContext();
			return false;
		}

		if (!HookWindow(window))
		{
			LogWarn() << "remix: no input hook, the menu will draw but not respond";
		}

		deviceIdentity = device;
		isReady = true;

		Log() << "remix: menu ready, INSERT toggles it";

		return true;
	}

	void Render(IDirect3DDevice9* device, HWND window)
	{
		static bool hasFailed = false;
		if (inputResetRequested.exchange(false)) ResetInput();

		if (!isReady && !hasFailed && !Attach(device, window))
		{
			hasFailed = true;
		}

		if (!isReady || device != deviceIdentity)
		{
			ResetInput();
			return;
		}

		DrainInput();
		PollKeyboard();

		ImGui_ImplDX9_NewFrame();
		ImGui_ImplWin32_NewFrame();
		ImGui::NewFrame();

		const float startupOpacity = GetSceneStartupOpacity();
		if (startupOpacity > 0.0f)
		{
			ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0.0f, 0.0f), ImGui::GetIO().DisplaySize,
				IM_COL32(0, 0, 0, static_cast<int>(startupOpacity * 255.0f)));
		}

		if (ImGui::IsKeyPressed(ImGuiKey_Insert, false))
		{
			inputState.overlayOpen = !inputState.overlayOpen;
		}

		// Remix Plus reports its menu, which it can also open by itself (the first-use guide). Stock Remix can't, so
		// Alt+X presses are counted there.
		std::optional<bool> reportedMenuOpen;
		if (const remixapi_Interface* api = IsRemixPlus() ? GetReadyApi() : nullptr; api && api->GetUIState)
		{
			reportedMenuOpen = api->GetUIState() != REMIXAPI_UI_STATE_NONE;
		}
		inputState.UpdateRemixChord(IsRemixChordHeld(), reportedMenuOpen);

		if (inputState.overlayOpen)
		{
			DrawWindow();
		}

		float labelCamera[3];

		if (isLabellingLights && TryGetCameraOrigin(labelCamera))
		{
			constexpr std::size_t maxLabelledLights = 24;
			DrawLightLabels(CollectNearbyLights(labelCamera, maxLabelledLights));
		}

		SetMenuOwnsInput(inputState.overlayOpen);
		inputState.ApplyMouse(GameMouseActive());

		ImGui::GetIO().MouseDrawCursor = inputState.overlayOpen;

		ImGui::EndFrame();
		ImGui::Render();

		if (SUCCEEDED(Device::BeginOwnScene(device)))
		{
			ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
			device->EndScene();
		}
	}

	void OnDeviceLost()
	{
		ResetInput();
		if (isReady)
		{
			ImGui_ImplDX9_InvalidateDeviceObjects();
		}
	}

	void RequestInputReset()
	{
		// Engine lifecycle callbacks can run outside the render thread.
		inputResetRequested.store(true);
	}

	bool IsOpen()
	{
		return inputState.overlayOpen;
	}
}
