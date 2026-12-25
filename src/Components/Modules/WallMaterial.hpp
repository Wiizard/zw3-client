#pragma once

#include "ModelMaterial.hpp"

// What models got, for walls and floors with a gloss image: metal, tiles and concrete differ by how
// they shine, and not only by their colour.
//
// - The highlight of the sun or a lamp gets dimmer the wider it is.
// - Reflections follow the light the map was built with, a dark corner no longer reflects like a lit one.
// - The lamps a map was built with had no highlight at all, for only their light is left of them. The
//   lightmap also knows from where most of it comes, which is enough for one.
// - Converted maps have a black gloss image on most of their walls, and nothing shines there at all. In
//   truth nothing is without a reflection, so such a wall gets a faint one that follows its colour image.
namespace Components::WallMaterial
{
	struct Tuning
	{
		ModelMaterial::Tuning surface;
		float lampStrength = 0.6f;
		float lampSize = 0.012f; // Lamps are no points, and the direction is a mean of several
		// Of a wall with a black gloss image: what is painted black, and how much more there is of it in
		// white. The engine squares the first and takes a third of that at most.
		float faintest = 0.22f, faintestSlope = 0.53f;
		float roughest = 0.15f, roughestSlope = 0.4f;
	};

	struct Result
	{
		ModelMaterial::Tokens tokens;
		bool hasHighlight = false, hasLamps = false, hasBase = false;
	};

	// Where the gloss image is read, when a wall may get a gloss of its own there. What one can see
	// through may not, for its reflection would also show where nothing is.
	inline std::size_t FindBase(const ModelMaterial::Detail::Shader& shader, std::size_t before)
	{
		using namespace ModelMaterial::Detail;
		constexpr std::uint32_t colourOut = 8;
		const auto& all = shader.instructions;

		if (shader.colour == none || shader.gloss == none || shader.reflectionScale == none)
		{
			return none;
		}

		const auto colour = shader.Load(shader.colour), gloss = shader.Load(shader.gloss);

		if (colour == none || gloss == none || gloss >= before || all[colour].opcode != Tex || all[gloss].opcode != Tex
			|| Type(shader.Operand(all[gloss], 0)) != Temp || Mask(shader.Operand(all[gloss], 0)) != 15
			|| Type(shader.Operand(all[gloss], 1)) != Input || shader.Operand(all[colour], 1) != shader.Operand(all[gloss], 1))
		{
			return none;
		}

		for (const auto& i : all)
		{
			if (i.opcode == Dcl || i.opcode == Def || i.size < 2) continue;
			const auto written = shader.Operand(i, 0);

			if (Type(written) == colourOut && Number(written) == 0 && Mask(written) & maskW)
			{
				return i.opcode == Mov && Mask(written) == maskW && Type(shader.Operand(i, 1)) == Constant ? gloss : none;
			}
		}

		return none;
	}

	inline void EmitBaseConstants(ModelMaterial::Tokens& code, std::uint32_t weights, std::uint32_t painted, std::uint32_t limits, const Tuning& tuning)
	{
		using namespace ModelMaterial::Detail;
		EmitConstant(code, Number(weights), 0.2126f, 0.7152f, 0.0722f, 8.0f);
		EmitConstant(code, Number(painted), tuning.faintestSlope, tuning.faintest, tuning.roughestSlope, tuning.roughest);
		EmitConstant(code, Number(limits), 1.0f, 3.0f, 0.0f, 0.0f);
	}

