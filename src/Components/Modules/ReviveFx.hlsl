// BO2's revive post pass (code_post_gfx_zm's revivefx, ps_pimp_shader_revivefx) for IW4.
// The afterlife vision of zm_prison sets r_reviveFX_*: the screen edges blend toward a blurred,
// desaturated scene through the original edge mask gfx_fullscreen_revive_im.
//
// ReviveFxShaders.hpp holds the compiled passes. Rebuild it after a change with fxc from the
// Windows SDK, from src/Components/Modules:
//   fxc /nologo /T ps_2_0 /O3 /E Blur /Vn reviveFxBlur /Fh ReviveFxBlur.h ReviveFx.hlsl
//   fxc /nologo /T ps_2_0 /O3 /E Composite /Vn reviveFxComposite /Fh ReviveFxComposite.h ReviveFx.hlsl
// and paste both arrays into ReviveFxShaders.hpp.

sampler2D sceneMap : register(s0);
sampler2D blurMap : register(s1);
sampler2D maskMap : register(s2);

// Composite: the source pass reads its colour matrix from postFxControl0..2 and the edge
// controls from postFxControl3 (x edgeMaskAdjust, y edgeAmount).
float4 colorMatrixR : register(c0);
float4 colorMatrixG : register(c1);
float4 colorMatrixB : register(c2);
float4 edgeControl : register(c3);

// Blur: one direction of a separable Gaussian, xy is one texel along it.
float4 blurStep : register(c4);

static const float weights[5] = { 0.2270270270, 0.1945945946, 0.1216216216, 0.0540540541, 0.0162162162 };

float4 Blur(float2 uv : TEXCOORD0) : COLOR
{
	float3 color = tex2D(sceneMap, uv).rgb * weights[0];

	for (int i = 1; i < 5; ++i)
	{
		const float2 offset = blurStep.xy * i;
		color += tex2D(sceneMap, uv + offset).rgb * weights[i];
		color += tex2D(sceneMap, uv - offset).rgb * weights[i];
	}

	return float4(color, 1.0);
}

float4 Composite(float2 uv : TEXCOORD0) : COLOR
{
	// as the disassembled source pass
	const float mask = saturate(tex2D(maskMap, uv).r + edgeControl.x);
	const float3 scene = tex2D(sceneMap, uv).rgb;
	const float3 blurred = tex2D(blurMap, uv).rgb;
	const float4 mixed = float4(lerp(scene, blurred, mask), 1.0);
	const float3 graded = float3(dot(colorMatrixR, mixed), dot(colorMatrixG, mixed), dot(colorMatrixB, mixed));

	return float4(lerp(scene, graded, mask * edgeControl.y), 1.0);
}
