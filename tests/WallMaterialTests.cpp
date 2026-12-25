// Rewrites the shaders of walls and floors with a gloss image, and draws with one of them, before and after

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

#include "../src/Components/Modules/FloorReflection.hpp"
#include "../src/Components/Modules/SurfaceDetail.hpp"
#include "../src/Components/Modules/WallMaterial.hpp"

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
		float position[4], color[4], uv[4], normal[4], across[3], along[3], view[3];
	};

	struct Scene
	{
		int gloss = 170, probe = 0;
		float sun = 0.0f, even = 0.0f, lamp = 0.0f; // The light as the lightmap has it, its square root
		float lampX = 0.0f;                         // How far the lamp stands to the side
		int specular = 160, wall = 0;               // The gloss image's colour, and the wall's own
		bool isPacked = false;                      // The light in the layout of converted maps
		float kind = 0.0f;                          // Which gloss the material says it has
	};

	// A round wall seen and lit by the sun from the front, with the plain shader 01e98f06. Returns the red along its middle.
	std::vector<int> Draw(IDirect3DDevice9* device, const ModelMaterial::Tokens& code, const Scene& scene)
	{
		constexpr int size = 256;
		const D3DVERTEXELEMENT9 elements[] = {
			{ 0, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITION, 0 }, { 0, 16, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_COLOR, 0 },
			{ 0, 32, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_TEXCOORD, 0 }, { 0, 48, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_TEXCOORD, 1 },
			{ 0, 64, D3DDECLTYPE_FLOAT3, 0, D3DDECLUSAGE_TEXCOORD, 2 }, { 0, 76, D3DDECLTYPE_FLOAT3, 0, D3DDECLUSAGE_TEXCOORD, 3 },
			{ 0, 88, D3DDECLTYPE_FLOAT3, 0, D3DDECLUSAGE_TEXCOORD, 5 }, D3DDECL_END() };
		ModelMaterial::Tokens pass{ 0xFFFE0300 };
		const std::uint32_t usages[] = { 0, 10, 5, 5 | 1 << 16, 5 | 2 << 16, 5 | 3 << 16, 5 | 5 << 16 };
		for (std::uint32_t i = 0; i < 7; ++i) pass.insert(pass.end(), { 0x0200001F, 0x80000000 | usages[i], 0x900F0000 | i });
		for (std::uint32_t i = 0; i < 7; ++i) pass.insert(pass.end(), { 0x0200001F, 0x80000000 | usages[i], 0xE00F0000 | i });
		for (std::uint32_t i = 0; i < 7; ++i) pass.insert(pass.end(), { 0x02000001, 0xE00F0000 | i, 0x90E40000 | i });
		pass.push_back(0xFFFF);

		IDirect3DVertexDeclaration9* declaration = nullptr;
		IDirect3DVertexShader9* vertexShader = nullptr;
		IDirect3DPixelShader9* pixelShader = nullptr;
		IDirect3DSurface9 *target = nullptr, *copy = nullptr, *before = nullptr;
		IDirect3DTexture9* images[5] = {};
		IDirect3DCubeTexture9* cube = nullptr;
		device->CreateVertexDeclaration(elements, &declaration);
		device->CreateVertexShader(reinterpret_cast<const DWORD*>(pass.data()), &vertexShader);
		device->CreatePixelShader(reinterpret_cast<const DWORD*>(code.data()), &pixelShader);
		device->CreateRenderTarget(size, size, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &target, nullptr);
		device->CreateOffscreenPlainSurface(size, size, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &copy, nullptr);

		// Colour black but for the height it is blended by in blue, sunlit everywhere, normal straight (x in w, y in y), specular grey with the gloss in alpha
		const auto grey = [](int v) { return static_cast<std::uint32_t>(v) * 0x010101u; };
		const auto level = [&](float v) { return grey(static_cast<int>(v * 255.0f + 0.5f)); };
		const auto towards = [](float v) { return static_cast<std::uint32_t>((v + 2.08f) / 4.08f * 255.0f + 0.5f) << 24; };
		const std::uint32_t painted = 0xFF000000 | std::max(grey(scene.wall), 5u);
		const std::uint32_t colors[5][2] = { { painted, painted }, { 0xFFFFFFFF, 0xFFFFFFFF }, { towards(scene.lampX) | level(scene.even), towards(0.0f) | level(scene.lamp) },
			{ 0x82008200, 0x82008200 }, { static_cast<std::uint32_t>(scene.gloss) << 24 | grey(scene.specular), static_cast<std::uint32_t>(scene.gloss) << 24 | grey(scene.specular) } };
		for (int i = 0; i < 5; ++i)
		{
			D3DLOCKED_RECT locked{};
			device->CreateTexture(1, 2, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &images[i], nullptr);
			images[i]->LockRect(0, &locked, nullptr, 0);
			for (int y = 0; y < 2; ++y) *reinterpret_cast<std::uint32_t*>(static_cast<char*>(locked.pBits) + y * locked.Pitch) = colors[i][y];
			images[i]->UnlockRect(0);
		}

		if (scene.isPacked)
		{
			// From everywhere, from the lamps, from where, and the rest. The scale is one.
			const auto linear = [&](float v) { return 0xFF000000 | level(v * v); };
			const std::uint32_t strips[] = { linear(scene.even), linear(scene.lamp), 0x00808080, 0xFF000000 };
			D3DLOCKED_RECT locked{};
			images[2]->Release();
			device->CreateTexture(1, 4, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &images[2], nullptr);
			images[2]->LockRect(0, &locked, nullptr, 0);
			for (int y = 0; y < 4; ++y) *reinterpret_cast<std::uint32_t*>(static_cast<char*>(locked.pBits) + y * locked.Pitch) = strips[y];
			images[2]->UnlockRect(0);
		}

		device->CreateCubeTexture(1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &cube, nullptr);
		for (int face = 0; face < 6; ++face)
		{
			D3DLOCKED_RECT locked{};
			cube->LockRect(static_cast<D3DCUBEMAP_FACES>(face), 0, &locked, nullptr, 0);
			*static_cast<std::uint32_t*>(locked.pBits) = 0xFF000000 | grey(scene.probe);
			cube->UnlockRect(static_cast<D3DCUBEMAP_FACES>(face), 0);
		}

		const float constants[][5] = { { 0, 0, 0, 0, 0 }, { 3, 0.8f, 0.8f, 1, scene.kind }, { 220, 0, 0, -1, 0 }, { 221, 0, 0, 0, 0 }, { 222, 1, 0, 0, 0 }, { 17, 0, 0, -1, 0 }, { 18, 0, 0, 0, 0 }, { 19, scene.sun, scene.sun, scene.sun, 0 },
			{ 32, 0, 1, 0, 0 }, { 33, 0, 0, 1, 0 }, { 34, 0, 0, 0, 0 } };
		device->GetRenderTarget(0, &before);
		device->SetRenderTarget(0, target);
		device->SetVertexDeclaration(declaration);
		device->SetVertexShader(vertexShader);
		device->SetPixelShader(pixelShader);
		for (const auto& c : constants) device->SetPixelShaderConstantF(static_cast<UINT>(c[0]), c + 1, 1);
		device->SetTexture(0, images[0]);
		device->SetTexture(1, cube);
		for (DWORD i = 1; i < 5; ++i) device->SetTexture(i + 1, images[i]);
		device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
		device->SetRenderState(D3DRS_ZENABLE, FALSE);
		device->Clear(0, nullptr, D3DCLEAR_TARGET, 0xFF00FF00, 1.0f, 0);

		// Strips of a cylinder: the normal turns by sixty degrees to either side
		std::vector<Vertex> strip;
		for (int i = 0; i <= 64; ++i)
		{
			const float x = static_cast<float>(i) / 32.0f - 1.0f, angle = x * 1.05f;
			for (const float y : { 1.0f, -1.0f })
				strip.push_back({ { x, y, 0.5f, 1 }, { 1, 1, 1, 1 }, { 0.5f, 0.5f, 0.5f, 0.5f }, { std::sin(angle), 0, -std::cos(angle), 1 }, { 0, 1, 0 }, { std::cos(angle), 0, std::sin(angle) }, { 0, 0, 1 } });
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
		for (IUnknown* object : std::initializer_list<IUnknown*>{ declaration, vertexShader, pixelShader, target, copy, before, images[0], images[1], images[2], images[3], images[4], cube })
			if (object) object->Release();
		return row;
	}

	// Walls whose gloss image is black
	void CompareBase(IDirect3DDevice9* device, const std::filesystem::path& folder)
	{
		for (const auto& entry : std::filesystem::directory_iterator(folder))
		{
			if (entry.path().extension() != ".pso") continue;
			const auto before = Load(entry.path());
			ModelMaterial::Detail::Shader shader{ before.data(), {} };
			const auto after = WallMaterial::Improve(before.data(), before.size());
			// One with the units the scene has: colour, reflection, sun, lamps, normal, gloss
			if (!after || !after->hasBase || !after->hasHighlight || !after->hasLamps || !shader.Read(before.size()) || shader.colour != 0 || shader.reflections != 1 || shader.bakedLight != 3 || shader.gloss != 5) continue;

			// Some need more than the scene has
			const Scene shiny{ .gloss = 170, .probe = 120, .even = 0.35f };
			auto unlit = shiny;
			unlit.probe = 0;
			if (Draw(device, before, shiny)[128] < Draw(device, before, unlit)[128] + 5) continue;

			// The light on the wall itself is the same before and after, so the difference is the gloss
			const auto gained = [&](const Scene& scene)
			{
				const auto was = Draw(device, before, scene), is = Draw(device, after->tokens, scene);
				int most = -255;
				for (std::size_t i = 0; i < was.size(); ++i) most = std::max(most, is[i] - was[i]);
				return most;
			};
			const Scene lit{ .gloss = 0, .probe = 120, .even = 0.35f, .specular = 0, .wall = 128 };
			auto black = lit, pale = lit, dull = lit, dark = lit;
			dark.even = 0.05f;
			black.wall = 0;
			pale.wall = 220;
			dull.specular = 90;
			const int onGrey = gained(lit), onBlack = gained(black), onPale = gained(pale), withImage = gained(dull), inDark = gained(dark);
			std::printf("        %s, black gloss image: reflection +%d on grey, +%d on pale, +%d on black, +%d in the dark; with a gloss image %+d\n", entry.path().filename().string().substr(0, 8).c_str(), onGrey, onPale, onBlack, inDark, withImage);
			Check(inDark <= 1, "and none in the dark");
			Check(onGrey > 1 && onGrey < 60, "a wall with a black gloss image gets a faint reflection");
			Check(onPale >= onGrey && onBlack <= 1, "that follows its colour, and a black one has none");
			Check(std::abs(withImage) <= 2, "a wall with a gloss image keeps its own");
			return;
		}

		Check(false, "a shader for a wall with a black gloss image is there");
	}

	// The walls of Nuketown, by the converter's own shader
	void ComparePacked(IDirect3DDevice9* device, const std::filesystem::path& path)
	{
		const auto before = Load(path);
		const auto after = WallMaterial::Improve(before.data(), before.size());
		if (!after || !after->hasBase) return Check(false, "a wall of a converted map gets a gloss of its own");

		const auto at = [&](const ModelMaterial::Tokens& code, Scene scene) { scene.isPacked = true; return Draw(device, code, scene)[128]; };
		const Scene wall{ .gloss = 0, .probe = 120, .even = 0.35f, .specular = 0, .wall = 128, .kind = 2.0f };
		auto dark = wall, black = wall, own = wall, image = wall, corner = wall;
		dark.even = 0.05f;
		black.wall = 0;
		own.kind = 3.0f;
		image.specular = 160;
		corner.specular = 160;
		corner.even = 0.05f;
		const auto gained = [&](const Scene& scene) { return at(after->tokens, scene) - at(before, scene); };
		const int lit = gained(wall), inDark = gained(dark), onBlack = gained(black), withOwn = gained(own), withImage = gained(image);
		const int cornerWas = at(before, corner), cornerIs = at(after->tokens, corner);
		std::printf("        converted map, black gloss image: +%d, +%d in the dark, +%d on black, +%d when it says it has its own; with a gloss image %+d, in a dark corner %d -> %d\n", lit, inDark, onBlack, withOwn, withImage, cornerWas, cornerIs);
		Check(lit > 1 && lit < 60 && inDark <= 1, "a wall of a converted map gets a faint reflection, but not in the dark");
		Check(std::abs(onBlack) <= 1 && std::abs(withOwn) <= 1, "but no black one, and none that has a gloss of its own");
		Check(std::abs(withImage) <= 3 && cornerIs < cornerWas, "its reflections follow the light of the map as well");
	}

	void Compare(IDirect3DDevice9* device, const std::filesystem::path& folder)
	{
		std::filesystem::path path;
		for (const auto& entry : std::filesystem::directory_iterator(folder))
			if (entry.path().filename().string().starts_with("01e98f06")) path = entry.path();
		if (path.empty()) return Check(false, "the shader to draw with is there");

		const auto before = Load(path);
		const auto after = WallMaterial::Improve(before.data(), before.size());
		if (!after || !after->hasHighlight || !after->hasLamps) return Check(false, "the shader to draw with is improved");

		const auto peak = [](const std::vector<int>& row) { return *std::ranges::max_element(row); };
		const auto width = [&](const std::vector<int>& row) { return static_cast<int>(std::ranges::count_if(row, [top = peak(row)](int v) { return v * 2 > top; })); };
		const auto draw = [&](bool isAfter, const Scene& scene) { return Draw(device, isAfter ? after->tokens : before, scene); };

		const Scene matt{ .gloss = 40, .sun = 1.0f }, shiny{ .gloss = 170, .sun = 0.5f };
		const auto mattWas = draw(false, matt), mattIs = draw(true, matt), shinyWas = draw(false, shiny), shinyIs = draw(true, shiny);
		std::printf("        sun on matt: peak %d -> %d; on shiny: peak %d -> %d, width %d -> %d\n", peak(mattWas), peak(mattIs), peak(shinyWas), peak(shinyIs), width(shinyWas), width(shinyIs));
		Check(peak(mattIs) < peak(mattWas) && peak(mattIs) > peak(mattWas) / 4, "a matt wall shines less in the sun");
		Check(peak(shinyIs) > peak(shinyWas) && width(shinyIs) <= width(shinyWas) + 2, "a polished one brighter, in a middle that is no wider");

		const auto reflection = [&](bool isAfter, float light) { return draw(isAfter, { .probe = 120, .even = light })[128]; };
		const int was = reflection(false, 0.35f), dark = reflection(true, 0.03f), same = reflection(true, 0.35f), bright = reflection(true, 0.9f);
		std::printf("        reflection %d -> %d in a dark corner, %d in normal light, %d in bright light\n", was, dark, same, bright);
		Check(dark < was && std::abs(same - was) <= 3 && bright > was, "a reflection follows the light of the map");

		const Scene lamp{ .gloss = 170, .lamp = 0.7f };
		auto side = lamp;
		side.lampX = 0.8f;
		auto rough = lamp;
		rough.gloss = 30;
		const Scene even{ .gloss = 170, .even = 0.7f };
		const auto lampWas = draw(false, lamp), lampIs = draw(true, lamp), sideIs = draw(true, side), roughIs = draw(true, rough), evenIs = draw(true, even);
		const auto place = [&](const std::vector<int>& row) { return static_cast<int>(std::ranges::max_element(row) - row.begin()); };
		std::printf("        lamp of the map: peak %d -> %d at %d, width %d; from the side at %d; on a rough wall %d; even light %d\n",
			peak(lampWas), peak(lampIs), place(lampIs), width(lampIs), place(sideIs), peak(roughIs), peak(evenIs));
		Check(peak(lampWas) <= 1 && peak(lampIs) > 25, "a lamp of the map gets a highlight");
		Check(std::abs(place(lampIs) - 128) < 12 && std::abs(place(sideIs) - place(lampIs)) > 25, "where it stands");
		Check(peak(roughIs) < peak(lampIs) / 2, "that is weak on a rough wall");
		Check(peak(evenIs) <= 1, "light from everywhere has none");
		CompareBase(device, folder);
	}
}

