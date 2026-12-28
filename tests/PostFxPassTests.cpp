// Draws the real PostFxPass on a Direct3D 9 device and checks the pixels it leaves behind.
// With a folder as argument it also writes the pictures there, to look at them.

#include <windows.h>
#include <d3d9.h>
#undef min
#undef max

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "../src/Components/Modules/PostFxPass.hpp"

using Components::PostFxLut;
using Components::PostFxPass;

namespace
{
	int failures = 0;

	void Check(bool isTrue, const char* what)
	{
		std::printf("%s  %s\n", isTrue ? "ok    " : "FAILED", what);
		failures += isTrue ? 0 : 1;
	}

	struct Image
	{
		int width = 0, height = 0;
		std::vector<std::uint32_t> pixels;

		Image(int w, int h, std::uint32_t color = 0xFF000000) : width(w), height(h), pixels(static_cast<std::size_t>(w) * h, color) {}
		std::uint32_t& At(int x, int y) { return pixels[static_cast<std::size_t>(y) * width + x]; }
		int Channel(int x, int y, int shift) const { return pixels[static_cast<std::size_t>(y) * width + x] >> shift & 0xFF; }

		void Save(const std::string& path) const
		{
			BITMAPFILEHEADER file{};
			BITMAPINFOHEADER info{};
			const DWORD size = static_cast<DWORD>(pixels.size() * 4);
			file.bfType = 0x4D42;
			file.bfOffBits = sizeof(file) + sizeof(info);
			file.bfSize = file.bfOffBits + size;
			info.biSize = sizeof(info);
			info.biWidth = width;
			info.biHeight = -height;
			info.biPlanes = 1;
			info.biBitCount = 32;
			std::ofstream out(path, std::ios::binary);
			out.write(reinterpret_cast<const char*>(&file), sizeof(file));
			out.write(reinterpret_cast<const char*>(&info), sizeof(info));
			out.write(reinterpret_cast<const char*>(pixels.data()), size);
		}
	};

	std::uint32_t Rgb(int r, int g, int b)
	{
		const auto c = [](int v) { return static_cast<std::uint32_t>(v < 0 ? 0 : (v > 255 ? 255 : v)); };
		return 0xFF000000u | c(r) << 16 | c(g) << 8 | c(b);
	}

	struct Stage
	{
		IDirect3DDevice9* device;
		PostFxPass pass;
		// Like the game with effects in the picture: the shade first, then dense smoke over a part of it
		bool isShadedFirst = false;
		RECT smoke{};

		Image Run(const Image& input, const PostFxPass::Settings& settings, const std::shared_ptr<const PostFxLut>& lut = nullptr, D3DMULTISAMPLE_TYPE samples = D3DMULTISAMPLE_NONE, const PostFxPass::View& view = {})
		{
			const UINT w = input.width, h = input.height;
			IDirect3DSurface9 *upload = nullptr, *target = nullptr, *plain = nullptr, *depth = nullptr;
			device->CreateOffscreenPlainSurface(w, h, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &upload, nullptr);
			device->CreateRenderTarget(w, h, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &plain, nullptr);
			device->CreateRenderTarget(w, h, D3DFMT_A8R8G8B8, samples, 0, FALSE, &target, nullptr);
			device->CreateDepthStencilSurface(w, h, D3DFMT_D24S8, samples, 0, TRUE, &depth, nullptr);

			D3DLOCKED_RECT locked{};
			upload->LockRect(&locked, nullptr, 0);
			for (UINT y = 0; y < h; ++y)
				std::copy_n(input.pixels.data() + static_cast<std::size_t>(y) * w, w, reinterpret_cast<std::uint32_t*>(static_cast<char*>(locked.pBits) + static_cast<std::size_t>(y) * locked.Pitch));
			upload->UnlockRect();
			device->UpdateSurface(upload, nullptr, plain, nullptr);
			device->StretchRect(plain, nullptr, target, nullptr, D3DTEXF_NONE);

			device->SetRenderTarget(0, target);
			device->SetDepthStencilSurface(depth);

			// States an engine could leave behind, all of them hostile to a full screen pass
			const D3DVIEWPORT9 viewport{ 3, 5, w / 2, h / 2, 0.0f, 1.0f };
			const float constant[4] = { 1.0f, 2.0f, 3.0f, 4.0f };
			device->SetViewport(&viewport);
			device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
			device->SetRenderState(D3DRS_CULLMODE, D3DCULL_CW);
			device->SetRenderState(D3DRS_COLORWRITEENABLE, 1);
			device->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_MIRROR);
			device->SetPixelShaderConstantF(2, constant, 1);

			device->BeginScene();
			auto left = settings;
			if (this->isShadedFirst && pass.Shade(device, settings, view)) left.occlusion = left.contact = 0.0f;
			if (this->smoke.right > 0) device->ColorFill(target, &this->smoke, Rgb(140, 140, 140));
			const bool isDrawn = pass.Draw(device, left, lut, 7, view);
			device->EndScene();
			Check(isDrawn, "the chain draws");

			IDirect3DSurface9 *afterTarget = nullptr, *afterDepth = nullptr;
			D3DVIEWPORT9 afterViewport{};
			DWORD blend = 0, cull = 0, write = 0, address = 0;
			float afterConstant[4] = {};
			device->GetRenderTarget(0, &afterTarget);
			device->GetDepthStencilSurface(&afterDepth);
			device->GetViewport(&afterViewport);
			device->GetRenderState(D3DRS_ALPHABLENDENABLE, &blend);
			device->GetRenderState(D3DRS_CULLMODE, &cull);
			device->GetRenderState(D3DRS_COLORWRITEENABLE, &write);
			device->GetSamplerState(0, D3DSAMP_ADDRESSU, &address);
			device->GetPixelShaderConstantF(2, afterConstant, 1);
			if (afterTarget != target || afterDepth != depth || std::memcmp(&viewport, &afterViewport, sizeof(viewport)) != 0
				|| blend != TRUE || cull != D3DCULL_CW || write != 1 || address != D3DTADDRESS_MIRROR || afterConstant[3] != 4.0f)
			{
				Check(false, "the device's state is as it was before");
			}
			afterTarget->Release();
			if (afterDepth) afterDepth->Release();

			Image output(input.width, input.height);
			device->StretchRect(target, nullptr, plain, nullptr, D3DTEXF_NONE);
			device->GetRenderTargetData(plain, upload);
			upload->LockRect(&locked, nullptr, D3DLOCK_READONLY);
			for (UINT y = 0; y < h; ++y)
				std::copy_n(reinterpret_cast<const std::uint32_t*>(static_cast<const char*>(locked.pBits) + static_cast<std::size_t>(y) * locked.Pitch), w, output.pixels.data() + static_cast<std::size_t>(y) * w);
			upload->UnlockRect();

