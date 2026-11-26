#pragma once

#include <cstddef>

#include <imgui.h>

namespace aln {

// ImGui::InputTextMultiline, except that Escape or the gamepad's cancel button only leave the field: ImGui would put back
// what it held when it was focused and lose what the player typed since.
bool InputTextKeptOnCancel(const char* label, char* buffer, size_t size, const ImVec2& box, ImGuiInputTextFlags flags = 0,
                           ImGuiInputTextCallback callback = nullptr, void* user_data = nullptr);

} // namespace aln
