#pragma once

#include "RendererDepthBias.hpp"

// The engine only draws the sun's shadow map while a sunlit world surface is on screen. A model lit
// by the sun lost its shadow, and flashed bright, whenever the view turned away from the last of
// them. Counting the sun as visible keeps the shadow map, so the model looks the same in every view.
namespace Components::RendererSunShadow
{
	constexpr std::uintptr_t chooseShadowedLightsCall = 0x140022291;
	constexpr std::uintptr_t R_ChooseShadowedLights = 0x140034320;
	constexpr std::uintptr_t sm_sunEnable = 0x148CC6868;

	inline Utils::Hook hook;

	inline void ChooseShadowedLights(std::uint32_t* visibleLights, void* viewInfo)
	{
		const auto* world = Utils::Hook::Get<Game::GfxWorld*>(RendererDepthBias::worldAddress);
		const auto* enabled = Utils::Hook::Get<Game::dvar_t*>(sm_sunEnable);

		if (world && enabled && enabled->current.enabled)
		{
			for (unsigned int light = 1; light <= world->lastSunPrimaryLightIndex; ++light)
			{
				visibleLights[light >> 5] |= 1u << (light & 31);
			}
		}

		reinterpret_cast<void(*)(std::uint32_t*, void*)>(Utils::Hook::Rebase(R_ChooseShadowedLights))(visibleLights, viewInfo);
	}

	inline bool Install()
	{
		return Utils::Hook::BranchesTo(chooseShadowedLightsCall, R_ChooseShadowedLights, false)
			&& hook.Initialize(chooseShadowedLightsCall, ChooseShadowedLights, HOOK_CALL)->Install()->IsInstalled();
	}
}
