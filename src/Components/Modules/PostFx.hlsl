// The post processing chain of PostFx: ambient occlusion, light shafts and ground fog from the
// engine's depth texture, then antialiasing, bloom and one composite pass that sharpens, grades and
// adds grain. It runs on the lit 3D view, before the HUD.
//
// PostFxShaders.hpp holds the compiled passes. Rebuild it after a change with
//   powershell -ExecutionPolicy Bypass -File scripts/build-postfx-shaders.ps1
// which uses the d3dcompiler_47.dll that ships with Windows.

sampler2D sourceMap : register(s0);
sampler2D secondMap : register(s1);
sampler3D lutMap : register(s2);
// The engine's $floatz: the distance along the view direction, in game units
sampler2D depthMap : register(s3);

// xy one texel of sourceMap, zw its size
float4 sourceTexel : register(c0);
// Bloom: x threshold, y knee, z how far a pass spreads
float4 bloomControl : register(c1);
// Composite: x contrast, y saturation, z split tone, w sharpness
float4 gradeControl : register(c2);
// Composite: x grain, y vignette, z grain seed, w bloom intensity
float4 filmControl : register(c3);
// Composite: x scale and y offset into the LUT, z its strength, w strength of the clarity
float4 lutControl : register(c4);

// xy tangent of half the field of view, z nearer than this is the player's own gun, w farther is sky
float4 viewControl : register(c5);
// x radius in game units, y strength, z pixels a unit covers at distance 1, w strength of the contact shadows
float4 occlusionControl : register(c6);
// xyz how far one unit along the view's right, up and forward goes up in the world, w height of the eye above the fog
float4 upControl : register(c7);
// x density, y height in which it thins out, z distance it starts at, w its most
float4 fogControl : register(c8);
// xy where the sun is on the screen, z strength, w width of the screen over its height
float4 sunControl : register(c9);
float4 sunColor : register(c10);

// Take a place in this view to the last picture: x, y and w before the division
float4 previousX : register(c11);
float4 previousY : register(c12);
float4 previousW : register(c13);
// x 1 when several frames were put together, which leaves no jagged edges, yz how far this frame is shifted, in texels,
// w 1 when it is known where things are that move by themselves
float4 calmControl : register(c14);

static const float3 luminance = float3(0.2126, 0.7152, 0.0722);

void Quad(float4 position : POSITION, float2 uv : TEXCOORD0, out float4 outPosition : POSITION, out float2 outUv : TEXCOORD0)
{
	outPosition = float4(position.xyz, 1.0);
	outUv = uv;
}

float3 Source(float2 uv)
{
	return tex2Dlod(sourceMap, float4(uv, 0.0, 0.0)).rgb;
}

// Takes over the depth where a figure, a weapon or a door was marked, see RendererModelDepth.hpp
float4 ModelDepth(float2 uv : TEXCOORD0) : COLOR
{
	return tex2Dlod(sourceMap, float4(uv, 0.0, 0.0));
}

// ---- Depth ----

float Depth(float2 uv)
{
	// The engine writes the player's gun with a negative distance. A long one reaches beyond where the world
	// begins, and must not be taken for a part of it.
	const float there = tex2Dlod(depthMap, float4(uv, 0.0, 0.0)).r;
	const float depth = there < 0.0 ? min(-there, viewControl.z * 0.99) : there;

	// Where nothing was drawn is the sky
	return depth > 0.001 ? depth : 1000000.0;
}

float3 ViewPosition(float2 uv, float depth)
{
	return float3((uv.x * 2.0 - 1.0) * viewControl.x, (1.0 - uv.y * 2.0) * viewControl.y, 1.0) * depth;
}

// The middle of the texel a place falls into. A pixel of a pass half the size lies right between four
// texels, and which of them a card reads there is up to its rounding: a floor then shades itself in stripes
float2 TexelCenter(float2 uv)
{
	return (floor(uv * sourceTexel.zw + 0.25) + 0.5) * sourceTexel.xy;
}

static const int occlusionSamples = 12;
static const int occlusionSamplesLight = 6;
// The map's own fog hides it from there on, and it must not shine through
static const float occlusionFadeStart = 300.0;
static const float occlusionFadeEnd = 900.0;
// The dark line where a foot, a crate or a shell lies on something, finer than any shadow map
static const int contactSamples = 8;
static const int contactSamplesLight = 4;
static const float contactRadius = 9.0;

// How much of the open space within a radius around a point its surroundings take away (McGuire's
// scalable ambient obscurance)
float Obscurance(float2 uv, float3 position, float3 normal, float turn, float radius, float bias, uniform int samples)
{
	const float radiusSquared = radius * radius;
	const float size = min(occlusionControl.z * radius / position.z, 160.0);
	float sum = 0.0;

	[loop] for (int i = 0; i < samples; ++i)
	{
		const float reach = (i + 0.5) / samples;
		float2 direction;
		sincos(turn + i * 2.3999632, direction.y, direction.x);

		const float2 at = TexelCenter(uv + direction * reach * size * sourceTexel.xy);
		const float3 toSample = ViewPosition(at, Depth(at)) - position;
		const float squared = dot(toSample, toSample);
		const float falloff = max(radiusSquared - squared, 0.0) / radiusSquared;
		sum += falloff * falloff * falloff * max(dot(toSample, normal) - bias, 0.0) / (squared + 0.01) * radius;
	}

	return sum * 2.5 / samples;
}

