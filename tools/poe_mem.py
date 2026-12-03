"""Read-only access to a running PathOfExileSteam.exe, for confirming findings.

Follows the same chain as poe-inproc (AOBs and offsets from
include/game/offsets.hpp) from outside the process, with ReadProcessMemory
only. Nothing is written to the game.

    python tools/poe_mem.py roots
    python tools/poe_mem.py player
    python tools/poe_mem.py skills
    python tools/poe_mem.py terrain [radius]
    python tools/poe_mem.py monsters [radius]
    python tools/poe_mem.py doors
    python tools/poe_mem.py entities [radius] [--grep s] [--all]
    python tools/poe_mem.py watch [seconds] [interval_ms] [--out f.csv] [--log [--grep s]]
    python tools/poe_mem.py poi-watch [seconds] [--radius n] [--grep re] [--bytes n] [--out f.txt]
    python tools/poe_mem.py export-layout <name> [--force]
    python tools/poe_mem.py dump <addr> [bytes]
    python tools/poe_mem.py aobs [--exe path]     (the executable on disk, no game)

As a library: `from poe_mem import Poe; p = Poe(); p.player()`.
"""

from __future__ import annotations

import argparse
import ctypes
import ctypes.wintypes as wt
import json
import pathlib
import re
import struct
import sys
import threading
import time

EXE = "PathOfExileSteam.exe"
EXE_PATH = r"C:\Program Files (x86)\Steam\steamapps\common\Path of Exile\PathOfExileSteam.exe"
ROOT = pathlib.Path(__file__).resolve().parent.parent
LAYOUTS = ROOT / "layouts"


def _load_offsets() -> dict[str, int | str]:
    """Every `inline constexpr <type> kName = value;` of include/game/offsets.hpp:
    numbers, and AOB strings. The overlay's one source of offsets."""
    text = (ROOT / "include" / "game" / "offsets.hpp").read_text(encoding="utf-8")
    out: dict[str, int | str] = {}
    for m in re.finditer(r"inline constexpr [\w:<>]+ (k\w+)\s*=\s*([^;]+);", text):
        name, value = m.group(1), m.group(2)
        strings = re.findall(r'"([^"]*)"', value)
        if strings:
            out[name] = "".join(strings)
            continue
        number = re.search(r"0x[0-9A-Fa-f]+|\d+", re.sub(r"static_cast<[^>]*>", "", value))
        if number:
            out[name] = int(number.group(0), 0)
    return out


OFF = _load_offsets()

AOB_SESSION_HOLDER = OFF["kSessionHolderAob"]
AOB_THE_GAME = OFF["kTheGameAob"]
AOB_USE_FLASK = OFF["kUseFlaskSlotAob"]
AOB_USE_FLASK_LOCAL_PLAYER = OFF["kUseFlaskSlotLocalPlayerAob"]
AOB_GET_COMPONENT = OFF["kGetComponentThunkAob"]
GET_COMPONENT_LEA = OFF["kGetComponentThunkLea"]
RIP_CMP_DISP = OFF["kRipRelCmpDisp"]
RIP_CMP_LEN = OFF["kRipRelCmpLen"]

SESSION_HOLDER_SESSION = OFF["kSessionHolderSession"]
THE_GAME_STATE_CONTROLLER = OFF["kTheGameStateController"]
CONTROLLER_INGAME_STATE = OFF["kGameStateControllerInGameState"]
INGAME_BOUND_SKILLS = OFF["kInGameStateBoundSkills"]
BOUND_TABLE_SLOTS = OFF["kBoundSkillTableSlots"]
BOUND_SLOT_SKILL = OFF["kBoundSkillSlotSkill"]
BOUND_SLOTS = OFF["kBoundSkillSlots"]

UI_SELF = OFF["kUiElementSelf"]
UI_CHILDREN = OFF["kUiElementChildren"]
UI_CHILDREN_END = OFF["kUiElementChildrenEnd"]
UI_PARENT = OFF["kUiElementParent"]
UI_FLAGS = OFF["kUiElementFlags"]
UI_POS = OFF["kUiElementPos"]
UI_SIZE = OFF["kUiElementSize"]
INGAME_UI_ROOT = OFF["kInGameStateUiRoot"]
THE_GAME_STACK_BEGIN = OFF["kTheGameStateStackBegin"]
THE_GAME_STACK_END = OFF["kTheGameStateStackEnd"]

PLAYER_HANDLE = OFF["kPlayerHandle"]
HANDLE_OBJECT_REF = OFF["kHandleObjectRef"]
HANDLE_SLOTS = OFF["kHandleComponentSlots"]
OBJECT_REF_GAME_OBJECT = OFF["kObjectRefGameObject"]
GAME_OBJECT_COMPONENTS = OFF["kGameObjectComponentMap"]
GAME_OBJECT_LOCATION = OFF["kGameObjectLocation"]
GAME_OBJECT_ID = OFF["kGameObjectId"]
GAME_OBJECT_FLAGS = OFF["kGameObjectFlags"]  # bit 0: position unset
ENTITY_DETAILS = OFF["kEntityDetails"]  # -> details; std::wstring path at +0x08
SESSION_INVENTORY_CACHE = OFF["kSessionInventoryCache"]

AREA_ENTITY_MANAGER = OFF["kAreaEntityManager"]
ENTITY_MGR_AWAKE = OFF["kEntityMgrAwakeMap"]
ENTITY_MGR_SLEEP = OFF["kEntityMgrSleepMap"]
TREE_IS_NIL = OFF["kTreeIsNil"]
TREE_VALUE = OFF["kTreeHolderPtr"]

LOC_ALLIANCE = OFF["kLocationAlliance"]
BLOCKAGE_CLOSED = OFF["kBlockageClosed"]
BLOCKAGE_RECT = OFF["kBlockageRect"]
BLOCKAGE_OPEN_BEGIN = OFF["kBlockageOpenBegin"]
BLOCKAGE_OPEN_END = OFF["kBlockageOpenEnd"]

LOC_SIZE = OFF["kLocationSize"]  # int8; terrain passes when nibble >= size + 1
LOC_GRID = OFF["kLocationGridX"]
LOC_WORLD = 0x2B8

AREA_TILE_MAP = OFF["kAreaTileMap"]
TILE_COLS = OFF["kTileMapCols"]
TILE_ROWS = OFF["kTileMapRows"]
TILE_LAYERS = OFF["kTileMapWalkBegin"]  # two {begin, end, cap} vectors
TILE_LAYER_COUNT = 2
TILE_LAYER_STRIDE = 0x18
TILE_BYTES_PER_ROW = OFF["kTileMapBytesPerRow"]
CELLS_PER_TILE = 23

LIFE_POOL_LIFE = OFF["kLifePoolLife"]
LIFE_POOL_ES = OFF["kLifePoolEs"]
POOL_MAX = OFF["kPoolMax"]
POOL_CURRENT = OFF["kPoolCurrent"]
OMP_RARITY = OFF["kObjectMagicRarity"]
TARGETABLE_ON = OFF["kTargetableIsTargetable"]
TARGETABLE_HIDDEN = OFF["kTargetableHiddenFromPlayer"]
BUFFS_BEGIN = OFF["kBuffsListBegin"]
BUFFS_END = OFF["kBuffsListEnd"]
BUFF_DEFINITION = OFF["kBuffDefinition"]
BUFF_DEF_NAME = OFF["kBuffDefNamePtr"]

ACTOR_SKILL_MANAGER = OFF["kActorSkillManager"]
MANAGER_COOLDOWNS = OFF["kSkillManagerCooldownsBegin"]
ACTOR_CURRENT_ACTION = OFF["kActorCurrentAction"]
ACTOR_QUEUED_ACTION = OFF["kActorQueuedAction"]
ACTOR_ACTION_FLAGS = OFF["kActorActionFlags"]
ACTION_SKILL = OFF["kActionSkill"]
ACTION_SKILL_ID = OFF["kActionSkillId"]
ANIMATED_CLIP_DURATION = OFF["kAnimatedClipDuration"]
ANIMATED_CLIP_ELAPSED = OFF["kAnimatedClipElapsed"]

SKILL_KEY = OFF["kSkillKey"]
SKILL_ID = OFF["kSkillId"]
SKILL_ROW = OFF["kSkillActiveRow"]
SKILL_GRANTED = OFF["kSkillGranted"]
SKILL_SUPPRESSED = OFF["kSkillSuppressed"]
ROW_TYPE_LIST = OFF["kActiveSkillsTypeList"]
TYPES_COUNT = OFF["kActiveSkillTypesCount"]
TYPES_BEGIN = OFF["kActiveSkillTypesBegin"]

TYPE_ENTRY_STRIDE = OFF["kActiveSkillTypeStride"]
TYPE_ROW_STRIDE = OFF["kActiveSkillTypeRowStride"]
COOLDOWN_STRIDE = OFF["kSkillManagerCooldownStride"]
COOLDOWN_USES_BEGIN = OFF["kCooldownUsesBegin"]
COOLDOWN_USES_END = OFF["kCooldownUsesEnd"]
COOLDOWN_MAX_USES = OFF["kCooldownMaxUses"]
COOLDOWN_MS = OFF["kCooldownMs"]
COOLDOWN_SKILL_KEY = OFF["kCooldownSkillKey"]
COOLDOWN_USE_STRIDE = OFF["kCooldownUseStride"]

# --- Win32 -----------------------------------------------------------------

