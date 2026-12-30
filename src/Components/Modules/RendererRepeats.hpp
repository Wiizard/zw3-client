#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>

// The engine sets many textures and shader constants again that are set already, close to a third of all its
// calls in a full view. Direct3D 9 does not compare: it takes its lock, copies the value and, after a texture,
// looks at every texture unit again before the next draw call. Repeats are left out here, the picture is the same.
namespace Components::RendererRepeats
{
	// What the device has, as far as it is known
	class Memory
	{
	public:
		static constexpr std::uint32_t unitCount = 16;
		static constexpr std::uint32_t constantCount = 224;
		// Longer runs are hardly ever repeats
		static constexpr std::uint32_t longestRun = 8;

		void ForgetTextures()
		{
			this->knownUnits = 0;
		}

		void ForgetConstants()
		{
			std::memset(this->isKnown, 0, sizeof(this->isKnown));
		}

		void Forget()
		{
			this->ForgetTextures();
			this->ForgetConstants();
		}

		// Tells whether the texture is there already, and remembers it if not
		bool HasTexture(const std::uint32_t unit, const void* const texture)
		{
			if (unit >= unitCount)
			{
				return false;
			}

			const std::uint32_t bit = 1u << unit;

			if (this->knownUnits & bit && this->textures[unit] == texture)
			{
				return true;
			}

			this->knownUnits |= bit;
			this->textures[unit] = texture;
			return false;
		}

		void ForgetTexture(const std::uint32_t unit)
		{
			if (unit < unitCount)
			{
				this->knownUnits &= ~(1u << unit);
			}
		}

		// The same for constants of the pixel shader, four numbers each
		bool HasConstants(const std::uint32_t first, const float* const values, const std::uint32_t count)
		{
			if (!values || !count || first >= constantCount || count > constantCount - first)
			{
				return false;
			}

			if (count > longestRun)
			{
				this->ForgetConstants(first, count);
				return false;
			}

			bool isSame = true;

			for (std::uint32_t n = first; n < first + count; ++n)
			{
				isSame = isSame && this->isKnown[n];
			}

			const std::size_t size = count * sizeof(this->constants[0]);

			// Bit by bit, so that a value that is no number is a value like any other
			if (isSame && std::memcmp(this->constants[first], values, size) == 0)
			{
				return true;
			}

			std::memcpy(this->constants[first], values, size);
			std::memset(this->isKnown + first, 1, count);
			return false;
		}

		void ForgetConstants(const std::uint32_t first, const std::uint32_t count)
		{
			for (std::uint32_t n = first; n < constantCount && n - first < count; ++n)
			{
				this->isKnown[n] = false;
			}
		}

	private:
		std::uint32_t knownUnits = 0;
		const void* textures[unitCount]{};
		float constants[constantCount][4]{};
		bool isKnown[constantCount]{};
	};

	// Only the thread that draws the frame touches the memory, others may only say that it is out of date
	inline Memory known;
	inline std::atomic<unsigned long> drawingThread = 0;
	inline std::atomic<bool> isOutOfDate = true;

	inline void Forget()
	{
		isOutOfDate.store(true, std::memory_order_release);
	}
}