// The surface from its neighbours, on each axis the one that lies on the same surface
float3 SurfaceNormal(float2 uv, float3 position)
{
	const float2 t = sourceTexel.xy;
	const float3 right = ViewPosition(uv + float2(t.x, 0), Depth(uv + float2(t.x, 0))) - position;
	const float3 left = position - ViewPosition(uv - float2(t.x, 0), Depth(uv - float2(t.x, 0)));
	const float3 down = ViewPosition(uv + float2(0, t.y), Depth(uv + float2(0, t.y))) - position;
	const float3 up = position - ViewPosition(uv - float2(0, t.y), Depth(uv - float2(0, t.y)));
	const float3 alongX = abs(right.z) < abs(left.z) ? right : left;
	const float3 alongY = abs(down.z) < abs(up.z) ? down : up;
	const float3 normal = normalize(cross(alongX, alongY));

	return dot(normal, position) > 0.0 ? -normal : normal;
}

// Shade in corners and under things, at half the size. x: what is left of the light, y: the depth for the blur
float4 Occlude(float2 pixelUv, uniform int wideSamples, uniform int closeSamples)
{
	const float2 uv = TexelCenter(pixelUv);
	const float depth = Depth(uv);
	float light = 1.0;

	[branch] if (depth > viewControl.z && depth < occlusionFadeEnd)
	{
		const float3 position = ViewPosition(uv, depth);
		const float3 normal = SurfaceNormal(uv, position);

		const float2 pixel = floor(uv * sourceTexel.zw * 0.5);
		const float turn = frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715)))) * 6.2831853;

		// The depth gets coarser with distance, a flat wall must not shade itself
		const float wide = Obscurance(uv, position, normal, turn, occlusionControl.x, 0.4 + depth * 0.002, wideSamples);
		light = 1.0 - saturate(wide) * occlusionControl.y;

		[branch] if (occlusionControl.w > 0.0)
		{
			const float close = Obscurance(uv, position, normal, turn * 1.7, contactRadius, 0.15 + depth * 0.001, closeSamples);
			light *= 1.0 - saturate(close) * occlusionControl.w;
		}

		light = lerp(light, 1.0, smoothstep(occlusionFadeStart, occlusionFadeEnd, depth));
	}

	return float4(light, min(depth, 60000.0), 0.0, 1.0);
}

float4 Occlusion(float2 uv : TEXCOORD0) : COLOR
{
	return Occlude(uv, occlusionSamples, contactSamples);
}

float4 OcclusionLight(float2 uv : TEXCOORD0) : COLOR
{
	return Occlude(uv, occlusionSamplesLight, contactSamplesLight);
}

// Takes the noise out along one direction (bloomControl.xy), without crossing from one surface to another
float4 OcclusionBlur(float2 uv : TEXCOORD0) : COLOR
{
	const float2 center = tex2Dlod(sourceMap, float4(uv, 0.0, 0.0)).rg;
	float sum = center.x;
	float total = 1.0;

	for (int i = -3; i <= 3; ++i)
	{
		if (i != 0)
		{
			const float2 other = tex2Dlod(sourceMap, float4(uv + bloomControl.xy * i, 0.0, 0.0)).rg;
			const float weight = (1.0 - abs(i) * 0.2) * saturate(1.0 - abs(other.y - center.y) / (center.y * 0.02 + 1.0));
			sum += other.x * weight;
			total += weight;
		}
	}

	return float4(sum / total, center.y, 0.0, 1.0);
}

// ---- Calmer picture ----
//
// Fences, wires and edges flicker from frame to frame because each frame hits them elsewhere. The engine
// draws every frame shifted by a part of a pixel, and this adds them up: each place is looked up where it
// was in the last picture. Only the camera's movement is followed. What moves by itself no longer fits
// the colours around the pixel, and what does not fit them is dropped, so nothing leaves a trail.
// What is left of it there are wrong colours that happen to fit, a figure looks grainy and washed out with
// them. Where a figure has moved it is shown as in this frame alone, with the shift taken back.

sampler2D historyMap : register(s7);
// The depth of figures, weapons and doors, also where something hides them
sampler2D modelMap : register(s8);

float3 ToYcc(float3 c)
{
	return float3(dot(c, float3(0.25, 0.5, 0.25)), dot(c, float3(0.5, 0.0, -0.5)), dot(c, float3(-0.25, 0.5, -0.25)));
}

float3 FromYcc(float3 c)
{
	return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}

// Catmull-Rom in five reads. A linear read would blur the picture a little more in every frame of a turn.
float3 History(float2 uv)
{
	const float2 at = uv * sourceTexel.zw;
	const float2 middle = floor(at - 0.5) + 0.5;
	const float2 f = at - middle;
	const float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
	const float2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
	const float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
	const float2 w3 = f * f * (-0.5 + 0.5 * f);
	const float2 w12 = w1 + w2;
	const float2 near = (middle - 1.0) * sourceTexel.xy;
	const float2 inner = (middle + w2 / w12) * sourceTexel.xy;
	const float2 far = (middle + 2.0) * sourceTexel.xy;

	float4 sum = float4(tex2Dlod(historyMap, float4(inner, 0.0, 0.0)).rgb, 1.0) * (w12.x * w12.y);
	sum += float4(tex2Dlod(historyMap, float4(inner.x, near.y, 0.0, 0.0)).rgb, 1.0) * (w12.x * w0.y);
	sum += float4(tex2Dlod(historyMap, float4(near.x, inner.y, 0.0, 0.0)).rgb, 1.0) * (w0.x * w12.y);
	sum += float4(tex2Dlod(historyMap, float4(far.x, inner.y, 0.0, 0.0)).rgb, 1.0) * (w3.x * w12.y);
	sum += float4(tex2Dlod(historyMap, float4(inner.x, far.y, 0.0, 0.0)).rgb, 1.0) * (w12.x * w3.y);

	return max(sum.rgb / sum.a, 0.0);
}

