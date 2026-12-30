#include "STDInclude.hpp"
#include "Utils/StutterDiagnostics.hpp"

#include <wincrypt.h>

#pragma warning(push)
#pragma warning(disable: 4100)
#include <proto/friends.pb.h>
#pragma warning(pop)

#include "Friends.hpp"
#include "Auth.hpp"
#include "Command.hpp"
#include "Dedicated.hpp"
#include "Discord.hpp"
#include "DiscordSocial.hpp"
#include "Events.hpp"
#include "FileSystem.hpp"
#include "Gamepad.hpp"
#include "Localization.hpp"
#include "Logger.hpp"
#include "Materials.hpp"
#include "Menus.hpp"
#include "Node.hpp"
#include "Party.hpp"
#include "Renderer.hpp"
#include "Scheduler.hpp"
#include "TextRenderer.hpp"
#include "Toast.hpp"
#include "UIFeeder.hpp"
#include "UIScript.hpp"
#include "ZWNet.hpp"
#include "Utils/OnlineResponse.hpp"
#include "Utils/SocialPresentation.hpp"

#include "Steam/Proxy.hpp"
#include "Steam/Interfaces/SteamUser.hpp"

namespace Components
{
	bool Friends::isLoggedOn = false;
	bool Friends::shouldSort = false;
	bool Friends::shouldUpdate = false;

	int Friends::initialState = 0;
	unsigned int Friends::currentFriend = 0;
	std::recursive_mutex Friends::mutex;
	std::vector<Friends::Friend> Friends::friendsList;

	Dvar::Var Friends::ui_streamFriendly;
	Dvar::Var Friends::cl_anonymous;
	Dvar::Var Friends::cl_notifyFriendState;

	constexpr std::uintptr_t Steam_ShowFriendsList_Thunk = 0x1402A4180;
	constexpr std::uintptr_t Steam_ShowFriendsList = 0x14024E1F0;

	constexpr std::uintptr_t CL_ClientIsInMyParty = 0x1400E1190;
	static const std::uint8_t clientIsInMyPartyEntry[] = { 0x40, 0x53, 0x48, 0x83, 0xEC, 0x20 };

	constexpr std::uintptr_t CG_Init_CG_ParseServerInfoCall = 0x1400D6684;
	constexpr std::uintptr_t CL_RestartCGame_CG_ParseServerInfoCall = 0x1400F4FC0;
	constexpr std::uintptr_t CG_ParseServerInfo = 0x1400E87A0;

	static Utils::Hook showFriendsListHook;
	static Utils::Hook clientInPartyHook;
	static Utils::Hook parseServerInfoHooks[2];

	constexpr int personaStateInvisible = 7;
	constexpr int friendFlagImmediate = 4;

	void Friends::SortIndividualList(std::vector<Friend>* list)
	{
		std::stable_sort(list->begin(), list->end(), [](const Friend& friend1, const Friend& friend2)
		{
			return friend1.cleanName.compare(friend2.cleanName) < 0;
		});
	}

	void Friends::SortList(bool force)
	{
		if (!force)
		{
			shouldSort = true;
			return;
		}

		std::lock_guard _(mutex);

		std::vector<Friend> connectedList;
		std::vector<Friend> playingList;
		std::vector<Friend> onlineList;
		std::vector<Friend> offlineList;

		for (const auto& entry : friendsList)
		{
			if (!entry.online)
			{
				offlineList.push_back(entry);
			}
			else if (!IsOnline(entry.lastTime))
			{
				onlineList.push_back(entry);
			}
			else if (entry.server.GetType() == Game::NA_BAD)
			{
				playingList.push_back(entry);
			}
			else
			{
				connectedList.push_back(entry);
			}
		}

		SortIndividualList(&connectedList);
		SortIndividualList(&playingList);
		SortIndividualList(&onlineList);
		SortIndividualList(&offlineList);

		friendsList.clear();
		friendsList.insert(friendsList.end(), connectedList.begin(), connectedList.end());
		friendsList.insert(friendsList.end(), playingList.begin(), playingList.end());
		friendsList.insert(friendsList.end(), onlineList.begin(), onlineList.end());
		friendsList.insert(friendsList.end(), offlineList.begin(), offlineList.end());
	}

	static std::string SocialIconText(const std::string& iconName, const std::string& value)
	{
		std::string text;
		text.push_back('^');
		text.push_back(1);
		text.push_back(0x34);
		text.push_back(0x34);
		text.push_back(static_cast<char>(iconName.size()));
		text.append(iconName);
		text.append(" ");
		text.append(value);
		return text;
	}

	static bool IsPublicGuid(const std::string& value)
	{
		return value.size() == 16 && std::ranges::all_of(value, [](const unsigned char character)
		{
			return std::isxdigit(character) != 0;
		});
	}

	static bool TryParseZombieRankValue(const std::string& data, const std::string_view field, int& value)
	{
		const auto fieldPosition = data.find(field);

		if (fieldPosition == std::string::npos)
		{
			return false;
		}

		auto valuePosition = fieldPosition + field.size();

		while (valuePosition < data.size() && (data[valuePosition] == ':' || data[valuePosition] == ' ' || data[valuePosition] == '\t'))
		{
			++valuePosition;
		}

		if (valuePosition >= data.size())
		{
			return false;
		}

		char* end = nullptr;
		const auto parsed = std::strtol(data.data() + valuePosition, &end, 10);

		if (end == data.data() + valuePosition)
		{
			return false;
		}

		value = static_cast<int>(parsed);
		return true;
	}

	static std::optional<std::pair<int, int>> ReadLocalZombieRank()
	{
		const Utils::StutterDiagnostics::Scope sample("rank_file_read", 1);
		const auto guid = std::format("{:016x}", Auth::GetKeyHash());
		const auto rankPath = std::filesystem::path("zw3") / "core" / "scriptdata" / ("rank_" + guid);

		std::string data;
		int storedLevel = 0;
		int prestige = 0;

		if (!Utils::IO::ReadFile(rankPath.string(), &data)
			|| !TryParseZombieRankValue(data, "level", storedLevel)
			|| !TryParseZombieRankValue(data, "prestige", prestige)
			|| storedLevel < 0 || storedLevel > 53 || !Utils::ValidSocialRank(storedLevel + 1, prestige))
		{
			return std::nullopt;
		}

		return std::pair{ storedLevel + 1, prestige };
	}

	constexpr auto socialApiBase = "https://backend.zw3.eu";
	constexpr auto socialUserAgent = "ZW3-ZWNET-Social/3.0.4";
	constexpr float socialFriendFeeder = 65.0f;
	constexpr float socialRequestFeeder = 66.0f;
	constexpr std::size_t maxSocialFriends = 512;
	constexpr std::size_t maxSocialRequests = 128;

	// Mirrors Discord's four user statuses. Invisible users read as Offline,
	// exactly as Discord shows them to their friends.
	enum class SocialPresence
	{
		Online,
		Idle,
		DoNotDisturb,
		Offline,
	};

	struct SocialFriend
	{
		std::string id;
		std::string guid;
		std::string discordId;
		std::string displayName;
		std::string status;
		std::string activityDetail;
		std::string zwnetPartyId;
		std::string avatarUrl;
		SocialPresence presence = SocialPresence::Offline;
		bool isPresenceFromDiscord = false;
		std::int64_t lastSeen = 0;
		bool hasServerLastSeen = false;
		bool isJoinable = false;
		bool online = false;
		bool isRankKnown = false;
		int rankLevel = 0;
		int rankPrestige = 0;
		// On the player's Discord friends list; only there when they aren't a ZW3
		// friend too.
		bool isDiscordFriend = false;
		bool isDiscordOnly = false;
		// Discord shows a Discord-only friend playing ZW3.
		bool isPlayingUnlisted = false;
	};

	struct IncomingFriendRequest
	{
		nlohmann::json requestId;
		std::string senderId;
		std::string guid;
		std::string displayName;
	};

	struct IncomingPartyInvite
	{
		std::string inviteId;
		std::string partyId;
		std::string createdAt;
		std::string senderName;
		int memberCount = 0;
		int maxMembers = 4;
	};

	static std::atomic_bool isSocialActive = false;
	static std::atomic_bool isSocialBusy = false;
	static std::atomic_bool isSocialRefreshBusy = false;
	static std::atomic_bool isPartyInvitePollBusy = false;
	static std::atomic_bool isSocialRosterCurrent = false;
	static std::atomic_bool hasLoadedSocialRoster = false;

	// Whether the social service accepts this player's session, learned from the
	// requests themselves. Unknown until the first one answers.
	enum class SocialAuth
	{
		Unknown,
		SignedIn,
		SignedOut,
	};

	static std::atomic<SocialAuth> socialAuth = SocialAuth::Unknown;

	// What the friends menu shows in place of its tabs (ui_social_auth).
	enum SocialAuthGate
	{
		SOCIAL_GATE_NONE = 0,
		SOCIAL_GATE_SIGNING_IN = 1,
		SOCIAL_GATE_SIGN_IN = 2,
		SOCIAL_GATE_LINK_ACCOUNT = 3,
	};

	// Only for older servers that omit last_seen_at. Guarded by socialMutex.
	static std::unordered_map<std::string, std::int64_t> socialLastSeen;
	static bool isSocialLastSeenLoaded = false;

	// The signed-in account's own avatar and rank. Guarded by socialMutex.
	static std::string socialOwnAvatarUrl;
	static std::optional<std::pair<int, int>> socialOwnRank;
	static bool isSocialLastSeenDirty = false;
	static std::int64_t socialLastSeenSavedAt = 0;
	constexpr auto socialLastSeenPath = "zw3/core/scriptdata/social_last_seen.json";

	// Only the UI scripts access the pending removal.
	static std::string pendingFriendRemovalDiscordId;

	static std::mutex socialMutex;
	static std::mutex socialErrorMutex;
	static std::string lastSocialError;
	static std::vector<SocialFriend> socialFriends;
	static std::vector<IncomingFriendRequest> incomingRequests;
	static std::unordered_set<std::string> pendingOutgoingFriends;
	static std::optional<IncomingPartyInvite> currentPartyInvite;
	static std::string lastHandledPartyInvite;
	static unsigned int currentSocialFriend = 0;

	// What the friends menu lists: the roster above plus Discord friends, after
	// the filter and search. currentSocialFriend is a row of this.
	enum SocialFilter
	{
		SOCIAL_FILTER_ALL,
		SOCIAL_FILTER_ZW3,
		SOCIAL_FILTER_DISCORD,
	};

	static std::vector<SocialFriend> socialShown;
	static std::vector<SocialFriend> discordRows;
	static unsigned int discordRowsRevision = 0;
	static int socialFilter = SOCIAL_FILTER_ALL;
	static std::string socialSearch;
	static int socialShownOnline = 0;

	// Discord friends (ui_social_discord). Unavailable without Discord's Social
	// SDK, and then the menu shows nothing about them.
	enum class DiscordLink
	{
		Unavailable,
		NotConnected,
		Waiting,
		Connected,
	};

	static std::atomic<DiscordLink> discordLink = DiscordLink::Unavailable;
	static unsigned int currentIncomingRequest = 0;

	static std::string SafeSocialText(const std::string& value, const std::size_t maxLength)
	{
		return TextRenderer::EncodeUtf8ForGame(value, maxLength);
	}

	static std::string ToLowerAscii(std::string value)
	{
		std::ranges::transform(value, value.begin(), [](const unsigned char character)
		{
			return static_cast<char>(std::tolower(character));
		});

		return value;
	}

	static std::string SocialJsonString(const nlohmann::json& object, const char* key)
	{
		if (!object.is_object() || !object.contains(key) || !object.at(key).is_string())
		{
			return {};
		}

		return object.at(key).get<std::string>();
	}

	static bool SocialJsonBool(const nlohmann::json& object, const char* key, const bool fallback = false)
	{
		if (!object.is_object() || !object.contains(key))
		{
			return fallback;
		}

		const auto& value = object.at(key);

		if (value.is_boolean())
		{
			return value.get<bool>();
		}

		if (value.is_number_integer())
		{
			return value.get<std::int64_t>() != 0;
		}

		if (value.is_number_unsigned())
		{
			return value.get<std::uint64_t>() != 0;
		}

		return fallback;
	}

	static bool TryReadSocialInteger(const nlohmann::json& object, const char* key, int& result)
	{
		if (!object.is_object() || !object.contains(key))
		{
			return false;
		}

		const auto& value = object.at(key);

		if (value.is_number_unsigned())
		{
			const auto parsed = value.get<std::uint64_t>();

			if (parsed > static_cast<std::uint64_t>(std::numeric_limits<int>::max()))
			{
				return false;
			}

			result = static_cast<int>(parsed);
			return true;
		}

		if (value.is_number_integer())
		{
			const auto parsed = value.get<std::int64_t>();

			if (parsed < std::numeric_limits<int>::min() || parsed > std::numeric_limits<int>::max())
			{
				return false;
			}

			result = static_cast<int>(parsed);
			return true;
		}

		if (!value.is_string())
		{
			return false;
		}

		const auto& text = value.get_ref<const std::string&>();

		if (text.empty() || text.size() > 12)
		{
			return false;
		}

		char* end = nullptr;
		const auto parsed = std::strtol(text.data(), &end, 10);

		if (end == text.data() || *end != '\0')
		{
			return false;
		}

		result = static_cast<int>(parsed);
		return true;
	}

	static bool TryReadSocialRankObject(const nlohmann::json& object, const bool isNested, int& level, int& prestige)
	{
		const char* levelKey = "rank_level";
		const char* prestigeKey = "rank_prestige";

		if (isNested)
		{
			levelKey = "level";
			prestigeKey = "prestige";
		}

		int parsedLevel = 0;
		int parsedPrestige = 0;
		const bool hasLevel = TryReadSocialInteger(object, levelKey, parsedLevel);
		const bool hasPrestige = TryReadSocialInteger(object, prestigeKey, parsedPrestige);

		if (!hasLevel || !hasPrestige)
		{
			return false;
		}

		if (!Utils::ValidSocialRank(parsedLevel, parsedPrestige))
		{
			return false;
		}

		level = parsedLevel;
		prestige = parsedPrestige;
		return true;
	}

	static bool TryReadSocialRank(const nlohmann::json& row, int& level, int& prestige)
	{
		if (!row.is_object())
		{
			return false;
		}

		if (TryReadSocialRankObject(row, false, level, prestige))
		{
			return true;
		}

		if (row.contains("rank") && row.at("rank").is_object() && TryReadSocialRankObject(row.at("rank"), true, level, prestige))
		{
			return true;
		}

		if (!row.contains("presence") || !row.at("presence").is_object())
		{
			return false;
		}

		const auto& presence = row.at("presence");

		if (TryReadSocialRankObject(presence, false, level, prestige))
		{
			return true;
		}

		return presence.contains("rank") && presence.at("rank").is_object() && TryReadSocialRankObject(presence.at("rank"), true, level, prestige);
	}

	static std::string SocialStatusText(std::string status)
	{
		return Utils::SocialActivityText(std::move(status));
	}
	static bool IsZwnetPartyId(const std::string& value);
	static std::string FirstSocialString(const nlohmann::json& object, std::initializer_list<const char*> keys);

	static std::optional<SocialPresence> ParseSocialPresence(std::string value)
	{
		value = ToLowerAscii(std::move(value));
		std::ranges::replace(value, '-', '_');
		std::ranges::replace(value, ' ', '_');

		if (value == "online" || value == "active")
		{
			return SocialPresence::Online;
		}

		if (value == "idle" || value == "away" || value == "afk")
		{
			return SocialPresence::Idle;
		}

		if (value == "dnd" || value == "do_not_disturb" || value == "donotdisturb" || value == "busy")
		{
			return SocialPresence::DoNotDisturb;
		}

		if (value == "offline" || value == "invisible")
		{
			return SocialPresence::Offline;
		}

		return std::nullopt;
	}

	// Discord status as relayed by the ZW3 backend. Several shapes are accepted so
	// the client keeps working while the backend field settles.
	static std::optional<SocialPresence> ReadDiscordPresence(const nlohmann::json& row)
	{
		for (const auto* key : { "discord_status", "discord_presence", "presence_status", "user_status" })
		{
			if (const auto parsed = ParseSocialPresence(SocialJsonString(row, key)))
			{
				return parsed;
			}
		}

		const auto readNested = [](const nlohmann::json& object) -> std::optional<SocialPresence>
		{
			if (!object.is_object())
			{
				return std::nullopt;
			}

			for (const auto* key : { "discord_status", "discord_presence", "presence_status", "user_status" })
			{
				if (const auto parsed = ParseSocialPresence(SocialJsonString(object, key)))
				{
					return parsed;
				}
			}

			if (object.contains("discord") && object.at("discord").is_object())
			{
				return ParseSocialPresence(SocialJsonString(object.at("discord"), "status"));
			}

			return std::nullopt;
		};

		if (row.contains("presence"))
		{
			if (const auto parsed = readNested(row.at("presence")))
			{
				return parsed;
			}
		}

		if (row.contains("discord") && row.at("discord").is_object())
		{
			return ParseSocialPresence(SocialJsonString(row.at("discord"), "status"));
		}

		return std::nullopt;
	}

	static std::int64_t ParseSocialTimestamp(const nlohmann::json& value)
	{
		std::int64_t seconds = 0;

		if (value.is_number_unsigned())
		{
			seconds = static_cast<std::int64_t>(std::min<std::uint64_t>(value.get<std::uint64_t>(), static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())));
		}
		else if (value.is_number_integer())
		{
			seconds = value.get<std::int64_t>();
		}
		else if (value.is_number_float())
		{
			seconds = static_cast<std::int64_t>(value.get<double>());
		}
		else if (value.is_string())
		{
			const auto& text = value.get_ref<const std::string&>();

			if (text.empty() || text.size() > 40)
			{
				return 0;
			}

			if (std::ranges::all_of(text, [](const unsigned char c) { return std::isdigit(c) != 0; }))
			{
				seconds = std::strtoll(text.data(), nullptr, 10);
			}
			else
			{
				// ISO 8601, read as UTC: 2026-11-23T20:40:00(.000)(Z|+00:00)
				std::tm parts{};
				if (std::sscanf(text.data(), "%4d-%2d-%2d%*c%2d:%2d:%2d", &parts.tm_year, &parts.tm_mon, &parts.tm_mday, &parts.tm_hour, &parts.tm_min, &parts.tm_sec) != 6)
				{
					return 0;
				}

				parts.tm_year -= 1900;
				parts.tm_mon -= 1;
				seconds = static_cast<std::int64_t>(_mkgmtime(&parts));
			}
		}

		// Milliseconds since the epoch.
		if (seconds > 100000000000)
		{
			seconds /= 1000;
		}

