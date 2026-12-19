#include "STDInclude.hpp"

#include "IO.hpp"
#include "Script.hpp"
#include "../Events.hpp"
#include "../Logger.hpp"
#include "../Scheduler.hpp"

namespace Components::GSC
{
	const char* IO::forbiddenStrings[] = { R"(..)", R"(../)", R"(..\)" };

	FILE* IO::openScriptIOFileHandle;

	constexpr std::uintptr_t openFileEntry = 0x140423278;
	constexpr std::uintptr_t closeFileEntry = 0x140423290;
	constexpr std::uintptr_t emptyBuiltin = 0x140080E50;

	bool IO::ValidatePath(const char* function, const char* path)
	{
		for (std::size_t i = 0; i < std::extent_v<decltype(forbiddenStrings)>; ++i)
		{
			if (std::strstr(path, forbiddenStrings[i]) != nullptr)
			{
				Logger::Error("{}: directory traversal is not allowed!\n", function);
				return false;
			}
		}

		return true;
	}

	std::filesystem::path IO::BuildPath(const char* path)
	{
		std::string spath = path;

		if (!spath.starts_with(Game::SCRIPTDATA_DIR + "/"s) && !spath.starts_with(Game::SCRIPTDATA_DIR + "\\"s))
		{
			spath = Game::SCRIPTDATA_DIR + "/"s + spath;
		}

		std::filesystem::path coreRoot = Utils::GetBaseFilesLocation();

		if (coreRoot.empty())
		{
			coreRoot = std::filesystem::current_path();
		}

		coreRoot = coreRoot / "zw3" / "core";

		// Once per root: this runs for every script file call, some of them on every kill.
		static std::filesystem::path createdRoot;
		if (createdRoot != coreRoot)
		{
			std::error_code error;
			std::filesystem::create_directories(coreRoot / Game::SCRIPTDATA_DIR, error);
			createdRoot = coreRoot;
		}

		return coreRoot / spath;
	}

	// A "write" goes to a temporary file that then replaces the old one, so whoever reads the
	// file meanwhile (the client's profile, another instance) sees the old or the new text,
	// never half of it.
	static void WriteScriptFile(const std::string& dest, const std::string& data, const bool append)
	{
		if (append)
		{
			Utils::IO::WriteFile(dest, data, true);
			return;
		}

		const auto temporary = dest + ".tmp";
		if (Utils::IO::WriteFile(temporary, data, false)
			&& MoveFileExA(temporary.data(), dest.data(), MOVEFILE_REPLACE_EXISTING))
		{
			return;
		}

		// A reader holding the file open blocks the replace; write it in place then.
		DeleteFileA(temporary.data());
		Utils::IO::WriteFile(dest, data, false);
	}

	void IO::GScr_OpenFile()
	{
		const auto* filepath = Game::Scr_GetString(0);
		const auto* mode = Game::Scr_GetString(1);

		if (!ValidatePath("OpenFile", filepath))
		{
			Game::Scr_AddInt(-1);
			return;
		}

		if (mode != "read"s)
		{
			Logger::Error("Valid openfile modes are 'read'\n");
			Game::Scr_AddInt(-1);
			return;
		}

		if (openScriptIOFileHandle)
		{
			Logger::Error("OpenFile failed. {} files already open\n", 1);
			Game::Scr_AddInt(-1);
			return;
		}

		const auto dest = BuildPath(filepath);
		Utils::FileWorker::Drain();

		_set_errno(0);
		const auto result = fopen_s(&openScriptIOFileHandle, dest.string().data(), "r");

		if (result || !openScriptIOFileHandle)
		{
			Logger::Error("OpenFile failed. '{}'", result);
			Game::Scr_AddInt(-1);
			return;
		}

		Game::Scr_AddInt(1);
	}

	void IO::GScr_ReadStream()
	{
		if (!openScriptIOFileHandle)
		{
			Logger::Error("ReadStream failed. File stream was not opened\n");
			return;
		}

		char line[1024]{};

		if (std::fgets(line, sizeof(line), openScriptIOFileHandle) != nullptr)
		{
			Game::Scr_AddString(line);
			return;
		}

		Logger::Warning("ReadStream failed.\n");

		if (std::feof(openScriptIOFileHandle))
		{
			Logger::Print("ReadStream: EOF reached\n");
		}
	}

