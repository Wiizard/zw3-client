#include "Components/Modules/Remix/SkyMaterialPolicy.hpp"

#include <iostream>
#include <stdexcept>

int main()
{
	using Components::Remix::IsSkyTextureMaterial;
	try
	{
		if (IsSkyTextureMaterial("wc/zm_asylum_sh_wall_n02", "wc_l_sm_r0c0n0s0", 2)
			|| IsSkyTextureMaterial("wc/metal_wall", "wc_l_sm_r0c0", 2)
			|| IsSkyTextureMaterial("wc/plain_panel", "wc_unlit_replace", 2)
			|| IsSkyTextureMaterial("mc/mtl_motion_tracker_screen", "mc_unlit_replace_lin_ua", 2)
			|| IsSkyTextureMaterial("wc/sky_sign", "wc_l_sm_r0c0", 2))
		{
			throw std::runtime_error("Solid geometry or a screen was incorrectly tagged as sky");
		}

		if (!IsSkyTextureMaterial("wc/sky_factory", "wc_sky", 2)
			|| !IsSkyTextureMaterial("wc/sky", "sky", 2)
			|| !IsSkyTextureMaterial("mc/backlot_skydome", "mc_unlit_replace", 2)
			|| !IsSkyTextureMaterial("wc/panorama", "wc_unlit_replace", 2)
			|| !IsSkyTextureMaterial("wc/bg_facades_city", "wc_unlit_replace", 1))
		{
			throw std::runtime_error("An actual sky or converted background lost its sky classification");
		}

		using Components::Remix::IsConvertedSkyMaterial;

		if (!IsConvertedSkyMaterial("wc/sky_day", "smc_t6_env2_bo1sky_6e7a51ede2cf50f706656c85a8f47048")
			|| !IsConvertedSkyMaterial("mc/factory", "wc_t7_sky_rgbm") || IsConvertedSkyMaterial("mc/wall", "wc_t7_sky_lit")
			|| IsConvertedSkyMaterial("generated/_10n_23n", "wc_t6_lit_r0c0n0s0_sm")
			|| IsConvertedSkyMaterial("wc/skylight_glass", "smc_t6_env2_glass_12"))
		{
			throw std::runtime_error("The sky box of a converted map lost its sky classification or a wall gained it");
		}

		using Components::Remix::IsPackedLightTechniqueSet;

		if (!Components::Remix::IsVertexLitModelMaterial("mlv/mtl_p6_zm_tm_wood_floor")
			|| Components::Remix::IsVertexLitModelMaterial("mc/mtl_p6_zm_tm_wood_floor"))
		{
			throw std::runtime_error("Models with baked light in their vertex colours were not told apart from tinted models");
		}

		if (!Components::Remix::IsWindModelTechniqueSet("mc_t6_lit_t0c0n0s0_sac_wind_1a2b_sm")
			|| Components::Remix::IsWindModelTechniqueSet("mc_t6_lit_t0c0n0s0_sm"))
		{
			throw std::runtime_error("Tree canopies with wind groups in their vertex colours were not told apart from tinted models");
		}

		if (!Components::Remix::IsReflectionPassMaterial("generated/_12n_208_266__sac_t6_layer0_reflection")
			|| Components::Remix::IsReflectionPassMaterial("generated/_12n_208_266__sac_t6_layer0"))
		{
			throw std::runtime_error("The reflection pass of a converted wall was not told apart from the wall itself");
		}

		if (!Components::Remix::IsMoonSpriteMaterial("smc_t5/mp_zombie_cod5_prototype/material/gfx_fxt_moon_zombie_prototype")
			|| Components::Remix::IsMoonSpriteMaterial("smc_t5/mp_zombie_moon/material/gfx_fxt_smk_gen"))
		{
			throw std::runtime_error("The moon sprite was not told apart from smoke");
		}

		if (!IsPackedLightTechniqueSet("smc_t6/mp_zombie_town/lighting/b0_world_sm")
			|| IsPackedLightTechniqueSet("wc_t6_unlit_multiply_lin") || IsPackedLightTechniqueSet("wc_t6_lit_r0c0n0s0_sm"))
		{
			throw std::runtime_error("Packed light in the vertex colours of converted walls was not told apart from a tint");
		}

		std::cout << "Remix sky: Factory walls retain occlusion; sky shaders and converted skydomes remain supported\n";
		return 0;
	}
	catch (const std::exception& error)
	{
		std::cerr << error.what() << '\n';
		return 1;
	}
}
