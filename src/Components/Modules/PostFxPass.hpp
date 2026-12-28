#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>

#include "PostFxLut.hpp"
#include "PostFxShaders.hpp"

// The Direct3D side of PostFx. It knows nothing of the game, so tests/PostFxPassTests.cpp can draw
// it on a device of its own.
namespace Components
{
	class PostFxPass
	{
	public:
		struct Settings
		{
			bool isAntialiased = true;
			// The same effects in fewer passes with fewer samples, for weak graphics chips
			bool isLight = false;
			float bloom = 0.0f;
			float bloomThreshold = 0.7f;
			float sharpen = 0.0f;
			float contrast = 0.0f;
			// Contrast between a place and what is around it
			float clarity = 0.0f;
			float saturation = 0.0f;
			float splitTone = 0.0f;
			float grain = 0.0f;
			float vignette = 0.0f;
			float lut = 0.0f;
			// These need the depth of the scene
			// Several frames put together, needs the last camera as well
			bool isCalm = false;
			// What level floors mirror, for the engine's shaders of the next frame
			float reflections = 0.0f;
			float occlusion = 0.0f;
			float contact = 0.0f;
			float occlusionRadius = 40.0f;
			float shafts = 0.0f;
			float fog = 0.0f;
			float fogHeight = 40.0f;
		};

		// What the camera sees, for the effects that need the depth of the scene
		struct View
		{
			// Distance along the view direction in game units, 0 where there is nothing
			IDirect3DTexture9* depth = nullptr;
			// The same of the things alone that can move by themselves, if known
			IDirect3DTexture9* models = nullptr;
			// Of half the field of view
			float tangentX = 1.0f, tangentY = 1.0f;
			// How far one unit to the right, up and forward goes up in the world
			float up[3] = { 0.0f, 1.0f, 0.0f };
			// Of the eye above the ground the fog lies on
			float eyeHeight = 60.0f;
			// Where the sun is on the screen, 0 to 1 while it is in view
			float sun[2] = { 0.5f, 0.5f };
			float sunColor[3] = { 1.0f, 1.0f, 1.0f };
			// 0 when the sun is behind the camera
			float sunVisibility = 0.0f;
			// Right, up, forward and one of a place to x, y and w on the last picture
			float previous[3][4] = {};
			bool hasPrevious = false;
			// Of this picture, in texels to the right and down
			float shift[2] = {};
		};

		PostFxPass() = default;
		PostFxPass(const PostFxPass&) = delete;
		PostFxPass& operator=(const PostFxPass&) = delete;

		// Only Release lets the device's objects go: at static destruction the device is gone already
		~PostFxPass() = default;

		// Processes the current render target in place. False when nothing was drawn.
		bool Draw(IDirect3DDevice9* device, const Settings& settings, const std::shared_ptr<const PostFxLut>& lut, unsigned int frame, const View& view = {})
		{
			IDirect3DSurface9* target = nullptr;

			if (!device || FAILED(device->GetRenderTarget(0, &target)) || !target)
			{
				return false;
			}

			D3DSURFACE_DESC desc{};
			target->GetDesc(&desc);

			bool isDrawn = false;

			if (this->Prepare(device, desc) && SUCCEEDED(this->state->Capture()))
			{
				this->UpdateLut(device, lut);

				// A depth buffer has to match the size and samples of every target drawn with it
				IDirect3DSurface9* depth = nullptr;
				device->GetDepthStencilSurface(&depth);

				if (SUCCEEDED(device->StretchRect(target, nullptr, this->scene.surface, nullptr, D3DTEXF_NONE)))
				{
					device->SetDepthStencilSurface(nullptr);
					this->DrawChain(device, target, desc, settings, view, frame);
					isDrawn = true;
				}

				device->SetRenderTarget(0, target);
				device->SetDepthStencilSurface(depth);
				Drop(depth);
				this->state->Apply();
			}

			target->Release();
			return isDrawn;
		}

