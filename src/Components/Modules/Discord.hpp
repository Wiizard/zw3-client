#pragma once

struct DiscordUser;

namespace Components
{
	class Discord : public Component
	{
	public:
		Discord();

		static std::string GetDiscordServerLink() { return "https://discord.gg/QqnF2NFNVV"; }

		// The activity this client shows as its Discord Rich Presence, for example
		// { "Playing Zombies on Nacht der Untoten", "In a private match" }.
		// Updated every second whether or not Discord is running.
		static std::pair<std::string, std::string> GetActivity();

		// The avatar of the Discord account running next to the game, or empty
		// until Discord has connected.
		static std::string GetAvatarUrl();

		enum class InviteTarget
		{
			// What the player is in right now can be joined from an invite.
			Current,
			// They need a ZW3 party, or a pass into their invite-only one, first.
			NeedsParty,
			Closed,
			Full,
		};

		static InviteTarget GetInviteTarget();

		// Invites a Discord friend to what the player is in, or to the given ZW3
		// party. Main thread only, like the result.
		static void InviteFriend(const std::string& userId, const std::string& partyId, const std::string& joinSecret, std::function<void(bool isSent)> completion);

	private:
		static void InitializeDiscord();

		static void UpdateDiscord();
		static void JoinGame(const char* joinSecret);
		static void JoinRequest(const DiscordUser* request);
		static void AnswerJoinRequest(const std::string& userId, const std::function<void(int reply)>& answer);

		static bool IsPrivateMatchOpen();
		static bool IsServerListOpen();
		static bool IsMainMenuOpen();
		static bool IsPartyLobbyOpen();
		static bool IsZWNetMatchmakingOpen();
		static bool IsZWNetPreGameState(const std::string& state);
		static bool IsConnectMenuOpen();
	};
}
