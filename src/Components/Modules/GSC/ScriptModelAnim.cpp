#include "STDInclude.hpp"

#include "ScriptModelAnim.hpp"
#include "Script.hpp"
#include "../ConfigStrings.hpp"
#include "../Logger.hpp"

namespace Components::GSC
{
	// Server: the stock method stores the anim's configstring slot and its start
	// time in the entity state; the server itself never animates script models.
	constexpr std::uintptr_t ScrCmd_ScriptModelPlayAnim = 0x140183EC0;
	constexpr std::uintptr_t level_time = 0x1418673E8;

	constexpr std::ptrdiff_t entityStateType = 0x4;
	constexpr std::ptrdiff_t scriptMoverAnimIndex = 0x5C;
	constexpr std::ptrdiff_t scriptMoverAnimTime = 0x60;
	constexpr int typeScriptMover = 6;

	// Client: CG_ScriptMoverUpdateAnim(localClientNum, cent, obj) runs every
	// frame for each drawn script model and owns its anim tree.
	constexpr std::uintptr_t CG_ScriptMoverUpdateAnim = 0x1400CB980;
	constexpr std::uintptr_t CG_ScriptMoverUpdateAnimCall = 0x1400D58AF;
	constexpr std::uintptr_t CL_GetConfigString = 0x1400F47C0;
	constexpr std::uintptr_t cl_snapshotOwner = 0x140479D38;
	constexpr std::ptrdiff_t snapshotServerTime = 0x3124;
	constexpr std::ptrdiff_t centAnimIndex = 0x144;
	constexpr std::ptrdiff_t centAnimTime = 0x148;
	// ConfigStrings moves the anim names past the stock 0xFCA and patches the
	// stock function's "add ecx, first"; read the first index from there.
	constexpr std::uintptr_t CG_ScriptMoverUpdateAnim_ConfigStringAdd = 0x1400CB9F4;

	// A script model's tree is a 0x38 byte memory-tree block: XAnimTree_s
	// (anims, children) and an inline two-entry XAnim_s. Every path that drops
	// a script model's tree frees it with that size, so the blend keeps the
	// block and only points its anims at a shared table; the unused inline
	// table holds the blend's own bookkeeping.
	constexpr std::uintptr_t XAnimCreateScriptMoverTree = 0x1402B18D0;
	constexpr std::uintptr_t XAnimFreeScriptMoverTree = 0x1402B2060;
	constexpr std::uintptr_t DObjSetTree = 0x1402ACB60;
	constexpr std::uintptr_t DB_FindXAssetHeaderRaw = 0x14012D6D0;
	constexpr std::uintptr_t XAnimCreateAnims = 0x1402B18B0;
	constexpr std::uintptr_t XAnimBlend = 0x1402B0460;
	constexpr std::uintptr_t XAnimClearTreeGoalWeights = 0x1402B1350;
	constexpr std::uintptr_t XAnimSetCompleteGoalWeight = 0x1402B3860;
	constexpr std::uintptr_t XAnimSetTime = 0x1402B43B0;

	// Stock MP getAnimLength(%anim), for anims of a #using_animtree tree.
	constexpr std::uintptr_t GScr_GetAnimLength = 0x140178720;

	// The start time carries the blend: its low six bits are the blend time in
	// 50 ms steps. The start moves back by at most 63 ms for that, which only
	// shifts where a non-looping anim joins for a client that sees it late.
	constexpr int blendCodeMask = 63;
	constexpr float blendStep = 0.05f;
	constexpr float defaultBlendTime = 0.2f;

	// Two tree slots per anim configstring, so an anim can blend into a
	// restart of itself.
	constexpr unsigned int animSlots = ConfigStrings::SCRIPT_MODEL_ANIM_LIMIT;
	constexpr unsigned int treeEntries = 1 + animSlots * 2;
	constexpr unsigned int treeBlockSize = 0x38;
	constexpr std::uint32_t treeMagic = 0x5A57424C; // "ZWBL"

	struct XAnimTreeHead
	{
		void* anims;
		std::uint16_t children;
	};

	struct BlendState
	{
		std::uint32_t magic;
		int animIndex;
		int animTime;
		std::uint16_t lastSlot;
		std::uint16_t previousSlot;
	};

