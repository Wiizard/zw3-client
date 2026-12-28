#pragma once

#include "Types.hpp"



namespace Components::Menu
{
  namespace BackdropData
  {
    // Whether there is room for a map in the front end.
    //
    // The engine never has a map and the menus loaded together on its own:
    // a level load frees the menus' zones before it loads the map. The
    // backdrop does have both, so before it asks for a map it makes sure
    // the map fits, and it refuses rather than finding out the hard way.
    // The hard way is particularly hard here. Running out of zone memory is
    // not diagnosed by the engine at all (see zone/engine/zone-memory.hxx):
    // the zone lands in memory nobody validated and something unrelated
    // breaks later. Running out of asset entries is a fatal error. And
    // running the machine out of physical memory makes it page for as long
    // as the menus are up.
    //
    // A fast file says itself how much zone memory it takes, see
    // FastFiles::ReadZoneMemory (). Of a signed one only the size on disk is
    // known, and it is compressed, so what it needs is an estimate: a
    // multiple of that size, on the safe side of what stock maps decompress
    // to. Both get a margin on top for what the load itself and the frames
    // after it allocate. The module logs what a load really took so either
    // can be checked against it.

    // What there is room for.
    //
    struct resources
    {
      uint64_t zone_free;     // Zone memory not yet allocated, in bytes.
      uint64_t physical_free; // Physical memory available, in bytes.
      uint32_t entries_free;  // Asset entries on the engine's free list.
    };

    // What a map needs.
    //
    struct requirement
    {
      uint64_t zone;
      uint64_t physical;
      uint32_t entries;
    };

    // Return an estimate of what a fast file of this size on disk takes once
    // loaded.
    //
    uint64_t
    estimate (uint64_t file_size) noexcept;

    // Return what a map that takes this much once loaded needs.
    //
    requirement
    require (uint64_t loaded) noexcept;

    // Return why there is no room for a requirement, as a diagnostic
    // fragment naming the first resource that is short and by how much, or
    // nullopt if there is room.
    //
    optional<string>
    shortfall (const resources&, const requirement&);
  }
}
