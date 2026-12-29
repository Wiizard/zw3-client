#pragma once

#include <cstdint>
#include <vector>

#include "EffectSurfaces.hpp"

namespace Components::Remix
{
	struct FixtureSpot
	{
		float position[3];
		float normal[3];
	};

	struct WorldStats
	{
		bool isHookInstalled = false;
		unsigned vertexCount = 0;
		unsigned indexCount = 0;
		unsigned lastViewSurfaces = 0;
		unsigned long long builds = 0;
		unsigned long long fixedFunctionLists = 0;
		unsigned long long passedThroughLists = 0;
		unsigned long long skyLists = 0;
		bool isBrushModelHookInstalled = false;
		unsigned long long brushModelLists = 0;
		unsigned long long blendLayerLists = 0;
		bool isStaticModelHookInstalled = false;
		unsigned long long staticModelLists = 0;
		unsigned staticModelSurfaces = 0;
		bool isEntityModelHookInstalled = false;
		unsigned long long entityModelLists = 0;
		bool isSkinnedModelHookInstalled = false;
		unsigned long long skinnedModelLists = 0;
		unsigned long long cachedSkinnedSurfaces = 0;
		unsigned long long scrollingLists = 0;
		unsigned camoTextures = 0;
		unsigned long long cutoutDecalLists = 0;
		unsigned long long dynamicLightLists = 0;
		unsigned materialBatches = 0;
		unsigned long long batchDraws = 0;
		unsigned long long chunksDrawn = 0;
		unsigned long long chunksBeyondDrawDistance = 0;
		unsigned long long shaderTintLists = 0;
		unsigned staticModelBatches = 0;
		unsigned bakedStaticModels = 0;
		unsigned long long staticBatchDraws = 0;
		bool isPropListFilterHooked = false;
		unsigned completedWorldBatches = 0;
		unsigned completedPropBatches = 0;
		unsigned completedBigProps = 0;
		unsigned layerTwins = 0;
		unsigned keptBakedProps = 0;
		unsigned hiddenBakedProps = 0;
	};

	bool InstallWorldHooks();

	void BeginSceneView(IDirect3DDevice9* device);

	void DrawCulledBatches(IDirect3DDevice9* device);

	void RerollAlienColours();

	std::vector<FixtureSpot> CollectFixtureSpots();

	unsigned GetSurfaceSpotsVersion();

	IDirect3DTexture9* GetMaterialColorMap(std::uintptr_t material);

	void EndSceneView();

	void ReleaseWorldBuffers();

	void RequestSceneDump();

	void RecordModelSubmission(const void* object, const void* pose, unsigned int entity, unsigned int flags);

	void WriteModelRenderHistory();

	void WriteMapMaterialReport();

	IDirect3DTexture9* TryGetIgnoredColorMapTwin(IDirect3DDevice9* device, std::uintptr_t material);

	IDirect3DTexture9* TryGetParticleColorMapTwin(IDirect3DDevice9* device, std::uintptr_t material);

	IDirect3DTexture9* TryGetNonParticleColorMapTwin(IDirect3DDevice9* device, std::uintptr_t material);

	ScriptEffectKind GetScriptEffectSurfaceKind(const void* indices);

	void RecordDumpEffect(IDirect3DDevice9* device, std::uintptr_t material, const char* action);

	void SetPlayerBodyShadow(bool isEnabled);

	bool IsPlayerBodyShadow();

	WorldStats GetWorldStats();

	// Draw distance in game units (0 = the whole map). Big world and prop batches are split into 4096 unit chunks
	// that are left out past it, and the engine's r_zfar is set to it so entities, effects and big props stop there.
	void SetDrawDistance(float distance);

	// How far around the player the map's models the engine left out stay part of the traced scene. 0 keeps them all.
	void SetPropReach(float distance);
}
