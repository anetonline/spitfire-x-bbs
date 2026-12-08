#pragma once

#include "sfx/application/door.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace sfx::config_ui {

struct DoorImportRecipe {
    application::DoorDefinition settings;
    std::string label;
    std::string notes;
};

struct DoorImport {
    std::optional<application::DoorDefinition> settings;
    std::string message;
    std::vector<DoorImportRecipe> recipes{};
};

DoorImport match_dos_door(const std::filesystem::path& catalog, const std::filesystem::path& game);

} // namespace sfx::config_ui
