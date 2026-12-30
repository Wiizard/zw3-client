#include "STDInclude.hpp"
#include "Actors.hpp"
#include "Arcade.hpp"
#include "../Dedicated.hpp"
#include "../LobbyCombat.hpp"
#include "../Logger.hpp"
#include "../Party.hpp"
#include "../Scheduler.hpp"
#include "../ZoneBuilder.hpp"
#include "Engine.hpp"
#include <cctype>
#include <cstring>
#include <numbers>
#include <zlib.h>

namespace Components::Menu
{
	namespace
	{
		using Vec = std::array<float, 3>;
		using namespace Engine;
		constexpr std::size_t survivorCount = 4, zombieCount = 32;
		constexpr float radians = std::numbers::pi_v<float> / 180.0f;
		enum Clip : unsigned int { Idle, Fire, Death, Walk, RifleIdle, RifleFire, ShotgunFire, Run, Melee, Attack,
			PosePistol, PoseLow, PoseReady, PoseShoulder, RunForward, RunBack, RunLeft, RunRight, ClipCount };
		constexpr const char* modelNames[] = {"zw3_richtofen_hd", "zw3_dempsey_hd", "zw3_nikolai_hd", "zw3_takeo_hd", "fsm_zombie_barechest"};
		constexpr const char* weaponNames[] = {"wm_t5_1911", "t5_wm_commando", "t5_wm_ak74u", "t5_wm_beretta682"};
		constexpr const char* playerClips[ClipCount] = {
			"pb_stand_ads_pistol", "pt_stand_shoot_pistol", nullptr, "pb_combatwalk_forward_loop_pistol",
			"pb_rifle_idlea_ads", "pt_rifle_fire_ads", "pt_stand_shoot_shotgun", nullptr, "pt_melee_pistol_1", nullptr,
			// The line-up's poses, all standing idles in common_mp: a pistol
			// held at the ready, a heavy weapon held low, a rifle at the
			// ready, and a weapon rested on the shoulder.
			"pb_stand_alert_pistol", "pb_stand_alert_mg", "pb_stand_alert", "pb_stand_alert_rpg",
			// Dead Ops Arcade: running one way while aiming another.
			"pb_combatrun_forward_loop", "pb_combatrun_back_loop", "pb_combatrun_left_loop", "pb_combatrun_right_loop"};
		constexpr const char* zombieClips[ClipCount] = {
			"ai_zombie_walk_v1", nullptr, "fsm_zombie_death", "ai_zombie_walk_v1",
			nullptr, nullptr, nullptr, "ai_zombie_run_v1", nullptr, "zw2_zombie_attack01",
			nullptr, nullptr, nullptr, nullptr};

		// The line-up (see Actors::SetLineup): each character's pose and
		// weapon, by model (Richtofen, Dempsey, Nikolai, Takeo).
		constexpr Clip lineupPoses[] = {PosePistol, PoseLow, PoseReady, PoseShoulder};
		constexpr int lineupWeapons[] = {0, 2, 1, 3};
		bool lineup = true;
		int lineupCount = -1;
		std::array<int, 4> lineupRoster{-1, -1, -1, -1};
		// A lineup that left someone out is placed again a little later: the
		// traces that place the crew can fail on the first frames of a map.
		int lineupPlaced = 0;
		unsigned int lineupRetryAt = 0, lineupRetries = 0;
		constexpr unsigned int lineupRetryMs = 500, lineupMaxRetries = 20;
		float lineupSpacing = 52.0f;
		// The part of the arena the crew runs around in that the camera can show.
		float arenaRoom = 1.0f;
		std::optional<Vec> crewCenter;
		// Kino's zombies: the Black Ops honor guard bodies with their separate
		// heads, the pairing the old lobby actor was exported from. The
		// fallback body already carries its head, so nothing is attached to it.
		constexpr const char* zombieBodyNames[] = {"c_t5_ger_honorguard_body1", "c_t5_ger_honorguard_body2"};
		constexpr const char* zombieHeadNames[] = {"c_t5_ger_zombie_head1", "c_t5_ger_zombie_head2", "c_t5_ger_zombie_head3", "c_t5_ger_zombie_head4"};
		constexpr unsigned int zombieVariants = 8;
		constexpr unsigned int riseMs = 1600, sinkDelayMs = 2600, sinkMs = 1700, despawnSinkMs = 1500;
		constexpr float riseDepth = 72.0f, sinkDepth = 64.0f;
		std::array<Game::XModel*, 5> models{};
		std::array<Game::XModel*, 4> weapons{};
		std::array<Game::XModel*, std::size(zombieBodyNames)> zombieBodies{};
		std::array<Game::XModel*, std::size(zombieHeadNames)> zombieHeads{};

		// Dead Ops Arcade's treasure, which a zombie leaves behind in the fight
		// (zw/utility/deadops.gsc uses the same models). Scenery of each client's
		// own: it follows from the zombies' deaths, so the party's packets don't
		// carry it.
		constexpr const char* treasureNames[] = {"zombietron_gold_coin", "zombietron_ruby", "zombietron_silver_coin",
			"zombietron_sapphire", "zombietron_gold_brick", "zombietron_diamond"};
		constexpr std::size_t treasureCount = 24;
		constexpr unsigned int treasureMs = 14000, treasureSinkMs = 900, firstTreasureEntity = 80;
		std::array<Game::XModel*, std::size(treasureNames)> treasureModels{};

		// Red eyes. The eye surfaces of the zombie heads draw a material whose
		// colorTint constant the shader multiplies the eye texture by. The
		// renderer resolves material constants from the material itself at
		// draw time (and looks materials up by their sorted index, so a copy
		// would never be drawn), so the tint is written into the loaded
		// material while the backdrop shows its zombies and put back after.
		constexpr std::array<float, 4> eyeTint{2.6f, 0.10f, 0.05f, 1.0f};
		struct EyeTint
		{
			Game::MaterialConstantDef* constant;
			std::array<float, 4> original;
		};
		std::vector<EyeTint> eyeTints;
		std::array<std::array<Game::XAnimParts*, ClipCount>, 2> clips{};
		bool prepared = false, ready = false;
		thread_local std::vector<void*>* allocationBlocks = nullptr;

		void* AllocateAnimation(int size)
		{
			assert(allocationBlocks && size > 0);
			auto* block = std::calloc(1, static_cast<std::size_t>(size));
			if (!block) throw std::bad_alloc();
			allocationBlocks->push_back(block);
			return block;
		}

		void FreeAnimation(void* block, int)
		{
			if (!allocationBlocks) return;
			const auto it = std::ranges::find(*allocationBlocks, block);
			if (it == allocationBlocks->end()) return;
			std::free(block);
			allocationBlocks->erase(it);
		}

		struct NativeActor
		{
			alignas(16) std::array<std::byte, sizeof(Game::DObj)> object{};
			Game::cpose_t pose{};
			XAnim_s* anims = nullptr;
			XAnimTree_s* tree = nullptr;
			std::vector<void*> blocks;
			int model = -1, weapon = -1;
			bool created = false;
			unsigned int lastBase = ClipCount, lastAction = ClipCount;
			unsigned int lastActionStart = 0;
			Game::DObj* Object() { return reinterpret_cast<Game::DObj*>(object.data()); }

