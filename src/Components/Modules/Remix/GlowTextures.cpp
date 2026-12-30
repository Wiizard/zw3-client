#include "STDInclude.hpp"

#include "GlowTextures.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <ppl.h>

#include "Core.hpp"
#include "Device.hpp"
#include "Dxt.hpp"
#include "Iw4.hpp"
#include "MaterialGlow.hpp"
#include "Read.hpp"
#include "TextureTags.hpp"

namespace Components::Remix
{
	static constexpr std::uint32_t emissionScaleHash = 0xB8F5EE72u; // "t6EmScale"
	static constexpr std::uint32_t emissionMapHash = 0xCC420CB7u; // "t6EmissionMap"
	static constexpr std::uint32_t emissiveMapHash = 0x34614347u; // "emissiveMap"
	static constexpr std::uint32_t glowParmsHash = 0x04CB428Eu; // "glowParms"
	static constexpr std::uint32_t levelParmsHash = 0x748DD8CBu; // "levelParms"
	static constexpr UINT maxGlowSize = 1024;
	// The additive draw is multiplied by the "Effect glow" setting on top.
	static constexpr float effectLightShare = 0.75f;
	static constexpr std::size_t effectVertexStride = 32;
	static constexpr std::uintptr_t effectVertexColour = 16;

	enum class GlowKind : std::uint64_t
	{
		Model = 1,
		EffectLight,
		EffectSurface,
	};

	static std::unordered_map<std::uint64_t, IDirect3DTexture9*> glowTextures;
	static ULONGLONG lastBuildTick = 0;

	static std::mutex peakMutex;
	static std::unordered_map<std::uintptr_t, std::array<MaterialGlow::LightMean, 3>> lightMeans;

	// One step for each of red, green and blue: a violet flash would turn white with one for all.
	using PeakSteps = std::array<int, 3>;

	static std::string_view TechniqueSetOf(std::uintptr_t material)
	{
		const auto techniqueSet = material ? ReadAt<std::uintptr_t>(material + Iw4::materialTechniqueSet) : 0;
		const char* name = techniqueSet ? ReadAt<const char*>(techniqueSet) : nullptr;
		return name ? std::string_view(name) : std::string_view();
	}

	static const float* FindConstant(std::uintptr_t material, std::uint32_t nameHash)
	{
		const auto count = ReadAt<std::uint8_t>(material + Iw4::materialConstantCount);
		const auto constants = ReadAt<std::uintptr_t>(material + Iw4::materialConstantTable);

		for (std::uint8_t i = 0; constants && i < count; ++i)
		{
			const std::uintptr_t constant = constants + i * Iw4::constantDefStride;

			if (ReadAt<std::uint32_t>(constant + Iw4::constantDefNameHash) == nameHash)
			{
				return reinterpret_cast<const float*>(constant + Iw4::constantDefLiteral);
			}
		}

		return nullptr;
	}

	static IDirect3DTexture9* FindTexture(std::uintptr_t material, std::uint32_t nameHash)
	{
		const auto count = ReadAt<std::uint8_t>(material + Iw4::materialTextureCount);
		const auto textures = ReadAt<std::uintptr_t>(material + Iw4::materialTextureTable);

		for (std::uint8_t i = 0; textures && i < count; ++i)
		{
			const std::uintptr_t definition = textures + i * Iw4::textureDefStride;

			if (ReadAt<std::uint32_t>(definition + Iw4::textureDefNameHash) != nameHash
				|| ReadAt<std::uint8_t>(definition + Iw4::textureDefSemantic) == Iw4::textureSemanticWater)
			{
				continue;
			}

			const auto image = ReadAt<std::uintptr_t>(definition + Iw4::textureDefImage);

			if (image && ReadAt<std::uint8_t>(image + Iw4::gfxImageMapType) == Iw4::gfxImageMapType2D)
			{
				return Device::Unwrap(ReadAt<IDirect3DTexture9*>(image + Iw4::gfxImageTexture));
			}
		}

		return nullptr;
	}

	static bool TryReadTexels(IDirect3DTexture9* texture, DecodedImage& image)
	{
		D3DSURFACE_DESC description{};
		UINT level = 0;

		if (!texture || FAILED(texture->GetLevelDesc(0, &description)) || !IsDecodableFormat(description.Format))
		{
			return false;
		}

		while (level + 1 < texture->GetLevelCount() && std::max(description.Width, description.Height) > maxGlowSize)
		{
			if (FAILED(texture->GetLevelDesc(++level, &description)))
			{
				return false;
			}
		}

		D3DLOCKED_RECT locked{};

		if (FAILED(texture->LockRect(level, &locked, nullptr, D3DLOCK_READONLY)))
		{
			return false;
		}

		const bool didDecode = TryDecodeImage(static_cast<const unsigned char*>(locked.pBits),
			static_cast<UINT>(locked.Pitch), description.Format, description.Width, description.Height, image);
		texture->UnlockRect(level);
		return didDecode;
	}