	// A gloss from the colour of the wall, right after its gloss image was read. Uses a and b, and leaves in own.x how much of it is this one.
	inline void EmitBase(ModelMaterial::Tokens& code, const ModelMaterial::Detail::Shader& shader, const std::uint32_t* read, std::uint32_t a, std::uint32_t b, std::uint32_t own, std::uint32_t weights, std::uint32_t painted, std::uint32_t limits)
	{
		using namespace ModelMaterial::Detail;
		enum : std::uint32_t { X, Y, Z, W };
		const auto to = [](std::uint32_t reg, std::uint32_t mask) { return To(Number(reg), mask); };
		const auto shine = Register(Temp, Number(read[1]));
		Emit(code, Tex, { to(a, 15), read[2], From(Register(Sampler, shader.colour)) });
		Emit(code, Dp3, { to(a, 1), From(a), From(weights) });

		// Only where the gloss image is black, and the wall itself is not
		Emit(code, Dp3, { to(b, 1), From(shine), Only(weights, W) });
		Emit(code, Mov, { to(b, 4), Only(Register(Constant, shader.reflectionScale), W) });
		Emit(code, Add, { to(b, 1) | saturate, Only(limits, X), Only(b, X) | negate });
		Emit(code, Mul, { to(b, 2) | saturate, Only(a, X), Only(weights, W) });
		Emit(code, Mul, { to(b, 1), Only(b, X), Only(b, Y) });

		// Converted materials say with a 3 or 4 here that they bring a gloss in another way. The usual is 2.
		Emit(code, Add, { to(b, 4) | saturate, Only(limits, Y), Only(b, Z) | negate });
		Emit(code, Mul, { to(b, 1), Only(b, X), Only(b, Z) });
		Emit(code, Mov, { to(own, 1), Only(b, X) });

		Emit(code, Mad, { to(a, 2), Only(a, X), Only(painted, X), Only(painted, Y) });
		Emit(code, Mad, { to(a, 4), Only(a, X), Only(painted, Z), Only(painted, W) });
		Emit(code, Mad, { to(shine, maskXYZ), Only(b, X), Only(a, Y), From(shine) });
		Emit(code, Add, { to(a, 4), Only(a, Z), Only(shine, W) | negate });
		Emit(code, Mad, { to(shine, maskW), Only(b, X), Only(a, Z), Only(shine, W) });
	}

	// The light in light.x, as a share of the usual, becomes how much of the reflection stays, in a.x. Nobody
	// painted that of a wall with a black gloss image to fit its place, so in the dark there is none. Uses a.y.
	inline void EmitShare(ModelMaterial::Tokens& code, std::uint32_t light, std::uint32_t darkest, std::uint32_t brightest, std::uint32_t a, std::uint32_t own, std::uint32_t limits, bool hasBase)
	{
		using namespace ModelMaterial::Detail;
		const auto at = Number(a);
		if (hasBase) Emit(code, Min, { To(at, 2), light, Only(limits, 0) });
		Emit(code, Max, { To(at, 1), light, darkest });
		Emit(code, Min, { To(at, 1), Only(a, 0), brightest });
		if (!hasBase) return;
		Emit(code, Add, { To(at, 2), Only(a, 1), Only(a, 0) | negate });
		Emit(code, Mad, { To(at, 1), Only(own, 0), Only(a, 1), Only(a, 0) });
	}

