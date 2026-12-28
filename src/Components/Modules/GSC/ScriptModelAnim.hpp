#pragma once

namespace Components::GSC
{
	// Script models play one xanim at a time (scriptModelPlayAnim). The stock
	// client rebuilt the model's anim tree on every change, so the pose snapped
	// from one anim to the next. This blends the old anim out and the new one in
	// (0.2 s by default, like SP's setAnim), and adds GetAnimTime(<anim name>).
	class ScriptModelAnim : public Component
	{
	public:
		ScriptModelAnim();
	};
}