			void Release()
			{
				if (created) DObjFree(Object());
				created = false;
				allocationBlocks = &blocks;
				if (tree) XAnimFreeTree(tree, FreeAnimation);
				allocationBlocks = nullptr;
				for (auto* block : blocks) std::free(block);
				blocks.clear();
				tree = nullptr;
				anims = nullptr;
				model = weapon = -1;
				variant = 0;
				lastBase = lastAction = ClipCount;
			}

			unsigned int variant = 0;

			bool Create(int selectedModel, int selectedWeapon, unsigned int selectedVariant, unsigned int entity)
			{
				Logger::Debug("menu actors: creating native {} (entity {}, weapon {})\n", modelNames[selectedModel], entity, selectedWeapon);
				model = selectedModel;
				weapon = selectedWeapon;
				variant = selectedVariant;
				allocationBlocks = &blocks;
				anims = XAnimCreateAnims("menu actors", ClipCount + 1, AllocateAnimation);
				// The fifth parameter is a full uint32 count on the stack in 2.0.13.
				XAnimBlend(anims, 0, "root", 1, ClipCount, 0);
				const auto& parts = clips[selectedModel == 4];
				for (unsigned int i = 0; i < ClipCount; ++i)
					XAnimCreate(anims, i + 1, (parts[i] ? parts[i] : parts[Idle])->name);
				tree = XAnimCreateTree(anims, AllocateAnimation);
				allocationBlocks = nullptr;

				DObjModel_s entries[3]{{models[selectedModel], 0, false, {}}};
				unsigned int count = 1;
				if (selectedModel == 4)
				{
					// The honor guard body has no head of its own; the fallback
					// body does, and attaching a second one to it is what drew
					// two heads into each other.
					// Take the variant's body and head, or the next ones loaded.
					const auto pick = [](const auto& choices, std::size_t index) -> Game::XModel*
					{
						for (std::size_t i = 0; i < choices.size(); ++i)
							if (auto* m = choices[(index + i) % choices.size()]; m && m->numLods) return m;
						return nullptr;
					};
					auto* body = pick(zombieBodies, selectedVariant % zombieBodies.size());
					auto* head = pick(zombieHeads, (selectedVariant / zombieBodies.size()) % zombieHeads.size());
					if (body && head)
					{
						entries[0].model = body;
						entries[count++] = {head, 0, true, {}};
					}
				}
				if (selectedWeapon >= 0 && weapons[selectedWeapon])
				{
					const auto tag = Engine::Bind<unsigned int (*)(const char*)>(0x140221910)("tag_weapon_right");
					if (tag) entries[count++] = {weapons[selectedWeapon], static_cast<std::uint16_t>(tag), true, {}};
				}
				if (!entries[0].model)
				{
					Release();
					return false;
				}
				object = {};
				DObjCreate(entries, count, tree, reinterpret_cast<char*>(object.data()), entity);
				created = true;
				return true;
			}
		};

		struct State
		{
			Vec origin{};
			float yaw = 0;
			int model = 0, weapon = -1;
			unsigned int base = Idle, action = ClipCount, actionStart = 0;
			unsigned int variant = 0, spawnedAt = 0;
			bool visible = false, dead = false;
			NLOHMANN_DEFINE_TYPE_INTRUSIVE(State, origin, yaw, model, weapon, base, action, actionStart, variant, spawnedAt, visible, dead)
		};
		struct Survivor
		{
			State state;
			Vec home{};
			unsigned int nextShot = 0, nextWeapon = 0, meleeImpact = 0, nextScan = 0;
			int target = -1;
			unsigned int burst = 0;
			// Dead Ops Arcade: where it runs to, how fast right now, and until when it tries.
			Vec goal{};
			std::array<float, 2> velocity{};
			bool running = false;
			unsigned int nextGoal = 0, giveUp = 0, nextPlace = 0;
		};
		struct Zombie
		{
			State state;
			unsigned int respawn = 0, lastAttack = 0, blockedSince = 0, nextStep = 0;
			int target = -1;
		};
		struct Packet
		{
			unsigned int version = 5, time = 0;
			std::string map;
			std::array<State, survivorCount> survivors{};
			std::array<State, zombieCount> zombies{};
			NLOHMANN_DEFINE_TYPE_INTRUSIVE(Packet, version, time, map, survivors, zombies)
		};
		// One piece of treasure: a model without a skeleton to animate, made once
		// for the scene and moved to where the next one is dropped.
		struct Treasure
		{
			alignas(16) std::array<std::byte, sizeof(Game::DObj)> object{};
			Game::cpose_t pose{};
			bool created = false;
			unsigned int droppedAt = 0; // 0 while it lies nowhere.
			Vec origin{};
			Game::DObj* Object() { return reinterpret_cast<Game::DObj*>(object.data()); }
		};
		std::array<Treasure, treasureCount> treasure;
		std::size_t nextTreasure = 0;
		std::array<bool, zombieCount> wasDead{};

		std::array<NativeActor, survivorCount + zombieCount> entities;
		std::array<Survivor, survivorCount> survivors;
		std::array<Zombie, zombieCount> zombies;
		BackdropData::spawn standing{};
		BackdropData::spawn anchorSpawn{};
		std::string currentMap;
		unsigned int nextSpawn = 0, spawnSequence = 0;
		std::mutex snapshotMutex;
		std::optional<Packet> remote, previousRemote;
		unsigned int receivedAt = 0;
		std::string published;
		std::atomic_int clockOffset = 0;

		unsigned int Now() { return timeGetTime(); }
		bool Due(unsigned int now, unsigned int deadline) { return static_cast<int>(now - deadline) >= 0; }
		float Distance(const Vec& a, const Vec& b) { return std::hypot(a[0] - b[0], a[1] - b[1]); }
		float Turn(float from, float to, float amount)
		{
			return from + std::remainder(to - from, 360.0f) * std::clamp(amount, 0.0f, 1.0f);
		}
		Vec Offset(float forward, float side)
		{
			const float yaw = standing.yaw * radians;
			return {standing.origin[0] + std::cos(yaw) * forward - std::sin(yaw) * side,
				standing.origin[1] + std::sin(yaw) * forward + std::cos(yaw) * side, standing.origin[2]};
		}

		Game::trace_t Trace(const Vec& start, const Vec& end, bool capsule = false, const Game::Bounds* custom = nullptr, int mask = 0x10001)
		{
			const Game::Bounds bounds = custom ? *custom : capsule ? Game::Bounds{{0, 0, 36}, {14, 14, 34}} : Game::Bounds{};
			Game::trace_t result{};
			// CG_WorldTrace supplies the engine's glass callback to CM_WorldTrace.
			Engine::Bind<void (*)(Game::trace_t*, const float*, const float*, const Game::Bounds*, int)>(0x1400CA9A0)(
				&result, start.data(), end.data(), &bounds, mask);
			return result;
		}
		bool Ground(Vec& point)
		{
			Vec top = point, bottom = point;
			top[2] += 48;
			bottom[2] -= 100;
			const auto hit = Trace(top, bottom);
			if (hit.startsolid || hit.allsolid || hit.fraction >= 1 || hit.normal[2] < 0.65f) return false;
			point[2] = std::lerp(top[2], bottom[2], hit.fraction) + 0.5f;
			return true;
		}
		bool Clear(const Vec& start, const Vec& end, bool capsule = true)
		{
			const auto hit = Trace(start, end, capsule);
			return !hit.startsolid && !hit.allsolid && hit.fraction > 0.99f;
		}
		bool LineOfSight(const Vec& from, const Vec& to)
		{
			Vec a = from, b = to;
			a[2] += 45;
			b[2] += 45;
			return Clear(a, b, false);
		}

