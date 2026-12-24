#pragma once

#include "ReflectionProbe.hpp"

// Gives every map the repaired reflection images next to the ones it came with. An image holds the
// texture r_zw3Graphics asks for and that one holds the other, so both go when the engine releases it.
namespace Components::RendererReflections
{
	// Uploads a compressed image that was read from an iwi, the only call
	constexpr std::uintptr_t Image_UploadCompressed = 0x14006A010;
	constexpr std::uintptr_t uploadCall = 0x14006A4C1;

	// The repaired texture on an original one, and the other way round
	constexpr GUID repairedKey = { 0x6d1f3c52, 0x8a0e, 0x4b57, { 0x9c, 0x21, 0x5e, 0x77, 0x30, 0xd4, 0xa1, 0x18 } };
	constexpr GUID originalKey = { 0x6d1f3c53, 0x8a0e, 0x4b57, { 0x9c, 0x21, 0x5e, 0x77, 0x30, 0xd4, 0xa1, 0x18 } };

	inline Utils::Hook uploadHook;

	inline IDirect3DCubeTexture9* CreateRepaired(IDirect3DCubeTexture9* original, const ReflectionProbe::Images& images, D3DFORMAT format)
	{
		D3DSURFACE_DESC shape{};
		IDirect3DDevice9* const device = *Game::dx_device;
		IDirect3DCubeTexture9* texture = nullptr;

		if (!device || FAILED(original->GetLevelDesc(0, &shape)) || shape.Width != images.size
			|| FAILED(device->CreateCubeTexture(images.size, original->GetLevelCount(), shape.Usage, images.isPlain ? D3DFMT_A8R8G8B8 : format, shape.Pool, &texture, nullptr)))
		{
			return nullptr;
		}

		for (std::uint32_t level = 0; level < std::min<std::uint32_t>(texture->GetLevelCount(), ReflectionProbe::LevelCount(images.size)); ++level)
		{
			const std::size_t edge = std::max(images.size >> level, 1u);
			const std::size_t rows = images.isPlain ? edge : (edge + 3) / 4;
			const std::size_t rowBytes = rows * images.unitBytes;

			for (std::uint32_t face = 0; face < ReflectionProbe::faces; ++face)
			{
				D3DLOCKED_RECT locked{};

				if (FAILED(texture->LockRect(static_cast<D3DCUBEMAP_FACES>(face), level, &locked, nullptr, 0)))
				{
					texture->Release();
					return nullptr;
				}

				const auto* const from = images.data.data() + ReflectionProbe::Offset(images.size, face, level, images.unitBytes, images.isPlain);

				for (std::size_t row = 0; row < rows; ++row)
				{
					std::memcpy(static_cast<std::uint8_t*>(locked.pBits) + row * locked.Pitch, from + row * rowBytes, rowBytes);
				}

				texture->UnlockRect(static_cast<D3DCUBEMAP_FACES>(face), level);
			}
		}

		return texture;
	}

	// Of the images loaded since the last world came up
	inline std::atomic_uint seen = 0, sorted = 0, darkened = 0;

	inline bool IsReflection(const Game::GfxImage* image)
	{
		return image->mapType == Game::MAPTYPE_CUBE && image->name && std::strstr(image->name, "reflection_probe");
	}

	// The data as it stands in an iwi
	inline void Keep(const Game::GfxImage* image, const std::uint8_t* data, std::size_t bytes, std::uint32_t size, std::uint32_t blockBytes, D3DFORMAT format)
	{
		++seen;
		const auto repaired = ReflectionProbe::Repair(data, bytes, size, blockBytes);

		if (!repaired)
		{
			return;
		}

		if (auto* const texture = CreateRepaired(static_cast<IDirect3DCubeTexture9*>(image->texture.basemap), *repaired, format))
		{
			image->texture.basemap->SetPrivateData(repairedKey, texture, sizeof(IUnknown*), D3DSPD_IUNKNOWN);
			texture->Release();
			++(repaired->isPlain ? darkened : sorted);
		}
	}

