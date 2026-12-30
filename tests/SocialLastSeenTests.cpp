#include <algorithm>
#include <cassert>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <format>
#include <limits>
#include <string>
#include <unordered_map>
#include <vector>
#include <nlohmann/json.hpp>

// Run the menu's real parsing, cache and formatting code with in-memory storage.
namespace Utils::IO
{
	static std::string file;
	static bool writable = true;

	bool ReadFile(const std::string&, std::string* data)
	{
		*data = file;
		return true;
	}

	bool WriteFile(const std::string&, const std::string& data)
	{
		if (!writable) return false;
		file = data;
		return true;
	}
}

namespace TextRenderer
{
	std::string EncodeUtf8ForGame(const char*, int) { return {}; }
}

static std::unordered_map<std::string, std::int64_t> socialLastSeen;
static bool isSocialLastSeenLoaded = false;
static bool isSocialLastSeenDirty = false;
static std::int64_t socialLastSeenSavedAt = 0;
constexpr auto socialLastSeenPath = "test.json";

#include "SocialLastSeen.inc"

int main()
{
	using nlohmann::json;
	const std::string id = "0123456789abcdef";
	const std::string other = "fedcba9876543210";
	const json hidden = {
		{"last_seen_at", nullptr}, {"last_online", 500},
		{"presence", {{"updated_at", 700}, {"last_seen_at", 800}}}
	};

	std::vector<SocialFriend> rows(1);
	auto& user = rows.front();
	user.id = id;
	Utils::IO::file = json{{id, 900}, {other, 400}}.dump();
	socialLastSeenSavedAt = std::time(nullptr);

	// A privacy change overrides aliases, presence timestamps and the disk cache.
	ReadSocialLastSeen(user, hidden);
	UpdateSocialLastSeen(rows);
	assert(user.lastSeen == 0 && SocialLastOnlineText(user).empty());
	assert(SocialActivityLine(user) == "Offline");
	user.presence = SocialPresence::Online;
	assert(SocialActivityLine(user) == "On Discord");
	user.presence = SocialPresence::Offline;
	assert(!socialLastSeen.contains(id));
	assert(json::parse(Utils::IO::file) == (json{{other, 400}}));

	// An online poll must not record a new local time. An outage must not restore one.
	user.online = true;
	UpdateSocialLastSeen(rows);
	assert(!socialLastSeen.contains(id) && SocialLastOnlineText(user).empty());
	user.online = false;
	socialLastSeen[id] = 1000;
	ApplyCachedSocialLastSeen(user);
	user.status = "UNAVAILABLE";
	assert(SocialActivityLine(user) == "Status unavailable");
	user.status = "OFFLINE";
	assert(user.lastSeen == 0 && SocialLastOnlineText(user).empty());

	// A valid server timestamp also wins over a newer cached or nested time.
	auto visible = hidden;
	visible["last_seen_at"] = "1970-01-01T00:02:03.000Z";
	ReadSocialLastSeen(user, visible);
	UpdateSocialLastSeen(rows);
	assert(user.lastSeen == 123 && !SocialLastOnlineText(user).empty());
	assert(SocialActivityLine(user).starts_with("Last online "));
	assert(!socialLastSeen.contains(id));
	ReadSocialLastSeen(user, hidden);
	assert(user.lastSeen == 0 && SocialLastOnlineText(user).empty());

	// Missing fields retain the legacy behavior, including the offline transition.
	ReadSocialLastSeen(user, json{{"presence", {{"updated_at", 100}}}});
	assert(user.lastSeen == 100);
	user.online = true;
	UpdateSocialLastSeen(rows);
	const auto observed = socialLastSeen.at(id);
	socialFriends = rows;
	user.online = false;
	UpdateSocialLastSeen(rows);
	assert(user.lastSeen == observed && json::parse(Utils::IO::file).at(id) == observed);

	// A failed eviction write stays dirty and is retried at shutdown.
	Utils::IO::writable = false;
	ReadSocialLastSeen(user, hidden);
	UpdateSocialLastSeen(rows);
	assert(isSocialLastSeenDirty && user.lastSeen == 0 && !socialLastSeen.contains(id));
	Utils::IO::writable = true;
	SaveSocialLastSeen(true);
	assert(!isSocialLastSeenDirty && !json::parse(Utils::IO::file).contains(id));

	// Reload after a restart. The other friend's legacy history must be intact.
	isSocialLastSeenLoaded = false;
	socialLastSeen.clear();
	ReadSocialLastSeen(user, json::object());
	UpdateSocialLastSeen(rows);
	assert(user.lastSeen == 0 && socialLastSeen.at(other) == 400);
}
