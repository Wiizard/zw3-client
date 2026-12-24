#pragma once

#include "ModelMaterial.hpp"

// Smoke, fog and fire are flat pictures that stand in the world. The engine fades them out where they
// meet a wall or the ground, but over so short a way and so evenly that the line still shows. Their
// shaders now take twice the way and run out softly at both ends.
namespace Components::SoftEffects
{
	constexpr float slope = 0.5f;

	// Nothing for a shader that does not fade by distance, or that reads differently than expected
	inline std::optional<ModelMaterial::Tokens> Improve(const std::uint32_t* tokens, std::size_t count)
	{
		using namespace ModelMaterial::Detail;
		Shader shader{ tokens, {} };

		if (count < 2 || tokens[0] != version30 || !shader.Read(count) || shader.hasFlow || shader.feather == none || shader.sceneDepth == none
			|| std::popcount(shader.temps) > 31 || shader.constants.count() + 1 > shader.constants.size())
		{
			return {};
		}

		const auto& all = shader.instructions;
		const auto load = shader.Load(shader.sceneDepth);

		// The difference of the two distances, then its absolute value kept between 0 and 1
		if (load == none || load + 2 >= all.size() || all[load + 1].opcode != Mad || all[load + 2].opcode != Abs)
		{
			return {};
		}

		const auto difference = shader.Operand(all[load + 1], 0), fade = shader.Operand(all[load + 2], 0);
		const auto component = Mask(fade);

		if (!Is(shader.Operand(all[load + 1], 2), Constant, shader.feather) || Type(difference) != Temp || Mask(difference) != component || std::popcount(component) != 1
			|| Type(fade) != Temp || !(fade & saturate) || !Is(shader.Operand(all[load + 2], 1), Temp, Number(difference)))
		{
			return {};
		}

		const auto spareAt = static_cast<std::uint32_t>(std::countr_one(shader.temps));
		std::uint32_t constantAt = 0;
		while (shader.constants[constantAt]) ++constantAt;

		const auto constant = Register(Constant, constantAt), spare = Register(Temp, spareAt);
		const auto at = static_cast<std::uint32_t>(std::countr_zero(component));
		const auto wide = Only(Register(Temp, Number(difference)), at), kept = Only(Register(Temp, Number(fade)), at);

		ModelMaterial::Tokens code;
		code.reserve(count + 32);
		code.assign(tokens, tokens + all.front().at);
		EmitConstant(code, constantAt, slope, -2.0f, 3.0f, 0.0f);

		for (std::size_t n = 0; n < all.size(); ++n)
		{
			const auto* const from = tokens + all[n].at;
			code.insert(code.end(), from, from + all[n].size);

			if (n == load + 1)
			{
				Emit(code, Mul, { To(Number(difference), component), wide, Only(constant, 0) });
			}
			else if (n == load + 2)
			{
				Emit(code, Mad, { To(spareAt, 1), kept, Only(constant, 1), Only(constant, 2) });
				Emit(code, Mul, { To(Number(fade), component), kept, kept });
				Emit(code, Mul, { To(Number(fade), component), kept, Only(spare, 0) });
			}
		}

		code.push_back(End);
		return code;
	}
}
