#include <cassert>
#include <iostream>
#include <queue>
#include <random>
#include "Components/Modules/GSC/PathGraph.hpp"

using namespace Components::GSC::PathGraph;

static void Both(Graph& graph, int a, int b)
{
	assert(graph.Link(a, b));
	assert(graph.Link(b, a));
}

static float Cost(const std::vector<Vec3>& origins, const std::vector<int>& path)
{
	float cost = 0.0f;
	for (std::size_t i = 1; i < path.size(); ++i) cost += Length(Sub(origins[path[i]], origins[path[i - 1]]));
	return cost;
}

// Plain Dijkstra over the same links, to check that A* finds equally short paths.
static float Shortest(const std::vector<Vec3>& origins, const std::vector<std::vector<int>>& links, int start, int end)
{
	std::vector<float> distance(origins.size(), 1e30f);
	using Item = std::pair<float, int>;
	std::priority_queue<Item, std::vector<Item>, std::greater<Item>> queue;
	distance[start] = 0.0f;
	queue.push({ 0.0f, start });
	while (!queue.empty())
	{
		const auto [d, node] = queue.top();
		queue.pop();
		if (d > distance[node]) continue;
		for (const int to : links[node])
		{
			const float next = d + Length(Sub(origins[to], origins[node]));
			if (next < distance[to])
			{
				distance[to] = next;
				queue.push({ next, to });
			}
		}
	}
	return distance[end];
}

int main()
{
	std::vector<int> path;

	{
		// 0 - 1 - 2 - 3 along x, and a detour 0 - 4 - 3 high above
		Graph graph;
		graph.AddNode({ 0, 0, 0 });
		graph.AddNode({ 100, 0, 0 });
		graph.AddNode({ 200, 0, 0 });
		graph.AddNode({ 300, 0, 0 });
		graph.AddNode({ 150, 0, 500 });
		Both(graph, 0, 1);
		Both(graph, 1, 2);
		Both(graph, 2, 3);
		Both(graph, 0, 4);
		Both(graph, 4, 3);
		assert(graph.FindPath(0, 3, 0, false, path));
		assert((path == std::vector<int>{ 0, 1, 2, 3 }));
		assert(graph.FindPath(2, 2, 0, false, path) && (path == std::vector<int>{ 2 }));
		assert(!graph.FindPath(0, 9, 0, false, path));

		// the jump 1 -> 2 is left out for zombies that cannot jump
		graph.SetTraversal(1, 2);
		assert(graph.FindPath(0, 3, 0, true, path));
		assert((path == std::vector<int>{ 0, 4, 3 }));
		assert(graph.FindPath(0, 3, 0, false, path));
		assert((path == std::vector<int>{ 0, 1, 2, 3 }));

		// a closed door: no way at all
		assert(graph.Unlink(0, 1) && graph.Unlink(0, 4));
		assert(graph.FindPath(0, 3, 0, false, path) && (path == std::vector<int>{ 3 }));
		assert(graph.FindPath(0, 3, 1, false, path) && path.empty());
		assert(graph.FindPath(0, 3, 0, true, path) && path.empty());
		assert(graph.FindPath(3, 0, 0, false, path) && (path == std::vector<int>{ 3, 2, 1, 0 }));
		std::cout << "PASS: paths, jumps left out, unlinked doors\n";
	}

	{
		// a window in the plane x = 150 that lets zombies in towards +x
		Graph graph;
		graph.AddNode({ 0, 0, 0 });
		graph.AddNode({ 300, 0, 0 });
		graph.AddNode({ 0, 1000, 0 });
		graph.AddNode({ 300, 1000, 0 });
		Both(graph, 0, 1);
		Both(graph, 0, 2);
		Both(graph, 2, 3);
		Both(graph, 3, 1);
		graph.AddWindow({ { 150, 0, 40 }, { 1, 0, 0 }, { 0, 1, 0 }, 80 });
		assert(graph.Crossing({ 0, 0, 0 }, { 300, 0, 0 }) == 1);
		assert(graph.Crossing({ 300, 0, 0 }, { 0, 0, 0 }) == -1);
		assert(graph.Crossing({ 0, 1000, 0 }, { 300, 1000, 0 }) == 0);
		assert(graph.Crossing({ 0, 0, 0 }, { 150, 0, 0 }) == 1);
		assert(graph.Crossing({ 0, 0, 0 }, { 150, 0, 0 }, false) == 0);
		assert(graph.FindPath(0, 1, 0, false, path) && (path == std::vector<int>{ 0, 1 }));
		assert(graph.FindPath(0, 1, 1, false, path) && (path == std::vector<int>{ 0, 1 }));
		assert(graph.FindPath(0, 1, 2, false, path) && (path == std::vector<int>{ 0, 2, 3, 1 }));
		assert(graph.FindPath(1, 0, 1, false, path) && (path == std::vector<int>{ 1, 3, 2, 0 }));
		std::cout << "PASS: window crossings and window modes\n";
	}

	{
		Graph graph;
		graph.AddNode({ 0, 0, 0 });
		graph.AddNode({ 50, 0, 0 });
		graph.AddNode({ 10, 0, 0 });
		graph.AddNode({ 0, 0, 30 });
		graph.Nearest({ 1, 0, 0 }, 3, path);
		assert((path == std::vector<int>{ 0, 2, 3 }));
		graph.Nearest({ 1, 0, 0 }, 10, path);
		assert(path.size() == 4);
		std::cout << "PASS: nearest waypoints\n";
	}

	{
		// random graphs: A* finds paths as short as Dijkstra, also on repeated searches
		std::mt19937 random(7);
		std::uniform_real_distribution<float> coordinate(-3000.0f, 3000.0f);
		std::uniform_int_distribution<int> pick(0, 799);
		Graph graph;
		std::vector<Vec3> origins;
		std::vector<std::vector<int>> links(800);
		for (int i = 0; i < 800; ++i)
		{
			origins.push_back({ coordinate(random), coordinate(random), coordinate(random) * 0.1f });
			graph.AddNode(origins.back());
		}
		for (int i = 0; i < 2400; ++i)
		{
			const int a = pick(random);
			int best = -1;
			float bestDistance = 1e30f;
			for (int tries = 0; tries < 12; ++tries)
			{
				const int b = pick(random);
				const float d = Length(Sub(origins[a], origins[b]));
				if (b != a && d < bestDistance) best = b, bestDistance = d;
			}
			if (best < 0) continue;
			graph.Link(a, best);
			graph.Link(best, a);
			links[a].push_back(best);
			links[best].push_back(a);
		}
		int reached = 0;
		for (int i = 0; i < 400; ++i)
		{
			const int a = pick(random);
			const int b = pick(random);
			const float expected = Shortest(origins, links, a, b);
			assert(graph.FindPath(a, b, 0, true, path));
			if (expected > 1e29f)
			{
				assert(path.empty());
				continue;
			}
			++reached;
			assert(path.front() == a && path.back() == b);
			assert(std::abs(Cost(origins, path) - expected) < 0.5f);
		}
		assert(reached > 100);
		std::cout << "PASS: " << reached << " random paths as short as Dijkstra's\n";
	}
}
