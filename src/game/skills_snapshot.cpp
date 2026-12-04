#include "game/offsets.hpp"
#include "game/skills.hpp"

// What is asked of a SkillsSnapshot: no game reads, so this is built into
// the tests too.

namespace poe {

std::uint16_t SkillsSnapshot::move_key() const {
    for (const auto& skill : skills) {
        if (skill.id == off::kSkillIdMove && skill.key != 0) {
            return skill.key;
        }
    }
    return 0;
}

const SkillSnapshot* SkillsSnapshot::find(std::string_view id_name) const {
    if (id_name.empty()) {
        return nullptr;
    }
    for (const auto& skill : skills) {
        if (skill.id != off::kSkillIdMove && skill.id_name == id_name) {
            return &skill;
        }
    }
    return nullptr;
}

}  // namespace poe
