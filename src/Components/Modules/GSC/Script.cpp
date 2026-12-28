#include "STDInclude.hpp"

#include <bit>

#include "Script.hpp"
#include "../Logger.hpp"
#include "../Dvar.hpp"
#include "../Events.hpp"

namespace Components::GSC
{
	std::vector<Script::ScriptFunction> Script::customScrFunctions;
	std::vector<Script::ScriptMethod> Script::customScrMethods;

	std::vector<Script::ScriptFunction> Script::commonOverridenFunctions;
	std::vector<Script::ScriptMethod> Script::commonOverridenMethods;

	std::unordered_map<std::string, int> Script::scriptMainHandles;
	std::unordered_map<std::string, int> Script::scriptInitHandles;
	static std::atomic_bool gameTypeInitialized = false;

	bool Script::IsGameTypeInitialized()
	{
		return gameTypeInitialized.load();
	}

	constexpr std::uintptr_t Scr_GetFunction_CommonCall = 0x1401A736A;
	constexpr std::uintptr_t Common_GetFunction = 0x140181760;
	constexpr std::uintptr_t Scr_GetFunction_ObjectiveCall = 0x1401A737E;
	constexpr std::uintptr_t Objective_GetFunction = 0x1401A89C0;

	constexpr std::uintptr_t Scr_GetMethod_CommonCall = 0x1401A745A;
	constexpr std::uintptr_t Common_GetMethod = 0x140181830;
	constexpr std::uintptr_t Scr_GetMethod_LastTableCall = 0x1401A74C0;
	constexpr std::uintptr_t LastTable_GetMethod = 0x14016B960;

	constexpr std::uintptr_t G_InitGame_LoadGameTypeCall = 0x14019D5B8;
	constexpr std::uintptr_t Scr_LoadGameType = 0x1401A7630;
	constexpr std::uintptr_t G_InitGame_StartupGameTypeCall = 0x14019D5C2;
	constexpr std::uintptr_t Scr_StartupGameType = 0x1401A7D50;

	constexpr std::uintptr_t GScr_LoadScripts_GameTypeScriptCall = 0x1401A6CA1;
	constexpr std::uintptr_t GScr_LoadGameTypeScript = 0x1401A6710;

	constexpr std::uintptr_t Scr_SetExponentialFog_NumParamCall = 0x14017F5F4;
	constexpr std::uintptr_t Scr_GetNumParam = 0x14022A1B0;

	constexpr std::uintptr_t ScriptCompile_FunctionOverrideJnz = 0x14021D0E0;
	constexpr std::uintptr_t ScriptCompile_MethodOverrideJnz = 0x14021D0FB;
	static const std::uint8_t functionOverrideJnz[] = { 0x0F, 0x85, 0xB3, 0x00, 0x00, 0x00 };
	static const std::uint8_t methodOverrideJnz[] = { 0x0F, 0x85, 0x98, 0x00, 0x00, 0x00 };

	constexpr std::uintptr_t DeveloperScriptJz[] = { 0x1401A51FF, 0x1401A596F, 0x1401A65C2 };
	static const std::uint8_t developerScriptJz[] = { 0x74, 0x05 };

	constexpr int listAll = 2;
	constexpr int listTag = 10;

	constexpr std::size_t maxOsPath = 256;

	static Utils::Hook commonGetFunctionHook;
	static Utils::Hook builtInGetFunctionHook;
	static Utils::Hook commonGetMethodHook;
	static Utils::Hook builtInGetMethodHook;
	static Utils::Hook loadGameTypeHook;
	static Utils::Hook startupGameTypeHook;
	static Utils::Hook loadGameTypeScriptHook;
	static Utils::Hook setExpFogHook;

	void Script::PrintError(const char* error)
	{
		if (!(*Game::com_developer)->current.integer)
		{
			return;
		}

		Logger::Error("script runtime error: {}\n", error);
	}

	void Script::Scr_Error(const char* error)
	{
		PrintError(error);
		Game::Scr_ErrorInternal();
	}

	void Script::Scr_ParamError([[maybe_unused]] const unsigned int paramIndex, const char* error)
	{
		PrintError(error);
		Game::Scr_ErrorInternal();
	}

	void Script::Scr_ObjectError(const char* error)
	{
		PrintError(error);
		Game::Scr_ErrorInternal();
	}

	Game::gentity_s* Script::Scr_GetPlayerEntity(Game::scr_entref_t entref)
	{
		if (entref.classnum)
		{
			Scr_ObjectError("not an entity");
			return nullptr;
		}

		assert(entref.entnum < Game::MAX_GENTITIES);

		auto* ent = &Game::g_entities[entref.entnum];

		if (!ent->client)
		{
			Scr_ObjectError(Utils::String::VA("entity %hu is not a player", entref.entnum));
			return nullptr;
		}

		return ent;
	}

	void Script::Scr_LoadGameType_Stub()
	{
		gameTypeInitialized = false;
		Game::Dvar_SetFromStringByName("zw3_runtime_script_ready", "0");
		for (const auto& handle : scriptMainHandles)
		{
			const auto id = Game::Scr_ExecThread(handle.second, 0);
			Game::Scr_FreeThread(id);
		}

		reinterpret_cast<void(*)()>(loadGameTypeHook.GetOriginal())();
	}

	void Script::Scr_StartupGameType_Stub()
	{
		for (const auto& handle : scriptInitHandles)
		{
			const auto id = Game::Scr_ExecThread(handle.second, 0);
			Game::Scr_FreeThread(id);
		}

		reinterpret_cast<void(*)()>(startupGameTypeHook.GetOriginal())();
		gameTypeInitialized = true;
		ReportStringMemory();
	}

