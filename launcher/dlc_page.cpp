#include "dlc_page.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <imgui.h>

#include "localization/ui_text.h"

namespace aln {
namespace {

struct PillStyle {
    ImVec4 fill;
    ImVec4 border;
    ImVec4 text;
};

PillStyle PillStyleFor(DlcItemState state, const trg::Theme& theme) {
    switch (state) {
    case DlcItemState::kInstalled:
        return {
            ImVec4(theme.good_dot.x, theme.good_dot.y, theme.good_dot.z, 0.12f),
            ImVec4(theme.good_dot.x, theme.good_dot.y, theme.good_dot.z, 0.32f),
            theme.good_dot,
        };
    case DlcItemState::kInactive:
        return {
            ImVec4(theme.warn_dot.x, theme.warn_dot.y, theme.warn_dot.z, 0.12f),
            ImVec4(theme.warn_dot.x, theme.warn_dot.y, theme.warn_dot.z, 0.32f),
            ImVec4(theme.warn_dot.x, theme.warn_dot.y, theme.warn_dot.z, 0.90f),
        };
    case DlcItemState::kNotInstalled:
    case DlcItemState::kNotUsed:
        break;
    }
    return {
        ImVec4(theme.frame.x, theme.frame.y, theme.frame.z, 0.30f),
        ImVec4(theme.border_row.x, theme.border_row.y, theme.border_row.z, 0.50f),
        ImVec4(theme.dim.x, theme.dim.y, theme.dim.z, 0.85f),
    };
}

// Secondary management button: calm neutral appearance at rest, subtle destructive accent only on hover/press.
bool SecondaryDestructiveButton(const char* label, const trg::Theme& theme, ImVec2 size, float scale) {
    const ImVec4 idle_fill(theme.frame.x, theme.frame.y, theme.frame.z, 0.72f);
    const ImVec4 hover_fill(theme.warn.x, theme.warn.y, theme.warn.z, 0.52f);
    const ImVec4 active_fill(theme.warn.x, theme.warn.y, theme.warn.z, 0.78f);
    const ImVec4 border(theme.border_row.x, theme.border_row.y, theme.border_row.z, 0.85f);
    ImGui::PushStyleColor(ImGuiCol_Button, idle_fill);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hover_fill);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, active_fill);
    ImGui::PushStyleColor(ImGuiCol_Border, border);
    ImGui::PushStyleColor(ImGuiCol_Text, theme.text);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, trg::layout::PassiveLineThickness(scale));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0f * scale, 2.0f * scale));
    const bool clicked = ImGui::Button(Tr(label), size);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(5);
    return clicked;
}

// Explicit destructive confirmation button used only inside confirmation modals.
bool DestructiveConfirmButton(const char* label, const trg::Theme& theme, ImVec2 size) {
    const ImVec4 fill(theme.warn.x, theme.warn.y, theme.warn.z, 0.96f);
    const ImVec4 hovered(std::min(1.0f, theme.warn.x + 0.14f), std::min(1.0f, theme.warn.y + 0.06f),
                         std::min(1.0f, theme.warn.z + 0.04f), 1.0f);
    const ImVec4 active(std::max(0.0f, theme.warn.x - 0.06f), std::max(0.0f, theme.warn.y - 0.03f),
                        std::max(0.0f, theme.warn.z - 0.02f), 1.0f);
    ImGui::PushStyleColor(ImGuiCol_Button, fill);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hovered);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, active);
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(theme.warn_dot.x, theme.warn_dot.y, theme.warn_dot.z, 0.75f));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    const bool clicked = ImGui::Button(Tr(label), size);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(4);
    return clicked;
}

} // namespace

void DlcPage::Refresh(GameFileState files, const GameBuild* build, const GameRoots& roots) {
    view_ = BuildDlcPageView(files, build, roots);
}

void DlcPage::ClearFeedback() {
    feedback_ = {};
}

void DlcPage::SetFeedback(DlcFeedback feedback) {
    feedback_ = std::move(feedback);
}

