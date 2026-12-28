#include "STDInclude.hpp"

#include "ViewModelFxSetup.hpp"
#include "Dedicated.hpp"
#include "Events.hpp"
#include "Logger.hpp"
#include "Scheduler.hpp"
#include "ServerCommands.hpp"
#include "Weapon.hpp"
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
	constexpr std::uintptr_t CG_DObjCalcPose_DoControllersCall = 0x1400E12D0;
	constexpr std::uintptr_t CG_DoControllers = 0x1400E1840;
	constexpr std::uintptr_t DObjSetControlTagAngles = 0x1402AFAB0;
	constexpr std::uintptr_t cgArray = 0x1404769A0;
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
		unsigned int tagName;

		bool operator==(const GunEffect&) const = default;
	};

	static std::array<std::vector<GunEffect>, 2> gunEffects;

	// A melee weapon takes the gun's place for the length of a strike. The gun's looping effects
	// wait here and start again when the same gun is back.
	struct PausedEffects
	{
		const Game::XModel* gun;
		std::vector<GunEffect> effects;
	};

	static std::array<PausedEffects, 2> pausedEffects;
	static std::array<const Game::XModel*, 2> gunModels;

	// BO2's Paralyzer has a number on three wheels beside the sight and coils that glow blue when it
	// is cold and red when it is hot. Its engine turns the wheels ("tag_control_dial_1" for the
	// hundreds, "_2" and "_3") and colours the glow with the heat of the weapon. IW4 weapons have no
	// heat, so the shots left in the clip are the number and the shots gone are the heat here. Any
	// gun with these bones and with the two glow colours in its materials gets it.
	constexpr std::size_t dialCount = 3;
	constexpr std::array<const char*, dialCount> dialTags = { "tag_control_dial_1", "tag_control_dial_2", "tag_control_dial_3" };
	constexpr unsigned char noBone = 0xFE;
	constexpr float dialDegreesPerSecond = 360.0f;
	// The hashes of the material constants "t6EmScale" (the glow as it is drawn) and "t6EmHot".
	constexpr unsigned int glowHash = 0xB8F5EE72;
	constexpr unsigned int hotGlowHash = 0x73D39EB9;

	struct GlowMaterial
	{
		float* glow;
		const float* hot;
		std::array<float, 3> cold;
	};

	// The crystals of BO2's upgraded staffs shine brighter while the shot is charged: each of them from
	// its own charge level on, with another image. "t6EmCharged" is that glow with the level behind it.
	constexpr unsigned int chargedGlowHash = 0xDC23CD74;
	constexpr unsigned int glowMapHash = 0xCC420CB7; // "t6EmissionMap"
	constexpr unsigned int chargedGlowMapHash = 0x44400F2A; // "t6EmissionOn"
	constexpr int maxChargeLevel = 3;

	struct ChargeMaterial
	{
		float* glow;
		const float* charged;
		std::array<float, 3> calm;
		Game::GfxImage** image;
		Game::GfxImage* calmImage;
		Game::GfxImage* chargedImage;
	};

	struct GunDials
	{
		const Game::DObj* dobj;
		std::array<unsigned char, dialCount> bones;
		std::array<float, dialCount> degrees;
		std::vector<GlowMaterial> glows;
		std::vector<ChargeMaterial> charges;
		float heat;
		int time;
		int chargeStart;
		bool isCharging;
	};

	static GunDials gunDials;

	static Utils::Hook leftGunHook;
	static Utils::Hook controllersHook;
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

	static void ResumeGunEffects(const int hand)
	{
		const PausedEffects paused = std::exchange(pausedEffects[hand], {});

		if (paused.effects.empty() || paused.gun != gunModels[hand])
		{
			return;
		}

		// The new DObj has its first pose in the next frame.
		Scheduler::Once([paused, hand]
		{
			const Game::DObj* const dobj = Game::Com_GetClientDObj(rightHandDObjHandle + hand, 0);

			if (!dobj || paused.gun != gunModels[hand])
			{
				return;
			}

			auto& effects = gunEffects[hand];

			for (const auto& effect : paused.effects)
			{
				if (std::find(effects.begin(), effects.end(), effect) == effects.end())
				{
					Game::CG_PlayBoltedEffect(0, effect.fx, rightHandDObjHandle + hand, effect.tagName);
					effects.push_back(effect);
				}
			}
		}, Scheduler::Pipeline::CLIENT);
	}

	static float* FindMaterialConstant(const Game::Material* material, const unsigned int hash)
	{
		for (unsigned int i = 0; i < material->constantCount; ++i)
		{
			if (material->constantTable[i].nameHash == hash)
			{
				return material->constantTable[i].literal;
			}
		}

		return nullptr;
	}

	static Game::GfxImage** FindMaterialImage(const Game::Material* material, const unsigned int hash)
	{
		for (unsigned int i = 0; i < material->textureCount; ++i)
		{
			if (material->textureTable[i].nameHash == hash)
			{
				return &material->textureTable[i].u.image;
			}
		}

		return nullptr;
	}

	static void ShowCharge(const ChargeMaterial& material, const int level)
	{
		const bool isCharged = level > 0 && static_cast<float>(level) >= material.charged[3];

		std::copy_n(isCharged ? material.charged : material.calm.data(), material.calm.size(), material.glow);
		*material.image = isCharged ? material.chargedImage : material.calmImage;
	}

	// The next gun must not start with the glow the last one ended with, and the materials belong to
	// the fastfile: they go back to how they were loaded.
	static void ReleaseGunDials()
	{
		for (const auto& glow : gunDials.glows)
		{
			std::copy(glow.cold.begin(), glow.cold.end(), glow.glow);
		}

		for (const auto& material : gunDials.charges)
		{
			ShowCharge(material, 0);
		}

		gunDials = {};
	}

	static void FindGunDials(const Game::DObj* dobj, const Game::XModel* gun)
	{
		if (!dobj || !gun)
		{
			return;
		}

		gunDials.bones.fill(noBone);

		for (std::size_t i = 0; i < dialCount; ++i)
		{
			const unsigned int tagName = Game::SL_FindLowercaseString(dialTags[i]);

			if (!tagName || !Game::DObjGetBoneIndex(dobj, tagName, &gunDials.bones[i]))
			{
				gunDials.bones[i] = noBone;
			}
		}

		for (unsigned int i = 0; gun->materialHandles && i < gun->numsurfs; ++i)
		{
			const auto* const material = gun->materialHandles[i];
			float* const glow = material ? FindMaterialConstant(material, glowHash) : nullptr;
			const float* const hot = glow ? FindMaterialConstant(material, hotGlowHash) : nullptr;

			if (hot && std::ranges::none_of(gunDials.glows, [&](const GlowMaterial& known) { return known.glow == glow; }))
			{
				gunDials.glows.push_back({ glow, hot, { glow[0], glow[1], glow[2] } });
			}

			const float* const charged = glow ? FindMaterialConstant(material, chargedGlowHash) : nullptr;
			Game::GfxImage** const image = charged ? FindMaterialImage(material, glowMapHash) : nullptr;
			Game::GfxImage** const chargedImage = image ? FindMaterialImage(material, chargedGlowMapHash) : nullptr;

			if (chargedImage && std::ranges::none_of(gunDials.charges, [&](const ChargeMaterial& known) { return known.glow == glow; }))
			{
				gunDials.charges.push_back({ glow, charged, { glow[0], glow[1], glow[2] }, image, *image, *chargedImage });
			}
		}

		if (gunDials.bones[dialCount - 1] != noBone || !gunDials.glows.empty() || !gunDials.charges.empty())
		{
			gunDials.dobj = dobj;
		}
	}

	// The shots in the clip of the gun in the player's hands and how many fit in, false without a gun.
	static bool GetClip(const Game::playerState_s& ps, int& ammo, int& size)
	{
		const auto* const weapon = ps.weapCommon.weapon ? Game::BG_GetWeaponCompleteDef(ps.weapCommon.weapon) : nullptr;

		if (!weapon || !weapon->weapDef || weapon->iClipSize <= 0)
		{
			return false;
		}

		ammo = 0;
		size = weapon->iClipSize;

		for (const auto& clip : ps.weapCommon.ammoInClip)
		{
			if (clip.clipIndex == weapon->weapDef->iClipIndex)
			{
				ammo = std::clamp(clip.ammoCount[0], 0, 999);
				break;
			}
		}

		return true;
	}

	// The charge level counts like in the script of the staffs (zw\weapons\staffs::ChargeWatch): one
	// level at once and one more for each hold fire time, as long as the trigger is held.
	static void UpdateCharge(const Game::cg_s& cg, const int ammo)
	{
		if (gunDials.charges.empty())
		{
			return;
		}

		const int levelTime = ammo > 0 ? Weapon::GetChargeLevelTime(cg.predictedPlayerState) : 0;
		const bool isCharging = levelTime > 0 && Weapon::IsTriggerHeld();

		if (isCharging && (!gunDials.isCharging || cg.time < gunDials.chargeStart))
		{
			gunDials.chargeStart = cg.time;
		}

		gunDials.isCharging = isCharging;
		const int level = isCharging ? std::min(1 + (cg.time - gunDials.chargeStart) / levelTime, maxChargeLevel) : 0;

		for (const auto& material : gunDials.charges)
		{
			ShowCharge(material, level);
		}
	}

	static void UpdateGunDials(const Game::cg_s& cg)
	{
		const float seconds = static_cast<float>(cg.time - gunDials.time) / 1000.0f;
		int ammo = 0;
		int size = 1;

		if (cg.time == gunDials.time || !GetClip(cg.predictedPlayerState, ammo, size))
		{
			return;
		}

		// The first number of a gun is there at once.
		const bool isNew = !gunDials.time || seconds < 0.0f || seconds > 1.0f;
		gunDials.time = cg.time;

		for (std::size_t i = 0, power = 100; i < dialCount; ++i, power /= 10)
		{
			const float wanted = static_cast<float>(ammo / static_cast<int>(power) % 10) * 36.0f;
			// the short way, from 9 to 0 too
			const float way = std::remainder(wanted - gunDials.degrees[i], 360.0f);
			const float step = isNew ? 360.0f : dialDegreesPerSecond * seconds;
			gunDials.degrees[i] += std::clamp(way, -step, step);
		}

		UpdateCharge(cg, ammo);

		const float heat = 1.0f - std::clamp(static_cast<float>(ammo) / static_cast<float>(size), 0.0f, 1.0f);
		gunDials.heat += isNew ? heat - gunDials.heat : (heat - gunDials.heat) * std::min(seconds * 4.0f, 1.0f);

		for (const auto& glow : gunDials.glows)
		{
			for (std::size_t channel = 0; channel < glow.cold.size(); ++channel)
			{
				glow.glow[channel] = std::lerp(glow.cold[channel], glow.hot[channel], gunDials.heat);
			}
		}
	}

	// Runs while a skeleton is posed, once a frame for each of them.
	static void DoControllers_Stub(void* pose, const Game::DObj* dobj, int* partBits)
	{
		if (dobj == gunDials.dobj && dobj && dobj == Game::Com_GetClientDObj(rightHandDObjHandle, 0))
		{
			UpdateGunDials(*reinterpret_cast<const Game::cg_s*>(Utils::Hook::Rebase(cgArray)));

			const float offset[3] = {};

			for (std::size_t i = 0; i < dialCount; ++i)
			{
				if (gunDials.bones[i] != noBone)
				{
					const float angles[3] = { -gunDials.degrees[i], 0.0f, 0.0f };
					reinterpret_cast<void(*)(const Game::DObj*, int*, unsigned int, const float*, const float*)>(Utils::Hook::Rebase(DObjSetControlTagAngles))(dobj, partBits, gunDials.bones[i], offset, angles);
				}
			}
		}

		reinterpret_cast<void(*)(void*, const Game::DObj*, int*)>(Utils::Hook::Rebase(CG_DoControllers))(pose, dobj, partBits);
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

			if (Weapon::IsMeleeWeaponShown() && !gunEffects[hand].empty())
			{
				pausedEffects[hand] = { gunModels[hand], gunEffects[hand] };
			}

			gunEffects[hand].clear();
			gunModels[hand] = partCount > 1 ? parts[1].model : nullptr;

			if (!Weapon::IsMeleeWeaponShown())
			{
				ResumeGunEffects(hand);
			}

			if (hand == 0)
			{
				ReleaseGunDials();
			}
		}

		// The first part is the hands, the second one the gun.
		if (handle == leftHandDObjHandle && partCount > 1 && parts[1].model)
		{
			parts[1].model = FindLeftHandAsset(Game::ASSET_TYPE_XMODEL, parts[1].model, parts[1].model->name);
		}

		void* const dobj = reinterpret_cast<void*(*)(ViewmodelPart*, unsigned short, void*, int, int)>(Utils::Hook::Rebase(Com_ClientDObjCreate))(parts, partCount, tree, handle, localClientNum);

		if (handle == rightHandDObjHandle && partCount > 1)
		{
			FindGunDials(static_cast<const Game::DObj*>(dobj), parts[1].model);
		}

		return dobj;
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

		if (!Utils::Hook::BranchesTo(CG_DObjCalcPose_DoControllersCall, CG_DoControllers, HOOK_CALL)
			|| !controllersHook.Initialize(CG_DObjCalcPose_DoControllersCall, reinterpret_cast<void*>(DoControllers_Stub), HOOK_CALL)->Install()->IsInstalled())
		{
			Logger::Error("viewmodel: could not hook the controllers, the number on a gun stands still\n");
		}
		else
		{
			controllersHook.Quick();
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
		GunEffect effect = { fx, 0xFE, tagName };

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

			pausedEffects = {};
			gunModels = {};

			// the materials may be gone with their fastfile
			gunDials = {};
		});
	}
}