	void Script::LoadCustomScriptsFromFolder(const char* dir)
	{
		char path[maxOsPath]{};
		char searchPath[maxOsPath]{};

		strncpy_s(searchPath, dir, _TRUNCATE);
		strncat_s(searchPath, "/", _TRUNCATE);

		int numFiles = 0;
		char** const files = Game::FS_ListFiles(searchPath, "gsc", listAll, &numFiles, listTag);

		for (int i = 0; i < numFiles; ++i)
		{
			const char* scriptFile = files[i];
			Logger::Print("Loading script {}...\n", scriptFile);

			const int length = sprintf_s(path, "%s/%s", dir, scriptFile);

			if (length == -1)
			{
				continue;
			}

			path[length - 4] = '\0';

			if (!Game::Scr_LoadScript(path))
			{
				Logger::Print("Script {} encountered an error while loading. A compilation error is the most likely cause\n", path);
				continue;
			}

			Logger::Print("Script {}.gsc loaded successfully.\n", path);

			const int initHandle = Game::Scr_GetFunctionHandle(path, "init");

			if (initHandle != 0)
			{
				Logger::Debug("Loaded '{}::init'", path);
				scriptInitHandles.insert_or_assign(path, initHandle);
			}

			const int mainHandle = Game::Scr_GetFunctionHandle(path, "main");

			if (mainHandle != 0)
			{
				Logger::Debug("Loaded '{}::main'", path);
				scriptMainHandles.insert_or_assign(path, mainHandle);
			}
		}

		if (files)
		{
			Game::Sys_FreeFileList(files);
		}
	}

	void Script::LoadCustomScripts()
	{
		char dir[maxOsPath]{};

		LoadCustomScriptsFromFolder("scripts");
		LoadCustomScriptsFromFolder("scripts/mp");

		const Game::dvar_t* const mapName = Game::Dvar_FindVar("mapname");

		if (mapName)
		{
			sprintf_s(dir, "scripts/mp/%s", mapName->current.string);
			LoadCustomScriptsFromFolder(dir);
		}

		const Game::dvar_t* const gameType = Game::Dvar_FindVar("g_gametype");

		if (gameType)
		{
			sprintf_s(dir, "scripts/mp/%s", gameType->current.string);
			LoadCustomScriptsFromFolder(dir);
		}
	}

	void Script::GScr_LoadGameTypeScript_Stub()
	{
		scriptMainHandles.clear();
		scriptInitHandles.clear();

		LoadCustomScripts();

		reinterpret_cast<void(*)()>(loadGameTypeScriptHook.GetOriginal())();
	}

	void Script::AddFunction(const std::string& name, const Game::BuiltinFunction func, const bool type, const bool isBuiltIn)
	{
		ScriptFunction toAdd;
		toAdd.actionFunc = func;
		toAdd.type = type;
		toAdd.aliases.push_back(Utils::String::ToLower(name));

		if (isBuiltIn)
		{
			commonOverridenFunctions.emplace_back(toAdd);
		}
		else
		{
			customScrFunctions.emplace_back(toAdd);
		}
	}

	void Script::AddMethod(const std::string& name, const Game::BuiltinMethod func, const bool type, const bool isBuiltIn)
	{
		ScriptMethod toAdd;
		toAdd.actionFunc = func;
		toAdd.type = type;
		toAdd.aliases.push_back(Utils::String::ToLower(name));

		if (isBuiltIn)
		{
			commonOverridenMethods.emplace_back(toAdd);
		}
		else
		{
			customScrMethods.emplace_back(toAdd);
		}
	}

	void Script::AddFuncMultiple(const Game::BuiltinFunction func, const bool type, scriptNames aliases)
	{
		ScriptFunction toAdd;
		toAdd.actionFunc = func;
		toAdd.type = type;

		for (const auto& alias : aliases)
		{
			toAdd.aliases.push_back(Utils::String::ToLower(alias));
		}

		customScrFunctions.emplace_back(toAdd);
	}

	void Script::AddMethMultiple(const Game::BuiltinMethod func, const bool type, scriptNames aliases)
	{
		ScriptMethod toAdd;
		toAdd.actionFunc = func;
		toAdd.type = type;

		for (const auto& alias : aliases)
		{
			toAdd.aliases.push_back(Utils::String::ToLower(alias));
		}

		customScrMethods.emplace_back(toAdd);
	}

	Game::BuiltinFunction Script::Common_GetFunctionStub(const char** pName, int* type)
	{
		if (pName != nullptr)
		{
			const auto name = Utils::String::ToLower(*pName);

			for (const auto& func : commonOverridenFunctions)
			{
				if (std::ranges::find(func.aliases, name) != func.aliases.end())
				{
					*type = func.type;
					return func.actionFunc;
				}
			}
		}
		else
		{
			for (const auto& func : commonOverridenFunctions)
			{
				Game::Scr_RegisterFunction(reinterpret_cast<void*>(func.actionFunc), func.aliases.at(0).data());
			}
		}

		return reinterpret_cast<Game::BuiltinFunction(*)(const char**, int*)>(commonGetFunctionHook.GetOriginal())(pName, type);
	}