// Whether the last picture has a colour of this range there
float Fits(float2 at, float3 least, float3 most)
{
	const float3 there = ToYcc(tex2Dlod(historyMap, float4(at, 0.0, 0.0)).rgb);
	return all(there >= least && there <= most);
}

// How much a figure, a weapon or a door has moved on its own here, 0 to 1. Both pictures are looked at softly, or
// every fine detail that falls between the pixels of one frame would count.
float Moving(float2 at, float2 before, float3 soft, float range, uniform bool isLight)
{
	const float there = tex2Dlod(modelMap, float4(at, 0.0, 0.0)).r;
	const float seen = tex2Dlod(depthMap, float4(at, 0.0, 0.0)).r;
	float moving = 0.0;

	[branch] if (calmControl.w > 0.0 && abs(there) > 0.001 && abs(there - seen) < 0.01 + 0.001 * abs(seen))
	{
		float3 past = 0.0;

		for (int i = 0; i < 4; ++i)
		{
			const float2 side = isLight ? float2(i % 2 ? 0.0 : 1.0, i % 2 ? 1.0 : 0.0) * (i < 2 ? -0.67 : 0.67) : float2(i % 2 ? 0.5 : -0.5, i < 2 ? -0.5 : 0.5);
			past += tex2Dlod(historyMap, float4(before + side * sourceTexel.xy, 0.0, 0.0)).rgb;
		}

		const float3 change = abs(ToYcc(past * 0.25) - soft);
		moving = smoothstep(0.08, 0.25, max(change.x, max(change.y, change.z)) / (range + 0.02));
	}

	return moving;
}

// The light one looks at the four neighbours beside the pixel instead of all eight
float4 AddUp(float2 uv, uniform bool isLight)
{
	const float2 t = sourceTexel.xy;
	const float3 center = ToYcc(Source(uv));
	float3 low = center, high = center, sum = center, squares = center * center;
	float2 off = calmControl.yz;
	float share = exp(-2.3 * dot(off, off));
	float4 alone = float4(center, 1.0) * share;
	share = exp(-0.7 * dot(off, off));
	float4 soft = float4(center, 1.0) * share;

	for (int y = -1; y <= 1; ++y)
	{
		for (int x = -1; x <= 1; ++x)
		{
			if (isLight ? abs(x) + abs(y) == 1 : (x != 0 || y != 0))
			{
				const float3 other = ToYcc(Source(uv + t * float2(x, y)));
				low = min(low, other);
				high = max(high, other);
				sum += other;
				squares += other * other;
				off = float2(x, y) - calmControl.yz;
				share = exp(-2.3 * dot(off, off));
				alone += float4(other, 1.0) * share;
				share = exp(-0.7 * dot(off, off));
				soft += float4(other, 1.0) * share;
			}
		}
	}

	// An edge belongs to what is nearest, or it would stay behind when the background moves
	float2 nearest = uv;
	float depth = Depth(uv);

	for (int i = 0; i < (isLight ? 2 : 4); ++i)
	{
		const float side = i % 2 ? -1.0 : 1.0;
		const float2 at = uv + t * float2(side, i < 2 ? side : -side);
		const float other = Depth(at);
		nearest = other < depth ? at : nearest;
		depth = min(depth, other);
	}

	// The gun moves with the camera
	float2 before = uv;

	if (depth > viewControl.z)
	{
		const float4 place = float4(ViewPosition(nearest, min(depth, viewControl.w)), 1.0);
		const float3 seen = float3(dot(previousX, place), dot(previousY, place), dot(previousW, place));
		before += seen.xy / max(seen.z, 0.01) * float2(0.5, -0.5) + 0.5 - nearest;
	}

	const float count = isLight ? 5.0 : 9.0;
	const float3 mean = sum / count;
	const float3 spread = sqrt(max(squares / count - mean * mean, 0.0)) * 1.25;
	const float3 least = low - 0.03, most = high + 0.03;
	low = max(low, mean - spread);
	high = min(high, mean + spread);

	const float moved = length((before - uv) * sourceTexel.zw);
	float3 past = 0.0;
	float kept = 0.0; // For how long it has looked like this, in thirds

	[branch] if (moved < 0.01)
	{
		const float4 here = tex2Dlod(historyMap, float4(uv, 0.0, 0.0));
		past = here.rgb;
		kept = here.a;
	}
	else
	{
		past = History(before);
		kept = tex2Dlod(historyMap, float4(before, 0.0, 0.0)).a;
	}

	const float isMoving = Moving(nearest, before, soft.rgb / soft.a, most.x - least.x - 0.06, isLight);
	past = ToYcc(past);
	float3 last = clamp(past, low, high);
	float known = min(kept + 0.34, 1.0);

	// Something thinner than a pixel, such as the gap of a door, is missing in some frames altogether. It is kept for up to
	// three of them where it was before and the last picture on both sides of it looks like this one. What moves is wider,
	// or was not there for long, and has to go at once.
	[branch] if (any(abs(past - last) > 0.004))
	{
		known = 0.0;

		[branch] if (kept > 0.17)
		{
			const float isThin = max(Fits(before + float2(-2.0, 0.0) * t, least, most) * Fits(before + float2(2.0, 0.0) * t, least, most),
				Fits(before + float2(0.0, -2.0) * t, least, most) * Fits(before + float2(0.0, 2.0) * t, least, most));
			last = lerp(last, past, isThin);
			known = (kept - 0.33) * isThin;
		}
	}

	// What stands still for a while may take its time
	const float weight = lerp(lerp(0.1, 0.05, step(0.9, kept) * step(moved, 0.01)), 0.2, saturate(moved / 24.0));

	// A single bright frame counts for less, or lamps behind a fence would flicker
	const float now = weight / (1.0 + center.x);
	const float then = (1.0 - weight) / (1.0 + last.x);
	const float isOutside = any(before != saturate(before));

	const float3 together = lerp(lerp(last, center, now / (now + then)), center, isOutside);

	return float4(FromYcc(lerp(together, alone.rgb / alone.a, isMoving)), known);
}

