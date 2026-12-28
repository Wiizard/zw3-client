#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <unordered_set>
#include <vector>

// The zombie waypoint graph of a level, searched in native code. The scripts upload the
// waypoints (level.waypoints), their links, the jump and climb links (wpt_<map>) and the
// barricade windows once, and keep the links in step when a door opens. Path and nearest
// waypoint answers match the script versions in zw\utility\utility.gsc (astar,
// getWindowCrossing): only the order of equally long paths may differ.
namespace Components::GSC::PathGraph
{
	struct Vec3
	{
		float x, y, z;
	};

	inline Vec3 Sub(const Vec3& a, const Vec3& b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
	inline float Dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
	inline float Length(const Vec3& a) { return std::sqrt(Dot(a, a)); }

	// One barricade window: what activateWindows() in mapedits.gsc stores on the board.
	struct Window
	{
		Vec3 pos;
		Vec3 direction;
		Vec3 right;
		float halfWidth;
	};

	// Window path modes of getWindowNavigationMode(): 0 any link, 1 links that do not leave
	// through a window, 2 links that cross no window.
	inline bool CrossingAllowed(int crossing, int mode)
	{
		return mode == 0 || crossing == 0 || (mode == 1 && crossing == 1);
	}

	class Graph
	{
	public:
		void Clear()
		{
			this->origins.clear();
			this->edges.clear();
			this->windows.clear();
			this->traversals.clear();
			this->stamp.clear();
		}

		int Size() const
		{
			return static_cast<int>(this->origins.size());
		}

		bool IsNode(int node) const
		{
			return node >= 0 && node < this->Size();
		}

		int AddNode(const Vec3& origin)
		{
			this->origins.push_back(origin);
			this->edges.emplace_back();
			return this->Size() - 1;
		}

		// Adds the directed link from -> to; false when a node is unknown.
		bool Link(int from, int to)
		{
			if (!this->IsNode(from) || !this->IsNode(to)) return false;

			for (const auto& edge : this->edges[from])
			{
				if (edge.to == to) return true;
			}

			this->edges[from].push_back({ to, Length(Sub(this->origins[to], this->origins[from])), crossingUnknown });
			return true;
		}

		bool Unlink(int from, int to)
		{
			if (!this->IsNode(from)) return false;

			auto& list = this->edges[from];
			list.erase(std::remove_if(list.begin(), list.end(), [to](const Edge& edge) { return edge.to == to; }), list.end());
			return true;
		}

		void SetTraversal(int from, int to)
		{
			this->traversals.insert(Key(from, to));
		}

		bool IsTraversal(int from, int to) const
		{
			return this->traversals.contains(Key(from, to));
		}

		void AddWindow(const Window& window)
		{
			this->windows.push_back(window);

			for (auto& list : this->edges)
			{
				for (auto& edge : list) edge.crossing = crossingUnknown;
			}
		}

		// getWindowCrossing(start, end, includeEndPlane): 1 enters through a window, -1 leaves
		// through one, 0 crosses none.
		int Crossing(const Vec3& start, const Vec3& end, bool includeEndPlane = true) const
		{
			int crossing = 0;

			for (const auto& window : this->windows)
			{
				const float startSide = Dot(Sub(start, window.pos), window.direction);
				const float endSide = Dot(Sub(end, window.pos), window.direction);
				const bool entering = (startSide <= 0.0f && endSide > 0.0f) || (includeEndPlane && startSide < 0.0f && endSide == 0.0f);
				const bool leaving = (startSide >= 0.0f && endSide < 0.0f) || (startSide > 0.0f && endSide == 0.0f);
				if (!entering && !leaving) continue;

				const float fraction = startSide / (startSide - endSide);
				const Vec3 delta = Sub(end, start);
				const Vec3 intersection = { start.x + delta.x * fraction, start.y + delta.y * fraction, start.z + delta.z * fraction };
				const Vec3 offset = Sub(intersection, window.pos);
				if (std::abs(Dot(offset, window.right)) > window.halfWidth || offset.z < -80.0f || offset.z > 160.0f) continue;
				if (leaving) return -1;

				crossing = 1;
			}

			return crossing;
		}

		// The script astar(): the nodes from start to end. Without a way there it gives
		// nothing when a window mode or noTraversals limits the links, otherwise only the end
		// node (as the script did). False when a node is unknown.
		bool FindPath(int start, int end, int mode, bool noTraversals, std::vector<int>& path)
		{
			path.clear();
			if (!this->IsNode(start) || !this->IsNode(end)) return false;

			if (start == end)
			{
				path.push_back(start);
				return true;
			}

			const auto count = this->origins.size();
			if (this->stamp.size() != count)
			{
				this->stamp.assign(count, 0);
				this->closedStamp.assign(count, 0);
				this->distance.assign(count, 0.0f);
				this->previous.assign(count, -1);
				this->search = 0;
			}

			if (++this->search == 0)
			{
				std::fill(this->stamp.begin(), this->stamp.end(), 0);
				std::fill(this->closedStamp.begin(), this->closedStamp.end(), 0);
				this->search = 1;
			}

			const auto& goal = this->origins[end];
			this->heap.clear();
			this->Reach(start, 0.0f, -1);
			this->Push(start, Length(Sub(goal, this->origins[start])));

			while (!this->heap.empty())
			{
				const int node = this->Pop();
				if (this->closedStamp[node] == this->search) continue;
				if (node == end) break;
				this->closedStamp[node] = this->search;

				for (auto& edge : this->edges[node])
				{
					if (this->closedStamp[edge.to] == this->search) continue;

					if (mode != 0)
					{
						if (edge.crossing == crossingUnknown) edge.crossing = static_cast<std::int8_t>(this->Crossing(this->origins[node], this->origins[edge.to]));
						if (!CrossingAllowed(edge.crossing, mode)) continue;
					}

					if (noTraversals && this->IsTraversal(node, edge.to)) continue;

					const float newDistance = this->distance[node] + edge.cost;
					if (this->stamp[edge.to] == this->search && newDistance >= this->distance[edge.to]) continue;

					this->Reach(edge.to, newDistance, node);
					this->Push(edge.to, newDistance + Length(Sub(goal, this->origins[edge.to])));
				}
			}

			if (this->stamp[end] != this->search)
			{
				if (mode == 0 && !noTraversals) path.push_back(end);
				return true;
			}

			for (int node = end; node >= 0; node = this->previous[node]) path.push_back(node);
			std::reverse(path.begin(), path.end());
			return true;
		}

		// Up to count nodes nearest to origin (3D), nearest first.
		void Nearest(const Vec3& origin, std::size_t count, std::vector<int>& nodes) const
		{
			nodes.clear();
			const auto total = this->origins.size();
			count = std::min(count, total);
			if (count == 0) return;

			std::vector<std::pair<float, int>> all;
			all.reserve(total);
			for (std::size_t i = 0; i < total; ++i)
			{
				const Vec3 delta = Sub(this->origins[i], origin);
				all.emplace_back(Dot(delta, delta), static_cast<int>(i));
			}

			std::partial_sort(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(count), all.end());
			for (std::size_t i = 0; i < count; ++i) nodes.push_back(all[i].second);
		}

	private:
		static constexpr std::int8_t crossingUnknown = -2;

		struct Edge
		{
			int to;
			float cost;
			std::int8_t crossing;
		};

		struct Entry
		{
			float score;
			int node;
		};

		static std::uint64_t Key(int from, int to)
		{
			return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(from)) << 32) | static_cast<std::uint32_t>(to);
		}

		void Reach(int node, float newDistance, int from)
		{
			this->stamp[node] = this->search;
			this->distance[node] = newDistance;
			this->previous[node] = from;
		}

		void Push(int node, float score)
		{
			this->heap.push_back({ score, node });
			std::push_heap(this->heap.begin(), this->heap.end(), [](const Entry& a, const Entry& b) { return a.score > b.score; });
		}

		int Pop()
		{
			std::pop_heap(this->heap.begin(), this->heap.end(), [](const Entry& a, const Entry& b) { return a.score > b.score; });
			const int node = this->heap.back().node;
			this->heap.pop_back();
			return node;
		}

		std::vector<Vec3> origins;
		std::vector<std::vector<Edge>> edges;
		std::vector<Window> windows;
		std::unordered_set<std::uint64_t> traversals;

		std::vector<std::uint32_t> stamp;
		std::vector<std::uint32_t> closedStamp;
		std::vector<float> distance;
		std::vector<int> previous;
		std::vector<Entry> heap;
		std::uint32_t search = 0;
	};
}
