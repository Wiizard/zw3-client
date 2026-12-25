#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <ranges>
#include <vector>

// Repairs the reflection images of converted maps. Two things go wrong with them.
//
// The order: the engine reads an iwi as every mip level with its six faces, the smallest level first.
// The iwis of the maps are a DDS file, every face with its levels, that was cut into pieces as if it
// were sorted by level. The bytes are all there, but each face shows scraps of others. A fastfile
// should have every face with its levels, but those of the maps have the bytes of that same iwi.
//
// The brightness: maps from Black Ops 2 keep colour / alpha, and that relative to the light around the
// probe. The shaders here read the colour alone and take it as it is, so metal shines like chrome.
//
// Both are recognised by the data. This knows no engine and no device, the tests run it on its own.
namespace Components::ReflectionProbe
{
	struct Images
	{
		std::uint32_t size = 0;
		// Of a block of 4x4 for the compressed formats, of one texel for plain colours
		std::uint32_t unitBytes = 0;
		bool isPlain = false;
		// Whether the pieces were in the wrong order
		bool wasScrambled = false;
		// Smallest level first, six faces each
		std::vector<std::uint8_t> data;
	};

	constexpr std::uint32_t faces = 6;
	constexpr std::uint32_t dxt1Bytes = 8;
	constexpr std::uint32_t dxt5Bytes = 16;
	constexpr std::uint32_t plainBytes = 4;

	// What the images of the maps with the right brightness have on average, of 255
	constexpr float usualBrightness = 40.0f;

	inline std::uint32_t LevelCount(std::uint32_t size)
	{
		std::uint32_t count = 1;
		while (size >>= 1) ++count;
		return count;
	}

	inline std::size_t LevelBytes(std::uint32_t size, std::uint32_t level, std::uint32_t unitBytes, bool isPlain = false)
	{
		const std::size_t edge = std::max(size >> level, 1u);
		const std::size_t units = isPlain ? edge : (edge + 3) / 4;
		return units * units * unitBytes;
	}

	inline std::size_t FaceBytes(std::uint32_t size, std::uint32_t unitBytes, bool isPlain = false)
	{
		std::size_t bytes = 0;
		for (std::uint32_t level = 0; level < LevelCount(size); ++level) bytes += LevelBytes(size, level, unitBytes, isPlain);
		return bytes;
	}

	// Where a face of a level starts in the engine's order
	inline std::size_t Offset(std::uint32_t size, std::uint32_t face, std::uint32_t level, std::uint32_t unitBytes, bool isPlain = false)
	{
		std::size_t at = 0;
		for (std::uint32_t smaller = LevelCount(size); --smaller > level;) at += LevelBytes(size, smaller, unitBytes, isPlain) * faces;
		return at + face * LevelBytes(size, level, unitBytes, isPlain);
	}

	inline float BlockGreen(const std::uint8_t* block, std::uint32_t blockBytes)
	{
		std::uint16_t ends[2];
		std::memcpy(ends, block + blockBytes - dxt1Bytes, sizeof(ends));
		return static_cast<float>((ends[0] >> 5 & 63) + (ends[1] >> 5 & 63)) * 0.5f;
	}

	// How far the second level is from being the first at half the size
	inline float LevelMismatch(const std::uint8_t* data, std::uint32_t size, std::uint32_t unitBytes, bool isPlain = false)
	{
		const std::uint32_t half = isPlain ? size / 2 : size / 8;
		const auto green = [&](const std::uint8_t* unit) { return isPlain ? static_cast<float>(unit[1]) * 0.25f : BlockGreen(unit, unitBytes); };
		float sum = 0.0f;

		for (std::uint32_t face = 0; face < faces; ++face)
		{
			const auto* const first = data + Offset(size, face, 0, unitBytes, isPlain);
			const auto* const next = data + Offset(size, face, 1, unitBytes, isPlain);
			const auto at = [&](std::uint32_t x, std::uint32_t y) { return green(first + (y * half * 2 + x) * unitBytes); };

			for (std::uint32_t y = 0; y < half; ++y)
			{
				for (std::uint32_t x = 0; x < half; ++x)
				{
					const float mean = (at(x * 2, y * 2) + at(x * 2 + 1, y * 2) + at(x * 2, y * 2 + 1) + at(x * 2 + 1, y * 2 + 1)) * 0.25f;
					sum += std::abs(mean - green(next + (y * half + x) * unitBytes));
				}
			}
		}

		return sum / static_cast<float>(faces * half * half);
	}