# Only `aobs` (which reads the executable on disk) works off Windows.
_k32 = ctypes.WinDLL("kernel32", use_last_error=True) if sys.platform == "win32" else None
PROCESS_VM_READ = 0x10
PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
TH32CS_SNAPPROCESS = 0x2
TH32CS_SNAPMODULE = 0x8
TH32CS_SNAPMODULE32 = 0x10


class PROCESSENTRY32W(ctypes.Structure):
    _fields_ = [
        ("dwSize", wt.DWORD),
        ("cntUsage", wt.DWORD),
        ("th32ProcessID", wt.DWORD),
        ("th32DefaultHeapID", ctypes.c_size_t),
        ("th32ModuleID", wt.DWORD),
        ("cntThreads", wt.DWORD),
        ("th32ParentProcessID", wt.DWORD),
        ("pcPriClassBase", ctypes.c_long),
        ("dwFlags", wt.DWORD),
        ("szExeFile", wt.WCHAR * 260),
    ]


class MODULEENTRY32W(ctypes.Structure):
    _fields_ = [
        ("dwSize", wt.DWORD),
        ("th32ModuleID", wt.DWORD),
        ("th32ProcessID", wt.DWORD),
        ("GlblcntUsage", wt.DWORD),
        ("ProccntUsage", wt.DWORD),
        ("modBaseAddr", ctypes.c_void_p),
        ("modBaseSize", wt.DWORD),
        ("hModule", wt.HMODULE),
        ("szModule", wt.WCHAR * 256),
        ("szExePath", wt.WCHAR * 260),
    ]


if _k32 is not None:
    _k32.CreateToolhelp32Snapshot.restype = wt.HANDLE
    _k32.OpenProcess.restype = wt.HANDLE
    _k32.ReadProcessMemory.argtypes = [
        wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t,
        ctypes.POINTER(ctypes.c_size_t),
    ]
    _k32.Process32FirstW.argtypes = [wt.HANDLE, ctypes.POINTER(PROCESSENTRY32W)]
    _k32.Process32NextW.argtypes = [wt.HANDLE, ctypes.POINTER(PROCESSENTRY32W)]
    _k32.Module32FirstW.argtypes = [wt.HANDLE, ctypes.POINTER(MODULEENTRY32W)]
    _k32.Module32NextW.argtypes = [wt.HANDLE, ctypes.POINTER(MODULEENTRY32W)]
    _k32.CloseHandle.argtypes = [wt.HANDLE]


def _find_pid(exe: str) -> int:
    snap = _k32.CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)
    entry = PROCESSENTRY32W()
    entry.dwSize = ctypes.sizeof(entry)
    try:
        ok = _k32.Process32FirstW(snap, ctypes.byref(entry))
        while ok:
            if entry.szExeFile.lower() == exe.lower():
                return entry.th32ProcessID
            ok = _k32.Process32NextW(snap, ctypes.byref(entry))
    finally:
        _k32.CloseHandle(snap)
    raise SystemExit(f"{exe} is not running")


def _find_module(pid: int, exe: str) -> tuple[int, int]:
    snap = _k32.CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid)
    entry = MODULEENTRY32W()
    entry.dwSize = ctypes.sizeof(entry)
    try:
        ok = _k32.Module32FirstW(snap, ctypes.byref(entry))
        while ok:
            if entry.szModule.lower() == exe.lower():
                return entry.modBaseAddr, entry.modBaseSize
            ok = _k32.Module32NextW(snap, ctypes.byref(entry))
    finally:
        _k32.CloseHandle(snap)
    raise SystemExit(f"{exe} module not found (run as the same user as the game)")


class DebugOutput:
    """OutputDebugString lines from one process (the DBWIN protocol), with
    perf_counter timestamps. One listener per session: close DebugView."""

    def __init__(self, pid: int):
        k = _k32
        k.CreateEventW.restype = wt.HANDLE
        k.CreateFileMappingW.restype = wt.HANDLE
        k.MapViewOfFile.restype = ctypes.c_void_p
        k.CreateFileMappingW.argtypes = [wt.HANDLE, ctypes.c_void_p, wt.DWORD, wt.DWORD,
                                         wt.DWORD, wt.LPCWSTR]
        k.MapViewOfFile.argtypes = [wt.HANDLE, wt.DWORD, wt.DWORD, wt.DWORD, ctypes.c_size_t]
        k.SetEvent.argtypes = [wt.HANDLE]
        k.WaitForSingleObject.argtypes = [wt.HANDLE, wt.DWORD]
        self.pid = pid
        self.lines: list[tuple[float, str]] = []
        self.buffer_ready = k.CreateEventW(None, False, False, "DBWIN_BUFFER_READY")
        shared = ctypes.get_last_error() == 183  # ERROR_ALREADY_EXISTS
        self.data_ready = k.CreateEventW(None, False, False, "DBWIN_DATA_READY")
        self.mapping = k.CreateFileMappingW(wt.HANDLE(-1), None, 0x04, 0, 4096, "DBWIN_BUFFER")
        self.view = k.MapViewOfFile(self.mapping, 0x0004, 0, 0, 4096)
        if shared:
            print("note: another debug listener (DebugView?) is running; lines may be missed",
                  file=sys.stderr)
        self._stop = False
        self._thread = threading.Thread(target=self._run, daemon=True)
        self._thread.start()

    def _run(self) -> None:
        while not self._stop:
            _k32.SetEvent(self.buffer_ready)
            if _k32.WaitForSingleObject(self.data_ready, 100) != 0:
                continue
            pid = ctypes.c_uint32.from_address(self.view).value
            if pid != self.pid:
                continue
            text = ctypes.string_at(self.view + 4).decode("utf-8", "replace").strip()
            if text:
                self.lines.append((time.perf_counter(), text))

    def stop(self) -> None:
        self._stop = True
        self._thread.join()


def _aob_regex(aob: str) -> re.Pattern[bytes]:
    parts = [b"." if t == "??" else re.escape(bytes([int(t, 16)])) for t in aob.split()]
    return re.compile(b"".join(parts), re.DOTALL)


class Proc:
    """ReadProcessMemory with typed helpers. Reads return None on failure."""

    def __init__(self, exe: str = EXE):
        self.pid = _find_pid(exe)
        self.handle = _k32.OpenProcess(
            PROCESS_VM_READ | PROCESS_QUERY_LIMITED_INFORMATION, False, self.pid)
        if not self.handle:
            raise SystemExit(f"OpenProcess failed: {ctypes.get_last_error()}")
        self.base, self.size = _find_module(self.pid, exe)
        self._text: tuple[int, bytes] | None = None

    def read(self, addr: int, n: int) -> bytes | None:
        if addr <= 0 or n <= 0:
            return None
        buf = ctypes.create_string_buffer(n)
        got = ctypes.c_size_t()
        if not _k32.ReadProcessMemory(self.handle, ctypes.c_void_p(addr), buf, n,
                                      ctypes.byref(got)) or got.value != n:
            return None
        return buf.raw

    def _unpack(self, fmt: str, addr: int):
        raw = self.read(addr, struct.calcsize(fmt))
        return None if raw is None else struct.unpack(fmt, raw)[0]

    def u8(self, a): return self._unpack("<B", a)
    def i8(self, a): return self._unpack("<b", a)
    def u16(self, a): return self._unpack("<H", a)
    def i16(self, a): return self._unpack("<h", a)
    def u32(self, a): return self._unpack("<I", a)
    def i32(self, a): return self._unpack("<i", a)
    def u64(self, a): return self._unpack("<Q", a)
    def f32(self, a): return self._unpack("<f", a)

    def ptr(self, a) -> int:
        """Pointer at `a`, 0 when unreadable."""
        v = self.u64(a)
        return v or 0

    def ascii(self, a: int, max_len: int = 128) -> str | None:
        raw = self.read(a, max_len)
        if raw is None:
            return None
        return raw.split(b"\0", 1)[0].decode("latin-1")

    def dat_string(self, a: int, max_chars: int = 128) -> str:
        """UTF-16 when the second byte is 0, else ASCII (Game::read_dat_string)."""
        head = self.read(a, 2)
        if not head or head[0] == 0:
            return ""
        if head[1] == 0:
            raw = self.read(a, max_chars * 2) or b""
            text = raw.decode("utf-16-le", "replace")
            return text.split("\0", 1)[0]
        return self.ascii(a, max_chars) or ""

    def text(self) -> tuple[int, bytes]:
        """(.text VA, bytes), read once."""
        if self._text is None:
            nt = self.base + self.u32(self.base + 0x3C)
            sections = self.u16(nt + 6)
            opt_size = self.u16(nt + 20)
            sec = nt + 24 + opt_size
            for i in range(sections):
                h = sec + i * 40
                if self.read(h, 8).rstrip(b"\0") == b".text":
                    vsize, rva = self.u32(h + 8), self.u32(h + 12)
                    break
            else:
                raise SystemExit(".text not found")
            chunks = []
            step = 1 << 20
            for off in range(0, vsize, step):
                n = min(step, vsize - off)
                chunks.append(self.read(self.base + rva + off, n) or b"\0" * n)
            self._text = (self.base + rva, b"".join(chunks))
        return self._text

    def find_code(self, aob: str) -> list[int]:
        start, data = self.text()
        return [start + m.start() for m in _aob_regex(aob).finditer(data)]

    def find_unique(self, aob: str, tag: str) -> int:
        hits = self.find_code(aob)
        if len(hits) != 1:
            raise SystemExit(f"{tag}: {len(hits)} AOB hits")
        return hits[0]

    def rip_rel(self, insn: int, disp_off: int, insn_len: int) -> int:
        return insn + insn_len + self.i32(insn + disp_off)

    def rva(self, va: int) -> str:
        return f"{va - self.base + 0x140000000:x}"