		bool MenuVisible(const char* name)
		{
			auto* menu = Game::Menus_FindByName(Game::uiContext, name);
			return menu && Game::Menu_IsVisible(Game::uiContext, menu);
		}
		std::array<int, 4> Roster()
		{
			const bool privateLobby = MenuVisible("menu_xboxlive_privatelobby");
			const bool partyLobby = privateLobby || MenuVisible("zwnet_matchmaking") || MenuVisible("zwnet_party_lobby");
			int count = 1;
			const auto* countDvar = Game::Dvar_FindVar(privateLobby ? "party_currentPlayers" : "zwnet_lobby_member_count");
			if (partyLobby && countDvar && countDvar->type == Game::DVAR_TYPE_INT) count = std::clamp(countDvar->current.integer, 1, 4);
			std::array<int, 4> result{-1, -1, -1, -1};
			constexpr const char* names[] = {"Richtofen", "Dempsey", "Nikolai", "Takeo"};
			std::size_t occupied = 0;
			for (int slot = 0; slot < count; ++slot)
			{
				const auto* owner = Game::Dvar_FindVar(Utils::String::VA("character_%d_player", slot + 1));
				if (privateLobby && owner && owner->type == Game::DVAR_TYPE_STRING && owner->current.string
					&& (!*owner->current.string || !_stricmp(owner->current.string, "None"))) continue;
				int model = slot;
				const auto* character = Game::Dvar_FindVar(Utils::String::VA("character_%d", slot + 1));
				if (character && character->type == Game::DVAR_TYPE_STRING && character->current.string)
					for (int i = 0; i < 4; ++i) if (!_stricmp(character->current.string, names[i])) model = i;
				result[occupied++] = model;
			}
			// Before the party's roster arrives every owner still reads "None";
			// the local player is always there, so never show an empty crew.
			if (!occupied)
			{
				int model = 0;
				const auto* character = Game::Dvar_FindVar("character_1");
				if (character && character->type == Game::DVAR_TYPE_STRING && character->current.string)
					for (int i = 0; i < 4; ++i) if (!_stricmp(character->current.string, names[i])) model = i;
				result[0] = model;
			}
			return result;
		}

		unsigned int Duration(bool zombie, unsigned int clip)
		{
			const auto* parts = clips[zombie][clip];
			return parts && parts->framerate > 0 ? static_cast<unsigned int>(parts->numframes * 1000.0f / parts->framerate) : 1000;
		}
		void Action(State& state, unsigned int clip, unsigned int now)
		{
			state.action = clip;
			state.actionStart = now;
		}
		void Kill(Zombie& zombie, unsigned int now)
		{
			zombie.state.dead = true;
			Action(zombie.state, Death, now);
			zombie.respawn = now + sinkDelayMs + sinkMs + 200;
			zombie.target = -1;
		}
		// Take a zombie that got stuck out of the scene by letting it sink
		// into the floor rather than vanishing in plain view.
		void Despawn(Zombie& zombie, unsigned int now)
		{
			zombie.state.dead = true;
			zombie.state.action = ClipCount;
			zombie.state.actionStart = now;
			zombie.respawn = now + despawnSinkMs + 100;
			zombie.target = -1;
		}
		bool Rising(const State& state, unsigned int now)
		{
			return state.model == 4 && state.spawnedAt && now - state.spawnedAt < riseMs;
		}
		float Smooth(float t)
		{
			t = std::clamp(t, 0.0f, 1.0f);
			return t * t * (3.0f - 2.0f * t);
		}
		// How far below the floor a zombie is drawn: climbing out of it when it
		// spawns, sinking back into it after it died or got stuck.
		float Burial(const State& state, unsigned int now)
		{
			if (state.model != 4) return 0;
			if (state.dead)
			{
				const bool died = state.action == Death;
				const float delay = died ? static_cast<float>(sinkDelayMs) : 0.0f;
				const float span = static_cast<float>(died ? sinkMs : despawnSinkMs);
				return sinkDepth * Smooth((static_cast<float>(now - state.actionStart) - delay) / span);
			}
			if (Rising(state, now)) return riseDepth * (1.0f - Smooth(static_cast<float>(now - state.spawnedAt) / riseMs));
			return 0;
		}

		void UpdateRoster(unsigned int now)
		{
			const auto roster = Roster();
			for (std::size_t slot = 0; slot < survivorCount; ++slot)
			{
				auto& survivor = survivors[slot];
				if (roster[slot] < 0) { survivor.state.visible = false; continue; }
				const bool changed = !survivor.state.visible || survivor.state.model != roster[slot];
				if (!changed || !Due(now, survivor.nextPlace)) continue;
				survivor = {};
				survivor.nextPlace = now + 500;
				survivor.state.model = roster[slot];
				survivor.state.weapon = 1 + static_cast<int>(slot % 3);
				survivor.state.yaw = standing.yaw;
				survivor.nextWeapon = now + 20000 + static_cast<unsigned int>(slot) * 3000;
				survivor.nextShot = now + 1500;
				// Find a grounded, reachable place near the map's spawn, without
				// assuming Kino's floor, stairs, or balcony coordinates.
				for (int attempt = 0; attempt < 24; ++attempt)
				{
					// Around the middle, each on a side of its own first.
					const float angle = (static_cast<float>(slot) * 90.0f + static_cast<float>(attempt) * 67.0f) * radians;
					const float radius = 38.0f + static_cast<float>(attempt / 6) * 16.0f;
					Vec candidate = Offset(std::cos(angle) * radius, std::sin(angle) * radius);
					if (!Ground(candidate) || !Clear(standing.origin, candidate)) continue;
					bool occupied = false;
					for (std::size_t other = 0; other < slot; ++other)
						if (survivors[other].state.visible && Distance(candidate, survivors[other].home) < 30) occupied = true;
					if (occupied) continue;
					survivor.home = survivor.state.origin = candidate;
					survivor.state.visible = true;
					break;
				}
			}
		}

		// What a standing character must not overlap or stand behind: what
		// a bullet would hit (walls, props, trees) and player clips (where a
		// player can't stand either).
		constexpr int bodyMask = 0x2806811 | 0x10000;
		// A character's body, from knee height (so a stair step or a gentle
		// slope under its feet doesn't count) to the top of its head, a
		// little wider than a player.
		constexpr Game::Bounds body{{0, 0, 44}, {15, 15, 28}};
		// How far apart two characters' feet have to be.
		constexpr float personalSpace = 34.0f;

		// Whether a character can stand at place (already on the floor):
		// its body clear of the world, clear of the spots already taken,
		// and in the same space as the spawn, with nothing between the two
		// at knee or chest height, so never through a wall or a floor (below
		// the map), and never far above or below the spawn.
		bool Fits(const Vec& place, const std::vector<Vec>& taken)
		{
			if (std::abs(place[2] - standing.origin[2]) >= 24) return false;
			for (const auto& other : taken)
				if (Distance(place, other) < personalSpace) return false;
			Vec lifted = place;
			lifted[2] += 1;
			const auto inside = Trace(place, lifted, false, &body, bodyMask);
			if (inside.startsolid || inside.allsolid) return false;
			for (float height : {24.0f, 56.0f})
			{
				Vec from = standing.origin, to = place;
				from[2] += height;
				to[2] += height;
				const auto hit = Trace(from, to, false, nullptr, bodyMask);
				if (hit.allsolid || (!hit.startsolid && hit.fraction < 0.99f)) return false;
			}
			return true;
		}