			IDirect3DSurface9* back = nullptr;
			device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back);
			device->SetRenderTarget(0, back);
			device->SetDepthStencilSurface(nullptr);
			back->Release();
			upload->Release();
			target->Release();
			plain->Release();
			depth->Release();
			return output;
		}
	};

	// The camera of the depth tests: 960x540, looking level from 60 units above the ground
	constexpr int depthWidth = 960, depthHeight = 540;
	constexpr float tangentX = 0.9f, tangentY = 0.9f * 9.0f / 16.0f;

	// The distance along the view direction, as the engine writes it
	template <typename F>
	IDirect3DTexture9* DepthTexture(IDirect3DDevice9* device, F&& depthAt)
	{
		IDirect3DTexture9 *upload = nullptr, *texture = nullptr;
		device->CreateTexture(depthWidth, depthHeight, 1, 0, D3DFMT_R32F, D3DPOOL_SYSTEMMEM, &upload, nullptr);
		device->CreateTexture(depthWidth, depthHeight, 1, D3DUSAGE_RENDERTARGET, D3DFMT_R32F, D3DPOOL_DEFAULT, &texture, nullptr);
		D3DLOCKED_RECT locked{};
		upload->LockRect(0, &locked, nullptr, 0);
		for (int y = 0; y < depthHeight; ++y) for (int x = 0; x < depthWidth; ++x)
			reinterpret_cast<float*>(static_cast<char*>(locked.pBits) + static_cast<std::size_t>(y) * locked.Pitch)[x]
				= depthAt(((x + 0.5f) / depthWidth * 2 - 1) * tangentX, (1 - (y + 0.5f) / depthHeight * 2) * tangentY);
		upload->UnlockRect(0);
		IDirect3DSurface9 *from = nullptr, *to = nullptr;
		upload->GetSurfaceLevel(0, &from);
		texture->GetSurfaceLevel(0, &to);
		device->UpdateSurface(from, nullptr, to, nullptr);
		from->Release();
		to->Release();
		upload->Release();
		return texture;
	}

	// A dark room with a lamp, slanted beams and noise: stands in for a zombie map
	Image Room()
	{
		Image image(960, 540);
		for (int y = 0; y < image.height; ++y)
		{
			for (int x = 0; x < image.width; ++x)
			{
				const int noise = (x * 7919 + y * 104729) % 9 - 4;
				const int wall = 34 + (image.height - y) / 14 + ((x / 48 + y / 32) % 2 ? 7 : 0) + noise;
				std::uint32_t color = Rgb(wall + 6, wall + 2, wall - 4);
				if (y > 380) color = Rgb(48 + noise, 44 + noise, 38 + noise);
				if (std::abs((x - 150) - y * 0.31) < 14) color = Rgb(92, 70, 48);
				if (std::abs((x - 760) + y * 0.12) < 10) color = Rgb(20, 24, 28);
				if (std::abs(y - 300 - x * 0.07) < 5) color = Rgb(150, 128, 98);
				const double lamp = std::hypot(x - 520.0, y - 130.0);
				if (lamp < 26) color = Rgb(255, 244, 214);
				if (std::hypot(x - 330.0, y - 420.0) < 40) color = Rgb(126, 18, 14);
				image.At(x, y) = color;
			}
		}
		return image;
	}

	// Of the picture the last frame left for the floors
	Image Read(IDirect3DDevice9* device, IDirect3DTexture9* texture)
	{
		D3DSURFACE_DESC desc{};
		IDirect3DSurface9 *surface = nullptr, *copy = nullptr;
		D3DLOCKED_RECT locked{};
		texture->GetLevelDesc(0, &desc);
		texture->GetSurfaceLevel(0, &surface);
		device->CreateOffscreenPlainSurface(desc.Width, desc.Height, desc.Format, D3DPOOL_SYSTEMMEM, &copy, nullptr);
		device->GetRenderTargetData(surface, copy);
		copy->LockRect(&locked, nullptr, D3DLOCK_READONLY);
		Image image(static_cast<int>(desc.Width), static_cast<int>(desc.Height));
		for (int y = 0; y < image.height; ++y)
			std::copy_n(reinterpret_cast<const std::uint32_t*>(static_cast<const char*>(locked.pBits) + static_cast<std::size_t>(y) * locked.Pitch), image.width, &image.At(0, y));
		copy->UnlockRect();
		copy->Release();
		surface->Release();
		return image;
	}

	// The camera of the last picture stood this much further to the left, in game units
	void SetPrevious(PostFxPass::View& view, float step)
	{
		const float rows[3][4] = { { 1.0f / view.tangentX, 0, 0, step / view.tangentX }, { 0, 1.0f / view.tangentY, 0, 0 }, { 0, 0, 1, 0 } };
		std::memcpy(view.previous, rows, sizeof(rows));
		view.hasPrevious = true;
	}

	float Halton(int index, int base)
	{
		float value = 0, part = 1;
		for (; index; index /= base) value += (part /= static_cast<float>(base)) * static_cast<float>(index % base);
		return value;
	}

	// A fence of wires thinner than a pixel on a wall. Every frame hits each pixel at one point, as the game does.
	void TestCalm(Stage& stage, const PostFxPass::Settings& off, bool isLight, const char* folder)
	{
		constexpr float distance = 400.0f, unit = 2.0f * tangentX * distance / depthWidth;
		const auto wire = [](float x, float y) { const auto isNear = [](float v) { return std::abs(v - std::floor(v / 11.0f + 0.5f) * 11.0f) < 0.28f; }; return isNear(x + y * 0.31f) || isNear(x * 0.27f - y) ? 190.0f : 50.0f; };
		const auto shot = [&](float camera, float shiftX, float shiftY)
		{
			Image image(depthWidth, depthHeight);
			for (int y = 0; y < depthHeight; ++y) for (int x = 0; x < depthWidth; ++x)
			{
				const int value = static_cast<int>(wire((x + 0.5f + shiftX - depthWidth / 2) * unit + camera, (y + 0.5f + shiftY - depthHeight / 2) * unit));
				image.At(x, y) = Rgb(value, value, value);
			}
			return image;
		};
		const auto truth = [&](float camera, int x, int y)
		{
			float sum = 0;
			for (int j = 0; j < 8; ++j) for (int i = 0; i < 8; ++i) sum += wire((x + (i + 0.5f) / 8 - depthWidth / 2) * unit + camera, (y + (j + 0.5f) / 8 - depthHeight / 2) * unit);
			return sum / 64;
		};

		PostFxPass::View view;
		view.tangentX = tangentX;
		view.tangentY = tangentY;
		view.depth = DepthTexture(stage.device, [](float, float) { return distance; });
		auto settings = off;
		settings.isLight = isLight;
		settings.isCalm = true;

		for (const float step : { 0.0f, 2.3f })
		{
			stage.pass.Forget();
			SetPrevious(view, step);
			Image last(depthWidth, depthHeight), before(depthWidth, depthHeight);
			double error = 0, raw = 0, flicker = 0, rawFlicker = 0;
			float camera = 0;
			for (int frame = 1; frame <= 24; ++frame, camera += step)
			{
				const auto input = shot(camera, Halton(frame % 8 + 1, 2) - 0.5f, Halton(frame % 8 + 1, 3) - 0.5f);
				const auto plain = shot(camera, 0, 0);
				const auto output = stage.Run(input, settings, nullptr, D3DMULTISAMPLE_NONE, view);
				if (frame == 24) for (int y = 200; y < 300; ++y) for (int x = 300; x < 600; ++x)
				{
					const float ideal = truth(camera, x, y), idealBefore = truth(camera - step, x, y);
					error += std::abs(output.Channel(x, y, 8) - ideal);
					raw += std::abs(plain.Channel(x, y, 8) - ideal);
					flicker += std::abs(output.Channel(x, y, 8) - last.Channel(x, y, 8) - (ideal - idealBefore));
					rawFlicker += std::abs(plain.Channel(x, y, 8) - before.Channel(x, y, 8) - (ideal - idealBefore));
				}
				if (frame == 24 && folder) { input.Save(std::string(folder) + (step > 0 ? "\\calm-turn-raw.bmp" : "\\calm-raw.bmp")); output.Save(std::string(folder) + (step > 0 ? "\\calm-turn.bmp" : "\\calm.bmp")); }
				last = output;
				before = plain;
			}
			std::printf("        a fence, %s: error against the true picture %.1f -> %.1f, flicker %.1f -> %.1f\n", step > 0 ? "walking past" : "standing", raw / 30000, error / 30000, rawFlicker / 30000, flicker / 30000);
			Check(error < raw * (step > 0 ? 0.75 : 0.5), step > 0 ? "a fence stays whole while walking past" : "a fence gets whole while standing");
			Check(step > 0 ? flicker < rawFlicker * 0.6 : flicker / 30000 < 2.5, "and flickers less");
		}

		// Something crosses the picture while the camera stands still
		stage.pass.Forget();
		SetPrevious(view, 0.0f);
		Image output(depthWidth, depthHeight), input(depthWidth, depthHeight);
		for (int frame = 0; frame < 12; ++frame)
		{
			input = Image(depthWidth, depthHeight, Rgb(90, 90, 90));
			for (int y = 200; y < 300; ++y) for (int x = 200 + frame * 12; x < 260 + frame * 12; ++x) input.At(x, y) = Rgb(220, 60, 30);
			output = stage.Run(input, settings, nullptr, D3DMULTISAMPLE_NONE, view);
		}
		int trail = 0;
		for (int y = 210; y < 290; ++y) for (int x = 200; x < 200 + 11 * 12 - 2; ++x) trail = std::max({ trail, std::abs(output.Channel(x, y, 16) - 90), std::abs(output.Channel(x, y, 0) - 90) });
		std::printf("        behind something that moves: %d of 255 left, its own colour %d instead of 220\n", trail, output.Channel(200 + 11 * 12 + 30, 250, 16));
		Check(trail <= 3 && std::abs(output.Channel(200 + 11 * 12 + 30, 250, 16) - 220) <= 3, "what moves leaves no trail");

		// Thin things are kept longer, so sparks and wires that move are the hard case
		for (const int step : { 1, 3, 12 })
		{
			stage.pass.Forget();
			for (int frame = 0; frame < 30; ++frame)
			{
				input = Image(depthWidth, depthHeight, Rgb(90, 90, 90));
				for (int y = 200; y < 300; ++y) for (int x = 200 + frame * step; x < 203 + frame * step; ++x) input.At(x, y) = Rgb(220, 220, 220);
				output = stage.Run(input, settings, nullptr, D3DMULTISAMPLE_NONE, view);
			}
			trail = 0;
			for (int y = 210; y < 290; ++y) for (int x = 150; x < 200 + 26 * step; ++x) trail = std::max(trail, std::abs(output.Channel(x, y, 8) - 90));
			std::printf("        behind a thin bar that moves %d pixels a frame: %d of 255 left after three frames\n", step, trail);
			Check(trail <= 16, "a thin thing that moves leaves next to nothing");
		}
		stage.pass.Forget();
		view.depth->Release();
	}

	// A figure in front of a wall, half of it behind smoke that hides it. Its shade must not show on the smoke.
	void TestSmoke(Stage& stage, const PostFxPass::Settings& off, bool isLight, bool isCalm)
	{
		PostFxPass::View view;
		view.tangentX = tangentX;
		view.tangentY = tangentY;
		view.depth = DepthTexture(stage.device, [](float x, float y)
		{
			const float room = y < -0.15f ? 60.0f / -y : 400.0f;
			return std::abs(x) < 0.12f && y > -0.3f && y < 0.25f ? std::min(room, 190.0f + std::abs(x) * 90.0f) : std::min(room, 215.0f);
		});
		auto settings = off;
		settings.isLight = isLight;
		settings.isCalm = isCalm;
		settings.occlusion = settings.contact = 0.6f;
		SetPrevious(view, 0.0f);

		const Image plain(depthWidth, depthHeight, Rgb(140, 140, 140));
		const auto run = [&](bool isShadedFirst, const RECT& smoke)
		{
			stage.pass.Forget();
			stage.isShadedFirst = isShadedFirst;
			stage.smoke = smoke;
			auto output = stage.Run(plain, settings, nullptr, D3DMULTISAMPLE_NONE, view);
			stage.isShadedFirst = false;
			stage.smoke = {};
			return output;
		};

		Check(!PostFxPass().Shade(stage.device, settings, view), "nothing is shaded before the first picture is known");

		constexpr RECT smoke{ depthWidth / 2, 0, depthWidth, depthHeight };
		const auto after = run(false, {}), before = run(true, {}), ghost = run(false, smoke), hidden = run(true, smoke);
		int different = 0, darkest = 255, onSmoke = 0, onSmokeBefore = 0, open = 0;

		for (int y = 0; y < depthHeight; ++y) for (int x = 0; x < depthWidth; ++x)
		{
			different = std::max(different, std::abs(after.Channel(x, y, 8) - before.Channel(x, y, 8)));
			darkest = std::min(darkest, before.Channel(x, y, 8));
			if (x >= depthWidth / 2 + 2)
			{
				onSmoke = std::max(onSmoke, std::abs(hidden.Channel(x, y, 8) - 140));
				onSmokeBefore = std::max(onSmokeBefore, std::abs(ghost.Channel(x, y, 8) - 140));
			}
			else if (x < depthWidth / 2 - 2) open = std::max(open, std::abs(hidden.Channel(x, y, 8) - before.Channel(x, y, 8)));
		}

		std::printf("        a figure in smoke%s%s: shade down to %d of 140, on the smoke %d when drawn after it, %d before it; without smoke %d apart\n",
			isLight ? ", light" : "", isCalm ? ", calm" : "", darkest, onSmokeBefore, onSmoke, different);
		Check(darkest < 125 && onSmokeBefore > 15, "the figure has a shade that would show");
		Check(onSmoke <= 1, "smoke hides the shade of what stands behind it");
		Check(open <= 2, "beside the smoke the shade stays");
		Check(different <= 2, "without smoke both ways look the same");
		view.depth->Release();
	}

	// Two door leaves with a gap thinner than a pixel between them, and the wall behind it. Nothing moves, so nothing may flicker.
	void TestDoorGap(Stage& stage, const PostFxPass::Settings& off, bool isLight, const char* folder)
	{
		constexpr float distance = 150.0f, unit = 2.0f * tangentX * distance / depthWidth;
		auto settings = off;
		settings.isLight = isLight;
		settings.isCalm = true;
		settings.isAntialiased = true;
		settings.sharpen = 0.5f;
		settings.clarity = 0.6f;

		for (const bool isShaded : { false, true }) for (const int behind : { 20, 200 })
		{
			settings.occlusion = settings.contact = isShaded ? 0.6f : 0.0f;
			stage.pass.Forget();
			std::vector<int> low(depthWidth * depthHeight, 255), high(depthWidth * depthHeight, 0);

			for (int frame = 1; frame <= 40; ++frame)
			{
				const float shiftX = Halton(frame % 8 + 1, 2) - 0.5f, shiftY = Halton(frame % 8 + 1, 3) - 0.5f;
				// It leans a little and so passes every place within a pixel
				const auto isGap = [&](float x, float y) { return std::abs(x + shiftX * unit + (y - shiftY * unit) * 0.02f) < unit * 0.3f; };
				PostFxPass::View view;
				view.tangentX = tangentX;
				view.tangentY = tangentY;
				view.depth = DepthTexture(stage.device, [&](float x, float y) { return isGap(x * distance, y * distance) ? distance + 12.0f : distance; });
				SetPrevious(view, 0.0f);
				Image image(depthWidth, depthHeight);
				for (int y = 0; y < depthHeight; ++y) for (int x = 0; x < depthWidth; ++x)
				{
					const int value = isGap((x + 0.5f - depthWidth / 2) * unit, (depthHeight / 2 - y - 0.5f) * unit) ? behind : 110;
					image.At(x, y) = Rgb(value, value, value);
				}
				const auto output = stage.Run(image, settings, nullptr, D3DMULTISAMPLE_NONE, view);
				view.depth->Release();
				if (frame == 40 && folder && isShaded) output.Save(std::string(folder) + (behind < 110 ? "\\gap-dark.bmp" : "\\gap-bright.bmp"));
				if (frame > 24) for (int y = 100; y < depthHeight - 100; ++y) for (int x = depthWidth / 2 - 20; x < depthWidth / 2 + 20; ++x)
				{
					auto &least = low[y * depthWidth + x], &most = high[y * depthWidth + x];
					least = std::min(least, output.Channel(x, y, 8));
					most = std::max(most, output.Channel(x, y, 8));
				}
			}

			double sum = 0;
			int worst = 0, rows = 0;
			for (int y = 100; y < depthHeight - 100; ++y, ++rows)
			{
				int change = 0;
				for (int x = depthWidth / 2 - 20; x < depthWidth / 2 + 20; ++x) change = std::max(change, high[y * depthWidth + x] - low[y * depthWidth + x]);
				sum += change;
				worst = std::max(worst, change);
			}
			std::printf("        a gap of %d in a door of 110%s: changes by %.1f of 255, at worst %d\n", behind, isShaded ? ", with shadows" : "", sum / rows, worst);
			Check(sum / rows < 12.0, "the gap of a door does not flicker");
		}

		stage.pass.Forget();
	}

	void TestLutParser()
	{
		std::string text = "\xEF\xBB\xBFTITLE \"x\"\r\n# note\r\nLUT_3D_SIZE 2\r\nDOMAIN_MIN 0 0 0\r\nDOMAIN_MAX 1.0 1.0 1.0\r\n";
		for (int b = 0; b < 2; ++b) for (int g = 0; g < 2; ++g) for (int r = 0; r < 2; ++r)
			text += std::to_string(r) + " " + std::to_string(g) + "\t" + std::to_string(b) + ".0\r\n";
		const auto lut = PostFxLut::Parse(text);
		Check(lut && lut->size == 2 && lut->pixels.size() == 8 && lut->pixels[1] == 0xFFFF0000 && lut->pixels[4] == 0xFF0000FF, "a .cube file reads with red first");
		Check(!PostFxLut::Parse(text + "0 0 0\n"), "too many entries are refused");
		Check(!PostFxLut::Parse("LUT_3D_SIZE 2\n0 0 0\n"), "too few entries are refused");
		Check(!PostFxLut::Parse("LUT_3D_SIZE 4096\n") && !PostFxLut::Parse("LUT_3D_SIZE 1\n0 0 0\n"), "sizes out of range are refused");
		Check(!PostFxLut::Parse("LUT_3D_SIZE 2\nDOMAIN_MAX 4 4 4\n") && !PostFxLut::Parse("LUT_1D_SIZE 2\n") && !PostFxLut::Parse(""), "other ranges, 1D tables and empty files are refused");
	}
}

