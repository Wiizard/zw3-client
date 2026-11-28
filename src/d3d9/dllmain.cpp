#include <Windows.h>

#include <cstdint>
#include <cstring>

#include "proxy.hpp"

static HMODULE client = nullptr;

// The same anchors Game::Initialize checks in zw3.dll. d3d9.dll sits in the shared
// game folder, so IW4x and other builds load it too. zw3.dll is only loaded into the
// 64 bit 2.0.13 build it targets; any other exe gets a plain d3d9 passthrough.
struct HostAnchor
{
	std::uintptr_t address;
	std::size_t length;
	std::uint8_t bytes[8];
};

static const HostAnchor hostAnchors[] =
{
	{ 0x1401E6DC0, 8, { 0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83 } }, // Cbuf_AddText
	{ 0x1401F38F0, 8, { 0x48, 0x89, 0x54, 0x24, 0x10, 0x4C, 0x89, 0x44 } }, // Com_Error
	{ 0x14023B220, 8, { 0x48, 0x89, 0x5C, 0x24, 0x08, 0x44, 0x89, 0x44 } }, // SV_SpawnServer
	{ 0x1402374E0, 8, { 0x40, 0x55, 0x53, 0x57, 0x41, 0x56, 0x48, 0x8D } }, // SV_DirectConnect
	{ 0x14024D600, 6, { 0x48, 0x83, 0xEC, 0x48, 0x48, 0x89 } },             // Steam_Frame
};

static constexpr std::uintptr_t hostImageBase = 0x140000000;

static bool IsSupportedHost()
{
	const auto* base = reinterpret_cast<const std::uint8_t*>(GetModuleHandleW(nullptr));

	if (!base)
	{
		return false;
	}

	const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);

	if (dos->e_magic != IMAGE_DOS_SIGNATURE)
	{
		return false;
	}

	const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);

	if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64)
	{
		return false;
	}

	const std::uintptr_t imageSize = nt->OptionalHeader.SizeOfImage;

	for (const auto& anchor : hostAnchors)
	{
		const std::uintptr_t rva = anchor.address - hostImageBase;

		if (rva + anchor.length > imageSize)
		{
			return false;
		}

		if (std::memcmp(base + rva, anchor.bytes, anchor.length) != 0)
		{
			return false;
		}
	}

	return true;
}

static bool LoadClient()
{
	wchar_t path[MAX_PATH];
	const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);

	if (length == 0 || length >= MAX_PATH)
	{
		return false;
	}

	wchar_t* const separator = wcsrchr(path, L'\\');

	if (!separator)
	{
		return false;
	}

	separator[1] = L'\0';

	if (wcscat_s(path, L"zw3.dll") != 0)
	{
		return false;
	}

	if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES)
	{
		wchar_t message[MAX_PATH + 32];
		wcscpy_s(message, L"Can't find zw3.dll:\n");
		wcscat_s(message, path);

		MessageBoxW(nullptr, message, L"Zombie Warfare 3", MB_OK | MB_ICONERROR);
		TerminateProcess(GetCurrentProcess(), ERROR_MOD_NOT_FOUND);
	}

	client = LoadLibraryW(path);

	return client != nullptr;
}

BOOL APIENTRY DllMain(HINSTANCE instance, DWORD reason, LPVOID )
{
	if (reason == DLL_PROCESS_ATTACH)
	{
		DisableThreadLibraryCalls(instance);
		D3D9Proxy_Attach(true);

		// Another build (IW4x, its updates, the stock game) shares this folder:
		// stay a plain d3d9 passthrough there and leave zw3.dll out.
		if (!IsSupportedHost())
		{
			return TRUE;
		}

		if (!LoadClient())
		{
			MessageBoxA(nullptr,
				"zw3.dll could not be loaded.\n"
				"It must sit next to the game alongside d3d9.dll.",
				"Zombie Warfare 3",
				MB_ICONERROR);
		}

		// LoadLibraryExA("iw4dlss5.dll", nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);

		return TRUE;
	}

	if (reason == DLL_PROCESS_DETACH)
	{
		D3D9Proxy_Detach();
	}

	return TRUE;
}