int main(int argc, char** argv)
{
	const std::uint32_t empty[] = { 0xFFFF0300, 0xFFFF }, endless[] = { 0xFFFF0300, 0x02000001 }, old[] = { 0xFFFF0200, 0xFFFF };
	Check(!WallMaterial::Improve(empty, 2) && !WallMaterial::Improve(endless, 2) && !WallMaterial::Improve(old, 2), "leaves other shaders alone");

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

		unsigned int seen = 0, shiny = 0, improved = 0, highlights = 0, lamps = 0, bases = 0, whole = 0, mirrors = 0, converted = 0, unmirrored = 0, refused = 0, cut = 0, models = 0;

		for (const auto& entry : std::filesystem::directory_iterator(argv[1]))
		{
			if (entry.path().extension() != ".pso") continue;
			const auto tokens = Load(entry.path());
			++seen;

			for (std::size_t part = 2; part < tokens.size(); part += 97)
			{
				const ModelMaterial::Tokens some(tokens.begin(), tokens.begin() + static_cast<std::ptrdiff_t>(part));
				cut += WallMaterial::Improve(some.data(), some.size()).has_value();
			}

			ModelMaterial::Detail::Shader original{ tokens.data(), {} };
			shiny += tokens.front() == ModelMaterial::Detail::version30 && original.Read(tokens.size()) && original.reflections != ModelMaterial::Detail::none && original.lightmap != ModelMaterial::Detail::none;

			const auto create = [&](const ModelMaterial::Tokens& code)
			{
				IDirect3DPixelShader9* shader = nullptr;
				if (FAILED(device->CreatePixelShader(reinterpret_cast<const DWORD*>(code.data()), &shader))) ++refused;
				if (shader) shader->Release();
			};
			const auto result = WallMaterial::Improve(tokens.data(), tokens.size());
			if (!result) continue;
			++improved;
			converted += original.packedLight != ModelMaterial::Detail::none;
			highlights += result->hasHighlight;
			lamps += result->hasLamps;
			bases += result->hasBase;
			models += ModelMaterial::Improve(tokens.data(), tokens.size()).has_value();
			create(result->tokens);

			// As the client puts them together: the grain, the mirror of floors, and this at last
			const auto grained = SurfaceDetail::Improve(tokens.data(), tokens.size());
			if (!grained) continue;
			if (const auto all = WallMaterial::Improve(grained->data(), grained->size())) { ++whole; create(all->tokens); }
			const auto floor = FloorReflection::Improve(grained->data(), grained->size());
			if (!floor) { unmirrored += original.packedLight != ModelMaterial::Detail::none; continue; }
			if (const auto all = WallMaterial::Improve(floor->data(), floor->size())) { ++mirrors; create(all->tokens); }
		}

		std::printf("        %u shaders, %u of walls with a reflection, %u improved, %u with a highlight, %u with lamps, %u with a gloss of their own\n", seen, shiny, improved, highlights, lamps, bases);
		std::printf("        %u with the grain, %u with a mirror as well, %u refused; %u of converted maps, %u of those without a mirror\n", whole, mirrors, refused, converted, unmirrored);
		Check(improved > 0 && refused == 0, "Direct3D takes every improved shader");
		Check(improved * 10 > shiny * 9, "nearly every shiny wall is improved");
		Check(whole == improved && (mirrors + unmirrored) * 10 > improved * 9, "together with the other changes");
		Check(cut == 0, "a shader without its end stays as it is");
		Check(models == 0, "no shader is both a wall's and a model's");
		if (const auto path = std::filesystem::path(argv[1]) / "49875d6409343c71.pso"; std::filesystem::exists(path)) ComparePacked(device, path);
		else Compare(device, argv[1]);
		device->Release();
		direct3D->Release();
	}

	std::puts(failures ? "wall tests failed" : "wall tests passed");
	return failures != 0;
}