	Game::BuiltinFunction Script::BuiltIn_GetFunctionStub(const char** pName, int* type)
	{
		const auto found = reinterpret_cast<Game::BuiltinFunction(*)(const char**, int*)>(builtInGetFunctionHook.GetOriginal())(pName, type);

		if (found)
		{
			return found;
		}

		if (pName != nullptr)
		{
			const auto name = Utils::String::ToLower(*pName);

			for (const auto& func : customScrFunctions)
			{
				if (std::ranges::find(func.aliases, name) != func.aliases.end())
				{
					*type = func.type;
					return func.actionFunc;
				}
			}
		}
		else
		{
			for (const auto& func : customScrFunctions)
			{
				Game::Scr_RegisterFunction(reinterpret_cast<void*>(func.actionFunc), func.aliases.at(0).data());
			}
		}

		return nullptr;
	}

	Game::BuiltinMethod Script::Common_GetMethodStub(const char** pName)
	{
		if (pName != nullptr)
		{
			const auto name = Utils::String::ToLower(*pName);

			for (const auto& meth : commonOverridenMethods)
			{
				if (std::ranges::find(meth.aliases, name) != meth.aliases.end())
				{
					return meth.actionFunc;
				}
			}
		}
		else
		{
			for (const auto& meth : commonOverridenMethods)
			{
				Game::Scr_RegisterFunction(reinterpret_cast<void*>(meth.actionFunc), meth.aliases.at(0).data());
			}
		}

		return reinterpret_cast<Game::BuiltinMethod(*)(const char**)>(commonGetMethodHook.GetOriginal())(pName);
	}

	Game::BuiltinMethod Script::BuiltIn_GetMethodStub(const char** pName)
	{
		const auto found = reinterpret_cast<Game::BuiltinMethod(*)(const char**)>(builtInGetMethodHook.GetOriginal())(pName);

		if (found)
		{
			return found;
		}

		if (pName != nullptr)
		{
			const auto name = Utils::String::ToLower(*pName);

			for (const auto& meth : customScrMethods)
			{
				if (std::ranges::find(meth.aliases, name) != meth.aliases.end())
				{
					return meth.actionFunc;
				}
			}
		}
		else
		{
			for (const auto& meth : customScrMethods)
			{
				Game::Scr_RegisterFunction(reinterpret_cast<void*>(meth.actionFunc), meth.aliases.at(0).data());
			}
		}

		return nullptr;
	}

	unsigned int Script::SetExpFogStub()
	{
		if (Game::Scr_GetNumParam() == 6)
		{
			Game::VariableValue*& top = *Game::scrVmPub_top;

			std::memmove(&top[-4], &top[-5], sizeof(Game::VariableValue) * 6);
			top += 1;
			top[-6].type = Game::VAR_FLOAT;
			top[-6].u.floatValue = 0.0f;

			++*Game::scrVmPub_outparamcount;
		}

		return Game::Scr_GetNumParam();
	}

	constexpr std::uintptr_t Scr_BeginLoadScripts_HunkSize = 0x14021DB94;
	static const std::uint8_t programHunkSize[] = { 0xB9, 0x00, 0x00, 0x18, 0x00 };
	constexpr std::uint32_t programBufferSize = 0x1000000;

	constexpr std::uintptr_t MT_Alloc = 0x14021E0A0;
	constexpr std::uintptr_t MT_AllocIndex = 0x14021E0C0;
	constexpr std::uintptr_t MT_Free = 0x14021E700;
	constexpr std::uintptr_t MT_FreeIndex = 0x14021E800;
	constexpr std::uintptr_t MT_FreeBitmap = 0x141EEF600;
	constexpr std::uintptr_t Sys_Error = 0x1402A4F90;
	constexpr std::uintptr_t Sys_OutOfMemErrorInternal = 0x1402A5770;
	static const std::uint8_t mtAllocBytes[] =
	{
		0x48, 0x83, 0xEC, 0x28, 0xE8, 0x17, 0x00, 0x00, 0x00, 0x8B, 0xC0, 0x48, 0x8D, 0x0C, 0x40, 0x48,
		0x8D, 0x05, 0x4A, 0x15, 0xC1, 0x01, 0x48, 0x8D, 0x04, 0x88, 0x48, 0x83, 0xC4, 0x28, 0xC3,
	};
	static const std::uint8_t mtFreeBytes[] =
	{
		0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x44, 0x8B, 0xC2, 0x48, 0x8D, 0x3D,
		0xEC, 0x0E, 0xC1, 0x01, 0x48, 0x2B, 0xCF,
	};
	constexpr std::size_t memoryNodeSize = 12;
	constexpr unsigned int stringNodeCount = 0x10000;
	constexpr unsigned int bitsPerWord = 32;

	static HANDLE scriptHeap = nullptr;
	static Utils::Hook mtAllocHook;
	static Utils::Hook mtFreeHook;
	static Utils::Hook mtAllocIndexHook;
	static Utils::Hook mtFreeIndexHook;

	static std::size_t MemoryTreeBlockSize(const int numBytes)
	{
		const std::size_t nodes = (static_cast<std::size_t>(numBytes) + memoryNodeSize - 1) / memoryNodeSize;

		return std::bit_ceil(nodes) * memoryNodeSize;
	}

	static void* MT_Alloc_Hk(const int numBytes, [[maybe_unused]] const int type)
	{
		void* const block = HeapAlloc(scriptHeap, 0, MemoryTreeBlockSize(numBytes));

		if (!block)
		{
			reinterpret_cast<void(*)(const char*, int)>(Utils::Hook::Rebase(Sys_OutOfMemErrorInternal))(__FILE__, __LINE__);
		}

		return block;
	}

	static void MT_Free_Hk(void* block, [[maybe_unused]] const int numBytes)
	{
		HeapFree(scriptHeap, 0, block);
	}

