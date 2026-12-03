#pragma once

#include <cstdint>
#include <string_view>

// PathOfExileSteam.exe
// Runtime VA = module_base + RVA.
//
// Component type-name RVAs are not stored here. Get*Component thunks are
// scanned (kGetComponentThunkAob) and matched by the ASCII name they LEA.
// The LEA target is the map key; lookups walk GameObject+0x28 and do not
// call the thunk (ResolveGameObject writes object_ref +0xE8/+0xF0).

namespace poe::off {

inline constexpr std::uint64_t kImageBase = 0x140000000ull;

// Get*Component thunk (e.g. "Positioned" at RVA 0x214C20) through
// `cmp rax,[rbx+30]`, so Has*/stat helpers sharing the lookup are excluded.
// The name LEA is at +45.
inline constexpr std::string_view kGetComponentThunkAob =
    "48 89 5C 24 18 57 48 83 EC 20 48 8B F9 48 8B 49 08 48 85 C9 74 05 E8 ?? "
    "?? ?? ?? 48 8B 47 08 4C 8D 44 24 30 48 8D 54 24 38 48 8B 58 28 48 8D 05 "
    "?? ?? ?? ?? 48 89 44 24 30 48 8D 4B 28 E8 ?? ?? ?? ?? 48 8B 00 48 3B 43 "
    "30";
inline constexpr std::uint32_t kGetComponentThunkLea = 45;

// GameObjectHandle: object = *(*(handle+8)+0x28). Do not call
// ResolveGameObject — it stamps object_ref +0xE8/+0xF0.
inline constexpr std::uint32_t kHandleObjectRef = 0x08;
inline constexpr std::uint32_t kHandleComponentSlots = 0x10;
inline constexpr std::uint32_t kObjectRefGameObject = 0x28;

// GameObject+0x28: FNV/golden-ratio map, key = type-name literal pointer.
// begin at +0x28, exclusive end at +0x30, entries 0x10 (key, slot i32).
inline constexpr std::uint32_t kGameObjectComponentMap = 0x28;
inline constexpr std::uint32_t kGameObjectComponentMapEnd = 0x30;
// DumpBuff compares Buff+0x28 (kBuffSourceId) to this.
inline constexpr std::uint32_t kGameObjectId = 0x88;
// +0x08 -> details object. std::wstring metadata path at details+0x08
// (size +0x18, cap +0x20). The unset-position log (FUN_141ebf050) prints it.
inline constexpr std::uint32_t kEntityDetails = 0x08;
inline constexpr std::uint32_t kEntityDetailsPath = 0x08;
inline constexpr std::uint32_t kEntityDetailsPathSize = 0x18;
inline constexpr std::uint32_t kEntityDetailsPathCap = 0x20;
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
inline constexpr std::uint32_t kPoolMax = 0x2C;
inline constexpr std::uint32_t kPoolCurrent = 0x30;

// Player component
inline constexpr std::uint32_t kPlayerHandle = 0x08;
inline constexpr std::uint32_t kPlayerName = 0x168;
inline constexpr std::uint32_t kPlayerNameSize = 0x178;
inline constexpr std::uint32_t kPlayerNameCap = 0x180;

// States::InGameState — ConstructInGameState RVA 0xDAF750; its creator
// (RVA 0xD618C0) stores the alloc size at +0x08.
inline constexpr std::uint64_t kInGameStateAllocSize = 0x1168ull;
inline constexpr std::uint32_t kInGameStateAllocSizeField = 0x08;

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

// GetOrCreateTheGame (RVA 0xF5E50): same cmp/jnz shape, alloc size 0x138.
// TheGame: vtable, SRWLOCK +0x08, then the state stacks (below).
// *g_TheGame + 0x50: 12 × {obj*, control*} (stride 0x10). Slot 4 is also
// kTheGameStateController (+0x90) → controller+0xBE8 → InGameState*.
inline constexpr std::string_view kTheGameAob =
    "48 39 2D ?? ?? ?? ?? 0F 85 ?? ?? ?? ?? B9 38 01 00 00";
inline constexpr std::uint32_t kGameStateSlotTable = 0x50;
inline constexpr std::uint32_t kGameStateSlotCount = 12;
inline constexpr std::uint32_t kGameStateSlotStride = 0x10;
inline constexpr std::uint32_t kTheGameStateController = 0x90;
inline constexpr std::uint32_t kGameStateControllerInGameState = 0xBE8;
// CameraController_Update (0x140110050). this = *(GameStateController+0x270).
// +0x46C is yaw in radians. The view looks along yaw plus a quarter turn, so
// yaw 0 faces +X+Y (the built-in minimap's up). +0xA8 starts an embedded
// object whose first qword is a vtable.
inline constexpr std::uint32_t kGameStateControllerCamera = 0x270;
inline constexpr std::uint32_t kCameraZRotation = 0x46C;
inline constexpr std::uint32_t kCameraEmbeddedVtable = 0xA8;
// Row-vector matrices (point * view * proj), confirmed live: the player's world
// position lands at camera x 0. +0x2A8 view (world x, y, z; z is height), +0x390
// projection (D3D left-handed, 45 degree vertical FOV, aspect of the window).
// +0x4B4 is the ground height under the player.
inline constexpr std::uint32_t kCameraView = 0x2A8;
inline constexpr std::uint32_t kCameraProjection = 0x390;
inline constexpr std::uint32_t kCameraGroundZ = 0x4B4;
// TheGame UI state stacks. Primary vector<shared_ptr> at +0x10/+0x18/+0x20
// (top = end-0x10). OnFrame ticks the copy at +0x28/+0x30/+0x38. +0x40 is
// OnFrame reentrancy; +0x48 (byte) dirty means resync tick-stack from primary.
// PushGameState *replaces* a non-empty top: vcall +0x50 (Close) then +0x48
// (Open). While in-game the top is GameStateController — its Close tears
// down InGameState. Pause must append EscapeMenuController then vcall Open,
// not call PushGameState.
inline constexpr std::uint32_t kTheGameStateStackBegin = 0x10;
inline constexpr std::uint32_t kTheGameStateStackEnd = 0x18;
inline constexpr std::uint32_t kTheGameStateStackCap = 0x20;
inline constexpr std::uint32_t kTheGameTickStackBegin = 0x28;
inline constexpr std::uint32_t kTheGameTickStackEnd = 0x30;
inline constexpr std::uint32_t kTheGameTickStackCap = 0x38;
inline constexpr std::uint32_t kTheGameStateReentrancy = 0x40;
inline constexpr std::uint32_t kTheGameStateDirty = 0x48;
inline constexpr std::uint32_t kGameStateVfuncOpen = 0x48;
// UI elements (from EscapeMenuController_Open and its add-child, RVA 0x18FA740;
// position and size seen live). +0xB8 points back at the element itself;
// +0xC0/+0xC8 is the vector of children; +0x1E0 the parent; +0x1E8 the flags.
// Position (relative to the parent) +0x144/+0x148 and size +0x268/+0x26C are
// floats in a 2560x1600 reference space. Flags: 0x800 visible, 0x40000 a
// panel (every side panel, the full-screen ones like the passive tree, the
// centred dialogs; no HUD part). Both confirmed live (poe_mem.py ui-watch:
// inventory, character, passive tree, stash, settings, events). 0x80000
// takes mouse input (RVA 0x18F5430 sets it; the Esc menu sets it on its menu,
// the skill bar loses it under the passive tree): among the UI root's
// children, the first such with a size is the world's (clicks there go to the
// game world); league windows open above it with a full-screen backdrop, both
// taking input but not marked as panels (confirmed live, two league menus).
inline constexpr std::uint32_t kUiElementSelf = 0xB8;
inline constexpr std::uint32_t kUiElementChildren = 0xC0;
inline constexpr std::uint32_t kUiElementChildrenEnd = 0xC8;
inline constexpr std::uint32_t kUiElementParent = 0x1E0;
inline constexpr std::uint32_t kUiElementFlags = 0x1E8;
inline constexpr std::uint32_t kUiElementPos = 0x144;
inline constexpr std::uint32_t kUiElementSize = 0x268;
inline constexpr std::uint32_t kUiFlagVisible = 0x800;
inline constexpr std::uint32_t kUiFlagPanel = 0x40000;
inline constexpr std::uint32_t kUiFlagInput = 0x80000;
// InGameState+0x10C0: the root of the in-game UI (every HUD part and panel
// below it; 199 children). +0xD48..+0xE98 point at particular ones.
inline constexpr std::uint32_t kInGameStateUiRoot = 0x10C0;
// EscapeMenuController_Open (RVA 0xCF2790) stores the built menu here.
inline constexpr std::uint32_t kEscapeMenuWidget = 0xA20;
// ClientInstanceSession pause refcount. Open/Close inc/dec; 0→1 sends opcode
// 0x1d4 (`++[session+0xD39C] == 1` at RVA 0x2167AC0).
inline constexpr std::uint32_t kSessionPauseCount = 0xD39C;

// UseFlaskSlot loads session+area first (area/league object). Null or freed
// during instance swap: can-act vfunc +0x158 would AV. Vtable must be in the
// image before calling. Area and local-player displacements are learned from
// kUseFlaskSlotAob — not stored as RVAs.
// Area_Tick (RVA 0x21872B0): void(Area* this, float dt). XMM1 = dt; paused
// zeros it. Called from DrainAreaTickQueue (0x141653900), a worker popping
// {area*, dt} — not the UI thread. Do not mutate TheGame's state stack
// from this hook.
// EntityManager is embedded at Area+0xA48. Awake std::map at manager+0x10
// (Area+0xA58). Unique via the pushes, the 0x98 frame, MOVAPS [RSP+80],XMM6
// and MOV RDI,RCX after its first instruction (MOVSS [RSP+10],XMM1), which is
// left out: an overlay hooking it (one loaded before, during a reload) writes
// a jump over it.
inline constexpr std::string_view kAreaTickAob =
    "?? ?? ?? ?? ?? ?? 55 53 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 E1 48 "
    "81 EC 98 00 00 00 0F 29 B4 24 80 00 00 00 48 8B F9";
inline constexpr std::uint32_t kAreaEntityManager = 0xA48;
inline constexpr std::uint32_t kEntityMgrAwakeMap = 0x10;
inline constexpr std::uint32_t kEntityMgrAwakeSize = 0x18;
// Same std::map layout. MoveEntityToSleepMap (0x141EC1020) erases an entity
// from the awake map and inserts it here. Sleeping / not-yet-awake objects
// (distant transitions, strongboxes, bosses) live in this map.
inline constexpr std::uint32_t kEntityMgrSleepMap = 0x20;
inline constexpr std::uint32_t kEntityMgrSleepSize = 0x28;
// Area::GetTileMap (RVA 0x16B0E50) returns this+0xC48. Embedded tile map:
// +0x18/+0x20 are terrain-tile cols/rows. Location cells = tiles * 23.
// Layer 0 (walk) vector<byte> at +0xD0/+0xD8; layer 1 (the line layer skills
// trace, TileMap_TraceLineLayer1) at +0xE8. Bytes per row at +0x100. Each
// byte is two cells: low nibble even x, high nibble odd x.
// Index = y * bytes_per_row + x/2. Values 0..5 are a distance-to-wall class;
// an entity passes where the value is >= kLocationSize + 1 (GetWalkNibble).
inline constexpr std::uint32_t kAreaTileMap = 0xC48;
inline constexpr std::uint32_t kTileMapCols = 0x18;
inline constexpr std::uint32_t kTileMapRows = 0x20;
inline constexpr std::uint32_t kTileMapWalkBegin = 0xD0;
inline constexpr std::uint32_t kTileMapWalkEnd = 0xD8;
inline constexpr std::uint32_t kTileMapBytesPerRow = 0x100;

// Location (GameObjectHandle+0x98). Grid used by Area_Tick / HUD.
// Alliance: (loc+0x1E0) ushort; hostile if (a ^ b) & 0x7FFF != 0.
// Unset grid x/y is INT_MIN (0x80000000).
inline constexpr std::uint32_t kLocationAlliance = 0x1E0;
// int8 size class. Terrain passes where the walk nibble is >= size + 1
// (GetWalkNibble callers). The player is 1.
inline constexpr std::uint32_t kLocationSize = 0x1E3;
inline constexpr std::uint32_t kLocationGridX = 0x294;
inline constexpr std::uint32_t kLocationGridY = 0x298;

// Render (GetRenderComponent). Health-bar HUD reads packed xy then z.
inline constexpr std::uint32_t kRenderWorldXY = 0x120;
inline constexpr std::uint32_t kRenderWorldZ = 0x128;

// FlaskBar (BindFlaskBarToSession): session-side inventory cache. Container
// at +0xCD08 (confirmed live 2026-12-01), sorted (key, shared_ptr) entries at
// +0x168/+0x170, stride 0x18.
inline constexpr std::uint32_t kSessionInventoryCache = 0xCD08;
inline constexpr std::uint32_t kSessionInvMapBegin = 0x168;
inline constexpr std::uint32_t kSessionInvMapEnd = 0x170;
inline constexpr std::uint32_t kSessionInvMapStride = 0x18;
inline constexpr std::uint32_t kSessionInvMapKey = 0x00;
inline constexpr std::uint32_t kSessionInvMapPtr = 0x08;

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

// Mods rarity, int32, 0 Normal, 1 Magic, 2 Rare, 3 Unique (like
// ObjectMagicProperties). Live values seen so far are 0, 1 and 2 only; Unique
// is assumed. Items without a Mods component (currency) are Normal.
inline constexpr std::uint32_t kModsRarity = 0xB4;
// Mods component: std::vector<ItemMod> of the implicit and the explicit mods
// (live: rings' and amulets' implicits, flasks' and gear's affixes). Five more
// vectors follow up to +0x168, empty on every item seen (enchants among
// them, unplaced).
inline constexpr std::uint32_t kModsImplicits = 0xC0;
inline constexpr std::uint32_t kModsExplicits = 0xD8;
// ItemMod, 0x38 bytes: std::vector<int32> of its rolled values, and its
// Mods.dat row (4-aligned, not 8), whose first field is the mod's Id ("FlaskChargesAddedIncreasePercent1").
inline constexpr std::uint32_t kItemModStride = 0x38;
inline constexpr std::uint32_t kItemModValues = 0x00;
inline constexpr std::uint32_t kItemModRow = 0x28;
inline constexpr std::uint32_t kModRowId = 0x00;

// WorldItem component, on the ground entity Metadata/MiscellaneousObjects/
// WorldItem (also has InteractionAction, Targetable, Render). +0x28 is the item
// entity's handle (Base, Mods, ...). Confirmed live.
inline constexpr std::uint32_t kWorldItemItem = 0x28;

// TriggerableBlockage, on every door (also Transitionable, InteractionAction,
// Targetable; sleeping doors too). Confirmed live on four doors.
// +0x30 u8: 1 closed, 0 open. +0x64..+0x70 int32 x0,y0,x1,y1: the rect of
// location cells it rewrites, half-open. +0x78/+0x80 vector<byte> (begin, end):
// what opening makes of the walk grid in that rect, in the walk grid's packing
// (low nibble even x) from x0 rounded down to even: layer 0, then layer 1, each
// y1-y0 rows of (x1 - (x0 & ~1) + 1) / 2 bytes; 0 outside the passage.
// TriggerableBlockage_Open (0x141E43B60, vtable 0x1435DCFE0 slot 23) clears
// +0x30, adds each nibble to the grid's (up to 5) in both layers, and stores the
// sum back in the vector: an open door's vector is a copy of the grid there.
inline constexpr std::uint32_t kBlockageClosed = 0x30;
inline constexpr std::uint32_t kBlockageRect = 0x64;
inline constexpr std::uint32_t kBlockageOpenBegin = 0x78;
inline constexpr std::uint32_t kBlockageOpenEnd = 0x80;

// Chest, on chests, strongboxes, league chests, and also barrels, crates and
// pots (same layout; also InteractionAction, Targetable). Confirmed live
// (poe_mem poi-watch) on a chest, an Arcanist and a Gemcutter strongbox, a
// coral nest, a cursed treasure, a Brinerot stores chest, a smuggler's cache.
// +0x168 u8: 1 once opened. +0x169 u8: 1 while an encounter holds it shut: a
// strongbox from the click that starts its fight until it opens by itself, a
// cursed treasure or Brinerot chest from the start until the click after its
// fight. The cursed treasure is also not Targetable (+0x50 clear) during its
// fight. Opening clears Targetable+0x50, as for a door.
inline constexpr std::uint32_t kChestOpened = 0x168;
inline constexpr std::uint32_t kChestEncounter = 0x169;

// Transitionable, on doors, mini monoliths and the essence Monolith
// (Metadata/MiscellaneousObjects/Monolith). +0x120 u8 is its state: a door goes
// 1 -> 2 when opened; the Monolith 1 -> 2 -> 3 -> 4 with each of three clicks,
// the last also clearing Targetable+0x50. Confirmed live.
inline constexpr std::uint32_t kTransitionableState = 0x120;

// MinimapIcon, on everything the game's minimap shows an icon for: +0x20 is
// its MinimapIcons.dat row (4-aligned, not 8), whose first field is the id
// string (2-aligned: "Waypoint", "Entrance", "AuguryEncounter", ...).
// Confirmed live. +0x3C u8 is 1 while the icon is hidden: set from the
// entity type (MinimapIcon_Create, 0x1e89020), then by the server
// (MinimapIcon_ReadNet, 0x1e8a000); seen live on a trial's return portal
// before the trial is done.
inline constexpr std::uint32_t kMinimapIconRow = 0x20;
inline constexpr std::uint32_t kMinimapIconHidden = 0x3C;

// Targetable live component (GameObjectHandle_GetTargetableComponent
// 0x140141dc0, same thunk as GetLife). Targetable_Dump (0x14161f7f0):
// +0x50 is "Targetable", +0x5A is "Hidden from Player".
// Targetable_IsValidTarget (0x140c9ecb0) rejects the entity when +0x50 is 0
// or +0x5A is set. Boss invulnerability phases clear +0x50.
inline constexpr std::uint32_t kTargetableIsTargetable = 0x50;
inline constexpr std::uint32_t kTargetableHiddenFromPlayer = 0x5A;
// Monsters there but not in play yet carry this buff while both Targetable
// flags say attackable: Legion monsters frozen before the encounter (with
// frozen_in_time), ones that emerge from the ground (CorpseWheelEmerge).
// Hits on them do nothing. Seen live with `poe_mem.py monster-watch`.
inline constexpr std::string_view kBuffIdHiddenMonster = "hidden_monster";

// ObjectMagicProperties (GetObjectMagicProperties 0x14013d980).
// Rarity int32: 0 Normal, 1 Magic, 2 Rare, 3 Unique.
// GameObjectHandle_IsRareMonster (0x1400f4470) compares == 2 only.
inline constexpr std::uint32_t kObjectMagicRarity = 0x144;

// Buffs component (GetBuffsComponent 0x1401EB240, DumpBuffsComponent
// 0x141E10120). std::vector<Buff*> of active status effects.
inline constexpr std::uint32_t kBuffsListBegin = 0x160;
inline constexpr std::uint32_t kBuffsListEnd = 0x168;
inline constexpr std::uint32_t kBuffsListCap = 0x170;

// Buff instance (DumpBuff 0x141E10220). Definition handle is {row*, loader*} at
// +0x08.
inline constexpr std::uint32_t kBuffDefinition = 0x08;
inline constexpr std::uint32_t kBuffLoader = 0x10;
inline constexpr std::uint32_t kBuffLoaderTablePtr = 0x28;  // **this = row 0
inline constexpr std::uint32_t kBuffMaxTime =
    0x18;  // float seconds (after 16-byte definition handle)
inline constexpr std::uint32_t kBuffTimer = 0x1C;  // float seconds remaining
inline constexpr std::uint32_t kBuffSourceId =
    0x28;  // int32, compared to entity+0x88
// Remaining exerted attacks when this instance is BuffDefinitions row 0x62B
// (Buff_IsExertedAttackDisplay). UI control name: exerted_attack_display.
inline constexpr std::uint32_t kBuffCharges = 0x40;
// Copied from the source Skill: +0x48 uint16 = Skill+0x40 key,
// +0x4A int16 = Skill+0x42. Present on keep-up buffs as well as
// exerted_attack_display.
inline constexpr std::uint32_t kBuffSkillKey = 0x48;
inline constexpr std::uint32_t kBuffSkillId = 0x4A;
inline constexpr std::string_view kBuffIdExertedAttackDisplay =
    "exerted_attack_display";
inline constexpr std::uint32_t kBuffDefStride = 0x13A;
inline constexpr int kBuffDefIndexExertedAttackDisplay = 0x62B;
inline constexpr std::uint32_t kBuffFlags = 0xD0;
inline constexpr std::uint8_t kBuffFlagHidden =
    0x10;  // HUD / dump skip subsequent entries
inline constexpr std::uint32_t kBuffMagnitudesBegin = 0x130;
inline constexpr std::uint32_t kBuffMagnitudesEnd = 0x138;

// BuffDefinitions.dat row (size 0x13A). First pointer is the Id string.
inline constexpr std::uint32_t kBuffDefNamePtr = 0x00;
inline constexpr std::uint32_t kBuffDefInvisible =
    0x10;  // HUD skips the icon if non-zero

// Actor component. +0x158 is an embedded vtable, not a skill vector.
// Skilled actors (player) override vfunc +0x148 with
// `lea rax,[rcx+0x598]; ret` (Actor_GetSkillManager 0x141651830).
// Base Actor's slot returns 0. That skill manager is what
// Actor_RefreshSkillUsable (0x141ee9c20) walks: skills at +0x158,
// cooldowns at +0x170. Bound bar is separate (InGameState+0x490).
// CurrentAction (Actor_DestroyCurrentAction 0x141e8f780): this+0x1B0. Queued
// next action at +0x1C0 (checked against SkillId Move 0x2909). Flags ushort
// at +0x218; bit 1 (value 2) is UsingAbility — set when the action is
// committed (FUN_141e94c60) and cleared only when CurrentAction is destroyed.
// That lifetime is the attack, however long the animation is. Action+0xF0 =
// Skill*; Action+0x118 = SkillId (int16).
// Animated component (GetAnimated 0x14013de80). Clip length and elapsed are
// seconds, updated in Animated_Update (0x141e54d10). Meaningful while an
// attack action is live; idle and move clips use the same fields.
inline constexpr std::uint32_t kActorCurrentAction = 0x1B0;
inline constexpr std::uint32_t kActorQueuedAction = 0x1C0;
inline constexpr std::uint32_t kActorActionFlags = 0x218;
inline constexpr std::uint16_t kActorActionFlagUsingAbility = 0x2;
// Set from the actor sync packet (FUN_1421932b0) while mines are deployed.
// DetonateMines (SkillId 0xC429) is offered only while this bit is set and
// the skill is usable. Cleared when the server clears packet bit 7.
inline constexpr std::uint32_t kActorDetonateMines = 0x219;
inline constexpr std::uint8_t kActorDetonateMinesBit = 0x8;
inline constexpr std::uint32_t kActionSkill = 0xF0;
inline constexpr std::uint32_t kActionSkillId = 0x118;
inline constexpr std::uint32_t kAnimatedClipDuration = 0x1B0;  // float seconds
inline constexpr std::uint32_t kAnimatedClipElapsed = 0x1B4;   // float seconds

// Resource cache (g_ResourceCache, RVA 0x47C42F0): every loaded game file,
// .dat tables among them. ResourceCache_Init (RVA 0x21D4860) stores it; the
// AOB is the end of its shard loop, the store `mov [rip+g], rdi` at +24.
inline constexpr std::string_view kResourceCacheAob =
    "48 83 C3 40 48 3B DE 0F 85 ?? ?? ?? ?? C6 05 ?? ?? ?? ?? 01 EB 02 33 FF 48 89 3D "
    "?? ?? ?? ??";
inline constexpr std::uint32_t kResourceCacheAobStore = 24;
// 16 shards of 0x40 (ResourceCacheShard_Find); each a vector of entries
// {u64 name hash, file object*} at +0x00 (begin) / +0x08 (end).
inline constexpr std::uint32_t kResourceCacheShards = 16;
inline constexpr std::uint32_t kResourceCacheShardStride = 0x40;
inline constexpr std::uint32_t kResourceCacheEntryStride = 0x10;
inline constexpr std::uint32_t kResourceCacheEntryObject = 0x08;
// A loaded .dat file (StatsDat_Get returns one for Data/Stats.dat): +0x08
// wchar_t* name ("Data/Stats.dat"), +0x18 its length; +0x28 -> table whose
// rows (packed, not aligned) run from +0x00 to +0x08. A row's first field is
// a pointer to its Id string.
inline constexpr std::uint32_t kDatFileName = 0x08;
inline constexpr std::uint32_t kDatFileNameLength = 0x18;
inline constexpr std::uint32_t kDatFileTable = 0x28;
inline constexpr std::uint32_t kDatTableRowsBegin = 0x00;
inline constexpr std::uint32_t kDatTableRowsEnd = 0x08;
// Stats.dat: 23651 rows in 3.x; a stat's id (in stat containers) is its
// row index + 1.
inline constexpr std::uint32_t kStatsDatRowSize = 0x69;

// Stat container: the game's final values, sorted by stat id, as pairs
// {i32 id, i32 value} from +0xF0 (begin) to +0xF8 (end). The player's Stats
// component holds one at +0x20 (all of the player's stats after gear,
// passives, flasks and buffs); each Skill one at +0x118 (what its tooltip
// shows: hundred_times_attacks_per_second, area radius, mana cost, ...).
inline constexpr std::uint32_t kStatsComponentContainer = 0x20;
inline constexpr std::uint32_t kSkillStatsContainer = 0x118;
inline constexpr std::uint32_t kStatContainerPairsBegin = 0xF0;
inline constexpr std::uint32_t kStatContainerPairsEnd = 0xF8;

// Skill instance (DumpActor / QueueSkillAndResolveWorld / FUN_14010c120).
// Actor skill list is binary-searched by this word (FUN_141ee97f0).
// Session_UseSkillAtTarget's skill argument is this, not kSkillId.
inline constexpr std::uint32_t kSkillKey = 0x40;    // uint16
inline constexpr std::uint32_t kSkillId = 0x42;      // int16; 0x2909 = Move
inline constexpr std::uint32_t kSkillActiveRow = 0x58;  // → {row*, control*}
// uint8, non-zero when granted.
inline constexpr std::uint32_t kSkillGranted = 0xD8;
// uint8: non-zero means suppressed (weapon/stat), not "animating".
// Usable for input if +0xD8 != 0 && +0xD9 == 0 (Actor_RefreshSkillUsable).
inline constexpr std::uint32_t kSkillSuppressed = 0xD9;
inline constexpr std::int16_t kSkillIdMove = 0x2909;
// Interact: the action a left click on a ground item (or a door, chest) runs.
// Observed live (poe_mem actions): SkillId 0xC266, Skill+0x40 key 0x0266, no
// entry in the skill list. Action+0x128 is the target entity handle, +0x130
// its grid. Session_UseSkillAtTarget takes the key and the entity id.
inline constexpr std::int16_t kSkillIdInteract = static_cast<std::int16_t>(0xC266);
inline constexpr std::uint16_t kSkillKeyInteract = 0x0266;
// Granted skill that appears above the skill bar once mines are placed.
// DetonateMinesButton_OnAction (0x1401e1030) matches this id, then
// QueueSkill action kDetonateMinesAction.
inline constexpr std::int16_t kSkillIdDetonateMines =
    static_cast<std::int16_t>(0xC429);
inline constexpr std::uint32_t kDetonateMinesAction = 0x16;
// Player Actor vfunc +0x148. Confirmed bytes: lea rax,[rcx+disp]; ret.
inline constexpr std::uint32_t kActorGetSkillManager = 0x148;
inline constexpr std::uint32_t kActorSkillManager = 0x598;
inline constexpr std::uint32_t kSkillManagerSkillsBegin = 0x158;
inline constexpr std::uint32_t kSkillManagerSkillsEnd = 0x160;
inline constexpr std::uint32_t kSkillManagerSkillStride = 0x10;
// Cooldown records, stride 0x48, on the skill manager (not Actor+0x170,
// which holds image pointers). Confirmed live 3.29.3b.
inline constexpr std::uint32_t kSkillManagerCooldownsBegin = 0x170;
inline constexpr std::uint32_t kSkillManagerCooldownsEnd = 0x178;
inline constexpr std::uint32_t kSkillManagerCooldownStride = 0x48;
inline constexpr std::uint32_t kActiveSkillsIdPtr = 0x00;
inline constexpr std::uint32_t kActiveSkillsDisplayedNamePtr = 0x08;
// Packed ActiveSkills row (Skill_HasActiveSkillType RVA 0x1EEFFA0): +0x63 →
// list of {row*, loader*} entries; id = (row - **(loader+0x28)) / 0x18 + 1
// (ActiveSkillType_IdFromEntry RVA 0x1AD6290).
inline constexpr std::uint32_t kActiveSkillsTypeList = 0x63;
inline constexpr std::uint32_t kActiveSkillTypesCount = 0x40;
inline constexpr std::uint32_t kActiveSkillTypesBegin = 0x48;
inline constexpr std::uint32_t kActiveSkillTypeStride = 0x10;
inline constexpr std::uint32_t kActiveSkillTypeRowStride = 0x18;
// 1-based ActiveSkillType.dat ids (POB skillTypes / Skill_HasActiveSkillType).
inline constexpr std::uint32_t kActiveSkillTypeHasReservation = 12;
inline constexpr std::uint32_t kActiveSkillTypeAura = 39;
inline constexpr std::uint32_t kActiveSkillTypeHerald = 52;
inline constexpr std::uint32_t kActiveSkillTypeWarcry = 63;
// Movement skills. Frostblink is Travel and Blink; Shield Charge is Travel.
inline constexpr std::uint32_t kActiveSkillTypeTravel = 79;
inline constexpr std::uint32_t kActiveSkillTypeBlink = 80;

// Cooldown record. Matched by +0x3C, a copy of Skill+0x40. Uses vector of
// 16-byte entries at +0x10/+0x18: float remaining at +0, float duration at
// +4. Max uses at +0x30, cooldown in ms at +0x34.
inline constexpr std::uint32_t kCooldownUsesBegin = 0x10;
inline constexpr std::uint32_t kCooldownUsesEnd = 0x18;
inline constexpr std::uint32_t kCooldownMaxUses = 0x30;
inline constexpr std::uint32_t kCooldownMs = 0x34;  // uint32, base cooldown
inline constexpr std::uint32_t kCooldownSkillKey = 0x3C;  // copies Skill+0x40
inline constexpr std::uint32_t kCooldownUseStride = 0x10;

// Bound skill bar (InGameState_GetBoundSkill). Confirmed live 2026-12-01:
// this+0x4C0 → table; table+0x440+slot*8 → slot; slot+0x350/+0x358 = skill.
// slot 0..12 = use_bound_skill1..13 = DispatchBoundAction 7..0x13.
inline constexpr std::uint32_t kInGameStateBoundSkills = 0x4C0;
inline constexpr std::uint32_t kBoundSkillTableSlots = 0x440;
inline constexpr std::uint32_t kBoundSkillSlotSkill = 0x350;
inline constexpr std::uint32_t kBoundSkillSlotControl = 0x358;
inline constexpr std::uint32_t kBoundSkillSlots = 13;
inline constexpr std::uint32_t kBoundSkillActionBase = 7;

// QueueSkillFromStateController (RVA 0x16D310). StateController = TheGame+0x90.
// Loads SkillInputController via this+0x260 then +0x330.
// Unique AOB is 0x0A into the function.
inline constexpr std::string_view kQueueSkillFromStateControllerAob =
    "48 8B 81 60 02 00 00 48 8B 88 30 03 00 00";
inline constexpr std::uint32_t kQueueSkillFromStateControllerAobToEntry = 0x0A;

// Hover used by QueueSkill (FUN_14011e950 / FUN_140df6860).
// SC+0x260 → +0x330 = SkillInputController*.
// SIC+0x168 → +0x338 = hover. World XY floats at hover+0x88 (×0.092 → grid).
// hover+0xA8 = hovered entity pointer (0 = ground).
// Hover_SetEntity (RVA 0x175010): void(Hover*, GameObjectHandle**).
// Removes Hover_OnActorTick from *entity's actor, then re-arms it when
// hover+0xA8 is still set. Store 0 first, then call with the saved handle.
// A raw store leaves the callback; Area_Tick GetActorComponent(null) reads 0x8.
inline constexpr std::string_view kHoverSetEntityAob =
    "48 8B DA 48 8B F9 48 8B 0A 4C 8D 35 ?? ?? ?? ?? 48 85 C9";
inline constexpr std::uint32_t kHoverSetEntityAobToEntry = 0x1A;
inline constexpr std::uint32_t kStateControllerInputRoot = 0x260;
inline constexpr std::uint32_t kInputRootSkillInput = 0x330;
inline constexpr std::uint32_t kSkillInputHoverOwner = 0x168;
inline constexpr std::uint32_t kHoverOwnerHover = 0x338;
inline constexpr std::uint32_t kHoverWorldXY = 0x88;
inline constexpr std::uint32_t kHoverEntity = 0xA8;

// Session_UseSkillAtTarget (RVA 0x21648C0).
// (ClientInstanceSession*, uint16 skill_key, int32 entity_id, int grid[2],
//  uint16 flags, uint8 extra). skill_key is Skill+0x40 (kSkillKey), not
// SkillId at +0x42. entity_id 0 is ground from grid (area curses).
// Unique via `mov rbx,rcx; mov rcx,[rcx+0xCC80]`.
inline constexpr std::string_view kUseSkillAtTargetAob =
    "48 8B D9 48 8B 89 80 CC 00 00";
inline constexpr std::uint32_t kUseSkillAtTargetAobToEntry = 0x2B;

// UseFlaskSlot. Unique prologue; session+area disp32 at +18.
// Local player: unique `mov rcx,[rbx+disp]; test rcx,rcx` in the body.
inline constexpr std::string_view kUseFlaskSlotAob =
    "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 40 48 8B B9 ?? ?? ?? ??";
inline constexpr std::uint32_t kUseFlaskSlotAreaDisp = 18;
inline constexpr std::string_view kUseFlaskSlotLocalPlayerAob =
    "48 8B 8B ?? ?? ?? ?? 48 85 C9";
inline constexpr std::uint32_t kUseFlaskSlotLocalPlayerDisp = 3;
inline constexpr std::uint32_t kUseFlaskSlotScanBytes = 0x180;

// InitializeEscapeMenuState: mov [rcx+type], 0x301; lea rax, [vtable]; mov [rcx], rax.
// Unique in .text. RIP-rel LEA at +10 → EscapeMenuController vtable.
inline constexpr std::string_view kEscapeMenuCtorAob =
    "C7 81 ?? ?? 00 00 01 03 00 00 48 8D 05 ?? ?? ?? ?? 48 89 01";
inline constexpr std::uint32_t kEscapeMenuCtorVtableLea = 10;

// EscapeMenuController_Open is vfunc +0x48, Close +0x50.
// Open constructs EscapeMenu.ui and session-pauses. It does not place
// `this` on TheGame's stack — append a shared_ptr copy onto +0x10/+0x28
// first, matching PushGameState's empty-stack path. Do not call
// PushGameState while GameStateController is top: that Closes GSC and
// destroys InGameState.

// PushGameState (0x141524580) replaces a non-empty top (Close then Open).
// Not used for pause. MSVC by-value shared_ptr: {obj*, control*}, use_count
// at control+8.
inline constexpr std::uint32_t kSharedPtrUseCount = 0x08;

// PopGameState (RVA 0x158FAA0). Unique via MOV R12D,EDX + stack begin/end cmp.
// (TheGame*, uint32 count, bool deferred)
inline constexpr std::string_view kPopGameStateAob =
    "44 8B E2 48 8B D9 45 84 C0 0F 84 ?? ?? ?? ?? 85 D2 0F 84 ?? ?? ?? ?? 48 "
    "8B "
    "41 18 48 39 41 10";
inline constexpr std::uint32_t kPopGameStateAobToEntry = 0x24;

inline constexpr wchar_t kPoeWindowClass[] = L"POEWindowClass";

}  // namespace poe::off
