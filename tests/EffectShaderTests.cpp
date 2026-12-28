// Rewrites a smoke and a floor shader written after the engine's and draws with them, before and after

#include <windows.h>
#include <d3d9.h>
#include <d3dcompiler.h>
#undef min
#undef max

#include <cmath>
#include <cstdio>
#include <string>

#include "../src/Components/Modules/FloorReflection.hpp"
#include "../src/Components/Modules/SoftEffects.hpp"

using namespace Components;

namespace
{
	int failures = 0;

	void Check(bool isOk, const char* what)
	{
		std::printf("%s  %s\n", isOk ? "ok    " : "FAILED", what);
		failures += !isOk;
	}

	ModelMaterial::Tokens Compile(const char* source, const char* profile)
	{
		ID3DBlob *code = nullptr, *errors = nullptr;
		if (FAILED(D3DCompile(source, std::strlen(source), nullptr, nullptr, nullptr, "main", profile, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors)))
		{
			std::printf("%s\n", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "does not compile");
			return {};
		}
		ModelMaterial::Tokens tokens(code->GetBufferSize() / 4);
		std::memcpy(tokens.data(), code->GetBufferPointer(), tokens.size() * 4);
		code->Release();
		return tokens;
	}

	// All eight corners' values of a quad as three float4
	constexpr char vertexSource[] = R"(
		void main(float4 p : POSITION, float4 a : TEXCOORD0, float4 b : TEXCOORD1, float4 c : TEXCOORD5,
			out float4 op : POSITION, out float4 oa : TEXCOORD0, out float4 ob : TEXCOORD1, out float4 oc : TEXCOORD5) { op = p; oa = a; ob = b; oc = c; })";

	constexpr char smokeSource[] = R"(
		sampler2D colorMapSampler : register(s0); sampler2D floatZSampler : register(s4); float4 featherParms : register(c3);
		float4 main(float4 uv : TEXCOORD0, float4 screen : TEXCOORD1) : COLOR
		{
			const float fade = saturate(abs(abs(tex2Dproj(floatZSampler, screen).x) * featherParms.x - uv.z));
			return float4(tex2D(colorMapSampler, uv.xy).rgb * fade, 1);
		})";

	constexpr char floorSource[] = R"(
		sampler2D colorMapSampler : register(s0); samplerCUBE reflectionProbeSampler : register(s1); sampler2D lightmapSamplerPrimary : register(s2);
		float4 main(float4 uv : TEXCOORD0, float4 direction : TEXCOORD1, float3 place : TEXCOORD5) : COLOR
		{
			const float3 d = direction.xyz * (1 + tex2D(lightmapSamplerPrimary, uv.xy).r);
			const float3 seen = texCUBElod(reflectionProbeSampler, float4(d, direction.w)).rgb;
			return float4(seen * tex2D(colorMapSampler, uv.xy).rgb * 1.0 + place * 0.00001, 1);
		})";

	struct Vertex { float position[4], a[4], b[4], c[4]; };
	constexpr UINT size = 256;

	struct Bench
	{
		IDirect3DDevice9* device = nullptr;
		IDirect3DSurface9 *target = nullptr, *copy = nullptr;
		IDirect3DVertexShader9* vertexShader = nullptr;
		IDirect3DVertexDeclaration9* declaration = nullptr;

		// The values at the left and at the right side
		std::vector<std::uint32_t> Draw(const ModelMaterial::Tokens& code, const float (&left)[3][4], const float (&right)[3][4])
		{
			IDirect3DPixelShader9* shader = nullptr;
			if (code.empty() || FAILED(device->CreatePixelShader(reinterpret_cast<const DWORD*>(code.data()), &shader))) { Check(false, "Direct3D takes the shader"); return std::vector<std::uint32_t>(size); }
			Vertex corners[4]{};
			for (int i = 0; i < 4; ++i)
			{
				const auto& from = i % 2 ? right : left;
				const float position[4] = { i % 2 ? 1.0f : -1.0f, i < 2 ? 1.0f : -1.0f, 0.5f, 1.0f };
				std::memcpy(corners[i].position, position, 16);
				std::memcpy(corners[i].a, from[0], 16);
				std::memcpy(corners[i].b, from[1], 16);
				std::memcpy(corners[i].c, from[2], 16);
			}
			device->SetRenderTarget(0, target);
			device->SetVertexDeclaration(declaration);
			device->SetVertexShader(vertexShader);
			device->SetPixelShader(shader);
			device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
			device->SetRenderState(D3DRS_ZENABLE, FALSE);
			device->BeginScene();
			device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, corners, sizeof(Vertex));
			device->EndScene();
			std::vector<std::uint32_t> row(size);
			D3DLOCKED_RECT locked{};
			device->GetRenderTargetData(target, copy);
			copy->LockRect(&locked, nullptr, D3DLOCK_READONLY);
			std::memcpy(row.data(), static_cast<const char*>(locked.pBits) + 100 * locked.Pitch, size * 4);
			copy->UnlockRect();
			device->SetPixelShader(nullptr);
			shader->Release();
			return row;
		}

		IDirect3DTexture9* Fill(D3DFORMAT format, std::uint32_t first, std::uint32_t second)
		{
			IDirect3DTexture9* texture = nullptr;
			D3DLOCKED_RECT locked{};
			device->CreateTexture(2, 1, 1, 0, format, D3DPOOL_MANAGED, &texture, nullptr);
			texture->LockRect(0, &locked, nullptr, 0);
			static_cast<std::uint32_t*>(locked.pBits)[0] = first;
			static_cast<std::uint32_t*>(locked.pBits)[1] = second;
			texture->UnlockRect(0);
			return texture;
		}
	};

	int Red(std::uint32_t c) { return static_cast<int>(c >> 16 & 0xFF); }
	int Green(std::uint32_t c) { return static_cast<int>(c >> 8 & 0xFF); }
}