void DlcPage::Draw(trg::Ui& ui, trg::Task& install_task, const std::string& active_item, bool pinned,
                   const Actions& actions) {
    const float scale = ui.scale();
    const trg::Theme& theme = ui.theme();
    const trg::Status status =
        view_.status == DlcCardStatus::kReady ? trg::Status::kReady : trg::Status::kAttention;
    ui.StatusCard(status, view_.card_title.c_str(), view_.card_detail.c_str());

    const bool running = install_task.running();
    if (running) {
        ui.Row("Progress");
        ui.TaskProgress(install_task);
        ui.EndRows();
        if (!active_item.empty()) {
            const std::string compact = DlcDisplayName(active_item);
            ui.Help(compact.c_str());
        }
    }

    const bool actions_disabled = !view_.can_install || running || pinned;
    ui.Row("Single package", "Install one add-on package (.pkg).");
    ImGui::BeginDisabled(actions_disabled);
    if (ImGui::Button(Tr("Install DLC..."), ImVec2(-FLT_MIN, 0)) && actions.install_single) {
        actions.install_single();
    }
    ImGui::EndDisabled();

    ui.Row("Folder", "Install recognized .pkg files directly inside a folder.");
    ImGui::BeginDisabled(actions_disabled);
    if (ImGui::Button(Tr("Install all from folder..."), ImVec2(-FLT_MIN, 0)) && actions.install_folder) {
        actions.install_folder();
    }
    ImGui::EndDisabled();
    ui.EndRows();

    if (!view_.can_install && !view_.disabled_reason.empty()) {
        ui.Help(view_.disabled_reason.c_str());
    } else {
        ui.Help("No DLC files are included. Source packages and saves are never modified.");
    }

    if (view_.rows.empty()) {
        DrawConfirmModal(ui, actions);
        return;
    }

    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float row_pad_x = 14.0f * scale;
    const float pill_pad_x = 10.0f * scale;
    const float pill_pad_y = 2.0f * scale;
    const float column_gap = 24.0f * scale;
    const float action_gap = 12.0f * scale;
    const float text_h = ImGui::GetTextLineHeight();
    const float pill_h = std::floor(text_h + pill_pad_y * 2.0f + 0.5f);
    const float remove_btn_h = std::floor(text_h + 6.0f * scale + 0.5f);
    const float row_h = std::max(32.0f * scale, std::max(pill_h, remove_btn_h) + 8.0f * scale);

    float max_name_w = 0.0f;
    for (const DlcRowView& row : view_.rows) {
        max_name_w = std::max(max_name_w, ImGui::CalcTextSize(row.display_name.c_str()).x);
    }

    ImGui::PushFont(ui.fonts().semibold, trg::layout::kTextHelp);
    float max_status_w = 0.0f;
    for (const char* label : {"Installed", "Not installed", "Inactive", "Not used"}) {
        max_status_w = std::max(max_status_w, ImGui::CalcTextSize(Tr(label)).x);
    }
    const float remove_btn_w = std::ceil(ImGui::CalcTextSize(Tr("Remove")).x + 20.0f * scale);
    const float remove_all_w = std::ceil(ImGui::CalcTextSize(Tr("Remove all")).x + 22.0f * scale);
    ImGui::PopFont();

    const float pill_w = std::ceil(max_status_w + pill_pad_x * 2.0f);
    const float desired_w =
        row_pad_x * 2.0f + max_name_w + column_gap + pill_w + action_gap + remove_btn_w + 16.0f * scale;
    const float list_w = std::min(avail_w, std::clamp(desired_w, 520.0f * scale, 660.0f * scale));
    const float rounding = 8.0f * scale;
    const float border_px = trg::layout::PassiveLineThickness(scale);
    ImDrawList* draw = ImGui::GetWindowDrawList();

    // Compact contextual transient feedback directly above the Add-on packages card.
    if (!feedback_.empty()) {
        ui.Spacer(4);
        const ImVec2 fb_pos = ImGui::GetCursorScreenPos();
        const float dot_r = 4.0f * scale;
        const float text_x = fb_pos.x + dot_r * 2.0f + 10.0f * scale;
        const float wrap_w = std::max(120.0f * scale, list_w - (text_x - fb_pos.x));
        const ImVec2 msg_size = ImGui::CalcTextSize(feedback_.text.c_str(), nullptr, false, wrap_w);
        const float fb_h = std::max(24.0f * scale, msg_size.y + 4.0f * scale);
        const float text_y = std::floor(fb_pos.y + (fb_h - msg_size.y) * 0.5f + 0.5f);
        const ImVec4 dot_color = feedback_.is_error ? theme.warn_dot : theme.good_dot;
        draw->AddCircleFilled(ImVec2(fb_pos.x + dot_r + 2.0f * scale, text_y + text_h * 0.5f), dot_r,
                              trg::Col(dot_color), 16);
        ImGui::SetCursorScreenPos(ImVec2(text_x, text_y));
        ImGui::PushTextWrapPos(text_x + wrap_w);
        ImGui::PushStyleColor(ImGuiCol_Text, feedback_.is_error ? theme.warn_dot : theme.text);
        ImGui::TextUnformatted(feedback_.text.c_str());
        ImGui::PopStyleColor();
        ImGui::PopTextWrapPos();
        ImGui::SetCursorScreenPos(ImVec2(fb_pos.x, fb_pos.y + fb_h + 2.0f * scale));
    } else {
        ui.Spacer(6);
    }

    // Unified Add-on packages card: integrated header + rows.
    const float header_h = std::max(40.0f * scale, remove_btn_h + 14.0f * scale);
    const float card_h = header_h + row_h * static_cast<float>(view_.rows.size());
    const ImVec2 card_pos = ImGui::GetCursorScreenPos();

    draw->AddRectFilled(card_pos, ImVec2(card_pos.x + list_w, card_pos.y + card_h),
                        trg::Col(ImVec4(theme.frame.x, theme.frame.y, theme.frame.z, 0.22f)), rounding);
    draw->AddRectFilled(card_pos, ImVec2(card_pos.x + list_w, card_pos.y + header_h),
                        trg::Col(ImVec4(theme.panel.x, theme.panel.y, theme.panel.z, 0.65f)), rounding,
                        ImDrawFlags_RoundCornersTop);

    ImGui::PushFont(ui.fonts().semibold, trg::layout::kTextLabel);
    const char* heading = Tr("Add-on packages");
    const ImVec2 heading_size = ImGui::CalcTextSize(heading);
    const float heading_y = std::floor(card_pos.y + (header_h - heading_size.y) * 0.5f + 0.5f);
    draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(card_pos.x + row_pad_x, heading_y),
                  trg::Col(theme.text), heading);
    ImGui::PopFont();

    const std::string count_text = std::to_string(view_.installed_count) + " " + Tr("installed");
    ImGui::PushFont(ui.fonts().regular, trg::layout::kTextHelp);
    const ImVec2 count_size = ImGui::CalcTextSize(count_text.c_str());
    const float count_x = card_pos.x + row_pad_x + heading_size.x + 12.0f * scale;
    const float count_y = std::floor(card_pos.y + (header_h - count_size.y) * 0.5f + 0.5f);
    draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(count_x, count_y), trg::Col(theme.dim),
                  count_text.c_str());
    ImGui::PopFont();

    // Secondary Remove all action inside the card header; hidden cleanly when zero DLCs are installed.
    if (view_.CanRemoveAll()) {
        const float remove_all_x = card_pos.x + list_w - row_pad_x - remove_all_w;
        const float remove_all_y = std::floor(card_pos.y + (header_h - remove_btn_h) * 0.5f + 0.5f);
        ImGui::SetCursorScreenPos(ImVec2(remove_all_x, remove_all_y));
        ImGui::BeginDisabled(running || pinned);
        ImGui::PushFont(ui.fonts().semibold, trg::layout::kTextHelp);
        if (SecondaryDestructiveButton("Remove all", theme, ImVec2(remove_all_w, remove_btn_h), scale) &&
            actions.remove_all) {
            confirm_kind_ = ConfirmKind::kAll;
            confirm_count_ = view_.installed_count + view_.unused_count;
            confirm_label_.clear();
            confirm_name_.clear();
            open_confirm_ = true;
        }
        ImGui::PopFont();
        ImGui::EndDisabled();
    }

    const float rows_y0 = card_pos.y + header_h;
    draw->AddLine(ImVec2(card_pos.x + border_px, rows_y0), ImVec2(card_pos.x + list_w - border_px, rows_y0),
                  trg::Col(theme.border_panel, 0.70f), border_px);

    const ImU32 alt_fill = trg::Col(ImVec4(theme.frame.x, theme.frame.y, theme.frame.z, 0.14f));
    const ImU32 hover_fill = trg::Col(ImVec4(theme.frame_hot.x, theme.frame_hot.y, theme.frame_hot.z, 0.42f));
    const ImU32 row_divider = trg::Col(theme.border_row, 0.48f);
    const ImU32 group_divider = trg::Col(theme.border_panel, 0.85f);
    const bool remove_disabled = running || pinned;

    for (size_t i = 0; i < view_.rows.size(); ++i) {
        const DlcRowView& row = view_.rows[i];
        const float y0 = rows_y0 + row_h * static_cast<float>(i);
        const float y1 = y0 + row_h;
        const ImVec2 row_min(card_pos.x, y0);
        const ImVec2 row_max(card_pos.x + list_w, y1);

        const float remove_x0 = card_pos.x + list_w - row_pad_x - remove_btn_w;
        const float pill_x1 = remove_x0 - action_gap;
        const float pill_x0 = std::max(card_pos.x + row_pad_x, pill_x1 - pill_w);
        const float hit_w = row.CanRemove() ? std::max(1.0f, remove_x0 - card_pos.x - 4.0f * scale) : list_w;

        ImGui::SetCursorScreenPos(row_min);
        ImGui::PushID(static_cast<int>(i));
        ImGui::InvisibleButton("##dlc_row", ImVec2(hit_w, row_h));
        const bool row_hovered = ImGui::IsItemHovered();

        const ImDrawFlags row_corners =
            (i + 1 == view_.rows.size()) ? ImDrawFlags_RoundCornersBottom : ImDrawFlags_RoundCornersNone;
        const bool any_hover = row_hovered || (!ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId) &&
                                               ImGui::IsMouseHoveringRect(row_min, row_max));
        if (any_hover) {
            draw->AddRectFilled(row_min, row_max, hover_fill, rounding, row_corners);
        } else if (i % 2 == 1) {
            draw->AddRectFilled(row_min, row_max, alt_fill, rounding, row_corners);
        }
        if (i > 0) {
            const bool group_boundary =
                view_.rows[i - 1].IsInstalledOnDisk() && !row.IsInstalledOnDisk();
            draw->AddLine(ImVec2(card_pos.x + border_px, y0), ImVec2(card_pos.x + list_w - border_px, y0),
                          group_boundary ? group_divider : row_divider, border_px);
        }

        const float name_clip_x = std::max(card_pos.x + row_pad_x, pill_x0 - 14.0f * scale);
        const float name_y = std::floor(y0 + (row_h - text_h) * 0.5f + 0.5f);
        const ImU32 name_col = row.IsInstalledOnDisk() ? trg::Col(theme.text) : trg::Col(theme.text, 0.78f);
        draw->PushClipRect(ImVec2(card_pos.x + row_pad_x, y0), ImVec2(name_clip_x, y1), true);
        draw->AddText(ImVec2(card_pos.x + row_pad_x, name_y), name_col, row.display_name.c_str());
        draw->PopClipRect();

        const PillStyle pill = PillStyleFor(row.state, theme);
        const float pill_y0 = std::floor(y0 + (row_h - pill_h) * 0.5f + 0.5f);
        const float pill_y1 = pill_y0 + pill_h;
        const float pill_radius = 6.0f * scale;
        draw->AddRectFilled(ImVec2(pill_x0, pill_y0), ImVec2(pill_x1, pill_y1), trg::Col(pill.fill), pill_radius);
        draw->AddRect(ImVec2(pill_x0, pill_y0), ImVec2(pill_x1, pill_y1), trg::Col(pill.border), pill_radius, 0,
                      border_px);

        const char* status_text = Tr(row.StateLabel());
        ImGui::PushFont(ui.fonts().semibold, trg::layout::kTextHelp);
        const ImVec2 status_size = ImGui::CalcTextSize(status_text);
        const float status_x = std::floor(pill_x0 + (pill_w - status_size.x) * 0.5f + 0.5f);
        const float status_y = std::floor(pill_y0 + (pill_h - status_size.y) * 0.5f + 0.5f);
        draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(status_x, status_y), trg::Col(pill.text),
                      status_text);
        ImGui::PopFont();

        if (row.CanRemove() && row.profile) {
            const float btn_y = std::floor(y0 + (row_h - remove_btn_h) * 0.5f + 0.5f);
            ImGui::SetCursorScreenPos(ImVec2(remove_x0, btn_y));
            ImGui::BeginDisabled(remove_disabled);
            ImGui::PushFont(ui.fonts().semibold, trg::layout::kTextHelp);
            if (SecondaryDestructiveButton("Remove", theme, ImVec2(remove_btn_w, remove_btn_h), scale) &&
                actions.remove_single) {
                confirm_kind_ = ConfirmKind::kSingle;
                confirm_label_ = row.profile->label;
                confirm_name_ = row.display_name;
                confirm_count_ = 1;
                open_confirm_ = true;
            }
            ImGui::PopFont();
            ImGui::EndDisabled();
        }
        ImGui::PopID();

        if (row_hovered && row.profile) {
            ImGui::BeginTooltip();
            ImGui::TextUnformatted(row.profile->friendly_name);
            ImGui::Text("CONTENT_ID: %s", row.profile->content_id);
            ImGui::Text("Label: %s", row.profile->label);
            ImGui::EndTooltip();
        }
    }

    draw->AddRect(card_pos, ImVec2(card_pos.x + list_w, card_pos.y + card_h), trg::Col(theme.border_panel, 0.72f),
                  rounding, 0, border_px);
    ImGui::SetCursorScreenPos(ImVec2(card_pos.x, card_pos.y + card_h + trg::layout::kItemGap * scale));
    ImGui::Dummy(ImVec2(0, 0));

    DrawConfirmModal(ui, actions);
}

