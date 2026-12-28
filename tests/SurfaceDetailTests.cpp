// Rewrites the shaders of walls, floors and effects in a folder and draws with some of them, before and after

#include <windows.h>
#include <d3d9.h>
#undef min
#undef max

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>

#include "../src/Components/Modules/FloorReflection.hpp"
#include "../src/Components/Modules/SoftEffects.hpp"
#include "../src/Components/Modules/SurfaceDetail.hpp"

using namespace Components;

namespace
{
	int failures = 0;

	void Check(bool isOk, const char* what)
	{
		std::printf("%s  %s\n", isOk ? "ok    " : "FAILED", what);
		failures += !isOk;
	}

	ModelMaterial::Tokens Load(const std::filesystem::path& path)
	{
		std::ifstream file(path, std::ios::binary);
		const std::vector<char> bytes((std::istreambuf_iterator<char>(file)), {});
		ModelMaterial::Tokens tokens(bytes.size() / 4);
		std::memcpy(tokens.data(), bytes.data(), tokens.size() * 4);
		return tokens;
	}

	struct Spread
	{
		double middle = 0.0, deviation = 0.0;
	};

	template <typename T>
	Spread Measure(const std::vector<T>& values)
	{
		Spread spread;
		for (const auto value : values) spread.middle += value;
		spread.middle /= static_cast<double>(values.size());
		for (const auto value : values) spread.deviation += (value - spread.middle) * (value - spread.middle);
		spread.deviation = std::sqrt(spread.deviation / static_cast<double>(values.size()));
		return spread;
	}

	IDirect3DTexture9* Fill(IDirect3DDevice9* device, std::uint32_t color)
	{
		IDirect3DTexture9* texture = nullptr;
		D3DLOCKED_RECT locked{};
		device->CreateTexture(1, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &texture, nullptr);
		texture->LockRect(0, &locked, nullptr, 0);
		*static_cast<std::uint32_t*>(locked.pBits) = color;
		texture->UnlockRect(0);
		return texture;
	}

