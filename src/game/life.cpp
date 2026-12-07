#include "game/life.hpp"
#include "game/offsets.hpp"

namespace poe {
namespace {

std::optional<VitalPool> read_pool(const Game& game, std::uintptr_t pool_addr) {
    const auto flat =
        game.read<std::int32_t>(pool_addr + off::kPoolReservedFlat);
    const auto scale =
        game.read<std::int32_t>(pool_addr + off::kPoolReservedScale);
    const auto max = game.read<std::int32_t>(pool_addr + off::kPoolMax);
    const auto current = game.read<std::int32_t>(pool_addr + off::kPoolCurrent);
    if (!flat || !scale || !max || !current) {
        return std::nullopt;
    }
    VitalPool pool{};
    pool.reserved_flat = *flat;
    pool.reserved_scale = *scale;
    pool.max = *max;
    pool.current = *current;
    return pool;
}

}  // namespace

std::optional<LifeSnapshot> read_life(const Game& game,
                                      std::uintptr_t life_addr) {
    const auto life = read_pool(game, life_addr + off::kLifePoolLife);
    const auto mana = read_pool(game, life_addr + off::kLifePoolMana);
    const auto es = read_pool(game, life_addr + off::kLifePoolEs);
    if (!life || !mana || !es) {
        return std::nullopt;
    }
    LifeSnapshot snap{};
    snap.address = life_addr;
    snap.life = *life;
    snap.mana = *mana;
    snap.es = *es;
    return snap;
}

}  // namespace poe
