#pragma once

#include <algorithm>
#include <bit>
#include <bitset>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string_view>
#include <vector>

// Rewrites the pixel shaders models are lit with. All of the engine's variants, some thousand,
// come from the same source, so the places are found in the compiled code instead of by name.
//
// - The highlight of a light was as bright on cloth as on polished steel, only wider. It now gets
//   dimmer the wider it is, with a bright middle that runs out softly, as measured surfaces have.
// - Where the normal turns within a pixel the highlight widens, which would flicker otherwise.
// - Reflections were as bright in a dark corner as outside. They now follow the light around, from
//   all sides together: a gun turns with the view, and its colour must not change with that.
namespace Components::ModelMaterial
{
	using Tokens = std::vector<std::uint32_t>;

	struct Tuning
	{
		float glossReference = 28.0f; // The highlight that keeps its brightness, as exponent
		float dimmest = 0.5f;
		float brightest = 3.0f;
		float lightReference = 0.35f; // The surrounding light that leaves reflections as they are
		float darkestReflection = 0.45f;
		float brightestReflection = 1.25f;
	};

	namespace Detail
	{
		enum Opcode : std::uint32_t
		{
			Mov = 1, Add = 2, Mad = 4, Mul = 5, Rcp = 6, Rsq = 7, Dp3 = 8, Min = 10, Max = 11, Exp = 14,
			Abs = 35, Nrm = 36, Dcl = 31, Tex = 66, Def = 81, Dsx = 91, Dsy = 92, TexLdl = 95, Comment = 0xFFFE, End = 0xFFFF,
		};

		enum RegisterType : std::uint32_t { Temp = 0, Input = 1, Constant = 2, Sampler = 10 };

		constexpr std::uint32_t version30 = 0xFFFF0300;
		constexpr std::uint32_t none = ~0u;
		constexpr std::uint32_t saturate = 1u << 20;
		constexpr std::uint32_t negate = 1u << 24;
		constexpr std::uint32_t absolute = 11u << 24;
		constexpr std::uint32_t modifiers = 15u << 24;
		constexpr std::uint32_t maskXYZ = 7, maskW = 8;
		constexpr std::uint32_t swizzleXYZW = 0xE4, swizzleXYYY = 0x54;

		constexpr std::uint32_t Type(std::uint32_t token) { return (token >> 28 & 7) | (token >> 8 & 0x18); }
		constexpr std::uint32_t Number(std::uint32_t token) { return token & 0x7FF; }
		constexpr std::uint32_t Mask(std::uint32_t token) { return token >> 16 & 15; }
		constexpr bool Is(std::uint32_t token, std::uint32_t type, std::uint32_t number) { return Type(token) == type && Number(token) == number; }

		constexpr std::uint32_t Register(std::uint32_t type, std::uint32_t number) { return 1u << 31 | (type & 7) << 28 | (type & 0x18) << 8 | number; }
		constexpr std::uint32_t To(std::uint32_t number, std::uint32_t mask) { return Register(Temp, number) | mask << 16; }
		constexpr std::uint32_t From(std::uint32_t reg, std::uint32_t swizzle = swizzleXYZW) { return reg | swizzle << 16; }

		// One component for all four
		constexpr std::uint32_t Only(std::uint32_t reg, std::uint32_t component) { return From(reg, component * 0x55); }

		struct Instruction
		{
			std::size_t at = 0, size = 0; // In tokens, the opcode's included
			std::uint32_t opcode = 0;
		};

		inline void Emit(Tokens& code, std::uint32_t opcode, std::initializer_list<std::uint32_t> operands)
		{
			code.push_back(opcode | static_cast<std::uint32_t>(operands.size()) << 24);
			code.insert(code.end(), operands);
		}

		inline void EmitConstant(Tokens& code, std::uint32_t number, float x, float y, float z, float w)
		{
			const float values[] = { x, y, z, w };
			std::uint32_t raw[4];
			std::memcpy(raw, values, sizeof(raw));
			Emit(code, Def, { Register(Constant, number) | 15u << 16, raw[0], raw[1], raw[2], raw[3] });
		}