	static bool MoveMemoryTreeBlocks()
	{
		const bool isExpected = Utils::Hook::MatchesBytes(MT_Alloc, mtAllocBytes, sizeof(mtAllocBytes))
			&& Utils::Hook::MatchesBytes(MT_Free, mtFreeBytes, sizeof(mtFreeBytes));

		if (!isExpected)
		{
			Logger::Error("script: MT_Alloc or MT_Free does not read as expected, vectors and thread stacks stay in the script string memory\n");
			return false;
		}

		scriptHeap = HeapCreate(0, 0, 0);

		if (!scriptHeap)
		{
			Logger::Error("script: could not create the script heap, vectors and thread stacks stay in the script string memory\n");
			return false;
		}

		bool isSeated = mtAllocHook.Initialize(MT_Alloc, reinterpret_cast<void*>(MT_Alloc_Hk), HOOK_JUMP)->Install()->IsInstalled();
		isSeated = mtFreeHook.Initialize(MT_Free, reinterpret_cast<void*>(MT_Free_Hk), HOOK_JUMP)->Install()->IsInstalled() && isSeated;

		if (!isSeated)
		{
			mtAllocHook.Uninstall();
			mtFreeHook.Uninstall();

			HeapDestroy(scriptHeap);
			scriptHeap = nullptr;

			Logger::Error("script: could not redirect MT_Alloc and MT_Free, vectors and thread stacks stay in the script string memory\n");
			return false;
		}

		mtAllocHook.Quick();
		mtFreeHook.Quick();
		return true;
	}

	// The native string table still addresses 12-byte nodes with 16-bit IDs.
	// Only the indexed string allocator uses exact lengths. VM heap blocks still round up.
	static std::mutex stringBitmapMutex;
	static std::uint32_t* stringFreeBitmap;
	static constexpr unsigned int maxSmallStringNodes = 16;
	static std::array<unsigned int, maxSmallStringNodes> smallStringSearchHints{};

	static unsigned int FindStringNodes(unsigned int index, const unsigned int count)
	{
		while (index + count <= stringNodeCount)
		{
			const unsigned int bit = index % bitsPerWord;
			const std::uint32_t word = stringFreeBitmap[index / bitsPerWord] << bit;
			if (!(word & 0x80000000))
			{
				index += std::min<unsigned int>(std::countl_zero(word), bitsPerWord - bit);
				continue;
			}

			unsigned int end = index + std::countl_one(word);
			while (end < index + count && end % bitsPerWord == 0)
			{
				const auto next = std::countl_one(stringFreeBitmap[end / bitsPerWord]);
				end += next;
				if (next != bitsPerWord)
				{
					break;
				}
			}
			if (end >= index + count)
			{
				return index;
			}
			index = end + 1;
		}
		return 0;
	}

	static unsigned int FindLargeStringNodes(const unsigned int count)
	{
		unsigned int end = stringNodeCount;
		while (end > count)
		{
			const unsigned int last = end - 1;
			const unsigned int available = last % bitsPerWord + 1;
			const std::uint32_t word = stringFreeBitmap[last / bitsPerWord] >> (bitsPerWord - available);
			if (!(word & 1u))
			{
				end -= std::min<unsigned int>(std::countr_zero(word), available);
				continue;
			}

			unsigned int start = end - std::countr_one(word);
			while (end - start < count && start != 0 && start % bitsPerWord == 0)
			{
				const auto previous = std::countr_one(stringFreeBitmap[start / bitsPerWord - 1]);
				start -= previous;
				if (previous != bitsPerWord)
				{
					break;
				}
			}
			if (end - start >= count)
			{
				return end - count;
			}
			end = start == 0 ? 0 : start - 1;
		}
		return 0;
	}

	static void MarkStringNodes(unsigned int index, unsigned int count, const bool free)
	{
		while (count != 0)
		{
			const unsigned int bit = index % bitsPerWord;
			const unsigned int width = std::min(count, bitsPerWord - bit);
			const std::uint32_t mask = (UINT32_MAX << (bitsPerWord - width)) >> bit;
			auto& word = stringFreeBitmap[index / bitsPerWord];
			word = free ? word | mask : word & ~mask;
			index += width;
			count -= width;
		}
	}

	// 12 bytes as the engine has it, 64 once WidenStringNodes moved the nodes.
	static std::size_t stringNodeSize = memoryNodeSize;

	static unsigned int StringNodeCount(const int bytes)
	{
		return static_cast<unsigned int>((static_cast<std::size_t>(bytes) + stringNodeSize - 1) / stringNodeSize);
	}

	// How full the nodes are, and were at most since the last map's scripts were let go.
	static unsigned int usedStringNodes = 0;
	static unsigned int mostUsedStringNodes = 0;
	static bool isStringMemoryLow = false;
	constexpr unsigned int lowStringMemory = stringNodeCount / 10 * 9;

