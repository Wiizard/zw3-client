#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "../src/Components/Modules/ReflectionProbe.hpp"

using namespace Components::ReflectionProbe;

namespace
{
	int failures = 0;

	void Check(bool isOk, const char* what)
	{
		std::printf("%s  %s\n", isOk ? "ok    " : "FAILED", what);
		failures += !isOk;
	}

	// Faces with a slope of their own, every level shows the same picture
	std::vector<std::uint8_t> MakeProbe(std::uint32_t size, std::uint32_t blockBytes, std::uint8_t alpha)
	{
		std::vector<std::uint8_t> data(FaceBytes(size, blockBytes) * faces);

		for (std::uint32_t level = 0; level < LevelCount(size); ++level)
		{
			const std::uint32_t blocks = (std::max(size >> level, 1u) + 3) / 4;

			for (std::uint32_t face = 0; face < faces; ++face)
			{
				for (std::uint32_t i = 0; i < blocks * blocks; ++i)
				{
					auto* const block = data.data() + Offset(size, face, level, blockBytes) + i * blockBytes;
					const float across = (static_cast<float>(face % 2 ? i % blocks : i / blocks) + 0.5f) / static_cast<float>(blocks);
					const auto grey = static_cast<std::uint32_t>(8.0f + 7.0f * static_cast<float>(face) + across * 18.0f);
					const auto color = static_cast<std::uint16_t>(grey / 2 << 11 | grey << 5 | grey / 2);

					if (blockBytes == dxt5Bytes) block[0] = block[1] = alpha;
					std::memcpy(block + blockBytes - 8, &color, 2);
					std::memcpy(block + blockBytes - 6, &color, 2);
				}
			}
		}

		return data;
	}

	// What the converter does: every face with its levels, cut as if sorted by level
	std::vector<std::uint8_t> Scramble(const std::vector<std::uint8_t>& data, std::uint32_t size, std::uint32_t blockBytes)
	{
		std::vector<std::uint8_t> file, result(data.size());

		for (std::uint32_t face = 0; face < faces; ++face)
		{
			for (std::uint32_t level = 0; level < LevelCount(size); ++level)
			{
				const auto from = data.begin() + static_cast<std::ptrdiff_t>(Offset(size, face, level, blockBytes));
				file.insert(file.end(), from, from + static_cast<std::ptrdiff_t>(LevelBytes(size, level, blockBytes)));
			}
		}

		std::size_t from = 0;

		for (std::uint32_t level = 0; level < LevelCount(size); ++level)
		{
			const std::size_t bytes = LevelBytes(size, level, blockBytes) * faces;
			std::memcpy(result.data() + Offset(size, 0, level, blockBytes), file.data() + from, bytes);
			from += bytes;
		}

		return result;
	}

	float Brightness(const Images& images)
	{
		double sum = 0.0;
		const std::size_t from = Offset(images.size, 0, 0, images.unitBytes, true);
		for (std::size_t i = from; i < images.data.size(); i += 4) sum += (images.data[i] + images.data[i + 1] + images.data[i + 2]) / 3.0;
		return static_cast<float>(sum / static_cast<double>((images.data.size() - from) / 4));
	}

	// Images from real maps: name, then the bytes behind the header of the iwi
	void CheckFiles(const std::filesystem::path& directory)
	{
		int count = 0, repaired = 0, plain = 0, unstable = 0, different = 0, missed = 0;
		float worst = 0.0f, brightest = 0.0f;

		for (const auto& entry : std::filesystem::directory_iterator(directory))
		{
			std::ifstream stream(entry.path(), std::ios::binary);
			const std::vector<std::uint8_t> file((std::istreambuf_iterator<char>(stream)), {});
			if (file.size() < 32) continue;

			const std::uint32_t size = file[10] | file[11] << 8;
			const std::uint32_t blockBytes = file[8] == 0x0B ? dxt1Bytes : dxt5Bytes;
			const auto result = Repair(file.data() + 32, file.size() - 32, size, blockBytes);
			++count;

			if (!result)
			{
				std::printf("        untouched: %s, %u\n", entry.path().filename().string().c_str(), size);
				missed += size >= 16;
				continue;
			}

			const auto embedded = RepairEmbedded(file.data() + 32, file.size() - 32, size, blockBytes);
			different += !embedded || embedded->data != result->data;
			++repaired;
			missed += !result->wasScrambled;
			if (result->isPlain)
			{
				++plain;
				brightest = std::max(brightest, Brightness(*result));
			}
			else
			{
				worst = std::max(worst, LevelMismatch(result->data.data(), size, blockBytes));
				unstable += Repair(result->data.data(), result->data.size(), size, blockBytes).has_value();
			}
		}

		std::printf("        %d images of maps: %d repaired, %d of them with new brightness of at most %.1f, worst mismatch of the others %.1f\n", count, repaired, plain, brightest, worst);
		Check(count > 0 && brightest <= usualBrightness + 1.0f, "no image of a map is brighter than usual afterwards");
		Check(unstable == 0, "a repaired image of a map is not repaired again");
		Check(different == 0, "a fastfile with the same bytes gives the same image");
		Check(missed == 0, "none with levels is left out");
	}
}

