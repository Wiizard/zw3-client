// Rewrites the shaders in a folder and draws with some of them, before and after

#include <windows.h>
#include <d3d9.h>
#undef min
#undef max

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "../src/Components/Modules/ModelMaterial.hpp"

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

	struct Vertex
	{
		float position[4];
		float uv[2], normal[4], bitangent[3], tangent[3], view[3], light[3];
	};

	// A round surface seen from the front, lit from the front, with the plain sunless shader 00a782e8.
	// The light around is weaker by a factor on the left. Returns the red channel along its middle.
	std::vector<int> Draw(IDirect3DDevice9* device, const ModelMaterial::Tokens& code, int gloss, float ambient, float lightStrength, int probe, float left = 1.0f)
	{
		constexpr int size = 256;
		const D3DVERTEXELEMENT9 elements[] = {
			{ 0, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITION, 0 }, { 0, 16, D3DDECLTYPE_FLOAT2, 0, D3DDECLUSAGE_TEXCOORD, 0 },
			{ 0, 24, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_TEXCOORD, 1 }, { 0, 40, D3DDECLTYPE_FLOAT3, 0, D3DDECLUSAGE_TEXCOORD, 2 },
			{ 0, 52, D3DDECLTYPE_FLOAT3, 0, D3DDECLUSAGE_TEXCOORD, 3 }, { 0, 64, D3DDECLTYPE_FLOAT3, 0, D3DDECLUSAGE_TEXCOORD, 5 },
			{ 0, 76, D3DDECLTYPE_FLOAT3, 0, D3DDECLUSAGE_TEXCOORD, 6 }, D3DDECL_END() };
		// vs_3_0 that hands everything on: dcl position, texcoord0-3, 5, 6 in and out
		ModelMaterial::Tokens pass{ 0xFFFE0300 };
		const std::uint32_t usages[] = { 0, 5, 5 | 1 << 16, 5 | 2 << 16, 5 | 3 << 16, 5 | 5 << 16, 5 | 6 << 16 };
		for (std::uint32_t i = 0; i < 7; ++i) pass.insert(pass.end(), { 0x0200001F, 0x80000000 | usages[i], 0x900F0000 | i });
		for (std::uint32_t i = 0; i < 7; ++i) pass.insert(pass.end(), { 0x0200001F, 0x80000000 | usages[i], 0xE00F0000 | i });
		for (std::uint32_t i = 0; i < 7; ++i) pass.insert(pass.end(), { 0x02000001, 0xE00F0000 | i, 0x90E40000 | i });
		pass.push_back(0xFFFF);

		IDirect3DVertexDeclaration9* declaration = nullptr;
		IDirect3DVertexShader9* vertexShader = nullptr;
		IDirect3DPixelShader9* pixelShader = nullptr;
		IDirect3DSurface9 *target = nullptr, *copy = nullptr, *before = nullptr;
		IDirect3DTexture9* flat[3] = {};
		IDirect3DCubeTexture9* cube = nullptr;
		IDirect3DVolumeTexture9* volume = nullptr;
		device->CreateVertexDeclaration(elements, &declaration);
		device->CreateVertexShader(reinterpret_cast<const DWORD*>(pass.data()), &vertexShader);
		device->CreatePixelShader(reinterpret_cast<const DWORD*>(code.data()), &pixelShader);
		device->CreateRenderTarget(size, size, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &target, nullptr);
		device->CreateOffscreenPlainSurface(size, size, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &copy, nullptr);

		// Colour black, normal straight (x in w, y in y), specular grey with the gloss in alpha
		const auto grey = [](int v) { return static_cast<std::uint32_t>(v) * 0x010101u; };
		const std::uint32_t colors[] = { 0xFF000000, 0x82008200, static_cast<std::uint32_t>(gloss) << 24 | grey(160) };
		for (int i = 0; i < 3; ++i)
		{
			D3DLOCKED_RECT locked{};
			device->CreateTexture(1, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &flat[i], nullptr);
			flat[i]->LockRect(0, &locked, nullptr, 0);
			*static_cast<std::uint32_t*>(locked.pBits) = colors[i];
			flat[i]->UnlockRect(0);
		}

		device->CreateCubeTexture(1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &cube, nullptr);
		for (int face = 0; face < 6; ++face)
		{
			D3DLOCKED_RECT locked{};
			cube->LockRect(static_cast<D3DCUBEMAP_FACES>(face), 0, &locked, nullptr, 0);
			*static_cast<std::uint32_t*>(locked.pBits) = 0xFF000000 | grey(probe);
			cube->UnlockRect(static_cast<D3DCUBEMAP_FACES>(face), 0);
		}

		D3DLOCKED_BOX box{};
		device->CreateVolumeTexture(2, 1, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &volume, nullptr);
		volume->LockBox(0, &box, nullptr, 0);
		static_cast<std::uint32_t*>(box.pBits)[0] = 0xFF000000 | grey(static_cast<int>(ambient * left * 255.0f));
		static_cast<std::uint32_t*>(box.pBits)[1] = 0xFF000000 | grey(static_cast<int>(ambient * 255.0f));
		volume->UnlockBox(0);

		const float constants[][5] = { { 0, 0, 0, 0, 0 }, { 3, 0.1f, 0.1f, 0.1f, 0 }, { 5, 1, 1, 1, 1 }, { 17, 0, 0, -1, 0 }, { 18, 0, 0, 0, 0 }, { 19, lightStrength, lightStrength, lightStrength, 0 } };
		device->GetRenderTarget(0, &before);
		device->SetRenderTarget(0, target);
		device->SetVertexDeclaration(declaration);
		device->SetVertexShader(vertexShader);
		device->SetPixelShader(pixelShader);
		for (const auto& c : constants) device->SetPixelShaderConstantF(static_cast<UINT>(c[0]), c + 1, 1);
		device->SetTexture(0, flat[0]);
		device->SetTexture(1, cube);
		device->SetTexture(4, volume);
		device->SetTexture(5, flat[1]);
		device->SetTexture(6, flat[2]);
		device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
		device->SetRenderState(D3DRS_ZENABLE, FALSE);
		device->Clear(0, nullptr, D3DCLEAR_TARGET, 0xFF00FF00, 1.0f, 0);

		// Strips of a cylinder: the normal turns by sixty degrees to either side
		std::vector<Vertex> strip;
		for (int i = 0; i <= 64; ++i)
		{
			const float x = static_cast<float>(i) / 32.0f - 1.0f, angle = x * 1.05f;
			for (const float y : { 1.0f, -1.0f })
				strip.push_back({ { x, y, 0.5f, 1 }, { 0.5f, 0.5f }, { std::sin(angle), 0, -std::cos(angle), 1 }, { 0, 1, 0 }, { std::cos(angle), 0, std::sin(angle) }, { 0, 0, 1 }, { 0.5f, 0.5f, 0.5f } });
		}
		device->BeginScene();
		device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 128, strip.data(), sizeof(Vertex));
		device->EndScene();

		std::vector<int> row;
		D3DLOCKED_RECT locked{};
		if (SUCCEEDED(device->GetRenderTargetData(target, copy)) && SUCCEEDED(copy->LockRect(&locked, nullptr, D3DLOCK_READONLY)))
		{
			const auto* const pixels = reinterpret_cast<const std::uint32_t*>(static_cast<const char*>(locked.pBits) + static_cast<std::ptrdiff_t>(size / 2) * locked.Pitch);
			for (int x = 0; x < size; ++x) row.push_back(static_cast<int>(pixels[x] >> 16 & 0xFF));
			copy->UnlockRect();
		}

		device->SetRenderTarget(0, before);
		for (IUnknown* object : std::initializer_list<IUnknown*>{ declaration, vertexShader, pixelShader, target, copy, before, flat[0], flat[1], flat[2], cube, volume })
			if (object) object->Release();
		return row;
	}

	void Compare(IDirect3DDevice9* device, const std::filesystem::path& folder)
	{
		std::filesystem::path path;
		for (const auto& entry : std::filesystem::directory_iterator(folder))
			if (entry.path().filename().string().starts_with("00a782e8")) path = entry.path();
		if (path.empty()) return;

		const auto before = Load(path);
		const auto after = ModelMaterial::Improve(before.data(), before.size());
		if (!after) return Check(false, "the shader to draw with is improved");

		const auto width = [](const std::vector<int>& row)
		{
			const int peak = *std::ranges::max_element(row);
			return std::ranges::count_if(row, [peak](int v) { return v * 2 > peak; });
		};

		struct { std::vector<int> was, is; } matt, shiny;
		matt = { Draw(device, before, 40, 0, 1, 0), Draw(device, after->tokens, 40, 0, 1, 0) };
		shiny = { Draw(device, before, 170, 0, 0.5f, 0), Draw(device, after->tokens, 170, 0, 0.5f, 0) };
		const auto peak = [](const std::vector<int>& row) { return *std::ranges::max_element(row); };
		std::printf("        matt: peak %d -> %d, width %d -> %d; shiny: peak %d -> %d, width %d -> %d\n", peak(matt.was), peak(matt.is), static_cast<int>(width(matt.was)), static_cast<int>(width(matt.is)),
			peak(shiny.was), peak(shiny.is), static_cast<int>(width(shiny.was)), static_cast<int>(width(shiny.is)));
		Check(peak(matt.is) < peak(matt.was) && peak(matt.is) > peak(matt.was) / 4, "a matt surface shines less");
		Check(peak(shiny.is) > peak(shiny.was), "a polished one shines brighter");
		Check(width(shiny.is) <= width(shiny.was) + 2, "in a middle that is no wider");

		const auto reflection = [&](const ModelMaterial::Tokens& code, float ambient) { return Draw(device, code, 170, ambient, 0, 120)[128]; };
		const int was = reflection(before, 0.175f), dark = reflection(after->tokens, 0.02f), same = reflection(after->tokens, 0.175f), bright = reflection(after->tokens, 0.6f);
		std::printf("        reflection %d -> %d in the dark, %d in normal light, %d in bright light\n", was, dark, same, bright);
		Check(dark < was && std::abs(same - was) <= 3 && bright > was, "a reflection follows the light around");

		// A gun turns with the view, so what it reflects must not depend on where its surface points
		const auto row = Draw(device, after->tokens, 170, 0.35f, 0, 120, 0.1f);
		std::printf("        with light from one side: reflection %d on the dark side, %d on the bright one\n", row[64], row[192]);
		Check(std::abs(row[64] - row[192]) <= 3, "a reflection stays the same when the surface turns");
	}
}