	// An evenly grey wall in even light, with its image spread over this many pixels. Uses 03ce3be9, the
	// plainest of the shaders. Returns the red of every pixel.
	std::vector<int> Draw(IDirect3DDevice9* device, const ModelMaterial::Tokens& code, float pixelsPerImage)
	{
		constexpr UINT size = 256;
		struct Vertex { float position[4], color[4], uv[4], fog[4]; };
		const D3DVERTEXELEMENT9 elements[] = {
			{ 0, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITION, 0 }, { 0, 16, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_COLOR, 0 },
			{ 0, 32, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_TEXCOORD, 0 }, { 0, 48, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_TEXCOORD, 1 }, D3DDECL_END() };
		ModelMaterial::Tokens pass{ 0xFFFE0300 };
		const std::uint32_t usages[] = { 0, 10, 5, 5 | 1 << 16 };
		for (std::uint32_t i = 0; i < 4; ++i) pass.insert(pass.end(), { 0x0200001F, 0x80000000 | usages[i], 0x900F0000 | i });
		for (std::uint32_t i = 0; i < 4; ++i) pass.insert(pass.end(), { 0x0200001F, 0x80000000 | usages[i], 0xE00F0000 | i });
		for (std::uint32_t i = 0; i < 4; ++i) pass.insert(pass.end(), { 0x02000001, 0xE00F0000 | i, 0x90E40000 | i });
		pass.push_back(0xFFFF);

		IDirect3DVertexDeclaration9* declaration = nullptr;
		IDirect3DVertexShader9* vertexShader = nullptr;
		IDirect3DPixelShader9* pixelShader = nullptr;
		IDirect3DSurface9 *target = nullptr, *copy = nullptr, *before = nullptr;
		IDirect3DTexture9* grain = nullptr;
		device->CreateVertexDeclaration(elements, &declaration);
		device->CreateVertexShader(reinterpret_cast<const DWORD*>(pass.data()), &vertexShader);
		device->CreatePixelShader(reinterpret_cast<const DWORD*>(code.data()), &pixelShader);
		device->CreateRenderTarget(size, size, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &target, nullptr);
		device->CreateOffscreenPlainSurface(size, size, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &copy, nullptr);
		device->CreateTexture(SurfaceDetail::size, SurfaceDetail::size, SurfaceDetail::levelCount, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &grain, nullptr);

		static const auto levels = SurfaceDetail::Paint();
		for (UINT level = 0; level < SurfaceDetail::levelCount; ++level)
		{
			const UINT side = SurfaceDetail::size >> level;
			D3DLOCKED_RECT locked{};
			grain->LockRect(level, &locked, nullptr, 0);
			for (UINT y = 0; y < side; ++y)
				for (UINT x = 0; x < side; ++x)
					reinterpret_cast<std::uint32_t*>(static_cast<char*>(locked.pBits) + static_cast<std::ptrdiff_t>(y) * locked.Pitch)[x] = levels[level][std::size_t{ y } * side + x] * 0x01010101u;
			grain->UnlockRect(level);
		}

		IDirect3DTexture9* const colour = Fill(device, 0xFFB4B4B4);
		IDirect3DTexture9* const light = Fill(device, 0x80808080);
		const float fog[] = { 0, 0, 0, 0 };
		device->GetRenderTarget(0, &before);
		device->SetRenderTarget(0, target);
		device->SetVertexDeclaration(declaration);
		device->SetVertexShader(vertexShader);
		device->SetPixelShader(pixelShader);
		device->SetPixelShaderConstantF(0, fog, 1);
		device->SetTexture(0, colour);
		device->SetTexture(3, light);
		device->SetTexture(SurfaceDetail::unit, grain);
		for (const auto filter : { D3DSAMP_MINFILTER, D3DSAMP_MAGFILTER, D3DSAMP_MIPFILTER }) device->SetSamplerState(SurfaceDetail::unit, filter, D3DTEXF_LINEAR);
		device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
		device->SetRenderState(D3DRS_ZENABLE, FALSE);
		device->Clear(0, nullptr, D3DCLEAR_TARGET, 0xFF00FF00, 1.0f, 0);

		const float images = static_cast<float>(size) / pixelsPerImage;
		std::vector<Vertex> corners;
		for (const auto& [x, y] : { std::pair{ 0.0f, 0.0f }, { 1.0f, 0.0f }, { 0.0f, 1.0f }, { 1.0f, 1.0f } })
			corners.push_back({ { x * 2 - 1, 1 - y * 2, 0.5f, 1 }, { 1, 1, 1, 1 }, { x * images, y * images, 0.5f, 0.5f }, { 0, 0, 1, 1 } });
		device->BeginScene();
		device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, corners.data(), sizeof(Vertex));
		device->EndScene();

		std::vector<int> pixels;
		D3DLOCKED_RECT locked{};
		if (SUCCEEDED(device->GetRenderTargetData(target, copy)) && SUCCEEDED(copy->LockRect(&locked, nullptr, D3DLOCK_READONLY)))
		{
			for (UINT y = 0; y < size; ++y)
				for (UINT x = 0; x < size; ++x)
					pixels.push_back(static_cast<int>(reinterpret_cast<const std::uint32_t*>(static_cast<const char*>(locked.pBits) + static_cast<std::ptrdiff_t>(y) * locked.Pitch)[x] >> 16 & 0xFF));
			copy->UnlockRect();
		}