		return seconds > 0 ? seconds : 0;
	}

	static std::int64_t ReadLegacySocialLastSeen(const nlohmann::json& row)
	{
		std::int64_t latest = 0;

		const auto readFrom = [&latest](const nlohmann::json& object, const std::initializer_list<const char*> keys)
		{
			for (const auto* key : keys)
			{
				if (object.contains(key))
				{
					latest = std::max(latest, ParseSocialTimestamp(object.at(key)));
				}
			}
		};

		const auto readNested = [&](const nlohmann::json& object)
		{
			readFrom(object, { "last_seen", "last_seen_at", "last_online", "last_online_at", "last_active", "last_active_at", "last_played", "last_played_at", "last_match_at", "last_login_at", "offline_since" });
		};

		if (!row.is_object())
		{
			return 0;
		}

		readNested(row);

		for (const auto* key : { "presence", "profile", "player", "stats", "user" })
		{
			if (row.contains(key) && row.at(key).is_object())
			{
				readNested(row.at(key));
			}
		}

		// Legacy approximation only. A row's updated_at can refer to the friendship.
		if (row.contains("presence") && row.at("presence").is_object())
		{
			readFrom(row.at("presence"), { "updated_at" });
		}

		// A clock ahead of ours must not read as "in the future".
		return std::min(latest, static_cast<std::int64_t>(std::time(nullptr)));
	}

	static void ReadSocialLastSeen(SocialFriend& user, const nlohmann::json& row)
	{
		// An explicit null withholds the time. Never reconstruct it from other fields.
		const auto field = row.find("last_seen_at");
		user.hasServerLastSeen = field != row.end();
		user.lastSeen = user.hasServerLastSeen
			? std::min(ParseSocialTimestamp(*field), static_cast<std::int64_t>(std::time(nullptr)))
			: ReadLegacySocialLastSeen(row);
	}

	// " · " drawn through the Unicode text renderer, with a plain fallback.
	static const std::string& SocialSeparator()
	{
		static const std::string separator = []
		{
			const auto dot = TextRenderer::EncodeUtf8ForGame("\xC2\xB7", 4);
			return dot.empty() ? std::string("  -  ") : " " + dot + " ";
		}();
		return separator;
	}

	// "IN LOBBY" -> "In lobby", for the card's second line.
	static std::string SocialSentenceCase(std::string text)
	{
		bool isFirst = true;
		for (auto& character : text)
		{
			const auto c = static_cast<unsigned char>(character);
			if (std::isalpha(c))
			{
				character = static_cast<char>(isFirst ? std::toupper(c) : std::tolower(c));
				isFirst = false;
			}
		}
		return text;
	}

	// The part of a friend's activity after the state: map, round and party size.
	static std::string ReadSocialActivityDetail(const nlohmann::json& row)
	{
		const nlohmann::json* sources[2] = { &row, nullptr };

		if (row.contains("presence") && row.at("presence").is_object())
		{
			sources[1] = &row.at("presence");
		}

		std::string mapName;
		int roundNumber = 0;
		int partySize = 0;
		int partyMax = 0;

		for (const auto* source : sources)
		{
			if (!source)
			{
				continue;
			}

			if (mapName.empty())
			{
				mapName = FirstSocialString(*source, { "map_display_name", "map_name", "mapname", "map" });
			}

			if (roundNumber <= 0)
			{
				TryReadSocialInteger(*source, "round", roundNumber);
			}

			if (partySize <= 0 && !TryReadSocialInteger(*source, "party_size", partySize))
			{
				TryReadSocialInteger(*source, "member_count", partySize);
			}

			if (partyMax <= 0 && !TryReadSocialInteger(*source, "party_max", partyMax))
			{
				TryReadSocialInteger(*source, "max_members", partyMax);
			}
		}

		std::vector<std::string> parts;

		if (!mapName.empty())
		{
			parts.emplace_back(SafeSocialText(TextRenderer::StripColors(mapName), 32));
		}

		if (roundNumber > 0 && roundNumber < 10000)
		{
			parts.emplace_back(std::format("Round {}", roundNumber));
		}

		if (partySize > 0 && partySize <= 64)
		{
			parts.emplace_back(partyMax >= partySize && partyMax <= 64 ? std::format("{}/{}", partySize, partyMax) : std::format("{} in party", partySize));
		}

		std::string detail;

		for (const auto& part : parts)
		{
			if (part.empty())
			{
				continue;
			}

			if (!detail.empty())
			{
				detail += SocialSeparator();
			}

			detail += part;
		}

		return detail;
	}

	static std::string FormatSocialAgo(const std::int64_t lastSeen)
	{
		const auto elapsed = static_cast<std::int64_t>(std::time(nullptr)) - lastSeen;

		if (elapsed < 60)
		{
			return "just now";
		}

		if (elapsed < 3600)
		{
			return std::format("{}m ago", elapsed / 60);
		}

		if (elapsed < 86400)
		{
			return std::format("{}h ago", elapsed / 3600);
		}

		if (elapsed < 86400 * 30)
		{
			return std::format("{}d ago", elapsed / 86400);
		}

		return std::format("{}mo ago", elapsed / (86400 * 30));
	}

	static std::string FormatSocialLastSeen(const std::int64_t lastSeen)
	{
		return lastSeen <= 0 ? std::string{} : "Last online " + FormatSocialAgo(lastSeen);
	}

	// Local date and time for the detail panel: "Today, 17:20", "Yesterday,
	// 17:20", "28 Dec, 17:20", or "28 Dec 2025" for another year.
	static std::string FormatSocialDate(const std::int64_t when)
	{
		static constexpr const char* months[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };

		const auto toLocal = [](const std::int64_t seconds)
		{
			const auto value = static_cast<std::time_t>(seconds);
			std::tm parts{};
			localtime_s(&parts, &value);
			return parts;
		};

		const auto now = static_cast<std::int64_t>(std::time(nullptr));
		const auto then = toLocal(when);
		const auto today = toLocal(now);
		const auto yesterday = toLocal(now - 86400);

		if (then.tm_year == today.tm_year && then.tm_yday == today.tm_yday)
		{
			return std::format("Today, {:02}:{:02}", then.tm_hour, then.tm_min);
		}

		if (then.tm_year == yesterday.tm_year && then.tm_yday == yesterday.tm_yday)
		{
			return std::format("Yesterday, {:02}:{:02}", then.tm_hour, then.tm_min);
		}

		const auto* const month = months[std::clamp(then.tm_mon, 0, 11)];

		if (then.tm_year == today.tm_year)
		{
			return std::format("{} {}, {:02}:{:02}", then.tm_mday, month, then.tm_hour, then.tm_min);
		}

		return std::format("{} {} {}", then.tm_mday, month, then.tm_year + 1900);
	}

	static std::string SocialLastOnlineText(const SocialFriend& user)
	{
		if (user.hasServerLastSeen && user.lastSeen == 0)
		{
			return {};
		}

		return user.online ? std::string("Now") : user.lastSeen > 0 ? FormatSocialDate(user.lastSeen) : std::string("Not seen yet");
	}

	static const char* SocialPresenceName(const SocialPresence presence)
	{
		switch (presence)
		{
		case SocialPresence::Online: return "Online";
		case SocialPresence::Idle: return "Idle";
		case SocialPresence::DoNotDisturb: return "Do not disturb";
		default: return "Offline";
		}
	}

	// A colored status dot drawn through the Unicode text renderer, Discord style:
	// green online, amber idle, red do not disturb, hollow offline.
	static const std::string& SocialPresenceDot(const SocialPresence presence)
	{
		static const std::string filled = TextRenderer::EncodeUtf8ForGame("\xE2\x97\x8F", 4);
		static const std::string hollow = TextRenderer::EncodeUtf8ForGame("\xE2\x97\x8B", 4);
		static const std::string online = "^2" + (filled.empty() ? std::string("o") : filled);
		static const std::string idle = "^3" + (filled.empty() ? std::string("o") : filled);
		static const std::string busy = "^1" + (filled.empty() ? std::string("o") : filled);
		static const std::string offline = "^7" + (hollow.empty() ? std::string("-") : hollow);

		switch (presence)
		{
		case SocialPresence::Online: return online;
		case SocialPresence::Idle: return idle;
		case SocialPresence::DoNotDisturb: return busy;
		default: return offline;
		}
	}

	static bool IsSocialFriendVisible(const SocialFriend& user)
	{
		return user.online || user.presence != SocialPresence::Offline;
	}

	// Roster groups, best first: joinable, in a lobby or match, online in ZW3,
	// idle in ZW3, do not disturb in ZW3, on Discord but not in ZW3, offline.
	static int SocialFriendGroup(const SocialFriend& user)
	{
		if (user.isPlayingUnlisted)
		{
			return 2;
		}

		if (!user.online)
		{
			return user.presence != SocialPresence::Offline ? 5 : 6;
		}

		if (user.isJoinable)
		{
			return 0;
		}

		if (user.status != "ONLINE")
		{
			return 1;
		}

		switch (user.presence)
		{
		case SocialPresence::Idle: return 3;
		case SocialPresence::DoNotDisturb: return 4;
		default: return 2;
		}
	}

	// The card's second line: what the friend is doing right now. The status
	// dot already says online, idle or do not disturb, so this never repeats it.
	static std::string SocialActivityLine(const SocialFriend& user)
	{
		if (user.isDiscordOnly)
		{
			if (user.isPlayingUnlisted)
			{
				return user.activityDetail.empty() ? std::string("In ZW3") : user.activityDetail;
			}

			return SocialPresenceName(user.presence);
		}

		if (!user.online)
		{
			if (user.status == "UNAVAILABLE")
			{
				return "Status unavailable";
			}

			if (user.presence != SocialPresence::Offline)
			{
				return user.lastSeen > 0 ? "On Discord" + SocialSeparator() + FormatSocialLastSeen(user.lastSeen) : std::string("On Discord");
			}

			return user.lastSeen > 0 ? FormatSocialLastSeen(user.lastSeen) : std::string("Offline");
		}

		std::string line;

		if (user.isJoinable)
		{
			line = "^2Joinable^7" + SocialSeparator() + SocialSentenceCase(user.status);
		}
		else if (user.status == "ONLINE")
		{
			line = "In menus";
		}
		else
		{
			line = "^3" + SocialSentenceCase(user.status) + "^7";
		}

		if (!user.activityDetail.empty())
		{
			line += SocialSeparator() + user.activityDetail;
		}

		return line;
	}

	// The detail panel's "Playing" value, or empty when they aren't in ZW3.
	static std::string SocialPlayingText(const SocialFriend& user)
	{
		if (!user.online)
		{
			return {};
		}

		const auto state = user.status == "ONLINE" ? std::string("In menus") : SocialSentenceCase(user.status);

		if (user.activityDetail.empty())
		{
			return state;
		}

		// "In game" adds nothing once the map is known.
		return user.status == "IN GAME" ? user.activityDetail : state + SocialSeparator() + user.activityDetail;
	}

	static bool SocialFriendComesFirst(const SocialFriend& left, const SocialFriend& right)
	{
		const int leftGroup = SocialFriendGroup(left);
		const int rightGroup = SocialFriendGroup(right);
		if (leftGroup != rightGroup)
		{
			return leftGroup < rightGroup;
		}

		// Color codes would otherwise sort every colored name before the plain ones.
		const auto leftName = TextRenderer::StripColors(left.displayName);
		const auto rightName = TextRenderer::StripColors(right.displayName);
		const int byName = _stricmp(leftName.c_str(), rightName.c_str());
		return byName == 0 ? left.id < right.id : byName < 0;
	}

	static std::string NormalizeAvatarUrl(std::string url);

	static void RefreshDiscordRows()
	{
		const auto revision = DiscordSocial::GetRevision();

		if (revision == discordRowsRevision)
		{
			return;
		}

		discordRowsRevision = revision;
		discordRows.clear();

		for (const auto& entry : DiscordSocial::GetFriends())
		{
			SocialFriend user;
			user.id = "discord:" + entry.id;
			user.discordId = entry.id;
			user.displayName = SafeSocialText(TextRenderer::StripColors(entry.name), 48);
			user.activityDetail = SafeSocialText(TextRenderer::StripColors(entry.activity), 64);
			user.avatarUrl = NormalizeAvatarUrl(entry.avatarUrl);
			user.isPresenceFromDiscord = true;
			user.isDiscordFriend = true;
			user.isDiscordOnly = true;
			user.isPlayingUnlisted = entry.isInZW3;

			switch (entry.presence)
			{
			case 0: user.presence = SocialPresence::Online; break;
			case 1: user.presence = SocialPresence::Idle; break;
			case 2: user.presence = SocialPresence::DoNotDisturb; break;
			default: user.presence = SocialPresence::Offline; break;
			}

			if (user.displayName.empty())
			{
				user.displayName = "Discord user";
			}

			discordRows.emplace_back(std::move(user));
		}
	}

	static bool IsSocialSearchMatch(const SocialFriend& user, const std::string& search)
	{
		return search.empty() || ToLowerAscii(TextRenderer::StripColors(user.displayName)).find(search) != std::string::npos;
	}

	// Call with socialMutex held after the roster, the Discord friends, the
	// filter or the search changed. Keeps the same friend selected.
	static void RebuildSocialShown()
	{
		RefreshDiscordRows();

		const auto selectedId = currentSocialFriend < socialShown.size() ? socialShown[currentSocialFriend].id : std::string{};
		auto everyone = socialFriends;
		std::unordered_map<std::string, std::size_t> byDiscordId;

		for (std::size_t index = 0; index < everyone.size(); ++index)
		{
			if (!everyone[index].discordId.empty())
			{
				byDiscordId.emplace(everyone[index].discordId, index);
			}
		}

		// Someone who is a friend in both places is one row, with their ZW3 details.
		for (const auto& row : discordRows)
		{
			const auto known = byDiscordId.find(row.discordId);

			if (known == byDiscordId.end())
			{
				everyone.push_back(row);
				continue;
			}

			auto& user = everyone[known->second];
			user.isDiscordFriend = true;

			if (user.avatarUrl.empty())
			{
				user.avatarUrl = row.avatarUrl;
			}

			// Discord itself is fresher than what the backend relays.
			if (!user.online || row.presence != SocialPresence::Offline)
			{
				user.presence = row.presence;
			}
		}

		socialShownOnline = static_cast<int>(std::ranges::count_if(everyone, IsSocialFriendVisible));

		const auto search = ToLowerAscii(socialSearch);

		std::erase_if(everyone, [&search](const SocialFriend& user)
		{
			if (!IsSocialSearchMatch(user, search))
			{
				return true;
			}

			switch (socialFilter)
			{
			case SOCIAL_FILTER_ZW3:
				return user.isDiscordOnly;
			case SOCIAL_FILTER_DISCORD:
				return !user.isDiscordFriend;
			default:
				// Offline Discord friends would bury the list; a search still finds them.
				return user.isDiscordOnly && search.empty() && !IsSocialFriendVisible(user);
			}
		});

		std::ranges::sort(everyone, SocialFriendComesFirst);
		socialShown = std::move(everyone);

		const auto selected = std::ranges::find_if(socialShown, [&selectedId](const SocialFriend& user) { return user.id == selectedId; });
		currentSocialFriend = selected == socialShown.end() ? 0 : static_cast<unsigned int>(std::distance(socialShown.begin(), selected));
	}

	static void SyncSocialListCursor(const float feeder, const unsigned int index)
	{
		const auto* menu = Game::Menus_FindByName(Game::uiContext, "popup_friends");
		if (!menu || !menu->items)
		{
			return;
		}

		for (int i = 0; i < menu->itemCount; ++i)
		{
			auto* item = menu->items[i];
			if (!item || item->special != feeder || item->cursorPos[0] == static_cast<int>(index))
			{
				continue;
			}

			item->cursorPos[0] = static_cast<int>(index);
			auto* list = Game::Item_GetListBoxDef(item);
			if (list && list->elementHeight > 0.0f)
			{
				const int rows = std::max(1, static_cast<int>(item->window.rect.h / list->elementHeight));
				const int row = static_cast<int>(index);
				list->startPos[0] = std::clamp(list->startPos[0], std::max(0, row - rows + 1), row);
			}
			return;
		}
	}

	// ---- Avatars -----------------------------------------------------------
	// Downloaded off the main thread, kept on disk so they show when Discord or
	// the network is away, and turned into menu materials on the main thread.
	enum class SocialAvatarState
	{
		Loading,
		Loaded,
		Ready,
		Failed,
	};

	struct SocialAvatar
	{
		SocialAvatarState state = SocialAvatarState::Loading;
		std::string iwiData;
		std::string materialName;
		std::chrono::steady_clock::time_point retryAt;
	};

	static std::mutex socialAvatarMutex;
	static std::unordered_map<std::string, SocialAvatar> socialAvatars;

	static std::string SocialAvatarKey(const std::string& url)
	{
		// FNV-1a: only names a cache file and a material.
		std::uint64_t hash = 14695981039346656037ull;

		for (const auto character : url)
		{
			hash ^= static_cast<unsigned char>(character);
			hash *= 1099511628211ull;
		}

		return std::format("{:016x}", hash);
	}

	static std::filesystem::path SocialAvatarDirectory()
	{
		return FileSystem::GetAppdataPath() / "avatars";
	}

	// Accepts only the hosts ZW3 profiles use, and asks Discord for a size and
	// format the image decoder reads.
	static std::string NormalizeAvatarUrl(std::string url)
	{
		static constexpr const char* hosts[] = { "https://cdn.discordapp.com/", "https://media.discordapp.net/", "https://stats.zw3.eu/", "https://backend.zw3.eu/" };

		const bool isAllowed = std::ranges::any_of(hosts, [&url](const char* host) { return url.starts_with(host); });

		if (!isAllowed || url.size() > 256 || !std::ranges::all_of(url, [](const unsigned char c) { return c > 32 && c < 127; }))
		{
			return {};
		}

		if (url.starts_with(hosts[0]) || url.starts_with(hosts[1]))
		{
			url = url.substr(0, url.find('?'));

			for (const auto* extension : { ".webp", ".gif", ".jpg", ".jpeg" })
			{
				if (url.ends_with(extension))
				{
					url.resize(url.size() - std::strlen(extension));
					url += ".png";
					break;
				}
			}

			if (url.find("/embed/") == std::string::npos)
			{
				url += "?size=128";
			}
		}

		return url;
	}

	static std::string ReadSocialAvatarUrl(const nlohmann::json& row, const std::string& discordId)
	{
		const auto readFrom = [&discordId](const nlohmann::json& object) -> std::string
		{
			if (!object.is_object())
			{
				return {};
			}

			for (const auto* key : { "discord_avatar_url", "avatar_url", "discord_avatar", "avatar", "avatar_hash", "profile_picture", "image" })
			{
				const auto value = SocialJsonString(object, key);

				if (value.starts_with("https://"))
				{
					if (auto url = NormalizeAvatarUrl(value); !url.empty())
					{
						return url;
					}
				}
				else if (!discordId.empty() && value.size() >= 32 && value.size() <= 64
					&& std::ranges::all_of(value, [](const unsigned char c) { return std::isalnum(c) != 0 || c == '_'; }))
				{
					return std::format("https://cdn.discordapp.com/avatars/{}/{}.png?size=128", discordId, value);
				}
			}

			return {};
		};

		if (auto url = readFrom(row); !url.empty())
		{
			return url;
		}

		if (row.is_object())
		{
			for (const auto* key : { "discord", "profile", "player", "user" })
			{
				if (row.contains(key))
				{
					if (auto url = readFrom(row.at(key)); !url.empty())
					{
						return url;
					}
				}
			}
		}

		return {};
	}

	static void LoadSocialAvatar(const std::string& url)
	{
		const auto path = (SocialAvatarDirectory() / (SocialAvatarKey(url) + ".iwi")).string();
		auto iwiData = Utils::IO::ReadFile(path);

		if (iwiData.empty())
		{
			bool isDownloaded = false;
			const std::string image = Utils::WebIO(socialUserAgent).SetTimeout(5000)->Get(url, &isDownloaded);

			if (isDownloaded && !image.empty() && image.size() <= 2 * 1024 * 1024)
			{
				iwiData = Materials::ConvertNewsImageBytesToIwi(image);
			}

			if (!iwiData.empty())
			{
				Utils::IO::CreateDir(SocialAvatarDirectory().string());
				Utils::IO::WriteFile(path, iwiData);
			}
		}

		std::lock_guard _(socialAvatarMutex);
		auto& avatar = socialAvatars[url];

		if (iwiData.empty())
		{
			avatar.state = SocialAvatarState::Failed;
			avatar.retryAt = std::chrono::steady_clock::now() + 5min;
			return;
		}

		avatar.iwiData = std::move(iwiData);
		avatar.state = SocialAvatarState::Loaded;
	}

	// Main thread. The material to draw, or empty while the menu should show the
	// player's initial instead.
	static std::string SocialAvatarMaterial(const std::string& url)
	{
		if (url.empty())
		{
			return {};
		}

		std::lock_guard _(socialAvatarMutex);

		// Scrolling through a very long Discord list must not use up the engine's
		// materials; the rest show their initial.
		constexpr std::size_t maxSocialAvatars = 256;

		if (socialAvatars.size() >= maxSocialAvatars && !socialAvatars.contains(url))
		{
			return {};
		}

		const auto [entry, isNew] = socialAvatars.try_emplace(url);
		auto& avatar = entry->second;

		if (isNew || (avatar.state == SocialAvatarState::Failed && std::chrono::steady_clock::now() >= avatar.retryAt))
		{
			avatar.state = SocialAvatarState::Loading;

			Scheduler::Once([url]
			{
				if (!isSocialActive)
				{
					return;
				}

				try
				{
					LoadSocialAvatar(url);
				}
				catch (const std::exception&)
				{
					std::lock_guard lock(socialAvatarMutex);
					socialAvatars[url].state = SocialAvatarState::Failed;
					socialAvatars[url].retryAt = std::chrono::steady_clock::now() + 5min;
				}
			}, Scheduler::Pipeline::ASYNC);

			return {};
		}

		// A renderer restart drops runtime materials; build it again from memory.
		if (avatar.state == SocialAvatarState::Ready && !Materials::GetRuntimeMaterial(avatar.materialName))
		{
			avatar.state = SocialAvatarState::Loaded;
		}

		if (avatar.state == SocialAvatarState::Loaded)
		{
			// A fresh name each time, so a lookup the engine made while the old one
			// was gone can't stick.
			static unsigned int buildCount = 0;
			const auto name = std::format("zw3_avatar_{}_{}", SocialAvatarKey(url), ++buildCount);
			auto* const material = Materials::CreateNewsMaterialFromIwiBytes(name, avatar.iwiData);

			if (!material || !Materials::IsValid(material))
			{
				avatar.state = SocialAvatarState::Failed;
				avatar.retryAt = std::chrono::steady_clock::now() + 5min;
				return {};
			}

			avatar.materialName = name;
			avatar.state = SocialAvatarState::Ready;
		}

		return avatar.state == SocialAvatarState::Ready ? avatar.materialName : std::string{};
	}

	// ---- Portrait tiles ----------------------------------------------------
	// An avatar, or the player's initial on a color that stays theirs.
	static std::string SocialInitial(const std::string& name)
	{
		for (const auto character : TextRenderer::StripColors(name))
		{
			const auto c = static_cast<unsigned char>(character);

			if (c < 128 && std::isalnum(c))
			{
				return std::string(1, static_cast<char>(std::toupper(c)));
			}
		}

		return "?";
	}

	static void PublishSocialTile(const std::string& prefix, const std::string& name, const std::string& id, const std::string& avatarUrl)
	{
		static constexpr float colors[][3] =
		{
			{ .48f, .29f, .23f },
			{ .25f, .42f, .34f },
			{ .27f, .35f, .55f },
			{ .45f, .27f, .42f },
			{ .42f, .37f, .20f },
			{ .22f, .42f, .47f },
		};

		std::uint32_t hash = 2166136261u;

		for (const auto character : id.empty() ? name : id)
		{
			hash = (hash ^ static_cast<unsigned char>(character)) * 16777619u;
		}

		const auto& color = colors[(hash >> 8) % std::size(colors)];

		Dvar::Var(prefix + "_initial").Set(name.empty() ? std::string{} : SocialInitial(name));
		Dvar::Var(prefix + "_avatar").Set(name.empty() ? std::string{} : SocialAvatarMaterial(avatarUrl));
		Dvar::Var(prefix + "_r").Set(color[0]);
		Dvar::Var(prefix + "_g").Set(color[1]);
		Dvar::Var(prefix + "_b").Set(color[2]);
	}

	// The engine keeps dvar name pointers, so built names live here for good.
	static const char* KeepDvarName(std::string name)
	{
		static std::deque<std::string> names;
		return names.emplace_back(std::move(name)).data();
	}

	static std::vector<const char*> socialAvatarDvars;

	static void RegisterSocialTile(const std::string& prefix)
	{
		socialAvatarDvars.push_back(KeepDvarName(prefix + "_avatar"));
		Dvar::Register(KeepDvarName(prefix + "_initial"), "", Game::DVAR_NONE, "Friends menu portrait letter");
		Dvar::Register(KeepDvarName(prefix + "_avatar"), "", Game::DVAR_NONE, "Friends menu portrait material, empty to show the letter");
		Dvar::Register(KeepDvarName(prefix + "_r"), 0.3f, 0.0f, 1.0f, Game::DVAR_NONE, "Friends menu portrait color, red");
		Dvar::Register(KeepDvarName(prefix + "_g"), 0.3f, 0.0f, 1.0f, Game::DVAR_NONE, "Friends menu portrait color, green");
		Dvar::Register(KeepDvarName(prefix + "_b"), 0.3f, 0.0f, 1.0f, Game::DVAR_NONE, "Friends menu portrait color, blue");
	}

	// The friends card list: a window of socialVisibleRows rows over the roster
	// with Online and Offline section headers, published as one dvar per field
	// per row (ui_social_row<N>_<field>).
	constexpr int socialVisibleRows = 6;

	constexpr int socialPartySlots = 4;

	static std::string SocialRowDvar(const int row, const char* field)
	{
		return std::format("ui_social_row{}_{}", row, field);
	}

	struct SocialListEntry
	{
		bool isHeader = false;
		std::string header;
		unsigned int friendIndex = 0;
	};

	// Guarded by socialMutex.
	static unsigned int socialListOffset = 0;
	static bool isSocialListFollowingSelection = true;

	// The scrollbar is a column of small fixed pieces, because this menu can't
	// move an item smoothly. The menu draws the ones the handle covers.
	constexpr int socialScrollPieces = 28;
	constexpr float socialScrollPieceHeight = 8.0f;
	static int socialScrollHandleTop = 0;
	static int socialScrollHandleSize = socialScrollPieces;

	static int SocialPresenceId(const SocialPresence presence)
	{
		switch (presence)
		{
		case SocialPresence::Online: return 0;
		case SocialPresence::Idle: return 1;
		case SocialPresence::DoNotDisturb: return 2;
		default: return 3;
		}
	}

	static std::string SocialPrestigeIcon(const SocialFriend& user)
	{
		if (!user.isRankKnown)
		{
			return "skullicon";
		}

		return user.rankPrestige < 8 ? std::format("prestige_{}", user.rankPrestige + 1) : std::string("skullicon");
	}

	static int SocialSection(const SocialFriend& user)
	{
		const int group = SocialFriendGroup(user);
		return group < 5 ? 0 : group - 4;
	}

	// The list is already sorted by section.
	static std::vector<SocialListEntry> BuildSocialEntries()
	{
		static constexpr const char* titles[] = { "PLAYING ZW3", "ONLINE ON DISCORD", "OFFLINE" };

		std::vector<SocialListEntry> entries;
		int counts[std::size(titles)]{};
		int section = -1;

		for (const auto& user : socialShown)
		{
			++counts[SocialSection(user)];
		}

		for (unsigned int index = 0; index < socialShown.size(); ++index)
		{
			if (const int next = SocialSection(socialShown[index]); next != section)
			{
				section = next;
				entries.push_back({ true, std::format("{}{}{}", titles[section], SocialSeparator(), counts[section]), 0 });
			}

			entries.push_back({ false, {}, index });
		}

		return entries;
	}

	// Keeps the selected card (and its section header when it starts the window)
	// in view while the selection moves, and clamps the window otherwise.
	static void UpdateSocialListWindow(const std::vector<SocialListEntry>& entries)
	{
		const auto rows = static_cast<unsigned int>(socialVisibleRows);
		const auto size = static_cast<unsigned int>(entries.size());
		const unsigned int maxOffset = size > rows ? size - rows : 0;

		if (isSocialListFollowingSelection)
		{
			const auto selected = std::ranges::find_if(entries, [](const SocialListEntry& entry) { return !entry.isHeader && entry.friendIndex == currentSocialFriend; });
			if (selected != entries.end())
			{
				auto position = static_cast<unsigned int>(std::distance(entries.begin(), selected));
				if (position > 0 && entries[position - 1].isHeader)
				{
					--position;
				}

				const auto selectedRow = static_cast<unsigned int>(std::distance(entries.begin(), selected));
				if (position < socialListOffset)
				{
					socialListOffset = position;
				}
				else if (selectedRow >= socialListOffset + rows)
				{
					socialListOffset = selectedRow - rows + 1;
				}
			}
		}

		socialListOffset = std::min(socialListOffset, maxOffset);
	}

	// Call on the main thread with socialMutex held.
	static void PublishSocialRows(const bool isCurrent)
	{
		const auto entries = BuildSocialEntries();
		UpdateSocialListWindow(entries);

		for (int row = 0; row < socialVisibleRows; ++row)
		{
			const auto position = socialListOffset + static_cast<unsigned int>(row);
			int type = 0;
			int presence = 3;
			bool isSelected = false;
			bool isJoinable = false;
			bool isDiscordOnly = false;
			std::string name;
			std::string status;
			std::string rank;
			std::string icon = "skullicon";
			std::string id;
			std::string avatarUrl;

			if (position < entries.size())
			{
				const auto& entry = entries[position];
				if (entry.isHeader)
				{
					type = 1;
					name = entry.header;
				}
				else if (entry.friendIndex < socialShown.size())
				{
					const auto& user = socialShown[entry.friendIndex];
					const bool isKnown = isCurrent || user.isDiscordOnly;
					type = 2;
					name = user.displayName;
					id = user.id;
					avatarUrl = user.avatarUrl;
					status = isKnown ? SocialActivityLine(user) : std::string("Reconnecting...");
					presence = isKnown ? SocialPresenceId(user.presence) : 3;
					isDiscordOnly = user.isDiscordOnly;
					rank = user.isRankKnown ? std::to_string(user.rankLevel) : std::string{};
					icon = SocialPrestigeIcon(user);
					isSelected = entry.friendIndex == currentSocialFriend;
					isJoinable = isCurrent && user.isJoinable;
				}
			}

			Dvar::Var(SocialRowDvar(row, "type")).Set(type);
			Dvar::Var(SocialRowDvar(row, "name")).Set(name);
			Dvar::Var(SocialRowDvar(row, "status")).Set(status);
			Dvar::Var(SocialRowDvar(row, "presence")).Set(presence);
			Dvar::Var(SocialRowDvar(row, "rank")).Set(rank);
			Dvar::Var(SocialRowDvar(row, "icon")).Set(icon);
			Dvar::Var(SocialRowDvar(row, "selected")).Set(isSelected);
			Dvar::Var(SocialRowDvar(row, "joinable")).Set(isJoinable);
			Dvar::Var(SocialRowDvar(row, "discord")).Set(isDiscordOnly);
			PublishSocialTile(std::format("ui_social_row{}", row), type == 2 ? name : std::string{}, id, avatarUrl);
		}

		const auto size = static_cast<unsigned int>(entries.size());
		const bool canScroll = size > static_cast<unsigned int>(socialVisibleRows);
		const float thumb = canScroll ? static_cast<float>(socialVisibleRows) / static_cast<float>(size) : 1.0f;
		const float scroll = canScroll ? static_cast<float>(socialListOffset) / static_cast<float>(size - static_cast<unsigned int>(socialVisibleRows)) : 0.0f;
		Dvar::Var("ui_social_list_thumb").Set(thumb);
		Dvar::Var("ui_social_list_scroll").Set(scroll);
		Dvar::Var("ui_social_list_can_scroll").Set(canScroll);

		socialScrollHandleSize = std::clamp(static_cast<int>(std::lround(thumb * socialScrollPieces)), 3, socialScrollPieces);
		socialScrollHandleTop = static_cast<int>(std::lround(scroll * static_cast<float>(socialScrollPieces - socialScrollHandleSize)));
		Dvar::Var("ui_social_list_handle_top").Set(socialScrollHandleTop);
		Dvar::Var("ui_social_list_handle_end").Set(socialScrollHandleTop + socialScrollHandleSize);
	}

	static void RegisterSocialRowDvars()
	{
		for (int row = 0; row < socialVisibleRows; ++row)
		{
			Dvar::Register(KeepDvarName(SocialRowDvar(row, "type")), 0, 0, 2, Game::DVAR_NONE, "Friends card row kind: 0 empty, 1 section header, 2 friend");
			Dvar::Register(KeepDvarName(SocialRowDvar(row, "name")), "", Game::DVAR_NONE, "Friends card row first line");
			Dvar::Register(KeepDvarName(SocialRowDvar(row, "status")), "", Game::DVAR_NONE, "Friends card row second line");
			Dvar::Register(KeepDvarName(SocialRowDvar(row, "presence")), 3, 0, 3, Game::DVAR_NONE, "Friends card row status: 0 online, 1 idle, 2 do not disturb, 3 offline");
			Dvar::Register(KeepDvarName(SocialRowDvar(row, "rank")), "", Game::DVAR_NONE, "Friends card row rank");
			Dvar::Register(KeepDvarName(SocialRowDvar(row, "icon")), "skullicon", Game::DVAR_NONE, "Friends card row prestige material");
			Dvar::Register(KeepDvarName(SocialRowDvar(row, "selected")), false, Game::DVAR_NONE, "Friends card row is the selected friend");
			Dvar::Register(KeepDvarName(SocialRowDvar(row, "joinable")), false, Game::DVAR_NONE, "Friends card row friend is joinable");
			Dvar::Register(KeepDvarName(SocialRowDvar(row, "discord")), false, Game::DVAR_NONE, "Friends card row is a Discord friend who isn't a ZW3 friend");
			RegisterSocialTile(std::format("ui_social_row{}", row));
		}

		// The avatar materials go away with the device; show initials until the
		// next update builds them again.
		Renderer::OnDeviceRecoveryBegin([]
		{
			for (const auto* name : socialAvatarDvars)
			{
				Game::Dvar_SetFromStringByName(name, "");
			}
		});

		Dvar::Register("ui_friendsCard", true, Game::DVAR_ARCHIVE, "Show the profile card that opens the friends menu. Off brings back the lobbies' FRIENDS buttons");
		Dvar::Register("ui_social_card_ready", false, Game::DVAR_NONE, "The profile card is loaded and turned on");
		Dvar::Register("ui_social_card_name", "", Game::DVAR_NONE, "Profile card name");
		Dvar::Register("ui_social_card_line", "", Game::DVAR_NONE, "Profile card second line");
		Dvar::Register("ui_social_card_tone", 1, 0, 2, Game::DVAR_NONE, "Profile card second line color: 0 online, 1 quiet, 2 needs the player");
		Dvar::Register("ui_social_invite_waiting", false, Game::DVAR_NONE, "A party invite is waiting for an answer");
		Dvar::Register("ui_social_invite_accept_hint", "F1 ACCEPT", Game::DVAR_NONE, "Party invite accept button hint");
		Dvar::Register("ui_social_invite_decline_hint", "F2 DECLINE", Game::DVAR_NONE, "Party invite decline button hint");
		Dvar::Register("ui_social_leave_for_join", false, Game::DVAR_NONE, "The player confirmed leaving this match to join a party");
		RegisterSocialTile("ui_social_selected");
		RegisterSocialTile("ui_social_self");
		RegisterSocialTile("ui_social_player");
		Dvar::Register("ui_social_player_role", "", Game::DVAR_NONE, "Selected lobby player's role");
		Dvar::Register("ui_social_player_line", "", Game::DVAR_NONE, "Selected lobby player's status line");
		Dvar::Register("ui_social_player_presence", 0, 0, 3, Game::DVAR_NONE, "Selected lobby player's status: 0 online, 1 idle, 2 do not disturb, 3 offline");
		Dvar::Register("ui_social_player_rank_known", false, Game::DVAR_NONE, "Selected lobby player's rank is available");
		Dvar::Register("ui_social_player_compare", "", Game::DVAR_NONE, "How the selected lobby player's rank compares");
		static const std::string separator = SocialSeparator();
		Dvar::Register("ui_social_separator", separator.data(), Game::DVAR_ROM, "Middle dot between two facts");

		for (int slot = 0; slot < socialPartySlots; ++slot)
		{
			Dvar::Register(KeepDvarName(std::format("ui_social_party{}_name", slot)), "", Game::DVAR_NONE, "Friends menu party strip member");
			RegisterSocialTile(std::format("ui_social_party{}", slot));
		}

		Dvar::Register("ui_social_party_count", 1, 0, 64, Game::DVAR_NONE, "Friends menu party strip member count");
		Dvar::Register("ui_social_discord", 0, 0, 3, Game::DVAR_NONE, "Discord friends: 0 unavailable, 1 not connected, 2 waiting for Discord, 3 connected");
		Dvar::Register("ui_social_filter", 0, 0, 2, Game::DVAR_NONE, "Friends list filter: 0 all, 1 ZW3, 2 Discord");
		Dvar::Register("ui_social_search", "", Game::DVAR_NONE, "Friends list search text");
		Dvar::Register("ui_social_empty_text", "", Game::DVAR_NONE, "Shown when the friends list has no rows");
		Dvar::Register("ui_social_selected_discord", false, Game::DVAR_NONE, "Selected friend is only a Discord friend");
		Dvar::Register("ui_social_selected_discord_status", "", Game::DVAR_NONE, "Selected Discord friend's Discord status");
		Dvar::Register("ui_social_selected_discord_zw3", "", Game::DVAR_NONE, "What the selected Discord friend is doing in ZW3");
		Dvar::Register("ui_social_selected_discord_invite", false, Game::DVAR_NONE, "Selected friend can be invited through Discord");
		Dvar::Register("ui_social_selected_last_online", "", Game::DVAR_NONE, "When the selected friend was last online in ZW3");
		Dvar::Register("ui_social_selected_playing", "", Game::DVAR_NONE, "What the selected friend is playing, empty when not in ZW3");
		Dvar::Register("ui_social_selected_level", "", Game::DVAR_NONE, "Selected friend's level");
		Dvar::Register("ui_social_selected_prestige", "", Game::DVAR_NONE, "Selected friend's prestige");
		Dvar::Register("ui_social_list_thumb", 1.0f, 0.0f, 1.0f, Game::DVAR_NONE, "Friends list scrollbar thumb size");
		Dvar::Register("ui_social_list_scroll", 0.0f, 0.0f, 1.0f, Game::DVAR_NONE, "Friends list scroll position");
		Dvar::Register("ui_social_list_handle_top", 0, 0, socialScrollPieces, Game::DVAR_NONE, "First scrollbar piece the handle covers");
		Dvar::Register("ui_social_list_handle_end", 0, 0, socialScrollPieces, Game::DVAR_NONE, "First scrollbar piece below the handle");
		Dvar::Register("ui_social_list_can_scroll", false, Game::DVAR_NONE, "Friends list has more rows than fit");
		Dvar::Register("ui_social_selected_presence_id", 3, 0, 3, Game::DVAR_NONE, "Selected friend's status: 0 online, 1 idle, 2 do not disturb, 3 offline");
		Dvar::Register("ui_social_selected_status", "", Game::DVAR_NONE, "Selected friend's status label");
		Dvar::Register("ui_social_selected_icon", "skullicon", Game::DVAR_NONE, "Selected friend's prestige material");
		// A filled circle for the menu's status dots, drawn by the Unicode text renderer.
		Dvar::Register("ui_social_self_name", "", Game::DVAR_NONE, "Local player's name for the friends menu");
		Dvar::Register("ui_social_self_rank", "", Game::DVAR_NONE, "Local player's level for the friends menu");
		Dvar::Register("ui_social_self_status", "", Game::DVAR_NONE, "Local player's live status for the friends menu");
		Dvar::Register("ui_social_self_presence", 3, 0, 3, Game::DVAR_NONE, "Local player's status: 0 online, 3 offline");
		static const std::string statusDot = TextRenderer::EncodeUtf8ForGame("\xE2\x97\x8F", 4);
		Dvar::Register("ui_social_dot", statusDot.empty() ? "o" : statusDot.data(), Game::DVAR_ROM, "Status dot glyph used by the friends menu");
	}

	// ZWNet reads OFFLINE before its first sign-in and ERROR for unrelated
	// failures, so only its sign-in states count here. A session the social
	// service just accepted always wins.
	static int GetSocialAuthGate(const std::string& state)
	{
		const auto auth = socialAuth.load();

		if (auth == SocialAuth::SignedIn)
		{
			return SOCIAL_GATE_NONE;
		}

		if (state == "SIGNING_IN")
		{
			return SOCIAL_GATE_SIGNING_IN;
		}

		if (state == "LOGIN_REQUIRED")
		{
			return SOCIAL_GATE_LINK_ACCOUNT;
		}

		return auth == SocialAuth::SignedOut ? SOCIAL_GATE_SIGN_IN : SOCIAL_GATE_NONE;
	}

	static std::string ReadZwnetState()
	{
		const Dvar::Var state("ui_zwnet_state");
		return state.IsValid() ? state.Get<std::string>() : std::string{};
	}

	// Call on the main thread.
	static void PublishSocialAuthState()
	{
		static std::string lastState;
		const auto state = ReadZwnetState();

		// A finished sign-in outdates the last refusal; the next request decides.
		if (state != lastState)
		{
			lastState = state;

			if (state == "ONLINE" || state == "IN_PARTY")
			{
				auto expected = SocialAuth::SignedOut;
				socialAuth.compare_exchange_strong(expected, SocialAuth::Unknown);
			}
		}

		Dvar::Var("ui_social_auth").Set(GetSocialAuthGate(state));
	}

	static std::string OwnAvatarPath()
	{
		return (SocialAvatarDirectory() / "own.txt").string();
	}

	// Remembers the last avatar shown, and fills it in when no source has one.
	static void RememberOwnAvatar(std::string& url)
	{
		static bool isLoaded = false;
		static std::string remembered;

		if (!isLoaded)
		{
			isLoaded = true;
			remembered = NormalizeAvatarUrl(Utils::IO::ReadFile(OwnAvatarPath()));
		}

		if (url.empty())
		{
			url = remembered;
			return;
		}

		if (url != remembered)
		{
			remembered = url;
			Utils::IO::CreateDir(SocialAvatarDirectory().string());
			Utils::IO::WriteFile(OwnAvatarPath(), url);
		}
	}

	// Menu text isn't clipped, so a long name would run into the next slot.
	static std::string FitPartyName(const std::string& name, const std::size_t maxLength = 10)
	{
		auto plain = TextRenderer::StripColors(name);

		if (plain.size() <= maxLength)
		{
			return plain;
		}

		auto length = maxLength - 1;

		// Never cut inside a multi-byte character.
		while (length > 0 && static_cast<unsigned char>(plain[length]) >= 128)
		{
			--length;
		}

		return length > 0 ? plain.substr(0, length) + ".." : plain;
	}

	// The strip under the list: who is in the ZWNet party right now, or just the
	// local player when there isn't one.
	static void PublishSocialParty(const std::string& ownName, const std::string& ownGuid, const std::string& ownAvatarUrl)
	{
		const bool isActive = Dvar::Var("zwnet_lobby_active").IsValid() && Dvar::Var("zwnet_lobby_active").Get<bool>();
		int count = 0;

		for (int slot = 0; slot < socialPartySlots; ++slot)
		{
			std::string name;
			std::string guid;
			std::string avatarUrl;

			if (isActive)
			{
				const auto member = std::format("zwnet_lobby_member_{}", slot);
				name = Dvar::Var(member + "_name").Get<std::string>();
				guid = ToLowerAscii(Dvar::Var(member + "_guid").Get<std::string>());
			}

			if (name.empty() && slot == 0 && count == 0)
			{
				name = ownName;
				guid = ownGuid;
			}

			if (!name.empty())
			{
				++count;

				if (guid == ownGuid)
				{
					avatarUrl = ownAvatarUrl;
				}
				else
				{
					std::lock_guard _(socialMutex);
					const auto found = std::ranges::find_if(socialFriends, [&guid](const SocialFriend& user) { return user.id == guid || user.guid == guid; });

					if (found != socialFriends.end())
					{
						avatarUrl = found->avatarUrl;
					}
				}
			}

			const auto prefix = std::format("ui_social_party{}", slot);
			Dvar::Var(prefix + "_name").Set(FitPartyName(name));
			PublishSocialTile(prefix, name, guid, avatarUrl);
		}

		Dvar::Var("ui_social_party_count").Set(count);
	}

	// The local player's card in the friends menu header: name, level and a
	// live status taken from the ZWNet state and whether a match is running.
	// The profile card's second line, in order of what needs the player: an
	// invite, a sign-in, then who is around.
	static void PublishSocialCard(const std::string& ownName, const int gate)
	{
		enum Tone { TONE_ONLINE, TONE_QUIET, TONE_ASK };

		std::string inviteSender;
		bool hasInvite = false;
		int online = 0;
		{
			std::lock_guard _(socialMutex);

			if (currentPartyInvite)
			{
				hasInvite = true;
				inviteSender = currentPartyInvite->senderName;
			}

			online = static_cast<int>(std::ranges::count_if(socialFriends, IsSocialFriendVisible));
		}

		std::string line;
		int tone = TONE_QUIET;

		if (hasInvite)
		{
			line = "Invite: " + FitPartyName(inviteSender);
			tone = TONE_ASK;
		}
		else if (gate == SOCIAL_GATE_SIGNING_IN)
		{
			line = "Signing in...";
		}
		else if (gate != SOCIAL_GATE_NONE)
		{
			line = gate == SOCIAL_GATE_LINK_ACCOUNT ? "Link account" : "Sign in";
			tone = TONE_ASK;
		}
		else if (!isSocialRosterCurrent)
		{
			line = hasLoadedSocialRoster ? "Reconnecting..." : "Connecting...";
		}
		else if (online == 0)
		{
			line = "No friends online";
		}
		else
		{
			line = online == 1 ? std::string("1 friend online") : std::format("{} friends online", online);
			tone = TONE_ONLINE;
		}

		Dvar::Var("ui_social_card_ready").Set(Dvar::Var("ui_friendsCard").Get<bool>() && Menus::HasSocialCard());
		Dvar::Var("ui_social_card_name").Set(FitPartyName(ownName, 11));
		Dvar::Var("ui_social_card_line").Set(line);
		Dvar::Var("ui_social_card_tone").Set(tone);
		Dvar::Var("ui_social_invite_waiting").Set(hasInvite);
	}

	// The lobby player card and the Barracks comparison: whoever
	// zwnet_selected_player_guid names. Call on the main thread.
	static void PublishSelectedPlayer(const std::string& ownGuid, const std::string& ownAvatarUrl, const std::string& ownStatus)
	{
		const auto guid = ToLowerAscii(Dvar::Var("zwnet_selected_player_guid").Get<std::string>());

		if (guid.empty())
		{
			return;
		}

		const auto name = Dvar::Var("zwnet_selected_player_name").Get<std::string>();
		const auto role = Dvar::Var("zwnet_selected_player_role").Get<std::string>();
		const bool isSelf = guid == ownGuid;
		const bool isOwnRankKnown = Dvar::Var("zw3_barracks_rank_known").Get<bool>();
		const auto ownLevel = Dvar::Var("zw3_barracks_rank_level").Get<int>();
		const auto ownPrestige = Dvar::Var("zw3_barracks_rank_prestige").Get<int>();

		int level = 0;
		int prestige = 0;
		bool isRankKnown = ZWNet::TryGetSharedLobbyRank(guid, level, prestige);

		if (!isRankKnown && isSelf && isOwnRankKnown)
		{
			level = ownLevel;
			prestige = ownPrestige;
			isRankKnown = true;
		}

		if (isRankKnown)
		{
			Dvar::Var("zwnet_selected_player_rank").Set(level);
			Dvar::Var("zwnet_selected_player_prestige").Set(prestige);
		}

		// They're in this lobby, so they're online; a friend's row says more.
		std::string line = isSelf ? ownStatus : std::string("In your lobby");
		std::string avatarUrl = isSelf ? ownAvatarUrl : std::string{};
		int presence = 0;

		if (!isSelf)
		{
			std::lock_guard _(socialMutex);
			const auto found = std::ranges::find_if(socialFriends, [&guid](const SocialFriend& user) { return user.id == guid || user.guid == guid; });

			if (found != socialFriends.end())
			{
				avatarUrl = found->avatarUrl;

				if (found->online)
				{
					line = SocialActivityLine(*found);
					presence = SocialPresenceId(found->presence) == 3 ? 0 : SocialPresenceId(found->presence);
				}
			}
		}

		std::string compare;

		if (!isSelf && isRankKnown && isOwnRankKnown)
		{
			const auto lead = [&name](const int difference, const char* unit)
			{
				const auto amount = std::abs(difference);
				const auto units = std::format("{} {}{}", amount, unit, amount == 1 ? "" : "s");
				return difference > 0 ? std::format("You're {} ahead", units) : std::format("{} is {} ahead", TextRenderer::StripColors(name), units);
			};

			compare = ownPrestige != prestige ? lead(ownPrestige - prestige, "prestige")
				: ownLevel != level ? lead(ownLevel - level, "level")
				: std::string("You're the same rank");
		}

		Dvar::Var("ui_social_player_role").Set(role.empty() ? std::string("Lobby member") : SocialSentenceCase(role));
		Dvar::Var("ui_social_player_line").Set(line);
		Dvar::Var("ui_social_player_presence").Set(presence);
		Dvar::Var("ui_social_player_rank_known").Set(isRankKnown);
		Dvar::Var("ui_social_player_compare").Set(compare);
		PublishSocialTile("ui_social_player", name, guid, avatarUrl);
	}

	static void PublishSelfState()
	{
		using clock = std::chrono::steady_clock;
		static std::optional<std::pair<int, int>> localRank;
		static auto nextRankRead = clock::time_point{};

		// The local rank file is only written by matches hosted here, so many
		// players don't have one. The online service knows the rest.
		if (clock::now() >= nextRankRead)
		{
			nextRankRead = clock::now() + 5s;
			localRank = ReadLocalZombieRank();
		}

		auto rank = localRank;
		const auto ownGuid = std::format("{:016x}", Auth::GetKeyHash());

		if (!rank)
		{
			int level = 0;
			int prestige = 0;

			if (ZWNet::TryGetSharedLobbyRank(ownGuid, level, prestige))
			{
				rank = std::pair{ level, prestige };
			}
		}

		std::string profileAvatar;
		{
			std::lock_guard _(socialMutex);
			profileAvatar = socialOwnAvatarUrl;

			if (!rank)
			{
				rank = socialOwnRank;
			}
		}

		// Discord itself is the freshest source, then the account's profile, then
		// whatever was shown last time.
		auto avatarUrl = Discord::GetAvatarUrl();

		if (avatarUrl.empty())
		{
			avatarUrl = profileAvatar;
		}

		RememberOwnAvatar(avatarUrl);

		const auto state = ReadZwnetState();
		const int gate = GetSocialAuthGate(state);

		// ZWNet's own state reads OFFLINE until Play Online is opened, though friends
		// already see this player online. The roster says whether the service answers.
		const bool isServiceDown = gate != SOCIAL_GATE_NONE || !isSocialRosterCurrent;

		// The same activity this client shows as its Discord Rich Presence, so the
		// header always matches what friends see on Discord.
		const auto [details, activityState] = Discord::GetActivity();
		std::string status = details.empty() ? std::string("Online") : details;
		if (!activityState.empty())
		{
			status += SocialSeparator() + activityState;
		}

		if (gate == SOCIAL_GATE_SIGNING_IN)
		{
			status = "Signing in...";
		}
		else if (gate != SOCIAL_GATE_NONE)
		{
			status = "Not signed in";
		}

		const auto ownName = Dvar::Name.Get<std::string>();
		Dvar::Var("ui_social_self_name").Set(ownName);
		Dvar::Var("ui_social_self_rank").Set(rank ? std::format("Level {}{}Prestige {}", rank->first, SocialSeparator(), rank->second) : std::string("No rank yet"));
		Dvar::Var("ui_social_self_status").Set(status);
		Dvar::Var("ui_social_self_presence").Set(isServiceDown ? 3 : 0);
		PublishSocialTile("ui_social_self", ownName, ownGuid, avatarUrl);
		PublishSocialParty(ownName, ownGuid, avatarUrl);
		PublishSocialCard(ownName, gate);
		PublishSelectedPlayer(ownGuid, avatarUrl, status);
	}

	static void PublishSocialRosterState()
	{
		Scheduler::Once([]
		{
			if (!isSocialActive) return;

			PublishSocialAuthState();

			unsigned int total = 0;
			unsigned int online = 0;
			unsigned int inGame = 0;
			unsigned int joinableCount = 0;
			unsigned int selection = 0;
			bool joinable = false;
			bool invitable = false;
			bool removable = false;
			bool isSelected = false;
			bool isDiscordOnly = false;
			bool canInviteOnDiscord = false;
			std::string emptyText;
			std::string discordStatus;
			std::string discordZw3;
			std::string name;
			std::string presence;
			std::string activity;
			std::string reason = "Select a friend to see available actions.";
			std::string statusLabel;
			std::string level = "--";
			std::string prestige = "--";
			std::string lastOnline;
			std::string playing;
			std::string id;
			std::string avatarUrl;
			std::string icon = "skullicon";
			int presenceId = 3;
			const bool current = isSocialRosterCurrent;
			{
				std::lock_guard _(socialMutex);
				PublishSocialRows(current);
				total = static_cast<unsigned int>(socialShown.size());
				online = static_cast<unsigned int>(socialShownOnline);
				emptyText = !socialSearch.empty() ? "No friends match your search."
					: socialFilter == SOCIAL_FILTER_DISCORD ? "No Discord friends to show."
					: "No friends yet. Add someone from the ADD FRIEND tab.";
				for (const auto& user : socialFriends)
				{
					if (user.online) ++inGame;
					if (SocialFriendGroup(user) == 0) ++joinableCount;
				}
				if (currentSocialFriend < socialShown.size())
				{
					const auto& user = socialShown[currentSocialFriend];
					isSelected = true;
					isDiscordOnly = user.isDiscordOnly;
					canInviteOnDiscord = user.isDiscordFriend && !user.online && DiscordSocial::GetState() == DiscordSocial::State::Ready;
					discordStatus = SocialPresenceName(user.presence);
					discordZw3 = user.isPlayingUnlisted ? SocialActivityLine(user) : std::string("Not playing");
					selection = currentSocialFriend;
					name = user.displayName;
					presence = SocialPresenceDot(user.presence) + " ^7" + SocialPresenceName(user.presence);
					activity = SocialActivityLine(user);
					id = user.id;
					avatarUrl = user.avatarUrl;
					playing = SocialPlayingText(user);
					lastOnline = SocialLastOnlineText(user);
					statusLabel = user.online || user.presence == SocialPresence::Offline
						? std::string(SocialPresenceName(user.presence))
						: std::format("{} on Discord", SocialPresenceName(user.presence));
					presenceId = SocialPresenceId(user.presence);
					if (user.isRankKnown)
					{
						level = std::to_string(user.rankLevel);
						prestige = std::to_string(user.rankPrestige);
					}
					icon = SocialPrestigeIcon(user);
					removable = !user.discordId.empty() && !user.isDiscordOnly;
					invitable = user.online;
					joinable = user.online && user.isJoinable && IsZwnetPartyId(user.zwnetPartyId);
					if (joinable)
					{
						reason = "Join their party or invite them to yours.";
					}
					else if (user.online)
					{
						reason = "You can invite this friend. Their party isn't available to join.";
					}
					else if (user.presence != SocialPresence::Offline)
					{
						reason = "This friend is on Discord but not in ZW3 right now.";
					}
					else
					{
						reason = "This friend is offline. Join and Party Invite are unavailable.";
					}
					if (user.online && user.presence == SocialPresence::DoNotDisturb)
					{
						reason += " They are set to Do Not Disturb.";
					}
				}
			}
			if (!current && !isDiscordOnly)
			{
				joinable = false;
				presenceId = 3;
				statusLabel = "Reconnecting...";
				playing.clear();
				reason = "Friend status is temporarily unavailable. Refresh and try again.";
			}
			SyncSocialListCursor(socialFriendFeeder, selection);
			std::string summary = "FRIENDS UNAVAILABLE";
			if (current)
			{
				summary = std::format("ONLINE - {}  |  IN ZW3 - {}", online, inGame);
				if (joinableCount > 0)
				{
					summary = std::format("JOINABLE - {}  |  ", joinableCount) + summary;
				}
			}
			Dvar::Var("ui_social_roster_summary").Set(summary);
			Dvar::Var("ui_social_friend_count").Set(static_cast<int>(total));
			Dvar::Var("ui_social_online_count").Set(static_cast<int>(online));
			Dvar::Var("ui_social_roster_current").Set(current);
			Dvar::Var("ui_social_selected_name").Set(name);
			Dvar::Var("ui_social_selected_index").Set(isSelected ? static_cast<int>(selection) : -1);
			Dvar::Var("ui_social_selected_presence").Set(current ? presence : std::string{});
			Dvar::Var("ui_social_selected_activity").Set(current ? activity : std::string{});
			Dvar::Var("ui_social_selected_status").Set(statusLabel);
			Dvar::Var("ui_social_selected_presence_id").Set(presenceId);
			Dvar::Var("ui_social_selected_level").Set(level);
			Dvar::Var("ui_social_selected_prestige").Set(prestige);
			Dvar::Var("ui_social_selected_last_online").Set(lastOnline);
			Dvar::Var("ui_social_selected_playing").Set(playing);
			PublishSocialTile("ui_social_selected", name, id, avatarUrl);
			Dvar::Var("ui_social_selected_icon").Set(icon);
			Dvar::Var("ui_social_selected_removable").Set(removable);
			Dvar::Var("ui_social_selected_joinable").Set(joinable);
			Dvar::Var("ui_social_selected_discord").Set(isDiscordOnly);
			Dvar::Var("ui_social_selected_discord_status").Set(discordStatus);
			Dvar::Var("ui_social_selected_discord_zw3").Set(discordZw3);
			Dvar::Var("ui_social_selected_discord_invite").Set(canInviteOnDiscord);
			Dvar::Var("ui_social_empty_text").Set(emptyText);
			Dvar::Var("ui_social_filter").Set(socialFilter);
			Dvar::Var("ui_social_selected_invitable").Set(current && invitable);
			Dvar::Var("ui_social_selected_join_reason").Set(reason);
		}, Scheduler::Pipeline::MAIN);
	}

	static void SetLastSocialError(std::string error)
	{
		std::lock_guard _(socialErrorMutex);
		lastSocialError = std::move(error);
	}

	static std::string SocialFailure(const std::string& fallback)
	{
		std::string code;

		{
			std::lock_guard _(socialErrorMutex);
			code = lastSocialError;
		}

		if (code == "PARTY_FULL" || code == "MATCH_FULL" || code == "SERVER_FULL")
		{
			return "That lobby is full.";
		}

		if (code == "PARTY_CLOSED" || code == "INVITE_REQUIRED")
		{
			return "That lobby requires a current invitation.";
		}

		if (code == "PLAYER_BLOCKED")
		{
			return "Joining is unavailable because one player blocked the other.";
		}

		if (code == "FRIEND_PARTY_NOT_JOINABLE" || code == "MATCH_NOT_JOINABLE")
		{
			return "That friend is no longer in a joinable session.";
		}

		if (code == "JOIN_IN_PROGRESS_CLOSED" || code == "SERVER_NOT_JOINABLE")
		{
			return "That match no longer allows joining in progress.";
		}

		if (code == "INVITE_INVALID")
		{
			return "That party invitation expired or was cancelled.";
		}

		if (code == "ALREADY_IN_PARTY")
		{
			return "Leave or finish the current party before joining this one.";
		}

		return fallback;
	}

	static bool HasSocialFailureResolvedInvite()
	{
		std::lock_guard _(socialErrorMutex);

		return !lastSocialError.empty() && lastSocialError != "REQUEST_UNAVAILABLE"
			&& lastSocialError != "LOGIN_REQUIRED" && lastSocialError != "REQUEST_FAILED";
	}

	static bool IsSocialPartyId(const std::string& value)
	{
		return !value.empty() && value.size() <= 80 && std::ranges::all_of(value, [](const unsigned char character)
		{
			return std::isalnum(character) != 0 || character == '-' || character == '_';
		});
	}

	static bool IsZwnetPartyId(const std::string& value)
	{
		return IsSocialPartyId(value) && value.starts_with("pty_");
	}

	static const char* SocialPartyVisibilityName(const int privacy)
	{
		if (privacy == 1)
		{
			return "INVITE_ONLY";
		}

		if (privacy == 2)
		{
			return "CLOSED";
		}

		return "OPEN";
	}

	static void SetSocialUi(const std::string& status, const bool isBusy)
	{
		Scheduler::Once([status, isBusy]
		{
			if (!isSocialActive)
			{
				return;
			}

			Dvar::Var("ui_social_status_message").Set(status);
			Dvar::Var("ui_social_invite_busy").Set(isBusy);
		}, Scheduler::Pipeline::MAIN);
	}

	static std::optional<std::string> LoadSocialAccessToken()
	{
		const auto path = ZWNet::SessionPath();

		if (path.empty())
		{
			return std::nullopt;
		}

		const auto encrypted = Utils::IO::ReadFile(path);

		if (encrypted.empty())
		{
			return std::nullopt;
		}

		DATA_BLOB input{ static_cast<DWORD>(encrypted.size()), reinterpret_cast<BYTE*>(const_cast<char*>(encrypted.data())) };
		DATA_BLOB output{};

		if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output))
		{
			return std::nullopt;
		}

		std::string plain(reinterpret_cast<char*>(output.pbData), output.cbData);
		SecureZeroMemory(output.pbData, output.cbData);
		LocalFree(output.pbData);

		std::optional<std::string> accessToken;

		try
		{
			const auto session = nlohmann::json::parse(plain);

			if (session.contains("access_token") && session.at("access_token").is_string())
			{
				auto token = session.at("access_token").get<std::string>();

				if (!token.empty() && token.size() <= 8192)
				{
					accessToken = std::move(token);
				}
			}
		}
		catch (const nlohmann::json::exception&)
		{
			accessToken.reset();
		}

		SecureZeroMemory(plain.data(), plain.size());
		return accessToken;
	}

	static std::optional<nlohmann::json> SocialApiRequest(const std::string& method, const std::string& path, const nlohmann::json& body = nlohmann::json::object(), const bool isIdempotent = false)
	{
		SetLastSocialError({});

		if (!isSocialActive || (method != "GET" && method != "POST") || path.empty() || path.front() != '/')
		{
			SetLastSocialError("REQUEST_UNAVAILABLE");
			return std::nullopt;
		}

		auto accessToken = LoadSocialAccessToken();

		if (!accessToken)
		{
			socialAuth = SocialAuth::SignedOut;
			SetLastSocialError("LOGIN_REQUIRED");
			return std::nullopt;
		}

		std::optional<nlohmann::json> result;

		try
		{
			Utils::WebIO::Params headers =
			{
				{ "Accept", "application/json" },
				{ "Authorization", "Bearer " + *accessToken },
				{ "Content-Type", "application/json" },
			};

			if (isIdempotent)
			{
				headers["Idempotency-Key"] = std::format("zw3-social-{}-{}", Game::Sys_Milliseconds(), Utils::Cryptography::Rand::GenerateChallenge());
			}

			const auto url = std::string(socialApiBase) + path;
			bool isSuccessful = false;

			Utils::WebIO request(socialUserAgent);
			request.SetTimeout(5000);
			request.SetReadHttpErrorBody(true);

			std::string response;

			if (method == "GET")
			{
				request.SetURL(url);
				response = request.Get(headers, &isSuccessful);
			}
			else
			{
				response = request.Post(url, body.dump(), headers, &isSuccessful);
			}

			if (!isSocialActive || response.empty())
			{
				SetLastSocialError("REQUEST_UNAVAILABLE");
			}
			else
			{
				auto parsed = Utils::ParseSocialResponse(response, isSuccessful);

				if (parsed.error == "AUTH_REQUIRED" || parsed.error == "SESSION_INVALID")
				{
					socialAuth = SocialAuth::SignedOut;
				}
				else if (parsed.value)
				{
					socialAuth = SocialAuth::SignedIn;
				}

				SetLastSocialError(std::move(parsed.error));
				result = std::move(parsed.value);
			}
		}
		catch (const std::exception&)
		{
			SetLastSocialError("REQUEST_UNAVAILABLE");
			result.reset();
		}

		SecureZeroMemory(accessToken->data(), accessToken->size());
		return result;
	}

	// Field names (never values) from the last profile and friend row, so the
	// social_fields command can show what the backend actually sends.
	static std::mutex socialFieldsMutex;
	static std::string socialOwnFields;
	static std::string socialFriendFields;

	static void RememberSocialFields(const nlohmann::json& object, std::string& target)
	{
		std::string fields;

		if (object.is_object())
		{
			for (const auto& [key, value] : object.items())
			{
				fields += (fields.empty() ? "" : ", ") + key;

				if (value.is_object())
				{
					std::string nested;

					for (const auto& item : value.items())
					{
						nested += (nested.empty() ? "" : ", ") + item.key();
					}

					fields += " { " + nested + " }";
				}
				else if (value.is_null())
				{
					fields += " (null)";
				}
			}
		}

		std::lock_guard _(socialFieldsMutex);
		target = std::move(fields);
	}

	static const nlohmann::json* FindRows(const nlohmann::json& response, const char* key)
	{
		if (response.is_array())
		{
			return &response;
		}

		if (response.is_object() && response.contains(key) && response.at(key).is_array())
		{
			return &response.at(key);
		}

		return nullptr;
	}

	// Call with socialMutex held.
	static void LoadSocialLastSeen()
	{
		if (isSocialLastSeenLoaded)
		{
			return;
		}

		isSocialLastSeenLoaded = true;
		std::string data;
		if (!Utils::IO::ReadFile(socialLastSeenPath, &data) || data.empty())
		{
			return;
		}

		try
		{
			const auto stored = nlohmann::json::parse(data);
			if (!stored.is_object())
			{
				return;
			}

			for (const auto& [guid, seconds] : stored.items())
			{
				if (IsPublicGuid(guid) && seconds.is_number_integer() && seconds.get<std::int64_t>() > 0)
				{
					socialLastSeen[guid] = seconds.get<std::int64_t>();
				}
			}
		}
		catch (const nlohmann::json::exception&)
		{
			socialLastSeen.clear();
		}
	}

	// Call with socialMutex held. Writes when something changed, at most every
	// five minutes unless forced by an eviction, an offline transition or shutdown.
	static void SaveSocialLastSeen(const bool isForced)
	{
		const auto now = static_cast<std::int64_t>(std::time(nullptr));
		if (!isSocialLastSeenDirty || (!isForced && now - socialLastSeenSavedAt < 300))
		{
			return;
		}

		nlohmann::json stored = nlohmann::json::object();
		for (const auto& [guid, seconds] : socialLastSeen)
		{
			stored[guid] = seconds;
		}

		if (Utils::IO::WriteFile(socialLastSeenPath, stored.dump()))
		{
			isSocialLastSeenDirty = false;
			socialLastSeenSavedAt = now;
		}
	}

	static void ApplyCachedSocialLastSeen(SocialFriend& user)
	{
		if (user.hasServerLastSeen)
		{
			return;
		}

		if (const auto stored = socialLastSeen.find(user.id); stored != socialLastSeen.end())
		{
			user.lastSeen = std::max(user.lastSeen, stored->second);
		}
	}

	// Call with socialMutex held before publishing the new roster.
	static void UpdateSocialLastSeen(std::vector<SocialFriend>& updated)
	{
		LoadSocialLastSeen();
		const auto now = static_cast<std::int64_t>(std::time(nullptr));
		bool forceSave = false;
		for (auto& user : updated)
		{
			if (user.hasServerLastSeen)
			{
				// Purge even for online friends so a later disconnect cannot revive the time.
				if (socialLastSeen.erase(user.id) != 0)
				{
					isSocialLastSeenDirty = true;
					forceSave = true;
				}
				continue;
			}

			if (user.online)
			{
				socialLastSeen[user.id] = now;
				isSocialLastSeenDirty = true;
				continue;
			}

			if (const auto previous = std::ranges::find_if(socialFriends, [&user](const SocialFriend& candidate) { return candidate.id == user.id; });
				previous != socialFriends.end() && previous->online)
			{
				forceSave = true;
			}
			ApplyCachedSocialLastSeen(user);
		}
		SaveSocialLastSeen(forceSave);
	}

	static bool TryReplaceSocialFriends(const nlohmann::json& response)
	{
		const auto* rows = FindRows(response, "friends");

		if (!rows)
		{
			return false;
		}

		std::vector<SocialFriend> updated;
		updated.reserve(std::min(rows->size(), maxSocialFriends));

		if (!rows->empty())
		{
			RememberSocialFields(rows->front(), socialFriendFields);
		}

		for (const auto& row : *rows)
		{
			if (!row.is_object() || updated.size() >= maxSocialFriends)
			{
				break;
			}

			auto guid = SocialJsonString(row, "guid");
			auto id = guid;

			if (id.empty())
			{
				id = SocialJsonString(row, "id");
			}

			id = ToLowerAscii(id);

			if (!IsPublicGuid(id))
			{
				continue;
			}

			if (guid.empty())
			{
				guid = id;
			}

			auto status = SocialJsonString(row, "status");
			bool isJoinable = SocialJsonBool(row, "joinable");
			auto zwnetPartyId = SocialJsonString(row, "zwnet_party_id");

			if (row.contains("presence") && row.at("presence").is_object())
			{
				const auto& presence = row.at("presence");

				if (status.empty())
				{
					status = SocialJsonString(presence, "status");
				}

				if (status.empty())
				{
					status = SocialJsonString(presence, "state");
				}

				isJoinable = SocialJsonBool(presence, "joinable", isJoinable);

				if (zwnetPartyId.empty())
				{
					zwnetPartyId = SocialJsonString(presence, "zwnet_party_id");
				}
			}

			if (!isJoinable || !IsZwnetPartyId(zwnetPartyId))
			{
				isJoinable = false;
				zwnetPartyId.clear();
			}

			if (status.empty() && SocialJsonBool(row, "online"))
			{
				status = "ONLINE";
			}
			else if (status.empty())
			{
				status = "OFFLINE";
			}

			status = SocialStatusText(std::move(status));
			const bool online = SocialJsonBool(row, "online", Utils::SocialActivityOnline(status)) && Utils::SocialActivityOnline(status);
			if (!online)
			{
				status = "OFFLINE";
				isJoinable = false;
				zwnetPartyId.clear();
			}

			// Discord's status wins when the backend relays it. A friend who is in
			// ZW3 but invisible on Discord still reads as online here, because the
			// ZW3 roster already reports them as playing.
			const auto discordPresence = ReadDiscordPresence(row);
			auto presence = discordPresence.value_or(online ? SocialPresence::Online : SocialPresence::Offline);
			if (online && presence == SocialPresence::Offline)
			{
				presence = SocialPresence::Online;
			}

			auto displayName = SafeSocialText(SocialJsonString(row, "display_name"), 48);

			if (displayName.empty())
			{
				displayName = SafeSocialText(SocialJsonString(row, "player_name"), 48);
			}

			if (displayName.empty())
			{
				displayName = "ZW3 Player";
			}

			int rankLevel = 0;
			int rankPrestige = 0;
			// The current shared lobby has a newer live rank than an older
			// approved-match snapshot returned by Stats.
			bool isRankKnown = ZWNet::TryGetSharedLobbyRank(id, rankLevel, rankPrestige);

			if (!isRankKnown)
			{
				isRankKnown = TryReadSocialRank(row, rankLevel, rankPrestige);
			}

			if (!isRankKnown)
			{
				isRankKnown = Friends::TryGetZombieRankByGuid(id, rankLevel, rankPrestige);
			}

			SocialFriend user;
			user.id = SafeSocialText(id, 80);
			user.guid = SafeSocialText(guid, 32);
			user.discordId = SafeSocialText(SocialJsonString(row, "discord_user_id"), 32);
			user.avatarUrl = ReadSocialAvatarUrl(row, user.discordId);
			user.displayName = std::move(displayName);
			user.status = SafeSocialText(status, 32);
			user.activityDetail = online ? ReadSocialActivityDetail(row) : std::string{};
			user.zwnetPartyId = SafeSocialText(zwnetPartyId, 80);
			user.presence = presence;
			user.isPresenceFromDiscord = discordPresence.has_value();
			ReadSocialLastSeen(user, row);
			user.isJoinable = isJoinable;
			user.online = online;
			user.isRankKnown = isRankKnown;

			if (isRankKnown)
			{
				user.rankLevel = rankLevel;
				user.rankPrestige = rankPrestige;
			}

			updated.emplace_back(std::move(user));
		}

		std::ranges::sort(updated, SocialFriendComesFirst);

		std::vector<std::pair<std::string, std::string>> notifications;

		{
			std::lock_guard _(socialMutex);

			UpdateSocialLastSeen(updated);

			// Only changes after the first load are news; the first load is the baseline.
			if (hasLoadedSocialRoster)
			{
				for (const auto& user : updated)
				{
					const auto previous = std::ranges::find_if(socialFriends, [&user](const SocialFriend& candidate) { return candidate.id == user.id; });
					if (previous == socialFriends.end())
					{
						continue;
					}

					if (user.online && !previous->online && previous->status != "UNAVAILABLE")
					{
						notifications.emplace_back(user.displayName, "is now online in ZW3");
					}
					else if (user.isJoinable && !previous->isJoinable && previous->status != "UNAVAILABLE")
					{
						notifications.emplace_back(user.displayName, "is in a joinable lobby");
					}
				}
			}

			socialFriends = std::move(updated);

			for (const auto& user : socialFriends)
			{
				pendingOutgoingFriends.erase(user.id);
				pendingOutgoingFriends.erase(user.guid);
			}

			RebuildSocialShown();
		}
		isSocialRosterCurrent = true;
		hasLoadedSocialRoster = true;
		PublishSocialRosterState();

		if (!notifications.empty())
		{
			Scheduler::Once([notifications = std::move(notifications)]
			{
				if (!isSocialActive || !Dvar::Var("cl_socialNotifications").Get<bool>() || Game::CL_IsCgameInitialized(0))
				{
					return;
				}

				// A burst (for example after waking from sleep) collapses into one toast.
				if (notifications.size() > 2)
				{
					Toast::Show("skullicon", "Friends", std::format("{} friends changed status", notifications.size()), 3500);
					return;
				}

				for (const auto& [name, description] : notifications)
				{
					Toast::Show("skullicon", name, description, 3500);
				}
			}, Scheduler::Pipeline::MAIN);
		}

		return true;
	}

	static std::string FirstSocialString(const nlohmann::json& object, const std::initializer_list<const char*> keys)
	{
		for (const auto* key : keys)
		{
			auto value = SocialJsonString(object, key);

			if (!value.empty())
			{
				return value;
			}
		}

		return {};
	}

	static bool TryReplaceIncomingRequests(const nlohmann::json& response)
	{
		const auto* rows = FindRows(response, "requests");

		if (!rows)
		{
			return false;
		}

		std::vector<IncomingFriendRequest> updated;
		updated.reserve(std::min(rows->size(), maxSocialRequests));

		for (const auto& row : *rows)
		{
			if (!row.is_object() || updated.size() >= maxSocialRequests)
			{
				break;
			}

			nlohmann::json requestId;

			if (row.contains("request_id"))
			{
				requestId = row.at("request_id");
			}
			else if (row.contains("id"))
			{
				requestId = row.at("id");
			}

			const bool isIdKind = requestId.is_string() || requestId.is_number_integer() || requestId.is_number_unsigned();

			if (!isIdKind || (requestId.is_string() && requestId.get_ref<const std::string&>().size() > 80))
			{
				continue;
			}

			const nlohmann::json* sender = nullptr;

			if (row.contains("sender") && row.at("sender").is_object())
			{
				sender = &row.at("sender");
			}

			auto displayName = FirstSocialString(row, { "sender_name", "sender_display_name", "from_display_name", "display_name" });

			if (displayName.empty() && sender)
			{
				displayName = FirstSocialString(*sender, { "display_name", "name" });
			}

			displayName = SafeSocialText(displayName, 48);

			if (displayName.empty())
			{
				displayName = "ZW3 Player";
			}

			auto senderId = FirstSocialString(row, { "sender_id", "sender_guid", "from_guid" });
			auto guid = SocialJsonString(row, "guid");

			if (guid.empty() && sender)
			{
				guid = SocialJsonString(*sender, "guid");
			}

			if (senderId.empty() && sender)
			{
				senderId = SocialJsonString(*sender, "guid");
			}

			guid = ToLowerAscii(guid);

			if (!guid.empty() && !IsPublicGuid(guid))
			{
				guid.clear();
			}

			if (senderId.empty())
			{
				senderId = guid;
			}

			IncomingFriendRequest request;
			request.requestId = std::move(requestId);
			request.senderId = SafeSocialText(senderId, 80);
			request.guid = SafeSocialText(guid, 32);
			request.displayName = std::move(displayName);

			updated.emplace_back(std::move(request));
		}

		std::lock_guard _(socialMutex);
		incomingRequests = std::move(updated);

		if (incomingRequests.empty())
		{
			currentIncomingRequest = 0;
		}
		else
		{
			currentIncomingRequest = std::min(currentIncomingRequest, static_cast<unsigned int>(incomingRequests.size() - 1));
		}

		return true;
	}

	// The signed-in account: avatar and rank for the header. Asked once per
	// sign-in and then every ten minutes.
	static void RefreshOwnProfile()
	{
		using clock = std::chrono::steady_clock;
		static std::mutex timeMutex;
		static auto nextRefresh = clock::time_point{};
		{
			std::lock_guard _(timeMutex);

			if (clock::now() < nextRefresh)
			{
				return;
			}

			nextRefresh = clock::now() + 10min;
		}

		const auto me = SocialApiRequest("GET", "/social/me");

		if (!me || !me->is_object())
		{
			return;
		}

		RememberSocialFields(*me, socialOwnFields);

		auto discordId = SocialJsonString(*me, "discord_user_id");

		if (discordId.empty())
		{
			discordId = SocialJsonString(*me, "discord_id");
		}

		if (!std::ranges::all_of(discordId, [](const unsigned char c) { return std::isdigit(c) != 0; }))
		{
			discordId.clear();
		}

		int level = 0;
		int prestige = 0;
		const bool isRankKnown = TryReadSocialRank(*me, level, prestige);

		std::lock_guard _(socialMutex);
		socialOwnAvatarUrl = ReadSocialAvatarUrl(*me, discordId);

		if (isRankKnown)
		{
			socialOwnRank = std::pair{ level, prestige };
		}
	}

	static bool TryRefreshSocialFriends()
	{
		using clock = std::chrono::steady_clock;
		static std::atomic<clock::rep> lastSuccess = 0;

		const auto response = SocialApiRequest("GET", "/social/friends");
		const bool success = response && TryReplaceSocialFriends(*response);
		const auto now = clock::now().time_since_epoch();

		if (success)
		{
			lastSuccess = now.count();
			RefreshOwnProfile();
			return true;
		}

		// One dropped request shouldn't blank everyone's status: keep showing the
		// last answer for a moment while the next refreshes try again.
		if (isSocialRosterCurrent && socialAuth != SocialAuth::SignedOut && now - clock::duration(lastSuccess.load()) < 15s)
		{
			return false;
		}

		{
			isSocialRosterCurrent = false;
			{
				std::lock_guard _(socialMutex);
				for (auto& user : socialFriends)
				{
					ApplyCachedSocialLastSeen(user);

					user.status = "UNAVAILABLE";
					user.online = false;
					user.presence = SocialPresence::Offline;
					user.activityDetail.clear();
					user.isJoinable = false;
					user.zwnetPartyId.clear();
				}
				RebuildSocialShown();
			}
			PublishSocialRosterState();
		}
		return success;
	}

	static bool TryRefreshIncomingRequests()
	{
		const auto response = SocialApiRequest("GET", "/social/friends/requests");
		const bool success = response && TryReplaceIncomingRequests(*response);
		Scheduler::Once([success]
		{
			if (!isSocialActive) return;

			std::lock_guard _(socialMutex);
			SyncSocialListCursor(socialRequestFeeder, currentIncomingRequest);
			Dvar::Var("ui_social_request_count").Set(success || !incomingRequests.empty()
				? static_cast<int>(incomingRequests.size()) : -1);
			Dvar::Var("ui_social_request_index").Set(incomingRequests.empty() ? -1 : static_cast<int>(currentIncomingRequest));
		}, Scheduler::Pipeline::MAIN);
		return success;
	}

	static void RunSocialTask(const std::string& pendingStatus, std::function<std::string()> task)
	{
		if (isSocialBusy.exchange(true))
		{
			SetSocialUi("A social request is already running.", true);
			return;
		}

		SetSocialUi(pendingStatus, true);

		Scheduler::Once([task = std::move(task)]
		{
			std::string result;

			try
			{
				result = task();
			}
			catch (const std::exception&)
			{
				result = "The ZW3 social request failed safely.";
			}

			if (socialAuth == SocialAuth::SignedOut)
			{
				result = "Sign in to ZW3 online services first.";
			}

			isSocialBusy = false;
			SetSocialUi(result, false);
		}, Scheduler::Pipeline::ASYNC);
	}

	static unsigned int GetSocialFriendCount()
	{
		std::lock_guard _(socialMutex);
		return static_cast<unsigned int>(socialShown.size());
	}

	static const char* GetSocialFriendText(const unsigned int index, const int column)
	{
		std::string value;

		{
			std::lock_guard _(socialMutex);

			if (index >= socialShown.size())
			{
				return "";
			}

			const auto& user = socialShown[index];

			// Columns: status dot, name, live activity, rank.
			switch (column)
			{
			case 0:
				value = SocialPresenceDot(user.presence);
				break;
			case 1:
				value = user.displayName;
				break;
			case 2:
				value = SocialActivityLine(user);
				break;
			case 3:
				value = "--";

				if (user.isRankKnown)
				{
					const auto icon = user.rankPrestige < 8 ? std::format("prestige_{}", user.rankPrestige + 1) : "skullicon";
					value = SocialIconText(icon, std::format("LV {}", user.rankLevel));
				}

				break;
			default:
				return "";
			}
		}

		return Utils::String::VA("%s", value.data());
	}

	static void SelectSocialFriend(const unsigned int index)
	{
		{
			std::lock_guard _(socialMutex);

			if (index < socialShown.size())
			{
				currentSocialFriend = index;
				isSocialListFollowingSelection = true;
			}
		}
		PublishSocialRosterState();
	}

	static unsigned int GetIncomingRequestCount()
	{
		std::lock_guard _(socialMutex);
		return static_cast<unsigned int>(incomingRequests.size());
	}

	static const char* GetIncomingRequestText(const unsigned int index, const int column)
	{
		std::string value;

		{
			std::lock_guard _(socialMutex);

			if (index >= incomingRequests.size())
			{
				return "";
			}

			const auto& request = incomingRequests[index];

			if (column == 1)
			{
				value = request.displayName;
			}
			else if (column == 2 && request.guid.empty())
			{
				value = request.senderId;
			}
			else if (column == 2)
			{
				value = request.guid;
			}
			else
			{
				return "";
			}
		}

		return Utils::String::VA("%s", value.data());
	}

	static void PublishIncomingRequestSelection()
	{
		Scheduler::Once([]
		{
			if (!isSocialActive) return;

			int selection = -1;
			{
				std::lock_guard _(socialMutex);
				if (currentIncomingRequest < incomingRequests.size())
				{
					selection = static_cast<int>(currentIncomingRequest);
				}
			}

			if (selection >= 0)
			{
				SyncSocialListCursor(socialRequestFeeder, static_cast<unsigned int>(selection));
			}

			Dvar::Var("ui_social_request_index").Set(selection);
		}, Scheduler::Pipeline::MAIN);
	}

	static void SelectIncomingRequest(const unsigned int index)
	{
		{
			std::lock_guard _(socialMutex);

			if (index < incomingRequests.size())
			{
				currentIncomingRequest = index;
			}
		}

		PublishIncomingRequestSelection();
	}

	static std::optional<SocialFriend> SelectedSocialFriend()
	{
		std::lock_guard _(socialMutex);

		if (currentSocialFriend >= socialShown.size())
		{
			return std::nullopt;
		}

		return socialShown[currentSocialFriend];
	}

	static std::optional<IncomingFriendRequest> SelectedIncomingRequest()
	{
		std::lock_guard _(socialMutex);

		if (currentIncomingRequest >= incomingRequests.size())
		{
			return std::nullopt;
		}

		return incomingRequests[currentIncomingRequest];
	}

	static std::string LobbyPlayerRelationship(const std::string& target)
	{
		if (target == std::format("{:016x}", Auth::GetKeyHash()))
		{
			return "SELF";
		}

		std::lock_guard _(socialMutex);

		const bool isFriend = std::ranges::any_of(socialFriends, [&target](const SocialFriend& user)
		{
			return user.id == target || user.guid == target;
		});

		if (isFriend)
		{
			return "FRIEND";
		}

		const bool hasRequested = std::ranges::any_of(incomingRequests, [&target](const IncomingFriendRequest& request)
		{
			return request.senderId == target || request.guid == target;
		});

		if (hasRequested)
		{
			return "INCOMING_REQUEST";
		}

		if (pendingOutgoingFriends.contains(target))
		{
			return "PENDING";
		}

		return "AVAILABLE";
	}

	static void SetLobbyPlayerRelationship(const std::string& target, const std::string& relationship)
	{
		Scheduler::Once([target, relationship]
		{
			const auto selected = ToLowerAscii(Dvar::Var("zwnet_selected_player_guid").Get<std::string>());

			if (isSocialActive && selected == target)
			{
				Dvar::Var("zwnet_selected_player_relationship").Set(relationship);
			}
		}, Scheduler::Pipeline::MAIN);
	}

	static std::string PartyInviteSignature(const IncomingPartyInvite& invite)
	{
		return invite.inviteId + ":" + invite.createdAt;
	}

	static std::optional<IncomingPartyInvite> SelectedPartyInvite()
	{
		std::lock_guard _(socialMutex);
		return currentPartyInvite;
	}

	static void MarkPartyInviteHandled(const IncomingPartyInvite& invite)
	{
		std::lock_guard _(socialMutex);
		lastHandledPartyInvite = PartyInviteSignature(invite);

		if (currentPartyInvite && PartyInviteSignature(*currentPartyInvite) == lastHandledPartyInvite)
		{
			currentPartyInvite.reset();
		}
	}

	static void ClosePartyInvitePopup()
	{
		Scheduler::Once([]
		{
			if (isSocialActive)
			{
				Command::Execute("closemenu popup_social_game_invite", false);
			}
		}, Scheduler::Pipeline::MAIN);
	}

	// Main thread. The popup only shows for ten seconds, so close it then; the
	// invite itself stays on the profile card until it is answered or expires.
	static void ShowPartyInvite(const IncomingPartyInvite& invite)
	{
		static unsigned int showCount = 0;
		const auto show = ++showCount;
		const bool isPadInUse = Gamepad::IsInUse();

		Dvar::Var("ui_social_game_invite_message").Set(std::format("{} invited you to a ZW3 lobby.", invite.senderName));
		Dvar::Var("ui_social_game_invite_details").Set(std::format("{} / {} PLAYERS", invite.memberCount, invite.maxMembers));
		Dvar::Var("ui_social_invite_accept_hint").Set(isPadInUse ? "X ACCEPT" : "F1 ACCEPT");
		Dvar::Var("ui_social_invite_decline_hint").Set(isPadInUse ? "Y DECLINE" : "F2 DECLINE");
		Command::Execute("openmenu popup_social_game_invite", false);

		Scheduler::Once([show]
		{
			if (isSocialActive && show == showCount)
			{
				Command::Execute("closemenu popup_social_game_invite", false);
			}
		}, Scheduler::Pipeline::MAIN, 10s);
	}

	enum class LeaveForJoin
	{
		NotInMatch,
		NeedsConfirm,
		Confirmed,
	};

	// Main thread. Joining someone from inside a match takes a second press
	// within a few seconds. The menu does the leaving when the dvar says so.
	static LeaveForJoin ConfirmLeaveForJoin(const std::string& target)
	{
		using clock = std::chrono::steady_clock;
		static std::string armedTarget;
		static auto armedUntil = clock::time_point{};

		if (!Game::CL_IsCgameInitialized(0))
		{
			armedTarget.clear();
			return LeaveForJoin::NotInMatch;
		}

		if (armedTarget != target || clock::now() > armedUntil)
		{
			armedTarget = target;
			armedUntil = clock::now() + 8s;
			return LeaveForJoin::NeedsConfirm;
		}

		armedTarget.clear();
		Dvar::Var("ui_social_leave_for_join").Set(true);
		return LeaveForJoin::Confirmed;
	}

	// Main thread. Runs the callback once the match is gone and the front end has
	// settled, since a menu opened during the native disconnect gets replaced.
	static void RunAfterLeavingMatch(const std::function<void()>& callback)
	{
		using clock = std::chrono::steady_clock;
		static unsigned int requestCount = 0;

		Scheduler::Schedule([callback, request = ++requestCount, startedAt = clock::now(), settledAt = clock::time_point{}]() mutable
		{
			const auto now = clock::now();

			if (!isSocialActive || request != requestCount)
			{
				return true;
			}

			if (now - startedAt > 60s)
			{
				Toast::Show("skullicon", "Friends", "Couldn't leave the match to join. Try again from the menu.", 5000);
				return true;
			}

			const auto isOpen = [](const char* name)
			{
				auto* const menu = Game::Menus_FindByName(Game::uiContext, name);
				return menu && Game::Menu_IsVisible(Game::uiContext, menu);
			};

			const bool isSettled = !Game::CL_IsCgameInitialized(0) && Game::CL_GetLocalClientConnectionState(0) == Game::CA_DISCONNECTED
				&& Game::uiContext && !isOpen("popup_zwnet_connecting")
				&& (isOpen("pregame_loaderror") || isOpen("zwnet_matchmaking") || isOpen("menu_xboxlive_privatelobby"));

			if (!isSettled)
			{
				settledAt = {};
				return false;
			}

			if (settledAt == clock::time_point{})
			{
				settledAt = now;
			}

			if (now - settledAt < 3s)
			{
				return false;
			}

			callback();
			return true;
		}, Scheduler::Pipeline::MAIN, 250ms);
	}

	static void PollPartyInvites()
	{
		if (!isSocialActive || isPartyInvitePollBusy.exchange(true))
		{
			return;
		}

		const auto response = SocialApiRequest("GET", "/zwnet/parties/invites");
		const bool hasInvites = response && response->is_object() && response->contains("invites") && response->at("invites").is_array();

		if (!hasInvites)
		{
			isPartyInvitePollBusy = false;
			return;
		}

		std::unordered_set<std::string> liveInvites;

		for (const auto& row : response->at("invites"))
		{
			if (!row.is_object())
			{
				continue;
			}

			const auto inviteId = SocialJsonString(row, "invite_id");

			if (!inviteId.empty())
			{
				liveInvites.insert(inviteId + ":" + SocialJsonString(row, "created_at"));
			}
		}

		bool shouldCloseExpiredPopup = false;

		{
			std::lock_guard _(socialMutex);

			if (currentPartyInvite && !liveInvites.contains(PartyInviteSignature(*currentPartyInvite)))
			{
				currentPartyInvite.reset();
				shouldCloseExpiredPopup = true;
			}
		}

		if (shouldCloseExpiredPopup)
		{
			ClosePartyInvitePopup();
		}

		for (const auto& row : response->at("invites"))
		{
			if (!row.is_object())
			{
				continue;
			}

			IncomingPartyInvite invite;
			invite.inviteId = SocialJsonString(row, "invite_id");
			invite.partyId = SocialJsonString(row, "party_id");
			invite.createdAt = SocialJsonString(row, "created_at");
			invite.senderName = SafeSocialText(SocialJsonString(row, "sender_name"), 48);
			invite.memberCount = 1;
			invite.maxMembers = 4;

			int count = 0;

			if (row.contains("member_count") && row.at("member_count").is_number_integer() && TryReadSocialInteger(row, "member_count", count))
			{
				invite.memberCount = std::clamp(count, 1, 4);
			}

			if (row.contains("max_members") && row.at("max_members").is_number_integer() && TryReadSocialInteger(row, "max_members", count))
			{
				invite.maxMembers = std::clamp(count, 1, 4);
			}

			if (invite.inviteId.empty() || !IsSocialPartyId(invite.partyId))
			{
				continue;
			}

			if (invite.senderName.empty())
			{
				invite.senderName = "ZW3 Friend";
			}

			const auto signature = PartyInviteSignature(invite);

			{
				std::lock_guard _(socialMutex);

				const bool isKnown = signature == lastHandledPartyInvite || (currentPartyInvite && signature == PartyInviteSignature(*currentPartyInvite));

				if (isKnown)
				{
					continue;
				}

				currentPartyInvite = invite;
			}

			Scheduler::Once([invite]
			{
				if (!isSocialActive)
				{
					return;
				}

				// Never take the controls away mid-match: say so, and keep it on the card.
				if (Game::CL_IsCgameInitialized(0) && Menus::HasSocialCard() && Dvar::Var("ui_friendsCard").Get<bool>())
				{
					Toast::Show("skullicon", "Party invite", std::format("{} invited you. Pause to answer.", invite.senderName), 5000);
					return;
				}

				ShowPartyInvite(invite);
			}, Scheduler::Pipeline::MAIN);

			break;
		}

		isPartyInvitePollBusy = false;
	}

	static bool IsJoinCapabilitySecret(const std::string& secret)
	{
		constexpr std::string_view prefix = "zwnet-cap:";

		return secret.starts_with(prefix) && secret.size() == prefix.size() + 43
			&& std::ranges::all_of(secret.substr(prefix.size()), [](const unsigned char character)
			{
				return std::isalnum(character) != 0 || character == '-' || character == '_';
			});
	}

	// The player's ZW3 party with the wanted privacy, made if there isn't one.
	// Empty with a message for the player when that failed. Not on the main thread.
	static std::string PrepareOwnParty(const std::string& visibility, std::string& failure)
	{
		auto party = SocialApiRequest("GET", "/zwnet/parties/current");

		if (!party || party->is_null())
		{
			party = SocialApiRequest("POST", "/zwnet/parties/create", { { "visibility", visibility } }, true);
		}

		if (!party || !party->is_object())
		{
			failure = SocialFailure("A party could not be created or loaded.");
			return {};
		}

		auto partyId = SocialJsonString(*party, "id");

		if (partyId.empty())
		{
			partyId = SocialJsonString(*party, "partyId");
		}

		if (!IsSocialPartyId(partyId))
		{
			failure = "The party response was invalid.";
			return {};
		}

		auto currentVisibility = SocialJsonString(*party, "visibility");

		if (currentVisibility.empty())
		{
			currentVisibility = "OPEN";
		}

		if (currentVisibility != visibility)
		{
			const auto updated = SocialApiRequest("POST", "/zwnet/parties/" + partyId + "/set-visibility", { { "visibility", visibility } }, true);

			if (!updated || !updated->is_object() || updated->contains("error"))
			{
				failure = SocialFailure("The party privacy setting could not be synchronized.");
				return {};
			}
		}

		return partyId;
	}

	// ---- Discord friends ---------------------------------------------------
	// Main thread.
	static void SendDiscordInvite(const std::string& discordId, const std::string& partyId, const std::string& joinSecret)
	{
		SetSocialUi("Sending the invite...", false);

		Discord::InviteFriend(discordId, partyId, joinSecret, [](const bool isSent)
		{
			SetSocialUi(isSent ? "Invite sent on Discord." : "Discord couldn't send the invite. Try again in a moment.", false);
		});
	}

	static void InviteThroughDiscord(const SocialFriend& user)
	{
		switch (Discord::GetInviteTarget())
		{
		case Discord::InviteTarget::Current:
			SendDiscordInvite(user.discordId, {}, {});
			return;
		case Discord::InviteTarget::Closed:
			SetSocialUi("Your party is closed. Open it to invite someone.", false);
			return;
		case Discord::InviteTarget::Full:
			SetSocialUi("Your party is full.", false);
			return;
		default:
			break;
		}

		const std::string visibility = SocialPartyVisibilityName(std::clamp(Dvar::Var("partyPrivacy").Get<int>(), 0, 2));

		if (visibility == "CLOSED")
		{
			SetSocialUi("Your party is closed. Open it to invite someone.", false);
			return;
		}

		RunSocialTask("Preparing the invite...", [discordId = user.discordId, playerId = user.isDiscordOnly ? std::string{} : user.id, visibility]() -> std::string
		{
			std::string failure;
			const auto partyId = PrepareOwnParty(visibility, failure);

			if (partyId.empty())
			{
				return failure;
			}

			if (!IsZwnetPartyId(partyId))
			{
				return "The party response was invalid.";
			}

			std::string joinSecret = "zwnet:" + partyId;

			if (visibility != "OPEN")
			{
				// The backend can only let someone it knows into an invite-only party.
				std::optional<nlohmann::json> response;

				if (IsPublicGuid(playerId))
				{
					response = SocialApiRequest("POST", "/zwnet/parties/" + partyId + "/join-capability", { { "player_id", playerId } });
				}

				joinSecret = response ? SocialJsonString(*response, "join_secret") : std::string{};

				if (!IsJoinCapabilitySecret(joinSecret))
				{
					return "Set your party to Open to invite Discord friends.";
				}
			}

			Scheduler::Once([discordId, partyId, joinSecret]
			{
				if (isSocialActive)
				{
					SendDiscordInvite(discordId, partyId, joinSecret);
				}
			}, Scheduler::Pipeline::MAIN);

			return "Sending the invite...";
		});
	}

	// The Discord sign-in is kept on this PC, encrypted for this Windows user, and
	// only ever sent to Discord. Everything below runs on the main thread.
	static std::optional<DiscordSocial::Tokens> discordTokens;
	static bool isDiscordRenewing = false;
	static int discordRenewFailures = 0;
	static std::chrono::steady_clock::time_point discordWaitUntil;

	static std::string DiscordSessionPath()
	{
		return (FileSystem::GetAppdataPath() / "discord.session").string();
	}

	static void StoreDiscordTokens()
	{
		if (!discordTokens)
		{
			std::error_code ignored;
			std::filesystem::remove(DiscordSessionPath(), ignored);
			return;
		}

		auto plain = nlohmann::json{ { "access", discordTokens->access }, { "refresh", discordTokens->refresh }, { "expires_at", discordTokens->expiresAt } }.dump();
		DATA_BLOB input{ static_cast<DWORD>(plain.size()), reinterpret_cast<BYTE*>(plain.data()) };
		DATA_BLOB output{};

		if (CryptProtectData(&input, L"ZW3 Discord friends", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output))
		{
			Utils::IO::WriteFile(DiscordSessionPath(), std::string(reinterpret_cast<char*>(output.pbData), output.cbData));
			LocalFree(output.pbData);
		}

		SecureZeroMemory(plain.data(), plain.size());
	}

	static void LoadDiscordTokens()
	{
		const auto encrypted = Utils::IO::ReadFile(DiscordSessionPath());

		if (encrypted.empty())
		{
			return;
		}

		DATA_BLOB input{ static_cast<DWORD>(encrypted.size()), reinterpret_cast<BYTE*>(const_cast<char*>(encrypted.data())) };
		DATA_BLOB output{};

		if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output))
		{
			return;
		}

		std::string plain(reinterpret_cast<char*>(output.pbData), output.cbData);
		SecureZeroMemory(output.pbData, output.cbData);
		LocalFree(output.pbData);

		const auto session = nlohmann::json::parse(plain, nullptr, false);
		SecureZeroMemory(plain.data(), plain.size());

		if (!session.is_object() || !session.contains("expires_at") || !session.at("expires_at").is_number_integer())
		{
			return;
		}

		DiscordSocial::Tokens tokens;
		tokens.access = SocialJsonString(session, "access");
		tokens.refresh = SocialJsonString(session, "refresh");
		tokens.expiresAt = session.at("expires_at").get<std::int64_t>();

		if (!tokens.access.empty() && !tokens.refresh.empty())
		{
			discordTokens = std::move(tokens);
		}
	}

	static void UseDiscordTokens(DiscordSocial::Tokens tokens)
	{
		discordTokens = std::move(tokens);
		discordRenewFailures = 0;
		discordLink = DiscordLink::Connected;
		StoreDiscordTokens();
		DiscordSocial::Connect(discordTokens->access);
	}

	static void ForgetDiscordTokens()
	{
		discordTokens.reset();
		discordLink = DiscordLink::NotConnected;
		StoreDiscordTokens();
		DiscordSocial::Disconnect();
	}

	// ---- Scrolling the friends list ----------------------------------------
	constexpr int socialWheelRows = 2;
	constexpr int mouseButton1 = 200;

	static std::atomic_int pendingWheel = 0;
	static std::atomic<std::int64_t> pendingWheelTime = 0;
	static bool isSocialScrollHeld = false;
	static float socialScrollHeldY = 0.0f;
	static float socialScrollHeldOffset = 0.0f;

	static std::int64_t SocialScrollClock()
	{
		return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
	}

	static int SocialMaxOffset()
	{
		return std::max(0, static_cast<int>(BuildSocialEntries().size()) - socialVisibleRows);
	}

	// Moves the window without changing the selection. Main thread.
	static void SetSocialListOffset(const int offset)
	{
		{
			std::lock_guard _(socialMutex);
			const auto next = static_cast<unsigned int>(std::clamp(offset, 0, SocialMaxOffset()));

			if (next == socialListOffset)
			{
				return;
			}

			socialListOffset = next;
			isSocialListFollowingSelection = false;
		}

		PublishSocialRosterState();
	}

	static void ScrollSocialList(const int rows)
	{
		int offset = 0;
		{
			std::lock_guard _(socialMutex);
			offset = static_cast<int>(socialListOffset);
		}

		SetSocialListOffset(offset + rows);
	}

	// A press on the scrollbar: on the handle it takes hold of it, elsewhere the
	// handle jumps there first.
	static void GrabSocialScroll(const int piece)
	{
		int offset = 0;
		{
			std::lock_guard _(socialMutex);
			offset = static_cast<int>(socialListOffset);

			if (piece < socialScrollHandleTop || piece >= socialScrollHandleTop + socialScrollHandleSize)
			{
				const int travel = std::max(1, socialScrollPieces - socialScrollHandleSize);
				const int top = std::clamp(piece - socialScrollHandleSize / 2, 0, travel);
				offset = static_cast<int>(std::lround(static_cast<float>(top * SocialMaxOffset()) / static_cast<float>(travel)));
			}
		}

		isSocialScrollHeld = true;
		socialScrollHeldY = Game::uiContext->cursor.y;
		socialScrollHeldOffset = static_cast<float>(offset);
		SetSocialListOffset(offset);
	}

	void Friends::OnMouseWheel(const int direction)
	{
		pendingWheel += direction;
		pendingWheelTime = SocialScrollClock();
	}

	// Main thread, every frame.
	static void UpdateSocialScroll()
	{
		if (!isSocialScrollHeld && pendingWheel == 0)
		{
			return;
		}

		auto* const menu = Game::Menus_FindByName(Game::uiContext, "popup_friends");

		if (!menu || !Game::Menu_IsVisible(Game::uiContext, menu))
		{
			isSocialScrollHeld = false;
			pendingWheel = 0;
			return;
		}

		// The menu gets the wheel first and clears this. Not every setup passes the
		// wheel on to menus, so what is still here after a moment is scrolled now.
		if (pendingWheel != 0 && SocialScrollClock() - pendingWheelTime >= 60)
		{
			ScrollSocialList(pendingWheel.exchange(0) * socialWheelRows);
		}

		if (!isSocialScrollHeld)
		{
			return;
		}

		if (!Game::playerKeys[0].keys[mouseButton1].down)
		{
			isSocialScrollHeld = false;
			return;
		}

		float offset = socialScrollHeldOffset;
		{
			std::lock_guard _(socialMutex);
			const float travel = static_cast<float>(std::max(1, socialScrollPieces - socialScrollHandleSize)) * socialScrollPieceHeight;
			offset += (Game::uiContext->cursor.y - socialScrollHeldY) * static_cast<float>(SocialMaxOffset()) / travel;
		}

		SetSocialListOffset(static_cast<int>(std::lround(offset)));
	}

	void Friends::RenewDiscordToken()
	{
		if (!isSocialActive || !discordTokens || isDiscordRenewing)
		{
			return;
		}

		isDiscordRenewing = true;

		DiscordSocial::Refresh(discordTokens->refresh, [refresh = discordTokens->refresh](std::optional<DiscordSocial::Tokens> tokens)
		{
			isDiscordRenewing = false;

			// Disconnected, or connected again by hand, while Discord was answering.
			if (!isSocialActive || !discordTokens || discordTokens->refresh != refresh)
			{
				return;
			}

			if (tokens)
			{
				UseDiscordTokens(std::move(*tokens));
				return;
			}

			// Being offline must not lose the sign-in. If ZW3's own service answers
			// and Discord still refuses, the player has to allow it again.
			if (isSocialRosterCurrent && ++discordRenewFailures >= 3)
			{
				ForgetDiscordTokens();
			}
		});
	}

	static void ConnectDiscordFriends()
	{
		if (!DiscordSocial::IsRunning() || discordLink != DiscordLink::NotConnected)
		{
			return;
		}

		discordLink = DiscordLink::Waiting;
		discordWaitUntil = std::chrono::steady_clock::now() + 2min;
		SetSocialUi("Approve ZW3 in Discord or your browser.", false);

		DiscordSocial::Authorize([](std::optional<DiscordSocial::Tokens> tokens)
		{
			if (!isSocialActive || discordLink != DiscordLink::Waiting)
			{
				return;
			}

			if (!tokens)
			{
				discordLink = DiscordLink::NotConnected;
				SetSocialUi("Discord wasn't connected. Try again.", false);
				return;
			}

			UseDiscordTokens(std::move(*tokens));
			SetSocialUi("Discord friends connected.", false);
		});
	}

	static void DisconnectDiscordFriends()
	{
		if (discordLink == DiscordLink::Connected)
		{
			ForgetDiscordTokens();
			SetSocialUi("Discord friends disconnected.", false);
		}
	}

	// Main thread, a few times a second.
	static void UpdateDiscordFriends()
	{
		using clock = std::chrono::steady_clock;
		static auto nextRequest = clock::time_point{};
		const auto now = clock::now();

		if (discordLink == DiscordLink::Waiting && now >= discordWaitUntil)
		{
			discordLink = DiscordLink::NotConnected;
			DiscordSocial::CancelAuthorize();
			SetSocialUi("Discord didn't answer. Try again.", false);
		}

		if (discordLink == DiscordLink::Unavailable && DiscordSocial::IsRunning())
		{
			LoadDiscordTokens();
			discordLink = discordTokens ? DiscordLink::Connected : DiscordLink::NotConnected;
		}

		const auto state = DiscordSocial::GetState();

		if (discordTokens && now >= nextRequest && (state == DiscordSocial::State::Off || state == DiscordSocial::State::Lost))
		{
			nextRequest = now + 60s;

			// The saved sign-in lasts a week; renew it when it's nearly over or didn't work.
			if (state == DiscordSocial::State::Off && discordTokens->expiresAt - std::time(nullptr) > 24 * 60 * 60)
			{
				DiscordSocial::Connect(discordTokens->access);
			}
			else
			{
				Friends::RenewDiscordToken();
			}
		}

		Dvar::Var("ui_social_discord").Set(static_cast<int>(discordLink.load()));

		const auto search = Dvar::Var("ui_social_search").Get<std::string>();
		{
			std::lock_guard _(socialMutex);
			const bool isFilterStale = discordLink != DiscordLink::Connected && socialFilter != SOCIAL_FILTER_ALL;

			if (search == socialSearch && !isFilterStale && DiscordSocial::GetRevision() == discordRowsRevision)
			{
				return;
			}

			if (search != socialSearch)
			{
				socialSearch = search;
				isSocialListFollowingSelection = true;
			}

			if (isFilterStale)
			{
				socialFilter = SOCIAL_FILTER_ALL;
			}

			RebuildSocialShown();
		}

		PublishSocialRosterState();
	}

	static std::string JoinFriendParty(const std::string& playerId, bool* joined = nullptr)
	{
		if (joined) *joined = false;
		const auto response = SocialApiRequest("POST", "/zwnet/parties/join-friend", { { "player_id", playerId } }, true);

		if (!response || !response->is_object() || response->contains("error"))
		{
			return SocialFailure("The friend's ZW3 party could not be joined.");
		}

		ZWNet::ResumeParty(*response);
		if (joined) *joined = true;
		return "Friend's party joined.";
	}

	// After leaving a match no friends menu is open to show the result.
	static void ToastSocialResult(const std::string& result)
	{
		Scheduler::Once([result]
		{
			if (isSocialActive)
			{
				Toast::Show("skullicon", "Friends", result, 5000);
			}
		}, Scheduler::Pipeline::MAIN);
	}

	static void StartJoiningFriend(const SocialFriend& user, const bool shouldToast)
	{
		RunSocialTask("Joining friend's ZW3 party...", [id = user.id, shouldToast]() -> std::string
		{
			bool joined = false;
			const auto result = JoinFriendParty(id, &joined);

			if (shouldToast)
			{
				ToastSocialResult(result);
			}

			if (!joined)
			{
				return result;
			}

			Scheduler::Once([]
			{
				if (isSocialActive)
				{
					Command::Execute("closemenu popup_friends", false);
				}
			}, Scheduler::Pipeline::MAIN);

			return result;
		});
	}

	static void StartAcceptingInvite(const IncomingPartyInvite& invite, const bool shouldToast)
	{
		RunSocialTask("Joining the ZW3 party...", [invite, shouldToast]() -> std::string
		{
			const auto response = SocialApiRequest("POST", "/zwnet/parties/" + invite.partyId + "/accept", nlohmann::json::object(), true);

			if (!response || !response->is_object())
			{
				const auto message = SocialFailure("The party invitation could not be accepted.");

				if (HasSocialFailureResolvedInvite())
				{
					MarkPartyInviteHandled(invite);
					ClosePartyInvitePopup();
				}

				if (shouldToast)
				{
					ToastSocialResult(message);
				}

				return message;
			}

			MarkPartyInviteHandled(invite);
			ZWNet::ResumeParty(*response);

			Scheduler::Once([]
			{
				if (!isSocialActive)
				{
					return;
				}

				Command::Execute("closemenu popup_social_game_invite", false);
				Command::Execute("closemenu popup_friends", false);
			}, Scheduler::Pipeline::MAIN);

			return "Party joined.";
		});
	}

	static std::optional<std::string> SelectedLobbyPlayerGuid()
	{
		const auto target = ToLowerAscii(Dvar::Var("zwnet_selected_player_guid").Get<std::string>());

		if (!IsPublicGuid(target))
		{
			return std::nullopt;
		}

		return target;
	}

	void Friends::UpdateUserInfo(::Steam::SteamID user)
	{
		std::lock_guard _(mutex);

		const auto entry = std::find_if(friendsList.begin(), friendsList.end(), [user](const Friend& candidate)
		{
			return candidate.userId.bits == user.bits;
		});

		if (entry == friendsList.end() || !::Steam::Proxy::SteamFriends)
		{
			return;
		}

		entry->name = ::Steam::Proxy::SteamFriends->GetFriendPersonaName(user);
		entry->online = ::Steam::Proxy::SteamFriends->GetFriendPersonaState(user) != 0;
		entry->cleanName = Utils::String::ToLower(TextRenderer::StripColors(entry->name));

		const std::string guid = GetPresence(user, "iw4x_guid");
		const std::string name = GetPresence(user, "iw4x_name");
		const std::string experience = GetPresence(user, "iw4x_experience");
		const std::string prestige = GetPresence(user, "iw4x_prestige");
		const std::string zombieRankLevel = GetPresence(user, "zw3_zombie_rank_level");
		const std::string zombieRankPrestige = GetPresence(user, "zw3_zombie_rank_prestige");

		if (!guid.empty())
		{
			entry->guid.bits = std::strtoull(guid.data(), nullptr, 16);
		}

		if (!name.empty())
		{
			entry->playerName = name;
		}

		if (!experience.empty())
		{
			entry->experience = std::atoi(experience.data());
		}

		if (!prestige.empty())
		{
			entry->prestige = std::atoi(prestige.data());
		}

		const auto zombieRank = Utils::ParseSocialRank(zombieRankLevel, zombieRankPrestige);
		entry->isZombieRankKnown = zombieRank.has_value();
		if (zombieRank)
		{
			entry->zombieRankLevel = zombieRank->first;
			entry->zombieRankPrestige = zombieRank->second;
		}
		else
		{
			entry->zombieRankLevel = 0;
			entry->zombieRankPrestige = 0;
		}

		const std::string server = GetPresence(user, "iw4x_server");
		const Network::Address oldAddress = entry->server;

		bool didComeOnline = IsOnline(entry->lastTime);
		entry->lastTime = static_cast<unsigned int>(std::atoi(GetPresence(user, "iw4x_playing").data()));
		didComeOnline = !didComeOnline && IsOnline(entry->lastTime);

		if (server.empty())
		{
			entry->server.SetType(Game::NA_BAD);
			entry->serverName.clear();
		}
		else if (entry->server != Network::Address(server))
		{
			entry->server = Network::Address(server);
			entry->serverName.clear();
		}

		const bool isLocalhost = entry->server.GetType() == Game::NA_LOOPBACK
			|| (entry->server.GetType() == Game::NA_IP && entry->server.GetIP() == 0x0100007F);

		if (isLocalhost)
		{
			entry->server.SetType(Game::NA_BAD);
		}
		else if (entry->server.GetType() != Game::NA_BAD && entry->server != oldAddress)
		{
			Node::Add(entry->server);
			Network::SendCommand(entry->server, "getinfo", Utils::Cryptography::Rand::GenerateChallenge());
		}

		SortList();

		const bool shouldNotify = cl_notifyFriendState.Get<bool>();

		if (didComeOnline && (!shouldNotify || !Game::CL_IsCgameInitialized(0)) && !ui_streamFriendly.Get<bool>())
		{
			Game::Material* material = CreateAvatar(user);

			Toast::Show(material, entry->name, "is playing IW4x", 3000, [material]
			{
				Materials::Delete(material, true);
			});
		}
	}

	void Friends::UpdateState()
	{
		if (cl_anonymous.Get<bool>() || IsInvisible())
		{
			return;
		}

		shouldUpdate = true;
	}

	void Friends::UpdateServer(const Network::Address& server, const std::string& hostname, const std::string& mapname)
	{
		std::lock_guard _(mutex);

		for (auto& entry : friendsList)
		{
			if (entry.server == server)
			{
				entry.serverName = hostname;
				entry.mapname = mapname;
			}
		}
	}

	void Friends::UpdateName()
	{
		SetPresence("iw4x_name", Dvar::Name.Get<std::string>());
		UpdateState();
	}

	void Friends::SetRawPresence(const char* key, const char* value)
	{
		if (::Steam::Proxy::SteamFriends)
		{
			::Steam::Proxy::SteamFriends->SetRichPresence(key, value);
		}
	}

	void Friends::ClearPresence(const std::string& key)
	{
		SetRawPresence(key.data(), nullptr);
	}

	void Friends::SetPresence(const std::string& key, const std::string& value)
	{
		if (!cl_anonymous.Get<bool>() && !IsInvisible())
		{
			SetRawPresence(key.data(), value.data());
		}
	}

	void Friends::RequestPresence(::Steam::SteamID user)
	{
		if (::Steam::Proxy::SteamFriends)
		{
			::Steam::Proxy::SteamFriends->RequestFriendRichPresence(user);
		}
	}

	std::string Friends::GetPresence(::Steam::SteamID user, const std::string& key)
	{
		if (!::Steam::Proxy::SteamFriends)
		{
			return {};
		}

		const char* const value = ::Steam::Proxy::SteamFriends->GetFriendRichPresence(user, key.data());

		if (!value)
		{
			return {};
		}

		return value;
	}

	void Friends::SetServer()
	{
		SetPresence("iw4x_server", Network::Address(*Game::clc_serverAddress).GetString());
		UpdateState();
	}

	void Friends::ClearServer()
	{
		ClearPresence("iw4x_server");
		UpdateState();
	}

	void Friends::CG_ParseServerInfo_Hk(int localClientNum)
	{
		reinterpret_cast<void(*)(int)>(parseServerInfoHooks[0].GetOriginal())(localClientNum);

		SetServer();
	}

	bool Friends::IsClientInParty([[maybe_unused]] int controller, int clientNum)
	{
		if (clientNum < 0 || clientNum >= static_cast<int>(std::size(Dedicated::playerGuids)))
		{
			return false;
		}

		std::lock_guard _(mutex);
		const ::Steam::SteamID guid = Dedicated::playerGuids[clientNum][0];

		for (const auto& entry : friendsList)
		{
			if (entry.guid.bits == guid.bits && IsOnline(entry.lastTime) && entry.online)
			{
				return true;
			}
		}

		return false;
	}

	void Friends::UpdateZombieRankPresence()
	{
		if (!::Steam::Proxy::SteamFriends)
		{
			return;
		}

		static std::optional<std::pair<int, int>> lastRank;
		static bool hasPublishedRankState = false;
		const auto rank = ReadLocalZombieRank();

		if (hasPublishedRankState && lastRank == rank)
		{
			return;
		}

		lastRank = rank;
		hasPublishedRankState = true;
		if (!rank)
		{
			ClearPresence("zw3_zombie_rank_level");
			ClearPresence("zw3_zombie_rank_prestige");
			UpdateState();
			return;
		}

		SetPresence("zw3_zombie_rank_level", std::to_string(rank->first));
		SetPresence("zw3_zombie_rank_prestige", std::to_string(rank->second));
		UpdateState();
	}

	bool Friends::TryGetZombieRankByGuid(const std::string& guid, int& level, int& prestige)
	{
		if (!IsPublicGuid(guid))
		{
			return false;
		}

		const auto guidValue = std::strtoull(guid.data(), nullptr, 16);

		std::lock_guard _(mutex);

		const auto entry = std::ranges::find_if(friendsList, [guidValue](const Friend& candidate)
		{
			return candidate.guid.bits == guidValue && candidate.isZombieRankKnown;
		});

		if (entry == friendsList.end())
		{
			return false;
		}

		level = entry->zombieRankLevel;
		prestige = entry->zombieRankPrestige;
		return true;
	}

	std::string Friends::GetLobbyPlayerRelationship(const std::string& guid)
	{
		const auto normalized = ToLowerAscii(guid);

		if (!IsPublicGuid(normalized))
		{
			return "UNAVAILABLE";
		}

		return LobbyPlayerRelationship(normalized);
	}

	void Friends::AuthorizeDiscordPartyJoin(const std::string& discordUserId, const std::string& partyId, std::function<void(std::optional<std::string>)> completion)
	{
		auto completeOnMain = [completion = std::move(completion)](std::optional<std::string> joinSecret) mutable
		{
			Scheduler::Once([completion = std::move(completion), joinSecret = std::move(joinSecret)]() mutable
			{
				if (completion)
				{
					completion(std::move(joinSecret));
				}
			}, Scheduler::Pipeline::MAIN);
		};

		const bool isDiscordId = !discordUserId.empty() && discordUserId.size() <= 32 && std::ranges::all_of(discordUserId, [](const unsigned char character)
		{
			return std::isdigit(character) != 0;
		});

		if (!isDiscordId || !IsZwnetPartyId(partyId))
		{
			completeOnMain(std::nullopt);
			return;
		}

		Scheduler::Once([discordUserId, partyId, completeOnMain = std::move(completeOnMain)]() mutable
		{
			std::optional<std::string> joinSecret;

			if (isSocialActive && TryRefreshSocialFriends())
			{
				std::string playerId;

				{
					std::lock_guard _(socialMutex);

					const auto found = std::ranges::find_if(socialFriends, [&discordUserId](const SocialFriend& candidate)
					{
						return candidate.discordId == discordUserId;
					});

					if (found != socialFriends.end())
					{
						playerId = found->id;
					}
				}

				std::optional<nlohmann::json> response;

				if (IsPublicGuid(playerId))
				{
					response = SocialApiRequest("POST", "/zwnet/parties/" + partyId + "/join-capability", { { "player_id", playerId } });
				}

				if (response && response->is_object())
				{
					auto candidate = SocialJsonString(*response, "join_secret");

					if (IsJoinCapabilitySecret(candidate))
					{
						joinSecret = std::move(candidate);
					}
				}
			}

			completeOnMain(std::move(joinSecret));
		}, Scheduler::Pipeline::ASYNC);
	}

	void Friends::UpdateRank()
	{
		static std::optional<int> levelValue;

		const int experience = Game::Live_GetXp(0);
		const int prestige = Game::Live_GetPrestige(0);
		const int level = (experience & 0xFFFFFF) | ((prestige & 0xFF) << 24);

		if (levelValue.has_value() && levelValue.value() == level)
		{
			return;
		}

		levelValue.emplace(level);

		SetPresence("iw4x_experience", std::to_string(experience));
		SetPresence("iw4x_prestige", std::to_string(prestige));
		UpdateState();
	}

	void Friends::UpdateFriends()
	{
		std::lock_guard _(mutex);

		isLoggedOn = ::Steam::Proxy::SteamUser_ && ::Steam::Proxy::SteamUser_->BLoggedOn();

		if (!::Steam::Proxy::SteamFriends)
		{
			return;
		}

		if (Game::Sys_IsMainThread())
		{
			Game::UI_UpdateArenas();
		}

		const int count = ::Steam::Proxy::SteamFriends->GetFriendCount(friendFlagImmediate);

		Proto::Friends::List list;
		list.ParseFromString(Utils::IO::ReadFile("players/friends.dat"));

		std::vector<Friend> steamFriends;

		for (int i = 0; i < count; ++i)
		{
			const ::Steam::SteamID id = ::Steam::Proxy::SteamFriends->GetFriendByIndex(i, friendFlagImmediate);

			Friend entry{};
			entry.userId = id;
			entry.server.SetType(Game::NA_BAD);

			for (const auto& storedFriend : list.friends())
			{
				if (entry.userId.bits == std::strtoull(storedFriend.steamid().data(), nullptr, 16))
				{
					entry.playerName = storedFriend.name();
					entry.experience = static_cast<int>(storedFriend.experience());
					entry.prestige = static_cast<int>(storedFriend.prestige());
					entry.guid.bits = std::strtoull(storedFriend.guid().data(), nullptr, 16);
					break;
				}
			}

			const auto oldEntry = std::find_if(friendsList.begin(), friendsList.end(), [id](const Friend& candidate)
			{
				return candidate.userId.bits == id.bits;
			});

			if (oldEntry != friendsList.end())
			{
				entry = *oldEntry;
			}
			else
			{
				friendsList.push_back(entry);
			}

			steamFriends.push_back(entry);
		}

		for (auto i = friendsList.begin(); i != friendsList.end();)
		{
			const ::Steam::SteamID id = i->userId;

			const auto steamEntry = std::find_if(steamFriends.begin(), steamFriends.end(), [id](const Friend& candidate)
			{
				return candidate.userId.bits == id.bits;
			});

			if (steamEntry == steamFriends.end())
			{
				i = friendsList.erase(i);
				continue;
			}

			*i = *steamEntry;
			++i;

			UpdateUserInfo(id);
			RequestPresence(id);
		}
	}

	unsigned int Friends::GetFriendCount()
	{
		return static_cast<unsigned int>(friendsList.size());
	}

	const char* Friends::GetFriendText(unsigned int index, int column)
	{
		std::lock_guard _(mutex);

		if (index >= friendsList.size())
		{
			return "";
		}

		const auto& user = friendsList[index];

		switch (column)
		{
		case 0:
			return Utils::String::VA("%i", Game::CL_GetRankForXp(user.experience) + 1);

		case 1:
			if (user.playerName.empty() || user.name == user.playerName)
			{
				return Utils::String::VA("%s", user.name.data());
			}

			return Utils::String::VA("%s ^7(%s^7)", user.name.data(), user.playerName.data());

		case 2:
			if (!user.online)
			{
				return "Offline";
			}

			if (!IsOnline(user.lastTime))
			{
				return "Online";
			}

			if (user.server.GetType() == Game::NA_BAD)
			{
				return "Playing IW4x";
			}

			if (user.serverName.empty())
			{
				return Utils::String::VA("Playing on %s", user.server.GetCString());
			}

			return Utils::String::VA("Playing %s on %s", Localization::LocalizeMapName(user.mapname.data()), user.serverName.data());

		default:
			return "";
		}
	}

	void Friends::SelectFriend(unsigned int index)
	{
		std::lock_guard _(mutex);

		if (index >= friendsList.size())
		{
			return;
		}

		currentFriend = index;
	}

	int Friends::GetGame(::Steam::SteamID user)
	{
		::Steam::FriendGameInfo info{};

		if (!::Steam::Proxy::SteamFriends || !::Steam::Proxy::SteamFriends->GetFriendGamePlayed(user, &info))
		{
			return 0;
		}

		return static_cast<int>(info.m_gameID.appID);
	}

	bool Friends::IsInvisible()
	{
		return initialState == personaStateInvisible;
	}

	void Friends::UpdateTimeStamp()
	{
		if (::Steam::Proxy::SteamUtils)
		{
			SetPresence("iw4x_playing", std::to_string(::Steam::Proxy::SteamUtils->GetServerRealTime()));
		}

		SetPresence("iw4x_guid", Utils::String::VA("%llX", ::Steam::User::LocalId().bits));
	}

	bool Friends::IsOnline(std::uint64_t timeStamp)
	{
		if (!::Steam::Proxy::SteamUtils)
		{
			return false;
		}

		constexpr std::uint64_t duration = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::minutes(5)).count();

		return (::Steam::Proxy::SteamUtils->GetServerRealTime() - timeStamp) < duration;
	}

	void Friends::StoreFriendsList()
	{
		std::lock_guard _(mutex);

		if (!isLoggedOn)
		{
			return;
		}

		Proto::Friends::List list;

		for (const auto& entry : friendsList)
		{
			Proto::Friends::Friend* friendEntry = list.add_friends();

			friendEntry->set_steamid(Utils::String::VA("%llX", entry.userId.bits));
			friendEntry->set_guid(Utils::String::VA("%llX", entry.guid.bits));
			friendEntry->set_name(entry.playerName);
			friendEntry->set_experience(static_cast<std::uint32_t>(entry.experience));
			friendEntry->set_prestige(static_cast<std::uint32_t>(entry.prestige));
		}

		Utils::IO::WriteFile("players/friends.dat", list.SerializeAsString());
	}

	Game::Material* Friends::CreateAvatar(::Steam::SteamID user)
	{
		if (!::Steam::Proxy::SteamUtils || !::Steam::Proxy::SteamFriends)
		{
			return nullptr;
		}

		const int index = ::Steam::Proxy::SteamFriends->GetMediumFriendAvatar(user);

		std::uint32_t width = 0;
		std::uint32_t height = 0;

		if (index <= 0 || !::Steam::Proxy::SteamUtils->GetImageSize(index, &width, &height) || !width || !height)
		{
			return nullptr;
		}

		Game::GfxImage* image = Materials::CreateImage(Utils::String::VA("texture_%llX", user.bits), width, height, 1, 0x1000003, D3DFMT_A8R8G8B8);

		if (!image->texture.map)
		{
			Materials::DeleteImage(image);
			return nullptr;
		}

		D3DLOCKED_RECT lockedRect;
		image->texture.map->LockRect(0, &lockedRect, nullptr, 0);

		auto* const buffer = static_cast<unsigned char*>(lockedRect.pBits);
		::Steam::Proxy::SteamUtils->GetImageRGBA(index, buffer, static_cast<int>(width * height * 4));

		for (std::uint32_t i = 0; i < width * height * 4; i += 4)
		{
			std::swap(buffer[i + 0], buffer[i + 2]);
		}

		buffer[3] = 0;
		buffer[(width - 1) * 4 + 3] = 0;
		buffer[((height - 1) * width * 4) + 3] = 0;
		buffer[((height - 1) * width * 4) + (width - 1) * 4 + 3] = 0;

		image->texture.map->UnlockRect(0);

		return Materials::Create(Utils::String::VA("avatar_%llX", user.bits), image);
	}

	static void ShowFriendsList()
	{
		Command::Execute("openmenu popup_friends", true);
	}

	bool Friends::TryInstallHooks()
	{
		const std::uintptr_t parseServerInfoCalls[] = { CG_Init_CG_ParseServerInfoCall, CL_RestartCGame_CG_ParseServerInfoCall };

		if (!Utils::Hook::BranchesTo(Steam_ShowFriendsList_Thunk, Steam_ShowFriendsList, HOOK_JUMP)
			|| !Utils::Hook::MatchesBytes(CL_ClientIsInMyParty, clientIsInMyPartyEntry, sizeof(clientIsInMyPartyEntry))
			|| !Utils::Hook::BranchesTo(parseServerInfoCalls[0], CG_ParseServerInfo, HOOK_CALL)
			|| !Utils::Hook::BranchesTo(parseServerInfoCalls[1], CG_ParseServerInfo, HOOK_CALL))
		{
			Logger::Error("friends: a site does not read as expected, no friends\n");
			return false;
		}

		bool isSeated = showFriendsListHook.Initialize(Steam_ShowFriendsList_Thunk, reinterpret_cast<void*>(ShowFriendsList), HOOK_JUMP)->Install()->IsInstalled();
		isSeated = clientInPartyHook.Initialize(CL_ClientIsInMyParty, reinterpret_cast<void*>(IsClientInParty), HOOK_JUMP)->Install()->IsInstalled() && isSeated;

		for (std::size_t i = 0; i < std::size(parseServerInfoCalls); ++i)
		{
			isSeated = parseServerInfoHooks[i].Initialize(parseServerInfoCalls[i], reinterpret_cast<void*>(CG_ParseServerInfo_Hk), HOOK_CALL)->Install()->IsInstalled() && isSeated;
		}

		if (!isSeated)
		{
			showFriendsListHook.Uninstall();
			clientInPartyHook.Uninstall();

			for (auto& hook : parseServerInfoHooks)
			{
				hook.Uninstall();
			}

			Logger::Error("friends: could not seat every hook, no friends\n");
			return false;
		}

		showFriendsListHook.Quick();
		clientInPartyHook.Quick();

		for (auto& hook : parseServerInfoHooks)
		{
			hook.Quick();
		}

		return true;
	}

	Friends::Friends()
	{
		isLoggedOn = false;

		if (Dedicated::IsEnabled())
		{
			return;
		}

		if (!TryInstallHooks())
		{
			return;
		}

		::Steam::Proxy::RegisterCallback(336, [](void* data)
		{
			const auto* const update = static_cast<FriendRichPresenceUpdate*>(data);
			UpdateUserInfo(update->m_steamIDFriend);
		});

		::Steam::Proxy::RegisterCallback(304, [](void* data)
		{
			const auto* const state = static_cast<PersonaStateChange*>(data);
			RequestPresence(state->m_ulSteamID);
		});

		Events::OnSteamDisconnect(ClearServer);

		Command::Add("social_fields", []
		{
			std::lock_guard _(socialFieldsMutex);
			Logger::Print("Social profile fields: {}\n", socialOwnFields.empty() ? "none yet" : socialOwnFields);
			Logger::Print("Social friend fields: {}\n", socialFriendFields.empty() ? "none yet" : socialFriendFields);
		});

		UIScript::Add("LoadFriends", [](const UIScript::Token&)
		{
			UpdateFriends();
		});

		UIScript::Add("RefreshFriends", [](const UIScript::Token&)
		{
			UpdateFriends();

			// Set now so the menu shows "loading" on its first frame, not "unavailable".
			Dvar::Var("ui_social_invite_busy").Set(true);

			RunSocialTask("Refreshing ZW3 friends...", []() -> std::string
			{
				const bool areFriendsRefreshed = TryRefreshSocialFriends();
				const bool areRequestsRefreshed = TryRefreshIncomingRequests();

				if (areFriendsRefreshed && areRequestsRefreshed)
				{
					return "Friends and requests updated.";
				}

				if (areFriendsRefreshed)
				{
					return "Friends updated; requests are temporarily unavailable.";
				}

				return "The ZW3 friends service is unavailable.";
			});
		});

		// Controller list navigation: step the selection one row and keep the
		// listbox cursor and scroll position in sync, so the menu knows the edges.
		UIScript::Add("SocialFriendStep", [](const UIScript::Token& token)
		{
			const int step = std::clamp(token.Get<int>(), -socialVisibleRows, socialVisibleRows);
			{
				std::lock_guard _(socialMutex);
				if (socialShown.empty() || step == 0)
				{
					return;
				}

				const auto last = static_cast<int>(socialShown.size()) - 1;
				currentSocialFriend = static_cast<unsigned int>(std::clamp(static_cast<int>(currentSocialFriend) + step, 0, last));
				isSocialListFollowingSelection = true;
			}

			Game::SND_PlayLocalSoundAliasByName(0, "mouse_over", 0);
			PublishSocialRosterState();
		});

		// Mouse: clicking a card selects that friend; clicking a section header does nothing.
		UIScript::Add("SocialSelectRow", [](const UIScript::Token& token)
		{
			const int row = token.Get<int>();
			if (row < 0 || row >= socialVisibleRows)
			{
				return;
			}

			{
				std::lock_guard _(socialMutex);
				const auto entries = BuildSocialEntries();
				const auto position = socialListOffset + static_cast<unsigned int>(row);
				if (position >= entries.size() || entries[position].isHeader)
				{
					return;
				}

				currentSocialFriend = entries[position].friendIndex;
				isSocialListFollowingSelection = true;
			}

			PublishSocialRosterState();
		});

		UIScript::Add("SocialFilter", [](const UIScript::Token& token)
		{
			{
				std::lock_guard _(socialMutex);
				socialFilter = std::clamp(token.Get<int>(), 0, 2);
				socialListOffset = 0;
				isSocialListFollowingSelection = true;
				RebuildSocialShown();
			}

			PublishSocialRosterState();
		});

		UIScript::Add("ConnectDiscordFriends", [](const UIScript::Token&)
		{
			ConnectDiscordFriends();
		});

		UIScript::Add("DisconnectDiscordFriends", [](const UIScript::Token&)
		{
			DisconnectDiscordFriends();
		});

		// Mouse wheel, Page Up and Page Down.
		UIScript::Add("SocialScroll", [](const UIScript::Token& token)
		{
			pendingWheel = 0;
			ScrollSocialList(std::clamp(token.Get<int>(), -socialVisibleRows, socialVisibleRows));
		});

		UIScript::Add("SocialScrollGrab", [](const UIScript::Token& token)
		{
			GrabSocialScroll(std::clamp(token.Get<int>(), 0, socialScrollPieces - 1));
		});

		UIScript::Add("SocialRequestStep", [](const UIScript::Token& token)
		{
			const int step = std::clamp(token.Get<int>(), -1, 1);
			{
				std::lock_guard _(socialMutex);
				if (incomingRequests.empty() || step == 0)
				{
					return;
				}

				const auto last = static_cast<int>(incomingRequests.size()) - 1;
				currentIncomingRequest = static_cast<unsigned int>(std::clamp(static_cast<int>(currentIncomingRequest) + step, 0, last));
			}

			Game::SND_PlayLocalSoundAliasByName(0, "mouse_over", 0);
			PublishIncomingRequestSelection();
		});

		UIScript::Add("LoadFriendRequests", [](const UIScript::Token&)
		{
			RunSocialTask("Refreshing friend requests...", []() -> std::string
			{
				if (TryRefreshIncomingRequests())
				{
					return "Friend requests updated.";
				}

				return "Friend requests are temporarily unavailable.";
			});
		});

		UIScript::Add("AddFriendFromDvar", [](const UIScript::Token&)
		{
			const auto target = ToLowerAscii(Dvar::Var("ui_social_friend_guid").Get<std::string>());

			if (!IsPublicGuid(target))
			{
				SetSocialUi("Enter the 16-character public ZW3 GUID.", false);
				return;
			}

			RunSocialTask("Sending friend request...", [target]() -> std::string
			{
				if (!SocialApiRequest("POST", "/social/friends/request", { { "guid", target } }, true))
				{
					return "The friend request could not be sent.";
				}

				Scheduler::Once([]
				{
					if (isSocialActive)
					{
						Dvar::Var("ui_social_friend_guid").Set("");
					}
				}, Scheduler::Pipeline::MAIN);

				TryRefreshIncomingRequests();
				return "Friend request sent.";
			});
		});

		UIScript::Add("RefreshSelectedLobbyPlayer", [](const UIScript::Token&)
		{
			// Now, so the card never opens with the last player on it.
			PublishSelfState();

			const auto target = SelectedLobbyPlayerGuid();

			if (!target)
			{
				Dvar::Var("zwnet_selected_player_relationship").Set("UNAVAILABLE");
				return;
			}

			const auto cachedRelationship = LobbyPlayerRelationship(*target);
			Dvar::Var("zwnet_selected_player_relationship").Set(cachedRelationship);

			if (cachedRelationship == "SELF")
			{
				return;
			}

			Scheduler::Once([target = *target, cachedRelationship]
			{
				const bool areFriendsRefreshed = TryRefreshSocialFriends();
				const bool areRequestsRefreshed = TryRefreshIncomingRequests();

				if (!areFriendsRefreshed && !areRequestsRefreshed && cachedRelationship == "AVAILABLE")
				{
					SetLobbyPlayerRelationship(target, "UNAVAILABLE");
					return;
				}

				SetLobbyPlayerRelationship(target, LobbyPlayerRelationship(target));
			}, Scheduler::Pipeline::ASYNC);
		});

		UIScript::Add("AddSelectedLobbyPlayer", [](const UIScript::Token&)
		{
			const auto target = SelectedLobbyPlayerGuid();

			if (!target)
			{
				SetSocialUi("The selected player identity is unavailable.", false);
				return;
			}

			const auto relationship = LobbyPlayerRelationship(*target);
			Dvar::Var("zwnet_selected_player_relationship").Set(relationship);

			static const std::unordered_map<std::string, std::string> refusals =
			{
				{ "SELF", "You cannot add your own profile." },
				{ "FRIEND", "This player is already your friend." },
				{ "INCOMING_REQUEST", "This player already sent you a friend request." },
				{ "PENDING", "Your friend request is already pending." },
			};

			const auto refusal = refusals.find(relationship);

			if (refusal != refusals.end())
			{
				SetSocialUi(refusal->second, false);
				return;
			}

			if (isSocialBusy.load())
			{
				SetSocialUi("A social request is already running.", true);
				return;
			}

			Dvar::Var("zwnet_selected_player_relationship").Set("PENDING");

			RunSocialTask("Sending friend request...", [target = *target]() -> std::string
			{
				if (!SocialApiRequest("POST", "/social/friends/request", { { "guid", target } }, true))
				{
					{
						std::lock_guard _(socialMutex);
						pendingOutgoingFriends.erase(target);
					}

					SetLobbyPlayerRelationship(target, "AVAILABLE");
					return "The friend request could not be sent.";
				}

				{
					std::lock_guard _(socialMutex);
					pendingOutgoingFriends.insert(target);
				}

				SetLobbyPlayerRelationship(target, "PENDING");
				return "Friend request sent.";
			});
		});

		UIScript::Add("AcceptFriendRequest", [](const UIScript::Token&)
		{
			const auto request = SelectedIncomingRequest();

			if (!request)
			{
				SetSocialUi("Select an incoming friend request first.", false);
				return;
			}

			RunSocialTask("Accepting friend request...", [request]() -> std::string
			{
				if (!SocialApiRequest("POST", "/social/friends/accept", { { "request_id", request->requestId } }, true))
				{
					return "The friend request could not be accepted.";
				}

				const bool areFriendsRefreshed = TryRefreshSocialFriends();
				const bool areRequestsRefreshed = TryRefreshIncomingRequests();

				if (areFriendsRefreshed && areRequestsRefreshed)
				{
					return "Friend request accepted.";
				}

				return "Request accepted; the lists will refresh shortly.";
			});
		});

		UIScript::Add("RemoveSelectedFriend", [](const UIScript::Token&)
		{
			if (isSocialBusy.load() || !pendingFriendRemovalDiscordId.empty())
			{
				return;
			}

			const auto user = SelectedSocialFriend();

			if (!user)
			{
				SetSocialUi("Select a ZW3 friend first.", false);
				return;
			}

			if (user->isDiscordOnly)
			{
				SetSocialUi("Discord friends can only be removed in Discord.", false);
				return;
			}

			if (user->discordId.empty())
			{
				SetSocialUi("The Stats friend response has no removable Discord identity.", false);
				return;
			}

			pendingFriendRemovalDiscordId = user->discordId;
			Dvar::Var("ui_social_remove_friend_name").Set(user->displayName);

			if (!Game::Menus_OpenByName(Game::uiContext, "popup_social_remove_friend"))
			{
				pendingFriendRemovalDiscordId.clear();
				SetSocialUi("The remove friend confirmation could not be opened.", false);
			}
		});

		UIScript::Add("CancelRemoveFriend", [](const UIScript::Token&)
		{
			pendingFriendRemovalDiscordId.clear();
		});

		UIScript::Add("ConfirmRemoveFriend", [](const UIScript::Token&)
		{
			auto discordId = std::exchange(pendingFriendRemovalDiscordId, {});
			if (discordId.empty())
			{
				return;
			}

			RunSocialTask("Removing friend...", [discordId = std::move(discordId)]() -> std::string
			{
				if (!SocialApiRequest("POST", "/social/friends/remove", { { "discord_user_id", discordId } }, true))
				{
					return "The friend could not be removed.";
				}

				if (TryRefreshSocialFriends())
				{
					return "Friend removed.";
				}

				return "Friend removed; the list will refresh shortly.";
			});
		});

		UIScript::Add("JoinSelectedFriend", [](const UIScript::Token&)
		{
			// The menu leaves the match when this is set, so start from no.
			Dvar::Var("ui_social_leave_for_join").Set(false);

			const auto user = SelectedSocialFriend();

			if (!user)
			{
				SetSocialUi("Select a ZW3 friend first.", false);
				return;
			}

			if (!user->isJoinable || !IsZwnetPartyId(user->zwnetPartyId))
			{
				SetSocialUi("This friend's ZW3 party is not currently joinable.", false);
				return;
			}

			switch (ConfirmLeaveForJoin(user->id))
			{
			case LeaveForJoin::NeedsConfirm:
				SetSocialUi("This leaves your current match. Select JOIN again to confirm.", false);
				return;
			case LeaveForJoin::Confirmed:
				RunAfterLeavingMatch([user] { StartJoiningFriend(*user, true); });
				return;
			default:
				StartJoiningFriend(*user, false);
			}
		});

		UIScript::Add("InviteSelectedFriend", [](const UIScript::Token&)
		{
			const auto user = SelectedSocialFriend();

			if (!user)
			{
				SetSocialUi("Select a ZW3 friend first.", false);
				return;
			}
			if (user->isDiscordFriend && !user->online)
			{
				InviteThroughDiscord(*user);
				return;
			}
			if (!isSocialRosterCurrent || !user->online)
			{
				SetSocialUi(isSocialRosterCurrent ? "This friend is offline." : "Friend status is temporarily unavailable. Refresh and try again.", false);
				return;
			}

			const std::string visibility = SocialPartyVisibilityName(std::clamp(Dvar::Var("partyPrivacy").Get<int>(), 0, 2));

			RunSocialTask("Preparing party invitation...", [user, visibility]() -> std::string
			{
				std::string failure;
				const auto partyId = PrepareOwnParty(visibility, failure);

				if (partyId.empty())
				{
					return failure;
				}

				if (SocialApiRequest("POST", "/zwnet/parties/" + partyId + "/invite", { { "player_id", user->id } }, true))
				{
					return "Party invitation sent.";
				}

				return SocialFailure("The party invitation could not be sent.");
			});
		});

		UIScript::Add("ConfirmGameInvite", [](const UIScript::Token&)
		{
			// The menu leaves the match when this is set, so start from no.
			Dvar::Var("ui_social_leave_for_join").Set(false);

			const auto invite = SelectedPartyInvite();

			if (!invite)
			{
				ClosePartyInvitePopup();
				return;
			}

			switch (ConfirmLeaveForJoin(PartyInviteSignature(*invite)))
			{
			case LeaveForJoin::NeedsConfirm:
				Dvar::Var("ui_social_game_invite_details").Set("Leaves this match. Press again.");
				return;
			case LeaveForJoin::Confirmed:
				RunAfterLeavingMatch([invite] { StartAcceptingInvite(*invite, true); });
				return;
			default:
				StartAcceptingInvite(*invite, false);
			}
		});

		UIScript::Add("ShowPartyInvite", [](const UIScript::Token&)
		{
			if (const auto invite = SelectedPartyInvite())
			{
				ShowPartyInvite(*invite);
			}
		});

		UIScript::Add("DeclineGameInvite", [](const UIScript::Token&)
		{
			const auto invite = SelectedPartyInvite();

			if (!invite)
			{
				ClosePartyInvitePopup();
				return;
			}

			RunSocialTask("Declining the party invitation...", [invite]() -> std::string
			{
				if (!SocialApiRequest("POST", "/zwnet/parties/" + invite->partyId + "/decline", nlohmann::json::object(), true))
				{
					return SocialFailure("The party invitation could not be declined.");
				}

				MarkPartyInviteHandled(*invite);
				ClosePartyInvitePopup();
				return "Party invitation declined.";
			});
		});

		UIScript::Add("CloseGameInvitePopup", [](const UIScript::Token&)
		{
			const auto invite = SelectedPartyInvite();

			if (!invite)
			{
				return;
			}

			MarkPartyInviteHandled(*invite);

			Scheduler::Once([invite]
			{
				SocialApiRequest("POST", "/zwnet/parties/" + invite->partyId + "/decline", nlohmann::json::object(), true);
			}, Scheduler::Pipeline::ASYNC);
		});

		UIScript::Add("JoinFriend", [](const UIScript::Token&)
		{
			std::string selectedGuid;
			std::optional<Network::Address> server;

			{
				std::lock_guard _(mutex);

				if (currentFriend >= friendsList.size())
				{
					return;
				}

				const auto& selected = friendsList[currentFriend];
				selectedGuid = std::format("{:016x}", selected.guid.bits);

				if (selected.online && selected.server.GetType() != Game::NA_BAD)
				{
					server = selected.server;
				}
			}

			std::optional<SocialFriend> socialUser;

			{
				std::lock_guard _(socialMutex);

				const auto found = std::ranges::find_if(socialFriends, [&selectedGuid](const SocialFriend& candidate)
				{
					return candidate.guid == selectedGuid;
				});

				if (found != socialFriends.end())
				{
					socialUser = *found;
				}
			}

			if (socialUser && IsZwnetPartyId(socialUser->zwnetPartyId))
			{
				RunSocialTask("Joining friend's ZW3 party...", [socialUser]() -> std::string
				{
					return JoinFriendParty(socialUser->id);
				});

				return;
			}

			if (server)
			{
				Scheduler::Once([server = *server]
				{
					if (isSocialActive)
					{
						Party::Connect(server);
					}
				}, Scheduler::Pipeline::MAIN);
			}
			else
			{
				Game::SND_PlayLocalSoundAliasByName(0, "exit_prestige", 0);
			}
		});

		Scheduler::Loop([]
		{
			static Utils::Time::Interval timeInterval;
			static Utils::Time::Interval sortInterval;
			static Utils::Time::Interval stateInterval;
			static Utils::Time::Interval zombieRankInterval;

			if (Game::LiveStorage_DoWeHaveStats(0))
			{
				UpdateRank();
			}

			if (zombieRankInterval.Elapsed(std::chrono::seconds(2)))
			{
				zombieRankInterval.Update();
				UpdateZombieRankPresence();
			}

			if (timeInterval.Elapsed(std::chrono::minutes(2)))
			{
				timeInterval.Update();
				UpdateTimeStamp();
				UpdateState();
			}

			if (stateInterval.Elapsed(std::chrono::seconds(5)))
			{
				stateInterval.Update();

				if (shouldUpdate)
				{
					shouldUpdate = false;
					UpdateState();
				}
			}

			if (sortInterval.Elapsed(std::chrono::seconds(1)))
			{
				sortInterval.Update();

				if (shouldSort)
				{
					shouldSort = false;
					SortList(true);
				}
			}
		}, Scheduler::Pipeline::CLIENT);

		UIFeeder::Add(61.0f, GetFriendCount, GetFriendText, SelectFriend);
		UIFeeder::Add(socialFriendFeeder, GetSocialFriendCount, GetSocialFriendText, SelectSocialFriend);
		UIFeeder::Add(socialRequestFeeder, GetIncomingRequestCount, GetIncomingRequestText, SelectIncomingRequest);

		Scheduler::Loop([]
		{
			if (isSocialActive)
			{
				PublishSelfState();
			}
		}, Scheduler::Pipeline::MAIN, 1s);

		Scheduler::Loop([]
		{
			if (isSocialActive)
			{
				UpdateSocialScroll();
			}
		}, Scheduler::Pipeline::MAIN);

		// Quick, so the menu follows a sign-in as it happens.
		Scheduler::Loop([]
		{
			if (isSocialActive)
			{
				PublishSocialAuthState();
				UpdateDiscordFriends();
			}
		}, Scheduler::Pipeline::MAIN, 250ms);

		// Live roster: a quick refresh while the friends popup is open, and a slower
		// one in the background so status changes still raise a toast.
		Scheduler::Loop([]
		{
			using clock = std::chrono::steady_clock;
			static auto lastRefresh = clock::time_point{};

			if (!isSocialActive || isSocialBusy || isSocialRefreshBusy)
			{
				return;
			}

			auto* const menu = Game::Menus_FindByName(Game::uiContext, "popup_friends");
			const bool isMenuOpen = menu && Game::Menu_IsVisible(Game::uiContext, menu);

			int intervalSeconds = isMenuOpen
				? Dvar::Var("ui_social_live_interval").Get<int>()
				: Dvar::Var("cl_socialPresenceInterval").Get<int>();

			// Zero turns background polling off.
			if (!isMenuOpen && intervalSeconds <= 0)
			{
				return;
			}

			// In a match it only keeps the last online times honest, so go easy.
			if (!isMenuOpen && Game::CL_IsCgameInitialized(0))
			{
				intervalSeconds = std::max(intervalSeconds, 60);
			}

			intervalSeconds = std::max(intervalSeconds, 2);
			const auto now = clock::now();

			if (now - lastRefresh < std::chrono::seconds(intervalSeconds) || isSocialRefreshBusy.exchange(true))
			{
				return;
			}

			lastRefresh = now;

			// Requests change far less often than statuses, but the profile card
			// shows them, so they are checked in the background too.
			static unsigned int refreshCount = 0;
			const bool shouldRefreshRequests = refreshCount++ % (isMenuOpen ? 3 : 2) == 0;

			Scheduler::Once([shouldRefreshRequests]
			{
				if (isSocialActive)
				{
					TryRefreshSocialFriends();

					if (shouldRefreshRequests)
					{
						TryRefreshIncomingRequests();
					}
				}

				isSocialRefreshBusy = false;
			}, Scheduler::Pipeline::ASYNC);
		}, Scheduler::Pipeline::MAIN, 1s);

		Scheduler::Loop([]
		{
			try
			{
				PollPartyInvites();
			}
			catch (const std::exception&)
			{
				isPartyInvitePollBusy = false;
			}
		}, Scheduler::Pipeline::ASYNC, 5s);

		Scheduler::OnShutdown([]
		{
			{
				std::lock_guard _(socialMutex);
				SaveSocialLastSeen(true);
			}

			isSocialActive = false;
			isSocialBusy = false;
			StoreFriendsList();
			ClearPresence("iw4x_server");
			ClearPresence("iw4x_playing");
		});

		Scheduler::OnGameInitialized([]
		{
			Dvar::Register("ui_social_status_message", "ZW3 social is ready.", Game::DVAR_NONE, "Stable, non-technical status shown by the ZW3 social menu");
			Dvar::Register("ui_social_invite_busy", false, Game::DVAR_NONE, "Prevents duplicate ZW3 social menu actions");
			Dvar::Register("ui_social_friend_count", 0, 0, 4096, Game::DVAR_NONE, "Authoritative friend roster size");
			Dvar::Register("ui_social_request_count", -1, -1, 128, Game::DVAR_NONE, "Incoming request count, or -1 when unavailable");
			Dvar::Register("ui_social_auth", 0, 0, 3, Game::DVAR_NONE, "Friends menu sign-in state: 0 ready, 1 signing in, 2 sign-in required, 3 account link required");
			Dvar::Register("ui_social_roster_current", false, Game::DVAR_NONE, "Friend roster has current data");
			Dvar::Register("ui_social_selected_name", "", Game::DVAR_NONE, "Selected friend's display name");
			Dvar::Register("ui_social_selected_removable", false, Game::DVAR_NONE, "Selected friend has a removable identity");
			Dvar::Register("ui_social_roster_summary","LOADING FRIENDS...",Game::DVAR_NONE,"Counts from the current authoritative friend roster");
			Dvar::Register("ui_social_selected_joinable",false,Game::DVAR_NONE,"Selected friend has a supported current join target");
			Dvar::Register("ui_social_selected_invitable", false, Game::DVAR_NONE, "Selected friend is online and can receive a party invitation");
			Dvar::Register("ui_social_selected_join_reason","Select a ZW3 friend first.",Game::DVAR_NONE,"Reason for the selected friend's join availability");
			Dvar::Register("ui_social_selected_index", -1, -1, 4096, Game::DVAR_NONE, "Roster row of the selected friend, or -1");
			Dvar::Register("ui_social_request_index", -1, -1, 128, Game::DVAR_NONE, "Row of the selected incoming friend request, or -1");
			RegisterSocialRowDvars();
			Dvar::Register("ui_social_selected_presence", "", Game::DVAR_NONE, "Selected friend's Discord-style status with its colored dot");
			Dvar::Register("ui_social_selected_activity", "", Game::DVAR_NONE, "Selected friend's live activity line");
			Dvar::Register("ui_social_online_count", 0, 0, 4096, Game::DVAR_NONE, "Friends online in ZW3 or on Discord");
			Dvar::Register("ui_social_live_interval", 3, 2, 60, Game::DVAR_ARCHIVE, "Seconds between friend status refreshes while the friends menu is open");
			Dvar::Register("cl_socialPresenceInterval", 30, 0, 600, Game::DVAR_ARCHIVE, "Seconds between background friend status refreshes outside a match, 0 to disable");
			Dvar::Register("cl_socialNotifications", true, Game::DVAR_ARCHIVE, "Show a toast when a friend comes online or opens a joinable lobby");
			Dvar::Register("ui_social_friend_guid", "", Game::DVAR_NONE, "Public ZW3 GUID entered for a friend request");
			Dvar::Register("ui_social_remove_friend_name", "", Game::DVAR_NONE, "Name shown in the remove friend confirmation");
			Dvar::Register("ui_social_own_guid", "", Game::DVAR_ROM, "Local public ZW3 GUID shown in the social menu");
			Dvar::Register("ui_social_game_invite_message", "", Game::DVAR_NONE, "The ZW3 party invitation being shown");
			Dvar::Register("ui_social_game_invite_details", "", Game::DVAR_NONE, "The size of the ZW3 party in the invitation");

			isSocialActive = true;
			Dvar::Var("ui_social_own_guid").Set(std::format("{:016x}", Auth::GetKeyHash()));

			if (::Steam::Proxy::SteamFriends && ::Steam::Proxy::SteamUser_)
			{
				initialState = ::Steam::Proxy::SteamFriends->GetFriendPersonaState(::Steam::Proxy::SteamUser_->GetSteamID());
			}

			if ((cl_anonymous.Get<bool>() || IsInvisible()) && ::Steam::Proxy::SteamFriends)
			{
				::Steam::Proxy::SteamFriends->ClearRichPresence();
			}

			UpdateTimeStamp();
			UpdateName();
			UpdateZombieRankPresence();
			UpdateState();

			UpdateFriends();
		}, Scheduler::Pipeline::MAIN);
	}

	Friends::~Friends()
	{
		if (Dedicated::IsEnabled())
		{
			return;
		}

		StoreFriendsList();

		::Steam::Proxy::UnregisterCallback(336);
		::Steam::Proxy::UnregisterCallback(304);

		std::lock_guard _(mutex);
		friendsList.clear();
	}
}
