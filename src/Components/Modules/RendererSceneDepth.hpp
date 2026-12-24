#pragma once

// The engine draws the depth of the scene into a texture of its own ($floatz), but only for frames
// that blur something by distance. Asking for it here has it drawn for the post passes as well.
namespace Components::RendererSceneDepth
{
	constexpr std::uintptr_t chooseDepthCall = 0x140021254;
	constexpr std::uintptr_t R_UsingDepthOfField = 0x1400628F0;

	constexpr std::uintptr_t floatZImage = 0x14913B320;
	constexpr std::uintptr_t floatZSurface = 0x14913B328;

	// 0 while the frame has no depth texture
	constexpr std::size_t viewInfo_depthPass = 0x1B4;

	using Predicate = bool(*)();

	inline Utils::Hook hook;
	inline Predicate isWanted = nullptr;

	inline bool UsingDepth(const void* viewInfo)
	{
		// The engine stops with an error when it is asked for a texture it did not create
		return reinterpret_cast<bool(*)(const void*)>(Utils::Hook::Rebase(R_UsingDepthOfField))(viewInfo)
			|| (Utils::Hook::Get<void*>(floatZSurface) && isWanted());
	}

	// The distance along the view direction in game units, null when this view did not draw it
	inline IDirect3DTexture9* Texture(const std::uint8_t* viewInfo)
	{
		const auto* const image = Utils::Hook::Get<const Game::GfxImage*>(floatZImage);

		if (!image || !viewInfo[viewInfo_depthPass] || !Utils::Hook::Get<void*>(floatZSurface))
		{
			return nullptr;
		}

		return image->texture.map;
	}

	inline bool Install(const Predicate predicate)
	{
		isWanted = predicate;

		return Utils::Hook::BranchesTo(chooseDepthCall, R_UsingDepthOfField, HOOK_CALL)
			&& hook.Initialize(chooseDepthCall, reinterpret_cast<void*>(UsingDepth), HOOK_CALL)->Install()->IsInstalled();
	}
}
