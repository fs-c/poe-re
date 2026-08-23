#pragma once

#include <cstdint>
#include <string_view>

// PathOfExileSteam.exe — Ghidra image base 0x140000000.
// Runtime VA = module_base + RVA.

namespace poe::off {

inline constexpr std::uint64_t kGhidraImageBase = 0x140000000ull;

// g_ComponentTypeNames — UTF-16 name pointer table, index 0 = L"Cart"
inline constexpr std::uint64_t kComponentTypeNamesRva = 0x2FDADE0ull;

// FindComponentTypeInMap keys are the addresses of these literals, not the text.
inline constexpr std::uint64_t kLifeTypeNameRva = 0x35A4D0Cull;   // "Life"
inline constexpr std::uint64_t kPlayerTypeNameRva = 0x301BC18ull; // "Player"

// ConstructLifeComponent (0x141E65780)
inline constexpr std::uint64_t kLifeVtableRva = 0x35A45F8ull;
inline constexpr std::uint64_t kLifePoolVtableRva = 0x35A33B8ull;
inline constexpr std::uint64_t kManaPoolVtableRva = 0x35A31C8ull;
inline constexpr std::uint64_t kEsPoolVtableRva = 0x35A3950ull;
inline constexpr std::string_view kLifeCtorAob =
    "C7 81 58 01 00 00 00 00 00 00 48 8D 05 ?? ?? ?? ?? 48 89 01 48 8D 05 ?? ?? ?? ?? 48 89 41 18";

// GameObjectHandle: ResolveGameObject(handle+8) → *(*(handle+8)+0x28)
inline constexpr std::uint32_t kHandleObjectRef = 0x08;
inline constexpr std::uint32_t kHandleComponentSlots = 0x10;
inline constexpr std::uint32_t kObjectRefGameObject = 0x28;

// GameObject+0x28: FNV/golden-ratio map, key = type-name literal pointer
inline constexpr std::uint32_t kGameObjectComponentMap = 0x28;
inline constexpr std::uint32_t kComponentMapKey = 0x00;
inline constexpr std::uint32_t kComponentMapSlot = 0x08;
inline constexpr std::uint32_t kComponentMapEntrySize = 0x10;

// Life — three embedded VitalPools
inline constexpr std::uint32_t kLifeOwnerHandle = 0x08;
inline constexpr std::uint32_t kLifeReservationSource = 0x160;
inline constexpr std::uint32_t kLifeStatSource = 0x168;
inline constexpr std::uint32_t kLifePoolLife = 0x178;
inline constexpr std::uint32_t kLifePoolMana = 0x1C8;
inline constexpr std::uint32_t kLifePoolEs = 0x210;

inline constexpr std::uint32_t kPoolVtable = 0x00;
inline constexpr std::uint32_t kPoolOwnerLife = 0x08;
inline constexpr std::uint32_t kPoolDisplayedAddend = 0x10;
inline constexpr std::uint32_t kPoolDisplayedScale = 0x14;
inline constexpr std::uint32_t kPoolMax = 0x2C;
inline constexpr std::uint32_t kPoolCurrent = 0x30;

inline constexpr std::uint32_t kLifeScanBytes = 0x280;

// Player component
inline constexpr std::uint32_t kPlayerHandle = 0x08;
inline constexpr std::uint32_t kPlayerName = 0x168;
inline constexpr std::uint32_t kPlayerNameSize = 0x178;
inline constexpr std::uint32_t kPlayerNameCap = 0x180;

// States::InGameState — ConstructInGameState 0x140DACC00
inline constexpr std::uint64_t kInGameStateVtableRva = 0x31EF4B0ull;
inline constexpr std::uint64_t kInGameStateAllocSize = 0x10A0ull;
inline constexpr std::uint32_t kInGameStateAllocSizeField = 0x08;
inline constexpr std::uint32_t kInGameStateSession = 0x2C8; // ClientInstanceSession*

// ClientInstanceSession_GetLocalPlayer (0x1400F3450): return *(this + 0xC810)
inline constexpr std::uint32_t kSessionLocalPlayer = 0xC810;

// Inventories component
inline constexpr std::uint32_t kInventoriesSlotBegin = 0xC8;
inline constexpr std::uint32_t kInventoriesSlotEnd = 0xD0;
inline constexpr std::uint32_t kInventorySlotStride = 0x88;
inline constexpr std::uint32_t kInventorySlotType = 0x00;
inline constexpr std::uint32_t kInventorySlotPayload = 0x08;

} // namespace poe::off
