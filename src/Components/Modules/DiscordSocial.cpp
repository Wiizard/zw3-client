#include "STDInclude.hpp"

#include <charconv>

#ifdef ZW3_DISCORD_SOCIAL_SDK
#pragma warning(push, 0)
#define DISCORDPP_IMPLEMENTATION
#include <discordpp.h>
#pragma warning(pop)
#endif

#include "DiscordSocial.hpp"
#include "Logger.hpp"

namespace Components
{
	static std::atomic<DiscordSocial::State> socialState = DiscordSocial::State::Off;
	static std::atomic_uint friendsRevision = 0;
	static std::mutex friendsMutex;
	static std::vector<DiscordSocial::Friend> discordFriends;

	DiscordSocial::State DiscordSocial::GetState()
	{
		return socialState;
	}

	std::vector<DiscordSocial::Friend> DiscordSocial::GetFriends()
	{
		std::lock_guard _(friendsMutex);
		return discordFriends;
	}

	unsigned int DiscordSocial::GetRevision()
	{
		return friendsRevision;
	}

	static void ReplaceDiscordFriends(std::vector<DiscordSocial::Friend> friends)
	{
		{
			std::lock_guard _(friendsMutex);
			discordFriends = std::move(friends);
		}

		++friendsRevision;
	}

#ifdef ZW3_DISCORD_SOCIAL_SDK
	using Clock = std::chrono::steady_clock;

	static std::unique_ptr<discordpp::Client> client;
	static DiscordSocial::Handlers socialHandlers;
	static std::uint64_t socialApplicationId = 0;
	static bool areFriendsDirty = false;
	// After Discord refuses the activity, Discord.cpp shows it for a while.
	static auto presenceRefusedUntil = Clock::time_point{};
	static auto nextFriendsRead = Clock::time_point{};
	// Outdates the callbacks of a sign-in or connection that was given up on.
	static unsigned int authorizeGeneration = 0;
	static unsigned int connectGeneration = 0;

	// The SDK's strings may use its own allocator, so go through the characters.
	template <typename Text>
	static std::string ToString(const Text& text)
	{
		return std::string(text.data(), text.size());
	}

	static std::optional<std::uint64_t> ParseUserId(const std::string& text)
	{
		std::uint64_t id = 0;
		const auto* const end = text.data() + text.size();
		const auto result = std::from_chars(text.data(), end, id);

		if (result.ec != std::errc{} || result.ptr != end || id == 0)
		{
			return std::nullopt;
		}

		return id;
	}

	static int PresenceFromStatus(const discordpp::StatusType status)
	{
		switch (status)
		{
		case discordpp::StatusType::Online:
		case discordpp::StatusType::Streaming:
			return 0;
		case discordpp::StatusType::Idle:
			return 1;
		case discordpp::StatusType::Dnd:
			return 2;
		default:
			return 3;
		}
	}

	static void ReadDiscordFriends()
	{
		std::vector<DiscordSocial::Friend> friends;

		for (const auto& relationship : client->GetRelationships())
		{
			if (relationship.DiscordRelationshipType() != discordpp::RelationshipType::Friend)
			{
				continue;
			}

			const auto user = relationship.User();

			if (!user)
			{
				continue;
			}

			DiscordSocial::Friend entry;
			entry.id = std::to_string(user->Id());
			entry.name = ToString(user->DisplayName());
			entry.avatarUrl = ToString(user->AvatarUrl(discordpp::UserHandle::AvatarType::Png, discordpp::UserHandle::AvatarType::Png));
			entry.presence = PresenceFromStatus(user->Status());

			if (const auto activity = user->GameActivity(); activity && entry.presence != 3)
			{
				entry.isInZW3 = true;

				if (const auto state = activity->State())
				{
					entry.activity = ToString(*state);
				}
			}

			friends.emplace_back(std::move(entry));
		}

		ReplaceDiscordFriends(std::move(friends));
	}

