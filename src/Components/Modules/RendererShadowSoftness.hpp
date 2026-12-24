#pragma once

// Softens the edges of the sun's and the lamps' shadows. The game's shaders read a shadow map at four
// points around the pixel, a rotated square, and the engine hands them the distances. The stock ones
// reach half a texel, which leaves hard steps, and finer shadow maps make them harder still. Farther
// apart, the four filtered reads blend into one wider, even edge at no cost.
namespace Components::RendererShadowSoftness
{
	// Copies the sun's distances into a view, right after they were worked out
	constexpr std::uintptr_t copyViewCall = 0x140021A81;
	constexpr std::uintptr_t R_CopyViewParms = 0x140020FB0;
	constexpr std::uintptr_t sunPixelAdjust = 0x148C89360;

	// Adds a shadowed lamp to the frame and works out its distances
	constexpr std::uintptr_t addSpotCall = 0x140034928;
	constexpr std::uintptr_t R_AddSpotShadow = 0x140061C40;
	constexpr std::uintptr_t frontEndData = 0x148C28500;
	constexpr std::size_t light_spotShadow = 0x38;
	constexpr std::size_t spotShadowStride = 0x1E0;
	constexpr std::size_t frontEndData_spotPixelAdjust = 0x423B4;
	constexpr std::uint32_t maxSpotShadows = 4;

	// Beyond this many times the stock distance the four reads come apart into four shadows
	constexpr float widest = 4.0f;

	inline Utils::Hook hooks[2];
	inline Dvar::Var sm_softness;

	// The distances count in texels. The width on the ground is meant to stay whatever a map's size is
	inline float Factor()
	{
		if (!RendererUpgrades::IsOn() || !sm_softness.IsValid())
		{
			return 1.0f;
		}

		return std::clamp(sm_softness.Get<float>() * static_cast<float>(RendererShadowSize::scale), 1.0f, widest);
	}

	inline void Widen(float* const distances)
	{
		const float factor = Factor();

		for (int i = 0; i < 4; ++i)
		{
			distances[i] *= factor;
		}
	}

	inline void CopyViewParms(void* view, void* scene, void* parms, int flags)
	{
		Widen(reinterpret_cast<float*>(Utils::Hook::Rebase(sunPixelAdjust)));
		reinterpret_cast<void(*)(void*, void*, void*, int)>(Utils::Hook::Rebase(R_CopyViewParms))(view, scene, parms, flags);
	}

	inline void AddSpotShadow(void* scene, std::uint8_t* light, std::uint32_t lightIndex, float fade)
	{
		reinterpret_cast<void(*)(void*, std::uint8_t*, std::uint32_t, float)>(Utils::Hook::Rebase(R_AddSpotShadow))(scene, light, lightIndex, fade);

		const auto index = *reinterpret_cast<const std::uint32_t*>(light + light_spotShadow);
		auto* const data = Utils::Hook::Get<std::uint8_t*>(frontEndData);

		if (data && index < maxSpotShadows)
		{
			Widen(reinterpret_cast<float*>(data + frontEndData_spotPixelAdjust + index * spotShadowStride));
		}
	}

	inline bool Install()
	{
		if (!Utils::Hook::BranchesTo(copyViewCall, R_CopyViewParms, HOOK_CALL) || !Utils::Hook::BranchesTo(addSpotCall, R_AddSpotShadow, HOOK_CALL))
		{
			return false;
		}

		Events::OnDvarInit([]
		{
			sm_softness = Dvar::Register("sm_softness", 1.5f, 0.5f, 4.0f, Game::DVAR_ARCHIVE, "Width of the edges of shadows, 1 is the original");
		});

		return hooks[0].Initialize(copyViewCall, reinterpret_cast<void*>(CopyViewParms), HOOK_CALL)->Install()->IsInstalled()
			&& hooks[1].Initialize(addSpotCall, reinterpret_cast<void*>(AddSpotShadow), HOOK_CALL)->Install()->IsInstalled();
	}
}