		// Darkens corners and the ground under things in the current render target. For the moment between the solid
		// world and its smoke: done later, the shade of what stands behind the smoke would lie on top of it. False when
		// nothing was drawn, Draw has to do it then.
		bool Shade(IDirect3DDevice9* device, Settings settings, const View& view)
		{
			IDirect3DSurface9* target = nullptr;

			if (!device || !view.depth || !(settings.occlusion > 0.0f || settings.contact > 0.0f) || FAILED(device->GetRenderTarget(0, &target)) || !target)
			{
				return false;
			}

			D3DSURFACE_DESC desc{};
			target->GetDesc(&desc);

			bool isDrawn = false;

			// Draw decides for which target everything here is made. Another one belongs to something else than the scene.
			if (this->IsReady(device, desc) && SUCCEEDED(this->state->Capture()))
			{
				IDirect3DSurface9* depth = nullptr;
				device->GetDepthStencilSurface(&depth);

				if (SUCCEEDED(device->StretchRect(target, nullptr, this->scene.surface, nullptr, D3DTEXF_NONE)))
				{
					settings.shafts = 0.0f;
					settings.fog = 0.0f;

					device->SetDepthStencilSurface(nullptr);
					this->SetStates();
					this->SetView(view);
					this->PrepareAtmosphere(settings, view, this->scene);
					// The scene's alpha is not ours to change
					device->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE);
					this->DrawQuad(settings.isLight ? ATMOSPHERE_LIGHT : ATMOSPHERE, target, desc.Width, desc.Height, this->scene, this->occlusion.texture);
					isDrawn = true;
				}

				device->SetRenderTarget(0, target);
				device->SetDepthStencilSurface(depth);
				Drop(depth);
				this->state->Apply();
			}

			target->Release();
			return isDrawn;
		}

		// The device drops everything here when it is reset
		void Release()
		{
			Drop(this->scene);
			Drop(this->smooth);
			Drop(this->edges);
			Drop(this->weights);
			Drop(this->lit);
			Drop(this->occlusion);
			Drop(this->occlusionBlur);
			Drop(this->shafts);
			Drop(this->shaftBlur);
			Drop(this->haze);
			Drop(this->history[0]);
			Drop(this->history[1]);
			Drop(this->mirror);
			Drop(this->mirrorBlur);

			for (unsigned int i = 0; i < maxLevels; ++i)
			{
				Drop(this->down[i]);
				Drop(this->up[i]);
			}

			for (auto*& shader : this->shaders)
			{
				Drop(shader);
			}

			Drop(this->quad);
			Drop(this->state);
			Drop(this->lutTexture);

			this->lutSource.reset();
			this->owner = nullptr;
			this->levels = 0;
			this->hasFailed = false;
			this->hasHistory = false;
			this->hasReflections = false;
		}

		// The next frame starts anew
		void Forget()
		{
			this->hasHistory = false;
			this->hasReflections = false;
		}

		// What the last frame's floors mirrored, null when it did not look for it
		[[nodiscard]] IDirect3DTexture9* Reflections() const { return this->hasReflections ? this->mirrorBlur.texture : nullptr; }

		[[nodiscard]] bool HasFailed() const { return this->hasFailed; }

	private:
		enum Shader
		{
			OCCLUSION,
			OCCLUSION_LIGHT,
			OCCLUSION_BLUR,
			TEMPORAL,
			TEMPORAL_LIGHT,
			MIRROR,
			MIRROR_BLUR,
			SUN_MASK,
			SUN_BLUR,
			ATMOSPHERE,
			ATMOSPHERE_LIGHT,
			BLOOM_PREFILTER,
			BLOOM_DOWN,
			BLOOM_UP,
			AA_EDGES,
			AA_WEIGHTS,
			AA_BLEND,
			COMPOSITE,
			COMPOSITE_LIGHT,
			SHADER_COUNT,
		};