	// The SDK is delay-loaded, so its functions may only be called once its DLL
	// is in the process. Look only next to zw3.dll.
	static bool LoadSocialSdk()
	{
		HMODULE self = nullptr;

		if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			reinterpret_cast<LPCWSTR>(&LoadSocialSdk), &self))
		{
			return false;
		}

		std::wstring path(32768, L'\0');
		path.resize(GetModuleFileNameW(self, path.data(), static_cast<DWORD>(path.size())));

		if (path.empty())
		{
			return false;
		}

		const auto library = std::filesystem::path(path).parent_path() / L"discord_partner_sdk.dll";
		return LoadLibraryExW(library.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH) != nullptr;
	}

	bool DiscordSocial::IsSupported()
	{
		static const bool isLoaded = LoadSocialSdk();
		return isLoaded;
	}

	bool DiscordSocial::IsRunning()
	{
		return client != nullptr;
	}

	void DiscordSocial::Start(const std::uint64_t applicationId, Handlers handlers)
	{
		if (client || !IsSupported())
		{
			return;
		}

		socialApplicationId = applicationId;
		socialHandlers = std::move(handlers);
		client = std::make_unique<discordpp::Client>();
		client->SetApplicationId(applicationId);

		client->SetStatusChangedCallback([](const discordpp::Client::Status status, const discordpp::Client::Error error, const std::int32_t detail)
		{
			if (status == discordpp::Client::Status::Ready)
			{
				Logger::Print("Discord friends: connected\n");
				presenceRefusedUntil = {};
				areFriendsDirty = true;
				socialState = State::Ready;
				return;
			}

			if (status != discordpp::Client::Status::Disconnected)
			{
				// Keep the last list on screen through a short reconnect.
				if (socialState != State::Off)
				{
					socialState = State::Connecting;
				}

				return;
			}

			if (socialState == State::Off)
			{
				return;
			}

			if (error != discordpp::Client::Error::None)
			{
				Logger::Print("Discord friends: disconnected ({}, {})\n", static_cast<int>(error), detail);
			}

			socialState = State::Lost;
			ReplaceDiscordFriends({});
		});

		client->SetRelationshipGroupsUpdatedCallback([](const std::uint64_t) { areFriendsDirty = true; });
		client->SetUserUpdatedCallback([](const std::uint64_t) { areFriendsDirty = true; });

		client->SetTokenExpirationCallback([]
		{
			if (socialHandlers.tokenNeeded)
			{
				socialHandlers.tokenNeeded();
			}
		});

		client->SetActivityJoinCallback([](const auto& joinSecret)
		{
			if (socialHandlers.join)
			{
				socialHandlers.join(ToString(joinSecret));
			}
		});

		client->SetActivityInviteCreatedCallback([](const discordpp::ActivityInvite& invite)
		{
			if (invite.Type() != discordpp::ActivityActionTypes::JoinRequest || !socialHandlers.joinRequest)
			{
				return;
			}

			socialHandlers.joinRequest(std::to_string(invite.SenderId()), [invite]
			{
				if (client)
				{
					client->SendActivityJoinRequestReply(invite, [](const discordpp::ClientResult&) {});
				}
			});
		});
	}

	void DiscordSocial::Update()
	{
		if (!client)
		{
			return;
		}

		discordpp::RunCallbacks();

		// Statuses change constantly on a long list, so read it once a second at most.
		if (areFriendsDirty && socialState == State::Ready && Clock::now() >= nextFriendsRead)
		{
			areFriendsDirty = false;
			nextFriendsRead = Clock::now() + 1s;
			ReadDiscordFriends();
		}
	}

	void DiscordSocial::Shutdown()
	{
		socialState = State::Off;
		socialHandlers = {};
		++authorizeGeneration;
		++connectGeneration;
		client.reset();
	}

	static auto OnTokens(const char* what, DiscordSocial::TokensCallback completion)
	{
		return [what, completion = std::move(completion)](const discordpp::ClientResult& result, const auto& access, const auto& refresh,
			const discordpp::AuthorizationTokenType, const std::int32_t lifetime, const auto&)
		{
			if (!result.Successful())
			{
				Logger::Print("Discord friends: {} failed: {}\n", what, ToString(result.Error()));
				completion(std::nullopt);
				return;
			}

			completion(DiscordSocial::Tokens{ ToString(access), ToString(refresh), static_cast<std::int64_t>(std::time(nullptr)) + lifetime });
		};
	}

	void DiscordSocial::Authorize(TokensCallback completion)
	{
		if (!client)
		{
			completion(std::nullopt);
			return;
		}

		const auto generation = ++authorizeGeneration;
		const auto verifier = client->CreateAuthorizationCodeVerifier();

		discordpp::AuthorizationArgs args{};
		args.SetClientId(socialApplicationId);
		args.SetScopes(discordpp::Client::GetDefaultPresenceScopes());
		args.SetCodeChallenge(verifier.Challenge());

		client->Authorize(args, [generation, secret = ToString(verifier.Verifier()), completion = std::move(completion)]
			(const discordpp::ClientResult& result, const auto& code, const auto& redirectUri)
		{
			if (!client || generation != authorizeGeneration)
			{
				return;
			}

			if (!result.Successful())
			{
				Logger::Print("Discord friends: permission failed: {}\n", ToString(result.Error()));
				completion(std::nullopt);
				return;
			}

			client->GetToken(socialApplicationId, code, secret, redirectUri, OnTokens("sign-in", completion));
		});
	}

	void DiscordSocial::CancelAuthorize()
	{
		++authorizeGeneration;

		if (client)
		{
			client->AbortAuthorize();
		}
	}

	void DiscordSocial::Refresh(const std::string& refreshToken, TokensCallback completion)
	{
		if (!client || refreshToken.empty())
		{
			completion(std::nullopt);
			return;
		}

		client->RefreshToken(socialApplicationId, refreshToken, OnTokens("renewing", std::move(completion)));
	}

	void DiscordSocial::Connect(const std::string& accessToken)
	{
		if (!client || accessToken.empty())
		{
			return;
		}

		const auto generation = ++connectGeneration;

		if (socialState != State::Ready)
		{
			socialState = State::Connecting;
		}

		client->UpdateToken(discordpp::AuthorizationTokenType::Bearer, accessToken, [generation](const discordpp::ClientResult& result)
		{
			if (!client || generation != connectGeneration)
			{
				return;
			}

			if (!result.Successful())
			{
				Logger::Print("Discord friends: Discord refused the sign-in\n");
				socialState = State::Lost;
				ReplaceDiscordFriends({});
				return;
			}

			// A renewed token needs no new connection.
			if (client->GetStatus() == discordpp::Client::Status::Disconnected)
			{
				client->Connect();
			}
		});
	}

	void DiscordSocial::Disconnect()
	{
		++connectGeneration;
		socialState = State::Off;
		areFriendsDirty = false;
		ReplaceDiscordFriends({});

		if (client)
		{
			client->Disconnect();
		}
	}

	bool DiscordSocial::CanShowPresence()
	{
		return client && socialState == State::Ready && Clock::now() >= presenceRefusedUntil;
	}

	bool DiscordSocial::PublishPresence(const Presence& presence)
	{
		if (!CanShowPresence())
		{
			return false;
		}

		discordpp::Activity activity;
		activity.SetType(discordpp::ActivityTypes::Playing);
		activity.SetSupportedPlatforms(discordpp::ActivityGamePlatforms::Desktop);

		if (!presence.details.empty())
		{
			activity.SetDetails(presence.details);
		}

		if (!presence.state.empty())
		{
			activity.SetState(presence.state);
		}

		discordpp::ActivityAssets assets;
		assets.SetLargeImage(presence.largeImage);
		activity.SetAssets(assets);

		if (presence.startTime > 0)
		{
			discordpp::ActivityTimestamps timestamps;
			timestamps.SetStart(static_cast<std::uint64_t>(presence.startTime));
			activity.SetTimestamps(timestamps);
		}

		if (!presence.partyId.empty() && presence.partySize > 0 && presence.partyMax >= presence.partySize)
		{
			discordpp::ActivityParty party;
			party.SetId(presence.partyId);
			party.SetCurrentSize(presence.partySize);
			party.SetMaxSize(presence.partyMax);
			party.SetPrivacy(presence.isPublic ? discordpp::ActivityPartyPrivacy::Public : discordpp::ActivityPartyPrivacy::Private);
			activity.SetParty(party);

			if (!presence.joinSecret.empty())
			{
				discordpp::ActivitySecrets secrets;
				secrets.SetJoin(presence.joinSecret);
				activity.SetSecrets(secrets);
			}
		}

		client->UpdateRichPresence(activity, [](const discordpp::ClientResult& result)
		{
			if (!result.Successful() && socialState == State::Ready)
			{
				Logger::Print("Discord friends: the activity was refused\n");
				presenceRefusedUntil = Clock::now() + 30s;
			}
		});

		return true;
	}

	void DiscordSocial::ClearPresence()
	{
		if (client)
		{
			client->ClearRichPresence();
		}
	}

	void DiscordSocial::SendInvite(const std::string& userId, std::function<void(bool)> completion)
	{
		const auto id = ParseUserId(userId);

		if (!CanShowPresence() || !id)
		{
			completion(false);
			return;
		}

		// Message text needs a wider permission than the friends list; Discord
		// shows the party on its own.
		client->SendActivityInvite(*id, "", [completion = std::move(completion)](const discordpp::ClientResult& result)
		{
			completion(result.Successful());
		});
	}
#else
	bool DiscordSocial::IsSupported() { return false; }
	bool DiscordSocial::IsRunning() { return false; }
	void DiscordSocial::Start(std::uint64_t, Handlers) {}
	void DiscordSocial::Update() {}
	void DiscordSocial::Shutdown() { ReplaceDiscordFriends({}); }
	void DiscordSocial::Authorize(TokensCallback completion) { completion(std::nullopt); }
	void DiscordSocial::Refresh(const std::string&, TokensCallback completion) { completion(std::nullopt); }
	void DiscordSocial::ClearPresence() {}
	void DiscordSocial::CancelAuthorize() {}
	void DiscordSocial::Connect(const std::string&) {}
	void DiscordSocial::Disconnect() {}
	bool DiscordSocial::CanShowPresence() { return false; }
	bool DiscordSocial::PublishPresence(const Presence&) { return false; }
	void DiscordSocial::SendInvite(const std::string&, std::function<void(bool)> completion) { completion(false); }
#endif
}
