#pragma once

#include <array>
#include <cmath>
#include <random>

#include "ModelMaterial.hpp"

// Walls, floors and models up close were a blur, for their images have only so many pixels. Their shaders
// now multiply the colour with a fine grain that repeats several times within the image.
//
// The grain is painted into the largest mip levels only and runs out to an even grey below them.
// So it shows where an image is stretched over the screen and is gone where it is not, without a
// distance that would have to fit every map. On average it leaves the brightness as it is.
namespace Components::SurfaceDetail
{
	constexpr std::uint32_t unit = 13; // The engine's shaders use none above the tenth, converted glowing materials the fifteenth
	constexpr std::uint32_t size = 512;
	constexpr std::uint32_t levelCount = 10;
	constexpr float repeats = 7.0f; // Within one image
	constexpr float strength = 0.55f;
	constexpr float modelStrength = 0.4f; // Cloth and skin are finer than concrete
	constexpr std::uint32_t neutral = 0x80808080; // A grain of this colour changes nothing

	// How much of the grain each level keeps
	constexpr std::array<float, levelCount> kept = { 1.0f, 1.0f, 0.8f, 0.4f, 0.12f };

	// Nothing for a shader that lights something else, or that reads its image differently than expected
	inline std::optional<ModelMaterial::Tokens> Improve(const std::uint32_t* tokens, std::size_t count, bool isModel = false)
	{
		using namespace ModelMaterial::Detail;
		const float amount = isModel ? modelStrength : strength;
		Shader shader{ tokens, {} };

		if (count < 2 || tokens[0] != version30 || !shader.Read(count) || shader.colour == none || (isModel ? shader.modelLighting : shader.lightmap) == none
			|| std::popcount(shader.temps) > 31 || shader.constants.count() + 1 > shader.constants.size())
		{
			return {};
		}

		const auto& all = shader.instructions;
		const auto load = shader.Load(shader.colour);

		if (load == none || all[load].opcode != Tex || Type(shader.Operand(all[load], 0)) != Temp
			|| (Mask(shader.Operand(all[load], 0)) & maskXYZ) != maskXYZ || Type(shader.Operand(all[load], 1)) != Input)
		{
			return {};
		}

		// Inside a branch a texture may not be read this way, after it has ended it may
		int depth = 0;

		for (std::size_t n = 0; n < all.size(); ++n)
		{
			switch (all[n].opcode)
			{
			case 27: case 38: case 40: case 41: // loop, rep, if, ifc
				depth += n < load;
				break;
			case 29: case 39: case 43: // endloop, endrep, endif
				depth -= n < load;
				break;
			case 25: case 26: case 28: case 30: // call, callnz, ret, label
				return {};
			case Dcl:
				if (Is(shader.Operand(all[n], 1), Sampler, unit)) return {};
				break;
			default:
				break;
			}
		}

		if (depth != 0)
		{
			return {};
		}

		const auto grainAt = static_cast<std::uint32_t>(std::countr_one(shader.temps));
		std::uint32_t constantAt = 0;
		while (shader.constants[constantAt]) ++constantAt;

		const auto grain = Register(Temp, grainAt), constant = Register(Constant, constantAt), sampler = Register(Sampler, unit);
		constexpr std::uint32_t flat = 1u << 31 | 2u << 27; // dcl_2d

		ModelMaterial::Tokens code;
		code.reserve(count + 32);
		code.assign(tokens, tokens + all.front().at);
		EmitConstant(code, constantAt, repeats, amount, 1.0f - amount * 0.5f, 0.0f);
		Emit(code, Dcl, { flat, sampler | 15u << 16 });

		for (std::size_t n = 0; n < all.size(); ++n)
		{
			const auto* const from = tokens + all[n].at;
			code.insert(code.end(), from, from + all[n].size);

			if (n == load)
			{
				const auto loaded = Number(from[1]);
				// Models have no more than these two of the coordinates
				Emit(code, Mul, { To(grainAt, 3), from[2], Only(constant, 0) });
				Emit(code, Tex, { To(grainAt, 15), From(grain, swizzleXYYY), From(sampler) });
				Emit(code, Mad, { To(grainAt, 1), Only(grain, 0), Only(constant, 1), Only(constant, 2) });
				Emit(code, Mul, { To(loaded, maskXYZ), From(Register(Temp, loaded)), Only(grain, 0) });
			}
		}

		code.push_back(End);
		return code;
	}

	using Level = std::vector<std::uint8_t>;

	// The same grain on every machine, and without a seam
	inline std::array<Level, levelCount> Paint()
	{
		constexpr std::size_t total = std::size_t{ size } * size;
		std::vector<float> grain(total);
		std::minstd_rand random(1943);

		const auto addNoise = [&](std::uint32_t cells, float amount)
		{
			std::vector<float> points(std::size_t{ cells } * cells);
			for (auto& point : points) point = static_cast<float>(random() % 65536) / 32767.5f - 1.0f;

			const float step = static_cast<float>(cells) / size;
			const auto smooth = [](float t) { return t * t * (3.0f - 2.0f * t); };

			for (std::uint32_t y = 0; y < size; ++y)
			{
				const float v = static_cast<float>(y) * step;
				const auto row = static_cast<std::uint32_t>(v);
				const float down = smooth(v - static_cast<float>(row));

				for (std::uint32_t x = 0; x < size; ++x)
				{
					const float u = static_cast<float>(x) * step;
					const auto column = static_cast<std::uint32_t>(u);
					const float across = smooth(u - static_cast<float>(column));
					const auto at = [&](std::uint32_t c, std::uint32_t r) { return points[std::size_t{ r % cells } * cells + c % cells]; };
					const float above = std::lerp(at(column, row), at(column + 1, row), across);
					const float below = std::lerp(at(column, row + 1), at(column + 1, row + 1), across);
					grain[std::size_t{ y } * size + x] += std::lerp(above, below, down) * amount;
				}
			}
		};

		// Nothing coarser, or the repeats would show as a pattern
		addNoise(24, 0.20f);
		addNoise(56, 0.30f);
		addNoise(120, 0.35f);
		addNoise(256, 0.30f);
		addNoise(512, 0.20f);

		// Few deep spots, as pores have, instead of an even haze
		for (auto& value : grain) value = value < 0.0f ? value * 1.35f : value * 0.8f;

		double sum = 0.0;
		for (const auto value : grain) sum += value;
		const auto middle = static_cast<float>(sum / static_cast<double>(total));
		for (auto& value : grain) value -= middle;

		std::array<Level, levelCount> levels;

		for (std::uint32_t level = 0, side = size; level < levelCount; ++level, side /= 2)
		{
			levels[level].reserve(std::size_t{ side } * side);
			for (const auto value : grain) levels[level].push_back(static_cast<std::uint8_t>(std::clamp(127.5f + value * kept[level] * 127.5f, 0.0f, 255.0f) + 0.5f));

			const std::uint32_t half = side / 2;
			std::vector<float> smaller(std::size_t{ half } * half);

			for (std::uint32_t y = 0; y < half; ++y)
			{
				for (std::uint32_t x = 0; x < half; ++x)
				{
					const auto at = [&](std::uint32_t c, std::uint32_t r) { return grain[std::size_t{ r } * side + c]; };
					smaller[std::size_t{ y } * half + x] = (at(x * 2, y * 2) + at(x * 2 + 1, y * 2) + at(x * 2, y * 2 + 1) + at(x * 2 + 1, y * 2 + 1)) * 0.25f;
				}
			}

			grain = std::move(smaller);
		}

		return levels;
	}
}