float4 Temporal(float2 uv : TEXCOORD0) : COLOR
{
	return AddUp(uv, false);
}

float4 TemporalLight(float2 uv : TEXCOORD0) : COLOR
{
	return AddUp(uv, true);
}

// ---- Reflecting floors ----
//
// What a level floor mirrors, from the picture itself. The engine's own floor shaders read the result
// (FloorReflection.hpp) in place of the still picture of their surroundings, so gloss and angle decide
// how much of it shows. rgb is multiplied with a, how sure the find is.

static const int mirrorSteps = 28;
static const float mirrorFirstStep = 4.0;
static const float mirrorGrowth = 1.18;
static const float mirrorFar = 2500.0;

float2 ScreenPosition(float3 position)
{
	return float2(position.x / viewControl.x, -position.y / viewControl.y) / position.z * 0.5 + 0.5;
}

float4 Mirror(float2 pixelUv : TEXCOORD0) : COLOR
{
	const float2 uv = TexelCenter(pixelUv);
	const float depth = Depth(uv);
	float4 result = 0.0;

	[branch] if (depth > viewControl.z && depth < mirrorFar)
	{
		const float3 position = ViewPosition(uv, depth);
		const float level = smoothstep(0.9, 0.97, dot(SurfaceNormal(uv, position), upControl.xyz));

		[branch] if (level > 0.0)
		{
			// Of an even floor: the slope of each single pixel is too rough to aim with
			const float3 direction = reflect(normalize(position), upControl.xyz);
			const float2 pixel = floor(uv * sourceTexel.zw * 0.5);
			float size = mirrorFirstStep * (0.5 + frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715)))));
			float travel = size;
			float hit = 0.0;

			[loop] for (int i = 0; i < mirrorSteps; ++i)
			{
				const float3 at = position + direction * travel;
				const float2 screen = ScreenPosition(at);

				if (at.z < viewControl.z || any(screen != saturate(screen)))
				{
					break;
				}

				const float scene = Depth(screen);
				const float behind = at.z - scene;

				if (scene > viewControl.z && behind > 0.3 + at.z * 0.002 && behind < size * 1.5 + 8.0)
				{
					hit = 1.0;
					break;
				}

				size *= mirrorGrowth;
				travel += size;
			}

			[branch] if (hit > 0.0)
			{
				float reach = size;
				float end = travel;

				[loop] for (int j = 0; j < 5; ++j)
				{
					reach *= 0.5;
					const float3 at = position + direction * (end - reach);
					end -= at.z - Depth(ScreenPosition(at)) > 0.0 ? reach : 0.0;
				}

				const float3 found = position + direction * end;
				const float2 screen = ScreenPosition(found);
				const float2 inside = min(screen, 1.0 - screen);
				const float gap = abs(found.z - Depth(screen));

				// Nothing may end at a line: neither at the border of the picture nor with the distance
				const float sure = level * smoothstep(0.0, 0.1, inside.x) * smoothstep(0.0, 0.15, inside.y)
					* (1.0 - smoothstep(mirrorFar * 0.6, mirrorFar, depth)) * (1.0 - smoothstep(4.0, 16.0, gap - found.z * 0.01));
				result = float4(Source(screen) * sure, sure);
			}
		}
	}

	return result;
}

// No floor is polished glass
float4 MirrorBlur(float2 uv : TEXCOORD0) : COLOR
{
	const float2 t = sourceTexel.xy;
	float4 sum = tex2Dlod(sourceMap, float4(uv, 0.0, 0.0)) * 2.0;

	for (int i = 0; i < 8; ++i)
	{
		float2 offset;
		sincos(i * 0.7853982 + 0.39, offset.y, offset.x);
		sum += tex2Dlod(sourceMap, float4(uv + offset * t * (i % 2 ? 1.6 : 3.2), 0.0, 0.0));
	}

	return sum * 0.1 * bloomControl.x;
}

// The bright sky around the sun, which the light shafts are drawn out of
float4 SunMask(float2 uv : TEXCOORD0) : COLOR
{
	const float2 t = sourceTexel.xy;
	const float isSky = (step(viewControl.w, Depth(uv + t * float2(-1, -1))) + step(viewControl.w, Depth(uv + t * float2(1, -1)))
		+ step(viewControl.w, Depth(uv + t * float2(-1, 1))) + step(viewControl.w, Depth(uv + t * float2(1, 1)))) * 0.25;

	const float2 toSun = (uv - sunControl.xy) * float2(sunControl.w, 1.0);
	const float near = saturate(1.0 - length(toSun) * 2.2);
	const float brightness = smoothstep(0.35, 0.9, dot(Source(uv), luminance));

	return float4((isSky * near * near * brightness).xxx, 1.0);
}

// One of the passes that smear the mask away from the sun, bloomControl.x is how far
float4 SunBlur(float2 uv : TEXCOORD0) : COLOR
{
	const float2 toSun = (sunControl.xy - uv) * bloomControl.x / 8.0;
	float sum = 0.0;

	for (int i = 0; i < 8; ++i)
	{
		sum += Source(uv + toSun * i).r;
	}

	return float4((sum / 8.0).xxx, 1.0);
}

sampler2D shaftMap : register(s4);
sampler2D hazeMap : register(s5);