int main()
{
	Bench bench;
	auto* const direct3D = Direct3DCreate9(D3D_SDK_VERSION);
	D3DPRESENT_PARAMETERS parameters{};
	parameters.Windowed = TRUE;
	parameters.SwapEffect = D3DSWAPEFFECT_DISCARD;
	parameters.hDeviceWindow = GetDesktopWindow();
	parameters.BackBufferWidth = parameters.BackBufferHeight = 16;

	if (!direct3D || FAILED(direct3D->CreateDevice(0, D3DDEVTYPE_HAL, parameters.hDeviceWindow, D3DCREATE_HARDWARE_VERTEXPROCESSING, &parameters, &bench.device)))
	{
		Check(false, "a device to try the shaders on");
		return 1;
	}

	const D3DVERTEXELEMENT9 elements[] = {
		{ 0, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITION, 0 }, { 0, 16, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_TEXCOORD, 0 },
		{ 0, 32, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_TEXCOORD, 1 }, { 0, 48, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_TEXCOORD, 5 }, D3DDECL_END() };
	const auto vertexCode = Compile(vertexSource, "vs_3_0");
	bench.device->CreateVertexShader(reinterpret_cast<const DWORD*>(vertexCode.data()), &bench.vertexShader);
	bench.device->CreateVertexDeclaration(elements, &bench.declaration);
	bench.device->CreateRenderTarget(size, size, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &bench.target, nullptr);
	bench.device->CreateOffscreenPlainSurface(size, size, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &bench.copy, nullptr);

	{
		// A wall 100 units away, and smoke that stands across it: from 40 units before it to right at it
		const float hundred = 100.0f;
		std::uint32_t raw = 0;
		std::memcpy(&raw, &hundred, 4);
		auto* const white = bench.Fill(D3DFMT_A8R8G8B8, 0xFFFFFFFF, 0xFFFFFFFF);
		auto* const depth = bench.Fill(D3DFMT_R32F, raw, raw);
		bench.device->SetTexture(0, white);
		bench.device->SetTexture(4, depth);
		const float feather[4] = { 0.1f, 0, 0, 0 };
		bench.device->SetPixelShaderConstantF(3, feather, 1);
		const float left[3][4] = { { 0, 0, 6.0f, 0 }, { 0.5f, 0.5f, 0, 1 }, {} }, right[3][4] = { { 1, 0, 10.0f, 0 }, { 0.5f, 0.5f, 0, 1 }, {} };
		const auto code = Compile(smokeSource, "ps_3_0");
		const auto improved = SoftEffects::Improve(code.data(), code.size());
		Check(improved.has_value(), "a shader like the engine's for smoke is improved");

		if (improved)
		{
			const auto before = bench.Draw(code, left, right), after = bench.Draw(*improved, left, right);
			const auto at = [](float units) { return static_cast<int>((40.0f - units) / 40.0f * size); };
			std::printf("        smoke 1, 5, 10, 15 and 25 units before a wall: %d %d %d %d %d, was %d %d %d %d %d\n", Red(after[at(1)]), Red(after[at(5)]), Red(after[at(10)]), Red(after[at(15)]), Red(after[at(25)]),
				Red(before[at(1)]), Red(before[at(5)]), Red(before[at(10)]), Red(before[at(15)]), Red(before[at(25)]));
			bool isRising = true;
			int steepest = 0, wasSteepest = 0;
			for (UINT x = 1; x < size; ++x)
			{
				isRising &= Red(after[x]) <= Red(after[x - 1]);
				steepest = std::max(steepest, Red(after[x - 1]) - Red(after[x]));
				wasSteepest = std::max(wasSteepest, Red(before[x - 1]) - Red(before[x]));
			}
			Check(isRising && steepest < wasSteepest, "it runs out more slowly toward the wall");
			Check(Red(after[at(1)]) < 6 && Red(after[at(25)]) >= 254, "is gone at the wall and whole away from it");
		}

		bench.device->SetTexture(4, nullptr);
		white->Release();
		depth->Release();
	}

	{
		// The still picture is green, the found one red on its left half and missing on its right
		IDirect3DCubeTexture9* cube = nullptr;
		bench.device->CreateCubeTexture(1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &cube, nullptr);
		for (int face = 0; face < 6; ++face)
		{
			D3DLOCKED_RECT locked{};
			cube->LockRect(static_cast<D3DCUBEMAP_FACES>(face), 0, &locked, nullptr, 0);
			*static_cast<std::uint32_t*>(locked.pBits) = 0xFF00C000;
			cube->UnlockRect(static_cast<D3DCUBEMAP_FACES>(face), 0);
		}
		auto* const white = bench.Fill(D3DFMT_A8R8G8B8, 0xFFFFFFFF, 0xFFFFFFFF);
		auto* const found = bench.Fill(D3DFMT_A8R8G8B8, 0xFFC00000, 0x00000000);
		bench.device->SetTexture(0, white);
		bench.device->SetTexture(1, cube);
		bench.device->SetTexture(2, white);
		bench.device->SetTexture(FloorReflection::unit, found);

		// Places 10 units ahead, from 5 left to 5 right, seen by a camera with 90 degrees whose y is the world's z
		const float constants[4][4] = { { 0.5f, 0, 0, 0 }, { 0.5f, 0.5f, 0, 1 }, { 0, -0.5f, 0, 0 }, { 0, 0, 0, 0 } };
		bench.device->SetPixelShaderConstantF(FloorReflection::firstConstant, &constants[0][0], 4);
		const auto code = Compile(floorSource, "ps_3_0");
		const auto improved = FloorReflection::Improve(code.data(), code.size());
		Check(improved.has_value(), "a shader like the engine's for floors is improved");

		if (improved)
		{
			const auto draw = [&](float up, float blur)
			{
				const float left[3][4] = { { 0, 0, 0, 0 }, { 0, 1, up, blur }, { -5, 10, -6, 0 } }, right[3][4] = { { 1, 0, 0, 0 }, { 0, 1, up, blur }, { 5, 10, -6, 0 } };
				return bench.Draw(*improved, left, right);
			};
			const auto shiny = draw(0.3f, 0.0f), rough = draw(0.3f, 6.0f), wall = draw(-0.3f, 0.0f);
			const UINT here = size / 4, there = size * 3 / 4;
			std::printf("        red and green: found %d %d, not found %d %d, rough %d %d, facing down %d %d\n", Red(shiny[here]), Green(shiny[here]), Red(shiny[there]), Green(shiny[there]),
				Red(rough[here]), Green(rough[here]), Red(wall[here]), Green(wall[here]));
			Check(Red(shiny[here]) > 185 && Green(shiny[here]) < 6, "a shiny floor takes what was found");
			Check(Red(shiny[there]) < 6 && Green(shiny[there]) > 185, "and keeps the still picture where nothing was");
			Check(Green(rough[here]) > 185 && Green(wall[here]) > 185, "rough floors and walls keep it as well");
		}

		for (const DWORD unit : { 0ul, 1ul, 2ul, static_cast<DWORD>(FloorReflection::unit) }) bench.device->SetTexture(unit, nullptr);
		cube->Release();
		white->Release();
		found->Release();
	}

	std::puts(failures ? "effect tests failed" : "effect tests passed");
	return failures != 0;
}