		static constexpr unsigned int maxLevels = 6;
		static constexpr DWORD depthSampler = 3;
		static constexpr DWORD shaftSampler = 4;
		static constexpr DWORD hazeSampler = 5;
		static constexpr DWORD glowSampler = 6;
		static constexpr DWORD historySampler = 7;
		static constexpr DWORD modelSampler = 8;
		static constexpr DWORD samplerCount = 9;
		// Where the engine's shaders read the reflections
		static constexpr DWORD reflectionSampler = 14;
		static constexpr unsigned int minLevelSize = 8;
		// How much of the wider glow each level adds to the one below
		static constexpr float bloomSpread = 0.75f;
		// Closer is the gun in the player's hands, farther is the sky. Game units.
		static constexpr float gunDistance = 20.0f;
		static constexpr float skyDistance = 100000.0f;
		// The fog starts beyond the player's own surroundings and gets this much thicker with each unit
		static constexpr float fogStart = 150.0f;
		static constexpr float fogDensity = 0.003f;
		static constexpr unsigned int hazeLevel = 4;

		struct Target
		{
			IDirect3DTexture9* texture = nullptr;
			IDirect3DSurface9* surface = nullptr;
			unsigned int width = 0;
			unsigned int height = 0;
		};

		struct Vertex
		{
			float x, y, z;
			float u, v;
		};

		IDirect3DDevice9* owner = nullptr;
		D3DSURFACE_DESC targetDesc{};
		Target scene, smooth, edges, weights;
		Target lit, occlusion, occlusionBlur, shafts, shaftBlur, haze;
		Target history[2], mirror, mirrorBlur;
		Target down[maxLevels];
		Target up[maxLevels];
		unsigned int levels = 0;
		IDirect3DVertexShader9* quad = nullptr;
		IDirect3DPixelShader9* shaders[SHADER_COUNT] = {};
		IDirect3DStateBlock9* state = nullptr;
		IDirect3DVolumeTexture9* lutTexture = nullptr;
		std::shared_ptr<const PostFxLut> lutSource;
		bool hasFailed = false;
		bool hasHistory = false;
		bool hasReflections = false;
		unsigned int newest = 0;

		template <typename T>
		static void Drop(T*& object)
		{
			if (object)
			{
				object->Release();
				object = nullptr;
			}
		}

		static void Drop(Target& target)
		{
			Drop(target.surface);
			Drop(target.texture);
			target = {};
		}

		static bool Create(IDirect3DDevice9* device, Target& target, unsigned int width, unsigned int height, D3DFORMAT format)
		{
			target.width = width;
			target.height = height;

			return SUCCEEDED(device->CreateTexture(width, height, 1, D3DUSAGE_RENDERTARGET, format, D3DPOOL_DEFAULT, &target.texture, nullptr))
				&& SUCCEEDED(target.texture->GetSurfaceLevel(0, &target.surface));
		}

		bool CreateBloom(D3DFORMAT format)
		{
			unsigned int width = this->targetDesc.Width / 2;
			unsigned int height = this->targetDesc.Height / 2;

			for (this->levels = 0; this->levels < maxLevels && std::min(width, height) >= minLevelSize; ++this->levels)
			{
				if (!Create(this->owner, this->down[this->levels], width, height, format) || !Create(this->owner, this->up[this->levels], width, height, format))
				{
					for (unsigned int i = 0; i < maxLevels; ++i)
					{
						Drop(this->down[i]);
						Drop(this->up[i]);
					}

					this->levels = 0;
					return false;
				}

				width /= 2;
				height /= 2;
			}

			return true;
		}

		[[nodiscard]] bool IsMadeFor(const IDirect3DDevice9* device, const D3DSURFACE_DESC& desc) const
		{
			return this->owner == device && this->targetDesc.Width == desc.Width && this->targetDesc.Height == desc.Height && this->targetDesc.Format == desc.Format;
		}

		[[nodiscard]] bool IsReady(const IDirect3DDevice9* device, const D3DSURFACE_DESC& desc) const
		{
			return this->IsMadeFor(device, desc) && !this->hasFailed;
		}