// The occlusion is half the size: the four texels around the pixel, those of its own surface only
float UpsampledOcclusion(float2 uv, float depth)
{
	const float2 size = sourceTexel.zw * 0.5;
	const float2 at = uv * size - 0.5;
	const float2 base = floor(at);
	const float2 part = at - base;
	float sum = 0.0;
	float total = 0.0001;

	for (int y = 0; y < 2; ++y)
	{
		for (int x = 0; x < 2; ++x)
		{
			const float2 other = tex2Dlod(secondMap, float4((base + float2(x, y) + 0.5) / size, 0.0, 0.0)).rg;
			const float2 near = lerp(1.0 - part, part, float2(x, y));
			const float weight = near.x * near.y * saturate(1.0 - abs(other.y - depth) / (depth * 0.03 + 2.0)) + 0.0001;
			sum += other.x * weight;
			total += weight;
		}
	}

	return sum / total;
}

// One read does where the surface around the pixel is the same
float UpsampledOcclusionLight(float2 uv, float depth)
{
	const float2 near = tex2Dlod(secondMap, float4(uv, 0.0, 0.0)).rg;
	float occlusion = near.x;

	[branch] if (abs(near.y - depth) > depth * 0.01 + 0.5)
	{
		occlusion = UpsampledOcclusion(uv, depth);
	}

	return occlusion;
}

// Puts the light the depth tells about into the scene
float3 AddAtmosphere(float2 uv, float3 color, uniform bool isLight)
{
	const float depth = Depth(uv);
	const float isWorld = step(viewControl.z, depth);

	// Lamps and fire give light, nothing around them can take it
	const float occlusion = lerp(1.0, isLight ? UpsampledOcclusionLight(uv, depth) : UpsampledOcclusion(uv, depth), step(0.001, occlusionControl.y + occlusionControl.w) * isWorld * step(depth, viewControl.w));
	const float glow = saturate(max(color.r, max(color.g, color.b)) * 2.0 - 1.0);
	color *= lerp(occlusion, 1.0, glow);

	// Fog that lies on the ground, the exact amount between the eye and the pixel
	[branch] if (fogControl.x > 0.0)
	{
		const float reach = min(depth, 12000.0);
		const float3 ray = ViewPosition(uv, reach);
		const float climb = dot(ray, upControl.xyz) / fogControl.y;
		const float slope = abs(climb) < 0.001 ? 1.0 : (1.0 - exp(-clamp(climb, -20.0, 20.0))) / climb;
		const float amount = max(length(ray) - fogControl.z, 0.0) * fogControl.x * exp(-upControl.w / fogControl.y) * slope;
		const float fog = fogControl.w * (1.0 - exp(-amount)) * isWorld;

		// Its colour comes from the light around, a little brighter than what it covers,
		// so it neither glows in the dark nor greys out a sunny map
		const float3 haze = tex2Dlod(hazeMap, float4(uv, 0.0, 0.0)).rgb;
		const float hazeLuma = dot(haze, luminance);
		color = lerp(color, min(lerp(haze, hazeLuma, 0.35) * 1.5 + 0.03, 0.75), fog);
	}

	color += tex2Dlod(shaftMap, float4(uv, 0.0, 0.0)).r * sunColor.rgb * sunControl.z * 0.6 * (1.0 - color * 0.5);

	return saturate(color);
}

float4 Atmosphere(float2 uv : TEXCOORD0) : COLOR
{
	return float4(AddAtmosphere(uv, Source(uv), false), 1.0);
}

float4 AtmosphereLight(float2 uv : TEXCOORD0) : COLOR
{
	return float4(AddAtmosphere(uv, Source(uv), true), 1.0);
}

// ---- Bloom ----

// 13 taps in five overlapping boxes. A box that holds one very bright pixel counts for less, so a
// spark or a specular glint does not make the whole glow flicker.
float3 Downsample(float2 uv, uniform bool isFirst)
{
	const float2 t = sourceTexel.xy;

	const float3 a = Source(uv + t * float2(-2, -2));
	const float3 b = Source(uv + t * float2(0, -2));
	const float3 c = Source(uv + t * float2(2, -2));
	const float3 d = Source(uv + t * float2(-2, 0));
	const float3 e = Source(uv);
	const float3 f = Source(uv + t * float2(2, 0));
	const float3 g = Source(uv + t * float2(-2, 2));
	const float3 h = Source(uv + t * float2(0, 2));
	const float3 i = Source(uv + t * float2(2, 2));
	const float3 j = Source(uv + t * float2(-1, -1));
	const float3 k = Source(uv + t * float2(1, -1));
	const float3 l = Source(uv + t * float2(-1, 1));
	const float3 m = Source(uv + t * float2(1, 1));

	const float3 center = (j + k + l + m) * 0.25;
	const float3 topLeft = (a + b + d + e) * 0.25;
	const float3 topRight = (b + c + e + f) * 0.25;
	const float3 bottomLeft = (d + e + g + h) * 0.25;
	const float3 bottomRight = (e + f + h + i) * 0.25;

	float w0 = 0.5;
	float4 w = 0.125;

	if (isFirst)
	{
		w0 /= 1.0 + dot(center, luminance);
		w.x /= 1.0 + dot(topLeft, luminance);
		w.y /= 1.0 + dot(topRight, luminance);
		w.z /= 1.0 + dot(bottomLeft, luminance);
		w.w /= 1.0 + dot(bottomRight, luminance);
	}

	return (center * w0 + topLeft * w.x + topRight * w.y + bottomLeft * w.z + bottomRight * w.w) / (w0 + dot(w, 1.0));
}

