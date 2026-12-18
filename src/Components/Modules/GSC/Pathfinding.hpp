#pragma once

namespace Components::GSC
{
	// Native zombie pathfinding: the scripts upload the waypoint graph of the level
	// (PathGraphAddNode, PathGraphLink, ...) and then ask PathGraphFindPath and
	// PathGraphNearest instead of searching 2000+ waypoints in script. The graph is
	// dropped when the script VM shuts down, so every level starts empty.
	class Pathfinding : public Component
	{
	public:
		Pathfinding();
	};
}
