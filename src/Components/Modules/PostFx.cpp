#include "STDInclude.hpp"

#include "PostFx.hpp"
#include "PostFxPass.hpp"
#include "Command.hpp"
#include "Dedicated.hpp"
#include "Events.hpp"
#include "FileSystem.hpp"
#include "Logger.hpp"
#include "Renderer.hpp"
#include "RendererCamera.hpp"
#include "RendererDepthBias.hpp"
#include "RendererMaterials.hpp"
#include "RendererModelDepth.hpp"
#include "RendererQuality.hpp"
#include "RendererSceneCopy.hpp"
#include "RendererSceneDepth.hpp"
#include "RendererScenePass.hpp"
#include "RendererShadowSampler.hpp"
#include "RendererUpgrades.hpp"
#include "Scheduler.hpp"
#include "Remix/Iw4.hpp"
#include "Remix/Remix.hpp"

namespace Components
{
	Dvar::Var PostFx::r_postFx;
	Dvar::Var PostFx::r_postFx_antialiasing;
	Dvar::Var PostFx::r_postFx_bloomStrength;
	Dvar::Var PostFx::r_postFx_bloomThreshold;
	Dvar::Var PostFx::r_postFx_sharpen;
	Dvar::Var PostFx::r_postFx_contrast;
	Dvar::Var PostFx::r_postFx_clarity;
	Dvar::Var PostFx::r_postFx_calm;
	Dvar::Var PostFx::r_postFx_reflections;
	Dvar::Var PostFx::r_postFx_saturation;
	Dvar::Var PostFx::r_postFx_splitTone;
	Dvar::Var PostFx::r_postFx_grain;
	Dvar::Var PostFx::r_postFx_vignetteStrength;
	Dvar::Var PostFx::r_postFx_lut;
	Dvar::Var PostFx::r_postFx_ssao;
	Dvar::Var PostFx::r_postFx_ssaoRadius;
	Dvar::Var PostFx::r_postFx_contactShadows;
	Dvar::Var PostFx::r_postFx_godRays;
	Dvar::Var PostFx::r_postFx_fog;
	Dvar::Var PostFx::r_postFx_fogHeight;

	// Only the thread that draws the frame touches these
	static PostFxPass pass;
	static unsigned int frame = 0;
	static bool isFrameProcessed = false;
	static bool isFailureReported = false;
	// Whether this frame's scene got its shade before the smoke
	static bool isShaded = false;

	// The ground the fog lies on follows the ground the player walks on, slowly enough for a jump or
	// a flight of stairs not to pull it along
	static float fogGround = 0.0f;
	static constexpr float eyeAboveGround = 60.0f;
	static constexpr float fogFollow = 0.01f;
	static constexpr float fogJump = 400.0f;

	// Set by postfx_info, answered by the next frame
	static std::atomic_bool isInfoWanted = false;

	static std::mutex lutMutex;
	static std::shared_ptr<const PostFxLut> currentLut;

	void PostFx::LoadLut(const std::string& mapName)
	{
		std::shared_ptr<const PostFxLut> lut;

		for (const auto& name : { mapName, "default"s })
		{
			if (name.empty())
			{
				continue;
			}

			const auto path = std::format("postfx/{}.cube", name);
			FileSystem::File file(path);

			if (!file.Exists())
			{
				continue;
			}

			if (auto parsed = PostFxLut::Parse(file.GetBuffer()))
			{
				Logger::Print("postfx: grading with {} ({} steps)\n", path, parsed->size);
				lut = std::make_shared<const PostFxLut>(std::move(*parsed));
				break;
			}

			Logger::Warning("postfx: {} is not a 3D LUT of 2 to 64 steps with a range from 0 to 1\n", path);
		}

		std::lock_guard lock(lutMutex);
		currentLut = std::move(lut);
	}

	bool PostFx::IsDepthWanted()
	{
		return RendererUpgrades::IsOn() && r_postFx.Get<bool>()
			&& (r_postFx_calm.Get<bool>() || r_postFx_reflections.Get<float>() > 0.0f || r_postFx_ssao.Get<float>() > 0.0f || r_postFx_contactShadows.Get<float>() > 0.0f || r_postFx_godRays.Get<float>() > 0.0f || r_postFx_fog.Get<float>() > 0.0f);
	}

	template <typename T>
	static T ReadAt(const std::uint8_t* base, const std::size_t offset)
	{
		T value;
		std::memcpy(&value, base + offset, sizeof(value));
		return value;
	}

