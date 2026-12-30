#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

// What the glow programs of the converted Black Ops 2 and 3 assets add to a material, worked out here because Remix
// reads only the first texture of a draw and never runs those programs.
namespace Components::Remix::MaterialGlow
{
	using Colour = float[3];

	inline float ToLinear(float value)
	{
		return std::pow(std::max(value, 0.0f), 2.2f);
	}

	inline float ToDisplay(float value)
	{
		return std::pow(std::clamp(value, 0.0f, 1.0f), 1.0f / 2.2f);
	}

	// The shoulder every light of a Black Ops 3 effect goes through (sac_t7_fx.hlsl).
	inline float Shown(float light)
	{
		return light / (1.0f + light);
	}

	// The glow of a model: the program adds (texel * scale)^2 to its linear light, the screen stops at white.
	inline float ModelGlow(float texel, float scale)
	{
		const float light = texel * scale;
		return ToDisplay(light * light);
	}

	// Heat and charge change the scale a little every frame. Steps of a quarter keep the number of textures small.
	inline int ScaleStep(float scale)
	{
		return scale > 0.0f ? static_cast<int>(std::lround(std::log2(scale) * 3.0f)) : -1000;
	}

	inline float StepScale(int step)
	{
		return step <= -1000 ? 0.0f : std::exp2(static_cast<float>(step) / 3.0f);
	}

	// The constants of sac_t7_fx.hlsl.
	struct EffectParms
	{
		float emission = 0.0f;
		float light = 1.1f;
		float dissolve = 0.0f;
		bool hasLevels = false;
		float levels[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
	};

	inline bool IsGlowing(const EffectParms& parms)
	{
		return parms.emission > 1.0f;
	}

	// How bright the program makes a white texel under this vertex colour (display values, 0 to 1).
	inline float VertexLight(const EffectParms& parms, float colour, float opacity)
	{
		return ToLinear(colour) * opacity * (parms.light + parms.emission * opacity);
	}

	// The light an effect has decides what its texture is worked out for, in steps of four.
	inline float LightLevel(float light)
	{
		return std::log2(std::clamp(light, 1.0f, 1048576.0f));
	}

	inline int PeakStep(float light)
	{
		return 2 * static_cast<int>(std::lround(LightLevel(light) * 0.5f));
	}

	inline float StepPeak(int step)
	{
		return std::exp2(static_cast<float>(step));
	}

	// Follows the light of the particles of an effect. A particle that is hardly seen hardly counts, and the step holds
	// until the light has clearly left it, so an effect does not ask for a new texture with every particle.
	struct LightMean
	{
		float level = 0.0f;
		int step = 0;
		bool isKnown = false;

		void Add(float light)
		{
			const float next = LightLevel(light);

			if (!isKnown)
			{
				level = next;
				step = PeakStep(light);
				isKnown = true;
				return;
			}

			level += (next - level) * 0.1f * Shown(light);

			if (std::fabs(level - static_cast<float>(step)) > 1.4f)
			{
				step = 2 * static_cast<int>(std::lround(level * 0.5f));
			}
		}
	};

	// The vertex colour that, times the texture for this peak, gives the shown light back.
	inline float GlowVertexColour(float light, float peak)
	{
		return std::min(ToDisplay(Shown(light) / Shown(peak)), 1.0f);
	}

	// The colour map holds colours times opacity, given in linear light here. Remix blends plain alpha, so they are divided apart here.
	inline void EffectSurface(const EffectParms& parms, const Colour& texel, float alpha, Colour& plain, float& opacity)
	{
		const float share = std::max(alpha, 0.0001f);

		for (int channel = 0; channel < 3; ++channel)
		{
			plain[channel] = texel[channel] / share;

			if (parms.hasLevels)
			{
				const float low = parms.levels[0];
				const float level = std::clamp(plain[channel] - low, 0.0f, 1.0f) / std::max(parms.levels[1] - low, 0.0001f);
				plain[channel] = ToLinear(std::min(level, 1.0f) * (parms.levels[3] - parms.levels[2]) + parms.levels[2]);
			}
		}

		opacity = parms.dissolve > 0.0f ? std::clamp(alpha * parms.dissolve, 0.0f, 1.0f) : alpha;
	}

	inline float EffectGlowLinear(const EffectParms& parms, float plain, float opacity, float mask, float peak)
	{
		return Shown(plain * opacity * peak * (parms.light + parms.emission * mask) / (parms.light + parms.emission));
	}

	// What a glowing effect shows at its peak, black where it has nothing.
	inline float EffectGlow(const EffectParms& parms, float plain, float opacity, float mask, float peak)
	{
		return ToDisplay(EffectGlowLinear(parms, plain, opacity, mask, peak));
	}
}
