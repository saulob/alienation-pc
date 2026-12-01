// The in-game cheat menu's model: what it lists and says, and when the game gets its input back. The Options menu's
// Cheats page shows the same rows. Logic only.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#include "aln_cheats.h"
#include "aln_menu_input.h"

namespace aln::cheats {

inline constexpr char kMenuTitle[] = "CHEATS";
inline constexpr char kMenuNote[] = "Not saved to the launcher";

// "F10 Close", with the key the player bound.
inline std::string CloseHint(const std::string& key) {
    return key + " Close";
}

enum class RowKind { Cheat, Action };

// A cheat row shows the cheat's value; an action row shows its verb and runs once per press.
struct MenuRow {
    RowKind kind;
    Cheat cheat;
    Action action;
    const char* label;
};

inline constexpr size_t kMenuRowCount = kCheatCount + kActionCount;

// The in-game menus' order; the launcher keeps kCheats order.
inline constexpr Cheat kMenuCheatOrder[] = {Cheat::InfiniteHealth, Cheat::InfiniteAmmo,     Cheat::InfiniteRush,
                                            Cheat::FastCooldowns,  Cheat::DamageMultiplier, Cheat::MovementSpeed,
                                            Cheat::NoClip,         Cheat::Stealth};
static_assert(std::size(kMenuCheatOrder) == kCheatCount);

// Every cheat in kMenuCheatOrder, each followed by the actions listed after it.
constexpr std::array<MenuRow, kMenuRowCount> MakeMenuRows() {
    std::array<MenuRow, kMenuRowCount> rows{};
    size_t next = 0;
    for (const Cheat cheat : kMenuCheatOrder) {
        const CheatInfo& info = Info(cheat);
        rows[next++] = {RowKind::Cheat, info.cheat, Action{}, info.label};
        for (const ActionInfo& action : kActions) {
            if (action.after == info.cheat) {
                rows[next++] = {RowKind::Action, Cheat{}, action.action, action.label};
            }
        }
    }
    return rows;
}

inline constexpr std::array<MenuRow, kMenuRowCount> kMenuRows = MakeMenuRows();

// The panel is kMenuWidthEm wide. It grows with the display's content scale, a step below it (kMenuScaleStep) and never
// under kMenuMinScale, and shrinks to fit kMenuMaxWidthShare of the screen down to the 1x floor.
inline constexpr float kMenuWidthEm = 21.0f;
inline constexpr float kMenuMaxScale = 3.0f;
inline constexpr float kMenuScaleStep = 0.75f;
inline constexpr float kMenuMinScale = 1.25f;
inline constexpr float kMenuMaxWidthShare = 0.45f;

constexpr float MenuScale(float display_scale, float screen_width, float em_pixels) {
    const float display = display_scale < 1.0f ? 1.0f : (display_scale > kMenuMaxScale ? kMenuMaxScale : display_scale);
    const float stepped = display * kMenuScaleStep;
    const float wanted = stepped < kMenuMinScale ? kMenuMinScale : stepped;
    const float fits = kMenuMaxWidthShare * screen_width / (kMenuWidthEm * em_pixels);
    return wanted < fits ? wanted : (fits > 1.0f ? fits : 1.0f);
}

// The scrollable rows only: each row is row_height tall, with item_spacing between them.
constexpr float MenuBodyHeight(size_t row_count, float row_height, float item_spacing) {
    return row_count == 0 ? 0.0f : row_count * row_height + (row_count - 1) * item_spacing;
}

// The row content can be up to a pixel shorter than the calculated height because ImGui truncates layout positions.
constexpr float kMenuScrollbarTolerance = 1.0f;

constexpr bool MenuNeedsScrollbar(float body_height, float child_height) {
    return body_height > child_height + kMenuScrollbarTolerance;
}

// The least scroll movement that keeps [row_top, row_bottom] inside [view_top, view_bottom]: negative scrolls the
// list up, positive scrolls it down, and zero leaves a row that is already fully visible alone.
constexpr float MenuScrollToShowRow(float row_top, float row_bottom, float view_top, float view_bottom) {
    if (row_top < view_top) {
        return row_top - view_top;
    }
    if (row_bottom > view_bottom) {
        return row_bottom - view_bottom;
    }
    return 0.0f;
}

constexpr float MenuClampScroll(float scroll, float max_scroll) {
    const float top = max_scroll > 0.0f ? max_scroll : 0.0f;
    return scroll < 0.0f ? 0.0f : (scroll > top ? top : scroll);
}

// The selected row of the F10 list and when the list scrolls to it. Only a controller or keyboard step brings the
// selection into view; the mouse wheel, the scrollbar and clicks leave the scroll where the user put it.
struct MenuList {
    int selected = 0;
    bool reveal = true;

    void Open() {
        selected = 0;
        reveal = true;
    }

    void Step(int step, int count) {
        selected = count <= 0 ? 0 : std::clamp(selected + step, 0, count - 1);
        reveal = true;
    }

    void Click(int row, int count) { selected = count <= 0 ? 0 : std::clamp(row, 0, count - 1); }

    void Clamp(int count) { selected = count <= 0 ? 0 : std::clamp(selected, 0, count - 1); }

    // Once per frame with the selected row's and the view's edges (same space as `scroll`): the scroll to keep.
    float Resolve(float scroll, float max_scroll, float row_top, float row_bottom, float view_top, float view_bottom) {
        if (!reveal) {
            return MenuClampScroll(scroll, max_scroll);
        }
        reveal = false;
        return MenuClampScroll(scroll + MenuScrollToShowRow(row_top, row_bottom, view_top, view_bottom), max_scroll);
    }
};

enum class MenuKeyAction { None, Open, Close, OnlineHint };

// A held key repeats; only the first press of it counts. `busy` is another menu or a game dialog on screen.
constexpr MenuKeyAction MenuKeyPress(bool repeat, bool online_locked, bool open, bool busy) {
    if (repeat) {
        return MenuKeyAction::None;
    }
    if (open) {
        return MenuKeyAction::Close;
    }
    if (online_locked) {
        return MenuKeyAction::OnlineHint;
    }
    return busy ? MenuKeyAction::None : MenuKeyAction::Open;
}

// A row acts only when this build has the cheat's hook and Online Play has not locked it. The Options menu's Cheats
// page asks the same question as the F10 menu.
constexpr bool RowUsable(Cheat cheat, bool online_locked, uint32_t supported) {
    return !online_locked && (supported & Bit(cheat)) != 0;
}

// The status of a row that cannot act. Online Play shows none: the page says why once.
constexpr const char* UnusableRowState(bool online_locked) {
    return online_locked ? nullptr : "Unavailable";
}

// The value column of a row, lit in the accent colour while the cheat is on.
struct RowText {
    const char* state;
    bool lit;
};

constexpr RowText RowView(Cheat cheat, int value, bool online_locked, uint32_t supported) {
    if (!RowUsable(cheat, online_locked, supported)) {
        return {UnusableRowState(online_locked), false};
    }
    return {Label(cheat, value), !IsOff(cheat, value)};
}

constexpr bool ActionUsable(Action action, bool online_locked, uint32_t supported) {
    return !online_locked && (supported & Bit(action)) != 0;
}

constexpr RowText ActionView(Action action, bool online_locked, uint32_t supported) {
    if (!ActionUsable(action, online_locked, supported)) {
        return {UnusableRowState(online_locked), false};
    }
    return {kActions[Index(action)].verb, true};
}

using menu::CloseGate;
using menu::InputReleased;
using menu::kReleaseTimeoutSeconds;

} // namespace aln::cheats
