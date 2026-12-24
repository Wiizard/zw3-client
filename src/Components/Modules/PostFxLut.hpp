#pragma once

#include <charconv>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

// Reads the 3D look up tables grading tools export as .cube, as pixels a volume texture takes
namespace Components
{
	struct PostFxLut
	{
		static constexpr unsigned int minSize = 2;
		static constexpr unsigned int maxSize = 64;

		unsigned int size = 0;
		// A8R8G8B8, red runs fastest, then green, then blue
		std::vector<std::uint32_t> pixels;

		static std::optional<PostFxLut> Parse(std::string_view text)
		{
			constexpr std::string_view blanks = " \t\r";
			PostFxLut lut;

			if (text.starts_with("\xEF\xBB\xBF"))
			{
				text.remove_prefix(3);
			}

			while (!text.empty())
			{
				const auto end = text.find('\n');
				auto line = text.substr(0, end);
				text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);

				line = line.substr(0, line.find('#'));
				const auto first = line.find_first_not_of(blanks);

				if (first == std::string_view::npos)
				{
					continue;
				}

				line = line.substr(first, line.find_last_not_of(blanks) - first + 1);
				const auto word = line.substr(0, line.find_first_of(blanks));

				if (word == "LUT_3D_SIZE")
				{
					float value[1];

					if (lut.size || !Numbers(line.substr(word.size()), value) || value[0] < minSize || value[0] > maxSize || value[0] != std::floor(value[0]))
					{
						return std::nullopt;
					}

					lut.size = static_cast<unsigned int>(value[0]);
					lut.pixels.reserve(static_cast<std::size_t>(lut.size) * lut.size * lut.size);
				}
				else if (word == "DOMAIN_MIN" || word == "DOMAIN_MAX")
				{
					// the scene only has the range from 0 to 1
					const float expected = word == "DOMAIN_MAX" ? 1.0f : 0.0f;
					float value[3];

					if (!Numbers(line.substr(word.size()), value) || value[0] != expected || value[1] != expected || value[2] != expected)
					{
						return std::nullopt;
					}
				}
				else if ((word[0] >= '0' && word[0] <= '9') || word[0] == '-' || word[0] == '.')
				{
					float value[3];

					if (!lut.size || !Numbers(line, value) || lut.pixels.size() == static_cast<std::size_t>(lut.size) * lut.size * lut.size)
					{
						return std::nullopt;
					}

					lut.pixels.push_back(0xFF000000u | Channel(value[0]) << 16 | Channel(value[1]) << 8 | Channel(value[2]));
				}
				else if (word == "LUT_1D_SIZE")
				{
					return std::nullopt;
				}
			}

			if (!lut.size || lut.pixels.size() != static_cast<std::size_t>(lut.size) * lut.size * lut.size)
			{
				return std::nullopt;
			}

			return lut;
		}

	private:
		template <std::size_t Count>
		static bool Numbers(std::string_view text, float (&values)[Count])
		{
			for (float& value : values)
			{
				const auto start = text.find_first_not_of(" \t");

				if (start == std::string_view::npos)
				{
					return false;
				}

				text.remove_prefix(start);
				const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);

				if (error != std::errc{} || !std::isfinite(value))
				{
					return false;
				}

				text.remove_prefix(static_cast<std::size_t>(end - text.data()));
			}

			return text.find_first_not_of(" \t") == std::string_view::npos;
		}

		static std::uint32_t Channel(float value)
		{
			const float clamped = value < 0.0f ? 0.0f : (value > 1.0f ? 1.0f : value);
			return static_cast<std::uint32_t>(clamped * 255.0f + 0.5f);
		}
	};
}