		// Whether the map has any floor under its spawn: maps without
		// collision (iw4_credits) have none anywhere, and there the crew
		// stands in line at the spawn's height since nothing can be checked.
		bool HasCollision()
		{
			Vec top = standing.origin, bottom = standing.origin;
			top[2] += 48;
			bottom[2] -= 4096;
			const auto hit = Trace(top, bottom, false, nullptr, bodyMask);
			return hit.startsolid || hit.allsolid || hit.fraction < 1;
		}

		// Find where a character stands nearest to its spot in the line
		// (forward and side from the spawn, as Offset()): the spot itself,
		// the line squeezed in or a step forward or back, then rings around
		// the spot, then rings around the spawn itself. Each place is put
		// on the floor and checked with Fits().
		std::optional<Vec> PlaceInLine(float forward, float side, const std::vector<Vec>& taken)
		{
			const auto tryAt = [&](Vec place) -> std::optional<Vec>
			{
				if (Ground(place) && Fits(place, taken)) return place;
				return std::nullopt;
			};
			for (float squeeze : {1.0f, 0.85f, 0.7f})
				for (float step : {0.0f, 18.0f, -18.0f})
					if (auto p = tryAt(Offset(forward + step + std::abs(side) * (1.0f - squeeze) * 0.25f, side * squeeze))) return p;
			for (float radius : {20.0f, 36.0f, 52.0f, 72.0f, 96.0f})
				for (int i = 0; i < 8; ++i)
				{
					const float a = static_cast<float>(i) * 45.0f * radians;
					if (auto p = tryAt(Offset(forward + std::cos(a) * radius, side + std::sin(a) * radius))) return p;
				}
			for (float radius : {0.0f, 36.0f, 72.0f, 108.0f, 144.0f})
				for (int i = 0; i < (radius > 0 ? 12 : 1); ++i)
				{
					const float a = static_cast<float>(i) * 30.0f * radians;
					if (auto p = tryAt(Offset(std::cos(a) * radius, std::sin(a) * radius))) return p;
				}
			return std::nullopt;
		}

		// The crew standing together facing the camera, the outer two a step
		// back, each turned a little toward the middle, in their own pose.
		// Every character is placed with traces (see PlaceInLine()): never
		// inside a wall, a prop or another character, never under the map.
		// One that has nowhere to stand is left out rather than drawn in a
		// wall.
		void UpdateLineup()
		{
			const auto roster = Roster();
			const unsigned int now = Now();
			if (lineupCount >= 0 && roster == lineupRoster)
			{
				if (lineupPlaced >= lineupCount || lineupRetries >= lineupMaxRetries || !Due(now, lineupRetryAt)) return;
				++lineupRetries;
				// Ground the spawn again too: it may not have had a floor yet.
				standing = anchorSpawn;
				Ground(standing.origin);
			}
			else lineupRetries = 0;
			const int count = static_cast<int>(std::ranges::count_if(roster, [](int m) { return m >= 0; }));
			lineupRoster = roster;
			lineupCount = count;
			for (auto& zombie : zombies) zombie = {};
			const bool collision = HasCollision();
			const float middle = (static_cast<float>(count) - 1.0f) * 0.5f;
			// The middle of the line first, so the crew stays together around
			// the spawn when room is short and the outer ones give way.
			std::array<std::size_t, survivorCount> order{};
			for (std::size_t i = 0; i < survivorCount; ++i) order[i] = i;
			std::ranges::stable_sort(order, [&](std::size_t a, std::size_t b)
			{
				return std::abs(static_cast<float>(a) - middle) < std::abs(static_cast<float>(b) - middle);
			});
			std::vector<Vec> taken;
			for (std::size_t slot : order)
			{
				auto& survivor = survivors[slot];
				survivor = {};
				if (roster[slot] < 0 || static_cast<int>(slot) >= count) continue;
				const int model = roster[slot];
				const float side = (middle - static_cast<float>(slot)) * lineupSpacing;
				const float forward = -std::abs(side) * 0.25f;
				Vec place{};
				if (collision)
				{
					const auto found = PlaceInLine(forward, side, taken);
					if (!found) continue;
					place = *found;
				}
				else
					place = Offset(forward, side);
				taken.push_back(place);
				survivor.home = survivor.state.origin = place;
				survivor.state.model = model;
				survivor.state.weapon = lineupWeapons[model];
				survivor.state.base = lineupPoses[model];
				survivor.state.yaw = standing.yaw - side * 0.18f;
				survivor.state.visible = true;
			}
			lineupPlaced = static_cast<int>(taken.size());
			if (lineupPlaced < count)
			{
				lineupRetryAt = now + lineupRetryMs;
				if (lineupRetries == 0 || lineupRetries == lineupMaxRetries)
					Logger::Print("menu actors: {} of {} characters have nowhere to stand on {} at ({:.0f}, {:.0f}, {:.0f}){}\n",
						count - lineupPlaced, count, currentMap, standing.origin[0], standing.origin[1], standing.origin[2],
						lineupRetries == lineupMaxRetries ? ", giving up" : ", trying again");
			}
			else if (lineupRetries > 0)
				Logger::Print("menu actors: all {} characters placed on {} after {} retries\n", count, currentMap, lineupRetries);
		}

		// A number to vary what the crew does, the same sequence every time.
		float Chance()
		{
			static unsigned int value = 2463534242u;
			value ^= value << 13;
			value ^= value >> 17;
			value ^= value << 5;
			return static_cast<float>(value % 10000) / 10000.0f;
		}