	static unsigned int MT_AllocStringIndex(const int bytes, [[maybe_unused]] const int type)
	{
		if (bytes > 0 && bytes < 0x10000)
		{
			const unsigned int count = StringNodeCount(bytes);
			std::unique_lock lock(stringBitmapMutex);
			unsigned int index;
			// Keep short strings packed at the bottom and long file reads near the top.
			if (count <= maxSmallStringNodes)
			{
				auto& hint = smallStringSearchHints[count - 1];
				index = FindStringNodes(std::max(hint, 1u), count);
				if (!index && hint > 1)
				{
					index = FindStringNodes(1, count);
				}
				if (index)
				{
					hint = index + count;
				}
			}
			else
			{
				index = FindLargeStringNodes(count);
			}
			if (index)
			{
				MarkStringNodes(index, count, false);
				usedStringNodes += count;
				mostUsedStringNodes = std::max(mostUsedStringNodes, usedStringNodes);

				if (mostUsedStringNodes >= lowStringMemory && !isStringMemoryLow)
				{
					isStringMemoryLow = true;
					lock.unlock();
					Logger::Warning("script: over {} of the {} string nodes are in use, a map with more scripts will not load\n", lowStringMemory, stringNodeCount);
				}

				return index;
			}
		}

		Logger::Error("script: no room for a string of {} bytes, {} of {} string nodes are in use\n", bytes, usedStringNodes, stringNodeCount);

		// Com_Error formats its message using this same arena and would recurse if it is full.
		reinterpret_cast<void(*)(const char*, ...)>(Utils::Hook::Rebase(Sys_Error))(
			"MT_AllocIndex: failed allocation of %d bytes for script usage", bytes);
		std::terminate();
	}

	static void MT_FreeStringIndex(const unsigned int index, const int bytes)
	{
		const unsigned int count = StringNodeCount(bytes);
		std::scoped_lock lock(stringBitmapMutex);
		MarkStringNodes(index, count, true);
		usedStringNodes -= std::min(usedStringNodes, count);
		// A newly available run may start before the block that was freed.
		for (unsigned int offset = 0; offset < maxSmallStringNodes; ++offset)
		{
			const unsigned int firstCandidate = index > offset ? index - offset : 1;
			auto& hint = smallStringSearchHints[offset];
			hint = std::min(hint, firstCandidate);
		}
	}

	void Script::ReportStringMemory()
	{
		std::unique_lock lock(stringBitmapMutex);
		const unsigned int used = usedStringNodes, most = mostUsedStringNodes;
		lock.unlock();

		Logger::Print("script: {} of {} string nodes in use, {} at most while the map loaded\n", used, stringNodeCount, most);
	}

	static void ForgetMostUsedStringNodes()
	{
		std::scoped_lock lock(stringBitmapMutex);
		mostUsedStringNodes = usedStringNodes;
		isStringMemoryLow = false;
	}

	static bool CompactScriptStrings()
	{
		static constexpr std::uint8_t allocBytes[] = { 0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10 };
		static constexpr std::uint8_t freeBytes[] = { 0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x8B, 0xD9, 0x8B, 0xCA };
		if (!Utils::Hook::MatchesBytes(MT_AllocIndex, allocBytes, sizeof(allocBytes))
			|| !Utils::Hook::MatchesBytes(MT_FreeIndex, freeBytes, sizeof(freeBytes)))
		{
			Logger::Warning("script: indexed allocator does not match the expected engine code\n");
			return false;
		}

		stringFreeBitmap = reinterpret_cast<std::uint32_t*>(Utils::Hook::Rebase(MT_FreeBitmap));
		const bool allocInstalled = mtAllocIndexHook.Initialize(MT_AllocIndex, reinterpret_cast<void*>(MT_AllocStringIndex), HOOK_JUMP)->Install()->IsInstalled();
		const bool freeInstalled = mtFreeIndexHook.Initialize(MT_FreeIndex, reinterpret_cast<void*>(MT_FreeStringIndex), HOOK_JUMP)->Install()->IsInstalled();
		if (!allocInstalled || !freeInstalled)
		{
			mtAllocIndexHook.Uninstall();
			mtFreeIndexHook.Uninstall();
			Logger::Warning("script: could not install the compact string allocator\n");
			return false;
		}

		mtAllocIndexHook.Quick();
		mtFreeIndexHook.Quick();
		return true;
	}

	// Script strings are 16-bit IDs of 12-byte nodes, and a map's scripts, its zones and the compiler's own
	// names (freed once the scripts are linked) need more than the 65,536 nodes when they are that small:
	// Kino came to 33,000 strings, which filled even nodes of 16 bytes. In nodes of 64 bytes nearly every
	// string takes one, so there is room for about as many as the string table has entries. The engine
	// converts an ID to its node only in the string functions, as "lea r, [id + id*2]; shl r, 2" next to
	// a load of scrMemTreePub.mt_buffer: each becomes "lea r, [id + id]; shl r, 5". The nodes move to a
	// buffer of 4 MiB, which MT_Init reads from the first bytes of the engine's own 768 KiB array instead
	// of taking that array's address.
	struct StringOffsetSite
	{
		std::uintptr_t lea;
		std::uint8_t leaLength;
		std::uintptr_t shl;
		std::uint8_t shlLength;
	};

	constexpr StringOffsetSite stringOffsetSites[] =
	{
		{ 0x140221025, 3, 0x140221028, 3 }, { 0x140221073, 3, 0x140221076, 3 }, { 0x1402212DE, 3, 0x1402212E1, 3 },
		{ 0x140221346, 3, 0x140221349, 3 }, { 0x140221572, 4, 0x140221579, 3 }, { 0x1402215E0, 3, 0x1402215E3, 3 },
		{ 0x14022166B, 3, 0x14022166E, 3 }, { 0x14022168B, 3, 0x14022168E, 3 }, { 0x1402217F3, 4, 0x1402217F7, 3 },
		{ 0x140221833, 3, 0x140221836, 3 }, { 0x140221AE0, 3, 0x140221AE3, 3 }, { 0x140221BCA, 4, 0x140221BD0, 4 },
		{ 0x140221D39, 3, 0x140221D3F, 3 }, { 0x140221EAB, 3, 0x140221EAE, 3 }, { 0x140221F40, 4, 0x140221F44, 4 },
		{ 0x1402220A3, 4, 0x1402220A7, 4 }, { 0x140222122, 3, 0x140222125, 3 }, { 0x140222180, 4, 0x140222187, 4 },
		{ 0x1402221DD, 3, 0x1402221E3, 3 }, { 0x140222341, 3, 0x140222344, 3 }, { 0x1402223B3, 3, 0x1402223B6, 3 },
		{ 0x1402225DE, 3, 0x1402225E3, 3 }, { 0x140222660, 3, 0x140222666, 3 },
	};

