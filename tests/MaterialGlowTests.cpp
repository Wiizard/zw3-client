#include "../src/Components/Modules/Remix/MaterialGlow.hpp"

#include <cstdio>

using namespace Components::Remix::MaterialGlow;

static int failures = 0;

static void Check(bool isRight, const char* what)
{
	if (!isRight)
	{
		std::printf("FAILED: %s\n", what);
		++failures;
	}
}

static bool IsNear(float left, float right, float tolerance)
{
	return std::fabs(left - right) <= tolerance;
}

// What sac_t7_fx.hlsl shows for one texel, without fog.
static float Program(const EffectParms& parms, float texel, float colour, float opacity)
{
	return ToDisplay(Shown(ToLinear(texel) * ToLinear(colour) * opacity * (parms.light + parms.emission * opacity)));
}

static float Drawn(const EffectParms& parms, float texel, float alpha, float colour, float opacity)
{
	const float light = VertexLight(parms, colour, opacity);
	const float peak = StepPeak(PeakStep(light));
	const Colour source = { ToLinear(texel), ToLinear(texel), ToLinear(texel) };
	Colour plain;
	float share = 0.0f;
	EffectSurface(parms, source, alpha, plain, share);
	return EffectGlow(parms, plain[0], share, 1.0f, peak) * GlowVertexColour(light, peak);
}

int main()
{
	// The Paralyzer: a coil texel is dark without its scale, blue while cold and red while hot.
	Check(ModelGlow(0.0f, 31.6f) == 0.0f, "a texel without glow stays black");
	Check(ModelGlow(0.03f, 31.6f) > ModelGlow(0.03f, 15.6f) + 0.2f, "the cold coils are blue");
	Check(ModelGlow(0.02f, 97.2f) > ModelGlow(0.02f, 13.9f) + 0.5f, "the hot coils are red");
	Check(ModelGlow(1.0f, 31.6f) == 1.0f, "the glow stops at white");

	for (const float scale : { 2.2f, 15.6f, 31.6f, 97.2f })
	{
		const float step = StepScale(ScaleStep(scale));
		Check(step > scale * 0.88f && step < scale * 1.13f, "a step stays close to the scale it stands for");
	}

	Check(StepScale(ScaleStep(0.0f)) == 0.0f, "a scale of nothing stays nothing");

	EffectParms shockwave;
	shockwave.emission = 12492.8f;
	EffectParms dust;
	dust.emission = 48.8f;
	EffectParms smoke;

	Check(IsGlowing(shockwave) && IsGlowing(dust) && !IsGlowing(smoke), "only effects with an emission glow");

	for (const EffectParms& parms : { shockwave, dust })
	{
		for (const float colour : { 0.1f, 0.4f, 1.0f })
		{
			for (const float opacity : { 0.2f, 0.6f, 1.0f })
			{
				for (const float texel : { 0.1f, 0.5f, 1.0f })
				{
					Check(IsNear(Drawn(parms, texel, 1.0f, colour, opacity), Program(parms, texel, colour, opacity), 0.1f),
						"a glowing effect is about as bright as its program shows it");
				}
			}
		}
	}

	LightMean mean;
	mean.Add(1024.0f);
	Check(mean.step == 10, "the first particle sets the step");
	mean.Add(700.0f);
	Check(mean.step == 10, "a particle that is a little weaker does not change it");

	for (int i = 0; i < 100; ++i)
	{
		mean.Add(0.001f);
	}

	Check(mean.step == 10, "faded particles do not pull it down");

	for (int i = 0; i < 100; ++i)
	{
		mean.Add(16.0f);
	}

	Check(mean.step == 4 || mean.step == 5, "it follows the light of the particles that are seen");

	Check(Drawn(shockwave, 0.5f, 1.0f, 0.4f, 0.0f) == 0.0f, "a faded effect is gone");

	// A half covered texel of white smoke is stored as half as bright.
	const float stored = 0.5f;
	const Colour white = { stored, stored, stored };
	Colour plain;
	float share = 0.0f;
	EffectSurface(smoke, white, 0.5f, plain, share);
	Check(IsNear(plain[0], 1.0f, 0.01f) && share == 0.5f, "smoke keeps its colour where it is thin");

	smoke.dissolve = 5.1f;
	EffectSurface(smoke, white, 0.5f, plain, share);
	Check(share == 1.0f, "a dissolving effect is full inside its edge");

	std::printf(failures ? "%d checks failed\n" : "all checks passed\n", failures);
	return failures ? 1 : 0;
}