	static_assert(sizeof(XAnimTreeHead) <= 0x10);
	static_assert(0x10 + sizeof(BlendState) <= treeBlockSize);

	// XAnimCalc (0x1402B8B10) has every leaf anim add weight * quat into the
	// bone matrices; the children of a blend node all add into the same ones.
	// The add never matches the quat's sign to what is there already, so two
	// anims whose quats for a bone sit in opposite hemispheres (converted
	// anims often do) turn that bone the long way round while they blend:
	// limbs and the body swing through poses neither anim has. The leaves are
	// called through three sites; each runs into cleared matrices here and is
	// then added with its sign matched, as a quat blend should be.
	constexpr std::uintptr_t XAnimCalcLeafCall = 0x1402B8C21;
	constexpr std::uintptr_t XAnimCalcLeaf = 0x1402B4D30;
	constexpr std::uintptr_t XAnimCalcLeafLongCall = 0x1402B8C2B;
	constexpr std::uintptr_t XAnimCalcLeafLong = 0x1402B5F30;
	constexpr std::uintptr_t XAnimCalcLeafStaticCall = 0x1402B8C48;
	constexpr std::uintptr_t XAnimCalcLeafStatic = 0x1402B9360;
	// XAnimParts::boneCount: the five rotation kinds cover every bone once.
	constexpr std::ptrdiff_t partsRotBoneCounts = 0x15;
	constexpr int rotBoneKinds = 5;

	struct DObjAnimMat
	{
		float quat[4];
		float trans[3];
		float transWeight;
	};

	static_assert(sizeof(DObjAnimMat) == 0x20);

	using XAnimCalcLeaf_t = void(const std::uint8_t* parts, const std::uint8_t* boneMap, float time, float weight, DObjAnimMat* mats, const std::uint32_t* ignoreBits);
	using XAnimCalcLeafStatic_t = void(const std::uint8_t* parts, const std::uint8_t* boneMap, float weight, DObjAnimMat* mats, const std::uint32_t* ignoreBits);

	static Utils::Hook updateAnimHook;
	static Utils::Hook calcLeafHook;
	static Utils::Hook calcLeafLongHook;
	static Utils::Hook calcLeafStaticHook;
	static std::uint8_t* sharedAnims;

	static int EncodeBlend(const int levelTime, const float blendTime)
	{
		const int code = std::clamp(static_cast<int>(std::lround(blendTime / blendStep)), 0, blendCodeMask);
		return levelTime - ((levelTime - code) & blendCodeMask);
	}

	static float DecodeBlend(const int animTime)
	{
		return static_cast<float>(animTime & blendCodeMask) * blendStep;
	}

	static void Scr_ScriptModelPlayAnim(const Game::scr_entref_t entref)
	{
		const unsigned int numParam = Game::Scr_GetNumParam();
		float blendTime = defaultBlendTime;

		if (numParam > 1)
		{
			// scriptModelPlayAnim(anim, blendTime) or, in the IW5 order,
			// scriptModelPlayAnim(anim, notify, blendTime); the notify is unused.
			unsigned int blendParam = 1;
			const int type = Game::Scr_GetType(1);

			if (type == Game::VAR_STRING || type == Game::VAR_ISTRING)
			{
				blendParam = numParam > 2 ? 2 : 0;
			}

			if (blendParam)
			{
				blendTime = Game::Scr_GetFloat(blendParam);

				if (blendTime < 0.0f)
				{
					Script::Scr_ParamError(blendParam, "scriptModelPlayAnim: blend time must not be negative");
					return;
				}
			}
		}

		Utils::Hook::Call<void(Game::scr_entref_t)>(ScrCmd_ScriptModelPlayAnim)(entref);

		if (entref.classnum != 0)
		{
			return;
		}

		auto* const ent = reinterpret_cast<std::uint8_t*>(Game::GetEntity(entref));
		const int levelTime = *reinterpret_cast<const int*>(Utils::Hook::Rebase(level_time));
		auto& animTime = *reinterpret_cast<int*>(ent + scriptMoverAnimTime);

		if (*reinterpret_cast<const int*>(ent + entityStateType) == typeScriptMover
			&& *reinterpret_cast<const int*>(ent + scriptMoverAnimIndex) != 0
			&& animTime == levelTime)
		{
			animTime = EncodeBlend(levelTime, blendTime);
		}
	}