		bool Prepare(IDirect3DDevice9* device, const D3DSURFACE_DESC& desc)
		{
			if (this->IsMadeFor(device, desc))
			{
				return !this->hasFailed;
			}

			this->Release();
			this->owner = device;
			this->targetDesc = desc;

			const std::uint8_t* const code[] =
			{
				PostFxShaders::occlusion,
				PostFxShaders::occlusionLight,
				PostFxShaders::occlusionBlur,
				PostFxShaders::temporal,
				PostFxShaders::temporalLight,
				PostFxShaders::mirror,
				PostFxShaders::mirrorBlur,
				PostFxShaders::sunMask,
				PostFxShaders::sunBlur,
				PostFxShaders::atmosphere,
				PostFxShaders::atmosphereLight,
				PostFxShaders::bloomPrefilter,
				PostFxShaders::bloomDown,
				PostFxShaders::bloomUp,
				PostFxShaders::aaEdges,
				PostFxShaders::aaWeights,
				PostFxShaders::aaBlend,
				PostFxShaders::composite,
				PostFxShaders::compositeLight,
			};
			static_assert(std::size(code) == SHADER_COUNT);

			const unsigned int halfWidth = std::max(desc.Width / 2, 1u);
			const unsigned int halfHeight = std::max(desc.Height / 2, 1u);
			const unsigned int quarterWidth = std::max(desc.Width / 4, 1u);
			const unsigned int quarterHeight = std::max(desc.Height / 4, 1u);

			bool isCreated = Create(device, this->scene, desc.Width, desc.Height, desc.Format)
				&& Create(device, this->smooth, desc.Width, desc.Height, desc.Format)
				&& Create(device, this->edges, desc.Width, desc.Height, D3DFMT_A8R8G8B8)
				&& Create(device, this->weights, desc.Width, desc.Height, D3DFMT_A8R8G8B8)
				&& Create(device, this->lit, desc.Width, desc.Height, desc.Format)
				&& Create(device, this->occlusion, halfWidth, halfHeight, D3DFMT_G16R16F)
				&& Create(device, this->occlusionBlur, halfWidth, halfHeight, D3DFMT_G16R16F)
				&& Create(device, this->shafts, quarterWidth, quarterHeight, D3DFMT_A8R8G8B8)
				&& Create(device, this->shaftBlur, quarterWidth, quarterHeight, D3DFMT_A8R8G8B8)
				&& Create(device, this->haze, std::max(desc.Width >> (hazeLevel + 1), 1u), std::max(desc.Height >> (hazeLevel + 1), 1u), D3DFMT_A8R8G8B8)
				&& SUCCEEDED(device->CreateVertexShader(reinterpret_cast<const DWORD*>(PostFxShaders::quad), &this->quad))
				&& SUCCEEDED(device->CreateStateBlock(D3DSBT_ALL, &this->state));

			for (unsigned int i = 0; i < SHADER_COUNT && isCreated; ++i)
			{
				isCreated = SUCCEEDED(device->CreatePixelShader(reinterpret_cast<const DWORD*>(code[i]), &this->shaders[i]));
			}

			// 8 bit bands in wide, dark glows, but it is better than no bloom
			isCreated = isCreated && (this->CreateBloom(D3DFMT_A16B16G16R16F) || this->CreateBloom(D3DFMT_A8R8G8B8));

			if (!isCreated)
			{
				// Stays failed for this target until the device is reset, so it is not retried every frame
				this->Release();
				this->owner = device;
				this->targetDesc = desc;
				this->hasFailed = true;
			}

			return isCreated;
		}