void DlcPage::DrawConfirmModal(trg::Ui& ui, const Actions& actions) {
    if (confirm_kind_ == ConfirmKind::kNone) {
        return;
    }
    const char* popup_id = "##dlc_remove_confirm";
    if (open_confirm_) {
        ImGui::OpenPopup(popup_id);
        open_confirm_ = false;
    }
    const float scale = ui.scale();
    const trg::Theme& theme = ui.theme();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    // Re-center every frame so auto-resize and window resizing keep the modal visually centered.
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(320.0f * scale, 0.0f),
                                        ImVec2(std::min(520.0f * scale, vp->Size.x - 40.0f * scale), FLT_MAX));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(24.0f * scale, 20.0f * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10.0f * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, trg::layout::LineThickness(scale));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, theme.panel);
    ImGui::PushStyleColor(ImGuiCol_Border, theme.border_panel);
    const bool open = ImGui::BeginPopupModal(popup_id, nullptr,
                                             ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar |
                                                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                                                 ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
    if (!open) {
        confirm_kind_ = ConfirmKind::kNone;
        return;
    }

    const bool all = confirm_kind_ == ConfirmKind::kAll;
    const std::string prompt =
        all ? (confirm_count_ == 1
                   ? std::string(Tr("Remove 1 installed DLC package?"))
                   : std::string(Tr("Remove all ")) + std::to_string(confirm_count_) + " " +
                         Tr("installed DLC packages?"))
            : std::string(Tr("Remove ")) + confirm_name_ + "?";

    ImGui::PushFont(ui.fonts().bold, trg::layout::kTextSection);
    ImGui::TextUnformatted(Tr(all ? "Remove all DLC" : "Remove DLC"));
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, 6.0f * scale));

    ImGui::PushFont(ui.fonts().semibold, 0.0f);
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 460.0f * scale);
    ImGui::TextUnformatted(prompt.c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopFont();

    if (all) {
        ImGui::Dummy(ImVec2(0, 4.0f * scale));
        ui.Help("This does not affect saves or the installed game.");
    }
    ImGui::Dummy(ImVec2(0, 14.0f * scale));

    const float gap = 10.0f * scale;
    const float avail = ImGui::GetContentRegionAvail().x;
    const float btn_w = std::max(130.0f * scale, std::floor((avail - gap) * 0.5f));
    const ImVec2 btn_size(btn_w, 0.0f);
    const bool escape = ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    if (ImGui::Button(Tr("Cancel"), btn_size) || escape) {
        confirm_kind_ = ConfirmKind::kNone;
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine(0.0f, gap);
    const bool confirmed = DestructiveConfirmButton(all ? "Remove all" : "Remove", theme, btn_size);
    if (confirmed) {
        const ConfirmKind kind = confirm_kind_;
        const std::string label = confirm_label_;
        confirm_kind_ = ConfirmKind::kNone;
        ImGui::CloseCurrentPopup();
        if (kind == ConfirmKind::kAll && actions.remove_all) {
            actions.remove_all();
        } else if (kind == ConfirmKind::kSingle && actions.remove_single) {
            actions.remove_single(label);
        }
    }
    ImGui::EndPopup();
}

} // namespace aln