	// From every face with its levels, largest first, to the engine's order for an iwi
	inline std::vector<std::uint8_t> SortByLevel(const std::uint8_t* data, std::uint32_t size, std::uint32_t unitBytes, bool isPlain = false)
	{
		std::vector<std::uint8_t> sorted(FaceBytes(size, unitBytes, isPlain) * faces);

		for (std::uint32_t face = 0; face < faces; ++face)
		{
			for (std::uint32_t level = 0; level < LevelCount(size); ++level)
			{
				const std::size_t bytes = LevelBytes(size, level, unitBytes, isPlain);
				std::memcpy(sorted.data() + Offset(size, face, level, unitBytes, isPlain), data, bytes);
				data += bytes;
			}
		}

		return sorted;
	}

	// Undoes the cut: the pieces from the end of the file to its start are the DDS file again
	inline std::vector<std::uint8_t> Reorder(const std::uint8_t* data, std::uint32_t size, std::uint32_t unitBytes, bool isPlain = false)
	{
		std::vector<std::uint8_t> file;
		file.reserve(FaceBytes(size, unitBytes, isPlain) * faces);

		for (std::uint32_t level = 0; level < LevelCount(size); ++level)
		{
			const auto* const piece = data + Offset(size, 0, level, unitBytes, isPlain);
			file.insert(file.end(), piece, piece + LevelBytes(size, level, unitBytes, isPlain) * faces);
		}

		return SortByLevel(file.data(), size, unitBytes, isPlain);
	}

	// Colour / alpha of the 16 texels of a DXT5 block, 1 is white
	inline void DecodeBlock(const std::uint8_t* block, std::array<std::array<float, 3>, 16>& texels)
	{
		std::array<float, 8> alpha{ static_cast<float>(block[0]), static_cast<float>(block[1]) };
		const int steps = block[0] > block[1] ? 7 : 5;
		for (int i = 1; i < steps; ++i) alpha[i + 1] = (alpha[0] * static_cast<float>(steps - i) + alpha[1] * static_cast<float>(i)) / static_cast<float>(steps);
		if (steps == 5) alpha[7] = 255.0f;

		std::uint64_t alphaBits = 0;
		std::uint16_t ends[2];
		std::uint32_t colorBits;
		std::memcpy(&alphaBits, block + 2, 6);
		std::memcpy(ends, block + 8, sizeof(ends));
		std::memcpy(&colorBits, block + 12, sizeof(colorBits));

		std::array<std::array<float, 3>, 4> colors;
		for (int i = 0; i < 2; ++i) colors[i] = { static_cast<float>(ends[i] >> 11) / 31.0f, static_cast<float>(ends[i] >> 5 & 63) / 63.0f, static_cast<float>(ends[i] & 31) / 31.0f };
		for (int c = 0; c < 3; ++c)
		{
			colors[2][c] = (colors[0][c] * 2.0f + colors[1][c]) / 3.0f;
			colors[3][c] = (colors[0][c] + colors[1][c] * 2.0f) / 3.0f;
		}

		for (int i = 0; i < 16; ++i)
		{
			const float scale = 255.0f / std::max(alpha[alphaBits >> (i * 3) & 7], 1.0f);
			for (int c = 0; c < 3; ++c) texels[i][c] = colors[colorBits >> (i * 2) & 3][c] * scale;
		}
	}

	inline bool UsesAlpha(const std::vector<std::uint8_t>& data)
	{
		return std::ranges::any_of(std::views::iota(std::size_t{ 0 }, data.size() / dxt5Bytes), [&](std::size_t block)
		{
			return std::max(data[block * dxt5Bytes], data[block * dxt5Bytes + 1]) < 200;
		});
	}

