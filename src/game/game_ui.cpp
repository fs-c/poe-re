#include "game/game_ui.hpp"
#include "game/offsets.hpp"

#include <array>

namespace poe {
namespace {

// More is not a UI element's children.
constexpr std::size_t kMaxChildren = 4096;

}  // namespace

std::optional<UiElement> read_ui_element(const Game& game, std::uintptr_t address) {
    if (!plausible_ptr(address)) {
        return std::nullopt;
    }
    const auto self = game.read<std::uintptr_t>(address + off::kUiElementSelf);
    const auto flags = game.read<std::uint32_t>(address + off::kUiElementFlags);
    std::array<float, 2> pos{};
    std::array<float, 2> size{};
    if (!self || *self != address || !flags ||
        !game.read(address + off::kUiElementPos, pos.data(), sizeof(pos)) ||
        !game.read(address + off::kUiElementSize, size.data(), sizeof(size))) {
        return std::nullopt;
    }
    return UiElement{address, *flags, pos[0], pos[1], size[0], size[1]};
}

std::vector<std::uintptr_t> ui_children(const Game& game, std::uintptr_t element) {
    const auto begin = game.read<std::uintptr_t>(element + off::kUiElementChildren);
    const auto end = game.read<std::uintptr_t>(element + off::kUiElementChildrenEnd);
    if (!begin || !end || *end < *begin || (*end - *begin) % sizeof(std::uintptr_t) != 0 ||
        (*end - *begin) / sizeof(std::uintptr_t) > kMaxChildren) {
        return {};
    }
    std::vector<std::uintptr_t> out((*end - *begin) / sizeof(std::uintptr_t));
    if (!out.empty() && !game.read(*begin, out.data(), out.size() * sizeof(std::uintptr_t))) {
        return {};
    }
    return out;
}

std::optional<GameUiSnapshot> read_game_ui(const Game& game, std::uintptr_t the_game,
                                           std::uintptr_t ingame_state) {
    if (the_game == 0 || ingame_state == 0) {
        return std::nullopt;
    }
    // The top of TheGame's state stack is the in-game state's controller
    // unless something (the Esc menu) is above it.
    const auto controller = game.read<std::uintptr_t>(the_game + off::kTheGameStateController);
    const auto end = game.read<std::uintptr_t>(the_game + off::kTheGameStateStackEnd);
    const auto begin = game.read<std::uintptr_t>(the_game + off::kTheGameStateStackBegin);
    if (!controller || !end || !begin || *end <= *begin) {
        return std::nullopt;
    }
    const auto top = game.read<std::uintptr_t>(*end - off::kGameStateSlotStride);
    const auto root = game.read<std::uintptr_t>(ingame_state + off::kInGameStateUiRoot);
    if (!top || !root || !read_ui_element(game, *root)) {
        return std::nullopt;
    }
    GameUiSnapshot snap;
    snap.state_above = *top != *controller;
    const auto children = ui_children(game, *root);
    bool above_world = false;
    for (std::size_t i = 0; i < children.size(); ++i) {
        const auto element = read_ui_element(game, children[i]);
        if (!element || (element->flags & off::kUiFlagVisible) == 0) {
            continue;
        }
        const bool input = (element->flags & off::kUiFlagInput) != 0 && element->has_area();
        if ((element->flags & off::kUiFlagPanel) != 0 || (input && above_world)) {
            snap.panels.push_back({static_cast<int>(i), *element});
        }
        above_world |= input;
    }
    return snap;
}

}  // namespace poe