	static void* AllocateSharedAnims(const int size)
	{
		return std::calloc(1, static_cast<std::size_t>(size));
	}

	static std::uint8_t* SharedAnims()
	{
		if (!sharedAnims)
		{
			sharedAnims = static_cast<std::uint8_t*>(Utils::Hook::Call<void*(const char*, unsigned int, void*(*)(int))>(XAnimCreateAnims)("scriptmodel blend", treeEntries, AllocateSharedAnims));

			if (sharedAnims)
			{
				Utils::Hook::Call<void(void*, unsigned int, const char*, unsigned short, unsigned int, unsigned short)>(XAnimBlend)(sharedAnims, 0, "root", 1, treeEntries - 1, 0);
			}
		}

		return sharedAnims;
	}

	static Game::XAnimParts*& EntryParts(const unsigned int slot)
	{
		// XAnim_s: unsigned int size, then 16 byte entries (numAnims, parent, parts).
		return *reinterpret_cast<Game::XAnimParts**>(sharedAnims + 8 + slot * 16 + 8);
	}

	static BlendState* StateOf(void* tree)
	{
		return reinterpret_cast<BlendState*>(static_cast<std::uint8_t*>(tree) + 0x10);
	}

	static void FreeTree(Game::DObj* obj, void* tree)
	{
		Utils::Hook::Call<void(Game::DObj*, void*)>(DObjSetTree)(obj, nullptr);
		Utils::Hook::Call<void(void*)>(XAnimFreeScriptMoverTree)(tree);
	}

	static void CG_ScriptMoverUpdateAnim_Hk(const int localClientNum, std::uint8_t* cent, Game::DObj* obj)
	{
		void* tree = obj->tree;
		const int animIndex = *reinterpret_cast<const int*>(cent + centAnimIndex);
		const int animTime = *reinterpret_cast<const int*>(cent + centAnimTime);

		if (animIndex <= 0 || animIndex >= static_cast<int>(animSlots) || !SharedAnims())
		{
			Utils::Hook::Call<void(int, std::uint8_t*, Game::DObj*)>(CG_ScriptMoverUpdateAnim)(localClientNum, cent, obj);
			return;
		}

		const bool isBlendTree = tree && static_cast<XAnimTreeHead*>(tree)->anims == sharedAnims && StateOf(tree)->magic == treeMagic;

		if (isBlendTree && StateOf(tree)->animIndex == animIndex && StateOf(tree)->animTime == animTime)
		{
			return;
		}

		const int firstAnimConfigString = Utils::Hook::Get<std::int32_t>(CG_ScriptMoverUpdateAnim_ConfigStringAdd + 2);
		const char* name = Utils::Hook::Call<const char*(int)>(CL_GetConfigString)(firstAnimConfigString + animIndex);
		auto* const parts = static_cast<Game::XAnimParts*>(Utils::Hook::Call<void*(int, const char*)>(DB_FindXAssetHeaderRaw)(Game::ASSET_TYPE_XANIMPARTS, name));

		if (!parts)
		{
			return;
		}

		const unsigned int slotA = 1 + static_cast<unsigned int>(animIndex) * 2;
		const unsigned int slotB = slotA + 1;
		const auto setGoal = Utils::Hook::Call<void(Game::DObj*, unsigned int, float, float, float, unsigned int, unsigned int, unsigned int)>(XAnimSetCompleteGoalWeight);

		if (!isBlendTree)
		{
			// First anim on this model: no pose to blend from. Join a
			// non-looping anim where the server is, like the stock client.
			if (tree)
			{
				FreeTree(obj, tree);
			}

			tree = Utils::Hook::Call<void*(const char*)>(XAnimCreateScriptMoverTree)(name);
			static_cast<XAnimTreeHead*>(tree)->anims = sharedAnims;
			*StateOf(tree) = {treeMagic, animIndex, animTime, static_cast<std::uint16_t>(slotA), 0};
			EntryParts(slotA) = parts;
			Utils::Hook::Call<void(Game::DObj*, void*)>(DObjSetTree)(obj, tree);
			setGoal(obj, slotA, 1.0f, 0.0f, 1.0f, 0, 0, 1);

			const bool isLooping = (parts->flags & 1) != 0;
			const float length = parts->framerate > 0.0f ? static_cast<float>(parts->numframes) / parts->framerate : 0.0f;

			if (!isLooping && length > 0.0f)
			{
				const int serverTime = *reinterpret_cast<const int*>(*reinterpret_cast<const std::uintptr_t*>(Utils::Hook::Rebase(cl_snapshotOwner)) + snapshotServerTime);
				const float elapsed = static_cast<float>(serverTime - animTime) * 0.001f;
				const float time = elapsed >= length ? 1.0f : std::max(elapsed, 0.0f) / length;
				Utils::Hook::Call<void(void*, unsigned int, float)>(XAnimSetTime)(tree, slotA, time);
			}

			return;
		}

		// Blend: fade everything out and the new anim in, from its start. An
		// anim slot that is still fading out (restart, or a quick A-B-A) is
		// left alone and its twin takes the new start.
		auto* const state = StateOf(tree);
		unsigned int slot = slotA;

		if (slot == state->lastSlot || slot == state->previousSlot)
		{
			slot = slotB;

			if (slot == state->lastSlot)
			{
				slot = slotA;
			}
		}

		EntryParts(slot) = parts;

		const float blendTime = DecodeBlend(animTime);
		Utils::Hook::Call<void(void*, unsigned int, float)>(XAnimClearTreeGoalWeights)(tree, 0, blendTime);
		setGoal(obj, slot, 1.0f, blendTime, 1.0f, 0, 0, 1);

		state->previousSlot = state->lastSlot;
		state->lastSlot = static_cast<std::uint16_t>(slot);
		state->animIndex = animIndex;
		state->animTime = animTime;
	}