		struct Shader
		{
			const std::uint32_t* tokens;
			std::vector<Instruction> instructions;
			std::uint32_t temps = 0; // A bit for each one in use
			std::bitset<224> constants;
			std::uint32_t reflections = none, modelLighting = none, lookupScale = none;
			std::uint32_t colour = none, gloss = none, lightmap = none, bakedLight = none; // The second has the light of the lamps and where it comes from
			std::uint32_t packedLight = none, exposure = none, reflectionScale = none; // Converted maps have their light in a layout of their own
			std::uint32_t sceneDepth = none, feather = none;
			bool hasFlow = false;

			std::uint32_t Operand(const Instruction& i, std::size_t index) const { return tokens[i.at + 1 + index]; }

			// The compiler's table of names
			void ReadNames(const std::uint32_t* comment, std::size_t bytes)
			{
				const auto* const table = reinterpret_cast<const std::uint8_t*>(comment + 1);
				std::uint32_t header[5];

				if (bytes < 4 + sizeof(header) || comment[0] != 0x42415443)
				{
					return;
				}

				bytes -= 4;
				std::memcpy(header, table, sizeof(header));

				for (std::size_t i = 0, at = header[4]; i < header[3] && at + 20 <= bytes; ++i, at += 20)
				{
					std::uint32_t nameAt;
					std::uint16_t place[3];
					std::memcpy(&nameAt, table + at, sizeof(nameAt));
					std::memcpy(place, table + at + 4, sizeof(place));

					if (nameAt >= bytes)
					{
						continue;
					}

					const auto* const text = reinterpret_cast<const char*>(table + nameAt);
					const std::string_view name(text, strnlen(text, bytes - nameAt));

					if (name == "reflectionProbeSampler") reflections = place[1];
					else if (name == "modelLightingSampler") modelLighting = place[1];
					else if (name == "lightingLookupScale") lookupScale = place[1];
					else if (name == "colorMapSampler") colour = place[1];
					else if (name == "specularMapSampler") gloss = place[1];
					else if (name == "floatZSampler") sceneDepth = place[1];
					else if (name == "featherParms") feather = place[1];
					else if (name.starts_with("lightmapSampler")) lightmap = place[1];
					if (name == "lightmapSamplerSecondary") bakedLight = place[1];

					// The shaders of converted maps
					if (name == "reflectionProbe") reflections = place[1];
					else if (name == "colorMap") colour = place[1];
					else if (name == "specularMap") gloss = place[1];
					else if (name == "packedLightmap") lightmap = packedLight = place[1];
					else if (name == "sourceExposure") exposure = place[1];
					else if (name == "envMapParms") reflectionScale = place[1];
					for (std::size_t n = place[1]; place[0] == 2 && n < constants.size() && n < std::size_t(place[1]) + place[2]; ++n) constants.set(n);
				}
			}

			bool Read(std::size_t count)
			{
				std::size_t at = 1;

				while (at < count && tokens[at] != End)
				{
					const auto opcode = tokens[at] & 0xFFFF;

					if (opcode == Comment)
					{
						const std::size_t length = tokens[at] >> 16;
						if (at + 1 + length >= count) return false;
						ReadNames(tokens + at + 1, length * 4);
						at += 1 + length;
						continue;
					}

					const Instruction found{ at, 1 + (tokens[at] >> 24 & 15), opcode };
					if (at + found.size >= count) return false;

					// call to break, if to breakc, and breakp
					hasFlow |= (opcode >= 25 && opcode <= 30) || (opcode >= 38 && opcode <= 45) || opcode == 96;

					const std::size_t first = opcode == Dcl ? 2 : 1, last = opcode == Def ? 2 : found.size;

					for (std::size_t i = first; i < last; ++i)
					{
						const auto token = tokens[at + i];
						if (Type(token) == Temp) temps |= 1u << (Number(token) & 31);
						if (Type(token) == Constant && Number(token) < constants.size()) constants.set(Number(token));
					}

					instructions.push_back(found);
					at += found.size;
				}

				return at < count;
			}