class Poe(Proc):
    """The overlay's root chain: session, area, local player, components."""

    def __init__(self, exe: str = EXE):
        super().__init__(exe)
        self.session_holder = self.rip_rel(
            self.find_unique(AOB_SESSION_HOLDER, "SessionHolder"), RIP_CMP_DISP, RIP_CMP_LEN)
        self.the_game_global = self.rip_rel(
            self.find_unique(AOB_THE_GAME, "TheGame"), RIP_CMP_DISP, RIP_CMP_LEN)
        flask = self.find_unique(AOB_USE_FLASK, "UseFlaskSlot")
        self.area_off = self.i32(flask + OFF["kUseFlaskSlotAreaDisp"])
        body = self.read(flask, OFF["kUseFlaskSlotScanBytes"])
        local = [m.start() for m in _aob_regex(AOB_USE_FLASK_LOCAL_PLAYER).finditer(body)]
        if len(local) != 1:
            raise SystemExit(f"local player AOB: {len(local)} hits")
        self.player_off = struct.unpack_from(
            "<i", body, local[0] + OFF["kUseFlaskSlotLocalPlayerDisp"])[0]
        self.component_keys: dict[str, int] = {}
        for hit in self.find_code(AOB_GET_COMPONENT):
            key = self.rip_rel(hit + GET_COMPONENT_LEA, 3, 7)
            name = self.ascii(key, 40)
            if name and name.isidentifier():
                self.component_keys.setdefault(name, key)

    # --- game files and stats ---------------------------------------------

    def dat_file(self, name: str) -> int:
        """The loaded file object of `name` ("Data/Stats.dat") in the resource
        cache, 0 when it is not loaded."""
        cache_global = self.rip_rel(
            self.find_unique(OFF["kResourceCacheAob"], "ResourceCache") + OFF["kResourceCacheAobStore"],
            3, 7)
        cache = self.ptr(cache_global)
        for shard in range(OFF["kResourceCacheShards"]):
            at = cache + shard * OFF["kResourceCacheShardStride"]
            begin, end = self.ptr(at), self.ptr(at + 8)
            for e in range(begin, end, OFF["kResourceCacheEntryStride"]):
                f = self.ptr(e + OFF["kResourceCacheEntryObject"])
                if f and self.u64(f + OFF["kDatFileNameLength"]) == len(name) and \
                        self.dat_string(self.ptr(f + OFF["kDatFileName"]), len(name)) == name:
                    return f
        return 0

    def stat_names(self) -> list[str]:
        """Data/Stats.dat Ids by row: a stat's id is its row + 1."""
        if getattr(self, "_stat_names", None) is None:
            f = self.dat_file("Data/Stats.dat")
            if not f:
                raise SystemExit("Data/Stats.dat is not loaded")
            table = self.ptr(f + OFF["kDatFileTable"])
            begin, end = self.ptr(table + OFF["kDatTableRowsBegin"]), self.ptr(table + OFF["kDatTableRowsEnd"])
            size = OFF["kStatsDatRowSize"]
            rows = self.read(begin, end - begin)
            self._stat_names = [self.dat_string(struct.unpack_from("<Q", rows, i)[0], 96)
                                for i in range(0, len(rows), size)]
        return self._stat_names

    def stats(self, container: int) -> list[tuple[str, int]]:
        """A stat container's (Id, value) pairs, sorted by stat id."""
        b = self.ptr(container + OFF["kStatContainerPairsBegin"])
        e = self.ptr(container + OFF["kStatContainerPairsEnd"])
        if not b or e <= b or e - b > 8 * 8192:
            return []
        names = self.stat_names()
        vals = struct.unpack(f"<{(e - b) // 4}i", self.read(b, e - b))
        return [(names[i - 1] if 0 < i <= len(names) else f"#{i}", v)
                for i, v in zip(vals[0::2], vals[1::2])]

    # --- roots -------------------------------------------------------------

    def session(self) -> int:
        return self.ptr(self.ptr(self.session_holder) + SESSION_HOLDER_SESSION)

    def the_game(self) -> int:
        return self.ptr(self.the_game_global)

    def ingame_state(self) -> int:
        return self.ptr(self.ptr(self.the_game() + THE_GAME_STATE_CONTROLLER)
                        + CONTROLLER_INGAME_STATE)

    def area(self) -> int:
        return self.ptr(self.session() + self.area_off)

    def player_handle(self) -> int:
        return self.ptr(self.ptr(self.session() + self.player_off) + PLAYER_HANDLE)

    # --- entities ----------------------------------------------------------

    def game_object(self, handle: int) -> int:
        return self.ptr(self.ptr(handle + HANDLE_OBJECT_REF) + OBJECT_REF_GAME_OBJECT)

    def location(self, handle: int) -> int:
        return self.ptr(handle + GAME_OBJECT_LOCATION)

    def components(self, handle: int) -> dict[str, int]:
        """Every component on the entity whose type name we learned."""
        obj = self.game_object(handle)
        slots = self.ptr(handle + HANDLE_SLOTS)
        begin = self.ptr(obj + GAME_OBJECT_COMPONENTS)
        end = self.ptr(obj + GAME_OBJECT_COMPONENTS + 8)
        if not begin or not slots or end < begin or end - begin > 0x10 * 256:
            return {}
        raw = self.read(begin, end - begin) or b""
        by_key = {v: k for k, v in self.component_keys.items()}
        out = {}
        for i in range(0, len(raw), 0x10):
            key, slot = struct.unpack_from("<Qi", raw, i)
            if slot >= 0 and key in by_key:
                out[by_key[key]] = self.ptr(slots + slot * 8)
        return out

    def component(self, handle: int, name: str) -> int:
        return self.components(handle).get(name, 0)

    def wstring(self, a: int, max_chars: int = 192) -> str:
        """MSVC std::wstring: inline buffer while cap < 8, else a pointer."""
        size, cap = self.u64(a + 0x10) or 0, self.u64(a + 0x18) or 0
        if size > max_chars:
            return ""
        src = a if cap < 8 else self.ptr(a)
        raw = self.read(src, size * 2) if size else b""
        return raw.decode("utf-16-le", "replace") if raw else ""

    def entity_path(self, handle: int) -> str:
        details = self.ptr(handle + ENTITY_DETAILS)
        return self.wstring(details + 0x08) if details else ""

    def entities(self, sleeping: bool = True) -> list[tuple[str, int]]:
        """(map, handle) for every entity in the awake (and sleep) map."""
        manager = self.area() + AREA_ENTITY_MANAGER
        out = []
        for name, off in (("awake", ENTITY_MGR_AWAKE), ("sleep", ENTITY_MGR_SLEEP)):
            if name == "sleep" and not sleeping:
                continue
            head = self.ptr(manager + off)
            if not head:
                continue
            stack, node, seen = [], self.ptr(head + 8), set()  # root = head.parent
            while (stack or (node and self.u8(node + TREE_IS_NIL) == 0)) and len(seen) < 20000:
                while node and self.u8(node + TREE_IS_NIL) == 0 and node not in seen:
                    stack.append(node)
                    node = self.ptr(node)
                if not stack:
                    break
                node = stack.pop()
                seen.add(node)
                out.append((name, self.ptr(node + TREE_VALUE)))
                node = self.ptr(node + 0x10)
        return out

    def awake_handles(self, limit: int = 4096) -> list[int]:
        """Awake entity handles (the std::map values), in key order."""
        head = self.ptr(self.area() + AREA_ENTITY_MANAGER + ENTITY_MGR_AWAKE)
        out: list[int] = []
        stack = [self.ptr(head + 8)]  # root is the head's parent
        while stack and len(out) < limit:
            node = stack.pop()
            if not node or self.u8(node + 0x19):
                continue
            out.append(self.ptr(node + 0x28))
            stack.append(self.ptr(node))
            stack.append(self.ptr(node + 0x10))
        return out

    def buff_names(self, buffs: int) -> list[str]:
        """BuffDefinitions ids of the buffs on a Buffs component."""
        begin, end = self.ptr(buffs + BUFFS_BEGIN), self.ptr(buffs + BUFFS_END)
        if not begin or end < begin or end - begin > 8 * 128:
            return []
        out = []
        for i in range(begin, end, 8):
            definition = self.ptr(self.ptr(i) + BUFF_DEFINITION)
            name = self.ptr(definition + BUFF_DEF_NAME) if definition else 0
            out.append(self.dat_string(name) if name else "?")
        return out

    def pool(self, life: int, base: int) -> tuple[int, int]:
        return (self.i32(life + base + POOL_CURRENT) or 0, self.i32(life + base + POOL_MAX) or 0)

    def monsters(self, radius: int) -> list[dict]:
        """Hostile, live, attackable monsters within `radius` location cells."""
        me = self.player()
        px, py = me["grid"]
        out = []
        for h in self.awake_handles():
            loc = self.location(h)
            if not loc:
                continue
            gx, gy = self.i32(loc + LOC_GRID), self.i32(loc + LOC_GRID + 4)
            if gx is None or (gx - px) ** 2 + (gy - py) ** 2 > radius * radius:
                continue
            comps = self.components(h)
            if "Monster" not in comps or "Life" not in comps:
                continue
            alliance = self.u16(loc + LOC_ALLIANCE) or 0
            if ((alliance ^ me["alliance"]) & 0x7FFF) == 0:
                continue
            life = comps["Life"]
            hp, es = self.pool(life, LIFE_POOL_LIFE), self.pool(life, LIFE_POOL_ES)
            if hp[0] <= 0:
                continue
            tgt = comps.get("Targetable", 0)
            out.append({
                "handle": h,
                "id_handle": self.i32(h + GAME_OBJECT_ID),
                "id_object": self.i32(self.game_object(h) + GAME_OBJECT_ID),
                "grid": (gx, gy),
                "dist": ((gx - px) ** 2 + (gy - py) ** 2) ** 0.5,
                "rarity": self.i32(comps["ObjectMagicProperties"] + OMP_RARITY)
                if "ObjectMagicProperties" in comps else None,
                "life": hp, "es": es,
                "targetable": (self.u8(tgt + TARGETABLE_ON), self.u8(tgt + TARGETABLE_HIDDEN)) if tgt else None,
            })
        return sorted(out, key=lambda m: m["dist"])

    # --- terrain -----------------------------------------------------------

    def tile_map(self) -> dict:
        tm = self.area() + AREA_TILE_MAP
        cols, rows = self.i32(tm + TILE_COLS), self.i32(tm + TILE_ROWS)
        layers = [(self.ptr(tm + TILE_LAYERS + i * TILE_LAYER_STRIDE),
                   self.ptr(tm + TILE_LAYERS + i * TILE_LAYER_STRIDE + 8))
                  for i in range(TILE_LAYER_COUNT)]
        return {"addr": tm, "cols": cols, "rows": rows,
                "width": cols * CELLS_PER_TILE, "height": rows * CELLS_PER_TILE,
                "bytes_per_row": self.i32(tm + TILE_BYTES_PER_ROW), "layers": layers}

    def layer(self, index: int, tm: dict | None = None) -> "Layer":
        tm = tm or self.tile_map()
        begin, end = tm["layers"][index]
        data = self.read(begin, end - begin) if begin and end > begin else b""
        return Layer(tm["width"], tm["height"], tm["bytes_per_row"], data or b"")

    # --- player ------------------------------------------------------------

    def player(self) -> dict:
        h = self.player_handle()
        loc = self.location(h)
        return {
            "handle": h,
            "location": loc,
            "grid": (self.i32(loc + LOC_GRID), self.i32(loc + LOC_GRID + 4)),
            "world": (self.f32(loc + LOC_WORLD), self.f32(loc + LOC_WORLD + 4)),
            "size": self.i8(loc + LOC_SIZE),
            "alliance": self.u16(loc + LOC_ALLIANCE),
        }

    def action(self, actor: int) -> dict:
        """Actor current/queued action and flags."""
        cur = self.ptr(actor + ACTOR_CURRENT_ACTION)
        queued = self.ptr(actor + ACTOR_QUEUED_ACTION)
        out = {"flags": self.u16(actor + ACTOR_ACTION_FLAGS), "current": cur,
               "queued": queued, "skill_id": None}
        if cur:
            out["skill_id"] = self.i16(cur + ACTION_SKILL_ID)
            out["vtable"] = self.ptr(cur)
        return out

    # --- skills ------------------------------------------------------------

    def skill_row(self, skill: int) -> int:
        return self.ptr(self.ptr(skill + SKILL_ROW))

    def skill_types(self, row: int) -> list[str]:
        """ActiveSkillType Id strings of an ActiveSkills row."""
        lst = self.ptr(row + ROW_TYPE_LIST)
        if not lst:
            return []
        count = self.u64(lst + TYPES_COUNT) or 0
        begin = self.ptr(lst + TYPES_BEGIN)
        out = []
        for i in range(min(count, 32)):
            type_row = self.ptr(begin + i * TYPE_ENTRY_STRIDE)
            out.append(self.dat_string(self.ptr(type_row)) if type_row else "?")
        return out

    def cooldown(self, actor: int, skill: int) -> dict | None:
        """The skill's cooldown record on the actor's skill manager, matched by
        Skill+0x40 (record +0x3C). Uses are raw 16-byte entries."""
        flags = self.u16(skill + SKILL_KEY)
        manager = actor + ACTOR_SKILL_MANAGER
        begin = self.ptr(manager + MANAGER_COOLDOWNS)
        end = self.ptr(manager + MANAGER_COOLDOWNS + 8)
        if not begin or end < begin or end - begin > COOLDOWN_STRIDE * 64:
            return None
        for rec in range(begin, end, COOLDOWN_STRIDE):
            if self.u16(rec + COOLDOWN_SKILL_KEY) != flags:
                continue
            ub, ue = self.ptr(rec + COOLDOWN_USES_BEGIN), self.ptr(rec + COOLDOWN_USES_END)
            uses = [self.read(u, COOLDOWN_USE_STRIDE)
                    for u in range(ub, min(ue, ub + COOLDOWN_USE_STRIDE * 8), COOLDOWN_USE_STRIDE)]
            return {"max_uses": self.u32(rec + COOLDOWN_MAX_USES),
                    "ms": self.u32(rec + COOLDOWN_MS), "uses": uses}
        return None

    def bound_skills(self) -> list[dict]:
        table = self.ptr(self.ingame_state() + INGAME_BOUND_SKILLS)
        actor = self.component(self.player_handle(), "Actor")
        out = []
        for i in range(BOUND_SLOTS):
            slot = self.ptr(table + BOUND_TABLE_SLOTS + i * 8)
            skill = self.ptr(slot + BOUND_SLOT_SKILL) if slot else 0
            if not skill:
                continue
            row = self.skill_row(skill)
            out.append({
                "slot": i,
                "skill": skill,
                "flags": self.u16(skill + SKILL_KEY),
                "id": self.i16(skill + SKILL_ID),
                "id_name": self.dat_string(self.ptr(row)) if row else "",
                "types": self.skill_types(row) if row else [],
                "usable": self.u8(skill + SKILL_GRANTED),
                "suppressed": self.u8(skill + SKILL_SUPPRESSED),
                "cooldown": self.cooldown(actor, skill) if actor else None,
            })
        return out