	static IDirect3DTexture9* TryUpload(IDirect3DDevice9* device, const DecodedImage& image, std::uint64_t& hash)
	{
		IDirect3DTexture9* texture = nullptr;

		if (FAILED(device->CreateTexture(image.width, image.height, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &texture, nullptr)))
		{
			return nullptr;
		}

		D3DLOCKED_RECT locked{};

		if (FAILED(texture->LockRect(0, &locked, nullptr, 0)))
		{
			texture->Release();
			return nullptr;
		}

		for (UINT y = 0; y < image.height; ++y)
		{
			std::memcpy(static_cast<unsigned char*>(locked.pBits) + static_cast<std::size_t>(y) * locked.Pitch,
				image.texels.data() + static_cast<std::size_t>(y) * image.width, image.width * sizeof(std::uint32_t));
		}

		texture->UnlockRect(0);

		if (!Device::TryGetTextureHash(texture, hash))
		{
			texture->Release();
			return nullptr;
		}

		return texture;
	}

	static void Mix(std::uint64_t& key, std::uint64_t value)
	{
		key = (key ^ value) * 0x100000001B3ull;
		key ^= key >> 29;
	}

	static void MixFloat(std::uint64_t& key, float value)
	{
		std::uint32_t bits = 0;
		std::memcpy(&bits, &value, sizeof(bits));
		Mix(key, bits);
	}

	static int ToByte(float value)
	{
		return static_cast<int>(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f);
	}

	// The power functions of a texture with a million texels would hold a frame up.
	static int ToDisplayByte(float linear)
	{
		static const std::vector<std::uint8_t> table = []
		{
			std::vector<std::uint8_t> bytes(65536);

			for (std::size_t i = 0; i < bytes.size(); ++i)
			{
				bytes[i] = static_cast<std::uint8_t>(ToByte(MaterialGlow::ToDisplay(static_cast<float>(i) / 65535.0f)));
			}

			return bytes;
		}();

		return table[static_cast<std::size_t>(std::clamp(linear, 0.0f, 1.0f) * 65535.0f + 0.5f)];
	}

	static float ByteToLinear(int value)
	{
		static const std::array<float, 256> table = []
		{
			std::array<float, 256> linear{};

			for (std::size_t i = 0; i < linear.size(); ++i)
			{
				linear[i] = MaterialGlow::ToLinear(static_cast<float>(i) / 255.0f);
			}

			return linear;
		}();

		return table[static_cast<std::size_t>(value)];
	}

	// One texture in ten milliseconds, so a weapon with many glowing parts does not hold a frame up.
	template <typename Bake>
	static IDirect3DTexture9* TryGetOrBake(IDirect3DDevice9* device, std::uint64_t key, bool isParticle, Bake bake)
	{
		if (const auto found = glowTextures.find(key); found != glowTextures.end())
		{
			return found->second;
		}

		if (GetTickCount64() - lastBuildTick < 10)
		{
			return nullptr;
		}

		DecodedImage image;
		std::uint64_t hash = 0;
		IDirect3DTexture9* texture = bake(image) ? TryUpload(device, image, hash) : nullptr;
		glowTextures[key] = texture;
		lastBuildTick = GetTickCount64();

		if (!texture)
		{
			LogWarn() << "remix: a glow texture could not be made, the material keeps its plain look";
			return nullptr;
		}

		ExcludeFromOpacityMicromaps(device, hash);

		if (isParticle)
		{
			TagGeneratedTexture(device, hash, TextureTag::Particle);
		}
		else
		{
			for (const TextureTag tag : { TextureTag::Particle, TextureTag::Ignore, TextureTag::Decal, TextureTag::WorldSpaceUi })
			{
				WithdrawGeneratedTag(device, hash, tag);
			}
		}

		return texture;
	}

