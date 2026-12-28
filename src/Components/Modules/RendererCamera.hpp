#pragma once

#include "RendererScenePass.hpp"
#include "Remix/Iw4.hpp"

// The camera of the view being drawn and of the one before it, and a small shift of the picture that
// is different in every frame, for the passes that put several frames together
namespace Components::RendererCamera
{
	// RB_DrawView leaves through this jump for a view that is drawn the usual way
	constexpr std::uintptr_t RB_StandardDrawCommandsJump = 0x140073997;
	constexpr std::uintptr_t RB_StandardDrawCommands = 0x140073580;
	constexpr std::size_t viewParmsViewProjection = 0x80;
	constexpr std::size_t viewParmsInverseViewProjection = 0xC0;

	// The camera of another player or of another place has nothing to do with the last picture
	constexpr float farthestStep = 150.0f;

	struct Camera
	{
		std::array<float, 16> view{};
		std::array<float, 3> origin{};
		float scaleX = 0.0f, scaleY = 0.0f;
		bool isKnown = false;

		// Right, up and forward of a place in the world, seen from the eye
		[[nodiscard]] std::array<float, 3> Turn(const std::array<float, 3>& place) const
		{
			std::array<float, 3> seen{};

			for (std::size_t axis = 0; axis < 3; ++axis)
			{
				seen[axis] = place[0] * this->view[axis] + place[1] * this->view[4 + axis] + place[2] * this->view[8 + axis];
			}

			return seen;
		}

		[[nodiscard]] std::array<float, 3> TurnBack(const std::array<float, 3>& seen) const
		{
			std::array<float, 3> place{};

			for (std::size_t axis = 0; axis < 3; ++axis)
			{
				place[axis] = seen[0] * this->view[axis * 4] + seen[1] * this->view[axis * 4 + 1] + seen[2] * this->view[axis * 4 + 2];
			}

			return place;
		}
	};

	// Only the thread that draws the frame touches these
	inline Camera current, previous;
	inline bool hasPrevious = false;
	inline const std::uint8_t* openView = nullptr; // While the scene of the only view is being drawn
	inline unsigned int shiftIndex = 0;
	inline float shift[2] = {}; // In pixels

	using Predicate = bool(*)();
	using Callback = void(*)();

	inline Utils::Hook hook;
	inline Predicate isShiftWanted = nullptr;
	inline Callback onBegin = nullptr;

	// Where a place, given as three numbers relative to the eye, was on the last picture: x, y and w before the division.
	// Each of the first three belongs to one of the numbers, the last is added.
	template <typename F>
	std::array<std::array<float, 3>, 4> ToPrevious(F&& toWorld)
	{
		const auto project = [&](const std::array<float, 3>& given)
		{
			auto place = toWorld(given);
			for (std::size_t axis = 0; axis < 3; ++axis) place[axis] += current.origin[axis] - previous.origin[axis];
			const auto seen = previous.Turn(place);
			return std::array{ seen[0] * previous.scaleX, seen[1] * previous.scaleY, seen[2] };
		};

		std::array<std::array<float, 3>, 4> parts;
		parts[3] = project({ 0.0f, 0.0f, 0.0f });

		for (std::size_t n = 0; n < 3; ++n)
		{
			std::array<float, 3> one{};
			one[n] = 1.0f;
			parts[n] = project(one);
			for (std::size_t axis = 0; axis < 3; ++axis) parts[n][axis] -= parts[3][axis];
		}

		return parts;
	}

	inline float Halton(unsigned int index, const unsigned int base)
	{
		float value = 0.0f, part = 1.0f;

		for (; index; index /= base)
		{
			part /= static_cast<float>(base);
			value += part * static_cast<float>(index % base);
		}

		return value;
	}

	// Moves the picture by less than a pixel. Every matrix the engine derives comes from these three.
	inline void Shift(std::uint8_t* viewInfo, const float x, const float y)
	{
		for (const auto offset : { Remix::Iw4::viewParmsProjection, viewParmsViewProjection })
		{
			auto* const matrix = reinterpret_cast<float*>(viewInfo + offset);

			for (std::size_t row = 0; row < 4; ++row)
			{
				matrix[row * 4] += x * matrix[row * 4 + 3];
				matrix[row * 4 + 1] += y * matrix[row * 4 + 3];
			}
		}

		auto* const inverse = reinterpret_cast<float*>(viewInfo + viewParmsInverseViewProjection);

		for (std::size_t column = 0; column < 4; ++column)
		{
			inverse[12 + column] -= x * inverse[column] + y * inverse[4 + column];
		}
	}

	inline void Begin(std::uint8_t* viewInfo)
	{
		int viewType = 0;
		std::memcpy(&viewType, viewInfo + Remix::Iw4::viewInfoViewType, sizeof(viewType));

		previous = current;
		current = {};
		hasPrevious = false;
		openView = nullptr;
		shift[0] = shift[1] = 0.0f;

		if (viewType != Remix::Iw4::viewTypeScene || RendererScenePass::ViewCount() != 1)
		{
			onBegin();
			return;
		}

		const auto* const projection = reinterpret_cast<const float*>(viewInfo + Remix::Iw4::viewParmsProjection);
		std::memcpy(current.view.data(), viewInfo + Remix::Iw4::viewParmsView, sizeof(current.view));
		std::memcpy(current.origin.data(), viewInfo + Remix::Iw4::viewParmsOrigin, sizeof(current.origin));
		current.scaleX = projection[0];
		current.scaleY = projection[5];
		current.isKnown = current.scaleX > 0.01f && current.scaleY > 0.01f;

		float step = 0.0f;
		for (std::size_t axis = 0; axis < 3; ++axis) step = std::max(step, std::fabs(current.origin[axis] - previous.origin[axis]));
		hasPrevious = current.isKnown && previous.isKnown && step < farthestStep;
		openView = current.isKnown ? viewInfo : nullptr;

		if (current.isKnown && isShiftWanted())
		{
			shiftIndex = shiftIndex % 8 + 1;
			shift[0] = Halton(shiftIndex, 2) - 0.5f;
			shift[1] = Halton(shiftIndex, 3) - 0.5f;
			Shift(viewInfo, shift[0] * 2.0f / static_cast<float>(Renderer::Width()), shift[1] * 2.0f / static_cast<float>(Renderer::Height()));
		}

		onBegin();
	}

	inline void Draw(std::uint8_t* viewInfo)
	{
		Begin(viewInfo);
		reinterpret_cast<void(*)(std::uint8_t*)>(Utils::Hook::Rebase(RB_StandardDrawCommands))(viewInfo);
	}

	inline bool Install(const Predicate predicate, const Callback callback)
	{
		isShiftWanted = predicate;
		onBegin = callback;

		return Utils::Hook::BranchesTo(RB_StandardDrawCommandsJump, RB_StandardDrawCommands, HOOK_JUMP)
			&& hook.Initialize(RB_StandardDrawCommandsJump, reinterpret_cast<void*>(Draw), HOOK_JUMP)->Install()->IsInstalled();
	}
}