float4 BloomPrefilter(float2 uv : TEXCOORD0) : COLOR
{
	const float3 color = Downsample(uv, true);
	const float brightness = max(color.r, max(color.g, color.b));

	// a soft knee below the threshold, so nothing pops as it gets brighter
	float soft = clamp(brightness - bloomControl.x + bloomControl.y, 0.0, 2.0 * bloomControl.y);
	soft = soft * soft / (4.0 * bloomControl.y + 0.0001);

	// Pure white keeps all of its light whatever the threshold is
	const float range = max(1.0 - bloomControl.x, 0.05);
	return float4(color * max(soft, brightness - bloomControl.x) / (max(brightness, 0.0001) * range), 1.0);
}

float4 BloomDown(float2 uv : TEXCOORD0) : COLOR
{
	return float4(Downsample(uv, false), 1.0);
}

// Spreads the next smaller level with a 3x3 tent and adds it to this one (secondMap)
float4 BloomUp(float2 uv : TEXCOORD0) : COLOR
{
	const float2 t = sourceTexel.xy;

	float3 sum = Source(uv) * 4.0;
	sum += (Source(uv + float2(-t.x, 0)) + Source(uv + float2(t.x, 0)) + Source(uv + float2(0, -t.y)) + Source(uv + float2(0, t.y))) * 2.0;
	sum += Source(uv - t) + Source(uv + t) + Source(uv + float2(t.x, -t.y)) + Source(uv + float2(-t.x, t.y));

	return float4(tex2D(secondMap, uv).rgb + sum / 16.0 * bloomControl.z, 1.0);
}

// ---- Antialiasing ----
//
// Morphological, after the idea of SMAA: find the edges, follow each one to its ends, and blend the
// pixels along it by the area the straightened edge covers. The area is worked out here instead of
// read from SMAA's precomputed texture; diagonal and corner patterns are not handled.

static const float edgeThreshold = 0.06;
static const int maxSearch = 16;

float Luma(float2 uv)
{
	return dot(Source(uv), luminance);
}

// r: an edge on the left of the pixel, g: one on its top
float4 AaEdges(float2 uv : TEXCOORD0) : COLOR
{
	const float2 t = sourceTexel.xy;

	const float center = Luma(uv);
	const float left = Luma(uv - float2(t.x, 0));
	const float top = Luma(uv - float2(0, t.y));

	const float2 delta = abs(center - float2(left, top));
	float2 edges = step(edgeThreshold, delta);

	// An edge next to a much stronger one is part of its gradient, not an edge of its own
	const float right = Luma(uv + float2(t.x, 0));
	const float bottom = Luma(uv + float2(0, t.y));
	const float leftLeft = Luma(uv - float2(2.0 * t.x, 0));
	const float topTop = Luma(uv - float2(0, 2.0 * t.y));

	const float2 near = max(abs(center - float2(right, bottom)), abs(float2(left, top) - float2(leftLeft, topTop)));
	const float strongest = max(max(delta.x, delta.y), max(near.x, near.y));
	edges *= step(strongest, 2.0 * delta);

	return float4(edges, 0.0, 1.0);
}

// Reads the edges a quarter of a pixel toward the row across the edge, so one bilinear fetch holds
// both rows: 0.75 for this row plus 0.25 for the other. x: edges crossing the line, y: the line.
float2 EdgePair(float2 uv, float2 across, uniform bool isTop)
{
	const float2 edges = tex2Dlod(sourceMap, float4(uv - across * 0.25, 0.0, 0.0)).rg;
	return isTop ? edges.rg : edges.gr;
}

// Splits such a value: x is set for this row, y for the other
float2 SplitCrossing(float value)
{
	const float own = step(0.5, value);
	return float2(own, step(0.125, value - own * 0.75));
}

// The signed side the line leaves to at one end: +1 into this row, -1 into the other, 0 for neither
float Side(float2 crossing)
{
	return crossing.x - crossing.y;
}

// Integral of the straightened edge's height, half a pixel at its end and zero in its middle
float HeightIntegral(float from, float to, float size)
{
	const float a = min(from, size * 0.5);
	const float b = min(to, size * 0.5);
	return 0.5 * ((b - b * b / size) - (a - a * a / size));
}

// x: how much this pixel takes from the one across the edge, y: how much that one takes from this
float2 EdgeWeights(float2 uv, float2 along, float2 across, uniform bool isTop)
{
	float before = 0.0;
	float after = 0.0;
	float2 startCrossing = 0.0;
	float2 endCrossing = 0.0;

	[loop] for (int i = 0; i < maxSearch; ++i)
	{
		startCrossing = SplitCrossing(EdgePair(uv - along * before, across, isTop).x);

		if (startCrossing.x + startCrossing.y > 0.0 || EdgePair(uv - along * (before + 1.0), across, isTop).y < 0.5)
		{
			break;
		}

		before += 1.0;
	}

	[loop] for (int j = 0; j < maxSearch; ++j)
	{
		const float2 next = EdgePair(uv + along * (after + 1.0), across, isTop);
		endCrossing = SplitCrossing(next.x);

		if (endCrossing.x + endCrossing.y > 0.0 || next.y < 0.5)
		{
			break;
		}

		after += 1.0;
	}

	const float size = before + after + 1.0;
	const float first = Side(startCrossing) * HeightIntegral(before, before + 1.0, size);
	const float second = Side(endCrossing) * HeightIntegral(after, after + 1.0, size);

	return float2(max(first, 0.0) + max(second, 0.0), max(-first, 0.0) + max(-second, 0.0));
}