		device->SetRenderTarget(0, before);
		device->SetTexture(SurfaceDetail::unit, nullptr);
		for (IUnknown* object : std::initializer_list<IUnknown*>{ declaration, vertexShader, pixelShader, target, copy, before, grain, colour, light })
			if (object) object->Release();
		return pixels;
	}

	void Compare(IDirect3DDevice9* device, const std::filesystem::path& folder)
	{
		std::filesystem::path path;
		for (const auto& entry : std::filesystem::directory_iterator(folder))
			if (entry.path().filename().string().starts_with("03ce3be9")) path = entry.path();
		if (path.empty()) return Check(false, "the shader to draw with is there");

		const auto before = Load(path);
		const auto after = SurfaceDetail::Improve(before.data(), before.size());
		if (!after) return Check(false, "the shader to draw with is improved");

		const auto was = Measure(Draw(device, before, 4096.0f));
		const auto close = Measure(Draw(device, *after, 4096.0f)), middle = Measure(Draw(device, *after, 512.0f)), away = Measure(Draw(device, *after, 64.0f));
		std::printf("        brightness %.1f -> close %.1f, middle %.1f, away %.1f; grain %.2f -> close %.2f, middle %.2f, away %.2f\n",
			was.middle, close.middle, middle.middle, away.middle, was.deviation, close.deviation, middle.deviation, away.deviation);
		Check(was.middle > 20.0 && was.deviation < 0.5, "an even wall was even");
		Check(close.deviation > 4.0 && close.deviation < was.middle * 0.35, "up close it has a grain");
		Check(middle.deviation < close.deviation * 0.7 && away.deviation < 1.0, "that is gone from further away");
		Check(std::abs(close.middle - was.middle) < was.middle * 0.05 && std::abs(away.middle - was.middle) < 1.5, "and the wall is as bright as before");
	}

	void CheckGrain()
	{
		const auto levels = SurfaceDetail::Paint();
		bool isEven = true, isFading = true, isWhole = true;
		double last = 1000.0;

		for (std::uint32_t level = 0; level < SurfaceDetail::levelCount; ++level)
		{
			const std::size_t side = SurfaceDetail::size >> level;
			isWhole &= levels[level].size() == side * side;
			const auto spread = Measure(levels[level]);
			isEven &= std::abs(spread.middle - 127.5) < 1.5;
			isFading &= spread.deviation <= last;
			last = spread.deviation;
		}

		Check(isWhole, "every level of the grain has its size");
		Check(isEven, "none makes a wall brighter or darker");
		Check(isFading && last < 0.5, "and it runs out to even grey");

		// The step over the edge is no larger than those within
		const auto& first = levels[0];
		double inside = 0.0, edge = 0.0;
		for (std::size_t y = 0; y < SurfaceDetail::size; ++y)
		{
			const auto* const row = first.data() + y * SurfaceDetail::size;
			inside += std::abs(row[100] - row[101]);
			edge += std::abs(row[SurfaceDetail::size - 1] - row[0]);
		}
		Check(edge < inside * 1.3, "without a seam where it repeats");
	}
}