	// An image that came inside a fastfile, every face with its levels
	inline void OnTextureLoaded(const Game::GfxImageLoadDef* loadDef, const Game::GfxImage* image)
	{
		constexpr int noLevels = 2;

		if (!uploadHook.IsInstalled() || !image->texture.basemap || !IsReflection(image) || image->width != image->height || loadDef->flags & noLevels)
		{
			return;
		}

		const auto format = static_cast<D3DFORMAT>(loadDef->format);
		const std::uint32_t blockBytes = format == D3DFMT_DXT1 ? ReflectionProbe::dxt1Bytes : ReflectionProbe::dxt5Bytes;
		const auto bytes = static_cast<std::size_t>(loadDef->resourceSize);

		if ((format == D3DFMT_DXT1 || format == D3DFMT_DXT5) && bytes == ReflectionProbe::FaceBytes(image->width, blockBytes) * ReflectionProbe::faces)
		{
			const auto data = ReflectionProbe::SortByLevel(loadDef->data, image->width, blockBytes);
			Keep(image, data.data(), bytes, image->width, blockBytes, format);
		}
	}

	inline void UploadCompressed(Game::GfxImage* image, const Game::GfxImageFileHeader* header, const std::uint8_t* data, D3DFORMAT format, int blockBytes)
	{
		reinterpret_cast<void(*)(Game::GfxImage*, const Game::GfxImageFileHeader*, const std::uint8_t*, D3DFORMAT, int)>(Utils::Hook::Rebase(Image_UploadCompressed))(image, header, data, format, blockBytes);

		if (!image->texture.basemap || !IsReflection(image) || (format != D3DFMT_DXT1 && format != D3DFMT_DXT5) || image->picmip.platform[0] != 0 || header->dimensions[0] != header->dimensions[1])
		{
			return;
		}

		Keep(image, data, static_cast<std::size_t>(header->fileSizeForPicmip[0]) - sizeof(*header), static_cast<std::uint32_t>(header->dimensions[0]), static_cast<std::uint32_t>(blockBytes), format);
	}

	// Puts the texture that hangs on the image's own one under this key in its place
	inline bool Swap(Game::GfxImage* image, const GUID& wanted, const GUID& other)
	{
		IUnknown* held = nullptr;
		DWORD size = sizeof(held);
		auto* const current = image->texture.basemap;

		if (FAILED(current->GetPrivateData(wanted, &held, &size)) || !held)
		{
			return false;
		}

		// Both are cube textures from here. Reading it took a reference, which the image keeps now.
		auto* const next = static_cast<IDirect3DCubeTexture9*>(held);

		if (FAILED(next->SetPrivateData(other, current, sizeof(IUnknown*), D3DSPD_IUNKNOWN)))
		{
			next->Release();
			return false;
		}

		image->texture.basemap = next;
		current->FreePrivateData(wanted);
		current->Release();
		return true;
	}

	// Models draw with the images, the surfaces of the world with a list of their textures
	inline void Choose(IDirect3DDevice9*)
	{
		const auto* const world = Utils::Hook::Get<const Game::GfxWorld*>(RendererDepthBias::worldAddress);

		if (!world || !world->draw.reflectionProbes || !world->draw.reflectionProbeTextures)
		{
			return;
		}

		if (const auto loaded = seen.exchange(0))
		{
			Logger::Print("renderer: {} reflection images loaded, {} sorted, {} darkened\n", loaded, sorted.exchange(0), darkened.exchange(0));
		}

		const bool isOn = RendererUpgrades::IsOn();
		unsigned int changed = 0;

		for (unsigned int i = 0; i < world->draw.reflectionProbeCount; ++i)
		{
			auto* const image = world->draw.reflectionProbes[i];

			if (!image || !image->texture.basemap)
			{
				continue;
			}

			changed += Swap(image, isOn ? repairedKey : originalKey, isOn ? originalKey : repairedKey);
			world->draw.reflectionProbeTextures[i].basemap = image->texture.basemap;
		}

		if (changed)
		{
			Logger::Print("renderer: {} of {} reflection images of {} are the {} ones\n", changed, world->draw.reflectionProbeCount, world->baseName ? world->baseName : "the map", isOn ? "repaired" : "original");
		}
	}

	inline bool Install()
	{
		return Utils::Hook::BranchesTo(uploadCall, Image_UploadCompressed, HOOK_CALL)
			&& uploadHook.Initialize(uploadCall, reinterpret_cast<void*>(UploadCompressed), HOOK_CALL)->Install()->IsInstalled();
	}
}