	constexpr std::uintptr_t MT_Init_BufferLea = 0x14021E9D4;
	static const std::uint8_t mtInitBufferLea[] = { 0x48, 0x8D, 0x05, 0x25, 0x0C, 0xC1, 0x01 };
	constexpr std::uintptr_t MT_NodeArray = 0x141E2F600;
	constexpr std::uintptr_t scrMemTreePub_mt_buffer = 0x141E2F588;
	constexpr std::size_t widenedStringNodeSize = 64;
	constexpr std::uint8_t widenedStringNodeShift = static_cast<std::uint8_t>(std::countr_zero(widenedStringNodeSize));

	// The ID of the node a string pointer is in: (ptr - mt_buffer - 4) / 12 as a multiply.
	constexpr std::uintptr_t SL_StringIndexOfPointer_Divide = 0x140221637;
	static const std::uint8_t stringIndexDivide[] =
	{
		0x48, 0xB8, 0xAB, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0x2A, 0x48, 0x83, 0xE9, 0x04, 0x48, 0xF7,
		0xE9, 0x48, 0xD1, 0xFA, 0x48, 0x8B, 0xC2, 0x48, 0xC1, 0xE8, 0x3F, 0x48, 0x03, 0xC2, 0xC3,
	};
	// sub rcx, 4; shr rcx, widenedStringNodeShift; mov rax, rcx; ret
	static const std::uint8_t stringIndexShift[] = { 0x48, 0x83, 0xE9, 0x04, 0x48, 0xC1, 0xE9, widenedStringNodeShift, 0x48, 0x8B, 0xC1, 0xC3 };

	// Whether a pointer is in the nodes: cmp rcx, 0xBFFFF, the last byte of the 768 KiB.
	constexpr std::uintptr_t SL_IsInStringBuffer_Limit = 0x140221BA7;
	static const std::uint8_t stringBufferLimit[] = { 0x33, 0xC0, 0x48, 0x81, 0xF9, 0xFF, 0xFF, 0x0B, 0x00 };

	static bool IsStringOffsetSite(const StringOffsetSite& site)
	{
		const auto* lea = reinterpret_cast<const std::uint8_t*>(Utils::Hook::Rebase(site.lea));
		const auto* shl = reinterpret_cast<const std::uint8_t*>(Utils::Hook::Rebase(site.shl));
		const std::uint8_t sib = lea[site.leaLength - 1];
		const std::uint8_t modrm = lea[site.leaLength - 2];

		// lea r32, [base + index*2] with base and index the same register, then shl r32, 2.
		return lea[site.leaLength - 3] == 0x8D && (modrm & 0xC7) == 0x04 && (sib & 0xC0) == 0x40
			&& ((sib >> 3) & 7) == (sib & 7) && (sib & 7) != 5
			&& shl[site.shlLength - 3] == 0xC1 && (shl[site.shlLength - 2] & 0xF8) == 0xE0 && shl[site.shlLength - 1] == 2;
	}