	// Converted maps have shaders of their own. Their lightmap has four pictures above each other: the light
	// from everywhere, that of the lamps, where it comes from, and more that is of no use here. Some already
	// light a wall by its gloss, but only one whose material says so. All others go the way of the engine.
	inline std::optional<Result> ImprovePacked(const std::uint32_t* tokens, std::size_t count, const ModelMaterial::Detail::Shader& shader, const Tuning& tuning)
	{
		using namespace ModelMaterial::Detail;
		enum : std::uint32_t { X, Y, Z, W };
		const auto& all = shader.instructions;

		if (shader.exposure == none || shader.gloss == none || std::popcount(shader.temps) > 28 || shader.constants.count() + 5 > shader.constants.size())
		{
			return {};
		}

		// The reflection whose blur comes from the gloss image is the engine's
		const auto gloss = shader.Load(shader.gloss);
		std::size_t load = none;

		for (std::size_t n = 0; n < all.size() && gloss != none; ++n)
		{
			if (all[n].opcode != TexLdl || !Is(shader.Operand(all[n], 2), Sampler, shader.reflections) || Type(shader.Operand(all[n], 0)) != Temp
				|| (Mask(shader.Operand(all[n], 0)) & maskXYZ) != maskXYZ || Type(shader.Operand(all[n], 1)) != Temp || (shader.Operand(all[n], 1) >> 16 & 0xFF) != swizzleXYZW)
			{
				continue;
			}

			const auto blur = shader.Writer(n, Number(shader.Operand(all[n], 1)), maskW);
			if (blur == none || all[blur].opcode != Mad || !Is(shader.Operand(all[blur], 1), Temp, Number(shader.Operand(all[gloss], 0)))) continue;
			if (shader.Writer(blur, Number(shader.Operand(all[blur], 1)), maskW) == gloss) load = n;
		}

		std::uint32_t coordinates = none;
		int depth = 0;

		for (std::size_t n = 0; n < all.size(); ++n)
		{
			switch (all[n].opcode)
			{
			case 27: case 38: case 40: case 41: // loop, rep, if, ifc
				depth += n < gloss;
				break;
			case 29: case 39: case 43: // endloop, endrep, endif
				depth -= n < gloss;
				break;
			case 25: case 26: case 28: case 30: // call, callnz, ret, label
				return {};
			case Dcl:
				if (Type(shader.Operand(all[n], 1)) == Input && (shader.Operand(all[n], 0) & 31) == 5 && (shader.Operand(all[n], 0) >> 16 & 15) == 0 && Mask(shader.Operand(all[n], 1)) == 15)
				{
					coordinates = Number(shader.Operand(all[n], 1));
				}
				break;
			default:
				break;
			}
		}

		if (load == none || coordinates == none || depth != 0)
		{
			return {};
		}

		// Later ones have several lightmaps next to each other, and which one it is in here
		bool isShifted = false;

		for (const auto& i : all)
		{
			if (i.opcode == Dcl || i.opcode == Def) continue;
			for (std::size_t n = 1; n + 1 < i.size; ++n) isShifted |= shader.Operand(i, n) == Only(Register(Constant, shader.exposure), Y);
		}

		auto temps = shader.temps;
		auto constants = shader.constants;
		const auto takeTemp = [&temps]
		{
			const auto number = static_cast<std::uint32_t>(std::countr_one(temps));
			temps |= 1u << number;
			return Register(Temp, number);
		};
		const auto takeConstant = [&constants]
		{
			std::uint32_t number = 0;
			while (constants[number]) ++number;
			constants.set(number);
			return Register(Constant, number);
		};
		const auto to = [](std::uint32_t reg, std::uint32_t mask) { return To(Number(reg), mask); };
		const auto a = takeTemp(), b = takeTemp(), c = takeTemp(), own = takeTemp();
		const auto weights = takeConstant(), painted = takeConstant(), limits = takeConstant(), strips = takeConstant(), range = takeConstant();
		const auto base = FindBase(shader, load);

		Result result{ {}, false, false, base != none };
		auto& code = result.tokens;
		code.reserve(count + 250);
		code.assign(tokens, tokens + all.front().at);
		EmitBaseConstants(code, weights, painted, limits, tuning);
		EmitConstant(code, Number(strips), 0.25f, 0.0f, 0.000001f, 0.0f);
		EmitConstant(code, Number(range), 1.0f / tuning.surface.lightReference, tuning.surface.darkestReflection, tuning.surface.brightestReflection, 0.0f);

		for (std::size_t n = 0; n < all.size(); ++n)
		{
			const auto* const from = tokens + all[n].at;
			code.insert(code.end(), from, from + all[n].size);

			if (n == base)
			{
				EmitBase(code, shader, from, a, b, own, weights, painted, limits);
			}

			if (n != load)
			{
				continue;
			}

			// The first two pictures, each with a scale as its fourth part
			const auto place = Register(Input, coordinates), exposure = Register(Constant, shader.exposure), sampler = From(Register(Sampler, shader.packedLight));
			Emit(code, Mov, { to(a, 12), Only(strips, Y) });
			if (isShifted) Emit(code, Add, { to(a, 1), Only(place, Z), Only(exposure, Y) });
			else Emit(code, Mov, { to(a, 1), Only(place, Z) });
			Emit(code, Mul, { to(a, 2), Only(place, W), Only(strips, X) });
			Emit(code, TexLdl, { to(b, 15), From(a), sampler });
			Emit(code, Add, { to(a, 2), Only(a, Y), Only(strips, X) });
			Emit(code, TexLdl, { to(c, 15), From(a), sampler });

			for (const auto light : { b, c })
			{
				Emit(code, Add, { to(light, maskW), Only(light, W), Only(strips, Z) });
				Emit(code, Rcp, { to(light, maskW), Only(light, W) });
				Emit(code, Mul, { to(light, maskXYZ), From(light), Only(light, W) });
			}

			// This is the light itself and not its square root, which the engine's lightmap has
			Emit(code, Add, { to(b, maskXYZ), From(b), From(c) });
			Emit(code, Dp3, { to(a, 1), From(b), From(weights) });
			Emit(code, Mul, { to(a, 1), Only(a, X), Only(exposure, X) });
			Emit(code, Max, { to(a, 1), Only(a, X), Only(strips, Z) });
			Emit(code, Rsq, { to(a, 2), Only(a, X) });
			Emit(code, Mul, { to(a, 1), Only(a, X), Only(a, Y) });
			Emit(code, Mul, { to(a, 1), Only(a, X), Only(range, X) });
			EmitShare(code, Only(a, X), Only(range, Y), Only(range, Z), a, own, limits, base != none);
			Emit(code, Mul, { To(Number(from[1]), maskXYZ), From(Register(Temp, Number(from[1]))), Only(a, X) });
		}

		code.push_back(End);
		return result;
	}

