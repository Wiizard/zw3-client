#pragma once

#include "RendererUpgrades.hpp"

// Materials ask for two or four samples along a surface that runs away from the camera, which leaves
// floors a blur a few steps ahead. The engine can raise all of them at once with r_texFilterAnisoMin,
// so with the upgrades on it is shown sixteen for both of its limits. It still keeps to what the card
// can do, and the player's own settings stay as they are.
namespace Components::RendererTextureFilter
{
	constexpr std::uintptr_t R_SetSamplerStates = 0x140067C00;
	inline constexpr std::uintptr_t calls[] = { 0x1400320EF, 0x14004FA23 };
	inline constexpr std::uintptr_t limits[] = { 0x148CC6BA8, 0x148CC6A28 }; // r_texFilterAnisoMax and Min

	constexpr int samples = 16;

	inline Dvar::Var r_zw3TextureFilter;
	inline Utils::Hook hooks[std::size(calls)];
	inline std::atomic_bool isRaised = false;

	inline bool IsWanted()
	{
		return RendererUpgrades::IsOn() && r_zw3TextureFilter.IsValid() && r_zw3TextureFilter.Get<bool>();
	}

	inline Game::dvar_t*& Limit(std::size_t index)
	{
		return *reinterpret_cast<Game::dvar_t**>(Utils::Hook::Rebase(limits[index]));
	}

	inline void SetSamplerStates()
	{
		const auto original = reinterpret_cast<void(*)()>(Utils::Hook::Rebase(R_SetSamplerStates));
		isRaised = IsWanted() && Limit(0) && Limit(1);

		if (!isRaised)
		{
			original();
			return;
		}

		// Copies, so that nothing that saves the settings in the meantime can see them
		Game::dvar_t* const own[] = { Limit(0), Limit(1) };
		Game::dvar_t raised[] = { *own[0], *own[1] };

		for (std::size_t i = 0; i < std::size(raised); ++i)
		{
			raised[i].current.integer = samples;
			Limit(i) = &raised[i];
		}

		original();

		for (std::size_t i = 0; i < std::size(raised); ++i)
		{
			Limit(i) = own[i];
		}
	}

	// The engine looks again when one of its settings has changed
	inline void Watch(IDirect3DDevice9*)
	{
		if (isRaised != IsWanted() && Limit(1))
		{
			Limit(1)->modified = true;
		}
	}

	inline void Register()
	{
		r_zw3TextureFilter = Dvar::Register("r_zw3TextureFilter", true, Game::DVAR_ARCHIVE, "Floors and walls stay sharp where they run away from the camera");
	}

	inline bool Install()
	{
		if (!std::ranges::all_of(calls, [](std::uintptr_t call) { return Utils::Hook::BranchesTo(call, R_SetSamplerStates, HOOK_CALL); }))
		{
			return false;
		}

		bool isInstalled = true;

		for (std::size_t i = 0; i < std::size(calls); ++i)
		{
			isInstalled = hooks[i].Initialize(calls[i], reinterpret_cast<void*>(SetSamplerStates), HOOK_CALL)->Install()->IsInstalled() && isInstalled;
		}

		return isInstalled;
	}
}