	void IO::GScr_CloseFile()
	{
		if (!openScriptIOFileHandle)
		{
			Logger::Error("CloseFile failed. File stream was not opened\n");
			Game::Scr_AddInt(-1);
			return;
		}

		Game::Scr_AddInt(std::fclose(openScriptIOFileHandle));
		openScriptIOFileHandle = nullptr;
	}

	constexpr int maxReadLength = (1 << 16) - 1;

	static std::string CutPiece(const std::string& text, const std::size_t offset, const std::size_t maxLength, const std::string& separator)
	{
		if (offset >= text.size())
		{
			return {};
		}

		auto length = std::min(maxLength, text.size() - offset);

		if (!separator.empty() && offset + length < text.size())
		{
			const auto cut = length >= separator.size() ? text.rfind(separator, offset + length - separator.size()) : std::string::npos;

			if (cut != std::string::npos && cut >= offset)
			{
				length = cut + separator.size() - offset;
			}
			else
			{
				// A record longer than the piece comes whole, never cut in two
				const auto next = text.find(separator, offset);
				length = (next == std::string::npos ? text.size() : next + separator.size()) - offset;
			}
		}

		// One script string holds no more than this
		return text.substr(offset, std::min<std::size_t>(length, maxReadLength));
	}

	void IO::AddScriptFunctions()
	{
		Script::AddFunction("FileWrite", []
		{
			const auto* filepath = Game::Scr_GetString(0);
			const auto* text = Game::Scr_GetString(1);
			const auto* mode = Game::Scr_GetString(2);

			if (!ValidatePath("FileWrite", filepath))
			{
				return;
			}

			if (mode != "append"s && mode != "write"s)
			{
				Logger::Warning("FileWrite: mode not defined or was wrong, defaulting to 'write'\n");
				mode = "write";
			}

			// Scripts write rank, stats and challenge files on kills and every half second
			// while experience comes in. On the main thread a busy disk froze the game for a
			// second or more, so the write runs on the file worker; reads drain it first.
			const auto append = mode == "append"s;
			Utils::FileWorker::Post([dest = BuildPath(filepath).string(), data = std::string(text), append]
			{
				WriteScriptFile(dest, data, append);
			});
		});

		Script::AddFunction("FileRead", []
		{
			const auto* filepath = Game::Scr_GetString(0);

			if (!ValidatePath("FileRead", filepath))
			{
				return;
			}

			const auto dest = BuildPath(filepath).string();

			// FileRead(path, offset, length[, separator]) returns a piece of the file: at most
			// length characters from offset on, cut after the last separator in them when the file
			// goes on. Script strings share 768 KiB of engine memory that many small strings split
			// up, so a whole 60 KB waypoint file may not find room there, but small pieces do.
			if (Game::Scr_GetNumParam() >= 3)
			{
				const auto offset = static_cast<std::size_t>(std::max(Game::Scr_GetInt(1), 0));
				const auto maxLength = static_cast<std::size_t>(std::clamp(Game::Scr_GetInt(2), 0, maxReadLength));
				const std::string separator = Game::Scr_GetNumParam() >= 4 ? Game::Scr_GetString(3) : "";

				// A file comes in hundreds of pieces: offset 0 reads it, the rest come from that copy
				static std::string pieceFile;
				static std::string pieceText;

				if (offset == 0 || pieceFile != dest)
				{
					Utils::FileWorker::Drain();
					pieceFile.clear();

					if (!Utils::IO::ReadFile(dest, &pieceText))
					{
						Logger::Error("FileRead: file '{}' not found!\n", dest);
						return;
					}

					pieceFile = dest;
				}

				Game::Scr_AddString(CutPiece(pieceText, offset, maxLength, separator).data());
				return;
			}

			Utils::FileWorker::Drain();

			std::string file;

			if (!Utils::IO::ReadFile(dest, &file))
			{
				Logger::Error("FileRead: file '{}' not found!\n", dest);
				return;
			}

			file = file.substr(0, maxReadLength);
			Game::Scr_AddString(file.data());
		});

		Script::AddFunction("FileExists", []
		{
			const auto* filepath = Game::Scr_GetString(0);

			if (!ValidatePath("FileExists", filepath))
			{
				return;
			}

			const auto dest = BuildPath(filepath);
			Utils::FileWorker::Drain();
			Game::Scr_AddBool(Utils::IO::FileExists(dest.string()));
		});

		Script::AddFunction("FileRemove", []
		{
			const auto* filepath = Game::Scr_GetString(0);

			if (!ValidatePath("FileRemove", filepath))
			{
				return;
			}

			const auto dest = BuildPath(filepath);
			Utils::FileWorker::Drain();
			Game::Scr_AddBool(Utils::IO::RemoveFile(dest.string()));
		});

		Script::AddFunction("FileRename", []
		{
			const auto* filepath = Game::Scr_GetString(0);
			const auto* destpath = Game::Scr_GetString(0);

			if (!ValidatePath("FileRename", filepath) || !ValidatePath("FileRename", destpath))
			{
				return;
			}

			const auto from = BuildPath(filepath);
			const auto to = BuildPath(destpath);
			Utils::FileWorker::Drain();

			std::error_code err;
			std::filesystem::rename(from, to, err);

			if (err.value())
			{
				Logger::Error("FileRename: failed to rename file! Error message: {}\n", err.message());
				Game::Scr_AddInt(-1);
				return;
			}

			Game::Scr_AddInt(1);
		});

		Script::AddFunction("FileCopy", []
		{
			const auto* filepath = Game::Scr_GetString(0);
			const auto* destpath = Game::Scr_GetString(0);

			if (!ValidatePath("FileCopy", filepath) || !ValidatePath("FileCopy", destpath))
			{
				return;
			}

			const auto from = BuildPath(filepath);
			const auto to = BuildPath(destpath);
			Utils::FileWorker::Drain();

			std::error_code err;
			std::filesystem::copy(from, to, err);

			if (err.value())
			{
				Logger::Error("FileCopy: failed to copy file! Error message: {}\n", err.message());
				Game::Scr_AddInt(-1);
				return;
			}

			Game::Scr_AddInt(1);
		});

		Script::AddFunction("ReadStream", GScr_ReadStream);

		Script::AddMethod("setanim", [](const Game::scr_entref_t entref)
		{
			auto* const ent = Script::Scr_GetPlayerEntity(entref);
			const int anim = Game::Scr_GetInt(0);

			ent->client->ps.weapState[0].weapAnim = anim;

			for (auto& hand : ent->client->ps.weapState)
			{
				hand.weaponDelay = 0;
				hand.weaponRestrictKickTime = 0;
				hand.weaponState = 0;
				hand.weaponTime = 0;
			}
		});

		Script::AddMethod("setAnimTime", [](const Game::scr_entref_t entref)
		{
			auto* const ent = Script::Scr_GetPlayerEntity(entref);
			const int time = Game::Scr_GetInt(0);

			for (auto& hand : ent->client->ps.weapState)
			{
				hand.weaponTime = time;
			}
		});
	}