		// Dead Ops Arcade: nobody stands still. Each of the crew runs from one
		// place in the arena to the next, rather where the zombies are not, and
		// bends its way around them and the others.
		void RunAround(Survivor& survivor, unsigned int now, float dt)
		{
			constexpr float speed = 165.0f, arrived = 16.0f;
			auto& state = survivor.state;
			const float roam = BackdropData::arcade_roam * arenaRoom;

			if (survivor.running && (Distance(state.origin, survivor.goal) < arrived || Due(now, survivor.giveUp)))
			{
				survivor.running = false;
				survivor.nextGoal = now + static_cast<unsigned int>(Chance() * 450.0f);
			}
			if (!survivor.running && Due(now, survivor.nextGoal))
			{
				float best = -1;
				for (int attempt = 0; attempt < 8; ++attempt)
				{
					const float angle = Chance() * 360.0f * radians;
					const float radius = roam * std::sqrt(Chance());
					Vec place{standing.origin[0] + std::cos(angle) * radius, standing.origin[1] + std::sin(angle) * radius, state.origin[2]};
					const float way = Distance(state.origin, place);
					if (way < 50) continue;
					float room = 260;
					for (const auto& zombie : zombies)
						if (zombie.state.visible && !zombie.state.dead) room = std::min(room, Distance(place, zombie.state.origin));
					for (const auto& other : survivors)
						if (&other != &survivor && other.state.visible)
							room = std::min({room, 2 * Distance(place, other.state.origin), other.running ? 2 * Distance(place, other.goal) : 260.0f});
					if (room <= best) continue;
					if (!Ground(place) || std::abs(place[2] - state.origin[2]) > 40 || !Clear(state.origin, place)) continue;
					best = room;
					survivor.goal = place;
				}
				if (best >= 0)
				{
					survivor.running = true;
					survivor.giveUp = now + 400 + static_cast<unsigned int>(Distance(state.origin, survivor.goal) / speed * 1500.0f);
				}
				else survivor.nextGoal = now + 300;
			}

			std::array<float, 2> wanted{};
			if (survivor.running && state.action != Melee)
			{
				const float way = std::max(1.0f, Distance(state.origin, survivor.goal));
				for (std::size_t axis = 0; axis < 2; ++axis) wanted[axis] = (survivor.goal[axis] - state.origin[axis]) / way;
				const auto avoid = [&](const Vec& other, float reach)
				{
					const float away = std::max(1.0f, Distance(state.origin, other));
					if (away >= reach) return;
					for (std::size_t axis = 0; axis < 2; ++axis) wanted[axis] += (state.origin[axis] - other[axis]) / away * (1.0f - away / reach) * 1.6f;
				};
				for (const auto& zombie : zombies) if (zombie.state.visible && !zombie.state.dead) avoid(zombie.state.origin, 75);
				for (const auto& other : survivors) if (&other != &survivor && other.state.visible) avoid(other.state.origin, 50);
				const float length = std::hypot(wanted[0], wanted[1]);
				for (float& value : wanted) value = length > 0.05f ? value / length * speed : 0;
			}
			for (std::size_t axis = 0; axis < 2; ++axis)
				survivor.velocity[axis] += (wanted[axis] - survivor.velocity[axis]) * (1.0f - std::exp(-9.0f * dt));

			const float pace = std::hypot(survivor.velocity[0], survivor.velocity[1]);
			if (pace < 8) return;
			for (float deflection : {0.0f, 45.0f, -45.0f, 85.0f, -85.0f})
			{
				const float angle = std::atan2(survivor.velocity[1], survivor.velocity[0]) + deflection * radians;
				Vec next = state.origin;
				next[0] += std::cos(angle) * pace * dt;
				next[1] += std::sin(angle) * pace * dt;
				if (!Ground(next) || std::abs(next[2] - state.origin[2]) > 18 || !Clear(state.origin, next)) continue;
				state.origin = next;
				return;
			}
			// Walled in: somewhere else.
			survivor.velocity = {};
			survivor.running = false;
			survivor.nextGoal = now + 100;
		}

		// The legs for where it runs against where it aims. Without the run
		// loaded, the walk.
		unsigned int Legs(const Survivor& survivor)
		{
			if (std::hypot(survivor.velocity[0], survivor.velocity[1]) < 45) return RifleIdle;
			const float turn = std::remainder(std::atan2(survivor.velocity[1], survivor.velocity[0]) / radians - survivor.state.yaw, 360.0f);
			const unsigned int legs = std::abs(turn) <= 50 ? RunForward : std::abs(turn) >= 130 ? RunBack : turn > 0 ? RunLeft : RunRight;
			for (unsigned int clip : {legs, static_cast<unsigned int>(RunForward), static_cast<unsigned int>(Walk)})
				if (clips[0][clip]) return clip;
			return RifleIdle;
		}

		void Simulate(unsigned int now, float dt)
		{
			if (lineup)
			{
				UpdateLineup();
				return;
			}
			lineupCount = -1;
			UpdateRoster(now);
			const int count = static_cast<int>(std::ranges::count_if(survivors, [](const Survivor& s) { return s.state.visible; }));
			if (!count) return;
			// Dead Ops Arcade's pace: more of them, faster, from further out.
			const auto population = 16u + 3u * static_cast<unsigned int>(count);
			const auto spawnInterval = 1300u - 190u * static_cast<unsigned int>(count);
			const auto fireCooldown = 1300u + 250u * static_cast<unsigned int>(count);
			for (auto& zombie : zombies)
			{
				if (zombie.state.dead && Due(now, zombie.respawn)) zombie.state.visible = false;
			}
			const auto active = std::ranges::count_if(zombies, [](const Zombie& z) { return z.state.visible; });
			if (active < population && Due(now, nextSpawn))
			{
				nextSpawn = now + spawnInterval;
				for (auto& zombie : zombies)
				{
					if (zombie.state.visible) continue;
					for (unsigned int attempt = 0; attempt < 32; ++attempt)
					{
						const float angle = static_cast<float>((spawnSequence * 137 + attempt * 47) % 360) * radians;
						const float distance = 330.0f - static_cast<float>(attempt % 6) * 38.0f;
						Vec candidate = Offset(std::cos(angle) * distance, std::sin(angle) * distance);
						if (!Ground(candidate)) continue;
						bool reachable = false;
						for (const auto& survivor : survivors)
							if (survivor.state.visible && Clear(candidate, survivor.state.origin)) reachable = true;
						for (const auto& survivor : survivors)
							if (survivor.state.visible && Distance(candidate, survivor.state.origin) < 90) reachable = false;
						if (!reachable) continue;
						zombie = {};
						zombie.state.model = 4;
						zombie.state.weapon = -1;
						zombie.state.origin = candidate;
						zombie.state.visible = true;
						zombie.state.base = (++spawnSequence % 3 == 0) ? Run : Walk;
						zombie.state.variant = (spawnSequence * 5 + attempt) % zombieVariants;
						zombie.state.spawnedAt = now;
						// Face the survivors while climbing out.
						for (const auto& survivor : survivors)
							if (survivor.state.visible)
							{
								zombie.state.yaw = std::atan2(survivor.state.origin[1] - candidate[1], survivor.state.origin[0] - candidate[0]) / radians;
								break;
							}
						break;
					}
					break;
				}
			}

			for (auto& zombie : zombies)
			{
				auto& state = zombie.state;
				if (!state.visible || state.dead) continue;
				float distance = std::numeric_limits<float>::max();
				zombie.target = -1;
				for (std::size_t i = 0; i < survivorCount; ++i)
				{
					if (!survivors[i].state.visible) continue;
					const float next = Distance(state.origin, survivors[i].state.origin);
					if (next < distance) { distance = next; zombie.target = static_cast<int>(i); }
				}
				if (zombie.target < 0 || Rising(state, now)) continue;
				const auto& goal = survivors[zombie.target].state.origin;
				const float heading = std::atan2(goal[1] - state.origin[1], goal[0] - state.origin[0]) / radians;
				state.yaw = Turn(state.yaw, heading, dt * 6);
				if (state.action < ClipCount && now - state.actionStart < Duration(true, state.action)) continue;
				state.action = ClipCount;
				if (distance < LobbyCombat::attackDistance && LineOfSight(state.origin, goal))
				{
					Action(state, Attack, now);
					zombie.lastAttack = now;
					continue;
				}
				// A blocked zombie retries a few times a second, not every
				// frame: each try is two traces per direction.
				if (zombie.blockedSince && !Due(now, zombie.nextStep))
				{
					if (now - zombie.blockedSince > 6000) Despawn(zombie, now);
					continue;
				}
				const float speed = state.base == Run ? 65.0f : 30.0f;
				const float step = std::max(dt, zombie.blockedSince ? 0.05f : 0.0f);
				bool moved = false;
				for (float deflection : {0.0f, 40.0f, -40.0f, 80.0f, -80.0f, 120.0f, -120.0f})
				{
					const float angle = (heading + deflection) * radians;
					Vec next = state.origin;
					next[0] += std::cos(angle) * speed * step;
					next[1] += std::sin(angle) * speed * step;
					// The crowd check is arithmetic; do it before the traces.
					bool crowded = false;
					for (const auto& other : zombies)
						if (&other != &zombie && other.state.visible && !other.state.dead && Distance(other.state.origin, next) < 24) { crowded = true; break; }
					if (crowded) continue;
					if (!Ground(next) || std::abs(next[2] - state.origin[2]) > 18 || !Clear(state.origin, next)) continue;
					state.origin = next;
					moved = true;
					break;
				}
				if (!moved) zombie.nextStep = now + 150;
				if (moved) zombie.blockedSince = 0;
				else if (!zombie.blockedSince) zombie.blockedSince = now;
				else if (now - zombie.blockedSince > 6000) Despawn(zombie, now);
			}

			for (auto& survivor : survivors)
			{
				auto& state = survivor.state;
				if (!state.visible) continue;
				if (Due(now, survivor.nextWeapon))
				{
					state.weapon = 1 + state.weapon % 3;
					survivor.nextWeapon = now + 25000;
				}
				RunAround(survivor, now, dt);
				// Pick a target a few times a second rather than every frame,
				// nearest first, tracing only until one is in sight: this was
				// a line-of-sight trace per survivor per zombie per frame, the
				// bulk of the backdrop's cost.
				const auto targetable = [now](const State& z)
				{
					return z.visible && !z.dead && !(z.spawnedAt && now - z.spawnedAt < riseMs / 2);
				};
				int target = survivor.target;
				if (target >= 0 && !targetable(zombies[target].state)) target = -1;
				if (target < 0 || Due(now, survivor.nextScan))
				{
					survivor.nextScan = now + 220;
					std::array<std::pair<float, int>, zombieCount> order{};
					std::size_t candidates = 0;
					for (std::size_t i = 0; i < zombieCount; ++i)
					{
						if (!targetable(zombies[i].state)) continue;
						const float distance = Distance(state.origin, zombies[i].state.origin);
						if (distance < 500) order[candidates++] = {distance, static_cast<int>(i)};
					}
					std::sort(order.begin(), order.begin() + candidates);
					target = -1;
					for (std::size_t c = 0; c < candidates && c < 6; ++c)
						if (LineOfSight(state.origin, zombies[order[c].second].state.origin)) { target = order[c].second; break; }
				}
				const float best = target >= 0 ? Distance(state.origin, zombies[target].state.origin) : 500.0f;
				survivor.target = target;
				if (target >= 0)
				{
					const auto& goal = zombies[target].state.origin;
					state.yaw = Turn(state.yaw, std::atan2(goal[1] - state.origin[1], goal[0] - state.origin[0]) / radians, dt * 5);
				}
				else if (survivor.running) state.yaw = Turn(state.yaw, std::atan2(survivor.velocity[1], survivor.velocity[0]) / radians, dt * 5);
				// After the aim: the legs go by where it runs, seen from there.
				state.base = Legs(survivor);
				if (survivor.meleeImpact && Due(now, survivor.meleeImpact))
				{
					for (auto& zombie : zombies)
						if (zombie.state.visible && !zombie.state.dead && LobbyCombat::InMeleeSweep(
							zombie.state.origin[0] - state.origin[0], zombie.state.origin[1] - state.origin[1], state.yaw * radians)) Kill(zombie, now);
					survivor.meleeImpact = 0;
				}
				if (state.action < ClipCount && now - state.actionStart >= Duration(false, state.action)) state.action = ClipCount;
				if (target < 0 || !Due(now, survivor.nextShot) || state.action == Melee) continue;
				if (best < LobbyCombat::meleeDistance && zombies[target].state.action == Attack && now - zombies[target].lastAttack > 450)
				{
					Action(state, Melee, now);
					survivor.meleeImpact = now + 280;
					survivor.nextShot = now + 1300;
					survivor.burst = 0;
				}
				else if (best > LobbyCombat::gunSafetyDistance)
				{
					Action(state, state.weapon == 0 ? Fire : state.weapon == 3 ? ShotgunFire : RifleFire, now);
					if (!survivor.burst) survivor.burst = state.weapon == 3 ? 1 : 3;
					if (--survivor.burst == 0)
					{
						Kill(zombies[target], now);
						survivor.nextShot = now + fireCooldown;
					}
					else survivor.nextShot = now + (state.weapon == 0 ? 160 : 115);
				}
			}
		}

