#pragma once

// The place between the lit 3D view and the view's own 2D commands (its HUD), where the post
// passes draw. They run in the order they were added.
namespace Components::RendererScenePass
{
	// RB_Draw3D draws each lit view, then runs the view's own 2D commands through this call
	constexpr std::uintptr_t RB_Draw3D_RB_DrawView2DCall = 0x14005010B;
	constexpr std::uintptr_t RB_DrawView2D = 0x140073350;

	// RB_Draw3D reads the frame's back end data through this pointer and draws the views only
	// when the draw type asks for 3D
	constexpr std::uintptr_t backEndDataPointer = 0x148F0F7D8;
	constexpr std::size_t backEndData_viewInfoCount = 0x41A34;
	constexpr std::size_t backEndData_drawType = 0x41A60;
	constexpr std::uint8_t drawType3D = 2;
	inline constexpr std::uint8_t backEndDataLoad[] = { 0x48, 0x8B, 0x1D, 0x5B, 0xF7, 0xEB, 0x08 };
	constexpr std::uintptr_t RB_Draw3D_BackEndDataLoad = 0x140050076;

	using Callback = void(*)(const std::uint8_t* viewInfo);

	inline Utils::Hook hook;
	inline std::vector<Callback> callbacks;

	inline const std::uint8_t* BackEndData()
	{
		return Utils::Hook::Get<const std::uint8_t*>(backEndDataPointer);
	}

	// The number of lit 3D views in the frame being drawn
	inline unsigned int ViewCount()
	{
		const auto* const data = BackEndData();

		if (!data || (data[backEndData_drawType] & drawType3D) == 0)
		{
			return 0;
		}

		return *reinterpret_cast<const std::uint32_t*>(data + backEndData_viewInfoCount);
	}

	inline void DrawView2D(void* viewInfo)
	{
		for (const auto callback : callbacks)
		{
			callback(static_cast<const std::uint8_t*>(viewInfo));
		}

		reinterpret_cast<void(*)(void*)>(Utils::Hook::Rebase(RB_DrawView2D))(viewInfo);
	}

	// Seats the hook with the first pass. Call it from a component's constructor only.
	inline bool Add(const Callback callback)
	{
		if (!hook.IsInstalled())
		{
			if (!Utils::Hook::BranchesTo(RB_Draw3D_RB_DrawView2DCall, RB_DrawView2D, HOOK_CALL)
				|| !Utils::Hook::MatchesBytes(RB_Draw3D_BackEndDataLoad, backEndDataLoad, sizeof(backEndDataLoad))
				|| !hook.Initialize(RB_Draw3D_RB_DrawView2DCall, reinterpret_cast<void*>(DrawView2D), HOOK_CALL)->Install()->IsInstalled())
			{
				return false;
			}
		}

		callbacks.push_back(callback);
		return true;
	}
}
