// POM68K — Macintosh 68k emulator
// VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)

#include "GuiTypingWindow.h"

#include "imgui.h"

#include <cstring>
#include <string_view>

namespace pom68k::gui {

// Use the planner's UTF-8 boundaries, including its treatment of malformed
// bytes. A byte limit must never split a valid multi-byte character.
static std::string_view textPrefix(std::string_view text, std::size_t limit) {
    if (text.size() <= limit) return text;
    std::size_t i = 0;
    while (i < limit) {
        const auto start = i;
        typing_detail::nextCodePoint(text, i);
        if (i > limit) return text.substr(0, start);
    }
    return text.substr(0, i);
}

void drawTypingWindow(GuiTypingState& typing) {
    if (!typing.bound() || !typing.showWindow) return;
    ImGui::SetNextWindowSize(ImVec2(520, 0), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(kTypingWindowTitle, &typing.showWindow)) {
        ImGui::End();
        return;
    }
    if (ImGui::Button("Paste clipboard")) {
        std::string pasted;
        if (typing.hostClipboard) pasted = typing.hostClipboard();
        else if (const char* text = ImGui::GetClipboardText()) pasted = text;
        const auto prefix = textPrefix(pasted, typing.text.size() - 1);
        std::memcpy(typing.text.data(), prefix.data(), prefix.size());
        typing.text[prefix.size()] = 0;
        typing.pasteClipped = prefix.size() < pasted.size();
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear")) {
        typing.text[0] = 0;
        typing.pasteClipped = false;
    }
    if (ImGui::InputTextMultiline("##texte", typing.text.data(), typing.text.size(),
                                  ImVec2(-1, ImGui::GetTextLineHeight() * 8)))
        typing.pasteClipped = false;
    if (typing.pasteClipped)
        ImGui::TextDisabled("Only the beginning of the clipboard fits in the editor.");
    // The guest's KCHR cannot be read from low memory: the user says which
    // keyboard the guest System expects.
    ImGui::TextUnformatted("Guest keyboard:");
    ImGui::SameLine();
    ImGui::RadioButton("US", &typing.layout, int(GuestLayout::Us));
    ImGui::SameLine();
    ImGui::RadioButton("French (AZERTY)", &typing.layout, int(GuestLayout::FrenchAzerty));

    const TypingPlan plan = planTyping(typing.text.data(), GuestLayout(typing.layout));
    ImGui::Text("%zu characters to type", plan.characters);
    if (plan.skipped) {
        std::string shown;
        for (const std::string& c : plan.unrepresentable) {
            if (shown.size() > 120) { shown += " ..."; break; }
            shown += (shown.empty() ? "" : " ") + c;
        }
        ImGui::TextColored(ImVec4(0.95f, 0.6f, 0.3f, 1),
                           "%zu characters unavailable on this keyboard, skipped: %s",
                           plan.skipped, shown.c_str());
    }
    if (plan.truncated)
        ImGui::TextColored(ImVec4(0.95f, 0.6f, 0.3f, 1),
                           "text truncated to %zu characters", kMaxTypedCharacters);

    const std::size_t left = typing.charactersLeft ? typing.charactersLeft() : 0;
    ImGui::BeginDisabled(plan.characters == 0);
    if (ImGui::Button("Type"))
        typing.type(std::string(typing.text.data()), GuestLayout(typing.layout));
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(left == 0);
    if (ImGui::Button("Cancel typing")) typing.cancel();
    ImGui::EndDisabled();
    if (left) {
        ImGui::SameLine();
        ImGui::Text("%zu characters remaining", left);
    }
    ImGui::TextDisabled("Types at machine speed (~9 characters/s).");

    if (typing.readScrap && typing.scrap) {
        ImGui::Separator();
        ImGui::TextUnformatted("Guest clipboard (TEXT)");
        const auto [scrap, reads] = typing.scrap();
        bool waiting = typing.scrapBeforeRead == reads;
        ImGui::BeginDisabled(waiting);
        if (ImGui::Button("Read guest clipboard")) {
            typing.scrapBeforeRead = reads;
            typing.readScrap();
            waiting = true;
        }
        ImGui::EndDisabled();
        if (waiting) {
            ImGui::TextDisabled("reading on the next machine timeslice...");
        } else if (typing.scrapBeforeRead && !scrap.ok()) {
            ImGui::TextColored(ImVec4(0.95f, 0.6f, 0.3f, 1), "%s", scrap.reason.c_str());
        } else if (typing.scrapBeforeRead) {
            ImGui::Text("%u MacRoman bytes%s", scrap.macBytes,
                        scrap.truncated ? " - truncated" : "");
            std::string shown(textPrefix(scrap.utf8, 4096));
            if (shown.size() < scrap.utf8.size())
                ImGui::TextDisabled("Preview shortened. Copy includes all retrieved text.");
            ImGui::InputTextMultiline("##scrap", shown.data(), shown.size() + 1,
                                      ImVec2(-1, ImGui::GetTextLineHeight() * 6),
                                      ImGuiInputTextFlags_ReadOnly);
            if (ImGui::Button("Copy to host")) {
                if (typing.setHostClipboard) typing.setHostClipboard(scrap.utf8);
                else ImGui::SetClipboardText(scrap.utf8.c_str());
            }
        }
    }
    ImGui::End();
}

} // namespace pom68k::gui