			// The last one before it that writes any of these components
			std::size_t Writer(std::size_t before, std::uint32_t number, std::uint32_t mask) const
			{
				while (before-- > 0)
				{
					const auto& i = instructions[before];

					if (i.opcode != Dcl && i.opcode != Def && i.size > 2 && Is(Operand(i, 0), Temp, number) && Mask(Operand(i, 0)) & mask)
					{
						return before;
					}
				}

				return none;
			}

			std::size_t Load(std::uint32_t sampler) const
			{
				for (std::size_t n = 0; n < instructions.size(); ++n)
				{
					const auto& i = instructions[n];

					if ((i.opcode == Tex || i.opcode == TexLdl) && Is(Operand(i, 2), Sampler, sampler))
					{
						return n;
					}
				}

				return none;
			}
		};

		// The highlight is 2 ^ (exponent * (cosine - 1)), with exponent = 2 ^ (gloss * 9.4) + 7
		// The addition sometimes does a second
		// sum in its other components, and some materials have more highlights of the same exponent.
		struct Highlights
		{
			std::vector<std::size_t> at;
			std::size_t exponent = none;
			std::uint32_t exponentMask = 0;
		};

		inline Highlights FindHighlights(const Shader& shader)
		{
			Highlights found;
			const auto& all = shader.instructions;

			for (std::size_t n = 1; n < all.size(); ++n)
			{
				const auto written = shader.Operand(all[n], 0);

				if (all[n].opcode == Exp && written & saturate && (shader.Operand(all[n], 1) & modifiers) == 0)
				{
					found.at.push_back(n);
				}
				else if (all[n].opcode == Add && all[n - 1].opcode == Exp && !(shader.Operand(all[n - 1], 0) & saturate) && found.at.empty()
					&& Is(shader.Operand(all[n - 1], 0), Temp, Number(written)) && Mask(shader.Operand(all[n - 1], 0)) & Mask(written)
					&& (Is(shader.Operand(all[n], 1), Temp, Number(written)) || Is(shader.Operand(all[n], 2), Temp, Number(written))))
				{
					found.exponent = n;
					found.exponentMask = Mask(shader.Operand(all[n - 1], 0));
				}
			}

			return found;
		}

		// Half of how far the normal turns from pixel to pixel, into a.x
		inline void EmitTurn(Tokens& code, std::uint32_t normal, std::uint32_t a, std::uint32_t b, std::uint32_t c0)
		{
			const auto aAt = Number(a), bAt = Number(b);
			Emit(code, Dsx, { To(aAt, maskXYZ), From(normal) });
			Emit(code, Dsy, { To(bAt, maskXYZ), From(normal) });
			Emit(code, Dp3, { To(aAt, 1), From(a), From(a) });
			Emit(code, Dp3, { To(bAt, 1), From(b), From(b) });
			Emit(code, Add, { To(aAt, 1), Only(a, 0), Only(b, 0) });
			Emit(code, Min, { To(aAt, 1), Only(a, 0), Only(c0, 2) });
			Emit(code, Mul, { To(aAt, 1), Only(a, 0), Only(c0, 1) });
		}

