#pragma once

#include "Dvar.hpp"

namespace Components
{
	// BO2's revive post pass, which its afterlife vision turns on: the edges of the 3D scene
	// blend toward a blurred, desaturated copy through the original edge mask. The pass runs
	// after the lit 3D view, right before the view's 2D commands, as BO2 runs it before its HUD.
	class ReviveFx : public Component
	{
	public:
		ReviveFx();

	private:
		static Dvar::Var r_reviveFX_enable;
		static Dvar::Var r_reviveFX_edgeColorTemp;
		static Dvar::Var r_reviveFX_edgeSaturation;
		static Dvar::Var r_reviveFX_edgeMaskAdjust;
		static Dvar::Var r_reviveFX_edgeAmount;
		static Dvar::Var r_reviveFX_blendTime;

		static void RegisterDvars();
		static void TrackMask();
		static void DrawBefore2D();
		static void RB_DrawView2D_Hk(void* viewInfo);
	};
}
