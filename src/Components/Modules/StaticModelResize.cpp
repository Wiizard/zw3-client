#include "STDInclude.hpp"

#include "StaticModelResize.hpp"
#include "ClipMap.hpp"
#include "Command.hpp"
#include "Dedicated.hpp"
#include "Events.hpp"
#include "GSC/Script.hpp"
#include "Logger.hpp"
#include "Scheduler.hpp"
#include "ServerCommands.hpp"

namespace Components
{
	using namespace ClipMap;

	constexpr std::uintptr_t rendererWorldAddress = 0x148CCC7A0;
	constexpr std::uintptr_t R_FlushStaticModelCache = 0x14003C7F0;
	constexpr std::uint8_t flushStart[] = { 0x48, 0x83, 0x3D };

	constexpr int resizeServerCommand = 22;

	// a hit spot lies on the model, the trace leaves it a little in front
	constexpr float hitMargin = 4.0f;
	// buildings and rocks keep their size, there would be a hole in the map
	constexpr float maxHalfSize = 160.0f;
	constexpr float sameOrigin = 1.0f;
	constexpr float minScale = 0.01f;
	constexpr float maxScale = 64.0f;

	struct ResizedModel
	{
		unsigned int index;
		float stockScale;
		float from;
		float to;
		std::chrono::steady_clock::time_point start;
		float seconds;
		float current;
	};

	// touched by the main thread only
	static Game::GfxWorld* resizedWorld = nullptr;
	static std::vector<ResizedModel> resizedModels;
	static std::atomic_bool isClearRequested = false;

	static Game::GfxWorld* RendererWorld()
	{
		return Utils::Hook::Get<Game::GfxWorld*>(rendererWorldAddress);
	}

	static bool Contains(const Game::Bounds& bounds, const float* spot)
	{
		for (int axis = 0; axis < 3; ++axis)
		{
			if (std::abs(spot[axis] - bounds.midPoint[axis]) > bounds.halfSize[axis] + hitMargin)
			{
				return false;
			}
		}

		return true;
	}

	static float Volume(const Game::Bounds& bounds)
	{
		return (bounds.halfSize[0] + 1.0f) * (bounds.halfSize[1] + 1.0f) * (bounds.halfSize[2] + 1.0f);
	}

	static bool IsSmallEnough(const Game::Bounds& bounds)
	{
		return bounds.halfSize[0] <= maxHalfSize && bounds.halfSize[1] <= maxHalfSize && bounds.halfSize[2] <= maxHalfSize;
	}

	// The collision map is loaded on every server, so it decides which model was hit. A model
	// without collision of its own is only found where the renderer's world is loaded too.
	static bool FindHitModel(const float* spot, float* origin, int* number)
	{
		const auto count = Utils::Hook::Get<unsigned int>(cm_numStaticModels);
		const auto* const models = Utils::Hook::Get<const Game::cStaticModel_s*>(cm_staticModelList);
		float best = std::numeric_limits<float>::max();

		for (unsigned int i = 0; models && i < count; ++i)
		{
			const auto& model = models[i];

			if (Contains(model.absBounds, spot) && Volume(model.absBounds) < best && IsSmallEnough(model.absBounds))
			{
				best = Volume(model.absBounds);
				std::memcpy(origin, model.origin, sizeof(model.origin));
				*number = static_cast<int>(i);
			}
		}

		if (best < std::numeric_limits<float>::max())
		{
			return true;
		}

		if (Dedicated::IsEnabled())
		{
			return false;
		}

		const auto* const world = RendererWorld();

		if (!world || !world->dpvs.smodelInsts || !world->dpvs.smodelDrawInsts)
		{
			return false;
		}

		for (unsigned int i = 0; i < world->dpvs.smodelCount; ++i)
		{
			const auto& bounds = world->dpvs.smodelInsts[i].bounds;

			if (Contains(bounds, spot) && Volume(bounds) < best && IsSmallEnough(bounds))
			{
				best = Volume(bounds);
				std::memcpy(origin, world->dpvs.smodelDrawInsts[i].placement.origin, sizeof(float[3]));
				*number = static_cast<int>(count + i);
			}
		}

		return best < std::numeric_limits<float>::max();
	}

	static void GScr_ResizeStaticModel()
	{
		const auto numParams = Game::Scr_GetNumParam();

		if (numParams < 2 || numParams > 3)
		{
			GSC::Script::Scr_Error("ResizeStaticModel: Usage resizeStaticModel(<position>, <factor>, [time])");
			return;
		}

		float spot[3]{};
		Game::Scr_GetVector(0, spot);

		const auto factor = Game::Scr_GetFloat(1);
		const auto seconds = numParams == 3 ? Game::Scr_GetFloat(2) : 0.0f;

		if (!std::isfinite(factor) || factor < minScale || factor > maxScale)
		{
			GSC::Script::Scr_ParamError(1, "ResizeStaticModel: factor must be between 0.01 and 64.0");
			return;
		}

		if (!std::isfinite(seconds))
		{
			GSC::Script::Scr_ParamError(2, "ResizeStaticModel: time must be finite");
			return;
		}

		float origin[3]{};
		int number = -1;

		if (FindHitModel(spot, origin, &number))
		{
			Game::SV_GameSendServerCommand(-1, Game::SV_CMD_RELIABLE, Utils::String::Format("{:c} resizeStaticModel {} {} {} {} {}",
				resizeServerCommand, origin[0], origin[1], origin[2], factor, seconds));
		}

		Game::Scr_AddInt(number);
	}

