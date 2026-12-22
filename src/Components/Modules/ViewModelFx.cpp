#include "STDInclude.hpp"

#include "ViewModelFxSetup.hpp"
#include "Dedicated.hpp"
#include "Events.hpp"
#include "Logger.hpp"
#include "ServerCommands.hpp"
#include "GSC/Script.hpp"

namespace Components::ViewModelFxSetup
{
	constexpr char viewmodelFxServerCommand = 22;
	constexpr std::string_view viewmodelFxSubcommand = "vmfx";

	constexpr std::uintptr_t CG_UpdateViewWeapon_CreateDObjCall = 0x1400C854A;
	constexpr std::uintptr_t Com_ClientDObjCreate = 0x1401FBC10;
	constexpr std::uintptr_t CG_WeaponFlash_PlayBoltedEffectCall = 0x1400C0333;
	constexpr std::uintptr_t CG_PlayBoltedEffect = 0x1400AF2C0;
	constexpr std::uintptr_t FX_StopBoltedEffect = 0x14015B460;
	constexpr int rightHandDObjHandle = 0x800;
	constexpr int leftHandDObjHandle = 0x801;

	struct ViewmodelPart
	{
		Game::XModel* model;
		unsigned short boneName;
		bool ignoreCollision;
	};

	static_assert(sizeof(ViewmodelPart) == 16);

	// The looping effects on the gun of each hand. They are bolted to a bone index of the hand's
	// DObj, so they have to end before the next gun takes that DObj handle.
	struct GunEffect
	{
		const Game::FxEffectDef* fx;
		unsigned char boneIndex;

		bool operator==(const GunEffect&) const = default;
	};

	static std::array<std::vector<GunEffect>, 2> gunEffects;

	static Utils::Hook leftGunHook;
	static Utils::Hook leftFlashHook;

	// An akimbo weapon has one gun model and one muzzle flash for both hands. An asset with the same
	// name and "_lh" behind it replaces them in the left hand, for pairs whose two guns differ.
	template <typename T>
	static T* FindLeftHandAsset(const Game::XAssetType type, T* asset, const char* name)
	{
		if (!asset || !name || !*name)
		{
			return asset;
		}

		const std::string leftName = std::string(name) + "_lh";

		if (!Game::DB_FindXAssetEntry(type, leftName.data()))
		{
			return asset;
		}

		auto* const left = static_cast<T*>(Game::DB_FindXAssetHeader(type, leftName.data()));
		return left ? left : asset;
	}

	static void StopGunEffect(const int hand, const GunEffect& effect)
	{
		reinterpret_cast<void(*)(int, const Game::FxEffectDef*, int, int)>(Utils::Hook::Rebase(FX_StopBoltedEffect))(0, effect.fx, rightHandDObjHandle + hand, effect.boneIndex);
	}

	static void* CreateViewmodelDObj_Stub(ViewmodelPart* parts, unsigned short partCount, void* tree, int handle, int localClientNum)
	{
		if (handle == rightHandDObjHandle || handle == leftHandDObjHandle)
		{
			const int hand = handle - rightHandDObjHandle;

			for (const auto& effect : gunEffects[hand])
			{
				StopGunEffect(hand, effect);
			}

			gunEffects[hand].clear();
		}

		// The first part is the hands, the second one the gun.
		if (handle == leftHandDObjHandle && partCount > 1 && parts[1].model)
		{
			parts[1].model = FindLeftHandAsset(Game::ASSET_TYPE_XMODEL, parts[1].model, parts[1].model->name);
		}

		return reinterpret_cast<void*(*)(ViewmodelPart*, unsigned short, void*, int, int)>(Utils::Hook::Rebase(Com_ClientDObjCreate))(parts, partCount, tree, handle, localClientNum);
	}

	static void PlayViewmodelFlash_Stub(int localClientNum, const Game::FxEffectDef* fx, int handle, unsigned int boneName)
	{
		if (handle == leftHandDObjHandle && fx)
		{
			fx = FindLeftHandAsset(Game::ASSET_TYPE_FX, fx, fx->name);
		}

		Game::CG_PlayBoltedEffect(localClientNum, fx, handle, boneName);
	}