	// Where the sun is on the screen and which colour it has
	static void FindSun(const std::array<float, 16>& axes, PostFxPass::View& view)
	{
		namespace Iw4 = Remix::Iw4;

		const auto* const data = RendererScenePass::BackEndData();
		const auto* const world = Utils::Hook::Get<Game::GfxWorld*>(RendererDepthBias::worldAddress);

		if (!data || !world)
		{
			return;
		}

		const auto sun = ReadAt<std::array<float, 3>>(data, Iw4::backEndSunDirection);
		const float length = std::sqrt(sun[0] * sun[0] + sun[1] * sun[1] + sun[2] * sun[2]);

		// A map without a sun has no direction
		if (!(length > 0.001f))
		{
			return;
		}

		float seen[3];

		for (int axis = 0; axis < 3; ++axis)
		{
			seen[axis] = (sun[0] * axes[axis] + sun[1] * axes[4 + axis] + sun[2] * axes[8 + axis]) / length;
		}

		if (seen[2] < 0.05f)
		{
			return;
		}

		view.sun[0] = 0.5f + 0.5f * seen[0] / (seen[2] * view.tangentX);
		view.sun[1] = 0.5f - 0.5f * seen[1] / (seen[2] * view.tangentY);

		// Shafts still reach in from a sun just outside of the picture
		const float outside = std::max(std::fabs(view.sun[0] - 0.5f), std::fabs(view.sun[1] - 0.5f)) - 0.5f;
		view.sunVisibility = std::clamp(1.0f - outside / 0.5f, 0.0f, 1.0f);

		if (world->lastSunPrimaryLightIndex >= 1)
		{
			const auto color = ReadAt<std::array<float, 3>>(data, Iw4::backEndPrimaryLights + Iw4::gfxLightStride + Iw4::gfxLightColor);
			const float peak = std::max({ color[0], color[1], color[2] });

			if (peak > 0.001f)
			{
				for (int channel = 0; channel < 3; ++channel)
				{
					view.sunColor[channel] = std::clamp(color[channel] / peak, 0.0f, 1.0f);
				}
			}
		}
	}

	// The depth of the scene and what is needed to find places in it
	static PostFxPass::View ReadLens(const std::uint8_t* viewInfo)
	{
		PostFxPass::View view;
		const auto projection = ReadAt<std::array<float, 16>>(viewInfo, Remix::Iw4::viewParmsProjection);

		if (projection[0] > 0.01f && projection[5] > 0.01f)
		{
			view.depth = RendererSceneDepth::Texture(viewInfo);
			view.tangentX = 1.0f / projection[0];
			view.tangentY = 1.0f / projection[5];
		}

		return view;
	}

	static PostFxPass::View ReadView(const std::uint8_t* viewInfo)
	{
		namespace Iw4 = Remix::Iw4;

		auto view = ReadLens(viewInfo);

		if (!view.depth)
		{
			return view;
		}

		const auto axes = ReadAt<std::array<float, 16>>(viewInfo, Iw4::viewParmsView);
		const auto origin = ReadAt<std::array<float, 3>>(viewInfo, Iw4::viewParmsOrigin);
		std::copy_n(axes.data() + 8, 3, view.up);

		const float ground = origin[2] - eyeAboveGround;
		fogGround = std::fabs(ground - fogGround) > fogJump ? ground : fogGround + (ground - fogGround) * fogFollow;
		view.eyeHeight = origin[2] - fogGround;

		FindSun(axes, view);

		if (RendererCamera::hasPrevious)
		{
			const auto parts = RendererCamera::ToPrevious([](const std::array<float, 3>& seen) { return RendererCamera::current.TurnBack(seen); });

			for (std::size_t row = 0; row < 3; ++row)
			{
				for (std::size_t column = 0; column < 4; ++column)
				{
					view.previous[row][column] = parts[column][row];
				}
			}

			view.hasPrevious = true;
			view.models = RendererModelDepth::Texture();
			view.shift[0] = RendererCamera::shift[0];
			view.shift[1] = -RendererCamera::shift[1];
		}

		return view;
	}

	// Before the scene is drawn: hands the last frame's reflections to the shaders of the floors
	static void BeginView()
	{
		isShaded = false;

		IDirect3DDevice9* const device = *Game::dx_device;
		auto* const reflections = RendererCamera::hasPrevious && PostFx::AreReflectionsWanted() ? pass.Reflections() : nullptr;

		if (!device || !reflections)
		{
			RendererMaterials::floorReflections = nullptr;
			return;
		}

		const auto parts = RendererCamera::ToPrevious([](const std::array<float, 3>& place) { return place; });
		float constants[4][4];

		for (std::size_t n = 0; n < 4; ++n)
		{
			constants[n][0] = 0.5f * (parts[n][0] + parts[n][2]);
			constants[n][1] = 0.5f * (parts[n][2] - parts[n][1]);
			constants[n][2] = 0.0f;
			constants[n][3] = parts[n][2];
		}

		device->SetPixelShaderConstantF(FloorReflection::firstConstant, &constants[0][0], 4);
		RendererMaterials::floorReflections = reflections;
	}