		void UpdateLut(IDirect3DDevice9* device, const std::shared_ptr<const PostFxLut>& lut)
		{
			if (lut == this->lutSource)
			{
				return;
			}

			Drop(this->lutTexture);
			this->lutSource = lut;

			if (!lut)
			{
				return;
			}

			// Dynamic, because a Direct3D 9Ex device has no managed pool
			const UINT size = lut->size;
			D3DLOCKED_BOX box{};

			if (FAILED(device->CreateVolumeTexture(size, size, size, 1, D3DUSAGE_DYNAMIC, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &this->lutTexture, nullptr)))
			{
				this->lutTexture = nullptr;
				return;
			}

			if (FAILED(this->lutTexture->LockBox(0, &box, nullptr, D3DLOCK_DISCARD)))
			{
				Drop(this->lutTexture);
				return;
			}

			for (UINT z = 0; z < size; ++z)
			{
				for (UINT y = 0; y < size; ++y)
				{
					auto* const row = static_cast<std::uint8_t*>(box.pBits) + static_cast<std::size_t>(z) * box.SlicePitch + static_cast<std::size_t>(y) * box.RowPitch;
					const auto* const source = lut->pixels.data() + (static_cast<std::size_t>(z) * size + y) * size;
					std::copy_n(source, size, reinterpret_cast<std::uint32_t*>(row));
				}
			}

			this->lutTexture->UnlockBox(0);
		}

