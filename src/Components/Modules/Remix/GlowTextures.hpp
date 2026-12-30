#pragma once

#include <cstdint>

namespace Components::Remix
{
	// The glow of a model material as a texture of its own, drawn a second time over the model as emissive light. Null
	// for a material without a glow, and for a frame in which another texture was already made.
	IDirect3DTexture9* TryGetModelGlowTexture(IDirect3DDevice9* device, std::uintptr_t material);

	bool IsEffectGlowMaterial(std::uintptr_t material);

	// Gives the vertices an effect element just wrote the brightness its program would show them with.
	void ApplyEffectVertexGlow(std::uintptr_t material, std::uintptr_t vertices, const std::uint16_t* indices,
		std::uint32_t indexCount);

	using EffectDrawer = void (*)(void* arguments);

	// Draws an effect of a Black Ops 3 weapon the way its program shows it. False leaves the draw to the caller. A cloud
	// has one colour for all of its particles, everything else has it in the vertices.
	bool TryDrawEffectGlow(IDirect3DDevice9* device, std::uintptr_t material, const std::uint32_t* cloudColour,
		EffectDrawer draw, void* arguments);

	void ReleaseGlowTextures();
}