	// Nothing for a shader without a lightmap or a gloss image, or that reads differently than expected
	inline std::optional<Result> Improve(const std::uint32_t* tokens, std::size_t count, const Tuning& tuning = {})
	{
		using namespace ModelMaterial::Detail;
		Shader shader{ tokens, {} };

		if (count < 2 || tokens[0] != version30 || !shader.Read(count) || shader.reflections == none)
		{
			return {};
		}

		if (shader.packedLight != none)
		{
			return ImprovePacked(tokens, count, shader, tuning);
		}

		if (shader.bakedLight == none
			|| std::popcount(shader.temps) > 25 || shader.constants.count() + 10 > shader.constants.size())
		{
			return {};
		}

		const auto& all = shader.instructions;
		const auto load = shader.Load(shader.reflections);

		// The direction with the blur that fits the gloss as its fourth part, 6 - 8 * gloss
		if (load == none || all[load].opcode != TexLdl || Type(shader.Operand(all[load], 0)) != Temp || (Mask(shader.Operand(all[load], 0)) & maskXYZ) != maskXYZ
			|| Type(shader.Operand(all[load], 1)) != Temp || (shader.Operand(all[load], 1) >> 16 & 0xFF) != swizzleXYZW)
		{
			return {};
		}

		// The direction is the view mirrored by the normal: normal * -twice the cosine + view
		const auto directionAt = Number(shader.Operand(all[load], 1));
		const auto mirrored = shader.Writer(load, directionAt, maskXYZ);
		std::size_t normalised = none;
		std::uint32_t normal = none;

		if (mirrored == none || all[mirrored].opcode != Mad)
		{
			return {};
		}

		for (const auto operand : { shader.Operand(all[mirrored], 1), shader.Operand(all[mirrored], 2) })
		{
			if (Type(operand) != Temp || (operand >> 16 & 0xFF) != swizzleXYZW || operand & modifiers) continue;
			const auto writer = shader.Writer(mirrored, Number(operand), maskXYZ);

			if (writer != none && all[writer].opcode == Nrm && Mask(shader.Operand(all[writer], 0)) == maskXYZ)
			{
				normal = Number(operand);
				normalised = writer;
			}
		}

		if (normalised == none)
		{
			return {};
		}

		// The coordinates of the lightmap, and the space of the image its directions are in
		std::uint32_t coordinates = none, up = none, along = none, across = none;
		int depth = 0;

		for (std::size_t n = 0; n < all.size(); ++n)
		{
			switch (all[n].opcode)
			{
			case 27: case 38: case 40: case 41: // loop, rep, if, ifc
				depth += n < normalised;
				break;
			case 29: case 39: case 43: // endloop, endrep, endif
				depth -= n < normalised;
				break;
			case 25: case 26: case 28: case 30: // call, callnz, ret, label
				return {};
			case Dcl:
			{
				const auto usage = shader.Operand(all[n], 0), declared = shader.Operand(all[n], 1);
				if (Type(declared) != Input || (usage & 31) != 5) break;
				const auto index = usage >> 16 & 15;
				if (index == 0 && Mask(declared) == 15) coordinates = Number(declared);
				if (index == 1 && (Mask(declared) & maskXYZ) == maskXYZ) up = Number(declared);
				if (index == 2 && (Mask(declared) & maskXYZ) == maskXYZ) across = Number(declared);
				if (index == 3 && (Mask(declared) & maskXYZ) == maskXYZ) along = Number(declared);
				break;
			}
			default:
				break;
			}
		}

		// Within a branch the turn of the normal cannot be measured
		if (coordinates == none || depth != 0)
		{
			return {};
		}

		const auto found = FindHighlights(shader);
		const bool hasHighlight = !found.at.empty() && found.exponent != none && normalised < found.at.front();
		const bool hasLamps = up != none && along != none && across != none;
		const auto base = FindBase(shader, load);
		const auto takeTemp = [&shader]
		{
			const auto number = static_cast<std::uint32_t>(std::countr_one(shader.temps));
			shader.temps |= 1u << number;
			return Register(Temp, number);
		};
		const auto takeConstant = [&shader]
		{
			std::uint32_t number = 0;
			while (shader.constants[number]) ++number;
			shader.constants.set(number);
			return Register(Constant, number);
		};
		enum : std::uint32_t { X, Y, Z, W };
		const auto kept = takeTemp(), a = takeTemp(), b = takeTemp(), even = takeTemp(), lamp = takeTemp(), direction = takeTemp(), own = takeTemp(); // kept: x turn, y exponent, z light around, w lamp
		const auto c0 = takeConstant(), c1 = takeConstant(), light = takeConstant(), half = takeConstant(), decode = takeConstant(), gloss = takeConstant(), last = takeConstant(), weights = takeConstant(), painted = takeConstant(), limits = takeConstant();
		const auto to = [](std::uint32_t reg, std::uint32_t mask) { return To(Number(reg), mask); };

		Result result{ {}, hasHighlight, hasLamps, base != none };
		auto& code = result.tokens;
		code.reserve(count + 400);
		code.assign(tokens, tokens + all.front().at);

		const auto& surface = tuning.surface;
		EmitConstant(code, Number(c0), 0.69314718f, 0.5f, 0.2f, 1.0f);
		EmitConstant(code, Number(c1), 1.0f / surface.glossReference, surface.dimmest, surface.brightest, surface.brightestReflection);
		// The lightmap has the square root of the light
		EmitConstant(code, Number(light), 0.2126f / surface.lightReference, 0.7152f / surface.lightReference, 0.0722f / surface.lightReference, surface.darkestReflection);
		EmitConstant(code, Number(half), 1.0f, 0.5f, 0.0f, tuning.lampStrength);
		EmitConstant(code, Number(decode), 4.08f, 4.06451607f, -2.08f, -2.06451607f);
		EmitConstant(code, Number(gloss), -9.3775177f / 8.0f, 9.3775177f * 6.0f / 8.0f, 7.0f, tuning.lampSize);
		EmitConstant(code, Number(last), 1.0f / 0.69314718f, 0.00001f, 0.0f, 0.0f);

		if (base != none)
		{
			EmitBaseConstants(code, weights, painted, limits, tuning);
		}

		for (std::size_t n = 0; n < all.size(); ++n)
		{
			const auto* const from = tokens + all[n].at;

			if (hasHighlight && std::ranges::find(found.at, n) != found.at.end())
			{
				Emit(code, Mov, { to(a, 1), Only(kept, X) });
				EmitHighlight(code, from[1], from[2], Only(kept, Y), a, c0, c1);
				continue;
			}

			if (n == load && hasLamps)
			{
				// Most shaders load the reflection over its direction
				Emit(code, Mov, { to(direction, 15), From(Register(Temp, directionAt)) });
			}

			code.insert(code.end(), from, from + all[n].size);

			if (n == base)
			{
				EmitBase(code, shader, from, a, b, own, weights, painted, limits);
			}

			if (n == normalised)
			{
				EmitTurn(code, Register(Temp, normal), a, b, c0);
				Emit(code, Mov, { to(kept, 1), Only(a, X) });
			}

			if (n == found.exponent && hasHighlight)
			{
				const auto component = static_cast<std::uint32_t>(std::countr_zero(found.exponentMask));
				Emit(code, Mov, { to(kept, 2), Only(Register(Temp, Number(from[1])), component) });
			}

			if (n != load)
			{
				continue;
			}

			// The upper half of the lightmap has the light from everywhere, the lower one that of the
			// lamps. The fourth parts are the direction of the latter.
			constexpr std::uint32_t swizzleZWZZ = 0xAE, swizzleXYZZ = 0xA4, swizzleZYZZ = 0xA6;
			const auto place = Register(Input, coordinates);
			const auto loaded = Register(Temp, Number(from[1]));
			const auto sampler = From(Register(Sampler, shader.bakedLight));
			Emit(code, Mul, { to(a, 15), From(place, swizzleZWZZ), From(half, swizzleXYZZ) });
			Emit(code, TexLdl, { to(even, 15), From(a), sampler });
			Emit(code, Add, { to(a, 15), From(a), From(half, swizzleZYZZ) });
			Emit(code, TexLdl, { to(lamp, 15), From(a), sampler });

			Emit(code, Add, { to(a, maskXYZ), From(even), From(lamp) });
			Emit(code, Dp3, { to(kept, 4), From(a), From(light) });
			Emit(code, Dp3, { to(kept, 8), From(lamp), From(light) });
			EmitShare(code, Only(kept, Z), Only(light, W), Only(c1, W), a, own, limits, base != none);
			Emit(code, Mul, { To(Number(loaded), maskXYZ), From(loaded), Only(a, X) });

			if (!hasLamps)
			{
				continue;
			}

			// How much of the light has this direction. Light from everywhere has no highlight.
			Emit(code, Max, { to(a, 1), Only(kept, Z), Only(last, Y) });
			Emit(code, Rcp, { to(a, 1), Only(a, X) });
			Emit(code, Mul, { to(a, 1), Only(a, X), Only(kept, W) });
			Emit(code, Mul, { to(kept, 8), Only(a, X), Only(a, X) });
			Emit(code, Mul, { to(kept, 8), Only(kept, W), Only(half, W) });
			Emit(code, Mul, { to(lamp, maskXYZ), From(lamp), From(lamp) });
			Emit(code, Mul, { to(lamp, maskXYZ), From(lamp), Only(kept, W) });

			// The direction in the world, as the shader does it with the normal
			Emit(code, Mad, { to(a, 1), Only(even, W), Only(decode, X), Only(decode, Z) });
			Emit(code, Mad, { to(a, 2), Only(lamp, W), Only(decode, Y), Only(decode, W) });
			Emit(code, Mov, { to(b, maskXYZ), From(Register(Input, up)) });
			Emit(code, Mad, { to(b, maskXYZ), Only(a, X), From(Register(Input, along)), From(b) });
			Emit(code, Mad, { to(b, maskXYZ), Only(a, Y), From(Register(Input, across)), From(b) });
			Emit(code, Nrm, { to(a, maskXYZ), From(b) });
			Emit(code, Dp3, { to(b, 1), From(direction), From(a) });

			// The exponent back from the blur, and the highlight's own distance from it
			Emit(code, Mad, { to(b, 2), Only(direction, W), Only(gloss, X), Only(gloss, Y) });
			Emit(code, Exp, { to(b, 2), Only(b, Y) });
			Emit(code, Add, { to(b, 2), Only(b, Y), Only(gloss, Z) });
			Emit(code, Add, { to(b, 1), Only(b, X), Only(c0, W) | negate });
			Emit(code, Mul, { to(b, 1), Only(b, X), Only(b, Y) });
			Emit(code, Mul, { to(b, 1), Only(b, X), Only(last, X) });
			Emit(code, Add, { to(a, 1), Only(kept, X), Only(gloss, W) });
			EmitHighlight(code, to(b, 1), Only(b, X), Only(b, Y), a, c0, c1);

			// The shader squares what comes from the reflection, so the sum gets its root
			Emit(code, Mul, { to(lamp, maskXYZ), From(lamp), Only(b, X) });
			Emit(code, Mad, { to(lamp, maskXYZ), From(loaded), From(loaded), From(lamp) });
			Emit(code, Max, { to(lamp, maskXYZ), From(lamp), Only(last, Y) });
			for (std::uint32_t part = 0; part < 3; ++part) Emit(code, Rsq, { to(a, 1u << part), Only(lamp, part) });
			Emit(code, Mul, { To(Number(loaded), maskXYZ), From(lamp), From(a) });
		}

		code.push_back(End);
		return result;
	}
}