		void TintEyes(Game::XModel* model)
		{
			if (!model || !model->materialHandles) return;
			for (unsigned int i = 0; i < model->numsurfs; ++i)
			{
				auto* material = model->materialHandles[i];
				if (!material || !material->info.name || !material->constantTable) continue;
				std::string name = material->info.name;
				std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				if (name.find("eye") == std::string::npos) continue;
				bool tinted = false;
				for (unsigned int c = 0; c < material->constantCount; ++c)
				{
					auto& constant = material->constantTable[c];
					if (std::strncmp(constant.name, "colorTint", sizeof(constant.name)) != 0) continue;
					tinted = true;
					if (std::ranges::any_of(eyeTints, [&](const EyeTint& t) { return t.constant == &constant; })) break;
					EyeTint saved{&constant, {}};
					std::copy_n(constant.literal, 4, saved.original.begin());
					eyeTints.push_back(saved);
					std::ranges::copy(eyeTint, constant.literal);
					Logger::Print("menu actors: red eyes on {} ({})\n", material->info.name, model->name);
					break;
				}
				if (!tinted) Logger::Print("menu actors: eye material {} of {} has no colorTint, its eyes stay as they are\n", material->info.name, model->name);
			}
		}

		void RestoreEyes()
		{
			for (const auto& tint : eyeTints) std::ranges::copy(tint.original, tint.constant->literal);
			eyeTints.clear();
		}

		bool Valid(const State& state)
		{
			return state.model >= 0 && state.model < 5 && state.weapon >= -1 && state.weapon < 4 && state.variant < zombieVariants
				&& state.base < ClipCount && state.action <= ClipCount && std::isfinite(state.yaw)
				&& std::ranges::all_of(state.origin, [](float n) { return std::isfinite(n) && std::abs(n) < 10000000; });
		}
		void Publish(unsigned int now)
		{
			static unsigned int last = 0;
			if (now - last < 100 || !Party::IsHostingParty()) return;
			last = now;
			Packet packet;
			packet.map = currentMap;
			packet.time = now;
			for (std::size_t i = 0; i < survivorCount; ++i) packet.survivors[i] = survivors[i].state;
			for (std::size_t i = 0; i < zombieCount; ++i) packet.zombies[i] = zombies[i].state;
			const auto bytes = nlohmann::json::to_msgpack(nlohmann::json(packet));
			std::string compressed(compressBound(static_cast<uLong>(bytes.size())), '\0');
			uLongf length = static_cast<uLongf>(compressed.size());
			if (compress2(reinterpret_cast<Bytef*>(compressed.data()), &length, bytes.data(), static_cast<uLong>(bytes.size()), Z_BEST_SPEED) != Z_OK || length > 8192) return;
			compressed.resize(length);
			std::lock_guard lock(snapshotMutex);
			published = std::move(compressed);
		}

		void ReleaseTreasure()
		{
			for (auto& piece : treasure)
			{
				if (piece.created) DObjFree(piece.Object());
				piece.created = false;
				piece.droppedAt = 0;
			}
			nextTreasure = 0;
			wasDead = {};
		}