	// Colour / alpha as plain colours, darkened until the largest level is as bright as usual. Never
	// brightened. Plain because the few dark steps of a compressed colour would show as green and pink.
	inline Images Darken(const std::vector<std::uint8_t>& data, std::uint32_t size)
	{
		Images result{ size, plainBytes, true, false, std::vector<std::uint8_t>(FaceBytes(size, plainBytes, true) * faces) };
		std::array<std::array<float, 3>, 16> texels;

		std::vector<float> bright;
		bright.reserve(std::size_t{ size } * size * faces);

		for (auto at = Offset(size, 0, 0, dxt5Bytes); at < data.size(); at += dxt5Bytes)
		{
			DecodeBlock(data.data() + at, texels);
			for (const auto& texel : texels) bright.push_back((texel[0] + texel[1] + texel[2]) / 3.0f);
		}

		const auto mean = [&](float scale)
		{
			double sum = 0.0;
			for (const float value : bright) sum += std::min(value * scale, 1.0f);
			return static_cast<float>(sum / static_cast<double>(bright.size())) * 255.0f;
		};

		float scale = 1.0f;

		if (mean(scale) > usualBrightness)
		{
			float low = 0.0f;
			for (int i = 0; i < 14; ++i)
			{
				const float middle = (low + scale) * 0.5f;
				(mean(middle) > usualBrightness ? scale : low) = middle;
			}
		}

		for (std::uint32_t level = 0; level < LevelCount(size); ++level)
		{
			const std::uint32_t edge = std::max(size >> level, 1u);
			const std::uint32_t blocks = (edge + 3) / 4;

			for (std::uint32_t face = 0; face < faces; ++face)
			{
				const auto* const from = data.data() + Offset(size, face, level, dxt5Bytes);
				auto* const to = result.data.data() + Offset(size, face, level, plainBytes, true);

				for (std::uint32_t block = 0; block < blocks * blocks; ++block)
				{
					DecodeBlock(from + block * dxt5Bytes, texels);

					for (std::uint32_t i = 0; i < 16; ++i)
					{
						const std::uint32_t x = block % blocks * 4 + i % 4;
						const std::uint32_t y = block / blocks * 4 + i / 4;
						if (x >= edge || y >= edge) continue;

						auto* const texel = to + (y * edge + x) * plainBytes;
						for (int c = 0; c < 3; ++c) texel[2 - c] = static_cast<std::uint8_t>(std::min(texels[i][c] * scale, 1.0f) * 255.0f + 0.5f);
						texel[3] = 255;
					}
				}
			}
		}

		return result;
	}

	inline bool IsKnown(std::size_t bytes, std::uint32_t size, std::uint32_t unitBytes)
	{
		const bool isPlain = unitBytes == plainBytes;
		return size >= 16 && !(size & (size - 1)) && (isPlain || unitBytes == dxt1Bytes || unitBytes == dxt5Bytes) && bytes == FaceBytes(size, unitBytes, isPlain) * faces;
	}

	// From what the engine would show and the other orders the data may be in, the one whose levels fit
	inline std::optional<Images> Repair(std::vector<std::uint8_t> shown, std::vector<std::vector<std::uint8_t>> others, std::uint32_t size, std::uint32_t unitBytes)
	{
		Images result{ size, unitBytes, unitBytes == plainBytes, false, std::move(shown) };
		float mismatch = LevelMismatch(result.data.data(), size, unitBytes, result.isPlain);

		for (auto& other : others)
		{
			const float better = LevelMismatch(other.data(), size, unitBytes, result.isPlain);

			// Among the images of real maps the right order is ahead by 1.39 at least
			if (better * 1.2f < mismatch)
			{
				mismatch = better;
				result.data = std::move(other);
				result.wasScrambled = true;
			}
		}

		if (unitBytes == dxt5Bytes && UsesAlpha(result.data))
		{
			auto dark = Darken(result.data, size);
			dark.wasScrambled = result.wasScrambled;
			return dark;
		}

		return result.wasScrambled ? std::optional(std::move(result)) : std::nullopt;
	}

	// The repaired images of an iwi, or nothing if these are fine as they are
	inline std::optional<Images> Repair(const std::uint8_t* data, std::size_t bytes, std::uint32_t size, std::uint32_t blockBytes)
	{
		if (blockBytes == plainBytes || !IsKnown(bytes, size, blockBytes)) return std::nullopt;
		return Repair({ data, data + bytes }, { Reorder(data, size, blockBytes) }, size, blockBytes);
	}

	// The same for images from a fastfile, which may have plain colours too. Those keep their brightness.
	inline std::optional<Images> RepairEmbedded(const std::uint8_t* data, std::size_t bytes, std::uint32_t size, std::uint32_t unitBytes)
	{
		if (!IsKnown(bytes, size, unitBytes)) return std::nullopt;
		const bool isPlain = unitBytes == plainBytes;
		return Repair(SortByLevel(data, size, unitBytes, isPlain), { Reorder(data, size, unitBytes, isPlain), { data, data + bytes } }, size, unitBytes);
	}
}
