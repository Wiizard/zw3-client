#include "STDInclude.hpp"

#include "Pathfinding.hpp"
#include "PathGraph.hpp"
#include "Script.hpp"
#include "../Events.hpp"

namespace Components::GSC
{
	namespace
	{
		PathGraph::Graph graph;
		std::vector<int> nodes;

		PathGraph::Vec3 GetVector(unsigned int index)
		{
			float value[3]{};
			Game::Scr_GetVector(index, value);
			return { value[0], value[1], value[2] };
		}

		void AddNodeArray(const std::vector<int>& list)
		{
			Game::Scr_MakeArray();
			for (const int node : list)
			{
				Game::Scr_AddInt(node);
				Game::Scr_AddArray();
			}
		}
	}

	Pathfinding::Pathfinding()
	{
		Events::OnVMShutdown([]
		{
			graph.Clear();
		});

		// PathGraphReset(): drops the graph, for a script that uploads it again.
		Script::AddFunction("PathGraphReset", []
		{
			graph.Clear();
		});

		// PathGraphSize(): how many waypoints were uploaded.
		Script::AddFunction("PathGraphSize", []
		{
			Game::Scr_AddInt(graph.Size());
		});

		// PathGraphAddNode(<origin>): the next waypoint, returns its index.
		Script::AddFunction("PathGraphAddNode", []
		{
			if (Game::Scr_GetNumParam() != 1)
			{
				Script::Scr_Error("usage: PathGraphAddNode( <origin> )\n");
				return;
			}

			Game::Scr_AddInt(graph.AddNode(GetVector(0)));
		});

		// PathGraphLink(<from>, <to>): the one-way link from -> to.
		Script::AddFunction("PathGraphLink", []
		{
			if (Game::Scr_GetNumParam() != 2)
			{
				Script::Scr_Error("usage: PathGraphLink( <from>, <to> )\n");
				return;
			}

			Game::Scr_AddBool(graph.Link(Game::Scr_GetInt(0), Game::Scr_GetInt(1)));
		});

		// PathGraphUnlink(<from>, <to>): removes the one-way link from -> to.
		Script::AddFunction("PathGraphUnlink", []
		{
			if (Game::Scr_GetNumParam() != 2)
			{
				Script::Scr_Error("usage: PathGraphUnlink( <from>, <to> )\n");
				return;
			}

			Game::Scr_AddBool(graph.Unlink(Game::Scr_GetInt(0), Game::Scr_GetInt(1)));
		});

		// PathGraphSetTraversal(<from>, <to>): from -> to is a jump, climb or vault (wpt_<map>).
		Script::AddFunction("PathGraphSetTraversal", []
		{
			if (Game::Scr_GetNumParam() != 2)
			{
				Script::Scr_Error("usage: PathGraphSetTraversal( <from>, <to> )\n");
				return;
			}

			graph.SetTraversal(Game::Scr_GetInt(0), Game::Scr_GetInt(1));
		});

		// PathGraphAddWindow(<windowPos>, <entryDirection>, <entryRight>, <entryHalfWidth>):
		// a barricade window, as activateWindows() sets it up on the board.
		Script::AddFunction("PathGraphAddWindow", []
		{
			if (Game::Scr_GetNumParam() != 4)
			{
				Script::Scr_Error("usage: PathGraphAddWindow( <windowPos>, <entryDirection>, <entryRight>, <entryHalfWidth> )\n");
				return;
			}

			graph.AddWindow({ GetVector(0), GetVector(1), GetVector(2), Game::Scr_GetFloat(3) });
		});

		// PathGraphFindPath(<start>, <end>, <windowMode>, <noTraversals>): the waypoint
		// indices from start to end, like astar() in utility.gsc; undefined when a node is
		// not uploaded.
		Script::AddFunction("PathGraphFindPath", []
		{
			if (Game::Scr_GetNumParam() != 4)
			{
				Script::Scr_Error("usage: PathGraphFindPath( <start>, <end>, <windowMode>, <noTraversals> )\n");
				return;
			}

			if (!graph.FindPath(Game::Scr_GetInt(0), Game::Scr_GetInt(1), Game::Scr_GetInt(2), Game::Scr_GetInt(3) != 0, nodes)) return;
			AddNodeArray(nodes);
		});

		// PathGraphNearest(<origin>, <count>): up to count waypoint indices, nearest first.
		Script::AddFunction("PathGraphNearest", []
		{
			if (Game::Scr_GetNumParam() != 2)
			{
				Script::Scr_Error("usage: PathGraphNearest( <origin>, <count> )\n");
				return;
			}

			const int count = Game::Scr_GetInt(1);
			graph.Nearest(GetVector(0), count > 0 ? static_cast<std::size_t>(count) : 0, nodes);
			AddNodeArray(nodes);
		});

		// PathGraphWindowCrossing(<start>, <end>[, <includeEndPlane>]): getWindowCrossing()
		// of utility.gsc over the uploaded windows.
		Script::AddFunction("PathGraphWindowCrossing", []
		{
			const auto numParam = Game::Scr_GetNumParam();
			if (numParam != 2 && numParam != 3)
			{
				Script::Scr_Error("usage: PathGraphWindowCrossing( <start>, <end>[, <includeEndPlane>] )\n");
				return;
			}

			const bool includeEndPlane = numParam != 3 || Game::Scr_GetInt(2) != 0;
			Game::Scr_AddInt(graph.Crossing(GetVector(0), GetVector(1), includeEndPlane));
		});
	}
}
