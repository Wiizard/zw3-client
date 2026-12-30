#pragma once

#include "Camera.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <unordered_map>
#include <unordered_set>

namespace Components::Menu::BackdropData
{
	// Dead Ops Arcade behind the menus: the mode's own view from above, over a
	// crew holding off a horde (Actors::SetLineup (false)). Knows nothing about
	// the engine, like the rest of BackdropData.

	// The original's map. The mode belongs to it whatever the lobby says.
	inline constexpr string_view arcade_map = "mp_zombietron";

	// The game's camera (zw/utility/deadops.gsc, cameraLoop()) looks 75 degrees
	// down from 673 units away. A little closer here: nobody has to see what
	// comes, and the crew should read between the menus.
	inline constexpr float arcade_pitch = 75.0f;
	inline constexpr float arcade_distance = 600.0f;
	inline constexpr float arcade_nearest = 90.0f;
	inline constexpr float arcade_fov = 60.0f;
	inline constexpr float arcade_widest_fov = 90.0f;

	// How far from the middle of the scene the crew runs around.
	inline constexpr float arcade_roam = 160.0f;

	struct arcade_arena
	{
		vec3 center;
		vec3 start; // Where the game spawns the players, so always on the floor.
	};

	// The ten arenas, from setupArenas() in deadops.gsc.
	inline constexpr array<arcade_arena, 10> arcade_arenas{{
		{{-7926, -2838, -88}, {-8023, -3240, -88}}, // island
		{{-224, -976, -54}, {-237, -1130, -51}},    // town
		{{-3181, -5651, -41}, {-3172, -5855, -44}}, // prison
		{{-2976, -440, 0}, {-3009, -603, -20}},     // temple
		{{-2686, -2598, 0}, {-2693, -2818, -3}},    // factory
		{{-8149, 1445, 15}, {-8188, 1356, 30}},     // rooftop
		{{-260, -3981, 150}, {-230, -4195, 93}},    // street
		{{4011, 1088, -66}, {3869, 951, -69}},      // bunker
		{{-2552, 1544, -8}, {-2496, 1467, -28}},    // snow
		{{-328, 1020, -48}, {-174, 774, -66}},      // jungle
	}};

	inline const arcade_arena& pick_arcade_arena(std::uint64_t seed) noexcept
	{
		// Mixed (splitmix64), so consecutive seeds don't walk through the list.
		seed += 0x9E3779B97F4A7C15ull;
		seed = (seed ^ (seed >> 30)) * 0xBF58476D1CE4E5B9ull;
		seed = (seed ^ (seed >> 27)) * 0x94D049BB133111EBull;
		seed ^= seed >> 31;
		return arcade_arenas[seed % arcade_arenas.size()];
	}

	// Where the crew fights and where the camera hangs over it.
	struct arcade_shot
	{
		vec3 place{};
		float distance = arcade_distance;
		float pitch = arcade_pitch;
		float yaw = 0;
	};

	// What the camera looks at above the floor, and where it hangs for that.
	inline vec3 arcade_subject(const vec3& floor) noexcept
	{
		return {floor[0], floor[1], floor[2] + 45.0f};
	}

	inline vec3 arcade_eye(const vec3& subject, float distance, float pitch, float yaw) noexcept
	{
		const vec3 forward = angles_to_axis({pitch, yaw, 0.0f})[0];
		return {subject[0] - forward[0] * distance, subject[1] - forward[1] * distance, subject[2] - forward[2] * distance};
	}

	// Wider the closer the camera has to be, so as much of the fight stays in
	// the picture as is possible without bending it out of shape.
	inline float arcade_fov_at(float distance) noexcept
	{
		constexpr float half = 3.14159265f / 360.0f;
		const float wanted = std::tan(arcade_fov * half) * arcade_distance / std::max(distance, 1.0f);
		return std::clamp(std::atan(wanted) / half, arcade_fov, arcade_widest_fov);
	}