class Layer:
    """One tile map layer: a 4-bit clearance class per Location cell."""

    def __init__(self, width: int, height: int, bytes_per_row: int, data: bytes):
        self.width, self.height, self.stride, self.data = width, height, bytes_per_row, data

    def __call__(self, x: int, y: int) -> int:
        if not (0 <= x < self.width and 0 <= y < self.height):
            return 0
        i = y * self.stride + x // 2
        if i >= len(self.data):
            return 0
        b = self.data[i]
        return b >> 4 if x & 1 else b & 0x0F


# --- commands ---------------------------------------------------------------


def cmd_roots(p: Poe, _args) -> None:
    print(f"pid {p.pid} base {p.base:#x} size {p.size:#x}")
    print(f"session holder {p.rva(p.session_holder)}  the_game {p.rva(p.the_game_global)}")
    print(f"session {p.session():#x} (+area {p.area_off:#x}, +player {p.player_off:#x})")
    print(f"the_game {p.the_game():#x}  ingame_state {p.ingame_state():#x}")
    print(f"area {p.area():#x}  player handle {p.player_handle():#x}")
    print(f"component keys: {len(p.component_keys)}")


def cmd_player(p: Poe, _args) -> None:
    pl = p.player()
    print(f"handle {pl['handle']:#x}  location {pl['location']:#x}")
    print(f"grid {pl['grid']}  world {pl['world']}  size {pl['size']}  alliance {pl['alliance']:#x}")
    comps = p.components(pl["handle"])
    print("components:", ", ".join(f"{k}={v:#x}" for k, v in sorted(comps.items())))
    if "Actor" in comps:
        a = p.action(comps["Actor"])
        print(f"action flags {a['flags']:#x} current {a['current']:#x} skill_id {a['skill_id']}"
              f" queued {a['queued']:#x}")


def cmd_skills(p: Poe, _args) -> None:
    for s in p.bound_skills():
        cd = s["cooldown"]
        cd_text = ""
        if cd:
            cd_text = f"  cd {len(cd['uses'])}/{cd['max_uses']} {cd['ms']}ms " + " ".join(
                u.hex() for u in cd["uses"])
        print(f"[{s['slot']:2}] {s['id_name'] or '?':28} id {s['id'] & 0xFFFF:#06x} "
              f"key {s['flags']:#06x} usable {s['usable']} suppressed {s['suppressed']}{cd_text}")
        print(f"     types: {', '.join(s['types'])}")


def cmd_stats(p: Poe, args) -> None:
    """The game's final stats: the player's (Stats component), then each
    bound skill's (as its tooltip shows them). --grep keeps the stats whose
    Id contains it."""
    def show(title: str, container: int) -> None:
        pairs = [(n, v) for n, v in p.stats(container) if not args.grep or args.grep in n]
        print(f"== {title} ({len(pairs)})")
        for n, v in pairs:
            print(f"    {v:10}  {n}")
    stats = p.component(p.player_handle(), "Stats")
    show("player", p.ptr(stats + OFF["kStatsComponentContainer"]))
    for s in p.bound_skills():
        show(f"[{s['slot']}] {s['id_name']}", p.ptr(s["skill"] + OFF["kSkillStatsContainer"]))