	static void GScr_GetAnimTime()
	{
		if (Game::Scr_GetNumParam() != 1)
		{
			Script::Scr_Error("usage: GetAnimTime( <anim name or %anim> )\n");
			return;
		}

		const int type = Game::Scr_GetType(0);

		if (type == Game::VAR_ANIMATION)
		{
			// %anim from a #using_animtree tree: the stock getAnimLength.
			Utils::Hook::Call<void()>(GScr_GetAnimLength)();
			return;
		}

		if (type != Game::VAR_STRING && type != Game::VAR_ISTRING)
		{
			Script::Scr_ParamError(0, "GetAnimTime: expects the xanim's name as a string, or a %anim");
			return;
		}

		const char* name = Game::Scr_GetString(0);
		auto* const entry = Game::DB_FindXAssetEntry(Game::ASSET_TYPE_XANIMPARTS, name);

		if (!entry || Game::DB_IsXAssetDefault(Game::ASSET_TYPE_XANIMPARTS, name))
		{
			Logger::Print("GetAnimTime: xanim '{}' is not loaded, returning 0\n", name);
			Game::Scr_AddFloat(0.0f);
			return;
		}

		const auto* const parts = entry->asset.header.parts;
		const float length = parts && parts->framerate > 0.0f ? static_cast<float>(parts->numframes) / parts->framerate : 0.0f;
		Game::Scr_AddFloat(length);
	}

	template <typename Calc>
	static void CalcLeafSignMatched(const std::uint8_t* parts, const std::uint8_t* boneMap, DObjAnimMat* mats, const std::uint32_t* ignoreBits, Calc&& calc)
	{
		int boneCount = 0;
		for (int kind = 0; kind < rotBoneKinds; ++kind)
		{
			boneCount += parts[partsRotBoneCounts + kind];
		}

		// Only the bones the leaf writes: mapped and not ignored.
		std::array<DObjAnimMat, 256> before;
		std::array<std::uint8_t, 256> bones;
		std::array<std::uint32_t, 8> taken{};
		int count = 0;

		for (int i = 0; i < boneCount; ++i)
		{
			const std::uint8_t bone = boneMap[i];
			const std::uint32_t bit = 0x80000000u >> (bone & 31);

			if ((ignoreBits[bone >> 5] & bit) || (taken[bone >> 5] & bit))
			{
				continue;
			}

			taken[bone >> 5] |= bit;
			bones[count] = bone;
			before[count] = mats[bone];
			mats[bone] = {};
			++count;
		}

		calc();

		for (int k = 0; k < count; ++k)
		{
			DObjAnimMat& mat = mats[bones[k]];
			const DObjAnimMat& old = before[k];

			const float dot = old.quat[0] * mat.quat[0] + old.quat[1] * mat.quat[1] + old.quat[2] * mat.quat[2] + old.quat[3] * mat.quat[3];
			const float sign = dot < 0.0f ? -1.0f : 1.0f;

			for (int c = 0; c < 4; ++c)
			{
				mat.quat[c] = old.quat[c] + sign * mat.quat[c];
			}

			for (int c = 0; c < 3; ++c)
			{
				mat.trans[c] += old.trans[c];
			}

			mat.transWeight += old.transWeight;
		}
	}