	// The view of the crew from above, seconds into the scene: the game's, with
	// a slow drift so that it doesn't look like a still.
	inline view arcade_view(const vec3& focus, const arcade_shot& shot, float distance, float aspect, double seconds) noexcept
	{
		const auto wave = [seconds](double rate) { return static_cast<float>(std::sin(seconds * rate)); };
		const float pitch = shot.pitch + 1.2f * wave(0.11), yaw = shot.yaw + 3.0f * wave(0.08);

		view v{};
		v.axis = angles_to_axis({pitch, yaw, 0.0f});
		v.fov = tangents(arcade_fov_at(distance), aspect);
		v.origin = arcade_eye(arcade_subject(focus), distance, pitch, yaw);
		return v;
	}

	// The places of a waypoint file (scriptdata/wp_<map>, rows "id,x,y,z,child,...;")
	// and which of them a zombie walks between.
	struct arcade_waypoint
	{
		vec3 origin{};
		vector<int> links;
	};

	inline void read_waypoints(string_view text, std::unordered_map<int, arcade_waypoint>& places)
	{
		while (!text.empty())
		{
			const auto end = text.find(';');
			const string row(text.substr(0, end));
			text = end == string_view::npos ? string_view{} : text.substr(end + 1);

			vector<float> values;
			for (const char* p = row.c_str(); *p;)
			{
				char* stop = nullptr;
				const float value = std::strtof(p, &stop);
				if (stop == p || !std::isfinite(value) || std::abs(value) >= 1000000.0f) break;
				values.push_back(value);
				if (*stop != ',') break;
				p = stop + 1;
			}
			if (values.size() < 4) continue;
			arcade_waypoint& place = places[static_cast<int>(values[0])];
			place.origin = {values[1], values[2], values[3]};
			for (std::size_t i = 4; i < values.size(); ++i) place.links.push_back(static_cast<int>(values[i]));
		}
	}

	// The waypoints with room for an arena, by the game's own measure
	// (measurePlace() in deadops.gsc): enough others close by, and enough a zombie
	// can walk in from. Not a cupboard, nor a stray one outside the map.
	inline vector<vec3> arena_places(const std::unordered_map<int, arcade_waypoint>& waypoints)
	{
		vector<int> order;
		for (const auto& [id, place] : waypoints) order.push_back(id);
		std::sort(order.begin(), order.end());

		vector<vec3> places;
		for (const int seed : order)
		{
			const vec3& middle = waypoints.at(seed).origin;
			vector<int> nodes{seed};
			std::unordered_set<int> seen{seed};
			int close = 0;
			for (std::size_t i = 0; i < nodes.size() && (nodes.size() < 12 || close < 5) && i < 80; ++i)
			{
				const arcade_waypoint& from = waypoints.at(nodes[i]);
				if (std::hypot(from.origin[0] - middle[0], from.origin[1] - middle[1]) < 420.0f) ++close;
				for (const int link : from.links)
				{
					const auto to = waypoints.find(link);
					if (to == waypoints.end() || seen.contains(link)) continue;
					const vec3& o = to->second.origin;
					if (std::hypot(o[0] - middle[0], o[1] - middle[1]) > 1000.0f || std::abs(o[2] - middle[2]) > 150.0f) continue;
					seen.insert(link);
					nodes.push_back(link);
				}
			}
			if (nodes.size() >= 12 && close >= 5) places.push_back(middle);
		}
		return places;
	}

	// What a map draws, for rays: its collision doesn't tell where a room ends,
	// converted maps have ceilings one can shoot through.
	class arcade_geometry
	{
	public:
		enum class face { none, front, back, sky };
		struct result { float fraction = 1.0f; face seen = face::none; };

		struct triangle
		{
			vec3 a, ab, ac;
			bool sky;
		};

