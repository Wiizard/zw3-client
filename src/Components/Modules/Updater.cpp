#include "STDInclude.hpp"

#include "Updater.hpp"
#include "Command.hpp"
#include "Dvar.hpp"
#include "Dedicated.hpp"
#include "Events.hpp"
#include "LobbyScene.hpp"
#include "Logger.hpp"
#include "Menus.hpp"
#include "Scheduler.hpp"
#include "UIFeeder.hpp"
#include "UIScript.hpp"
#include "ZoneBuilder.hpp"
#include <fstream>

namespace Components
{
	constexpr auto* updateManifestUrl = "https://zw3.eu/dl/launcher/game_update.yaml";
	constexpr auto* websiteUrl = "https://zw3.eu";
	constexpr auto* launcherName = L"Zombie Warfare 3 Launcher";
	constexpr auto* launcherExe = L"zw3_launcher.exe";
	constexpr auto* launcherShortcut = L"Zombie Warfare 3 Launcher.lnk";
	constexpr auto* launcherRegistryKey = L"Software\\fwgclan\\Zombie Warfare 3 Launcher";
	constexpr auto* noChangelog = "No changelog was supplied for this update.";

	// The changelog list in popup_zw3_update.menu: one feeder row per line, about 400 wide at textScale 0.21
	constexpr float updateChangelogFeeder = 67.0f;
	constexpr std::size_t updateChangelogRowChars = 110;