	static void InstallLeftHandHooks()
	{
		if (!Utils::Hook::BranchesTo(CG_UpdateViewWeapon_CreateDObjCall, Com_ClientDObjCreate, HOOK_CALL)
			|| !leftGunHook.Initialize(CG_UpdateViewWeapon_CreateDObjCall, reinterpret_cast<void*>(CreateViewmodelDObj_Stub), HOOK_CALL)->Install()->IsInstalled())
		{
			Logger::Error("viewmodel: could not hook the viewmodel creation, akimbo weapons show the right gun in both hands\n");
		}
		else
		{
			leftGunHook.Quick();
		}

		if (!Utils::Hook::BranchesTo(CG_WeaponFlash_PlayBoltedEffectCall, CG_PlayBoltedEffect, HOOK_CALL)
			|| !leftFlashHook.Initialize(CG_WeaponFlash_PlayBoltedEffectCall, reinterpret_cast<void*>(PlayViewmodelFlash_Stub), HOOK_CALL)->Install()->IsInstalled())
		{
			Logger::Error("viewmodel: could not hook the muzzle flash, akimbo weapons use the right flash in both hands\n");
		}
		else
		{
			leftFlashHook.Quick();
		}
	}

	static bool OnViewmodelFxCommand(const Command::Params* params)
	{
		if (params->Size() < 2 || params->Get(1) != viewmodelFxSubcommand)
		{
			return false;
		}

		if (params->Size() < 6)
		{
			return true;
		}

		const bool isStart = params->Get(2)[0] == '1';
		const int hand = params->Get(3)[0] == '1' ? 1 : 0;
		const char* const fxName = params->Get(5);

		if (!Game::DB_FindXAssetEntry(Game::ASSET_TYPE_FX, fxName))
		{
			return true;
		}

		const auto* const fx = static_cast<const Game::FxEffectDef*>(Game::DB_FindXAssetHeader(Game::ASSET_TYPE_FX, fxName));
		const unsigned int tagName = Game::SL_FindLowercaseString(params->Get(4));

		if (!fx || !tagName)
		{
			return true;
		}

		const Game::DObj* const dobj = Game::Com_GetClientDObj(rightHandDObjHandle + hand, 0);
		GunEffect effect = { fx, 0xFE };

		if (!dobj || !Game::DObjGetBoneIndex(dobj, tagName, &effect.boneIndex))
		{
			return true;
		}

		auto& effects = gunEffects[hand];
		const auto running = std::find(effects.begin(), effects.end(), effect);

		if (isStart)
		{
			const bool isLooping = fx->elemDefCountLooping > 0;

			if (isLooping && running != effects.end())
			{
				return true;
			}

			Game::CG_PlayBoltedEffect(0, fx, rightHandDObjHandle + hand, tagName);

			if (isLooping)
			{
				effects.push_back(effect);
			}
		}
		else if (running != effects.end())
		{
			StopGunEffect(hand, effect);
			effects.erase(running);
		}

		return true;
	}

	// <player> PlayFXOnViewmodel( <fx>, <tag>, [hand] ), <player> StopFXOnViewmodel( <fx>, <tag>, [hand] )
	// Only this player sees the effect, on the gun in their own view. The hand is 0 (right) or 1 (left).
	static void SendViewmodelFx(const Game::scr_entref_t entref, const bool isStart)
	{
		if (entref.classnum || entref.entnum >= Game::MAX_CLIENTS)
		{
			GSC::Script::Scr_ObjectError("not a player");
			return;
		}

		const unsigned int paramCount = Game::Scr_GetNumParam();

		if (paramCount < 2 || paramCount > 3)
		{
			GSC::Script::Scr_Error(Utils::String::VA("usage: <player> %s( <fx name>, <tag>, [hand] )\n", isStart ? "PlayFXOnViewmodel" : "StopFXOnViewmodel"));
			return;
		}

		const std::string fxName = Game::Scr_GetString(0);
		const std::string tagName = Game::Scr_GetString(1);
		const int hand = paramCount == 3 && Game::Scr_GetInt(2) ? 1 : 0;

		if (fxName.find_first_of("\"; ") != std::string::npos || tagName.find_first_of("\"; ") != std::string::npos)
		{
			GSC::Script::Scr_Error("the effect and the tag must not contain spaces, quotes or semicolons\n");
			return;
		}

		const int clientNum = static_cast<int>(entref.entnum);

		if (clientNum >= *Game::svs_clientCount || Game::svs_clients[clientNum].header.state < Game::CS_ACTIVE || Game::svs_clients[clientNum].bIsTestClient)
		{
			return;
		}

		Game::SV_GameSendServerCommand(clientNum, Game::SV_CMD_CAN_IGNORE,
			Utils::String::Format("{:c} {} {} {} {} {}", viewmodelFxServerCommand, viewmodelFxSubcommand, isStart ? 1 : 0, hand, tagName, fxName));
	}