		// The new highlight in place of the old one, with half the turn of the normal in a.x.
		// Constants: c0 = { ln 2, 0.5, the largest turn, 1 }, c1 = { 1 / reference, dimmest, brightest, - }
		inline void EmitHighlight(Tokens& code, std::uint32_t into, std::uint32_t distance, std::uint32_t exponent, std::uint32_t a, std::uint32_t c0, std::uint32_t c1)
		{
			enum : std::uint32_t { X, Y, Z, W };
			const auto aAt = Number(a);
			Emit(code, Mad, { To(aAt, 2), exponent, Only(a, X), Only(c0, W) });
			Emit(code, Rcp, { To(aAt, 2), Only(a, Y) });

			// 1 / (1 + distance)^2 has the energy of e^-distance
			Emit(code, Mul, { To(aAt, 4), distance | negate, Only(c0, X) });
			Emit(code, Mad, { To(aAt, 4), Only(a, Z), Only(a, Y), Only(c0, W) });
			Emit(code, Max, { To(aAt, 4), Only(a, Z), Only(c0, W) });
			Emit(code, Rcp, { To(aAt, 4), Only(a, Z) });
			Emit(code, Mul, { To(aAt, 4), Only(a, Z), Only(a, Z) });

			// The brightness goes with the root of the exponent. In full it would follow it, but
			// the images were painted for highlights that do not change at all.
			Emit(code, Mul, { To(aAt, 1), exponent, Only(a, Y) });
			Emit(code, Mul, { To(aAt, 1), Only(a, X), Only(c1, X) });
			Emit(code, Rsq, { To(aAt, 8), Only(a, X) });
			Emit(code, Mul, { To(aAt, 1), Only(a, X), Only(a, W) });
			Emit(code, Max, { To(aAt, 1), Only(a, X), Only(c1, Y) });
			Emit(code, Min, { To(aAt, 1), Only(a, X), Only(c1, Z) });
			Emit(code, Mul, { into & ~saturate, Only(a, Z), Only(a, X) });
		}
	}

	// How many tokens a shader has, zero when it does not end
	inline std::size_t Count(const std::uint32_t* tokens, std::size_t most = 1 << 16)
	{
		for (std::size_t at = 1; at < most;)
		{
			const auto token = tokens[at];
			if (token == Detail::End) return at + 1;
			at += 1 + ((token & 0xFFFF) == Detail::Comment ? token >> 16 : token >> 24 & 15);
		}

		return 0;
	}

	struct Result
	{
		Tokens tokens;
		bool hasHighlight = false;
	};