	IDirect3DTexture9* TryGetModelGlowTexture(IDirect3DDevice9* device, std::uintptr_t material)
	{
		const std::string_view techniqueSet = TechniqueSetOf(material);
		const bool isScaled = techniqueSet.find("sac_emission") != std::string_view::npos;

		if (!isScaled && techniqueSet.find("sac_wpnglow") == std::string_view::npos)
		{
			return nullptr;
		}

		IDirect3DTexture9* map = FindTexture(material, isScaled ? emissionMapHash : emissiveMapHash);
		const float* scale = isScaled ? FindConstant(material, emissionScaleHash) : nullptr;
		std::uint64_t mapHash = 0;

		if (!map || (isScaled && !scale) || !Device::TryGetTextureHash(map, mapHash))
		{
			return nullptr;
		}

		int steps[3] = {};
		std::uint64_t key = 0xCBF29CE484222325ull;
		Mix(key, static_cast<std::uint64_t>(GlowKind::Model));
		Mix(key, mapHash);

		for (int channel = 0; channel < 3; ++channel)
		{
			steps[channel] = scale ? MaterialGlow::ScaleStep(scale[channel]) : 0;
			Mix(key, static_cast<std::uint64_t>(steps[channel] + 2000));
		}

		return TryGetOrBake(device, key, false, [&](DecodedImage& image)
		{
			if (!TryReadTexels(map, image))
			{
				return false;
			}

			int shown[3][256];

			for (int channel = 0; channel < 3; ++channel)
			{
				for (int value = 0; value < 256; ++value)
				{
					shown[channel][value] = ToByte(MaterialGlow::ModelGlow(static_cast<float>(value) / 255.0f,
						MaterialGlow::StepScale(steps[channel])));
				}
			}

			for (std::uint32_t& texel : image.texels)
			{
				texel = PackColour(shown[0][Channel(texel, 16)], shown[1][Channel(texel, 8)], shown[2][Channel(texel, 0)], 255);
			}

			return true;
		});
	}

	bool IsEffectGlowMaterial(std::uintptr_t material)
	{
		return TechniqueSetOf(material).substr(0, 9) == "sac_t7_fx";
	}

	static bool TryReadEffectParms(std::uintptr_t material, MaterialGlow::EffectParms& parms)
	{
		const float* glow = IsEffectGlowMaterial(material) ? FindConstant(material, glowParmsHash) : nullptr;

		if (!glow)
		{
			return false;
		}

		parms.emission = glow[0];
		parms.light = glow[1];
		parms.dissolve = glow[2];
		const float* levels = glow[3] > 0.0f ? FindConstant(material, levelParmsHash) : nullptr;

		if (levels)
		{
			parms.hasLevels = true;
			std::copy_n(levels, 4, parms.levels);
		}

		return true;
	}

	static constexpr int channelShifts[3] = { 16, 8, 0 };

	static float ChannelLight(const MaterialGlow::EffectParms& parms, std::uint32_t colour, int channel)
	{
		return MaterialGlow::VertexLight(parms, static_cast<float>(Channel(colour, channelShifts[channel])) / 255.0f,
			static_cast<float>(Channel(colour, 24)) / 255.0f);
	}

	static PeakSteps FollowLight(std::uintptr_t material, const MaterialGlow::EffectParms& parms, std::uint32_t colour)
	{
		std::lock_guard lock(peakMutex);
		auto& means = lightMeans[material];
		PeakSteps steps{};

		for (int channel = 0; channel < 3; ++channel)
		{
			means[channel].Add(ChannelLight(parms, colour, channel));
			steps[channel] = means[channel].step;
		}

		return steps;
	}

	static PeakSteps GetPeaks(std::uintptr_t material)
	{
		std::lock_guard lock(peakMutex);
		const auto found = lightMeans.find(material);
		PeakSteps steps{};

		for (int channel = 0; found != lightMeans.end() && channel < 3; ++channel)
		{
			steps[channel] = found->second[channel].step;
		}

		return steps;
	}

	static std::uint32_t GlowColour(const MaterialGlow::EffectParms& parms, std::uint32_t colour, const PeakSteps& peaks)
	{
		int shown[3] = {};

		for (int channel = 0; channel < 3; ++channel)
		{
			shown[channel] = ToByte(MaterialGlow::GlowVertexColour(ChannelLight(parms, colour, channel),
				MaterialGlow::StepPeak(peaks[channel])) * effectLightShare);
		}

		return PackColour(shown[0], shown[1], shown[2], Channel(colour, 24));
	}

