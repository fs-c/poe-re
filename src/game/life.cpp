#include "game/life.hpp"

namespace poe {
namespace {

std::optional<VitalPool> read_pool_at(const Game& game,
                                      std::uintptr_t pool_addr) {
    VitalPool pool{};
    pool.address = pool_addr;

    const auto vtable = game.read<std::uintptr_t>(pool_addr + off::kPoolVtable);
    const auto owner =
        game.read<std::uintptr_t>(pool_addr + off::kPoolOwnerLife);
    const auto addend =
        game.read<std::int32_t>(pool_addr + off::kPoolReservedFlat);
    const auto scale =
        game.read<std::int32_t>(pool_addr + off::kPoolReservedScale);
    const auto max = game.read<std::int32_t>(pool_addr + off::kPoolMax);
    const auto current = game.read<std::int32_t>(pool_addr + off::kPoolCurrent);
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

}  // namespace

std::optional<VitalPool> read_pool(const Game& game, std::uintptr_t pool_addr) {
    return read_pool_at(game, pool_addr);
}

std::optional<LifeSnapshot> read_life(const Game& game,
                                      std::uintptr_t life_addr) {
    LifeSnapshot snap{};
    snap.address = life_addr;

    const auto vtable = game.read<std::uintptr_t>(life_addr);
    const auto reservation =
        game.read<std::uintptr_t>(life_addr + off::kLifeReservationSource);
    const auto stats =
        game.read<std::uintptr_t>(life_addr + off::kLifeStatSource);
    auto life = read_pool_at(game, life_addr + off::kLifePoolLife);
    auto mana = read_pool_at(game, life_addr + off::kLifePoolMana);
    auto es = read_pool_at(game, life_addr + off::kLifePoolEs);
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

}  // namespace poe