def cmd_terrain(p: Poe, args) -> None:
    tm = p.tile_map()
    pl = p.player()
    px, py = pl["grid"]
    r = args.radius
    layers = [p.layer(i, tm) for i in range(TILE_LAYER_COUNT)]
    print(f"tile map {tm['width']}x{tm['height']} cells, player {px},{py} size {pl['size']}")
    for i, layer in enumerate(layers):
        hist = [0] * 16
        for b in layer.data:
            hist[b & 0xF] += 1
            hist[b >> 4] += 1
        used = {v: n for v, n in enumerate(hist) if n}
        print(f"layer {i}: {len(layer.data)} bytes, values {used}")
    for i, layer in enumerate(layers):
        print(f"\nlayer {i} around the player (@ = player):")
        for y in range(py - r, py + r + 1, 2):
            row = "".join("@" if (x, y) == (px, py) or (x, y + 1) == (px, py)
                          else "0123456789abcdef"[layer(x, y)]
                          for x in range(px - r, px + r + 1))
            print("  " + row.replace("0", "."))
    diff = sum(1 for y in range(tm["height"]) for x in range(0, tm["width"], 2)
               if (layers[0](x, y) == 0) != (layers[1](x, y) == 0))
    print(f"\ncells (even x) blocked in exactly one of layers 0/1: {diff}")


def cmd_entities(p: Poe, args) -> None:
    """Entities near the player: map, id, grid, metadata path, components."""
    px, py = p.player()["grid"]
    for where, h in p.entities():
        if not h or (p.u8(h + GAME_OBJECT_FLAGS) or 0) & 1:
            continue
        loc = p.location(h)
        gx, gy = (p.i32(loc + LOC_GRID), p.i32(loc + LOC_GRID + 4)) if loc else (None, None)
        if gx is None or gy is None:
            continue
        d = ((gx - px) ** 2 + (gy - py) ** 2) ** 0.5
        if not args.all and d > args.radius:
            continue
        path = p.entity_path(h)
        if args.grep and args.grep.lower() not in path.lower():
            continue
        comps = p.components(h)
        print(f"{where} id {p.u32(h + GAME_OBJECT_ID)} @({gx},{gy}) d {d:5.0f} handle {h:#x}  {path}")
        print("     " + ", ".join(f"{k}={v:#x}" for k, v in sorted(comps.items())))


def cmd_watch(p: Poe, args) -> None:
    """Position, action, and cooldowns over time — for timing movement skills."""
    h = p.player_handle()
    actor = p.component(h, "Actor")
    animated = p.component(h, "Animated")
    loc = p.location(h)
    skills = {s["id"]: s for s in p.bound_skills()}
    names = {sid: s["id_name"] for sid, s in skills.items()}
    names[None] = "-"
    out = open(args.out, "w", encoding="utf-8") if args.out else None
    if out:
        out.write("t,grid_x,grid_y,flags,action,action_vt,queued,clip_elapsed,clip_duration,cooldowns\n")
    # One event per action (or idle stretch): when, how long, how far.
    events = []
    log = DebugOutput(p.pid)
    t0 = time.perf_counter()
    while time.perf_counter() - t0 < args.seconds:
        t = time.perf_counter() - t0
        grid = (p.i32(loc + LOC_GRID), p.i32(loc + LOC_GRID + 4))
        a = p.action(actor)
        clip = (p.f32(animated + ANIMATED_CLIP_ELAPSED), p.f32(animated + ANIMATED_CLIP_DURATION)) \
            if animated else (0.0, 0.0)
        cds = []
        counts = []
        for sid, s in skills.items():
            cd = p.cooldown(actor, s["skill"])
            counts.append(len(cd["uses"]) if cd else 0)
            if cd and cd["uses"]:
                cds.append(f"{names[sid]} {len(cd['uses'])}/{cd['max_uses']} "
                           + " ".join(u.hex() for u in cd["uses"]))
        sid = a["skill_id"]
        label = names.get(sid, f"{sid}")
        if out:
            vt = p.rva(a["vtable"]) if a.get("vtable") else ""
            out.write(f"{t:.4f},{grid[0]},{grid[1]},{a['flags']:#x},{label},{vt},{a['queued']:#x},"
                      f"{clip[0]:.3f},{clip[1]:.3f},{' | '.join(cds)}\n")
        # Instant skills (Frostblink) have no action; a new cooldown use marks them.
        key = (sid, a["current"], tuple(counts))
        if not events or events[-1]["key"] != key:
            events.append({"key": key, "label": label, "t0": t, "t1": t, "g0": grid, "g1": grid,
                           "clip": clip[1], "vt": p.rva(a["vtable"]) if a.get("vtable") else "",
                           "cds": " | ".join(cds)})
        ev = events[-1]
        ev["t1"], ev["g1"] = t, grid
        time.sleep(args.interval / 1000.0)
    log.stop()
    lines = [(t - t0, text) for t, text in log.lines]
    if out:
        for t, text in lines:
            out.write(f"{t:.4f},,,,#log,,,,,{text}\n")
        out.close()
    rows = []
    for ev in events:
        dx, dy = ev["g1"][0] - ev["g0"][0], ev["g1"][1] - ev["g0"][1]
        dist = (dx * dx + dy * dy) ** 0.5
        rows.append((ev["t0"], f"{ev['t0']:7.3f}s {ev['t1'] - ev['t0']:6.3f}s {ev['label']:16} "
                     f"moved {dist:6.1f} ({ev['g0'][0]},{ev['g0'][1]})->({ev['g1'][0]},{ev['g1'][1]}) "
                     f"vt {ev['vt']} {ev['cds']}"))
    if args.log:
        rows += [(t, f"{t:7.3f}s   log  {text}") for t, text in lines
                 if not args.grep or args.grep in text]
    for _, row in sorted(rows, key=lambda r: r[0]):
        print(row)