	// Slow, it waits for the GPU
	static std::string DescribeDepth(IDirect3DDevice9* device, IDirect3DTexture9* texture)
	{
		IDirect3DSurface9* source = nullptr;
		IDirect3DSurface9* copy = nullptr;
		D3DSURFACE_DESC desc{};
		D3DLOCKED_RECT locked{};
		std::string text = "none";

		if (!texture || FAILED(texture->GetSurfaceLevel(0, &source)))
		{
			return text;
		}

		source->GetDesc(&desc);

		if (desc.Format == D3DFMT_R32F
			&& SUCCEEDED(device->CreateOffscreenPlainSurface(desc.Width, desc.Height, desc.Format, D3DPOOL_SYSTEMMEM, &copy, nullptr))
			&& SUCCEEDED(device->GetRenderTargetData(source, copy)) && SUCCEEDED(copy->LockRect(&locked, nullptr, D3DLOCK_READONLY)))
		{
			const auto at = [&](const UINT x, const UINT y)
			{
				return reinterpret_cast<const float*>(static_cast<const std::uint8_t*>(locked.pBits) + static_cast<std::size_t>(y) * locked.Pitch)[x];
			};

			float lowest = at(0, 0), highest = lowest;
			std::size_t empty = 0;

			for (UINT y = 0; y < desc.Height; ++y)
			{
				for (UINT x = 0; x < desc.Width; ++x)
				{
					const float depth = at(x, y);
					lowest = std::min(lowest, depth);
					highest = std::max(highest, depth);
					empty += depth <= 0.001f;
				}
			}

			text = std::format("{}x{}, {:.3f} to {:.3f}, top {:.3f}, middle {:.3f}, bottom {:.3f}, {}% empty", desc.Width, desc.Height, lowest, highest,
				at(desc.Width / 2, 4), at(desc.Width / 2, desc.Height / 2), at(desc.Width / 2, desc.Height - 4), empty * 100 / (static_cast<std::size_t>(desc.Width) * desc.Height));
			copy->UnlockRect();
		}
		else
		{
			text = std::format("not readable, format {}", static_cast<int>(desc.Format));
		}

		if (copy)
		{
			copy->Release();
		}

		source->Release();
		return text;
	}

	bool PostFx::IsCalmWanted()
	{
		return RendererUpgrades::IsOn() && r_postFx.Get<bool>() && r_postFx_calm.Get<bool>();
	}

	// The light quality goes without
	bool PostFx::AreReflectionsWanted()
	{
		return RendererUpgrades::IsOn() && r_postFx.Get<bool>() && r_postFx_reflections.Get<float>() > 0.0f && !RendererQuality::IsLight();
	}

	PostFxPass::Settings PostFx::ReadSettings()
	{
		return PostFxPass::Settings
		{
			.isAntialiased = r_postFx_antialiasing.Get<bool>(),
			.isLight = RendererQuality::IsLight(),
			.bloom = r_postFx_bloomStrength.Get<float>(),
			.bloomThreshold = r_postFx_bloomThreshold.Get<float>(),
			.sharpen = r_postFx_sharpen.Get<float>(),
			.contrast = r_postFx_contrast.Get<float>(),
			.clarity = r_postFx_clarity.Get<float>(),
			.saturation = r_postFx_saturation.Get<float>(),
			.splitTone = r_postFx_splitTone.Get<float>(),
			.grain = r_postFx_grain.Get<float>(),
			.vignette = r_postFx_vignetteStrength.Get<float>(),
			.lut = r_postFx_lut.Get<float>(),
			.isCalm = IsCalmWanted(),
			.reflections = AreReflectionsWanted() ? r_postFx_reflections.Get<float>() : 0.0f,
			.occlusion = r_postFx_ssao.Get<float>(),
			.contact = r_postFx_contactShadows.Get<float>(),
			.occlusionRadius = r_postFx_ssaoRadius.Get<float>(),
			.shafts = r_postFx_godRays.Get<float>(),
			.fog = r_postFx_fog.Get<float>(),
			.fogHeight = r_postFx_fogHeight.Get<float>(),
		};
	}