	static void ApplyEffectVertexGlowUnsafe(std::uintptr_t material, const MaterialGlow::EffectParms& parms,
		std::uintptr_t vertices, const std::uint16_t* indices, std::uint32_t indexCount)
	{
		const auto [first, last] = std::minmax_element(indices, indices + indexCount);
		std::uint32_t strongest = 0;

		for (std::uint32_t vertex = *first; vertex <= *last; ++vertex)
		{
			const auto colour = ReadAt<std::uint32_t>(vertices + vertex * effectVertexStride + effectVertexColour);
			strongest = Channel(colour, 24) > Channel(strongest, 24) ? colour : strongest;
		}

		const PeakSteps peaks = FollowLight(material, parms, strongest);

		for (std::uint32_t vertex = *first; vertex <= *last; ++vertex)
		{
			auto* colour = reinterpret_cast<std::uint32_t*>(vertices + vertex * effectVertexStride + effectVertexColour);
			*colour = GlowColour(parms, *colour, peaks);
		}
	}

	void ApplyEffectVertexGlow(std::uintptr_t material, std::uintptr_t vertices, const std::uint16_t* indices,
		std::uint32_t indexCount)
	{
		MaterialGlow::EffectParms parms;

		if (vertices && indices && indexCount && TryReadEffectParms(material, parms) && MaterialGlow::IsGlowing(parms))
		{
			ApplyEffectVertexGlowUnsafe(material, parms, vertices, indices, indexCount);
		}
	}

	static IDirect3DTexture9* TryGetEffectTexture(IDirect3DDevice9* device, std::uintptr_t material,
		const MaterialGlow::EffectParms& parms, GlowKind kind, const PeakSteps& peaks)
	{
		IDirect3DTexture9* colourMap = FindTexture(material, Iw4::colorMapNameHash);
		IDirect3DTexture9* mask = kind == GlowKind::EffectLight ? FindTexture(material, emissiveMapHash) : nullptr;
		std::uint64_t colourHash = 0;
		std::uint64_t maskHash = 0;

		if (!colourMap || !Device::TryGetTextureHash(colourMap, colourHash))
		{
			return nullptr;
		}

		if (mask)
		{
			Device::TryGetTextureHash(mask, maskHash);
		}

		std::uint64_t key = 0xCBF29CE484222325ull;
		Mix(key, static_cast<std::uint64_t>(kind));
		Mix(key, colourHash);
		Mix(key, maskHash);

		for (const int step : peaks)
		{
			Mix(key, static_cast<std::uint64_t>(step));
		}

		MixFloat(key, parms.dissolve);

		if (mask)
		{
			MixFloat(key, parms.emission);
		}

		for (int i = 0; parms.hasLevels && i < 4; ++i)
		{
			MixFloat(key, parms.levels[i]);
		}

		return TryGetOrBake(device, key, true, [&](DecodedImage& image)
		{
			DecodedImage maskImage;
			const bool hasMask = mask && TryReadTexels(mask, maskImage) && maskImage.width && maskImage.height;

			if (!TryReadTexels(colourMap, image))
			{
				return false;
			}

			const float peak[3] = { MaterialGlow::StepPeak(peaks[0]), MaterialGlow::StepPeak(peaks[1]),
				MaterialGlow::StepPeak(peaks[2]) };

			concurrency::parallel_for(0u, image.height, [&](UINT y)
			{
				for (UINT x = 0; x < image.width; ++x)
				{
					std::uint32_t& texel = image.texels[static_cast<std::size_t>(y) * image.width + x];

					if ((texel & 0x00FFFFFFu) == 0 && kind == GlowKind::EffectLight)
					{
						texel = 0xFF000000u;
						continue;
					}

					const MaterialGlow::Colour source = { ByteToLinear(Channel(texel, 16)), ByteToLinear(Channel(texel, 8)),
						ByteToLinear(Channel(texel, 0)) };
					MaterialGlow::Colour plain;
					float opacity = 0.0f;
					MaterialGlow::EffectSurface(parms, source, static_cast<float>(Channel(texel, 24)) / 255.0f, plain, opacity);

					if (kind == GlowKind::EffectSurface)
					{
						texel = PackColour(ToDisplayByte(plain[0]), ToDisplayByte(plain[1]), ToDisplayByte(plain[2]), ToByte(opacity));
						continue;
					}

					float share = 1.0f;

					if (hasMask)
					{
						const std::size_t maskIndex = static_cast<std::size_t>(y * maskImage.height / image.height) * maskImage.width
							+ x * maskImage.width / image.width;
						share = static_cast<float>(Channel(maskImage.texels[maskIndex], 16)) / 255.0f;
					}

					texel = PackColour(ToDisplayByte(MaterialGlow::EffectGlowLinear(parms, plain[0], opacity, share, peak[0])),
						ToDisplayByte(MaterialGlow::EffectGlowLinear(parms, plain[1], opacity, share, peak[1])),
						ToDisplayByte(MaterialGlow::EffectGlowLinear(parms, plain[2], opacity, share, peak[2])), 255);
				}
			});

			return true;
		});
	}