		// Drop something where a zombie has just been shot, and draw what lies
		// around, turning and bobbing as in the game, until it sinks away.
		template <std::size_t N>
		void DrawTreasure(const std::array<State, N>& states)
		{
			const unsigned int now = Now();
			for (std::size_t i = 0; i < zombieCount; ++i)
			{
				const auto& state = states[survivorCount + i];
				const bool dead = state.visible && state.dead && state.action == Death;
				if (dead && !wasDead[i])
				{
					const std::size_t slot = nextTreasure++ % treasureCount;
					auto& piece = treasure[slot];
					if (!piece.created)
						if (auto* model = treasureModels[slot % treasureModels.size()]; model && model->numLods)
						{
							DObjModel_s entry[1]{{model, 0, false, {}}};
							piece.object = {};
							DObjCreate(entry, 1, nullptr, reinterpret_cast<char*>(piece.object.data()), firstTreasureEntity + static_cast<unsigned int>(slot));
							piece.created = true;
						}
					piece.origin = state.origin;
					piece.droppedAt = now ? now : 1;
				}
				wasDead[i] = dead;
			}
			for (std::size_t slot = 0; slot < treasureCount; ++slot)
			{
				auto& piece = treasure[slot];
				if (!piece.created || !piece.droppedAt) continue;
				const unsigned int age = now - piece.droppedAt;
				if (age >= treasureMs) { piece.droppedAt = 0; continue; }
				const float up = Smooth(static_cast<float>(age) / 350.0f);
				const float gone = age > treasureMs - treasureSinkMs ? Smooth(static_cast<float>(age - (treasureMs - treasureSinkMs)) / treasureSinkMs) : 0.0f;
				piece.pose = {};
				std::ranges::copy(piece.origin, piece.pose.origin);
				piece.pose.origin[2] += 18.0f * up + 3.0f * std::sin(static_cast<float>(age) * 0.004f) - 40.0f * gone;
				piece.pose.angles[1] = std::fmod(static_cast<float>(age) * 0.12f + static_cast<float>(slot) * 47.0f, 360.0f);
				Vec light = piece.origin;
				light[2] += 35;
				R_AddDObjToScene(piece.Object(), &piece.pose, firstTreasureEntity + static_cast<unsigned int>(slot), 0, light.data(), 0);
			}
		}

		void Draw(NativeActor& actor, const State& state, unsigned int entity, unsigned int now, float dt)
		{
			const auto& parts = clips[state.model == 4];
			const unsigned int base = parts[state.base] ? state.base : Idle;
			const unsigned int action = state.action < ClipCount && parts[state.action] ? state.action : ClipCount;
			if (base != actor.lastBase || action != actor.lastAction || (action < ClipCount && state.actionStart != actor.lastActionStart))
			{
				const auto clear = Engine::Bind<void (*)(XAnimTree_s*, unsigned int, float)>(0x1402B1350);
				clear(actor.tree, 0, 0.08f);
				const bool fullBodyAction = state.model == 4 && action < ClipCount;
				if (!fullBodyAction) XAnimSetCompleteGoalWeight(actor.Object(), base + 1, 1, 0.08f, 0, 0, 0, 0);
				if (action < ClipCount) XAnimSetCompleteGoalWeight(actor.Object(), action + 1, 1, 0.06f, 0, 0, 0, 1);
				actor.lastBase = base;
				actor.lastAction = action;
				actor.lastActionStart = state.actionStart;
			}
			const auto setTime = Engine::Bind<void (*)(XAnimTree_s*, unsigned int, float)>(0x1402B43B0);
			const auto duration = std::max(1u, Duration(state.model == 4, base));
			setTime(actor.tree, base + 1, static_cast<float>((now + entity * 173) % duration) / static_cast<float>(duration));
			if (action < ClipCount)
				setTime(actor.tree, action + 1, std::clamp(static_cast<float>(now - state.actionStart) / static_cast<float>(std::max(1u, Duration(state.model == 4, action))), 0.0f, 0.999f));
			actor.pose = {};
			std::ranges::copy(state.origin, actor.pose.origin);
			actor.pose.origin[2] -= Burial(state, now);
			actor.pose.angles[1] = state.yaw;
			DObjUpdateClientInfo(actor.Object(), dt, false);
			Vec lightOrigin = state.origin;
			lightOrigin[2] += 35;
			R_AddDObjToScene(actor.Object(), &actor.pose, entity, 0, lightOrigin.data(), 0);
		}
	}

	bool Actors::IsReady() { return ready; }
	bool Actors::IsPrepared() { return prepared; }

	std::optional<std::array<float, 3>> Actors::CrewCenter()
	{
		return crewCenter;
	}

	void Actors::SetLineup(bool enabled, float room)
	{
		if (!enabled)
		{
			arenaRoom = std::clamp(room, 0.45f, 1.0f);
			room = 1.0f;
		}
		const float spacing = 52.0f * std::clamp(room, 0.65f, 1.0f);
		if (lineup == enabled && spacing == lineupSpacing) return;
		lineup = enabled;
		lineupSpacing = spacing;
		lineupCount = -1;
		crewCenter.reset();
		survivors = {};
		zombies = {};
	}

	float Actors::Clearance(const std::array<float, 3>& from, const std::array<float, 3>& to)
	{
		// The camera collides with what you can see, not with player clips
		// (0x10000, not in the mask), which fill the air around many spawns, and it keeps a
		// small box clear around itself so it never grazes a wall. A trace
		// that starts in solid (the subject's point inside a prop) says
		// nothing about the camera's path, so it counts as clear.
		// What a bullet would hit (MASK_SHOT less water): walls, props, trees.
		constexpr Game::Bounds camera{{0, 0, 0}, {8, 8, 8}};
		const auto hit = Trace(from, to, false, &camera, 0x2806811);
		if (hit.startsolid || hit.allsolid) return 1;
		return std::clamp(hit.fraction, 0.0f, 1.0f);
	}

	bool Actors::Floor(std::array<float, 3>& point)
	{
		return Ground(point);
	}

	void Actors::Prepare()
	{
		if (prepared || !Game::Sys_IsDatabaseReady2()) return;
		const auto loaded = [](Game::XAssetType type, const char* name) -> void*
		{
			auto* entry = Game::DB_FindXAssetEntry(type, name);
			return entry && !Game::DB_IsXAssetDefault(type, name) ? entry->asset.header.data : nullptr;
		};
		for (std::size_t i = 0; i < models.size(); ++i) models[i] = static_cast<Game::XModel*>(loaded(Game::ASSET_TYPE_XMODEL, modelNames[i]));
		for (std::size_t i = 0; i < weapons.size(); ++i) weapons[i] = static_cast<Game::XModel*>(loaded(Game::ASSET_TYPE_XMODEL, weaponNames[i]));
		for (std::size_t i = 0; i < zombieBodies.size(); ++i) zombieBodies[i] = static_cast<Game::XModel*>(loaded(Game::ASSET_TYPE_XMODEL, zombieBodyNames[i]));
		for (std::size_t i = 0; i < zombieHeads.size(); ++i) zombieHeads[i] = static_cast<Game::XModel*>(loaded(Game::ASSET_TYPE_XMODEL, zombieHeadNames[i]));
		for (std::size_t i = 0; i < treasureModels.size(); ++i) treasureModels[i] = static_cast<Game::XModel*>(loaded(Game::ASSET_TYPE_XMODEL, treasureNames[i]));
		const bool honorGuard = std::ranges::any_of(zombieBodies, [](const auto* m) { return m && m->numLods; })
			&& std::ranges::any_of(zombieHeads, [](const auto* m) { return m && m->numLods; });
		for (std::size_t kind = 0; kind < clips.size(); ++kind)
			for (std::size_t i = 0; i < ClipCount; ++i)
			{
				const auto* name = kind ? zombieClips[i] : playerClips[i];
				clips[kind][i] = name ? static_cast<Game::XAnimParts*>(loaded(Game::ASSET_TYPE_XANIMPARTS, name)) : nullptr;
			}
		const bool survivorsLoaded = std::all_of(models.begin(), models.begin() + 4, [](const auto* model) { return model && model->numLods; });
		const bool zombiesLoaded = honorGuard || (models[4] && models[4]->numLods);
		prepared = survivorsLoaded && zombiesLoaded && clips[0][Idle] && clips[1][Idle];
		if (prepared)
		{
			if (honorGuard) for (auto* head : zombieHeads) TintEyes(head);
			else TintEyes(models[4]);
		}
		Logger::Print("menu actors: native Primis/zombie models {} ({} zombies, using zw3.ff and zw3_common.ff)\n",
			prepared ? "ready" : "unavailable", honorGuard ? "honor guard" : "fallback");
	}