		void add(const vec3& a, const vec3& b, const vec3& c, bool sky)
		{
			triangles_.push_back({a, {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, {c[0] - a[0], c[1] - a[1], c[2] - a[2]}, sky});
		}

		bool empty() const { return triangles_.empty(); }
		std::size_t size() const { return triangles_.size(); }

		// Sort the triangles into columns. Once after the last add().
		void build()
		{
			low_ = {1e9f, 1e9f};
			array<float, 2> high{-1e9f, -1e9f};
			for (const triangle& t : triangles_)
				for (std::size_t k = 0; k < 2; ++k)
				{
					low_[k] = std::min({low_[k], t.a[k], t.a[k] + t.ab[k], t.a[k] + t.ac[k]});
					high[k] = std::max({high[k], t.a[k], t.a[k] + t.ab[k], t.a[k] + t.ac[k]});
				}
			if (triangles_.empty()) return;
			size_ = std::max({128.0f, (high[0] - low_[0]) / 400.0f, (high[1] - low_[1]) / 400.0f});
			for (std::size_t k = 0; k < 2; ++k) count_[k] = static_cast<int>((high[k] - low_[k]) / size_) + 1;

			first_.assign(static_cast<std::size_t>(count_[0]) * count_[1] + 1, 0);
			const auto each = [this](const triangle& t, const auto& visit)
			{
				int from[2], to[2];
				for (std::size_t k = 0; k < 2; ++k)
				{
					from[k] = cell(k, std::min({t.a[k], t.a[k] + t.ab[k], t.a[k] + t.ac[k]}) - 0.1f);
					to[k] = cell(k, std::max({t.a[k], t.a[k] + t.ab[k], t.a[k] + t.ac[k]}) + 0.1f);
				}
				for (int y = from[1]; y <= to[1]; ++y)
					for (int x = from[0]; x <= to[0]; ++x) visit(static_cast<std::size_t>(y) * count_[0] + x);
			};
			for (const triangle& t : triangles_) each(t, [this](std::size_t c) { ++first_[c + 1]; });
			for (std::size_t c = 1; c < first_.size(); ++c) first_[c] += first_[c - 1];
			items_.assign(first_.back(), 0);
			vector<unsigned int> next(first_.begin(), first_.end() - 1);
			for (std::size_t i = 0; i < triangles_.size(); ++i)
				each(triangles_[i], [&](std::size_t c) { items_[next[c]++] = static_cast<unsigned int>(i); });
		}

		// The first thing drawn on the way, and which side of it.
		result trace(const vec3& from, const vec3& to) const
		{
			result best;
			if (first_.empty()) return best;
			const vec3 way{to[0] - from[0], to[1] - from[1], to[2] - from[2]};

			// Column by column along the ray.
			int at[2], step[2];
			float next[2], each[2];
			for (std::size_t k = 0; k < 2; ++k)
			{
				at[k] = static_cast<int>(std::floor((from[k] - low_[k]) / size_));
				step[k] = way[k] > 0 ? 1 : -1;
				each[k] = std::abs(way[k]) > 1e-4f ? size_ / std::abs(way[k]) : 1e9f;
				const float edge = low_[k] + size_ * static_cast<float>(at[k] + (way[k] > 0 ? 1 : 0));
				next[k] = std::abs(way[k]) > 1e-4f ? (edge - from[k]) / way[k] : 1e9f;
			}
			while (true)
			{
				if (at[0] >= 0 && at[1] >= 0 && at[0] < count_[0] && at[1] < count_[1])
				{
					const std::size_t c = static_cast<std::size_t>(at[1]) * count_[0] + at[0];
					for (unsigned int i = first_[c]; i < first_[c + 1]; ++i) hit(triangles_[items_[i]], from, way, best);
				}
				const std::size_t k = next[0] < next[1] ? 0 : 1;
				if (next[k] > best.fraction || next[k] >= 1.0f) return best;
				at[k] += step[k];
				next[k] += each[k];
			}
		}

		// Only what lies around a place, for the scene once it is chosen.
		arcade_geometry around(const vec3& place, float reach) const
		{
			arcade_geometry some;
			some.flipped = flipped;
			for (const triangle& t : triangles_)
			{
				bool close = true;
				for (std::size_t k = 0; k < 3 && close; ++k)
					close = std::min({t.a[k], t.a[k] + t.ab[k], t.a[k] + t.ac[k]}) < place[k] + reach
						&& std::max({t.a[k], t.a[k] + t.ab[k], t.a[k] + t.ac[k]}) > place[k] - reach;
				if (close) some.triangles_.push_back(t);
			}
			some.build();
			return some;
		}

		// Which way round the front of a triangle is: set by looking at floors.
		bool flipped = false;

	private:
		int cell(std::size_t k, float value) const
		{
			return std::clamp(static_cast<int>((value - low_[k]) / size_), 0, count_[k] - 1);
		}

		void hit(const triangle& t, const vec3& from, const vec3& way, result& best) const
		{
			const auto cross = [](const vec3& a, const vec3& b) { return vec3{a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; };
			const auto dot = [](const vec3& a, const vec3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
			const vec3 p = cross(way, t.ac);
			const float facing = dot(t.ab, p);
			if (std::abs(facing) < 1e-6f) return;
			const vec3 s{from[0] - t.a[0], from[1] - t.a[1], from[2] - t.a[2]};
			const float u = dot(s, p) / facing;
			if (u < -0.0005f || u > 1.0005f) return;
			const vec3 q = cross(s, t.ab);
			const float v = dot(way, q) / facing;
			if (v < -0.0005f || u + v > 1.0005f) return;
			const float f = dot(t.ac, q) / facing;
			if (f <= 0.0f || f >= best.fraction) return;
			best = {f, t.sky ? face::sky : (facing > 0) != flipped ? face::front : face::back};
		}

		vector<triangle> triangles_;
		vector<unsigned int> first_, items_;
		array<float, 2> low_{};
		int count_[2]{};
		float size_ = 128.0f;
	};

	// How much of the picture shows the inside of the map: not the back of a
	// wall, which isn't drawn, so one looks through it, nor nothing at all.
	inline float arcade_inside(const arcade_geometry& drawn, const vec3& eye, float pitch, float yaw, float distance)
	{
		if (drawn.empty()) return 1.0f;
		const axis3 axis = angles_to_axis({pitch, yaw, 0.0f});
		const fov_tangents fov = tangents(arcade_fov_at(distance), 16.0f / 9.0f);
		int good = 0, all = 0;
		for (const float x : {-0.9f, -0.55f, -0.2f, 0.2f, 0.55f, 0.9f})
			for (const float y : {-0.85f, 0.0f, 0.85f})
			{
				vec3 to;
				for (std::size_t k = 0; k < 3; ++k)
					to[k] = eye[k] + 4000.0f * (axis[0][k] + axis[1][k] * x * fov.x + axis[2][k] * y * fov.y);
				if (drawn.trace(eye, to).seen == arcade_geometry::face::front) ++good;
				++all;
			}
		return static_cast<float>(good) / static_cast<float>(all);
	}

	// Find where on a map the mode shows best: headroom for the camera, floor
	// around for the fight, and nothing but the map in the picture. `places` are
	// on the floor, the first is the crew's usual spot, which wins unless another
	// is clearly better. Always returns a shot: under low ceilings the camera
	// comes down and tilts, which keeps it at a distance a view from straight
	// above would not have.
	//
	// clear tells which part of a way is free, as for the scene director, what is
	// drawn included.
	inline arcade_shot plan_arcade_shot(const vector<vec3>& places, const std::function<float(const vec3&, const vec3&)>& clear, const arcade_geometry& drawn = {})
	{
		constexpr std::size_t most = 160, finalists = 20;
		constexpr float yaws[] = {0.0f, 90.0f, 180.0f, 270.0f};
		struct angle { float pitch, worth; };
		constexpr angle angles[] = {{arcade_pitch, 1.0f}, {62.0f, 0.88f}, {50.0f, 0.76f}, {38.0f, 0.62f}, {30.0f, 0.55f}};

		const auto reach = [&clear](const vec3& place, float pitch, float yaw)
		{
			const vec3 subject = arcade_subject(place);
			const float free = arcade_distance * clear(subject, arcade_eye(subject, arcade_distance, pitch, yaw));
			return free >= arcade_distance - 1.0f ? arcade_distance : std::max(0.0f, free - 14.0f);
		};
		const auto inside = [&drawn](const vec3& place, float distance, float pitch, float yaw)
		{
			return arcade_inside(drawn, arcade_eye(arcade_subject(place), distance, pitch, yaw), pitch, yaw, distance);
		};

		struct candidate { arcade_shot shot; float score; };
		vector<candidate> found;
		const std::size_t step = places.size() > most ? (places.size() + most - 1) / most : 1;
		for (std::size_t i = 0; i < places.size(); i += step)
		{
			candidate best{{places[i], 0.0f, arcade_pitch, 0.0f}, -1.0f};
			for (const float yaw : yaws)
			{
				const float free = reach(places[i], arcade_pitch, yaw);
				if (free > best.score) best = {{places[i], free, arcade_pitch, yaw}, free};
				if (free >= arcade_distance) break;
			}
			const float whole = inside(places[i], best.shot.distance, best.shot.pitch, best.shot.yaw);
			best.score *= 0.2f + 0.8f * whole * whole;
			if (i == 0) best.score += 80.0f;
			found.push_back(best);
		}
		if (found.empty()) return {};

		const std::size_t kept = std::min(found.size(), finalists);
		std::stable_sort(found.begin(), found.end(), [](const candidate& a, const candidate& b) { return a.score > b.score; });

		candidate winner{{places.front(), arcade_nearest, arcade_pitch, 0.0f}, -1.0f};
		for (std::size_t i = 0; i < kept; ++i)
		{
			const vec3& place = found[i].shot.place;

			// Floor to run on: how far one gets to every side at chest height.
			float room = 0;
			const vec3 chest = arcade_subject(place);
			for (int side = 0; side < 8; ++side)
			{
				const float a = static_cast<float>(side) * 0.785398f;
				room += clear(chest, {chest[0] + std::cos(a) * 260.0f, chest[1] + std::sin(a) * 260.0f, chest[2]}) / 8.0f;
			}

			for (const auto& [pitch, worth] : angles)
				for (const float yaw : yaws)
				{
					const float free = reach(place, pitch, yaw);
					const float whole = inside(place, free, pitch, yaw);
					float score = (free * worth + 350.0f * room) * (0.1f + 0.9f * whole * whole);
					if (place == places.front()) score += 80.0f;
					if (score > winner.score) winner = {{place, free, pitch, yaw}, score};
				}
		}

		// The camera follows the crew a little: not further away than it can be
		// all the while, or it would be pushed around by every wall.
		arcade_shot& shot = winner.shot;
		const float planned = shot.distance;
		for (int side = 0; side < 8; ++side)
		{
			const float a = static_cast<float>(side) * 0.785398f;
			const vec3 aside{shot.place[0] + std::cos(a) * arcade_roam * 0.5f, shot.place[1] + std::sin(a) * arcade_roam * 0.5f, shot.place[2]};
			if (clear(arcade_subject(shot.place), arcade_subject(aside)) < 0.99f) continue;
			shot.distance = std::min(shot.distance, std::max(planned * 0.65f, reach(aside, shot.pitch, shot.yaw)));
		}
		shot.distance = std::clamp(shot.distance, arcade_nearest, arcade_distance);
		return shot;
	}
}