	static std::string ReadCurrentVersion()
	{
		HMODULE module = nullptr;

		if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			reinterpret_cast<LPCWSTR>(&ReadCurrentVersion), &module))
		{
			return "";
		}

		wchar_t modulePath[MAX_PATH]{};
		const auto length = GetModuleFileNameW(module, modulePath, MAX_PATH);

		if (!length || length >= MAX_PATH)
		{
			return "";
		}

		const auto filePath = std::filesystem::path(modulePath).parent_path() / "zw3/core/ui_mp/common/zw3.inc";
		std::ifstream file(filePath);
		std::string line;

		if (!file)
		{
			Logger::Print("Could not read ZW3 version file\n");
			return "";
		}

		while (std::getline(file, line))
		{
			Utils::String::Trim(line);

			if (!line.starts_with("#define GAME_VERSION "))
			{
				continue;
			}

			const auto start = line.find('"');
			const auto end = line.find('"', start == std::string::npos ? start : start + 1);

			if (start == std::string::npos || end == std::string::npos)
			{
				break;
			}

			auto version = line.substr(start + 1, end - start - 1);

			if (version.starts_with("Version "))
			{
				version.erase(0, sizeof("Version ") - 1);
			}

			return version;
		}

		Logger::Print("Could not find ZW3 version\n");
		return "";
	}

	static const std::string& GetCurrentVersion()
	{
		static const std::string version = ReadCurrentVersion();
		return version;
	}


	struct UpdateVersion
	{
		int major;
		int minor;
		int patch;
	};

	struct UpdateManifest
	{
		std::string version;
		std::string changelog;
	};

	static Dvar::Var cl_updateAvailable;
	static Dvar::Var cl_updateVersion;
	static Dvar::Var cl_updateCurrentVersion;
	static Dvar::Var cl_updateChangelog;
	static Dvar::Var cl_updateStatus;
	static Dvar::Var cl_updatePopupDisabled;
	static Dvar::Var cl_updateLauncherFound;

	// Only touched on the main thread, where the menu reads it
	static std::vector<std::string> updateChangelogRows;

	static std::atomic_bool isUpdateCheckRunning = false;
	static bool isClientInitialized = false;
	static bool isStartupUpdateCheckComplete = false;

	static std::optional<UpdateVersion> TryParseVersion(const std::string& text)
	{
		UpdateVersion version{};
		char suffix = 0;

		if (std::sscanf(text.data(), "%d.%d.%d%c", &version.major, &version.minor, &version.patch, &suffix) != 3)
		{
			return std::nullopt;
		}

		return version;
	}

	static bool IsNewerVersion(const std::string& latest, const std::string& installed)
	{
		const auto latestVersion = TryParseVersion(latest);

		if (!latestVersion)
		{
			return false;
		}

		const auto installedVersion = TryParseVersion(installed);

		if (!installedVersion)
		{
			return true;
		}

		return std::tie(latestVersion->major, latestVersion->minor, latestVersion->patch)
			> std::tie(installedVersion->major, installedVersion->minor, installedVersion->patch);
	}

	// A list row is a single line, so the popup needs the changelog wrapped in advance
	static std::vector<std::string> WrapChangelog(const std::string& changelog)
	{
		std::vector<std::string> rows;
		std::istringstream stream(changelog);
		std::string line;

		while (std::getline(stream, line))
		{
			Utils::String::RTrim(line);

			while (line.size() > updateChangelogRowChars)
			{
				auto splitAt = line.rfind(' ', updateChangelogRowChars);

				// A break close to the start would leave a nearly empty row and may never shorten the line
				if (splitAt == std::string::npos || splitAt < updateChangelogRowChars / 2)
				{
					splitAt = updateChangelogRowChars;
				}

				rows.push_back(line.substr(0, splitAt));
				line.erase(0, splitAt);
				Utils::String::LTrim(line);
				line.insert(0, "  ");
			}

			rows.push_back(line);
		}

		return rows;
	}

	static unsigned int GetChangelogRowCount()
	{
		return static_cast<unsigned int>(updateChangelogRows.size());
	}

	static const char* GetChangelogRowText(const unsigned int index, const int column)
	{
		if (column != 0 || index >= updateChangelogRows.size())
		{
			return "";
		}

		return updateChangelogRows[index].data();
	}

	static std::optional<UpdateManifest> TryParseManifest(const std::string& yaml)
	{
		UpdateManifest manifest;
		std::istringstream stream(yaml);
		std::string line;
		bool isReadingNotes = false;

		while (std::getline(stream, line))
		{
			if (!line.empty() && line.back() == '\r')
			{
				line.pop_back();
			}

			if (!isReadingNotes && line.starts_with("version:"))
			{
				manifest.version = line.substr(8);
				Utils::String::Trim(manifest.version);

				const bool isQuoted = manifest.version.size() >= 2 && manifest.version.front() == '"' && manifest.version.back() == '"';

				if (isQuoted)
				{
					manifest.version = manifest.version.substr(1, manifest.version.size() - 2);
				}

				continue;
			}

			if (!isReadingNotes && line.starts_with("notes:"))
			{
				isReadingNotes = true;
				continue;
			}

			if (isReadingNotes)
			{
				if (line.starts_with("  "))
				{
					line.erase(0, 2);
				}

				manifest.changelog.append(line);
				manifest.changelog.push_back('\n');
			}
		}

		Utils::String::Trim(manifest.changelog);

		if (!TryParseVersion(manifest.version))
		{
			return std::nullopt;
		}

		if (manifest.changelog.empty())
		{
			manifest.changelog = noChangelog;
		}

		return manifest;
	}

	static void SetUpdateState(const bool isAvailable, const std::string& version, const std::string& changelog,
		const std::string& status, const bool isComplete = true)
	{
		const bool isRegistered = cl_updateAvailable.IsValid() && cl_updateVersion.IsValid() && cl_updateCurrentVersion.IsValid()
			&& cl_updateChangelog.IsValid() && cl_updateStatus.IsValid();

		if (!isRegistered)
		{
			return;
		}

		cl_updateAvailable.Set(isAvailable);
		cl_updateVersion.Set(version);
		cl_updateCurrentVersion.Set(GetCurrentVersion());
		cl_updateChangelog.Set(changelog);
		updateChangelogRows = WrapChangelog(changelog);
		cl_updateStatus.Set(status);
		isStartupUpdateCheckComplete = isComplete;
	}

	static std::optional<std::filesystem::path> TryFindLauncher();

	static bool OpenUpdatePopup()
	{
		// The popup tells the player whether the update button starts the launcher or opens the website
		cl_updateLauncherFound.Set(TryFindLauncher().has_value());

		if (!Game::Menus_OpenByName(Game::uiContext, "popup_zw3_update"))
		{
			return false;
		}

		// The list keeps its scroll position between openings
		UIFeeder::Select(updateChangelogFeeder, 0, true);
		return true;
	}

	static bool ShowStartupUpdatePopup()
	{
		// Initialization can pump frames before the saved config has finished.
		if (!isClientInitialized || !isStartupUpdateCheckComplete)
		{
			return false;
		}

		if (!cl_updateAvailable.Get<bool>() || cl_updatePopupDisabled.Get<bool>())
		{
			return true;
		}

		// End the startup prompt if the player has already started connecting.
		if (Game::CL_GetLocalClientConnectionState(0) >= Game::CA_CONNECTING)
		{
			return true;
		}

		if (LobbyScene::IsStartupLoading() || LobbyScene::IsCinematicActive() || LobbyScene::IsTransitionActive())
		{
			return false;
		}

		const auto* const context = Game::uiContext;
		if (!context || context->openMenuCount <= 0 || context->openMenuCount > static_cast<int>(ARRAYSIZE(context->menuStack)))
		{
			return false;
		}

		const auto* const top = context->menuStack[context->openMenuCount - 1];
		if (!top || !top->window.name)
		{
			return false;
		}

		if (_stricmp(top->window.name, "popup_zw3_update") == 0)
		{
			return true;
		}

		if (_stricmp(top->window.name, "main_text") != 0 && _stricmp(top->window.name, "pregame_loaderror") != 0)
		{
			return false;
		}

		return OpenUpdatePopup();
	}

	static void CheckForUpdate()
	{
		if (isUpdateCheckRunning.exchange(true))
		{
			return;
		}

		Scheduler::Once([]
		{
			SetUpdateState(false, "", "", "Checking for updates...", false);
		}, Scheduler::Pipeline::MAIN);

		const auto result = Utils::WebIO("ZW3", updateManifestUrl).SetTimeout(5000)->Get();

		if (result.empty())
		{
			Logger::Print("Could not fetch the ZW3 update manifest\n");

			Scheduler::Once([]
			{
				SetUpdateState(false, "", "", "Update check failed.");
				isUpdateCheckRunning = false;
			}, Scheduler::Pipeline::MAIN);

			return;
		}

		const auto manifest = TryParseManifest(result);

		if (!manifest)
		{
			Logger::Print("ZW3 update manifest is invalid\n");

			Scheduler::Once([]
			{
				SetUpdateState(false, "", "", "Update check failed.");
				isUpdateCheckRunning = false;
			}, Scheduler::Pipeline::MAIN);

			return;
		}

		const auto& currentVersion = GetCurrentVersion();

		if (!TryParseVersion(currentVersion))
		{
			Logger::Print("Could not determine the installed ZW3 version\n");

			Scheduler::Once([]
				{
					SetUpdateState(false, "", "", "Could not determine installed version.");
					isUpdateCheckRunning = false;
				}, Scheduler::Pipeline::MAIN);

			return;
		}

		const bool isAvailable = IsNewerVersion(manifest->version, currentVersion);

		Scheduler::Once([latest = *manifest, isAvailable]
		{
			std::string status = "Zombie Warfare 3 is up to date.";

			if (isAvailable)
			{
				status = std::format("Update available: v{}", latest.version);
			}

			SetUpdateState(isAvailable, latest.version, latest.changelog, status);
			isUpdateCheckRunning = false;
		}, Scheduler::Pipeline::MAIN);
	}

	static bool IsExistingFile(const std::filesystem::path& path)
	{
		std::error_code error;
		return std::filesystem::is_regular_file(path, error);
	}

	static std::optional<std::filesystem::path> TryGetShellFolder(const int folder)
	{
		wchar_t path[MAX_PATH]{};

		if (FAILED(SHGetFolderPathW(nullptr, folder, nullptr, SHGFP_TYPE_CURRENT, path)))
		{
			return std::nullopt;
		}

		return std::filesystem::path(path);
	}

	static std::optional<std::filesystem::path> TryGetEnvironmentFolder(const wchar_t* const variable)
	{
		wchar_t path[MAX_PATH]{};
		const auto length = GetEnvironmentVariableW(variable, path, MAX_PATH);

		if (!length || length >= MAX_PATH)
		{
			return std::nullopt;
		}

		return std::filesystem::path(path);
	}

	// The launcher installers store their target folder here: the MSI as "InstallDir", the NSIS setup as the default value.
	static std::optional<std::filesystem::path> TryReadLauncherInstallDir()
	{
		for (const wchar_t* const value : { L"InstallDir", L"" })
		{
			wchar_t path[MAX_PATH]{};
			DWORD size = sizeof(path);

			const auto result = RegGetValueW(HKEY_CURRENT_USER, launcherRegistryKey, value, RRF_RT_REG_SZ, nullptr, path, &size);

			if (result == ERROR_SUCCESS && path[0] != L'\0')
			{
				return std::filesystem::path(path);
			}
		}

		return std::nullopt;
	}

	static std::optional<std::filesystem::path> TryFindLauncher()
	{
		std::vector<std::filesystem::path> candidates;
		std::error_code error;

		// A portable launcher placed next to the game
		const auto gameDir = std::filesystem::current_path(error);

		if (!error)
		{
			for (const wchar_t* const name : { launcherExe, L"zw3-launcher.exe", L"Zombie Warfare 3 Launcher.exe" })
			{
				candidates.emplace_back(gameDir / name);
			}

			if (Utils::IsWineEnvironment())
			{
				candidates.emplace_back(gameDir / L"zw3-launcher");
			}
		}

		if (const auto installDir = TryReadLauncherInstallDir())
		{
			candidates.emplace_back(*installDir / launcherExe);
		}

		if (const auto localAppData = TryGetShellFolder(CSIDL_LOCAL_APPDATA))
		{
			candidates.emplace_back(*localAppData / launcherName / launcherExe);
			candidates.emplace_back(*localAppData / L"Programs" / launcherName / launcherExe);
		}

		for (const wchar_t* const variable : { L"ProgramW6432", L"ProgramFiles", L"ProgramFiles(x86)" })
		{
			if (const auto programFiles = TryGetEnvironmentFolder(variable))
			{
				candidates.emplace_back(*programFiles / launcherName / launcherExe);
			}
		}

		// Start Menu shortcuts cover installs into a custom folder
		for (const int folder : { CSIDL_COMMON_PROGRAMS, CSIDL_PROGRAMS })
		{
			if (const auto programs = TryGetShellFolder(folder))
			{
				candidates.emplace_back(*programs / launcherName / launcherShortcut);
				candidates.emplace_back(*programs / launcherShortcut);
			}
		}

		for (const auto& candidate : candidates)
		{
			if (IsExistingFile(candidate))
			{
				return candidate;
			}
		}

		return std::nullopt;
	}

	static bool TryStartLauncher(const std::filesystem::path& launcher)
	{
		// A shortcut brings its own working directory
		const bool isShortcut = _wcsicmp(launcher.extension().c_str(), L".lnk") == 0;
		const std::wstring directory = launcher.parent_path().wstring();

		SHELLEXECUTEINFOW info{};
		info.cbSize = sizeof(info);
		// The game quits right after this, so the launch must have finished by the time we return
		info.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
		info.lpVerb = L"open";
		info.lpFile = launcher.c_str();
		info.lpDirectory = isShortcut ? nullptr : directory.c_str();
		info.nShow = SW_SHOWNORMAL;

		if (!ShellExecuteExW(&info))
		{
			Logger::Print("updater: could not start {}, error {}\n", launcher.string(), GetLastError());
			return false;
		}

		return true;
	}

	Updater::Updater()
	{
		Menus::Add("ui_mp/popup_zw3_update.menu");
		UIFeeder::Add(updateChangelogFeeder, GetChangelogRowCount, GetChangelogRowText, [](unsigned int) {});
		Events::OnClientInit([] { isClientInitialized = true; });

		Events::OnDvarInit([]
		{
			cl_updateAvailable = Dvar::Register("cl_updateAvailable", false, Game::DVAR_INTERNAL, "Whether a ZW3 update is available");
			cl_updateVersion = Dvar::Register("cl_updateVersion", "", Game::DVAR_INTERNAL, "Latest available ZW3 version");
			cl_updateCurrentVersion = Dvar::Register("cl_updateCurrentVersion", GetCurrentVersion().c_str(), Game::DVAR_INTERNAL, "Installed ZW3 version");
			cl_updateChangelog = Dvar::Register("cl_updateChangelog", "", Game::DVAR_INTERNAL, "Changelog for the latest ZW3 update");
			cl_updateStatus = Dvar::Register("cl_updateStatus", "Checking for updates...", Game::DVAR_INTERNAL, "Readable ZW3 updater status");
			cl_updatePopupDisabled = Dvar::Register("cl_updatePopupDisabled", false, Game::DVAR_ARCHIVE, "Do not automatically show the ZW3 update popup at startup");
			cl_updateLauncherFound = Dvar::Register("cl_updateLauncherFound", false, Game::DVAR_INTERNAL, "Whether the ZW3 launcher is installed");

			Scheduler::Once(CheckForUpdate, Scheduler::Pipeline::ASYNC);
			if (!Dedicated::IsEnabled() && !ZoneBuilder::IsEnabled())
			{
				Scheduler::Schedule(ShowStartupUpdatePopup, Scheduler::Pipeline::MAIN);
			}
		});

		UIScript::Add("checkForUpdate", []([[maybe_unused]] const UIScript::Token& token)
		{
			Scheduler::Once(CheckForUpdate, Scheduler::Pipeline::ASYNC);
		});

		UIScript::Add("getAutoUpdate", []([[maybe_unused]] const UIScript::Token& token)
		{
			const auto launcher = TryFindLauncher();

			// Without a working launcher the player has to get it from the website
			if (!launcher || !TryStartLauncher(*launcher))
			{
				Utils::OpenUrl(websiteUrl);
				return;
			}

			Command::Execute("quit", false);
		});

		UIScript::Add("showUpdateDetails", []([[maybe_unused]] const UIScript::Token& token)
		{
			if (!cl_updateAvailable.Get<bool>())
			{
				return;
			}

			OpenUpdatePopup();
		});

		UIScript::Add("neverShowUpdatePopup", []([[maybe_unused]] const UIScript::Token& token)
		{
			cl_updatePopupDisabled.Set(true);
		});
	}
}