def cmd_actions(p: Poe, args) -> None:
    """Log every player action while you act in game: skill, target, and the
    counts of ground items and main-inventory items (a pickup, or a re-drop
    when the inventory is full)."""
    h = p.player_handle()
    actor = p.component(h, "Actor")

    def ground() -> int:
        n = 0
        for _, e in p.entities(sleeping=False):
            if p.entity_path(e) == "Metadata/MiscellaneousObjects/WorldItem":
                n += 1
        return n

    def inventory() -> str:
        """Item count per inventory type (Inventories.dat id), non-empty only."""
        cache = p.session() + SESSION_INVENTORY_CACHE
        begin, end = p.ptr(cache + 0x168), p.ptr(cache + 0x170)
        out = []
        for i in range(max(0, (end - begin) // 0x18)):
            inv = p.ptr(begin + i * 0x18 + 8)
            n = (p.u64(inv + 0x190) or 0) if inv else 0
            if n:
                out.append(f"{p.u32(inv + 0x144)}:{n}")
        return " ".join(out)

    t0 = time.perf_counter()
    last, counts, next_count = None, None, 0.0
    print(f"watching {args.seconds:.0f}s: act in game now", flush=True)
    while (t := time.perf_counter() - t0) < args.seconds:
        cur = p.ptr(actor + ACTOR_CURRENT_ACTION)
        if cur != last:
            last = cur
            if cur:
                skill = p.ptr(cur + ACTION_SKILL)
                key = p.u16(skill + SKILL_KEY) if skill else None
                sid = p.i16(cur + ACTION_SKILL_ID)
                label = {0x2909: " (move)", 0xC266 - 0x10000: " (interact)"}.get(sid, "")
                print(f"{t:7.2f}s action {cur:#x} skill id {sid & 0xFFFF:#06x}{label} key "
                      f"{'-' if key is None else f'{key:#06x}'} at {p.player()['grid']}",
                      flush=True)
                words = [p.u64(cur + o) or 0 for o in range(0x100, 0x160, 8)]
                print("         +0x100.. " + " ".join(f"{w:x}" for w in words), flush=True)
                target = words[(0x128 - 0x100) // 8]
                if target >= 0x10000 and p.entity_path(target):
                    loc = p.location(target)
                    where = (p.i32(loc + LOC_GRID), p.i32(loc + LOC_GRID + 4)) if loc else None
                    print(f"         target {p.entity_path(target)} id "
                          f"{p.u32(target + GAME_OBJECT_ID)} at {where}", flush=True)
            else:
                print(f"{t:7.2f}s action ended at {p.player()['grid']}", flush=True)
        if t >= next_count:
            next_count = t + 0.25
            now = (ground(), inventory())
            if now != counts:
                counts = now
                print(f"{t:7.2f}s ground items {now[0]}  inventories {now[1]}", flush=True)
        time.sleep(0.005)


# Components whose bytes change every frame: not worth diffing.
POI_NOISY_COMPONENTS = {
    "Animated", "AnimatedRender", "AnimationController", "ClientAnimationController",
    "Positioned", "Render", "ParticleEffects", "Pathfinding", "Actor", "Buffs", "Stats",
    "Life", "Timer", "TrailsEffects", "EffectPack", "Beam", "BaseEvents",
}


def cmd_poi_watch(p: Poe, args) -> None:
    """Strongboxes, shrines, essences, league objects: what they are and what
    changes in them while you act. Every interactable (Targetable, not a
    monster) near you, plus anything whose path matches --grep, is listed with
    its components; then each byte that changes in their components is
    printed, as are new such entities (spawns) and your Interact target.
    Stand next to one, start this, click it, wait for the fight/drops."""
    pattern = re.compile(args.grep, re.I)
    out = open(args.out, "w", encoding="utf-8") if args.out else None

    def emit(text: str) -> None:
        print(text, flush=True)
        if out:
            out.write(text + "\n")

    def candidates() -> dict[int, dict]:
        me = p.player()["grid"]
        found = {}
        for where, h in p.entities():
            if not h or (p.u8(h + GAME_OBJECT_FLAGS) or 0) & 1:
                continue
            loc = p.location(h)
            gx, gy = (p.i32(loc + LOC_GRID), p.i32(loc + LOC_GRID + 4)) if loc else (None, None)
            if gx is None or gy is None:
                continue
            d = ((gx - me[0]) ** 2 + (gy - me[1]) ** 2) ** 0.5
            if d > args.radius:
                continue
            path = p.entity_path(h)
            if "/Effects/" in path or "/Lights/" in path or path.endswith("MiscellaneousObjects/WorldItem"):
                continue
            comps = p.components(h)
            interactable = "Targetable" in comps and not {"Monster", "Player"} & comps.keys()
            if not (interactable or pattern.search(path)):
                continue
            eid = p.u32(h + GAME_OBJECT_ID)
            watched = {k: v for k, v in comps.items() if v and k not in POI_NOISY_COMPONENTS}
            found[eid] = {"h": h, "where": where, "d": d, "path": path, "grid": (gx, gy),
                          "comps": comps,
                          "mem": {k: p.read(v, args.bytes) for k, v in watched.items()}}
        return found

    def describe(eid: int, e: dict, t: float, what: str) -> None:
        emit(f"{t:7.2f}s {what} id {eid} @{e['grid']} d {e['d']:.0f} {e['where']} {e['path']}")
        emit("          components: " + ", ".join(sorted(e["comps"])))
        for name, raw in e["mem"].items():
            if name in ("Targetable", "Transitionable", "Chest", "StateMachine", "InteractionAction"):
                words = " ".join(f"{raw[i]:02x}" for i in range(0, min(len(raw), 0x60)))
                emit(f"          {name} +0x00..0x5f: {words}")

    t0 = time.perf_counter()
    known = candidates()
    emit(f"watching {args.seconds:.0f}s, radius {args.radius:.0f}: act in game now")
    for eid, e in sorted(known.items(), key=lambda kv: kv[1]["d"]):
        describe(eid, e, 0.0, "has")
    last_action, next_scan = None, 1.0
    actor = p.component(p.player_handle(), "Actor")
    while (t := time.perf_counter() - t0) < args.seconds:
        for eid, e in list(known.items()):
            h = e["h"]
            if p.u32(h + GAME_OBJECT_ID) != eid or (p.u8(h + GAME_OBJECT_FLAGS) or 0) & 1:
                emit(f"{t:7.2f}s gone id {eid} {e['path']}")
                del known[eid]
                continue
            for name, old in e["mem"].items():
                new = p.read(e["comps"][name], args.bytes)
                if new is None or new == old:
                    continue
                # Heap pointers that moved (a list's element, a freed block) are noise.
                def pointer(raw: bytes, i: int) -> bool:
                    q = int.from_bytes(raw[i - i % 8:i - i % 8 + 8], "little")
                    return 0x10000000000 <= q <= 0x7FFFFFFFFFFF
                changes = [f"+{i:#x} {old[i]:02x}->{new[i]:02x}" for i in range(len(old))
                           if old[i] != new[i] and not (pointer(old, i) and pointer(new, i))]
                if not changes:
                    e["mem"][name] = new
                    continue
                more = f" (+{len(changes) - 16} more)" if len(changes) > 16 else ""
                emit(f"{t:7.2f}s changed id {eid} {e['path']} {name}: {' '.join(changes[:16])}{more}")
                e["mem"][name] = new
        cur = p.ptr(actor + ACTOR_CURRENT_ACTION)
        if cur != last_action:
            last_action = cur
            if cur:
                skill = p.ptr(cur + ACTION_SKILL)
                key = p.u16(skill + SKILL_KEY) if skill else None
                target = p.u64(cur + 0x128) or 0
                tid = p.u32(target + GAME_OBJECT_ID) if target >= 0x10000 else None
                emit(f"{t:7.2f}s player action key {'-' if key is None else f'{key:#06x}'}"
                     f" target id {tid}")
            else:
                emit(f"{t:7.2f}s player action ended")
        if t >= next_scan:
            next_scan = t + 1.0
            for eid, e in candidates().items():
                if eid not in known:
                    known[eid] = e
                    describe(eid, e, t, "appeared")
        time.sleep(0.03)
    if out:
        out.close()


# A monster's components compared byte for byte by monster-watch.
MONSTER_WATCHED_COMPONENTS = ("Monster", "Targetable", "Transitionable", "StateMachine")


def cmd_monster_watch(p: Poe, args) -> None:
    """Monsters that are there but cannot be hit yet (not spawned in, frozen,
    invulnerable phases): what tells them apart. Every live monster near you
    is listed when it appears, with its buffs and whether the overlay counts
    it as an attackable hostile ("listed"); then what changes in it: alliance,
    Targetable/Monster/Transitionable/StateMachine bytes, buffs, its action,
    when it first moves, its life. Play normally; ambushers, Legion and boss
    phases are what this is for."""
    out = open(args.out, "w", encoding="utf-8") if args.out else None
    me_alliance = p.player()["alliance"]

    def emit(text: str) -> None:
        print(text, flush=True)
        if out:
            out.write(text + "\n")

    def sample(h: int, comps: dict[str, int]) -> dict:
        loc = p.location(h)
        life = comps["Life"]
        tgt = comps.get("Targetable", 0)
        actor = comps.get("Actor", 0)
        cur = p.ptr(actor + ACTOR_CURRENT_ACTION) if actor else 0
        alliance = p.u16(loc + LOC_ALLIANCE) or 0
        on = p.u8(tgt + TARGETABLE_ON) if tgt else None
        hidden = p.u8(tgt + TARGETABLE_HIDDEN) if tgt else None
        hp = p.pool(life, LIFE_POOL_LIFE)
        return {
            "grid": (p.i32(loc + LOC_GRID), p.i32(loc + LOC_GRID + 4)),
            "life": hp[0] + p.pool(life, LIFE_POOL_ES)[0],
            "alliance": alliance,
            "listed": bool(((alliance ^ me_alliance) & 0x7FFF) and hp[0] > 0 and on and not hidden),
            "buffs": sorted(p.buff_names(comps["Buffs"])) if "Buffs" in comps else [],
            "action": p.i16(cur + ACTION_SKILL_ID) if cur else None,
            "mem": {k: p.read(comps[k], args.bytes) for k in MONSTER_WATCHED_COMPONENTS
                    if comps.get(k)},
        }

    def scan(known: dict[int, dict]) -> dict[int, dict]:
        px, py = p.player()["grid"]
        found = {}
        for h in p.awake_handles():
            loc = p.location(h)
            if not loc or (p.u8(h + GAME_OBJECT_FLAGS) or 0) & 1:
                continue
            gx, gy = p.i32(loc + LOC_GRID), p.i32(loc + LOC_GRID + 4)
            if gx is None or (gx - px) ** 2 + (gy - py) ** 2 > args.radius ** 2:
                continue
            eid = p.u32(h + GAME_OBJECT_ID)
            if eid in known:
                continue
            comps = p.components(h)
            if "Monster" not in comps or "Life" not in comps:
                continue
            if p.pool(comps["Life"], LIFE_POOL_LIFE)[0] <= 0:
                continue
            path = p.entity_path(h)
            found[eid] = {"h": h, "path": path, "comps": comps,
                          "rarity": p.i32(comps["ObjectMagicProperties"] + OMP_RARITY)
                          if "ObjectMagicProperties" in comps else None,
                          "s": sample(h, comps), "moved": False}
        return found

    def describe(eid: int, m: dict, t: float, what: str) -> None:
        s = m["s"]
        emit(f"{t:7.2f}s {what} id {eid} {m['path']} rarity {m['rarity']} @{s['grid']} "
             f"life {s['life']} alliance {s['alliance']:#x} listed {s['listed']} "
             f"action {s['action']} buffs {s['buffs']}")
        emit("          components: " + ", ".join(sorted(m["comps"])))
        for name, raw in s["mem"].items():
            emit(f"          {name} +0x00..0x7f: " + " ".join(f"{b:02x}" for b in raw[:0x80]))

    def pointer(raw: bytes, i: int) -> bool:
        q = int.from_bytes(raw[i - i % 8:i - i % 8 + 8], "little")
        return 0x10000000000 <= q <= 0x7FFFFFFFFFFF

    t0 = time.perf_counter()
    known: dict[int, dict] = {}
    emit(f"watching {args.seconds:.0f}s, radius {args.radius:.0f}: play now")
    actor = p.component(p.player_handle(), "Actor")
    last_action, next_scan = None, 0.0
    while (t := time.perf_counter() - t0) < args.seconds:
        if t >= next_scan:
            next_scan = t + 0.5
            for eid, m in scan(known).items():
                known[eid] = m
                describe(eid, m, t, "appeared")
        for eid, m in list(known.items()):
            h = m["h"]
            if p.u32(h + GAME_OBJECT_ID) != eid or (p.u8(h + GAME_OBJECT_FLAGS) or 0) & 1:
                emit(f"{t:7.2f}s gone id {eid}")
                del known[eid]
                continue
            old, new = m["s"], sample(h, m["comps"])
            tag = f"{t:7.2f}s id {eid}"
            if new["life"] <= 0:
                emit(f"{tag} died")
                del known[eid]
                continue
            if not m["moved"] and old["grid"] != new["grid"] and None not in new["grid"]:
                dx, dy = new["grid"][0] - old["grid"][0], new["grid"][1] - old["grid"][1]
                if dx * dx + dy * dy > 4:
                    m["moved"] = True
                    emit(f"{tag} first moved {old['grid']} -> {new['grid']}")
            if new["life"] != old["life"]:
                emit(f"{tag} life {old['life']} -> {new['life']}")
            for key in ("alliance", "listed", "action"):
                if new[key] != old[key]:
                    emit(f"{tag} {key} {old[key]} -> {new[key]}")
            if new["buffs"] != old["buffs"]:
                gained = sorted(set(new["buffs"]) - set(old["buffs"]))
                lost = sorted(set(old["buffs"]) - set(new["buffs"]))
                emit(f"{tag} buffs +{gained} -{lost}")
            for name, raw in new["mem"].items():
                was = old["mem"].get(name)
                if raw is None or was is None or raw == was:
                    continue
                changes = [f"+{i:#x} {was[i]:02x}->{raw[i]:02x}" for i in range(len(raw))
                           if was[i] != raw[i] and not (pointer(was, i) and pointer(raw, i))]
                if changes:
                    more = f" (+{len(changes) - 16} more)" if len(changes) > 16 else ""
                    emit(f"{tag} {name}: {' '.join(changes[:16])}{more}")
            if not m["moved"]:
                new["grid"] = old["grid"]  # first move is measured from where it appeared
            m["s"] = new
        cur = p.ptr(actor + ACTOR_CURRENT_ACTION)
        if cur != last_action:
            last_action = cur
            if cur:
                target = p.u64(cur + 0x128) or 0
                tid = p.u32(target + GAME_OBJECT_ID) if target >= 0x10000 else None
                emit(f"{t:7.2f}s player action {p.i16(cur + ACTION_SKILL_ID)} target id {tid}")
        time.sleep(0.05)
    if out:
        out.close()


def cmd_doors(p: Poe, _args) -> None:
    """Every door (TriggerableBlockage) of the area, as the overlay reads it:
    state, rect, and the cells opening it makes of the walk grid. 'to open' is
    how many passage cells are still walls in layer 0 (0 once it is open)."""
    layer0 = p.layer(0)
    min_walk = p.player()["size"] + 1
    for where, h in p.entities():
        c = p.components(h).get("TriggerableBlockage")
        if not c:
            continue
        closed = p.u8(c + BLOCKAGE_CLOSED)
        x0, y0, x1, y1 = (p.i32(c + BLOCKAGE_RECT + 4 * i) for i in range(4))
        ax = x0 & ~1
        row_bytes = (x1 - ax + 1) // 2
        layer_bytes = row_bytes * (y1 - y0)
        begin, end = p.ptr(c + BLOCKAGE_OPEN_BEGIN), p.ptr(c + BLOCKAGE_OPEN_END)
        data = p.read(begin, end - begin) if end > begin else b""
        if len(data or b"") != 2 * layer_bytes:
            print(f"{where} {p.entity_path(h)}: rect {x0},{y0}..{x1},{y1}: "
                  f"{len(data or b'')} bytes of cells, expected {2 * layer_bytes}")
            continue
        passage = open_now = 0
        for y in range(y0, y1):
            for x in range(x0, x1):
                b = data[(y - y0) * row_bytes + (x - ax) // 2]
                n = b >> 4 if x & 1 else b & 0x0F
                if n >= min_walk:
                    passage += 1
                    open_now += layer0(x, y) < min_walk
        print(f"{where} id {p.u32(h + GAME_OBJECT_ID)} {'closed' if closed else 'open'} "
              f"rect {x0},{y0}..{x1},{y1} passage {passage} cells, to open {open_now}  "
              f"{p.entity_path(h)}")


def cmd_monsters(p: Poe, args) -> None:
    for m in p.monsters(args.radius):
        print(f"{m['dist']:6.1f} id {m['id_handle']}/{m['id_object']} rarity {m['rarity']} "
              f"life {m['life'][0]}/{m['life'][1]} es {m['es'][0]}/{m['es'][1]} "
              f"targetable {m['targetable']} at {m['grid']}")


def cmd_export_layout(p: Poe, args) -> None:
    """Snapshot the walk grid and the player's spot into layouts/<name>.json
    (size, min_walk, start, when) and layouts/<name>.walk (the packed nibbles),
    for explore-plan-cli and tools/eval_layouts.py. Stand where the auto-play
    would start the area."""
    out = LAYOUTS / args.name
    if (out.with_suffix(".json").exists() or out.with_suffix(".walk").exists()) and not args.force:
        raise SystemExit(f"{args.name} exists in {LAYOUTS} (--force to replace)")
    tm = p.tile_map()
    pl = p.player()
    layer = p.layer(0, tm)
    need = tm["bytes_per_row"] * tm["height"]
    if len(layer.data) < need:
        raise SystemExit(f"walk layer unreadable ({len(layer.data)} of {need} bytes)")
    meta = {"width": tm["width"], "height": tm["height"],
            "bytes_per_row": tm["bytes_per_row"], "min_walk": pl["size"] + 1,
            "start": list(pl["grid"]), "exported": time.strftime("%Y-%m-%d %H:%M")}
    LAYOUTS.mkdir(exist_ok=True)
    out.with_suffix(".walk").write_bytes(layer.data[:need])
    out.with_suffix(".json").write_text(json.dumps(meta))
    print(f"{out}: {meta['width']}x{meta['height']} cells, start {pl['grid']}, "
          f"min_walk {meta['min_walk']}")


def cmd_aobs(_p, args) -> None:
    """Every AOB of offsets.hpp against the executable on disk, without the
    game: each must match once (GetComponent once per component thunk). Run
    it after a client patch to see which ones broke."""
    data = pathlib.Path(args.exe).read_bytes()
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    count, opt_size = struct.unpack_from("<H", data, pe + 6)[0], struct.unpack_from("<H", data, pe + 20)[0]
    base = struct.unpack_from("<Q", data, pe + 48)[0]
    code = []  # (rva, file offset, size) of executable sections
    for i in range(count):
        h = pe + 24 + opt_size + i * 40
        _, rva, raw_size, raw_ptr = struct.unpack_from("<IIII", data, h + 8)
        if struct.unpack_from("<I", data, h + 36)[0] & 0x20000000:
            code.append((rva, raw_ptr, raw_size))
    # Patterns that are unique only in the body of another hit: (that AOB,
    # the bytes of body searched).
    within = {"kUseFlaskSlotLocalPlayerAob": ("kUseFlaskSlotAob", "kUseFlaskSlotScanBytes")}
    found: dict[str, list[int]] = {}
    bad = 0
    names = sorted((k for k in OFF if k.endswith("Aob")), key=lambda k: k in within)
    for name in names:
        rx = _aob_regex(OFF[name])
        if name in within:
            outer, span = within[name]
            starts = [found[outer][0] - base - rva + raw for rva, raw, size in code
                      if len(found.get(outer, [])) == 1 and rva <= found[outer][0] - base < rva + size]
            hits = [base + found[outer][0] - base + m.start() - starts[0]
                    for m in rx.finditer(data, starts[0], starts[0] + OFF[span])] if starts else []
        else:
            hits = [base + rva + m.start() - raw for rva, raw, size in code
                    for m in rx.finditer(data, raw, raw + size)]
        found[name] = hits
        ok = len(hits) >= 1 if name == "kGetComponentThunkAob" else len(hits) == 1
        bad += 0 if ok else 1
        where = f"{hits[0]:#x}" if len(hits) == 1 else f"{len(hits)} hits"
        print(f"{'ok ' if ok else 'BAD'} {name:40} {where}")
    if bad:
        raise SystemExit(f"{bad} AOBs do not match once")


def cmd_mods(p: Poe, args) -> None:
    """Mods of every item in the session's cached inventories (equipment,
    flasks, main inventory): implicits, explicits, and any other vector of
    mod records up to +0x168 (to place enchants and the like)."""
    cache = p.session() + SESSION_INVENTORY_CACHE
    begin, end = p.ptr(cache + OFF["kSessionInvMapBegin"]), p.ptr(cache + OFF["kSessionInvMapEnd"])
    names = {OFF["kModsImplicits"]: "implicit", OFF["kModsExplicits"]: "explicit"}
    stride = OFF["kItemModStride"]

    def mod_list(vec: int) -> list[str] | None:
        b, e = p.ptr(vec), p.ptr(vec + 8)
        if not b or e <= b or (e - b) % stride or e - b > stride * 32:
            return None
        out = []
        for r in range(b, e, stride):
            vb, ve = p.ptr(r + OFF["kItemModValues"]), p.ptr(r + OFF["kItemModValues"] + 8)
            vals = [p.i32(a) for a in range(vb, ve, 4)] if 0 <= ve - vb <= 32 else "?"
            row = p.ptr(r + OFF["kItemModRow"])
            out.append(f"{p.dat_string(p.ptr(row + OFF['kModRowId'])) if row else '?'} {vals}")
        return out

    for i in range(0, max(0, end - begin), OFF["kSessionInvMapStride"]):
        inv = p.ptr(begin + i + OFF["kSessionInvMapPtr"])
        kind = p.u32(inv + OFF["kInventoryTypeId"]) if inv else None
        if not inv or (args.inventory is not None and kind != args.inventory):
            continue
        head = p.ptr(inv + OFF["kInventoryItemTree"])
        stack, seen = [p.ptr(head + 8)], set()
        while stack and len(seen) < 512:
            node = stack.pop()
            if not node or node in seen or p.u8(node + TREE_IS_NIL):
                continue
            seen.add(node)
            stack += [p.ptr(node), p.ptr(node + 0x10)]
            holder = p.ptr(node + OFF["kTreeHolderPtr"])
            item = p.ptr(holder + OFF["kInvHolderItem"])
            comps = p.components(item) if item else {}
            if "Mods" not in comps:
                continue
            mods = comps["Mods"]
            base = p.ptr(comps["Base"] + OFF["kBaseInner"]) if "Base" in comps else 0
            name = p.dat_string(p.ptr(base + OFF["kBaseInfoNamePtr"])) if base else "?"
            print(f"inventory {kind} slot {p.i32(holder + OFF['kInvHolderSlot'])} {name} "
                  f"rarity {p.i32(mods + OFF['kModsRarity'])}")
            for off in range(OFF["kModsImplicits"], 0x168, 0x18):
                if (lst := mod_list(mods + off)) is not None:
                    print(f"    {names.get(off, f'+{off:#x}')}: " + ", ".join(lst))


def cmd_dump(p: Poe, args) -> None:
    addr = int(args.addr, 16)
    raw = p.read(addr, args.bytes)
    if raw is None:
        raise SystemExit("unreadable")
    for off in range(0, len(raw), 16):
        chunk = raw[off:off + 16]
        hexs = " ".join(f"{b:02x}" for b in chunk)
        text = "".join(chr(b) if 32 <= b < 127 else "." for b in chunk)
        print(f"+{off:04x} {hexs:<48} {text}")


def cmd_ui_watch(p: Poe, args) -> None:
    """What the game's UI does as you open and close its menus: every element
    of the in-game UI tree (to --depth below the root) whose flags change, the
    game state stack's depth (the Esc menu is a state of its own), and the
    pointer fields of the UI root's parent that point at elements (the one
    under the mouse is among them). Start it, then at your own pace open and
    close the inventory, passive tree, Esc menu, stash, ..., and hover over
    game UI; each change is printed with the time."""
    out = open(args.out, "w", encoding="utf-8") if args.out else None

    def emit(text: str) -> None:
        print(text, flush=True)
        if out:
            out.write(text + "\n")

    def is_element(a: int) -> bool:
        return a != 0 and a % 8 == 0 and p.ptr(a + UI_SELF) == a

    def children(e: int) -> list[int]:
        b, n = p.ptr(e + UI_CHILDREN), p.ptr(e + UI_CHILDREN_END)
        if not b or n < b or (n - b) // 8 > 4096:
            return []
        raw = p.read(b, n - b) or b""
        return [int.from_bytes(raw[i:i + 8], "little") for i in range(0, len(raw), 8)]

    def tree() -> tuple[int, dict[int, tuple[str, int]]]:
        """Root, and {element: (path of child indices, flags)}."""
        root = p.ptr(p.ingame_state() + INGAME_UI_ROOT)
        found: dict[int, tuple[str, int]] = {}
        todo = [(root, "root", 0)]
        while todo:
            e, path, depth = todo.pop()
            found[e] = (path, p.u32(e + UI_FLAGS) or 0)
            if depth < args.depth:
                todo += [(c, f"{path}/{i}", depth + 1) for i, c in enumerate(children(e))]
        return root, found

    def describe(e: int) -> str:
        x, y = p.f32(e + UI_POS) or 0.0, p.f32(e + UI_POS + 4) or 0.0
        w, h = p.f32(e + UI_SIZE) or 0.0, p.f32(e + UI_SIZE + 4) or 0.0
        return f"{e:#x} at ({x:.0f},{y:.0f}) {w:.0f}x{h:.0f} kids {len(children(e))}"

    def stack_depth() -> int:
        tg = p.the_game()
        return ((p.ptr(tg + THE_GAME_STACK_END) - p.ptr(tg + THE_GAME_STACK_BEGIN)) // 16)

    def pointers(owner: int) -> dict[int, int]:
        raw = p.read(owner, 0x800) or b""
        out = {}
        for off in range(0, len(raw), 8):
            v = int.from_bytes(raw[off:off + 8], "little")
            if is_element(v):
                out[off] = v
        return out

    t0 = time.perf_counter()
    root, known = tree()
    ui_parent = p.ptr(root + UI_PARENT)
    depth = stack_depth()
    ptrs = pointers(ui_parent) if is_element(ui_parent) else {}
    emit(f"watching {args.seconds:.0f}s: {len(known)} elements, state stack {depth}, "
         f"root {root:#x}, its parent {ui_parent:#x} ({len(ptrs)} element fields)")
    while (t := time.perf_counter() - t0) < args.seconds:
        if (d := stack_depth()) != depth:
            emit(f"{t:7.2f}s state stack {depth} -> {d}")
            depth = d
        new_root, now = tree()
        if new_root != root:
            emit(f"{t:7.2f}s new UI root {new_root:#x}")
            root, known = new_root, now
            continue
        for e, (path, flags) in now.items():
            old = known.get(e)
            if old is None:
                emit(f"{t:7.2f}s new {path} flags {flags:#010x} {describe(e)}")
            elif old[1] != flags:
                emit(f"{t:7.2f}s {path} flags {old[1]:#010x} -> {flags:#010x} "
                     f"(+{flags & ~old[1]:#x} -{old[1] & ~flags:#x}) {describe(e)}")
        known = now
        if ptrs or is_element(ui_parent):
            cur = pointers(ui_parent)
            for off in sorted(set(cur) | set(ptrs)):
                if cur.get(off) != ptrs.get(off):
                    target = cur.get(off, 0)
                    where = known[target][0] if target in known else "?"
                    emit(f"{t:7.2f}s root parent +{off:#x} -> {target:#x} ({where})")
            ptrs = cur
        time.sleep(args.interval / 1000.0)


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("roots").set_defaults(fn=cmd_roots)
    sub.add_parser("player").set_defaults(fn=cmd_player)
    sub.add_parser("skills").set_defaults(fn=cmd_skills)
    st = sub.add_parser("stats")
    st.add_argument("--grep", default="")
    st.set_defaults(fn=cmd_stats)
    t = sub.add_parser("terrain")
    t.add_argument("radius", type=int, nargs="?", default=30)
    t.set_defaults(fn=cmd_terrain)
    e = sub.add_parser("entities")
    e.add_argument("radius", type=float, nargs="?", default=150.0, help="location cells")
    e.add_argument("--grep", help="only metadata paths containing this (case-insensitive)")
    e.add_argument("--all", action="store_true", help="ignore the radius")
    e.set_defaults(fn=cmd_entities)
    w = sub.add_parser("watch")
    w.add_argument("seconds", type=float, nargs="?", default=10.0)
    w.add_argument("interval", type=float, nargs="?", default=16.0, help="ms")
    w.add_argument("--out", help="CSV of every sample and log line")
    w.add_argument("--log", action="store_true", help="print the overlay's debug lines")
    w.add_argument("--grep", help="only debug lines containing this")
    w.set_defaults(fn=cmd_watch)
    a = sub.add_parser("actions")
    a.add_argument("seconds", type=float, nargs="?", default=60.0)
    a.set_defaults(fn=cmd_actions)

    pw = sub.add_parser("poi-watch")
    pw.add_argument("seconds", type=float, nargs="?", default=60.0)
    pw.add_argument("--radius", type=float, default=60.0, help="location cells")
    pw.add_argument("--grep", default="strongbox|shrine|essence|monolith|breach|legion|mirror|delirium|harvest|ritual|expedition",
                    help="regex; matching paths are watched even if they are monsters")
    pw.add_argument("--bytes", type=lambda v: int(v, 0), default=0x200,
                    help="bytes of each component compared")
    pw.add_argument("--out", help="also write the output to this file")
    pw.set_defaults(fn=cmd_poi_watch)

    mw = sub.add_parser("monster-watch")
    mw.add_argument("seconds", type=float, nargs="?", default=600.0)
    mw.add_argument("--radius", type=float, default=150.0, help="location cells")
    mw.add_argument("--bytes", type=lambda v: int(v, 0), default=0x100,
                    help="bytes of each watched component compared")
    mw.add_argument("--out", help="also write the output to this file")
    mw.set_defaults(fn=cmd_monster_watch)

    m = sub.add_parser("monsters")
    m.add_argument("radius", type=int, nargs="?", default=200)
    m.set_defaults(fn=cmd_monsters)
    sub.add_parser("doors").set_defaults(fn=cmd_doors)
    x = sub.add_parser("export-layout")
    x.add_argument("name", help="writes layouts/<name>.json and layouts/<name>.walk")
    x.add_argument("--force", action="store_true", help="replace an existing layout")
    x.set_defaults(fn=cmd_export_layout)
    md = sub.add_parser("mods")
    md.add_argument("inventory", type=int, nargs="?",
                    help="only this Inventories.dat type (11: flasks)")
    md.set_defaults(fn=cmd_mods)
    d = sub.add_parser("dump")
    d.add_argument("addr")
    d.add_argument("bytes", type=lambda v: int(v, 0), nargs="?", default=0x100)
    d.set_defaults(fn=cmd_dump)
    u = sub.add_parser("ui-watch")
    u.add_argument("seconds", type=float, nargs="?", default=120.0)
    u.add_argument("--depth", type=int, default=2, help="levels below the UI root")
    u.add_argument("--interval", type=float, default=50.0, help="ms between samples")
    u.add_argument("--out", help="also write the output to this file")
    u.set_defaults(fn=cmd_ui_watch)
    o = sub.add_parser("aobs")
    o.add_argument("--exe", default=EXE_PATH)
    o.set_defaults(fn=cmd_aobs, offline=True)
    args = ap.parse_args()
    args.fn(None if getattr(args, "offline", False) else Poe(), args)


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    main()
