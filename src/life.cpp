#include "poe/life.hpp"

#include "poe/pattern.hpp"

namespace poe {
namespace {

constexpr std::int32_t kAbsMaxVital = 500000;

std::optional<VitalPool> read_pool_at(const Process& proc,
                                      std::uintptr_t pool_addr) {
    VitalPool pool{};
    pool.address = pool_addr;

    const auto vtable = proc.read<std::uintptr_t>(pool_addr + off::kPoolVtable);
    const auto owner =
        proc.read<std::uintptr_t>(pool_addr + off::kPoolOwnerLife);
    const auto addend =
        proc.read<std::int32_t>(pool_addr + off::kPoolReservedFlat);
    const auto scale =
        proc.read<std::int32_t>(pool_addr + off::kPoolReservedScale);
    const auto max = proc.read<std::int32_t>(pool_addr + off::kPoolMax);
    const auto current = proc.read<std::int32_t>(pool_addr + off::kPoolCurrent);
    if (!vtable || !owner || !addend || !scale || !max || !current) {
        return std::nullopt;
    }

    pool.vtable = *vtable;
    pool.owner_life = *owner;
    pool.reserved_flat = *addend;
    pool.reserved_scale = *scale;
    pool.max = *max;
    pool.current = *current;
    return pool;
}

BytePattern make_life_vtable_pattern(std::uintptr_t image_base) {
    auto pat = BytePattern::from_bytes(std::vector<std::uint8_t>(8, 0),
                                       std::vector<std::uint8_t>(8, 0));
    pat.put_u64(0,
                image_base + static_cast<std::uintptr_t>(off::kLifeVtableRva));
    return pat;
}

}  // namespace

std::optional<VitalPool> read_pool(const Process& proc,
                                   std::uintptr_t pool_addr) {
    return read_pool_at(proc, pool_addr);
}

std::optional<LifeSnapshot> read_life(const Process& proc,
                                      std::uintptr_t life_addr) {
    LifeSnapshot snap{};
    snap.address = life_addr;

    const auto vtable = proc.read<std::uintptr_t>(life_addr);
    const auto reservation =
        proc.read<std::uintptr_t>(life_addr + off::kLifeReservationSource);
    const auto stats =
        proc.read<std::uintptr_t>(life_addr + off::kLifeStatSource);
    auto life = read_pool_at(proc, life_addr + off::kLifePoolLife);
    auto mana = read_pool_at(proc, life_addr + off::kLifePoolMana);
    auto es = read_pool_at(proc, life_addr + off::kLifePoolEs);
    if (!vtable || !reservation || !stats || !life || !mana || !es) {
        return std::nullopt;
    }

    snap.vtable = *vtable;
    snap.reservation_source = *reservation;
    snap.stat_source = *stats;
    snap.life = *life;
    snap.mana = *mana;
    snap.es = *es;
    return snap;
}

bool matches_life_signature(const Process& proc, const LifeSnapshot& snap) {
    if (snap.address == 0) {
        return false;
    }
    if (snap.vtable != proc.rva_to_va(off::kLifeVtableRva) ||
        snap.life.vtable != proc.rva_to_va(off::kLifePoolVtableRva) ||
        snap.mana.vtable != proc.rva_to_va(off::kManaPoolVtableRva) ||
        snap.es.vtable != proc.rva_to_va(off::kEsPoolVtableRva)) {
        return false;
    }
    if (!snap.life.looks_sane(kAbsMaxVital) ||
        !snap.mana.looks_sane(kAbsMaxVital) ||
        !snap.es.looks_sane(kAbsMaxVital)) {
        return false;
    }
    return snap.life.max >= 1;
}

std::vector<LifeSnapshot> scan_life_components(const Process& proc,
                                               std::int32_t min_life_max) {
    std::vector<LifeSnapshot> hits;
    const auto addrs =
        proc.find_pattern(make_life_vtable_pattern(proc.image_base()),
                          proc.readable_data_regions(), 8);
    for (const auto addr : addrs) {
        auto snap = read_life(proc, addr);
        if (!snap || !matches_life_signature(proc, *snap)) {
            continue;
        }
        if (snap->life.max < min_life_max) {
            continue;
        }
        hits.push_back(*snap);
    }
    return hits;
}

std::vector<std::uintptr_t> scan_life_ctor(const Process& proc) {
    const auto pattern = BytePattern::parse(off::kLifeCtorAob);
    if (!pattern) {
        return {};
    }
    return proc.find_pattern(*pattern, proc.executable_image_regions(), 1);
}

}  // namespace poe
