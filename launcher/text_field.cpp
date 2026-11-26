#include "text_field.h"

#include <cstring>
#include <string>

#include <imgui_internal.h>

namespace aln {

bool InputTextKeptOnCancel(const char* label, char* buffer, size_t size, const ImVec2& box, ImGuiInputTextFlags flags,
                           ImGuiInputTextCallback callback, void* user_data) {
    const bool was_active = ImGui::GetActiveID() == ImGui::GetID(label);
    std::string typed;
    if (was_active) {
        typed = buffer;
    }
    const bool changed = ImGui::InputTextMultiline(label, buffer, size, box, flags, callback, user_data);
    // Only a cancel both ends the edit and changes the text in the same frame.
    if (!was_active || ImGui::IsItemActive() || typed == buffer) {
        return changed;
    }
    std::memcpy(buffer, typed.c_str(), typed.size() + 1);
    return false;
}

} // namespace aln