	static void WidenStringNodes()
	{
		const bool isExpected = std::ranges::all_of(stringOffsetSites, IsStringOffsetSite)
			&& Utils::Hook::MatchesBytes(MT_Init_BufferLea, mtInitBufferLea, sizeof(mtInitBufferLea))
			&& Utils::Hook::MatchesBytes(SL_StringIndexOfPointer_Divide, stringIndexDivide, sizeof(stringIndexDivide))
			&& Utils::Hook::MatchesBytes(SL_IsInStringBuffer_Limit, stringBufferLimit, sizeof(stringBufferLimit));
		if (!isExpected)
		{
			Logger::Warning("script: the string functions do not read as expected, script strings stay in 12-byte nodes\n");
			return;
		}

		// MT_Init has not run yet, or the strings it made would be read at the wrong offsets.
		if (*reinterpret_cast<void**>(Utils::Hook::Rebase(scrMemTreePub_mt_buffer)))
		{
			Logger::Warning("script: the string table is already set up, script strings stay in 12-byte nodes\n");
			return;
		}

		void* const nodes = VirtualAlloc(nullptr, stringNodeCount * widenedStringNodeSize, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
		if (!nodes)
		{
			Logger::Warning("script: could not allocate the {}-byte string nodes, script strings stay in 12-byte nodes\n", widenedStringNodeSize);
			return;
		}

		*reinterpret_cast<void**>(Utils::Hook::Rebase(MT_NodeArray)) = nodes;
		// lea rax, [MT_NodeArray] -> mov rax, [MT_NodeArray]
		Utils::Hook::Set<std::uint8_t>(MT_Init_BufferLea + 1, 0x8B);

		for (const auto& site : stringOffsetSites)
		{
			const std::uintptr_t sib = site.lea + site.leaLength - 1;
			Utils::Hook::Set<std::uint8_t>(sib, *reinterpret_cast<const std::uint8_t*>(Utils::Hook::Rebase(sib)) & 0x3F);
			Utils::Hook::Set<std::uint8_t>(site.shl + site.shlLength - 1, widenedStringNodeShift - 1);
		}

		for (std::size_t i = 0; i != sizeof(stringIndexShift); ++i)
		{
			Utils::Hook::Set<std::uint8_t>(SL_StringIndexOfPointer_Divide + i, stringIndexShift[i]);
		}
		Utils::Hook::Set<std::uint32_t>(SL_IsInStringBuffer_Limit + 5, static_cast<std::uint32_t>(stringNodeCount * widenedStringNodeSize - 1));

		stringNodeSize = widenedStringNodeSize;
	}
	// Every distinct script string also takes an entry of scrStringGlob.hashTable, which has 28,672
	// (STRINGLIST_SIZE 0x7000) and stood at about 27,700 while a map's scripts compiled. Over that
	// SL_GetStringOfSize calls Com_Error, whose call stack dump makes a string again: it recursed until
	// the stack overflowed (mp_zombie_castle). The table moves to 65,536 entries next to the code,
	// as many as there are string IDs; an entry links the next by its 16-bit index. The hash still
	// picks one of the first 28,671 as the head of a chain, the rest only hold chain members.
	struct StringTableSite
	{
		std::uintptr_t address;
		std::uint8_t length;
		std::uint8_t offset;
	};

	// Every rip-relative reference to the table (or entries 0 and 1 of it), its displacement the last 4 bytes.
	constexpr StringTableSite stringTableSites[] =
	{
		{ 0x140220FE9, 7, 0x0 }, { 0x14022127E, 7, 0x0 }, { 0x140221332, 7, 0x0 }, { 0x140221371, 7, 0x0 },
		{ 0x140221385, 6, 0x0 }, { 0x1402213B4, 7, 0x0 }, { 0x1402213C4, 6, 0x0 }, { 0x140221405, 7, 0x0 },
		{ 0x140221496, 7, 0x0 }, { 0x1402214C4, 7, 0x0 }, { 0x1402214EE, 6, 0x0 }, { 0x140221524, 7, 0x0 },
		{ 0x140221535, 6, 0x0 }, { 0x14022179E, 7, 0x0 }, { 0x140221B46, 7, 0x8 }, { 0x140221B4D, 7, 0x0 },
		{ 0x140221B54, 7, 0x0 }, { 0x140221B85, 7, 0x4 }, { 0x140221C4A, 7, 0x0 }, { 0x140221CEA, 6, 0x0 },
		{ 0x140221D00, 7, 0x0 }, { 0x140221D7C, 7, 0x0 }, { 0x140221E1A, 6, 0x0 }, { 0x140221E30, 7, 0x0 },
		{ 0x140221E92, 7, 0xC }, { 0x140221F28, 7, 0x8 }, { 0x14022210B, 7, 0xC }, { 0x1402222F4, 7, 0x0 },
		{ 0x14022239D, 7, 0x0 }, { 0x1402223DE, 7, 0x0 }, { 0x1402223F2, 6, 0x0 }, { 0x140222426, 7, 0x0 },
		{ 0x140222435, 6, 0x0 }, { 0x14022246E, 7, 0x0 }, { 0x1402224FF, 7, 0x0 }, { 0x14022252E, 7, 0x0 },
		{ 0x14022255E, 6, 0x0 }, { 0x140222590, 7, 0x0 }, { 0x1402225A4, 6, 0x0 },
	};

	struct StringTableLimit
	{
		std::uintptr_t immediate;
		std::uint32_t engine;
		std::uint32_t widened;
	};

	// SL_Init's free list and the three loops over all entries that drop or move a system's strings.
	constexpr StringTableLimit stringTableLimits[] =
	{
		{ 0x140221B7A, 0x7000, 0x10000 }, { 0x140221EE6, 0x7000, 0x10000 },
		{ 0x14022215B, 0x7000, 0x10000 }, { 0x140221F31, 0x6FFF, 0xFFFF },
	};

	constexpr std::uintptr_t scrStringGlob_hashTable = 0x141EF1800;
	constexpr std::size_t stringTableEntries = 0x10000;
	constexpr std::size_t stringTableEntrySize = 8;

	static std::int64_t StringTableSiteTarget(const StringTableSite& site)
	{
		const std::uintptr_t end = Utils::Hook::Rebase(site.address) + site.length;
		return static_cast<std::int64_t>(end) + *reinterpret_cast<const std::int32_t*>(end - 4);
	}

	static void WidenStringTable()
	{
		const bool isExpected = std::ranges::all_of(stringTableSites, [](const StringTableSite& site)
		{
			return StringTableSiteTarget(site) == static_cast<std::int64_t>(Utils::Hook::Rebase(scrStringGlob_hashTable) + site.offset);
		}) && std::ranges::all_of(stringTableLimits, [](const StringTableLimit& limit)
		{
			return *reinterpret_cast<const std::uint32_t*>(Utils::Hook::Rebase(limit.immediate)) == limit.engine;
		});
		if (!isExpected)
		{
			Logger::Warning("script: the string hash table code does not read as expected, it stays at 28,672 strings\n");
			return;
		}

		auto* const table = static_cast<std::uint8_t*>(Utils::Hook::AllocateDataNear(stringTableSites[0].address, stringTableEntries * stringTableEntrySize));
		const bool isReachable = table && std::ranges::all_of(stringTableSites, [table](const StringTableSite& site)
		{
			const std::int64_t displacement = reinterpret_cast<std::int64_t>(table + site.offset)
				- static_cast<std::int64_t>(Utils::Hook::Rebase(site.address) + site.length);
			return displacement >= INT32_MIN && displacement <= INT32_MAX;
		});
		if (!isReachable)
		{
			Logger::Warning("script: no room for the string hash table next to the code, it stays at 28,672 strings\n");
			return;
		}

		for (const auto& site : stringTableSites)
		{
			const std::uintptr_t end = Utils::Hook::Rebase(site.address) + site.length;
			Utils::Hook::Set<std::int32_t>(reinterpret_cast<void*>(end - 4),
				static_cast<std::int32_t>(reinterpret_cast<std::int64_t>(table + site.offset) - static_cast<std::int64_t>(end)));
		}

		for (const auto& limit : stringTableLimits)
		{
			Utils::Hook::Set<std::uint32_t>(limit.immediate, limit.widened);
		}
	}


	Script::Script()
	{
		Events::OnDvarInit([]
		{
			Dvar::Register("zw3_runtime_script_ready", false, Game::DVAR_NONE,
				"Runtime settings initialization observed by the managed server probe");
		});
		Events::OnVMShutdown([]
		{
			gameTypeInitialized = false;
			Game::Dvar_SetFromStringByName("zw3_runtime_script_ready", "0");
			ForgetMostUsedStringNodes();
		});
		if (Utils::Hook::MatchesBytes(Scr_BeginLoadScripts_HunkSize, programHunkSize, sizeof(programHunkSize)))
		{
			Utils::Hook::Set<std::uint32_t>(Scr_BeginLoadScripts_HunkSize + 1, programBufferSize);
		}
		else
		{
			Logger::Error("script: the program buffer's Hunk_UserCreate does not read as expected, it stays 1.5 MiB\n");
		}

		if (MoveMemoryTreeBlocks())
		{
			if (CompactScriptStrings())
			{
				WidenStringNodes();
			}
		}

		WidenStringTable();

		struct CallSite
		{
			Utils::Hook* hook;
			std::uintptr_t site;
			std::uintptr_t target;
			void* stub;
		};

		const CallSite callSites[] =
		{
			{ &commonGetFunctionHook, Scr_GetFunction_CommonCall, Common_GetFunction, reinterpret_cast<void*>(Common_GetFunctionStub) },
			{ &builtInGetFunctionHook, Scr_GetFunction_ObjectiveCall, Objective_GetFunction, reinterpret_cast<void*>(BuiltIn_GetFunctionStub) },
			{ &commonGetMethodHook, Scr_GetMethod_CommonCall, Common_GetMethod, reinterpret_cast<void*>(Common_GetMethodStub) },
			{ &builtInGetMethodHook, Scr_GetMethod_LastTableCall, LastTable_GetMethod, reinterpret_cast<void*>(BuiltIn_GetMethodStub) },
			{ &loadGameTypeHook, G_InitGame_LoadGameTypeCall, Scr_LoadGameType, reinterpret_cast<void*>(Scr_LoadGameType_Stub) },
			{ &startupGameTypeHook, G_InitGame_StartupGameTypeCall, Scr_StartupGameType, reinterpret_cast<void*>(Scr_StartupGameType_Stub) },
			{ &loadGameTypeScriptHook, GScr_LoadScripts_GameTypeScriptCall, GScr_LoadGameTypeScript, reinterpret_cast<void*>(GScr_LoadGameTypeScript_Stub) },
			{ &setExpFogHook, Scr_SetExponentialFog_NumParamCall, Scr_GetNumParam, reinterpret_cast<void*>(SetExpFogStub) },
		};

		for (const auto& callSite : callSites)
		{
			if (!Utils::Hook::BranchesTo(callSite.site, callSite.target, HOOK_CALL))
			{
				Logger::Error("script: 0x{:X} no longer calls 0x{:X}, no script function of ours will load\n", callSite.site, callSite.target);
				return;
			}
		}

		const bool isCompilerIntact = Utils::Hook::MatchesBytes(ScriptCompile_FunctionOverrideJnz, functionOverrideJnz, sizeof(functionOverrideJnz))
			&& Utils::Hook::MatchesBytes(ScriptCompile_MethodOverrideJnz, methodOverrideJnz, sizeof(methodOverrideJnz));

		const bool isPersistentCheckIntact = std::ranges::all_of(DeveloperScriptJz, [](const std::uintptr_t site)
		{
			return Utils::Hook::MatchesBytes(site, developerScriptJz, sizeof(developerScriptJz));
		});

		if (!isCompilerIntact || !isPersistentCheckIntact)
		{
			Logger::Error("script: ScriptCompile or the persistent data checks do not read as expected, no script function of ours will load\n");
			return;
		}

		bool isSeated = true;

		for (const auto& callSite : callSites)
		{
			isSeated = callSite.hook->Initialize(callSite.site, callSite.stub, HOOK_CALL)->Install()->IsInstalled() && isSeated;
		}

		if (!isSeated)
		{
			for (const auto& callSite : callSites)
			{
				callSite.hook->Uninstall();
			}

			Logger::Error("script: could not seat every hook, no script function of ours will load\n");
			return;
		}

		for (const auto& callSite : callSites)
		{
			callSite.hook->Quick();
		}

		Utils::Hook::Nop(ScriptCompile_FunctionOverrideJnz, sizeof(functionOverrideJnz));
		Utils::Hook::Nop(ScriptCompile_MethodOverrideJnz, sizeof(methodOverrideJnz));

		for (const std::uintptr_t site : DeveloperScriptJz)
		{
			Utils::Hook::Set<std::uint8_t>(site, 0xEB);
		}
	}
}