	// Nothing for a shader that does not light a model, or that reads differently than expected
	inline std::optional<Result> Improve(const std::uint32_t* tokens, std::size_t count, const Tuning& tuning = {})
	{
		using namespace Detail;
		Shader shader{ tokens, {} };

		if (count < 2 || tokens[0] != version30 || !shader.Read(count) || shader.hasFlow
			|| shader.reflections == none || shader.modelLighting == none || shader.lookupScale == none
			|| std::popcount(shader.temps) > 29 || shader.constants.count() + 4 > shader.constants.size())
		{
			return {};
		}

		const auto& all = shader.instructions;
		const auto lightLoad = shader.Load(shader.modelLighting), reflectionLoad = shader.Load(shader.reflections);

		if (lightLoad == none || reflectionLoad == none)
		{
			return {};
		}

		// The light around a model is looked up by its normal: (normal / largest component) * scale + place
		const auto lookup = shader.Writer(lightLoad, Number(shader.Operand(all[lightLoad], 1)), maskXYZ);
		std::uint32_t place = none, normal = none;
		std::size_t normalUsed = 0;

		if (lookup != none && all[lookup].opcode == Mad && Type(shader.Operand(all[lookup], 3)) == Input)
		{
			place = shader.Operand(all[lookup], 3);
		}

		for (auto n = lightLoad; n-- > 0 && normal == none;)
		{
			if (all[n].opcode == Max && (shader.Operand(all[n], 1) & modifiers) == absolute)
			{
				normal = Number(shader.Operand(all[n], 1));
				normalUsed = n;
			}
		}

		const auto normalised = normal == none ? none : shader.Writer(normalUsed, normal, maskXYZ);

		if (place == none || normalised == none || all[normalised].opcode != Nrm || Mask(shader.Operand(all[normalised], 0)) != maskXYZ
			|| normalised > reflectionLoad)
		{
			return {};
		}

		const auto [highlights, exponent, exponentMask] = FindHighlights(shader);
		const bool hasHighlight = !highlights.empty() && exponent != none && normalised < highlights.front();
		const auto takeTemp = [&shader]
		{
			const auto number = static_cast<std::uint32_t>(std::countr_one(shader.temps));
			shader.temps |= 1u << number;
			return number;
		};
		const auto keptAt = takeTemp(), aAt = takeTemp(), bAt = takeTemp();
		const auto kept = Register(Temp, keptAt), a = Register(Temp, aAt), b = Register(Temp, bAt);
		const auto takeConstant = [&shader]
		{
			std::uint32_t number = 0;
			while (shader.constants[number]) ++number;
			shader.constants.set(number);
			return number;
		};
		const auto c0At = takeConstant(), c1At = takeConstant(), c2At = takeConstant(), c3At = takeConstant();
		const auto c0 = Register(Constant, c0At), c1 = Register(Constant, c1At), c2 = Register(Constant, c2At), c3 = Register(Constant, c3At);
		enum : std::uint32_t { X, W = 3 };

		Result result;
		result.hasHighlight = hasHighlight;
		auto& code = result.tokens;
		code.reserve(count + 160);
		code.assign(tokens, tokens + all.front().at);
		EmitConstant(code, c0At, 0.69314718f, 0.5f, 0.2f, 1.0f);
		EmitConstant(code, c1At, 1.0f / tuning.glossReference, tuning.dimmest, tuning.brightest, tuning.brightestReflection);

		// The light comes as half of its square root, and is the mean of four
		constexpr std::uint32_t sides[] = { 0x00, 0x14, 0x11, 0x05 }; // Corners of a cube that lie apart: xxx, xyy, yxy, yyx
		const float scale = 2.0f / tuning.lightReference / static_cast<float>(std::size(sides));
		EmitConstant(code, c2At, 0.2126f * scale, 0.7152f * scale, 0.0722f * scale, tuning.darkestReflection);
		EmitConstant(code, c3At, 1.0f, -1.0f, 0.0f, 0.0f);

		for (std::size_t n = 0; n < all.size(); ++n)
		{
			const auto* const from = tokens + all[n].at;

			if (hasHighlight && std::ranges::find(highlights, n) != highlights.end())
			{
				EmitTurn(code, kept, a, b, c0);
				EmitHighlight(code, from[1], from[2], Only(kept, W), a, c0, c1);
				continue;
			}

			code.insert(code.end(), from, from + all[n].size);

			if (n == normalised && hasHighlight)
			{
				Emit(code, Mov, { To(keptAt, maskXYZ), From(Register(Temp, normal)) });
			}

			if (n == exponent && hasHighlight)
			{
				const auto written = from[1];
				const auto component = static_cast<std::uint32_t>(std::countr_zero(exponentMask));
				Emit(code, Mov, { To(keptAt, maskW), Only(Register(Temp, Number(written)), component) });
			}

			if (n == reflectionLoad)
			{
				for (const auto side : sides)
				{
					const auto into = side == sides[0] ? a : b;
					Emit(code, Mov, { To(Number(into), maskXYZ), From(c3, side) });
					Emit(code, Mad, { To(Number(into), maskXYZ), From(into), From(Register(Constant, shader.lookupScale)), From(Register(Type(place), Number(place))) });
					Emit(code, Tex, { To(Number(into), 15), From(into), From(Register(Sampler, shader.modelLighting)) });
					if (into == b) Emit(code, Add, { To(aAt, maskXYZ), From(a), From(b) });
				}

				Emit(code, Dp3, { To(aAt, 1), From(a), From(c2) });
				Emit(code, Max, { To(aAt, 1), Only(a, X), Only(c2, W) });
				Emit(code, Min, { To(aAt, 1), Only(a, X), Only(c1, W) });

				const auto loaded = Number(from[1]);
				Emit(code, Mul, { To(loaded, maskXYZ), From(Register(Temp, loaded)), Only(a, X) });
			}
		}

		code.push_back(End);
		return result;
	}
}