		void SetStates()
		{
			auto* const d = this->owner;

			d->SetVertexShader(this->quad);
			d->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1);
			d->SetStreamSourceFreq(0, 1);
			d->SetStreamSourceFreq(1, 1);
			d->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
			d->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
			d->SetRenderState(D3DRS_STENCILENABLE, FALSE);
			d->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
			d->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
			d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
			d->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
			d->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
			d->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
			d->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
			d->SetRenderState(D3DRS_MULTISAMPLEMASK, 0xFFFFFFFF);
			d->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA);

			d->SetTexture(reflectionSampler, nullptr);

			for (DWORD sampler = 0; sampler < samplerCount; ++sampler)
			{
				d->SetSamplerState(sampler, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
				d->SetSamplerState(sampler, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
				d->SetSamplerState(sampler, D3DSAMP_ADDRESSW, D3DTADDRESS_CLAMP);
				// Between a near and a far depth there is nothing
				const DWORD filter = sampler == depthSampler || sampler == modelSampler ? D3DTEXF_POINT : D3DTEXF_LINEAR;
				d->SetTexture(sampler, nullptr);
				d->SetSamplerState(sampler, D3DSAMP_MINFILTER, filter);
				d->SetSamplerState(sampler, D3DSAMP_MAGFILTER, filter);
				d->SetSamplerState(sampler, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
				d->SetSamplerState(sampler, D3DSAMP_MIPMAPLODBIAS, 0);
				d->SetSamplerState(sampler, D3DSAMP_MAXMIPLEVEL, 0);
				d->SetSamplerState(sampler, D3DSAMP_SRGBTEXTURE, FALSE);
			}
		}

		void DrawQuad(Shader shader, IDirect3DSurface9* target, unsigned int width, unsigned int height, const Target& source, IDirect3DTexture9* second)
		{
			auto* const d = this->owner;

			// A texture can not be read while it is the target
			d->SetTexture(0, nullptr);
			d->SetTexture(1, nullptr);
			d->SetRenderTarget(0, target);
			d->SetTexture(0, source.texture);
			d->SetTexture(1, second);
			d->SetPixelShader(this->shaders[shader]);

			const float texel[4] =
			{
				1.0f / static_cast<float>(source.width),
				1.0f / static_cast<float>(source.height),
				static_cast<float>(source.width),
				static_cast<float>(source.height),
			};
			d->SetPixelShaderConstantF(0, texel, 1);

			// Direct3D 9 puts pixel centres on whole numbers, half a pixel off the texel centres
			const float x = 1.0f / static_cast<float>(width);
			const float y = 1.0f / static_cast<float>(height);
			const Vertex vertices[] =
			{
				{ -1.0f - x, 1.0f + y, 0.0f, 0.0f, 0.0f },
				{ 1.0f - x, 1.0f + y, 0.0f, 1.0f, 0.0f },
				{ -1.0f - x, -1.0f + y, 0.0f, 0.0f, 1.0f },
				{ 1.0f - x, -1.0f + y, 0.0f, 1.0f, 1.0f },
			};

			d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, vertices, sizeof(Vertex));
		}

		void DrawQuad(Shader shader, const Target& target, const Target& source, IDirect3DTexture9* second = nullptr)
		{
			this->DrawQuad(shader, target.surface, target.width, target.height, source, second);
		}

		// What every pass needs that reads the depth
		void SetView(const View& view)
		{
			const float control[4] = { view.tangentX, view.tangentY, gunDistance, skyDistance };
			const float upward[4] = { view.up[0], view.up[1], view.up[2], std::max(view.eyeHeight, 0.0f) };
			this->owner->SetPixelShaderConstantF(5, control, 1);
			this->owner->SetPixelShaderConstantF(7, upward, 1);
			this->owner->SetPixelShaderConstantF(11, &view.previous[0][0], 3);
			this->owner->SetTexture(depthSampler, view.depth);
		}

		// Finer than the picture, or the last steps of a slow blend would get lost
		bool PrepareHistory()
		{
			constexpr D3DFORMAT format = D3DFMT_A2R10G10B10;

			for (auto& target : this->history)
			{
				if (!target.surface && !Create(this->owner, target, this->targetDesc.Width, this->targetDesc.Height, format))
				{
					Drop(target);
					return false;
				}
			}

			return true;
		}

		bool PrepareMirror()
		{
			const unsigned int width = std::max(this->targetDesc.Width / 2, 1u), height = std::max(this->targetDesc.Height / 2, 1u);

			for (auto* const target : { &this->mirror, &this->mirrorBlur })
			{
				if (!target->surface && !Create(this->owner, *target, width, height, D3DFMT_A8R8G8B8))
				{
					Drop(*target);
					return false;
				}
			}

			return true;
		}

		const Target& DrawTemporal(const Settings& settings, const View& view, const Target& image)
		{
			auto* const d = this->owner;
			const Target& last = this->history[this->newest];
			this->newest ^= 1;
			const Target& next = this->history[this->newest];

			if (this->hasHistory && view.hasPrevious)
			{
				const float calm[4] = { 0.0f, view.shift[0], view.shift[1], view.models ? 1.0f : 0.0f };
				d->SetPixelShaderConstantF(14, calm, 1);
				d->SetTexture(historySampler, last.texture);
				d->SetTexture(modelSampler, view.models);
				this->DrawQuad(settings.isLight ? TEMPORAL_LIGHT : TEMPORAL, next, image);
				d->SetTexture(historySampler, nullptr);
				d->SetTexture(modelSampler, nullptr);
			}
			else
			{
				d->StretchRect(image.surface, nullptr, next.surface, nullptr, D3DTEXF_NONE);
			}

			this->hasHistory = true;
			return next;
		}

		// The levels add up to the glow of a large bright area. One less must not dim it
		[[nodiscard]] float BloomScale(const Settings& settings) const
		{
			if (!settings.isLight || this->levels < 2)
			{
				return 1.0f;
			}

			const float last = std::pow(bloomSpread, static_cast<float>(this->levels));
			return (1.0f - last) / (1.0f - last / bloomSpread);
		}

		IDirect3DTexture9* DrawBloom(const Settings& settings, const Target& image)
		{
			const float control[4] = { settings.bloomThreshold, std::max(settings.bloomThreshold * 0.5f, 0.01f), bloomSpread, 0.0f };
			this->owner->SetPixelShaderConstantF(1, control, 1);

			// The light quality leaves the largest level out, its reads lie twice as far apart instead
			const unsigned int first = settings.isLight && this->levels > 1 ? 1 : 0;
			Target source = image;
			source.width >>= first;
			source.height >>= first;
			this->DrawQuad(BLOOM_PREFILTER, this->down[first], source);

			for (unsigned int i = first + 1; i < this->levels; ++i)
			{
				this->DrawQuad(BLOOM_DOWN, this->down[i], this->down[i - 1]);
			}

			const Target* wider = &this->down[this->levels - 1];

			for (unsigned int i = this->levels - 1; i-- > first;)
			{
				this->DrawQuad(BLOOM_UP, this->up[i], *wider, this->down[i].texture);
				wider = &this->up[i];
			}

			return wider->texture;
		}

		// The colours around each place, for the fog and the clarity
		void DrawHaze(const Target& image)
		{
			// Straight to a quarter of the size, with the reads twice as far apart so that none of the picture is missed
			const unsigned int last = std::min(hazeLevel, this->levels - 1);
			const unsigned int first = std::min(1u, last);
			Target source = image;
			source.width >>= first;
			source.height >>= first;
			this->DrawQuad(BLOOM_DOWN, this->down[first], source);

			for (unsigned int i = first + 1; i <= last; ++i)
			{
				this->DrawQuad(BLOOM_DOWN, this->down[i], this->down[i - 1]);
			}

			this->DrawQuad(BLOOM_DOWN, this->haze, this->down[last]);
			this->owner->SetTexture(hazeSampler, this->haze.texture);
		}

		// Occlusion, light shafts and ground fog. The pass that adds them to the picture finds them bound afterwards, with every strength
		// at 0 when there is nothing to add. False in that case.
		bool PrepareAtmosphere(const Settings& settings, const View& view, const Target& image)
		{
			const bool hasShafts = settings.shafts > 0.0f && view.sunVisibility > 0.0f;
			const bool hasFog = settings.fog > 0.0f && this->levels > 0;
			const bool hasOcclusion = settings.occlusion > 0.0f || settings.contact > 0.0f;
			auto* const d = this->owner;

			if (!view.depth || (!hasShafts && !hasFog && !hasOcclusion))
			{
				constexpr float nothing[6][4] = {};
				d->SetPixelShaderConstantF(5, &nothing[0][0], 6);
				return false;
			}

			const float width = static_cast<float>(this->targetDesc.Width);
			const float height = static_cast<float>(this->targetDesc.Height);
			const float constants[6][4] =
			{
				{ view.tangentX, view.tangentY, gunDistance, skyDistance },
				{ settings.occlusionRadius, settings.occlusion, width * 0.5f / view.tangentX, settings.contact },
				{ view.up[0], view.up[1], view.up[2], std::max(view.eyeHeight, 0.0f) },
				{ hasFog ? fogDensity : 0.0f, std::max(settings.fogHeight, 1.0f), fogStart, settings.fog },
				{ view.sun[0], view.sun[1], hasShafts ? settings.shafts * view.sunVisibility : 0.0f, width / height },
				{ view.sunColor[0], view.sunColor[1], view.sunColor[2], 0.0f },
			};

			d->SetPixelShaderConstantF(5, &constants[0][0], 6);
			d->SetTexture(depthSampler, view.depth);

			if (hasOcclusion)
			{
				const float across[4] = { 1.0f / static_cast<float>(this->occlusion.width), 0.0f, 0.0f, 0.0f };
				const float along[4] = { 0.0f, 1.0f / static_cast<float>(this->occlusion.height), 0.0f, 0.0f };

				this->DrawQuad(settings.isLight ? OCCLUSION_LIGHT : OCCLUSION, this->occlusion, image);
				d->SetPixelShaderConstantF(1, across, 1);
				this->DrawQuad(OCCLUSION_BLUR, this->occlusionBlur, this->occlusion);
				d->SetPixelShaderConstantF(1, along, 1);
				this->DrawQuad(OCCLUSION_BLUR, this->occlusion, this->occlusionBlur);
			}

			if (hasShafts)
			{
				const float close[4] = { 0.12f, 0.0f, 0.0f, 0.0f };
				const float wide[4] = { 0.85f, 0.0f, 0.0f, 0.0f };

				this->DrawQuad(SUN_MASK, this->shafts, image);
				d->SetPixelShaderConstantF(1, close, 1);
				this->DrawQuad(SUN_BLUR, this->shaftBlur, this->shafts);
				d->SetPixelShaderConstantF(1, wide, 1);
				this->DrawQuad(SUN_BLUR, this->shafts, this->shaftBlur);
			}

			d->SetTexture(shaftSampler, hasShafts ? this->shafts.texture : nullptr);
			return true;
		}

		void DrawChain(IDirect3DDevice9* device, IDirect3DSurface9* target, const D3DSURFACE_DESC& desc, const Settings& settings, const View& view, unsigned int frame)
		{
			this->SetStates();
			this->SetView(view);

			const Target* image = &this->scene;

			const float clarity = this->levels > 0 ? settings.clarity : 0.0f;

			if (clarity > 0.0f || (settings.fog > 0.0f && view.depth && this->levels > 0))
			{
				this->DrawHaze(*image);
			}

			const bool isCalm = settings.isCalm && view.depth && this->PrepareHistory();
			const bool isOnePass = settings.isLight && settings.isAntialiased;
			const bool hasAtmosphere = this->PrepareAtmosphere(settings, view, *image);
			IDirect3DTexture9* const occlusionTexture = hasAtmosphere && (settings.occlusion > 0.0f || settings.contact > 0.0f) ? this->occlusion.texture : nullptr;

			// The depth moves with the picture, so what is made from it has to be calmed as well
			if (hasAtmosphere && (isCalm || !isOnePass))
			{
				this->DrawQuad(settings.isLight ? ATMOSPHERE_LIGHT : ATMOSPHERE, this->lit, *image, occlusionTexture);
				image = &this->lit;
			}

			this->SetView(view);

			if (isCalm)
			{
				image = &this->DrawTemporal(settings, view, *image);
			}
			else
			{
				this->hasHistory = false;
			}

			this->hasReflections = settings.reflections > 0.0f && view.depth && this->PrepareMirror();

			if (this->hasReflections)
			{
				const float strength[4] = { settings.reflections, 0.0f, 0.0f, 0.0f };
				this->DrawQuad(MIRROR, this->mirror, *image);
				device->SetPixelShaderConstantF(1, strength, 1);
				this->DrawQuad(MIRROR_BLUR, this->mirrorBlur, this->mirror);
			}

			IDirect3DTexture9* bloom = nullptr;

			if (settings.bloom > 0.0f && this->levels > 0)
			{
				bloom = this->DrawBloom(settings, *image);
			}

			// Frames put together have smooth edges already. Looking for edges in them flickers on lines thinner than a pixel.
			if (settings.isAntialiased && !isOnePass && !isCalm)
			{
				this->DrawQuad(AA_EDGES, this->edges, *image);
				this->DrawQuad(AA_WEIGHTS, this->weights, this->edges);
				this->DrawQuad(AA_BLEND, this->smooth, *image, this->weights.texture);
				image = &this->smooth;
			}

			const float lutSize = this->lutTexture ? static_cast<float>(this->lutSource->size) : 1.0f;
			const float constants[3][4] =
			{
				{ settings.contrast, settings.saturation, settings.splitTone, settings.sharpen },
				{ settings.grain, settings.vignette, static_cast<float>(frame % 64), bloom ? settings.bloom * this->BloomScale(settings) : 0.0f },
				{ (lutSize - 1.0f) / lutSize, 0.5f / lutSize, this->lutTexture ? settings.lut : 0.0f, clarity },
			};

			device->SetPixelShaderConstantF(2, &constants[0][0], 3);
			device->SetTexture(2, this->lutTexture);
			// The scene's alpha is not ours to change
			device->SetRenderState(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE);

			if (isOnePass)
			{
				const float calm[4] = { isCalm ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f };
				device->SetPixelShaderConstantF(14, calm, 1);
				device->SetTexture(glowSampler, bloom);
				this->DrawQuad(COMPOSITE_LIGHT, target, desc.Width, desc.Height, *image, occlusionTexture);
			}
			else
			{
				this->DrawQuad(COMPOSITE, target, desc.Width, desc.Height, *image, bloom);
			}
		}
	};
}