	// Before the first smoke, fog or fire of the frame
	void PostFx::ShadeBeforeEffects()
	{
		// One try a frame. Without effects, or when it does not work out here, DrawBefore2D does it.
		const auto* const viewInfo = std::exchange(RendererCamera::openView, nullptr);

		if (!viewInfo || !RendererUpgrades::IsOn() || !r_postFx.Get<bool>() || Renderer::IsDeviceRecoveryActive())
		{
			return;
		}

		IDirect3DDevice9* const device = *Game::dx_device;
		isShaded = pass.Shade(device, ReadSettings(), ReadLens(viewInfo));

		if (isShaded)
		{
			RendererShadowSampler::Resync(device);
		}
	}

	void PostFx::DrawBefore2D(const std::uint8_t* viewInfo)
	{
		RendererCamera::openView = nullptr;

		const auto viewCount = RendererScenePass::ViewCount();

		if (viewCount == 0 || !RendererUpgrades::IsOn() || !r_postFx.Get<bool>())
		{
			pass.Forget();
			return;
		}

		// The pass covers the whole target, a second view in the frame must not grade it twice
		if (viewCount > 1 && isFrameProcessed)
		{
			return;
		}

		IDirect3DDevice9* const device = *Game::dx_device;

		if (!device || Renderer::IsDeviceRecoveryActive())
		{
			return;
		}

		auto settings = ReadSettings();

		// Smoke and fog lie over the shade already
		if (isShaded)
		{
			settings.occlusion = settings.contact = 0.0f;
		}

		const auto view = ReadView(viewInfo);

		if (isInfoWanted)
		{
			Logger::Print("postfx: depth {}\n", DescribeDepth(device, view.depth));
			Logger::Print("postfx: view {:.3f} x {:.3f}, up {:.2f} {:.2f} {:.2f}, eye {:.0f} above the fog, sun at {:.2f} {:.2f}, visible {:.2f}, colour {:.2f} {:.2f} {:.2f}\n",
				view.tangentX, view.tangentY, view.up[0], view.up[1], view.up[2], view.eyeHeight, view.sun[0], view.sun[1], view.sunVisibility, view.sunColor[0], view.sunColor[1], view.sunColor[2]);
		}

		const bool isInfoShown = isInfoWanted.exchange(false);

		if (isInfoShown)
		{
			Logger::Print("postfx: last camera {}, picture shifted by {:.2f} {:.2f} pixels, {} floors reflect, eye at {:.0f} {:.0f} {:.0f}\n", RendererCamera::hasPrevious ? "known" : "unknown",
				RendererCamera::shift[0], RendererCamera::shift[1], RendererMaterials::floorReflections ? "shiny" : "no",
				RendererCamera::current.origin[0], RendererCamera::current.origin[1], RendererCamera::current.origin[2]);
		}

		std::shared_ptr<const PostFxLut> lut;

		{
			std::lock_guard lock(lutMutex);
			lut = currentLut;
		}

		isFrameProcessed = pass.Draw(device, settings, lut, ++frame, view);
		RendererShadowSampler::Resync(device);

		if (pass.HasFailed() && !isFailureReported)
		{
			isFailureReported = true;
			Logger::Warning("postfx: could not create the passes for this resolution, the picture stays as it is\n");
		}
	}