// rg: weights of the top edge, ba: of the left edge
float4 AaWeights(float2 uv : TEXCOORD0) : COLOR
{
	const float2 edges = tex2Dlod(sourceMap, float4(uv, 0.0, 0.0)).rg;
	const float2 x = float2(sourceTexel.x, 0.0);
	const float2 y = float2(0.0, sourceTexel.y);
	float4 weights = 0.0;

	[branch] if (edges.g > 0.5)
	{
		weights.rg = EdgeWeights(uv, x, y, true);
	}

	[branch] if (edges.r > 0.5)
	{
		weights.ba = EdgeWeights(uv, y, x, false);
	}

	return weights;
}

// sourceMap is the scene, secondMap the weights
float4 AaBlend(float2 uv : TEXCOORD0) : COLOR
{
	const float2 x = float2(sourceTexel.x, 0.0);
	const float2 y = float2(0.0, sourceTexel.y);

	const float4 own = tex2D(secondMap, uv);
	const float top = own.r;
	const float left = own.b;
	const float bottom = tex2D(secondMap, uv + y).g;
	const float right = tex2D(secondMap, uv + x).a;

	// Only the stronger direction, blending both would blur corners
	const bool isHorizontal = max(left, right) > max(top, bottom);
	const float2 offset = isHorizontal ? x : y;
	const float2 weights = isHorizontal ? float2(left, right) : float2(top, bottom);

	const float3 center = Source(uv);
	const float3 blended = center * (1.0 - weights.x - weights.y) + Source(uv - offset) * weights.x + Source(uv + offset) * weights.y;

	return float4(blended, 1.0);
}

// Sharpens less where the neighbourhood already has contrast or is close to black or white, so
// edges get no halo and noise in the dark stays quiet
float3 SharpenFrom(float3 center, float3 up, float3 down, float3 left, float3 right)
{
	const float3 low = min(center, min(min(up, down), min(left, right)));
	const float3 high = max(center, max(max(up, down), max(left, right)));

	const float3 room = sqrt(saturate(min(low, 1.0 - high) / max(high, 0.0001)));
	const float3 weight = room * -0.2 * gradeControl.w;

	return saturate((center + (up + down + left + right) * weight) / (1.0 + 4.0 * weight));
}

// ---- Light quality ----
//
// For graphics chips without memory of their own, where each pass over the whole picture is dear. One
// pass smooths the edges, sharpens the rest, adds the atmosphere and finishes the picture. It looks along an edge for its ends as the passes
// above do, but in growing steps, and shifts the pixel's own read across the edge instead of blending
// by exact areas (the idea of FXAA).

static const int lightSteps = 6;
static const float lightReach[lightSteps] = { 1.0, 2.0, 3.0, 5.0, 8.0, 12.0 };

float3 Smooth(float2 uv)
{
	const float2 t = sourceTexel.xy;
	const float3 color = Source(uv);

	const float center = dot(color, luminance);
	const float3 upColor = Source(uv - float2(0, t.y));
	const float3 downColor = Source(uv + float2(0, t.y));
	const float3 leftColor = Source(uv - float2(t.x, 0));
	const float3 rightColor = Source(uv + float2(t.x, 0));
	const float up = dot(upColor, luminance);
	const float down = dot(downColor, luminance);
	const float left = dot(leftColor, luminance);
	const float right = dot(rightColor, luminance);
	const float range = max(center, max(max(up, down), max(left, right))) - min(center, min(min(up, down), min(left, right)));
	float3 result = color;

	[branch] if (range > edgeThreshold)
	{
		const float upLeft = Luma(uv - t);
		const float downRight = Luma(uv + t);
		const float upRight = Luma(uv + float2(t.x, -t.y));
		const float downLeft = Luma(uv + float2(-t.x, t.y));

		const float acrossRows = abs(up + down - 2.0 * center) * 2.0 + abs(upLeft + downLeft - 2.0 * left) + abs(upRight + downRight - 2.0 * right);
		const float acrossColumns = abs(left + right - 2.0 * center) * 2.0 + abs(upLeft + upRight - 2.0 * up) + abs(downLeft + downRight - 2.0 * down);
		const bool isHorizontal = acrossRows >= acrossColumns;

		const float before = isHorizontal ? up : left;
		const float after = isHorizontal ? down : right;
		const float2 along = isHorizontal ? float2(t.x, 0) : float2(0, t.y);
		const bool isBefore = abs(before - center) >= abs(after - center);
		const float2 across = (isHorizontal ? float2(0, t.y) : float2(t.x, 0)) * (isBefore ? -1.0 : 1.0);

		// Between the two rows, where a bilinear read holds half of each
		const float middle = (center + (isBefore ? before : after)) * 0.5;
		const float gradient = abs((isBefore ? before : after) - center) * 0.25;
		const float2 start = uv + across * 0.5;
		float2 ends = 0.0;
		float2 reach = lightReach[lightSteps - 1];
		float2 isOpen = 1.0;

		[loop] for (int i = 0; i < lightSteps && isOpen.x + isOpen.y > 0.0; ++i)
		{
			const float2 there = float2(Luma(start - along * lightReach[i]), Luma(start + along * lightReach[i])) - middle;
			ends = lerp(ends, there, isOpen);
			reach = lerp(reach, lightReach[i], isOpen);
			isOpen *= step(abs(there), gradient);
		}

		// Only the end where the line turns to the other side of this pixel moves it
		const bool isFirst = reach.x < reach.y;
		const float end = isFirst ? ends.x : ends.y;
		const float isTurning = step((center - middle) * end, 0.0) * (1.0 - (isFirst ? isOpen.x : isOpen.y));
		float offset = isTurning * (0.5 - min(reach.x, reach.y) / (reach.x + reach.y));

		// A single pixel that stands out has no line to follow
		const float around = (2.0 * (up + down + left + right) + upLeft + upRight + downLeft + downRight) / 12.0;
		const float lonely = smoothstep(0.0, 1.0, saturate(abs(around - center) / range));
		offset = max(offset, lonely * lonely * 0.4);

		result = Source(uv + across * offset);
	}

	return SharpenFrom(result, upColor, downColor, leftColor, rightColor);
}