int main(int argc, char** argv)
{
	const std::uint32_t empty[] = { 0xFFFF0300, 0xFFFF }, endless[] = { 0xFFFF0300, 0x02000001 }, old[] = { 0xFFFF0200, 0xFFFF };
	Check(!SurfaceDetail::Improve(empty, 2) && !SurfaceDetail::Improve(endless, 2) && !SurfaceDetail::Improve(old, 2), "leaves other shaders alone");
	CheckGrain();

	if (argc > 1)
	{
		auto* const direct3D = Direct3DCreate9(D3D_SDK_VERSION);
		D3DPRESENT_PARAMETERS parameters{};
		parameters.Windowed = TRUE;
		parameters.SwapEffect = D3DSWAPEFFECT_DISCARD;
		parameters.hDeviceWindow = GetDesktopWindow();
		parameters.BackBufferWidth = parameters.BackBufferHeight = 16;
		IDirect3DDevice9* device = nullptr;

		if (!direct3D || FAILED(direct3D->CreateDevice(0, D3DDEVTYPE_HAL, parameters.hDeviceWindow, D3DCREATE_HARDWARE_VERTEXPROCESSING, &parameters, &device)))
		{
			Check(false, "a device to try the shaders on");
			return 1;
		}

		unsigned int seen = 0, improved = 0, refused = 0, cut = 0, both = 0, models = 0, modelsWithGrain = 0, floors = 0, effects = 0, feathers = 0, taken = 0;

		for (const auto& entry : std::filesystem::directory_iterator(argv[1]))
		{
			if (entry.path().extension() != ".pso") continue;
			const auto tokens = Load(entry.path());
			++seen;

			// What this client binds for its own must not be what a shader of the game or of a map reads
			ModelMaterial::Detail::Shader original{ tokens.data(), {} };
			if (tokens.front() == ModelMaterial::Detail::version30 && original.Read(tokens.size()))
			{
				bool isTaken = false;
				for (std::uint32_t n = 0; n < 4; ++n) isTaken |= original.constants[FloorReflection::firstConstant + n];
				for (const auto& i : original.instructions)
					for (const auto unit : { SurfaceDetail::unit, FloorReflection::unit })
						isTaken |= i.opcode == ModelMaterial::Detail::Dcl && ModelMaterial::Detail::Is(original.Operand(i, 1), ModelMaterial::Detail::Sampler, unit);
				taken += isTaken;
			}

			// A shader cut short must not be read past its end
			for (std::size_t part = 2; part < tokens.size(); part += 97)
			{
				const ModelMaterial::Tokens some(tokens.begin(), tokens.begin() + static_cast<std::ptrdiff_t>(part));
				cut += SurfaceDetail::Improve(some.data(), some.size()).has_value() + SoftEffects::Improve(some.data(), some.size()).has_value() + FloorReflection::Improve(some.data(), some.size()).has_value();
			}

			const auto model = ModelMaterial::Improve(tokens.data(), tokens.size());

			if (model)
			{
				++models;
				const auto grained = SurfaceDetail::Improve(model->tokens.data(), model->tokens.size(), true);
				IDirect3DPixelShader9* shader = nullptr;
				modelsWithGrain += grained.has_value();
				if (grained && FAILED(device->CreatePixelShader(reinterpret_cast<const DWORD*>(grained->data()), &shader))) ++refused;
				if (shader) shader->Release();
			}

			const auto create = [&](const std::optional<ModelMaterial::Tokens>& code)
			{
				IDirect3DPixelShader9* shader = nullptr;
				if (code && FAILED(device->CreatePixelShader(reinterpret_cast<const DWORD*>(code->data()), &shader))) ++refused;
				if (shader) shader->Release();
				return code.has_value();
			};
			const std::string_view text(reinterpret_cast<const char*>(tokens.data()), tokens.size() * 4);
			feathers += text.find("featherParms") != std::string_view::npos;
			effects += create(SoftEffects::Improve(tokens.data(), tokens.size()));

			const auto result = SurfaceDetail::Improve(tokens.data(), tokens.size());
			if (!result) continue;
			floors += create(FloorReflection::Improve(result->data(), result->size()));
			++improved;
			both += model.has_value();

			IDirect3DPixelShader9* shader = nullptr;
			if (FAILED(device->CreatePixelShader(reinterpret_cast<const DWORD*>(result->data()), &shader))) ++refused;
			if (shader) shader->Release();
		}

		std::printf("        %u shaders, %u of walls improved, %u of %u models get a grain, %u refused\n", seen, improved, modelsWithGrain, models, refused);
		std::printf("        %u of the walls can reflect, %u of %u effects get softer\n", floors, effects, feathers);
		std::printf("        %u of the original shaders read what this client binds\n", taken);
		Check(taken == 0, "nobody else reads the textures and constants of this client");
		Check(floors > 500, "floors with a reflection can take a real one");
		Check(effects * 10 > feathers * 7, "effects that fade by distance get softer");
		Check(modelsWithGrain * 10 > models * 9, "models get the grain as well");
		Check(improved > 0 && refused == 0, "Direct3D takes every improved shader");
		Check(cut == 0, "a shader without its end stays as it is");
		Check(both == 0, "no shader is both a wall's and a model's");
		Compare(device, argv[1]);
		device->Release();
		direct3D->Release();
	}

	std::puts(failures ? "surface tests failed" : "surface tests passed");
	return failures != 0;
}