	void PostFx::RegisterDvars()
	{
		r_postFx = Dvar::Register("r_postFx", true, Game::DVAR_ARCHIVE, "Post process the 3D view (antialiasing, bloom, sharpening, grading, grain)");
		r_postFx_antialiasing = Dvar::Register("r_postFx_antialiasing", true, Game::DVAR_ARCHIVE, "Smooth jagged edges");
		r_postFx_bloomStrength = Dvar::Register("r_postFx_bloomStrength", 0.2f, 0.0f, 2.0f, Game::DVAR_ARCHIVE, "Glow around bright spots");
		r_postFx_bloomThreshold = Dvar::Register("r_postFx_bloomThreshold", 0.7f, 0.0f, 1.0f, Game::DVAR_ARCHIVE, "Brightness from which a spot glows");
		r_postFx_sharpen = Dvar::Register("r_postFx_sharpen", 0.5f, 0.0f, 1.0f, Game::DVAR_ARCHIVE, "Bring out fine detail");
		r_postFx_contrast = Dvar::Register("r_postFx_contrast", 0.15f, 0.0f, 1.0f, Game::DVAR_ARCHIVE, "Lift everything above the shadows, which stay as they are");
		r_postFx_clarity = Dvar::Register("r_postFx_clarity", 0.6f, 0.0f, 2.0f, Game::DVAR_ARCHIVE, "Contrast between things and what is around them, against a hazy picture");
		r_postFx_calm = Dvar::Register("r_postFx_calm", true, Game::DVAR_ARCHIVE, "Put several frames together, against flickering fences, wires and edges");
		r_postFx_reflections = Dvar::Register("r_postFx_reflections", 1.0f, 0.0f, 1.0f, Game::DVAR_ARCHIVE, "Shiny floors mirror what stands on them. Not in the light quality");
		r_postFx_saturation = Dvar::Register("r_postFx_saturation", 0.1f, -1.0f, 1.0f, Game::DVAR_ARCHIVE, "Add or take away colour, muted colours first");
		r_postFx_splitTone = Dvar::Register("r_postFx_splitTone", 0.5f, 0.0f, 2.0f, Game::DVAR_ARCHIVE, "Cool shadows against warm highlights");
		r_postFx_grain = Dvar::Register("r_postFx_grain", 0.03f, 0.0f, 0.5f, Game::DVAR_ARCHIVE, "Film grain");
		r_postFx_vignetteStrength = Dvar::Register("r_postFx_vignetteStrength", 0.0f, 0.0f, 1.0f, Game::DVAR_ARCHIVE, "Darken the corners");
		r_postFx_lut = Dvar::Register("r_postFx_lut", 1.0f, 0.0f, 1.0f, Game::DVAR_ARCHIVE, "Strength of the LUT in postfx/<map>.cube or postfx/default.cube");
		r_postFx_ssao = Dvar::Register("r_postFx_ssao", 0.6f, 0.0f, 1.0f, Game::DVAR_ARCHIVE, "Shade corners and the ground under things (ambient occlusion)");
		r_postFx_ssaoRadius = Dvar::Register("r_postFx_ssaoRadius", 40.0f, 4.0f, 200.0f, Game::DVAR_ARCHIVE, "How far that shade reaches, in game units");
		r_postFx_contactShadows = Dvar::Register("r_postFx_contactShadows", 0.6f, 0.0f, 1.0f, Game::DVAR_ARCHIVE, "Fine shadows where feet and things touch the ground");
		r_postFx_godRays = Dvar::Register("r_postFx_godRays", 0.25f, 0.0f, 2.0f, Game::DVAR_ARCHIVE, "Light shafts around the sun");
		r_postFx_fog = Dvar::Register("r_postFx_fog", 0.0f, 0.0f, 1.0f, Game::DVAR_ARCHIVE, "Thickest the fog over the ground gets, for maps without fog of their own");
		r_postFx_fogHeight = Dvar::Register("r_postFx_fogHeight", 40.0f, 5.0f, 1000.0f, Game::DVAR_ARCHIVE, "Height in which that fog thins out, in game units");
	}

	PostFx::PostFx()
	{
		if (Dedicated::IsEnabled() || Remix::Remix::IsActive())
		{
			return;
		}

		if (!RendererScenePass::Add(DrawBefore2D))
		{
			Logger::Error("postfx: RB_Draw3D does not read as expected, no post processing\n");
			return;
		}

		if (!RendererSceneDepth::Install(IsDepthWanted))
		{
			Logger::Error("postfx: the choice of the depth pass differs, no ambient occlusion, light shafts or fog\n");
		}

		if (!RendererCamera::Install(IsCalmWanted, BeginView))
		{
			Logger::Error("postfx: the start of a view differs, no calmer picture and no reflecting floors\n");
		}

		if (!RendererModelDepth::Install(IsCalmWanted))
		{
			Logger::Error("postfx: the depth pass differs, things that move are washed out a little\n");
		}

		RendererSceneCopy::onEffects = ShadeBeforeEffects;

		Events::OnDvarInit([]
		{
			RegisterDvars();
		});

		Renderer::OnBackendFrame([](IDirect3DDevice9*)
		{
			isFrameProcessed = false;
		});

		// the device drops its render targets, shaders and state blocks
		Renderer::OnDeviceRecoveryBegin([]
		{
			pass.Release();
			RendererModelDepth::Release();
			RendererMaterials::floorReflections = nullptr;
			isFailureReported = false;
		});

		Events::OnCGameInit([]
		{
			LoadLut(Dvar::Var("mapname").Get<std::string>());
		});

		Command::Add("postfx_info", []
		{
			isInfoWanted = true;
		});

		Command::Add("postfx_reload", []
		{
			LoadLut(Game::CL_IsCgameInitialized(0) ? Dvar::Var("mapname").Get<std::string>() : std::string{});
		});
	}
}
