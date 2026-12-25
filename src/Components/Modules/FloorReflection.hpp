#pragma once

#include "ModelMaterial.hpp"

// A shiny floor reflects a still picture the map was built with, in which nobody walks and no lamp
// moves. Where the post passes have found what the floor would really reflect, its shader now takes
// that. How much of it shows stays up to the shader: its gloss, its image and the angle.
namespace Components::FloorReflection
{
	constexpr std::uint32_t unit = 14; // The engine's shaders use none above the tenth, converted glowing materials the fifteenth
	constexpr std::uint32_t firstConstant = 200; // Four of them. The engine's shaders end at 114, converted glowing materials have theirs from 221 on.

	// Nothing for a shader without a lightmap or a reflection, or that reads differently than expected
	inline std::optional<ModelMaterial::Tokens> Improve(const std::uint32_t* tokens, std::size_t count)
	{
		using namespace ModelMaterial::Detail;
		Shader shader{ tokens, {} };

		if (count < 2 || tokens[0] != version30 || !shader.Read(count) || shader.reflections == none || shader.lightmap == none
			|| std::popcount(shader.temps) > 30 || shader.constants.count() + 5 > shader.constants.size())
		{
			return {};
		}

		for (std::uint32_t n = 0; n < 4; ++n)
		{
			if (shader.constants[firstConstant + n]) return {};
		}

		const auto& all = shader.instructions;
		const auto load = shader.Load(shader.reflections);

		// The direction with the blur that fits the gloss as its fourth part
		if (load == none || all[load].opcode != TexLdl || Type(shader.Operand(all[load], 0)) != Temp || (Mask(shader.Operand(all[load], 0)) & maskXYZ) != maskXYZ
			|| Type(shader.Operand(all[load], 1)) != Temp || (shader.Operand(all[load], 1) >> 16 & 0xFF) != swizzleXYZW)
		{
			return {};
		}

		// Some of the converted maps read it for more than the mirror, and in other units
		for (std::size_t n = load + 1; n < all.size(); ++n)
		{
			if (all[n].opcode == TexLdl && Is(shader.Operand(all[n], 2), Sampler, shader.reflections)) return {};
		}

		// The sixth coordinate is the place in the world, seen from the eye
		std::uint32_t place = none;

		for (const auto& i : all)
		{
			if (i.opcode != Dcl) continue;
			const auto usage = shader.Operand(i, 0), declared = shader.Operand(i, 1);
			if (Is(declared, Sampler, unit)) return {};
			if (Type(declared) == Input && (usage & 31) == 5 && (usage >> 16 & 15) == 5 && (Mask(declared) & maskXYZ) == maskXYZ) place = Number(declared);
		}

		if (place == none)
		{
			return {};
		}

		const auto takeTemp = [&shader]
		{
			const auto number = static_cast<std::uint32_t>(std::countr_one(shader.temps));
			shader.temps |= 1u << number;
			return number;
		};
		const auto foundAt = takeTemp(), shareAt = takeTemp();
		std::uint32_t constantAt = 0;
		while (shader.constants[constantAt]) ++constantAt;

		const auto found = Register(Temp, foundAt), share = Register(Temp, shareAt), constant = Register(Constant, constantAt);
		const auto from = Register(Input, place), direction = Register(Temp, Number(shader.Operand(all[load], 1)));
		const auto loadedAt = Number(shader.Operand(all[load], 0));
		const auto loaded = Register(Temp, loadedAt);
		constexpr std::uint32_t flat = 1u << 31 | 2u << 27; // dcl_2d
		enum : std::uint32_t { X, Y, Z, W };

		ModelMaterial::Tokens code;
		code.reserve(count + 80);
		code.assign(tokens, tokens + all.front().at);
		// Rough surfaces keep the still picture, and so does everything that faces to the side
		EmitConstant(code, constantAt, 1.25f, -0.25f, 16.0f, 0.0f);
		Emit(code, Dcl, { flat, Register(Sampler, unit) | 15u << 16 });

		for (std::size_t n = 0; n < all.size(); ++n)
		{
			if (n == load)
			{
				// Where the place was in the last picture
				Emit(code, Mul, { To(foundAt, 15), Only(from, X), From(Register(Constant, firstConstant)) });
				Emit(code, Mad, { To(foundAt, 15), Only(from, Y), From(Register(Constant, firstConstant + 1)), From(found) });
				Emit(code, Mad, { To(foundAt, 15), Only(from, Z), From(Register(Constant, firstConstant + 2)), From(found) });
				Emit(code, Add, { To(foundAt, 15), From(found), From(Register(Constant, firstConstant + 3)) });
				Emit(code, Rcp, { To(shareAt, 1), Only(found, W) });
				Emit(code, Mul, { To(foundAt, 3), From(found), Only(share, X) });
				Emit(code, Mov, { To(foundAt, 12), Only(constant, W) });
				Emit(code, TexLdl, { To(foundAt, 15), From(found), From(Register(Sampler, unit)) });

				Emit(code, Mad, { To(shareAt, 1) | saturate, Only(direction, W), Only(constant, Y), Only(constant, X) });
				Emit(code, Mul, { To(shareAt, 2) | saturate, Only(direction, Z), Only(constant, Z) });
				Emit(code, Mul, { To(shareAt, 1), Only(share, X), Only(share, Y) });
				Emit(code, Mul, { To(foundAt, 15), From(found), Only(share, X) });
			}

			const auto* const old = tokens + all[n].at;
			code.insert(code.end(), old, old + all[n].size);

			if (n == load)
			{
				Emit(code, Mad, { To(loadedAt, maskXYZ), From(loaded), Only(found, W) | negate, From(loaded) });
				Emit(code, Add, { To(loadedAt, maskXYZ), From(loaded), From(found) });
			}
		}

		code.push_back(End);
		return code;
	}
}