int main(int argc, char** argv)
{
	for (const auto blockBytes : { dxt1Bytes, dxt5Bytes })
	{
		for (const std::uint32_t size : { 16u, 64u, 128u, 256u })
		{
			const auto good = MakeProbe(size, blockBytes, 255);
			const auto bad = Scramble(good, size, blockBytes);
			const auto result = Repair(bad.data(), bad.size(), size, blockBytes);

			std::printf("        %u texels, %u bytes a block: mismatch %.2f, scrambled %.2f\n", size, blockBytes, LevelMismatch(good.data(), size, blockBytes), LevelMismatch(bad.data(), size, blockBytes));
			Check(!Repair(good.data(), good.size(), size, blockBytes), "an image in order stays as it is");
			Check(result && !result->isPlain && result->wasScrambled && result->data == good, "a scrambled image is put together again, byte by byte");

			std::vector<std::uint8_t> embedded;
			for (std::uint32_t face = 0; face < faces; ++face)
			{
				for (std::uint32_t level = 0; level < LevelCount(size); ++level)
				{
					const auto* const from = good.data() + Offset(size, face, level, blockBytes);
					embedded.insert(embedded.end(), from, from + LevelBytes(size, level, blockBytes));
				}
			}

			const auto fromIwi = RepairEmbedded(bad.data(), bad.size(), size, blockBytes);
			const auto fromSorted = RepairEmbedded(good.data(), good.size(), size, blockBytes);
			Check(!RepairEmbedded(embedded.data(), embedded.size(), size, blockBytes), "an image of a fastfile in order stays as it is");
			Check(fromIwi && fromIwi->data == good && fromSorted && fromSorted->data == good, "one with the bytes of an iwi is put together again");
		}
	}

	{
		// Plain colours, every face a slope of its own
		constexpr std::uint32_t size = 128;
		std::vector<std::uint8_t> good(FaceBytes(size, plainBytes, true) * faces), embedded;

		for (std::uint32_t face = 0; face < faces; ++face)
		{
			for (std::uint32_t level = 0; level < LevelCount(size); ++level)
			{
				const std::uint32_t edge = size >> level;
				auto* const to = good.data() + Offset(size, face, level, plainBytes, true);
				for (std::uint32_t i = 0; i < edge * edge * plainBytes; ++i) to[i] = static_cast<std::uint8_t>(face * 30 + (i / plainBytes % edge) * (100 >> face) / edge);
				embedded.insert(embedded.end(), to, to + edge * edge * plainBytes);
			}
		}

		const auto fromIwi = RepairEmbedded(good.data(), good.size(), size, plainBytes);
		Check(!RepairEmbedded(embedded.data(), embedded.size(), size, plainBytes), "plain colours of a fastfile in order stay as they are");
		Check(fromIwi && fromIwi->isPlain && fromIwi->wasScrambled && fromIwi->data == good, "with the bytes of an iwi they are put in order, byte by byte");
	}

	const auto bright = MakeProbe(128, dxt5Bytes, 64);
	const auto dark = Repair(bright.data(), bright.size(), 128, dxt5Bytes);
	Check(dark && dark->isPlain && std::abs(Brightness(*dark) - usualBrightness) < 1.0f, "an image with alpha gets the usual brightness");
	Check(dark && dark->data[Offset(128, 0, 0, 4, true) + 3] == 255, "and no alpha any more");

	const std::vector<std::uint8_t> black(FaceBytes(128, dxt5Bytes) * faces);
	const auto still = Repair(black.data(), black.size(), 128, dxt5Bytes);
	Check(!still || Brightness(*still) == 0.0f, "black stays black");
	Check(!Repair(bright.data(), bright.size() - 1, 128, dxt5Bytes) && !Repair(bright.data(), 96, 4, dxt5Bytes), "other sizes are left alone");

	if (argc > 1) CheckFiles(argv[1]);

	std::printf(failures ? "%d reflection checks failed\n" : "reflection tests passed\n", failures);
	return failures != 0;
}