int main(int argc, char** argv)
{
	TestLutParser();

	IDirect3D9* d3d = Direct3DCreate9(D3D_SDK_VERSION);
	HWND window = CreateWindowA("STATIC", "", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, nullptr, nullptr);
	D3DPRESENT_PARAMETERS parameters{};
	parameters.Windowed = TRUE;
	parameters.SwapEffect = D3DSWAPEFFECT_DISCARD;
	parameters.BackBufferWidth = 1920;
	parameters.BackBufferHeight = 1080;
	parameters.hDeviceWindow = window;
	Stage stage{};

	if (!d3d || FAILED(d3d->CreateDevice(0, D3DDEVTYPE_HAL, window, D3DCREATE_HARDWARE_VERTEXPROCESSING, &parameters, &stage.device)))
	{
		std::printf("no Direct3D 9 device, the drawing tests can not run\n");
		return 2;
	}

	D3DADAPTER_IDENTIFIER9 adapter{};
	d3d->GetAdapterIdentifier(0, 0, &adapter);
	std::printf("device: %s\n", adapter.Description);

	PostFxPass::Settings off{};
	off.isAntialiased = false;

	for (const bool isLight : { false, true })
	{
		off.isLight = isLight;
		std::printf("  %s quality\n", isLight ? "light" : "full");
		// Every value of grey, and an alpha the pass must not touch
		Image ramp(256, 64);
		for (int y = 0; y < 64; ++y) for (int x = 0; x < 256; ++x) ramp.At(x, y) = (Rgb(x, x, x) & 0xFFFFFF) | 0x40000000;
		const auto out = stage.Run(ramp, off);
		int worst = 0;
		bool isAlphaKept = true;
		for (int y = 0; y < 64; ++y) for (int x = 0; x < 256; ++x)
		{
			worst = std::max(worst, std::abs(out.Channel(x, y, 8) - x));
			isAlphaKept = isAlphaKept && out.Channel(x, y, 24) == 0x40;
		}
		std::printf("        largest change with everything off: %d of 255\n", worst);
		Check(worst <= 1, "everything off leaves the picture as it was, pixel for pixel");
		Check(isAlphaKept, "the target's alpha stays");
	}

	for (const bool isLight : { false, true })
	{
		off.isLight = isLight;
		std::printf("  %s quality\n", isLight ? "light" : "full");
		// A nearly horizontal and a nearly vertical edge, compared with the coverage they should have
		for (const bool isSteep : { false, true })
		{
			Image edge(256, 256);
			const auto height = [](int along) { return 100.3 + along * 0.13; };
			double before = 0, after = 0;
			for (int y = 0; y < 256; ++y) for (int x = 0; x < 256; ++x)
			{
				const int along = isSteep ? y : x, across = isSteep ? x : y;
				edge.At(x, y) = across + 0.5 < height(along) ? Rgb(220, 220, 220) : Rgb(30, 30, 30);
			}
			auto settings = off;
			settings.isAntialiased = true;
			const auto out = stage.Run(edge, settings);
			int flat = 0;
			for (int y = 24; y < 232; ++y) for (int x = 24; x < 232; ++x)
			{
				const int along = isSteep ? y : x, across = isSteep ? x : y;
				const double covered = std::clamp(height(along) + 0.065 - across, 0.0, 1.0);
				const double ideal = 30 + 190 * covered;
				before += std::abs(edge.Channel(x, y, 8) - ideal);
				after += std::abs(out.Channel(x, y, 8) - ideal);
				if (std::abs(across - height(along)) > 3) flat = std::max(flat, std::abs(out.Channel(x, y, 8) - edge.Channel(x, y, 8)));
			}
			std::printf("        error against the true edge: %.0f before, %.0f after\n", before, after);
			Check(after < before * 0.5, isSteep ? "a steep edge gets smooth" : "a flat edge gets smooth");
			Check(flat <= 1, "nothing changes away from the edge");
		}
	}

	for (const bool isLight : { false, true })
	{
		off.isLight = isLight;
		std::printf("  %s quality\n", isLight ? "light" : "full");
		Image spot(512, 512);
		for (int y = 240; y < 272; ++y) for (int x = 240; x < 272; ++x) spot.At(x, y) = Rgb(255, 255, 255);
		auto settings = off;
		settings.bloom = 1.0f;
		const auto out = stage.Run(spot, settings);
		const int close = out.Channel(282, 256, 8), wide = out.Channel(330, 256, 8);
		std::printf("        glow 10 pixels off: %d, 58 pixels off: %d\n", close, wide);
		Check(close >= 25 && close > wide && wide >= 3, "a bright spot glows and the glow falls off");
		Check(std::abs(out.Channel(282, 256, 8) - out.Channel(229, 256, 8)) <= 3 && std::abs(out.Channel(256, 282, 8) - out.Channel(256, 229, 8)) <= 3, "the glow is centred");
		const auto dim = stage.Run(Image(512, 512, Rgb(60, 60, 60)), settings);
		Check(std::abs(dim.Channel(256, 256, 8) - 60) <= 1, "dark areas do not glow");
		settings.bloom = 0.45f;
		const auto sky = stage.Run(Image(512, 512, Rgb(205, 205, 205)), settings);
		std::printf("        a sky of 205 becomes %d\n", sky.Channel(256, 256, 8));
		Check(sky.Channel(256, 256, 8) < 245, "a bright sky does not burn out");
	}

	off.isLight = false;

	{
		PostFxLut swapped;
		swapped.size = 2;
		for (int b = 0; b < 2; ++b) for (int g = 0; g < 2; ++g) for (int r = 0; r < 2; ++r) swapped.pixels.push_back(Rgb(b * 255, g * 255, r * 255));
		auto settings = off;
		settings.lut = 1.0f;
		const auto out = stage.Run(Image(64, 64, Rgb(200, 100, 40)), settings, std::make_shared<const PostFxLut>(swapped));
		Check(std::abs(out.Channel(32, 32, 16) - 40) <= 2 && std::abs(out.Channel(32, 32, 8) - 100) <= 2 && std::abs(out.Channel(32, 32, 0) - 200) <= 2, "a LUT maps colours, red and blue swap");
		const auto without = stage.Run(Image(64, 64, Rgb(200, 100, 40)), settings);
		Check(std::abs(without.Channel(32, 32, 16) - 200) <= 1, "without a LUT nothing is mapped");
	}

	for (const bool isLight : { false, true })
	{
		// Bars that a haze has nearly hidden, on a dark and a bright side, with an even stripe between them
		Image hazy(960, 540);
		for (int y = 0; y < hazy.height; ++y) for (int x = 0; x < hazy.width; ++x)
		{
			const int middle = x < 480 ? 60 : 170, bar = x / 12 % 2 && y / 90 % 2 ? 8 : -8;
			hazy.At(x, y) = Rgb(middle + bar, middle + bar, middle + bar);
		}
		auto settings = off;
		settings.isLight = isLight;
		settings.isAntialiased = isLight;
		const auto before = stage.Run(hazy, settings);
		settings.clarity = 0.6f;
		const auto after = stage.Run(hazy, settings);
		const auto range = [](const Image& image, int from) { int low = 255, high = 0; for (int x = from; x < from + 48; ++x) { low = std::min(low, image.Channel(x, 135, 8)); high = std::max(high, image.Channel(x, 135, 8)); } return high - low; };
		const auto mean = [](const Image& image) { double sum = 0; for (const auto pixel : image.pixels) sum += pixel >> 8 & 0xFF; return sum / static_cast<double>(image.pixels.size()); };
		std::printf("        clarity in %s quality: dark bars %d -> %d, bright ones %d -> %d, mean %.1f -> %.1f\n", isLight ? "light" : "full",
			range(before, 200), range(after, 200), range(before, 700), range(after, 700), mean(before), mean(after));
		Check(range(after, 200) > range(before, 200) && range(after, 700) >= range(before, 700), "bars in the haze stand out more");
		Check(std::abs(mean(after) - mean(before)) < 2.0, "the picture stays as bright");
		const auto even = stage.Run(Image(512, 512, Rgb(90, 90, 90)), settings);
		Check(std::abs(even.Channel(256, 256, 8) - 90) <= 1 && std::abs(even.Channel(3, 3, 8) - 90) <= 1, "an even picture stays as it is");
	}

	for (const bool isLight : { false, true }) TestCalm(stage, off, isLight, argc > 1 && !isLight ? argv[1] : nullptr);
	for (const bool isLight : { false, true }) TestDoorGap(stage, off, isLight, argc > 1 && !isLight ? argv[1] : nullptr);
	for (const bool isLight : { false, true }) for (const bool isCalm : { false, true }) TestSmoke(stage, off, isLight, isCalm);

	// The defaults of the dvars in PostFx.cpp
	PostFxPass::Settings usual{};
	usual.bloom = 0.2f;
	usual.sharpen = 0.5f;
	usual.contrast = 0.15f;
	usual.clarity = 0.6f;
	usual.saturation = 0.1f;
	usual.splitTone = 0.5f;
	usual.grain = 0.03f;
	usual.vignette = 0.0f;

	{
		// The first version took a fifth of the light out of the shadows, on maps that are dark already
		auto settings = usual;
		settings.grain = 0.0f;
		settings.bloom = 0.0f;
		bool isKept = true;
		std::printf("        greys:");
		for (const int value : { 4, 8, 13, 26, 51, 90, 128, 180, 230 })
		{
			const auto out = stage.Run(Image(256, 256, Rgb(value, value, value)), settings);
			const auto luma = [&out](int x, int y) { return 0.2126 * out.Channel(x, y, 16) + 0.7152 * out.Channel(x, y, 8) + 0.0722 * out.Channel(x, y, 0); };
			std::printf(" %d->%.0f", value, luma(128, 128));
			isKept = isKept && luma(128, 128) >= value - 1.5 && luma(4, 4) >= value - 1.5;
		}
		std::printf("\n");
		Check(isKept, "no grey gets darker, in the middle or in the corners");
	}

	usual.occlusion = 0.6f;
	usual.contact = 0.6f;
	usual.shafts = 0.25f;

	for (const bool isLight : { false, true })
	{
		off.isLight = isLight;
		std::printf("  %s quality\n", isLight ? "light" : "full");
		usual.isLight = isLight;
		// A floor 60 units below the eye, a wall 400 units ahead that ends in the sky, a box on the floor
		// and the gun close to the camera
		constexpr float eye = 60.0f, wall = 400.0f, wallTop = 90.0f;
		const auto depthAt = [](float x, float y) -> float
		{
			// The engine marks the gun with a negative distance. The front of a long one is far away and has grooves.
			if (x > 0.35f && y < -0.25f) return x > 0.5f ? -12.0f : static_cast<int>(x * 60.0f) % 2 ? -30.0f : -36.0f;
			const float floorDepth = y < 0 ? eye / -y : 1e9f;
			const float box = 250.0f;
			if (std::abs(x * box) < 25 && y * box < -20 && floorDepth > box) return box;
			if (floorDepth < wall) return floorDepth;
			return y * wall < wallTop ? wall : 0.0f;
		};
		const auto pixel = [](float x, float y) { return POINT{ static_cast<LONG>((x / tangentX + 1) / 2 * depthWidth), static_cast<LONG>((1 - y / tangentY) / 2 * depthHeight) }; };
		auto* const depth = DepthTexture(stage.device, depthAt);
		const Image grey(depthWidth, depthHeight, Rgb(110, 110, 110));

		PostFxPass::View view;
		view.depth = depth;
		view.tangentX = tangentX;
		view.tangentY = tangentY;
		const auto at = [&](const Image& image, float x, float y) { const auto p = pixel(x, y); return image.Channel(p.x, p.y, 8); };

		auto settings = off;
		settings.occlusion = 1.0f;
		const auto shaded = stage.Run(grey, settings, nullptr, D3DMULTISAMPLE_NONE, view);
		const int corner = at(shaded, -0.5f, -0.153f), openWall = at(shaded, -0.5f, 0.08f), openFloor = at(shaded, -0.5f, -0.4f), byBox = at(shaded, 0.0f, -0.245f);
		std::printf("        occlusion of 110: corner %d, open wall %d, open floor %d, foot of the box %d, gun %d, sky %d\n", corner, openWall, openFloor, byBox, at(shaded, 0.6f, -0.4f), at(shaded, 0.0f, 0.4f));
		Check(corner <= 98 && corner >= 40, "the corner of wall and floor gets darker, not black");
		Check(openWall >= 107 && openFloor >= 107, "open surfaces do not shade themselves");
		Check(at(shaded, 0.6f, -0.4f) == 110 && at(shaded, 0.0f, 0.4f) == 110, "the gun and the sky are not shaded");
		int front = 255;
		for (int n = 0; n < 55; ++n) front = std::min(front, at(shaded, 0.37f + static_cast<float>(n) * 0.002f, -0.4f));
		std::printf("        front of a long gun: %d at the darkest\n", front);
		Check(front == 110, "nor is the front of a long gun");
		int noise = 0;
		{
			const auto p = pixel(-0.6f, 0.1f);
			for (int i = 0; i < 40; ++i) noise = std::max(noise, std::abs(shaded.Channel(p.x + i, p.y, 8) - shaded.Channel(p.x + i + 1, p.y, 8)));
		}
		Check(noise <= 2, "the shade has no noise left");

		settings = off;
		settings.contact = 1.0f;
		const auto touched = stage.Run(grey, settings, nullptr, D3DMULTISAMPLE_NONE, view);
		const int touch = at(touched, 0.0f, -0.241f), nearby = at(touched, 0.0f, -0.30f), touchedWall = at(touched, -0.5f, 0.08f), touchedFloor = at(touched, -0.5f, -0.4f);
		std::printf("        contact shadows of 110: under the box %d, before it %d, open wall %d, open floor %d\n", touch, nearby, touchedWall, touchedFloor);
		Check(touch <= 100 && touch >= 40, "a thin shadow lies where the box touches the floor");
		Check(nearby >= 107 && touchedWall >= 107 && touchedFloor >= 107, "contact shadows stay close to the contact");
		Check(at(touched, 0.6f, -0.4f) == 110 && at(touched, 0.0f, 0.4f) == 110, "no contact shadows on the gun and the sky");
		{
			// Every row, a card that rounds differently shades some of them and not others
			int darkest = 255;
			for (int y = pixel(0.0f, -0.25f).y; y < depthHeight; ++y) for (int x = 40; x < 300; x += 3) darkest = std::min({ darkest, shaded.Channel(x, y, 8), touched.Channel(x, y, 8) });
			std::printf("        darkest spot of the open floor: %d\n", darkest);
			Check(darkest >= 107, "the open floor has no stripes");
		}

		{
			Image painted(depthWidth, depthHeight, Rgb(110, 110, 110));
			for (int y = 0; y < depthHeight; ++y) for (int x = 0; x < depthWidth; ++x)
			{
				const float d = depthAt(((x + 0.5f) / depthWidth * 2 - 1) * tangentX, (1 - (y + 0.5f) / depthHeight * 2) * tangentY);
				painted.At(x, y) = d == 12.0f ? Rgb(200, 0, 200) : d == 250.0f ? Rgb(200, 20, 20) : d == wall ? Rgb(20, 160, 20) : d == 0.0f ? Rgb(20, 20, 200) : Rgb(110, 110, 110);
			}
			settings = off;
			settings.reflections = 1.0f;
			const auto kept = stage.Run(painted, settings, nullptr, D3DMULTISAMPLE_NONE, view);
			Check(stage.pass.Reflections() != nullptr && std::abs(at(kept, -0.5f, -0.4f) - 110) <= 1, "the picture itself stays as it is");
			const auto mirrored = Read(stage.device, stage.pass.Reflections());
			const auto seen = [&](float x, float y, int shift) { const auto p = pixel(x, y); return mirrored.Channel(p.x / 2, p.y / 2, shift); };
			std::printf("        floor before the box %d %d %d (%d), before the wall %d %d %d (%d), wall (%d), gun (%d)\n", seen(0, -0.27f, 16), seen(0, -0.27f, 8), seen(0, -0.27f, 0), seen(0, -0.27f, 24),
				seen(-0.5f, -0.22f, 16), seen(-0.5f, -0.22f, 8), seen(-0.5f, -0.22f, 0), seen(-0.5f, -0.22f, 24), seen(-0.5f, 0.08f, 24), seen(0.6f, -0.4f, 24));
			Check(seen(0, -0.27f, 24) > 180 && seen(0, -0.27f, 16) > 130 && seen(0, -0.27f, 8) < 50, "the floor before the box mirrors the box");
			Check(seen(-0.5f, -0.22f, 24) > 180 && seen(-0.5f, -0.22f, 8) > 100 && seen(-0.5f, -0.22f, 16) < 50, "the floor before the wall mirrors the wall");
			Check(seen(-0.5f, 0.08f, 24) == 0 && seen(0.6f, -0.4f, 24) == 0 && seen(0.0f, 0.4f, 24) == 0, "walls, the gun and the sky mirror nothing");
			if (argc > 1 && !isLight) mirrored.Save(std::string(argv[1]) + "\\mirror.bmp");
			settings.reflections = 0.0f;
			stage.Run(painted, settings, nullptr, D3DMULTISAMPLE_NONE, view);
			Check(stage.pass.Reflections() == nullptr, "nothing is handed on without them");
		}

		settings = off;
		settings.occlusion = 1.0f;
		auto without = view;
		without.depth = nullptr;
		Check(at(stage.Run(grey, settings, nullptr, D3DMULTISAMPLE_NONE, without), -0.5f, -0.153f) == 110, "without a depth texture the picture stays");

		settings = off;
		settings.fog = 0.5f;
		const Image dark(depthWidth, depthHeight, Rgb(40, 40, 40));
		const auto fogged = stage.Run(dark, settings, nullptr, D3DMULTISAMPLE_NONE, view);
		const int foot = at(fogged, -0.5f, -0.14f), high = at(fogged, -0.5f, 0.1f), close = at(fogged, -0.5f, -0.45f);
		std::printf("        fog over 40: foot of the wall %d, up the wall %d, before the feet %d\n", foot, high, close);
		Check(foot > high && foot > close && close <= 42, "the fog lies on the ground and starts away from the player");
		Check(foot < 90, "the fog does not glow");

		settings = off;
		settings.shafts = 1.0f;
		Image sky(depthWidth, depthHeight, Rgb(50, 50, 50));
		for (int y = 0; y < depthHeight; ++y) for (int x = 0; x < depthWidth; ++x)
			if (depthAt(((x + 0.5f) / depthWidth * 2 - 1) * tangentX, (1 - (y + 0.5f) / depthHeight * 2) * tangentY) == 0.0f) sky.At(x, y) = Rgb(200, 210, 230);
		const auto unlit = stage.Run(sky, settings, nullptr, D3DMULTISAMPLE_NONE, view);
		view.sunVisibility = 1.0f;
		view.sun[0] = 0.5f;
		view.sun[1] = 0.1f;
		const auto lit = stage.Run(sky, settings, nullptr, D3DMULTISAMPLE_NONE, view);
		const int below = at(lit, 0.0f, 0.18f), aside = at(lit, -0.85f, -0.4f);
		std::printf("        light shafts over 50: under the sun %d, far aside %d, sun behind the camera %d\n", below, aside, at(unlit, 0.0f, 0.18f));
		Check(at(unlit, 0.0f, 0.18f) == 50, "no shafts while the sun is behind the camera");
		Check(below >= 58 && below > aside && aside <= 56, "light reaches over the wall below the sun");

		if (argc > 1 && !isLight)
		{
			shaded.Save(std::string(argv[1]) + "\\occlusion.bmp");
			touched.Save(std::string(argv[1]) + "\\contact.bmp");
			fogged.Save(std::string(argv[1]) + "\\fog.bmp");
			lit.Save(std::string(argv[1]) + "\\shafts.bmp");
		}

		// The whole chain with everything on, on a multisampled target as in the game
		stage.Run(sky, usual, nullptr, D3DMULTISAMPLE_2_SAMPLES, view);
		depth->Release();
	}

	off.isLight = usual.isLight = false;

	const auto room = Room();
	const auto graded = stage.Run(room, usual);
	{
		double before = 0, after = 0;
		for (std::size_t i = 0; i < room.pixels.size(); ++i) { before += room.pixels[i] >> 8 & 0xFF; after += graded.pixels[i] >> 8 & 0xFF; }
		std::printf("        mean green of the dark room: %.1f before, %.1f after\n", before / room.pixels.size(), after / room.pixels.size());
		Check(after > before * 0.75 && after < before * 1.15, "the defaults keep a dark map playable");

		auto settings = usual;
		settings.isLight = true;
		const auto light = stage.Run(room, settings);
		double change = 0, brightness = 0;
		for (std::size_t i = 0; i < room.pixels.size(); ++i)
		{
			const int one = light.pixels[i] >> 8 & 0xFF, other = graded.pixels[i] >> 8 & 0xFF;
			change += std::abs(one - other);
			brightness += one;
		}
		std::printf("        light quality: mean green %.1f, a pixel differs by %.2f\n", brightness / room.pixels.size(), change / room.pixels.size());
		Check(std::abs(brightness - after) < after * 0.02 && change < after * 0.05, "the light quality looks like the full one");

		if (argc > 1)
		{
			light.Save(std::string(argv[1]) + "\\after-light.bmp");
		}
	}

	if (SUCCEEDED(d3d->CheckDeviceMultiSampleType(0, D3DDEVTYPE_HAL, D3DFMT_A8R8G8B8, TRUE, D3DMULTISAMPLE_4_SAMPLES, nullptr)))
	{
		const auto multisampled = stage.Run(room, usual, nullptr, D3DMULTISAMPLE_4_SAMPLES);
		int worst = 0;
		for (int y = 0; y < room.height; y += 3) for (int x = 0; x < room.width; x += 3) worst = std::max(worst, std::abs(multisampled.Channel(x, y, 8) - graded.Channel(x, y, 8)));
		Check(worst <= 2, "a multisampled target gives the same picture");
	}

	if (argc > 1)
	{
		room.Save(std::string(argv[1]) + "\\before.bmp");
		graded.Save(std::string(argv[1]) + "\\after.bmp");
	}

	{
		// The game skips binding a texture it bound before, so each of them has to be there afterwards,
		// for the driver too: draw with every slot and look at the colour that comes out
		auto* const device = stage.device;
		constexpr DWORD colors[] = { 0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0xFFFFFF00 };
		IDirect3DTexture9* textures[4] = {};
		IDirect3DTexture9* shadow = nullptr;
		IDirect3DSurface9 *target = nullptr, *copy = nullptr;
		device->CreateRenderTarget(320, 200, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &target, nullptr);
		device->CreateOffscreenPlainSurface(320, 200, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &copy, nullptr);
		device->CreateTexture(256, 256, 1, D3DUSAGE_DEPTHSTENCIL, D3DFMT_D24S8, D3DPOOL_DEFAULT, &shadow, nullptr);
		for (int i = 0; i < 4; ++i)
		{
			IDirect3DSurface9* surface = nullptr;
			device->CreateTexture(16, 16, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &textures[i], nullptr);
			textures[i]->GetSurfaceLevel(0, &surface);
			device->ColorFill(surface, nullptr, colors[i]);
			surface->Release();
		}
		const float corners[] = { -1, 1, 0, 0, 0, 1, 1, 0, 1, 0, -1, -1, 0, 0, 1, 1, -1, 0, 1, 1 };
		int wrong = 0, wrongSlot = -1;
		for (int round = 0; round < 6; ++round) for (DWORD slot = 0; slot < 8; ++slot)
		{
			// A shadow map one frame, another texture in the next, as the sun's and the normal maps are
			device->SetRenderTarget(0, target);
			for (DWORD i = 0; i < 8; ++i) device->SetTexture(i, round % 2 ? static_cast<IDirect3DBaseTexture9*>(shadow) : textures[(i + round) % 4]);
			usual.isLight = round % 3 == 0;
			device->BeginScene();
			stage.pass.Draw(device, usual, nullptr, round);
			for (DWORD i = 0; i < 8; ++i) device->SetTexture(i, textures[(i + round + 1) % 4]);
			stage.pass.Draw(device, usual, nullptr, round);
			// ps_2_0: dcl t0.xy, dcl_2d s<slot>, texld r0, t0, s<slot>, mov oC0, r0
			const DWORD code[] = { 0xFFFF0200, 0x0200001F, 0x80000000, 0xB0030000, 0x0200001F, 0x90000000, 0xA00F0800 | slot,
				0x03000042, 0x800F0000, 0xB0E40000, 0xA0E40800 | slot, 0x02000001, 0x800F0800, 0x80E40000, 0x0000FFFF };
			IDirect3DPixelShader9* shader = nullptr;
			device->CreatePixelShader(code, &shader);
			device->SetVertexShader(nullptr);
			device->SetPixelShader(shader);
			device->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1);
			device->SetRenderState(D3DRS_LIGHTING, FALSE);
			device->SetRenderState(D3DRS_ZENABLE, FALSE);
			device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
			device->SetRenderState(D3DRS_COLORWRITEENABLE, 15);
			device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
			device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, corners, 20);
			device->EndScene();
			device->SetPixelShader(nullptr);
			if (shader) shader->Release();
			D3DLOCKED_RECT locked{};
			device->GetRenderTargetData(target, copy);
			copy->LockRect(&locked, nullptr, D3DLOCK_READONLY);
			const DWORD seen = reinterpret_cast<const DWORD*>(static_cast<const char*>(locked.pBits) + 100 * locked.Pitch)[160];
			copy->UnlockRect();
			if (seen != colors[(slot + round + 1) % 4]) { ++wrong; wrongSlot = static_cast<int>(slot); }
		}
		std::printf("        wrong textures after the pass: %d of 48 (slot %d)\n", wrong, wrongSlot);
		Check(wrong == 0, "the game's textures are bound again, for the driver too");
		for (DWORD i = 0; i < 8; ++i) device->SetTexture(i, nullptr);
		IDirect3DSurface9* back = nullptr;
		device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back);
		device->SetRenderTarget(0, back);
		back->Release();
		target->Release();
		copy->Release();
		shadow->Release();
		for (auto* const texture : textures) texture->Release();
	}

	{
		// Everything has to be let go, or the game could not change its resolution
		stage.pass.Release();
		Check(SUCCEEDED(stage.device->Reset(&parameters)), "the device resets after Release");
		stage.Run(Image(320, 200, Rgb(90, 90, 90)), usual);
	}

	{
		const Image full(1920, 1080, Rgb(90, 90, 90));
		// The size of the depth does not matter for the time, only its texels do
		PostFxPass::View view;
		view.tangentX = tangentX;
		view.tangentY = tangentY;
		view.sunVisibility = 1.0f;
		view.depth = DepthTexture(stage.device, [](float, float y) { return y < 0 ? std::min(60.0f / -y, 900.0f) : 900.0f; });
		SetPrevious(view, 1.0f);
		usual.isCalm = true;
		usual.reflections = 1.0f;
		stage.Run(full, usual, nullptr, D3DMULTISAMPLE_NONE, view);
		IDirect3DQuery9 *disjoint = nullptr, *frequency = nullptr, *start = nullptr, *end = nullptr;
		IDirect3DSurface9* back = nullptr;
		stage.device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back);
		stage.device->SetRenderTarget(0, back);
		stage.device->CreateQuery(D3DQUERYTYPE_TIMESTAMPDISJOINT, &disjoint);
		stage.device->CreateQuery(D3DQUERYTYPE_TIMESTAMPFREQ, &frequency);
		stage.device->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &start);
		stage.device->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &end);
		struct Load { const char* name; PostFxPass::Settings settings; };
		std::vector<Load> loads{ { "everything", usual }, { "everything in light quality", usual } };
		loads.back().settings.isLight = true;
		loads.back().settings.reflections = 0.0f;
		loads.push_back({ "everything but calmer picture and floors", usual });
		loads.back().settings.isCalm = false;
		loads.back().settings.reflections = 0.0f;
		loads.push_back({ "calmer picture alone", off });
		loads.back().settings.isCalm = true;
		loads.push_back({ "reflecting floors alone", off });
		loads.back().settings.reflections = 1.0f;
		loads.push_back({ "without the depth effects", usual });
		loads.back().settings.occlusion = loads.back().settings.contact = loads.back().settings.shafts = loads.back().settings.fog = 0.0f;
		loads.push_back({ "occlusion alone", off });
		loads.back().settings.occlusion = 0.8f;
		loads.push_back({ "occlusion with contact shadows", off });
		loads.back().settings.occlusion = loads.back().settings.contact = 0.6f;
		loads.push_back({ "light shafts alone", off });
		loads.back().settings.shafts = 0.6f;
		loads.push_back({ "fog alone", off });
		loads.back().settings.fog = 0.35f;
		loads.push_back({ "the copy and the composite", off });
		for (const auto& load : loads)
		{
			const auto& measured = load.settings;
			if (!disjoint || !frequency || !start || !end) break;
			constexpr int count = 60;
			stage.pass.Draw(stage.device, measured, nullptr, 0, view);
			disjoint->Issue(D3DISSUE_BEGIN);
			start->Issue(D3DISSUE_END);
			for (int i = 0; i < count; ++i) stage.pass.Draw(stage.device, measured, nullptr, i, view);
			end->Issue(D3DISSUE_END);
			frequency->Issue(D3DISSUE_END);
			disjoint->Issue(D3DISSUE_END);
			UINT64 a = 0, b = 0, f = 0;
			BOOL isDisjoint = TRUE;
			while (disjoint->GetData(&isDisjoint, sizeof(isDisjoint), D3DGETDATA_FLUSH) == S_FALSE) Sleep(1);
			start->GetData(&a, sizeof(a), D3DGETDATA_FLUSH);
			end->GetData(&b, sizeof(b), D3DGETDATA_FLUSH);
			frequency->GetData(&f, sizeof(f), D3DGETDATA_FLUSH);
			// Not every driver answers the timestamps, so take the time until the GPU is done as well
			IDirect3DQuery9* done = nullptr;
			double whole = 0.0;
			if (SUCCEEDED(stage.device->CreateQuery(D3DQUERYTYPE_EVENT, &done)))
			{
				const auto wait = [&] { done->Issue(D3DISSUE_END); while (done->GetData(nullptr, 0, D3DGETDATA_FLUSH) == S_FALSE) YieldProcessor(); };
				LARGE_INTEGER from{}, to{}, second{};
				wait();
				QueryPerformanceCounter(&from);
				for (int i = 0; i < count; ++i) stage.pass.Draw(stage.device, measured, nullptr, i, view);
				wait();
				QueryPerformanceCounter(&to);
				QueryPerformanceFrequency(&second);
				whole = 1000.0 * static_cast<double>(to.QuadPart - from.QuadPart) / static_cast<double>(second.QuadPart) / count;
				done->Release();
			}
			const double timed = !isDisjoint && f && b > a ? 1000.0 * static_cast<double>(b - a) / static_cast<double>(f) / count : 0.0;
			std::printf("        1920x1080, %s: %.2f ms on the GPU, %.2f ms until it was done\n", load.name, timed < 1000.0 ? timed : 0.0, whole);
		}
	}

	std::printf(failures ? "%d PostFx checks failed\n" : "PostFx tests passed\n", failures);
	return failures ? 1 : 0;
}