	void Actors::Reset()
	{
		if (std::ranges::any_of(entities, [](const NativeActor& actor) { return actor.created; })
			|| std::ranges::any_of(treasure, &Treasure::created)) R_SyncRenderThread();
		for (auto& actor : entities) actor.Release();
		ReleaseTreasure();
		RestoreEyes();
		lineupCount = -1;
		lineupPlaced = 0;
		lineupRetries = 0;
		crewCenter.reset();
		survivors = {};
		zombies = {};
		currentMap.clear();
		prepared = ready = false;
		nextSpawn = spawnSequence = 0;
		std::lock_guard lock(snapshotMutex);
		published.clear();
	}

	void Actors::DrawScene(const BackdropData::spawn& anchor, std::string_view map, float dt)
	{
		if (map != currentMap)
		{
			Reset();
			anchorSpawn = standing = anchor;
			Ground(standing.origin);
			currentMap = map;
			nextSpawn = Now() + 1200;
		}
		Prepare();
		if (!prepared) return;
		std::array<State, survivorCount + zombieCount> states{};
		unsigned int now = Now();
		bool received = false;
		if (Party::IsLobbySceneClient())
		{
			std::lock_guard lock(snapshotMutex);
			if (remote && remote->map == currentMap && now - receivedAt < 2000)
			{
				received = true;
				const float blend = std::clamp(static_cast<float>(now - receivedAt) / 100.0f, 0.0f, 1.0f);
				now += static_cast<unsigned int>(clockOffset.load());
				for (std::size_t i = 0; i < states.size(); ++i)
				{
					states[i] = i < survivorCount ? remote->survivors[i] : remote->zombies[i - survivorCount];
					if (!previousRemote || previousRemote->map != remote->map) continue;
					const auto& before = i < survivorCount ? previousRemote->survivors[i] : previousRemote->zombies[i - survivorCount];
					if (!before.visible || before.dead || states[i].dead || before.model != states[i].model || Distance(before.origin, states[i].origin) > 64) continue;
					for (std::size_t axis = 0; axis < 3; ++axis) states[i].origin[axis] = std::lerp(before.origin[axis], states[i].origin[axis], blend);
					states[i].yaw = Turn(before.yaw, states[i].yaw, blend);
				}
			}
		}
		else ClearRemoteScene();
		if (!received)
		{
			Simulate(now, std::clamp(dt, 0.0f, 0.1f));
			Publish(now);
			for (std::size_t i = 0; i < survivorCount; ++i) states[i] = survivors[i].state;
			for (std::size_t i = 0; i < zombieCount; ++i) states[i + survivorCount] = zombies[i].state;
		}
		bool changing = false;
		for (std::size_t i = 0; i < states.size(); ++i)
			if (entities[i].created && (!states[i].visible || entities[i].model != states[i].model || entities[i].weapon != states[i].weapon
				|| (states[i].model == 4 && entities[i].variant != states[i].variant))) changing = true;
		if (changing) R_SyncRenderThread();
		for (std::size_t i = 0; i < states.size(); ++i)
		{
			auto& actor = entities[i];
			const auto& state = states[i];
			if (actor.created && (!state.visible || actor.model != state.model || actor.weapon != state.weapon
				|| (state.model == 4 && actor.variant != state.variant))) actor.Release();
			if (state.visible && !actor.created) actor.Create(state.model, state.weapon, state.variant, static_cast<unsigned int>(i) + 32);
		}
		// Where the crew stands, for the camera to frame them.
		{
			Vec sum{};
			int seen = 0;
			for (std::size_t i = 0; i < survivorCount; ++i)
				if (states[i].visible)
				{
					for (std::size_t axis = 0; axis < 3; ++axis) sum[axis] += states[i].origin[axis];
					++seen;
				}
			if (seen) crewCenter = Vec{sum[0] / seen, sum[1] / seen, sum[2] / seen};
			else crewCenter.reset();
		}
		ready = false;
		for (std::size_t i = 0; i < states.size(); ++i)
			if (states[i].visible && entities[i].created)
			{
				Draw(entities[i], states[i], static_cast<unsigned int>(i) + 32, now, dt);
				ready = true;
			}
		if (!lineup) DrawTreasure(states);
	}

	std::string Actors::GetSceneSnapshot()
	{
		std::lock_guard lock(snapshotMutex);
		return published;
	}
	void Actors::ReceiveSceneSnapshot(const std::string& bytes, bool immediate)
	{
		if (bytes.empty() || bytes.size() > 8192) return;
		std::array<Bytef, 65536> unpacked{};
		uLongf length = static_cast<uLongf>(unpacked.size());
		if (uncompress(unpacked.data(), &length, reinterpret_cast<const Bytef*>(bytes.data()), static_cast<uLong>(bytes.size())) != Z_OK) return;
		try
		{
			auto packet = nlohmann::json::from_msgpack(unpacked.data(), unpacked.data() + length).get<Packet>();
			if (packet.version != 5 || !BackdropData::find_stage(packet.map)
				|| !std::ranges::all_of(packet.survivors, Valid) || !std::ranges::all_of(packet.zombies, Valid)) return;
			std::lock_guard lock(snapshotMutex);
			if (remote && remote->map == packet.map && !Due(packet.time, remote->time)) return;
			previousRemote = remote;
			remote = std::move(packet);
			receivedAt = Now();
			if (immediate) clockOffset = static_cast<int>(remote->time - receivedAt);
		}
		catch (const nlohmann::json::exception&) {}
	}
	void Actors::PollLocalScene() { /* Party transports native scene snapshots. */ }
	void Actors::ClearRemoteScene()
	{
		std::lock_guard lock(snapshotMutex);
		remote.reset();
		previousRemote.reset();
	}
	void Actors::ReceiveSceneClock(unsigned int sent, unsigned int hostTime)
	{
		const auto now = Now();
		const auto roundTrip = now - sent;
		if (roundTrip < 1000) clockOffset = static_cast<int>(hostTime + roundTrip / 2 - now);
	}
	Actors::Actors()
	{
		if (Dedicated::IsEnabled() || ZoneBuilder::IsEnabled()) return;
		Scheduler::OnShutdown([] { Reset(); });
	}
}
