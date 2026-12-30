#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace Components::Remix
{
	// Which of the map's models path tracing needs this frame, out of those the engine left out as hidden, outside of the
	// view or too far. They can only show in light, shadows and reflections, so the near and the large ones do.
	struct ViewCone
	{
		float origin[3] = {};
		float forward[3] = { 1.0f, 0.0f, 0.0f };
		float halfAngle = 3.14159265f;
	};

	// Beyond the corners of the screen, so a shadow does not leave with the model that casts it just outside the view.
	inline constexpr float viewConeMargin = 0.2f;
	// Radius for its distance. In the direction of the view less is enough, there a model can still show through a gap
	// the engine took for closed.
	inline constexpr float largeInView = 0.03f;
	inline constexpr float largeOutsideView = 0.25f;
	// Near, but so small for its distance that its shadow and its light are lost.
	inline constexpr float smallestNear = 0.02f;

	inline float ViewHalfAngle(float projectionX, float projectionY)
	{
		if (projectionX == 0.0f || projectionY == 0.0f)
		{
			return 3.14159265f;
		}

		return std::atan(std::hypot(1.0f / projectionX, 1.0f / projectionY)) + viewConeMargin;
	}

	inline bool IsSphereInView(const ViewCone& view, const float* centre, float radius)
	{
		const float to[3] = { centre[0] - view.origin[0], centre[1] - view.origin[1], centre[2] - view.origin[2] };
		const float distance = std::sqrt(to[0] * to[0] + to[1] * to[1] + to[2] * to[2]);

		if (distance <= radius)
		{
			return true;
		}

		const float along = (to[0] * view.forward[0] + to[1] * view.forward[1] + to[2] * view.forward[2]) / distance;
		return std::acos(std::clamp(along, -1.0f, 1.0f)) - std::asin(radius / distance) <= view.halfAngle;
	}

	inline bool IsPropNeeded(const ViewCone& view, const float* centre, float radius, float reach)
	{
		const float distance = std::sqrt((centre[0] - view.origin[0]) * (centre[0] - view.origin[0])
			+ (centre[1] - view.origin[1]) * (centre[1] - view.origin[1])
			+ (centre[2] - view.origin[2]) * (centre[2] - view.origin[2]));

		if (reach <= 0.0f || radius >= largeOutsideView * distance)
		{
			return true;
		}

		if (distance - radius <= reach)
		{
			return radius >= smallestNear * distance;
		}

		return radius >= largeInView * distance && IsSphereInView(view, centre, radius);
	}

	// The largest model that may still join the shared buffers. Small models come first, they save the most draws for the
	// room they take. Takes the vertices of every placed model and returns the limit in vertices per model.
	inline unsigned LargestSharedModel(std::vector<unsigned> modelVertices, unsigned limit, std::uint64_t room)
	{
		std::sort(modelVertices.begin(), modelVertices.end());
		std::uint64_t used = 0;
		unsigned largest = 0;

		for (std::size_t i = 0; i < modelVertices.size() && modelVertices[i] <= limit;)
		{
			const unsigned size = modelVertices[i];
			std::uint64_t group = 0;

			for (; i < modelVertices.size() && modelVertices[i] == size; ++i)
			{
				group += size;
			}

			if (used + group > room)
			{
				break;
			}

			used += group;
			largest = size;
		}

		return largest;
	}

	inline float BoundsDistance(const float* origin, const float* bounds)
	{
		float squared = 0.0f;

		for (int axis = 0; axis < 3; ++axis)
		{
			const float outside = std::max({ bounds[axis] - origin[axis], 0.0f, origin[axis] - bounds[3 + axis] });
			squared += outside * outside;
		}

		return std::sqrt(squared);
	}

	// A piece of the map holding many small models. Its own size says nothing about theirs. With one of them on the screen
	// every piece in view may hold more.
	inline bool IsPropGroupNeeded(const ViewCone& view, const float* bounds, float reach, bool isOnScreen)
	{
		if (reach <= 0.0f || BoundsDistance(view.origin, bounds) <= reach)
		{
			return true;
		}

		if (!isOnScreen)
		{
			return false;
		}

		float centre[3];
		float radiusSquared = 0.0f;

		for (int axis = 0; axis < 3; ++axis)
		{
			const float half = 0.5f * (bounds[3 + axis] - bounds[axis]);
			centre[axis] = bounds[axis] + half;
			radiusSquared += half * half;
		}

		return IsSphereInView(view, centre, std::sqrt(radiusSquared));
	}
}