	static void AddScriptFunctions()
	{
		GSC::Script::AddFunction("PlayViewmodelFX", []
		{
			if (Game::Scr_GetNumParam() != 2)
			{
				GSC::Script::Scr_Error("PlayViewmodelFX() called with wrong params.\n");
				return;
			}

			const char* fxName = Game::Scr_GetString(0);
			const unsigned int tagName = Game::Scr_GetConstString(1);

			auto* const fx = static_cast<const Game::FxEffectDef*>(Game::DB_FindXAssetHeader(Game::ASSET_TYPE_FX, fxName));

			if (!fx)
			{
				GSC::Script::Scr_Error(Utils::String::VA("PlayViewmodelFX(): FX '%s' not found", fxName));
				return;
			}

			const int clientNum = 0;
			const Game::DObj* dobj = Game::Com_GetClientDObj(clientNum, 0);

			if (!dobj)
			{
				GSC::Script::Scr_Error("PlayViewmodelFX(): Could not get DObj for local player");
				return;
			}

			unsigned char boneIndex = 0;

			if (!Game::DObjGetBoneIndex(dobj, tagName, &boneIndex))
			{
				GSC::Script::Scr_Error(Utils::String::VA("PlayViewmodelFX(): clientNum '%d' does not have bone '%s'", clientNum, Game::SL_ConvertToString(tagName)));
				return;
			}

			Game::CG_PlayBoltedEffect(0, fx, dobj->entnum, tagName);
		});

		GSC::Script::AddFunction("PVMFX_BOTH", []
		{
			if (Game::Scr_GetNumParam() != 2)
			{
				GSC::Script::Scr_Error("PVMFX_BOTH() called with wrong params. Expected 2.\n");
				return;
			}

			const char* fxName = Game::Scr_GetString(0);
			const unsigned int tagName = Game::Scr_GetConstString(1);

			auto* const fx = static_cast<const Game::FxEffectDef*>(Game::DB_FindXAssetHeader(Game::ASSET_TYPE_FX, fxName));

			if (!fx)
			{
				GSC::Script::Scr_Error(Utils::String::VA("PVMFX_BOTH(): FX '%s' not found", fxName));
				return;
			}

			for (int hand = 0; hand <= 1; ++hand)
			{
				const int fpDObjHandle = Game::CG_WeaponDObjHandle(hand);

				if (fpDObjHandle)
				{
					Game::CG_PlayBoltedEffect(0, fx, fpDObjHandle, tagName);
					Game::CG_StopBoltedEffects(0, nullptr, fpDObjHandle, tagName);
				}
			}

			const int clientNum = 0;
			const Game::DObj* tpDObj = Game::Com_GetClientDObj(clientNum, 0);

			if (tpDObj)
			{
				Game::CG_PlayBoltedEffect(0, fx, tpDObj->entnum, tagName);
				Game::CG_StopBoltedEffects(0, nullptr, tpDObj->entnum, tagName);
			}
		});
	}

	Setup::Setup()
	{
		AddScriptFunctions();

		GSC::Script::AddMethod("PlayFXOnViewmodel", [](const Game::scr_entref_t entref) { SendViewmodelFx(entref, true); });
		GSC::Script::AddMethod("StopFXOnViewmodel", [](const Game::scr_entref_t entref) { SendViewmodelFx(entref, false); });

		if (Dedicated::IsEnabled())
		{
			return;
		}

		ServerCommands::OnCommand(viewmodelFxServerCommand, OnViewmodelFxCommand);
		InstallLeftHandHooks();

		Events::OnCGameInit([]
		{
			for (auto& effects : gunEffects)
			{
				effects.clear();
			}
		});
	}
}