// ---- Composite ----

float3 Sharpen(float2 uv, float3 center)
{
	const float2 t = sourceTexel.xy;

	return SharpenFrom(center, Source(uv - float2(0, t.y)), Source(uv + float2(0, t.y)), Source(uv - float2(t.x, 0)), Source(uv + float2(t.x, 0)));
}

// Contrast that only goes up: the shadows stay where they are, so nothing gets lost in the dark, and
// the middle moves away from them. The highlights stay as well, or a bright sky burns out
float3 LiftingContrast(float3 color, float amount)
{
	return saturate(color + amount * 2.0 * color * color * (1.0 - color) * (1.0 - color));
}

float3 Grade(float3 color)
{
	color = LiftingContrast(color, gradeControl.x);

	// Saturation reaches muted colours first, so blood and lamps do not clip
	const float luma = dot(color, luminance);
	const float chroma = max(color.r, max(color.g, color.b)) - min(color.r, min(color.g, color.b));
	const float amount = gradeControl.y > 0.0 ? gradeControl.y * (1.0 - chroma) : gradeControl.y;
	color = lerp(luma, color, 1.0 + amount);

	// Cool shadows against warm highlights, neither changes the brightness much
	const float3 cool = float3(-0.035, 0.005, 0.045);
	const float3 warm = float3(0.040, 0.008, -0.040);
	const float shade = saturate(luma);
	color += (cool * (1.0 - shade) * shade * 2.0 + warm * shade * shade) * gradeControl.z;

	return saturate(color);
}

float Noise(float2 pixel, float seed)
{
	return frac(52.9829189 * frac(dot(pixel + seed * float2(47.0, 17.0), float2(0.06711056, 0.00583715))));
}

float Hash(float2 pixel, float seed)
{
	const float3 p = frac(float3(pixel.xyx) * 0.1031 + seed * 0.137);
	const float3 q = p + dot(p, p.yzx + 33.33);
	return frac((q.x + q.y) * q.z);
}

// Haze, painted or drawn by the engine, takes the difference between near things and what is around
// them. This gives some of it back: a place gets brighter or darker by how much it differs from the
// blurred picture. Large steps such as a roof against the sky already have it and would get a halo,
// so the effect has a limit. Darker counts for less, or dark maps would lose their shadows.
float3 Clarify(float2 uv, float3 color)
{
	const float luma = dot(color, luminance);
	const float around = dot(tex2Dlod(hazeMap, float4(uv, 0.0, 0.0)).rgb, luminance);
	const float difference = luma - around;
	const float change = difference / (1.0 + 6.0 * abs(difference)) * (difference > 0.0 ? 1.0 : 0.6);
	const float wanted = luma + change * lutControl.w * saturate(luma * 6.0) * (1.0 - luma);

	return color * (max(wanted, 0.0) / max(luma, 0.001));
}

float3 Finish(float2 uv, float3 color, float3 glow)
{
	[branch] if (lutControl.w > 0.0)
	{
		color = Clarify(uv, color);
	}

	// Screen instead of add: the scene has no range above white to add into
	// A lamp fills little of the picture and keeps its glow, a sky fills much of it and would lie over
	// everything in front of it like a veil
	const float3 bloom = saturate(glow / (1.0 + 1.5 * glow) * filmControl.w);
	color = 1.0 - (1.0 - color) * (1.0 - bloom);

	color = Grade(color);

	[branch] if (lutControl.z > 0.0)
	{
		color = lerp(color, tex3Dlod(lutMap, float4(color * lutControl.x + lutControl.y, 0.0)).rgb, lutControl.z);
	}

	const float2 fromCenter = uv - 0.5;
	color *= 1.0 - filmControl.y * smoothstep(0.15, 0.6, dot(fromCenter, fromCenter));

	// Grain sits in the mid tones, black and white stay clean
	const float2 pixel = floor(uv * sourceTexel.zw);
	const float luma = dot(color, luminance);
	color += (Hash(pixel, filmControl.z) - 0.5) * filmControl.x * sqrt(saturate(luma)) * (1.0 - 0.5 * luma);

	// Less than one step of 8 bit, hides the bands the curve and the vignette would show
	color += (Noise(pixel, filmControl.z) - 0.5) / 255.0;

	return saturate(color);
}

// sourceMap is the antialiased scene, secondMap the bloom
float4 Composite(float2 uv : TEXCOORD0) : COLOR
{
	float3 color = Source(uv);

	[branch] if (gradeControl.w > 0.0)
	{
		color = Sharpen(uv, color);
	}

	return float4(Finish(uv, color, tex2Dlod(secondMap, float4(uv, 0.0, 0.0)).rgb), 1.0);
}

sampler2D glowMap : register(s6);

// sourceMap is the scene as the engine drew it and secondMap the occlusion, or sourceMap is the calm picture that has all of it
float4 CompositeLight(float2 uv : TEXCOORD0) : COLOR
{
	float3 color = 0.0;

	[branch] if (calmControl.x > 0.0)
	{
		color = Sharpen(uv, Source(uv));
	}
	else
	{
		color = AddAtmosphere(uv, Smooth(uv), true);
	}

	return float4(Finish(uv, color, tex2Dlod(glowMap, float4(uv, 0.0, 0.0)).rgb), 1.0);
}
