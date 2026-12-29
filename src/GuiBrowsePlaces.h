// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
//
// The « Go to... » menu the three file browsers share: home and the mounted
// volumes, so an external drive is one click away (issue #1).

#pragma once

#include "FolderListing.h"
#include "imgui.h"

#include <filesystem>
#include <optional>

namespace pom68k::gui {

// The place picked this frame, if any. Volumes are read when the menu
// opens, not on every frame.
inline std::optional<std::filesystem::path> browsePlacesMenu() {
    static std::vector<BrowsePlace> places;
    std::optional<std::filesystem::path> picked;
    if (ImGui::SmallButton("Go to...")) {
        places = browsePlaces();
        ImGui::OpenPopup("##browsePlaces");
    }
    if (ImGui::BeginPopup("##browsePlaces")) {
        for (const BrowsePlace& place : places) {
            ImGui::PushID(&place);
            if (ImGui::MenuItem(place.label.c_str())) picked = place.path;
            ImGui::PopID();
        }
        if (places.empty()) ImGui::TextDisabled("No volume found.");
        ImGui::EndPopup();
    }
    return picked;
}

} // namespace pom68k::gui