	namespace
	{
		// Puts the states an effect draw changes back when it is done.
		class EffectState
		{
		public:
			explicit EffectState(IDirect3DDevice9* device) : device(device)
			{
				for (std::size_t i = 0; i < std::size(renderStates); ++i)
				{
					device->GetRenderState(renderStates[i], &renderValues[i]);
				}

				for (std::size_t i = 0; i < std::size(stageStates); ++i)
				{
					device->GetTextureStageState(0, stageStates[i], &stageValues[i]);
				}

				device->GetTexture(0, &texture);
			}

			EffectState(const EffectState&) = delete;
			EffectState& operator=(const EffectState&) = delete;

			~EffectState()
			{
				for (std::size_t i = 0; i < std::size(renderStates); ++i)
				{
					device->SetRenderState(renderStates[i], renderValues[i]);
				}

				for (std::size_t i = 0; i < std::size(stageStates); ++i)
				{
					device->SetTextureStageState(0, stageStates[i], stageValues[i]);
				}

				device->SetTexture(0, texture);

				if (texture)
				{
					texture->Release();
				}
			}

		private:
			static constexpr D3DRENDERSTATETYPE renderStates[] = { D3DRS_ALPHABLENDENABLE, D3DRS_SRCBLEND, D3DRS_DESTBLEND,
				D3DRS_TEXTUREFACTOR };
			static constexpr D3DTEXTURESTAGESTATETYPE stageStates[] = { D3DTSS_COLOROP, D3DTSS_COLORARG1, D3DTSS_COLORARG2,
				D3DTSS_ALPHAOP, D3DTSS_ALPHAARG1, D3DTSS_ALPHAARG2 };

			IDirect3DDevice9* device;
			IDirect3DBaseTexture9* texture = nullptr;
			DWORD renderValues[std::size(renderStates)] = {};
			DWORD stageValues[std::size(stageStates)] = {};
		};
	}

	static void SetStage(IDirect3DDevice9* device, DWORD colourSource, DWORD alphaSource, DWORD factor)
	{
		device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
		device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
		device->SetTextureStageState(0, D3DTSS_COLORARG2, colourSource);
		device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
		device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
		device->SetTextureStageState(0, D3DTSS_ALPHAARG2, alphaSource);
		device->SetRenderState(D3DRS_TEXTUREFACTOR, factor);
	}

	bool TryDrawEffectGlow(IDirect3DDevice9* device, std::uintptr_t material, const std::uint32_t* cloudColour,
		EffectDrawer draw, void* arguments)
	{
		MaterialGlow::EffectParms parms;

		if (!device || !TryReadEffectParms(material, parms))
		{
			return false;
		}

		const bool isGlowing = MaterialGlow::IsGlowing(parms);
		const DWORD ownColour = cloudColour ? D3DTA_TFACTOR : D3DTA_DIFFUSE;
		IDirect3DTexture9* surface = TryGetEffectTexture(device, material, parms, GlowKind::EffectSurface, {});
		PeakSteps peaks{};

		if (isGlowing)
		{
			peaks = cloudColour ? FollowLight(material, parms, *cloudColour) : GetPeaks(material);
		}

		IDirect3DTexture9* light = isGlowing
			? TryGetEffectTexture(device, material, parms, GlowKind::EffectLight, peaks) : nullptr;

		if (!surface || (isGlowing && !light))
		{
			return false;
		}

		const EffectState saved(device);
		device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
		device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);

		// The part that hides what is behind it. A glowing effect is black there, its light follows on top.
		device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
		device->SetTexture(0, surface);

		if (!isGlowing)
		{
			SetStage(device, ownColour, ownColour, cloudColour ? *cloudColour : 0xFFFFFFFFu);
			draw(arguments);
			return true;
		}

		SetStage(device, D3DTA_TFACTOR, ownColour, cloudColour ? *cloudColour & 0xFF000000u : 0xFF000000u);
		draw(arguments);

		// The light, whose fading is already in its colour.
		device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
		device->SetTexture(0, light);
		SetStage(device, ownColour, D3DTA_TEXTURE,
			cloudColour ? GlowColour(parms, *cloudColour, peaks) : 0xFFFFFFFFu);
		draw(arguments);
		return true;
	}

	void ReleaseGlowTextures()
	{
		for (const auto& entry : glowTextures)
		{
			if (entry.second)
			{
				entry.second->Release();
			}
		}

		glowTextures.clear();

		std::lock_guard lock(peakMutex);
		lightMeans.clear();
	}
}