int main(int argc, char** argv)
{
	const std::uint32_t empty[] = { 0xFFFF0300, 0xFFFF }, endless[] = { 0xFFFF0300, 0x02000001 }, old[] = { 0xFFFF0200, 0xFFFF };
	Check(ModelMaterial::Count(empty) == 2 && ModelMaterial::Count(endless, 2) == 0, "finds the end of a shader");
	Check(!ModelMaterial::Improve(empty, 2) && !ModelMaterial::Improve(endless, 2) && !ModelMaterial::Improve(old, 2), "leaves other shaders alone");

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

		unsigned int seen = 0, improved = 0, highlights = 0, refused = 0, cut = 0, wrongCount = 0;

		for (const auto& entry : std::filesystem::directory_iterator(argv[1]))
		{
			if (entry.path().extension() != ".pso") continue;
			const auto tokens = Load(entry.path());
			++seen;
			wrongCount += ModelMaterial::Count(tokens.data(), tokens.size() + 1) != tokens.size();

			// A shader cut short must not be read past its end
			for (std::size_t part = 2; part < tokens.size(); part += 97)
			{
				const ModelMaterial::Tokens some(tokens.begin(), tokens.begin() + static_cast<std::ptrdiff_t>(part));
				cut += ModelMaterial::Improve(some.data(), some.size()).has_value();
			}

			const auto result = ModelMaterial::Improve(tokens.data(), tokens.size());
			if (!result) continue;
			++improved;
			highlights += result->hasHighlight;

			IDirect3DPixelShader9* shader = nullptr;
			if (FAILED(device->CreatePixelShader(reinterpret_cast<const DWORD*>(result->tokens.data()), &shader))) ++refused;
			if (shader) shader->Release();

			if (argc > 2)
			{
				std::ofstream out(std::filesystem::path(argv[2]) / entry.path().filename(), std::ios::binary);
				out.write(reinterpret_cast<const char*>(result->tokens.data()), static_cast<std::streamsize>(result->tokens.size() * 4));
			}
		}

		std::printf("        %u shaders, %u improved, %u of them with a highlight, %u refused\n", seen, improved, highlights, refused);
		Check(improved > 0 && refused == 0, "Direct3D takes every improved shader");
		Check(cut == 0, "a shader without its end stays as it is");
		Check(wrongCount == 0, "the length of every shader is right");
		Compare(device, argv[1]);
		device->Release();
		direct3D->Release();
	}

	std::puts(failures ? "material tests failed" : "material tests passed");
	return failures != 0;
}