	IO::IO()
	{
		openScriptIOFileHandle = nullptr;

		AddScriptFunctions();

		// Script files and the console log the file worker still holds go to disk before the
		// process ends.
		Scheduler::OnShutdown([]
		{
			Utils::FileWorker::Drain(std::chrono::seconds(10));
		});

		const bool isOpenFileIntact = Utils::Hook::Get<std::uintptr_t>(openFileEntry + 8) == Utils::Hook::Rebase(emptyBuiltin);
		const bool isCloseFileIntact = Utils::Hook::Get<std::uintptr_t>(closeFileEntry + 8) == Utils::Hook::Rebase(emptyBuiltin);

		if (!isOpenFileIntact || !isCloseFileIntact)
		{
			Logger::Error("io: the openfile and closefile entries do not read as expected, they stay the engine's\n");
		}
		else
		{
			Utils::Hook::Set<Game::BuiltinFunction>(openFileEntry + 8, GScr_OpenFile);
			Utils::Hook::Set<int>(openFileEntry + 16, 0);

			Utils::Hook::Set<Game::BuiltinFunction>(closeFileEntry + 8, GScr_CloseFile);
			Utils::Hook::Set<int>(closeFileEntry + 16, 0);
		}

		Events::OnVMShutdown([]
		{
			if (openScriptIOFileHandle)
			{
				std::fclose(openScriptIOFileHandle);
				openScriptIOFileHandle = nullptr;
			}
		});
	}
}
