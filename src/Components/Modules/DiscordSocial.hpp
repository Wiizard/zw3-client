#pragma once

namespace Components
{
	// The player's Discord friends, through Discord's Social SDK.
	//
	// Optional at every step: without deps/discord_social_sdk the client builds
	// with this turned off, and without discord_partner_sdk.dll next to zw3.dll
	// it turns itself off when the game starts.
	//
	// Discord.cpp still shows the activity through Discord's older library. This
	// takes over only for a few minutes after inviting someone from the friends
	// list, because Discord wants such an invite and its activity from one place.
	//
	// Everything runs on the main thread except GetState, GetFriends and
	// GetRevision, which any thread may call.
	class DiscordSocial
	{
	public:
		enum class State
		{
			Off,
			Connecting,
			Ready,
			Lost,
		};

		struct Friend
		{
			std::string id;
			std::string name;
			std::string avatarUrl;
			std::string activity;
			// 0 online, 1 idle, 2 do not disturb, 3 offline.
			int presence = 3;
			bool isInZW3 = false;
		};

		struct Presence
		{
			std::string details;
			std::string state;
			std::string largeImage;
			std::string partyId;
			std::string joinSecret;
			int partySize = 0;
			int partyMax = 0;
			bool isPublic = false;
			std::int64_t startTime = 0;
		};

		// What Discord hands out for one player. Keep the refresh token private.
		struct Tokens
		{
			std::string access;
			std::string refresh;
			std::int64_t expiresAt = 0;
		};

		using TokensCallback = std::function<void(std::optional<Tokens>)>;

		struct Handlers
		{
			// A player accepted an invite, here or on Discord.
			std::function<void(const std::string& joinSecret)> join;
			// Someone asked to join. Calling accept lets them in; dropping it ignores them.
			std::function<void(const std::string& userId, std::function<void()> accept)> joinRequest;
			// The access token ran out or stopped working; Connect needs a new one.
			std::function<void()> tokenNeeded;
		};

		static bool IsSupported();
		static bool IsRunning();
		static State GetState();
		static std::vector<Friend> GetFriends();
		// Changes whenever GetFriends does.
		static unsigned int GetRevision();

		static void Start(std::uint64_t applicationId, Handlers handlers);
		static void Update();
		static void Shutdown();

		// Asks the player for permission, in Discord or in their browser. The
		// result is empty when they said no or it failed. The Discord app needs
		// Public Client turned on for this and Refresh.
		static void Authorize(TokensCallback completion);
		static void CancelAuthorize();
		static void Refresh(const std::string& refreshToken, TokensCallback completion);

		static void Connect(const std::string& accessToken);
		static void Disconnect();

		static bool CanShowPresence();
		// False when this isn't the way to show an activity right now.
		static bool PublishPresence(const Presence& presence);
		static void ClearPresence();
		static void SendInvite(const std::string& userId, std::function<void(bool isSent)> completion);
	};
}