	static void XAnimCalcLeaf_Hk(const std::uint8_t* parts, const std::uint8_t* boneMap, const float time, const float weight, DObjAnimMat* mats, const std::uint32_t* ignoreBits)
	{
		CalcLeafSignMatched(parts, boneMap, mats, ignoreBits, [&]
		{
			Utils::Hook::Call<XAnimCalcLeaf_t>(XAnimCalcLeaf)(parts, boneMap, time, weight, mats, ignoreBits);
		});
	}

	static void XAnimCalcLeafLong_Hk(const std::uint8_t* parts, const std::uint8_t* boneMap, const float time, const float weight, DObjAnimMat* mats, const std::uint32_t* ignoreBits)
	{
		CalcLeafSignMatched(parts, boneMap, mats, ignoreBits, [&]
		{
			Utils::Hook::Call<XAnimCalcLeaf_t>(XAnimCalcLeafLong)(parts, boneMap, time, weight, mats, ignoreBits);
		});
	}

	static void XAnimCalcLeafStatic_Hk(const std::uint8_t* parts, const std::uint8_t* boneMap, const float weight, DObjAnimMat* mats, const std::uint32_t* ignoreBits)
	{
		CalcLeafSignMatched(parts, boneMap, mats, ignoreBits, [&]
		{
			Utils::Hook::Call<XAnimCalcLeafStatic_t>(XAnimCalcLeafStatic)(parts, boneMap, weight, mats, ignoreBits);
		});
	}

	static void InstallQuatSignMatch()
	{
		const std::array<std::tuple<Utils::Hook*, std::uintptr_t, std::uintptr_t, void*>, 3> sites
		{{
			{ &calcLeafHook, XAnimCalcLeafCall, XAnimCalcLeaf, reinterpret_cast<void*>(XAnimCalcLeaf_Hk) },
			{ &calcLeafLongHook, XAnimCalcLeafLongCall, XAnimCalcLeafLong, reinterpret_cast<void*>(XAnimCalcLeafLong_Hk) },
			{ &calcLeafStaticHook, XAnimCalcLeafStaticCall, XAnimCalcLeafStatic, reinterpret_cast<void*>(XAnimCalcLeafStatic_Hk) },
		}};

		// All three or none, so every leaf of a blend adds the same way.
		for (const auto& [hook, site, target, detour] : sites)
		{
			if (!Utils::Hook::BranchesTo(site, target, HOOK_CALL))
			{
				Logger::Error("scriptmodelanim: the anim leaf calls do not read as expected, blends keep the engine's unmatched quat signs\n");
				return;
			}
		}

		for (const auto& [hook, site, target, detour] : sites)
		{
			hook->Initialize(site, detour, HOOK_CALL)->Install();
		}
	}

	ScriptModelAnim::ScriptModelAnim()
	{
		Script::AddMethod("scriptModelPlayAnim", Scr_ScriptModelPlayAnim, false, true);
		Script::AddFunction("GetAnimTime", GScr_GetAnimTime);

		InstallQuatSignMatch();

		if (!Utils::Hook::BranchesTo(CG_ScriptMoverUpdateAnimCall, CG_ScriptMoverUpdateAnim, HOOK_CALL))
		{
			Logger::Error("scriptmodelanim: the script model anim call does not read as expected, anims keep switching without a blend\n");
			return;
		}

		if (!updateAnimHook.Initialize(CG_ScriptMoverUpdateAnimCall, reinterpret_cast<void*>(CG_ScriptMoverUpdateAnim_Hk), HOOK_CALL)->Install()->IsInstalled())
		{
			Logger::Error("scriptmodelanim: could not seat the script model anim hook, anims keep switching without a blend\n");
		}
	}
}