	static void SetScales(const std::vector<std::pair<unsigned int, float>>& scales)
	{
		if (scales.empty())
		{
			return;
		}

		// the vertices of near static models are cached in world space
		Game::R_SyncRenderThread();
		Game::R_WaitWorkerCmds();

		for (const auto& [index, scale] : scales)
		{
			resizedWorld->dpvs.smodelDrawInsts[index].placement.scale = scale;
		}

		reinterpret_cast<void(*)()>(Utils::Hook::Rebase(R_FlushStaticModelCache))();
	}

	static void ClearResizedModels()
	{
		// a restarted map keeps its world
		if (!resizedModels.empty() && resizedWorld && RendererWorld() == resizedWorld)
		{
			std::vector<std::pair<unsigned int, float>> scales;

			for (const auto& model : resizedModels)
			{
				scales.emplace_back(model.index, model.stockScale);
			}

			SetScales(scales);
		}

		resizedModels.clear();
		resizedWorld = nullptr;
	}

	static void UpdateResizedModels()
	{
		if (isClearRequested.exchange(false))
		{
			ClearResizedModels();
		}

		if (resizedModels.empty())
		{
			return;
		}

		if (RendererWorld() != resizedWorld)
		{
			resizedModels.clear();
			resizedWorld = nullptr;
			return;
		}

		const auto now = std::chrono::steady_clock::now();
		std::vector<std::pair<unsigned int, float>> scales;

		for (auto& model : resizedModels)
		{
			const auto elapsed = std::chrono::duration<float>(now - model.start).count();
			const auto progress = model.seconds > 0.0f ? std::clamp(elapsed / model.seconds, 0.0f, 1.0f) : 1.0f;
			const auto factor = progress >= 1.0f ? model.to : model.from + (model.to - model.from) * progress;

			if (factor != model.current)
			{
				model.current = factor;
				scales.emplace_back(model.index, model.stockScale * factor);
			}
		}

		SetScales(scales);

		std::erase_if(resizedModels, [](const ResizedModel& model)
		{
			return model.current == 1.0f && model.to == 1.0f;
		});
	}

	static bool OnResizeCommand(const Command::Params* params)
	{
		if (params->Size() < 7 || std::string_view(params->Get(1)) != "resizeStaticModel")
		{
			return false;
		}

		float values[5]{};

		for (int i = 0; i < 5; ++i)
		{
			values[i] = static_cast<float>(std::atof(params->Get(i + 2)));

			if (!std::isfinite(values[i]))
			{
				return true;
			}
		}

		auto* const world = RendererWorld();

		if (!world || !world->dpvs.smodelDrawInsts || values[3] < minScale || values[3] > maxScale)
		{
			return true;
		}

		if (world != resizedWorld)
		{
			resizedModels.clear();
			resizedWorld = world;
		}

		// a prop made of several models has them all at one origin
		for (unsigned int i = 0; i < world->dpvs.smodelCount; ++i)
		{
			const auto* const origin = world->dpvs.smodelDrawInsts[i].placement.origin;

			if (std::abs(origin[0] - values[0]) > sameOrigin || std::abs(origin[1] - values[1]) > sameOrigin || std::abs(origin[2] - values[2]) > sameOrigin)
			{
				continue;
			}

			auto record = std::ranges::find(resizedModels, i, &ResizedModel::index);

			if (record == resizedModels.end())
			{
				resizedModels.push_back({ .index = i, .stockScale = world->dpvs.smodelDrawInsts[i].placement.scale, .from = 1.0f, .to = 1.0f, .start = {}, .seconds = 0.0f, .current = 1.0f });
				record = std::prev(resizedModels.end());
			}

			record->from = record->current;
			record->to = values[3];
			record->start = std::chrono::steady_clock::now();
			record->seconds = values[4];
		}

		return true;
	}

	StaticModelResize::StaticModelResize()
	{
		GSC::Script::AddFunction("resizeStaticModel", GScr_ResizeStaticModel);

		if (Dedicated::IsEnabled())
		{
			return;
		}

		if (!Utils::Hook::MatchesBytes(R_FlushStaticModelCache, flushStart, sizeof(flushStart)))
		{
			Logger::Error("staticmodelresize: 0x{:X} does not read as expected, static models keep their size\n", R_FlushStaticModelCache);
			return;
		}

		ServerCommands::OnCommand(resizeServerCommand, OnResizeCommand);
		Scheduler::Loop(UpdateResizedModels, Scheduler::Pipeline::MAIN);

		Events::OnVMShutdown([]
		{
			isClearRequested = true;
		});

		Events::OnCLDisconnected([]([[maybe_unused]] bool wasConnected)
		{
			ClearResizedModels();
		});
	}
}
