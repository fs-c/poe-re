#pragma once

#include <cstdint>
#include <string_view>

// PathOfExileSteam.exe — Ghidra image base 0x140000000.
// Runtime VA = module_base + RVA.

namespace poe::off {

inline constexpr std::uint64_t kGhidraImageBase = 0x140000000ull;

// g_ComponentTypeNames — UTF-16 name pointer table, index 0 = L"Cart"
inline constexpr std::uint64_t kComponentTypeNamesRva = 0x2FDADE0ull;

// FindComponentTypeInMap keys are the addresses of these literals, not the
// text.
inline constexpr std::uint64_t kLifeTypeNameRva = 0x35A4D0Cull;    // "Life"
inline constexpr std::uint64_t kPlayerTypeNameRva = 0x301BC18ull;  // "Player"
inline constexpr std::uint64_t kInventoriesTypeNameRva =
    0x359A618ull;  // "Inventories"
inline constexpr std::uint64_t kBuffsTypeNameRva =
    0x359A3E0ull;  // "Buffs" (GetBuffsComponent 0x1401EB240)
inline constexpr std::uint64_t kFlaskTypeNameRva = 0x3636EBCull;  // "Flask"
inline constexpr std::uint64_t kMonsterTypeNameRva =
    0x35A6668ull;  // "Monster" (GetMonsterComponent 0x14013D9C0)
inline constexpr std::uint64_t kRenderTypeNameRva =
    0x34664F8ull;  // "Render" (GetRenderComponent 0x14013FA60)
inline constexpr std::uint64_t kPetAiTypeNameRva =
    0x35A55C4ull;  // "PetAi" (GetPetAiComponent 0x14013DD00)
inline constexpr std::uint64_t kChargesTypeNameRva = 0x3637068ull;  // "Charges"
inline constexpr std::uint64_t kTinctureTypeNameRva =
    0x3636FA8ull;  // "Tincture"
inline constexpr std::uint64_t kModsTypeNameRva =
    0x35DCC84ull;  // "Mods" (GetModsComponent 0x14013F800)
inline constexpr std::uint64_t kBaseTypeNameRva =
    0x35DD380ull;  // "Base" (GetBaseComponent 0x140140C30)
inline constexpr std::uint64_t kActorTypeNameRva =
    0x35A754Cull;  // "Actor" (GetActorComponent 0x14013d890)

// ConstructLifeComponent (0x141E65780)
inline constexpr std::uint64_t kLifeVtableRva = 0x35A45F8ull;
inline constexpr std::uint64_t kLifePoolVtableRva = 0x35A33B8ull;
inline constexpr std::uint64_t kManaPoolVtableRva = 0x35A31C8ull;
inline constexpr std::uint64_t kEsPoolVtableRva = 0x35A3950ull;
inline constexpr std::string_view kLifeCtorAob =
    "C7 81 58 01 00 00 00 00 00 00 48 8D 05 ?? ?? ?? ?? 48 89 01 48 8D 05 ?? "
    "?? ?? ?? 48 89 41 18";

// GameObjectHandle: ResolveGameObject(handle+8) → *(*(handle+8)+0x28)
inline constexpr std::uint32_t kHandleObjectRef = 0x08;
inline constexpr std::uint32_t kHandleComponentSlots = 0x10;
inline constexpr std::uint32_t kObjectRefGameObject = 0x28;

// GameObject+0x28: FNV/golden-ratio map, key = type-name literal pointer
inline constexpr std::uint32_t kGameObjectComponentMap = 0x28;
// DumpBuff compares Buff+0x28 (kBuffSourceId) to this.
inline constexpr std::uint32_t kGameObjectId = 0x88;
// Entity ctor stores the Area* here; vfunc +0x188/+0x190 is GetEntityManager.
inline constexpr std::uint32_t kGameObjectArea = 0x78;
inline constexpr std::uint32_t kGameObjectFlags =
    0x8C;  // bit 0: position unset
inline constexpr std::uint32_t kGameObjectLocation = 0x98;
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
// GetVitalPoolDisplayedValue (0x1401F1590): reserved = flat + max * scale /
// 10000. Scale is int32 (not float); 50% reservation → 5000. HUD reserved
// overlay uses this.
inline constexpr std::uint32_t kPoolReservedFlat = 0x10;
inline constexpr std::uint32_t kPoolReservedScale = 0x14;
inline constexpr std::uint32_t kPoolDisplayedAddend = kPoolReservedFlat;
inline constexpr std::uint32_t kPoolDisplayedScale = kPoolReservedScale;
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
inline constexpr std::uint32_t kInGameStateSession =
    0x2C8;  // ClientInstanceSession*

// GetOrCreateSessionHolder (0x1400F35B0):
//   cmp qword ptr [rip+g_SessionHolder], rbp
//   jnz already
//   mov ecx, 0x360
// Unique in .text. RIP-rel at +3 of the first insn (len 7) → g_SessionHolder.
inline constexpr std::string_view kSessionHolderAob =
    "48 39 2D ?? ?? ?? ?? 0F 85 ?? ?? ?? ?? B9 60 03 00 00";
inline constexpr std::uint32_t kRipRelCmpDisp = 3;
inline constexpr std::uint32_t kRipRelCmpLen = 7;
inline constexpr std::uint32_t kSessionHolderSession =
    0x348;  // ClientInstanceSession*

// GetOrCreateTheGame (0x1400F2600): same cmp/jnz shape, alloc size 0x130.
// *g_TheGame + 0x48: 12 × {obj*, control*} (stride 0x10). Slot 4 is also
// kTheGameStateController (+0x88) → controller+0x978 → InGameState*.
inline constexpr std::string_view kTheGameAob =
    "48 39 2D ?? ?? ?? ?? 0F 85 ?? ?? ?? ?? B9 30 01 00 00";
inline constexpr std::uint32_t kGameStateSlotTable = 0x48;
inline constexpr std::uint32_t kGameStateSlotCount = 12;
inline constexpr std::uint32_t kGameStateSlotStride = 0x10;
inline constexpr std::uint32_t kTheGameStateController = 0x88;
inline constexpr std::uint32_t kGameStateControllerInGameState = 0x978;
// TheGame UI state stacks. Primary vector<shared_ptr> at +0x08/+0x10/+0x18
// (top = end-0x10). OnFrame ticks the copy at +0x20/+0x28/+0x30. +0x38 is
// OnFrame reentrancy; +0x40 dirty means resync tick-stack from primary.
// PushGameState *replaces* a non-empty top: vcall +0x50 (Close) then +0x48
// (Open). While in-game the top is GameStateController — its Close tears
// down InGameState. Pause must append EscapeMenuController then vcall Open,
// not call PushGameState.
inline constexpr std::uint32_t kTheGameStateStackBegin = 0x08;
inline constexpr std::uint32_t kTheGameStateStackEnd = 0x10;
inline constexpr std::uint32_t kTheGameStateStackCap = 0x18;
inline constexpr std::uint32_t kTheGameTickStackBegin = 0x20;
inline constexpr std::uint32_t kTheGameTickStackEnd = 0x28;
inline constexpr std::uint32_t kTheGameTickStackCap = 0x30;
inline constexpr std::uint32_t kTheGameStateReentrancy = 0x38;
inline constexpr std::uint32_t kTheGameStateDirty = 0x40;
inline constexpr std::uint32_t kGameStateVfuncOpen = 0x48;
inline constexpr std::uint32_t kEscapeMenuWidget = 0x7B0;
// ClientInstanceSession pause refcount. Open/Close inc/dec; 0→1 sends opcode
// 0x1d4.
inline constexpr std::uint32_t kSessionPauseCount = 0xCF24;

// ClientInstanceSession_GetLocalPlayer (0x1400F3450): return *(this + 0xC810)
inline constexpr std::uint32_t kSessionLocalPlayer = 0xC810;
// UseFlaskSlot loads this first (area/league object). Null or freed during
// instance swap: can-act vfunc +0x158 would AV. Vtable must be in the image
// before calling.
// Area_Tick (0x142181A00): void(Area* this, float dt). XMM1 = dt; paused
// zeros it. Called from DrainAreaTickQueue (0x141653900), a worker popping
// {area*, dt} — not the UI thread. Do not mutate TheGame's state stack
// from this hook.
// EntityManager is embedded at Area+0xA18. Awake std::map at manager+0x10
// (Area+0xA28). Unique via MOVSS [RSP+10],XMM1 + 0x98 frame.
inline constexpr std::uint64_t kAreaTickRva = 0x2181A00ull;
inline constexpr std::string_view kAreaTickAob =
    "F3 0F 11 4C 24 10 55 53 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 E1 48 "
    "81 "
    "EC 98 00 00 00";
inline constexpr std::uint32_t kSessionArea = 0xC278;
inline constexpr std::uint32_t kAreaEntityManager = 0xA18;
inline constexpr std::uint32_t kEntityMgrAwakeMap = 0x10;
inline constexpr std::uint32_t kEntityMgrAwakeSize = 0x18;

// Location (GameObjectHandle+0x98). Grid used by Area_Tick / HUD.
// Alliance: (loc+0x1E0) ushort; hostile if (a ^ b) & 0x7FFF != 0.
// Unset grid x/y is INT_MIN (0x80000000).
inline constexpr std::uint32_t kLocationAlliance = 0x1E0;
inline constexpr std::uint32_t kLocationGridX = 0x294;
inline constexpr std::uint32_t kLocationGridY = 0x298;

// Render (GetRenderComponent). Health-bar HUD reads packed xy then z.
inline constexpr std::uint32_t kRenderWorldXY = 0x120;
inline constexpr std::uint32_t kRenderWorldZ = 0x128;

// FlaskBar (BindFlaskBarToSession 0x14029D610): session-side inventory cache.
// Container at +0xC890, sorted (key, shared_ptr) entries at +0x168/+0x170,
// stride 0x18.
inline constexpr std::uint32_t kSessionInventoryCache = 0xC890;
inline constexpr std::uint32_t kSessionInvMapBegin = 0x168;
inline constexpr std::uint32_t kSessionInvMapEnd = 0x170;
inline constexpr std::uint32_t kSessionInvMapStride = 0x18;
inline constexpr std::uint32_t kSessionInvMapKey = 0x00;
inline constexpr std::uint32_t kSessionInvMapPtr = 0x08;

// Inventories component
inline constexpr std::uint32_t kInventoriesSlotBegin = 0xC8;
inline constexpr std::uint32_t kInventoriesSlotEnd = 0xD0;
inline constexpr std::uint32_t kInventorySlotStride = 0x88;
inline constexpr std::uint32_t kInventorySlotType = 0x00;
inline constexpr std::uint32_t kInventorySlotPayload = 0x08;
inline constexpr std::uint32_t kInventoryInner =
    0x18;  // pointer to grid/item container

// FlaskBar inventory: Inventories.dat Flask / Flask1, type 0x0B. Five slots.
inline constexpr std::uint8_t kInventoryTypeFlask = 0x0B;
inline constexpr std::uint32_t kFlaskBarSlots = 5;

// Session/inner inventory object used by FlaskBar
inline constexpr std::uint32_t kInventoryTypeId = 0x144;
inline constexpr std::uint32_t kInventoryItemTree = 0x188;
inline constexpr std::uint32_t kInventoryItemCount = 0x190;

// MSVC std::map node (item tree at +0x188).
// pair<GridPos, Holder*>: key.x/y at +0x20/+0x24, holder* at +0x28.
// FlaskBar_UpdateSlotFromItem reads slot from holder+8, not from the node.
inline constexpr std::uint32_t kTreeLeft = 0x00;
inline constexpr std::uint32_t kTreeParent = 0x08;
inline constexpr std::uint32_t kTreeRight = 0x10;
inline constexpr std::uint32_t kTreeIsNil = 0x19;
inline constexpr std::uint32_t kTreeKeyX = 0x20;
inline constexpr std::uint32_t kTreeKeyY = 0x24;
inline constexpr std::uint32_t kTreeHolderPtr = 0x28;
inline constexpr std::uint32_t kInvHolderItem = 0x00;
inline constexpr std::uint32_t kInvHolderSlot = 0x08;

// Inner grid: std::vector of slot entries (scanned; 5 flasks).
inline constexpr std::uint32_t kInventoryGridVecBegin = 0x30;
inline constexpr std::uint32_t kInventoryGridVecEnd = 0x38;

// Charges component (GetChargesComponent 0x1402BA7B0)
inline constexpr std::uint32_t kChargesStats = 0x10;
inline constexpr std::uint32_t kChargesCurrent = 0x18;
inline constexpr std::uint32_t kChargesStatsMax = 0x10;
inline constexpr std::uint32_t kChargesStatsPerUse = 0x18;

// Flask component (GetFlaskComponent 0x1402BA740)
inline constexpr std::uint32_t kFlaskTypePtr = 0x28;
inline constexpr std::uint32_t kFlaskTypeKind = 0x10;
// Flasks.dat row: FlaskBar requires this non-null. Same pointer as
// Buff.pDefinition for the flask's own effect when that buff is on the player.
inline constexpr std::uint32_t kFlaskTypeBuffDef = 0x18;

// Base component (GetBaseComponent 0x140140C30)
// +0x10 → BaseInfo. Display name is BaseInfo+0x48 (wchar_t*).
// inner+0x68 → packed BaseItemTypes row; row+0x20 is the same name; row+0xA0 is
// often empty.
inline constexpr std::uint32_t kBaseInner = 0x10;
inline constexpr std::uint32_t kBaseInfoNamePtr = 0x48;
inline constexpr std::uint32_t kBaseInnerRow = 0x68;
inline constexpr std::uint32_t kBaseInfoMetadataPtr = 0x80;
inline constexpr std::uint32_t kBaseItemTypeNamePtr = 0x20;

// Mods component: after FlaskBar runs, +0x2E2 means display wstring at +0x38 is
// filled
inline constexpr std::uint32_t kModsNameReady = 0x2E2;
inline constexpr std::uint32_t kModsDisplayName = 0x38;
inline constexpr std::uint32_t kModsDisplayNameSize = 0x50;
inline constexpr std::uint32_t kModsDisplayNameCap = 0x58;

// Buffs component (GetBuffsComponent 0x1401EB240, DumpBuffsComponent
// 0x141E10120). std::vector<Buff*> of active status effects.
inline constexpr std::uint32_t kBuffsListBegin = 0x160;
inline constexpr std::uint32_t kBuffsListEnd = 0x168;
inline constexpr std::uint32_t kBuffsListCap = 0x170;
inline constexpr std::uint32_t kBuffsScanBytes = 0x180;

// Buff instance (DumpBuff 0x141E10220). Definition handle is {row*, loader*} at
// +0x08.
inline constexpr std::uint32_t kBuffDefinition = 0x08;
inline constexpr std::uint32_t kBuffLoader = 0x10;
inline constexpr std::uint32_t kBuffMaxTime =
    0x18;  // float seconds (after 16-byte definition handle)
inline constexpr std::uint32_t kBuffTimer = 0x1C;  // float seconds remaining
inline constexpr std::uint32_t kBuffSourceId =
    0x28;  // int32, compared to entity+0x88
// DumpBuff uint16. Warcry remaining exerted attacks live here when the
// matching buff is the warcry's own effect (ExertedAttackDisplay).
inline constexpr std::uint32_t kBuffCharges = 0x40;
inline constexpr std::uint32_t kBuffFlags = 0xD0;
inline constexpr std::uint8_t kBuffFlagHidden =
    0x10;  // HUD / dump skip subsequent entries
inline constexpr std::uint32_t kBuffMagnitudesBegin = 0x130;
inline constexpr std::uint32_t kBuffMagnitudesEnd = 0x138;
inline constexpr std::uint32_t kBuffScanBytes = 0x140;

// BuffDefinitions.dat row (size 0x13A). First pointer is the Id string.
inline constexpr std::uint32_t kBuffDefNamePtr = 0x00;
inline constexpr std::uint32_t kBuffDefInvisible =
    0x10;  // HUD skips the icon if non-zero

// Actor — DumpActorComponent (0x141e9c390). vfunc +0x148 returns this (skills
// at +0x158). vector<shared_ptr<Skill>> stride 0x10. Cooldown records at
// +0x170, stride 0x48.
inline constexpr std::uint32_t kActorSkillsBegin = 0x158;
inline constexpr std::uint32_t kActorSkillsEnd = 0x160;
inline constexpr std::uint32_t kActorCooldownsBegin = 0x170;
inline constexpr std::uint32_t kActorCooldownsEnd = 0x178;
inline constexpr std::uint32_t kActorSkillStride = 0x10;
inline constexpr std::uint32_t kActorCooldownStride = 0x48;

// Skill instance (DumpActor / QueueSkillAndResolveWorld / FUN_14010c120).
inline constexpr std::uint32_t kSkillFlags = 0x40;   // uint16
inline constexpr std::uint32_t kSkillId = 0x42;      // int16; 0x2909 = Move
inline constexpr std::uint32_t kSkillActiveRow = 0x48;  // {row*, loader*}
inline constexpr std::uint32_t kSkillCooldownKey = 0xC0;  // uint32
inline constexpr std::uint32_t kSkillUsable = 0xB0;  // uint8, non-zero if granted
inline constexpr std::uint32_t kSkillInUse = 0xB1;   // uint8, non-zero if active
inline constexpr std::int16_t kSkillIdMove = 0x2909;
inline constexpr std::uint32_t kActiveSkillsIdPtr = 0x00;
inline constexpr std::uint32_t kActiveSkillsDisplayedNamePtr = 0x08;

// Cooldown record (FUN_141ee82f0). +0x04 matches Skill+0xC0. Uses vector of
// 16-byte entries at +0x10/+0x18; max uses at +0x30.
inline constexpr std::uint32_t kCooldownKey = 0x04;
inline constexpr std::uint32_t kCooldownUsesBegin = 0x10;
inline constexpr std::uint32_t kCooldownUsesEnd = 0x18;
inline constexpr std::uint32_t kCooldownMaxUses = 0x30;
inline constexpr std::uint32_t kCooldownFlags = 0x3C;  // copies Skill+0x40
inline constexpr std::uint32_t kCooldownUseStride = 0x10;

// Bound skill bar: InGameState_GetBoundSkill (0x140db7e30).
// this+0x490 → table; table+0x410+slot*8 → slot; slot+0x320/+0x328 = skill.
// slot 0..12 = use_bound_skill1..13 = DispatchBoundAction 7..0x13.
inline constexpr std::uint32_t kInGameStateBoundSkills = 0x490;
inline constexpr std::uint32_t kBoundSkillTableSlots = 0x410;
inline constexpr std::uint32_t kBoundSkillSlotSkill = 0x320;
inline constexpr std::uint32_t kBoundSkillSlotControl = 0x328;
inline constexpr std::uint32_t kBoundSkillSlots = 13;
inline constexpr std::uint32_t kBoundSkillActionBase = 7;

// QueueSkillFromStateController (0x14015ed30). StateController = TheGame+0x88.
// Loads SkillInputController via this+0x260 then +0x330.
// Unique AOB is 0x0A into the function.
inline constexpr std::uint64_t kQueueSkillFromStateControllerRva = 0x15ED30ull;
inline constexpr std::string_view kQueueSkillFromStateControllerAob =
    "48 8B 81 60 02 00 00 48 8B 88 30 03 00 00";
inline constexpr std::uint32_t kQueueSkillFromStateControllerAobToEntry = 0x0A;

// UseFlaskSlot (0x142160170). Unique in .text via session+0xC278 load.
inline constexpr std::uint64_t kUseFlaskSlotRva = 0x2160170ull;
inline constexpr std::string_view kUseFlaskSlotAob =
    "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 40 48 8B B9 78 C2 00 00";

// EscapeMenuController_Open (0x140CEEEA0) is vfunc +0x48, Close +0x50.
// Open constructs EscapeMenu.ui and session-pauses. It does not place
// `this` on TheGame's stack — append a shared_ptr copy onto +0x08/+0x20
// first, matching PushGameState's empty-stack path. Do not call
// PushGameState while GameStateController is top: that Closes GSC and
// destroys InGameState.
inline constexpr std::uint64_t kEscapeMenuControllerVtableRva = 0x31E5C98ull;

// PushGameState (0x141524580) replaces a non-empty top (Close then Open).
// Not used for pause. MSVC by-value shared_ptr: {obj*, control*}, use_count
// at control+8.
inline constexpr std::uint32_t kSharedPtrUseCount = 0x08;
inline constexpr std::uint64_t kPushGameStateRva = 0x1524580ull;

// PopGameState (0x141524190). Unique via MOV R12D,EDX + stack begin/end cmp.
// (TheGame*, uint32 count, bool deferred)
inline constexpr std::uint64_t kPopGameStateRva = 0x1524190ull;
inline constexpr std::string_view kPopGameStateAob =
    "44 8B E2 48 8B D9 45 84 C0 0F 84 ?? ?? ?? ?? 85 D2 0F 84 ?? ?? ?? ?? 48 "
    "8B "
    "41 10 48 39 41 08";
inline constexpr std::uint32_t kPopGameStateAobToEntry = 0x24;

// SessionUnpause (0x142160A90). Decrements +0xCF24; at 0 sends opcode 0x1d4.
inline constexpr std::uint64_t kSessionUnpauseRva = 0x2160A90ull;
inline constexpr std::string_view kSessionUnpauseAob =
    "40 53 48 83 EC 40 48 8B D9 48 8B 89 78 C2 00 00 E8 ?? ?? ?? ?? 84 C0 74 "
    "?? "
    "8B 83 24 CF 00 00";

inline constexpr wchar_t kPoeWindowClass[] = L"POEWindowClass";

}  // namespace poe::off
