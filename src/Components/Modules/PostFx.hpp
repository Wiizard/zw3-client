#pragma once

#include "Dvar.hpp"
#include "PostFxPass.hpp"

namespace Components
{
	// Brings the finished 3D view closer to a current game: ambient occlusion, light shafts, ground
	// fog, antialiasing, bloom, sharpening, a grade with an optional LUT for each map, and grain. The
	// HUD is drawn over it and stays untouched. RTX Remix has a chain of its own, so none of this
	// runs with it.
	class PostFx : public Component
	{
	public:
		PostFx();

		static bool IsCalmWanted();
		static bool AreReflectionsWanted();

	private:
		static Dvar::Var r_postFx;
		static Dvar::Var r_postFx_antialiasing;
		static Dvar::Var r_postFx_bloomStrength;
		static Dvar::Var r_postFx_bloomThreshold;
		static Dvar::Var r_postFx_sharpen;
		static Dvar::Var r_postFx_contrast;
		static Dvar::Var r_postFx_clarity;
		static Dvar::Var r_postFx_calm;
		static Dvar::Var r_postFx_reflections;
		static Dvar::Var r_postFx_saturation;
		static Dvar::Var r_postFx_splitTone;
		static Dvar::Var r_postFx_grain;
		static Dvar::Var r_postFx_vignetteStrength;
		static Dvar::Var r_postFx_lut;
		static Dvar::Var r_postFx_ssao;
		static Dvar::Var r_postFx_ssaoRadius;
		static Dvar::Var r_postFx_contactShadows;
		static Dvar::Var r_postFx_godRays;
		static Dvar::Var r_postFx_fog;
		static Dvar::Var r_postFx_fogHeight;

		static void RegisterDvars();
		static void LoadLut(const std::string& mapName);
		static bool IsDepthWanted();
		static PostFxPass::Settings ReadSettings();
		static void ShadeBeforeEffects();
		static void DrawBefore2D(const std::uint8_t* viewInfo);
	};
}
