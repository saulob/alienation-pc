#include "rankings_page.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <span>
#include <string>
#include <vector>

#include "imgui.h"
#include "localization/ui_text.h"
#include "net/countries.h"
#include "online_settings.h"
#include "online_view.h"
#include "page_margin.h"

namespace aln {

using namespace rankings;

namespace {

constexpr char kOfflineText[] =
    "Rankings are read from the online service. Turn Online play on to browse them: while it is off, nothing is sent and "
    "no account is registered.";
constexpr char kSharingOffText[] =
    "Share statistics is off. Other players cannot see your name, country, armor or level, and your missions and scores "
    "are saved but not ranked: your entries are hidden from every board. They come back when you turn it on again. "
    "Nothing is deleted.";
constexpr char kUnxOffText[] = "The original online services are off (Online settings): the game does not send results.";
constexpr char kInvasionText[] =
    "Invasion (player versus player) gameplay is not available in Alienation PC yet. Results will appear here "
    "automatically once it is restored.";
constexpr char kLeagueNote[] =
    "The online service decides promotion and relegation when the round ends. Promotion rewards (XP multiplier and "
    "bullet colours) are applied by the game itself; the launcher shows none.";
constexpr char kCleanPlayHelp[] =
    "Only verified characters that share statistics are ranked. A cheat or an editor touching a character keeps its "
    "results off every board.";

const ImVec4 kGold(0.98f, 0.79f, 0.30f, 1.0f);
const ImVec4 kSilver(0.80f, 0.83f, 0.88f, 1.0f);
const ImVec4 kBronze(0.84f, 0.55f, 0.32f, 1.0f);
const ImVec4 kRed(0.93f, 0.33f, 0.31f, 1.0f);
const ImVec4 kGrey(0.62f, 0.64f, 0.68f, 1.0f);

constexpr float kBodySize = trg::layout::kTextBody + 1.0f;
constexpr float kHelpSize = trg::layout::kTextHelp + 1.0f;
constexpr float kLabelSize = trg::layout::kTextLabel + 1.0f;
constexpr double kNotRankedSeconds = 4.0;

constexpr ImGuiTableFlags kTableFlags =
    ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg | ImGuiTableFlags_PadOuterX | ImGuiTableFlags_NoSavedSettings;

ImVec4 Mix(const ImVec4& from, const ImVec4& to, float amount) {
    return ImVec4(from.x + (to.x - from.x) * amount, from.y + (to.y - from.y) * amount, from.z + (to.z - from.z) * amount, 1.0f);
}
ImVec4 Panel(const trg::Theme& t) { return ImVec4(t.panel.x, t.panel.y, t.panel.z, 0.96f); }
ImVec4 Accent(const trg::Theme& t, float alpha) { return ImVec4(t.accent.x, t.accent.y, t.accent.z, alpha); }
ImVec4 MedalColor(Medal medal) { return medal == Medal::kGold ? kGold : medal == Medal::kSilver ? kSilver : kBronze; }

ImVec4 ToneColor(const trg::Theme& t, IntegrityTone tone) {
    switch (tone) {
    case IntegrityTone::kClean: return t.good_dot;
    case IntegrityTone::kIneligible: return kRed;
    case IntegrityTone::kUnknown: break;
    }
    return kGrey;
}

void BeginCard(const char* id, const ImVec4& background, const ImVec4& border, float border_width) {
    const float s = ImGui::GetFontSize() / trg::layout::kTextBody;
    ImGui::PushID(id);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10.0f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, border_width * s);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f * s, 10.0f * s));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, background);
    ImGui::PushStyleColor(ImGuiCol_Border, border);
    ImGui::BeginChild("##card", ImVec2(-FLT_MIN, 0.0f),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_AutoResizeY |
                          ImGuiChildFlags_NavFlattened);
}

void EndCard() {
    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
    ImGui::PopID();
}

// The accent card of the page's notices: a title, an optional line and one accent button; true when pressed.
bool AttentionCard(trg::Ui& ui, const char* id, const char* title, const char* text, const char* button) {
    const trg::Theme& t = ui.theme();
    BeginCard(id, Panel(t), Accent(t, 0.85f), 1.5f);
    ImGui::PushFont(ui.fonts().semibold, 0.0f);
    ImGui::TextWrapped("%s", Tr(title));
    ImGui::PopFont();
    if (text && *text) {
        ImGui::PushStyleColor(ImGuiCol_Text, t.dim);
        ImGui::TextWrapped("%s", Tr(text));
        ImGui::PopStyleColor();
    }
    bool pressed = false;
    if (button) {
        ImGui::Dummy(ImVec2(0, 2.0f * ui.scale()));
        pressed = ui.AccentButton(Tr(button), ImVec2(0, 0));
    }
    EndCard();
    ui.Spacer(4);
    return pressed;
}

void NoteCard(trg::Ui& ui, const char* id, const char* text) {
    const trg::Theme& t = ui.theme();
    BeginCard(id, Panel(t), t.border_panel, 1.0f);
    ImGui::PushFont(nullptr, kHelpSize);
    ImGui::PushStyleColor(ImGuiCol_Text, t.dim);
    ImGui::TextWrapped("%s", Tr(text));
    ImGui::PopStyleColor();
    ImGui::PopFont();
    EndCard();
    ui.Spacer(4);
}

void Dim(const trg::Ui& ui, const std::string& text) {
    ImGui::PushFont(nullptr, kHelpSize);
    ImGui::PushStyleColor(ImGuiCol_Text, ui.theme().dim);
    ImGui::TextWrapped("%s", text.c_str());
    ImGui::PopStyleColor();
    ImGui::PopFont();
}

void Title(const trg::Ui& ui, const char* text) {
    ImGui::PushFont(ui.fonts().semibold, kLabelSize);
    ImGui::TextUnformatted(Tr(text));
    ImGui::PopFont();
}

void Star(ImDrawList* draw, ImVec2 center, float radius, ImU32 color) {
    ImVec2 points[10];
    for (int i = 0; i < 10; ++i) {
        const float r = i % 2 ? radius * 0.45f : radius;
        const float a = -1.5707963f + float(i) * 0.6283185f;
        points[i] = ImVec2(center.x + std::cos(a) * r, center.y + std::sin(a) * r);
    }
    draw->AddConcavePolyFilled(points, 10, color);
}

void Shield(ImDrawList* draw, ImVec2 at, float size, ImU32 color) {
    const float w = size * 0.78f, x = at.x + (size - w) * 0.5f, y = at.y + size * 0.06f, h = size * 0.88f;
    const ImVec2 points[] = {{x, y + h * 0.16f}, {x + w * 0.5f, y}, {x + w, y + h * 0.16f},
                             {x + w, y + h * 0.48f}, {x + w * 0.5f, y + h}, {x, y + h * 0.48f}};
    draw->AddConvexPolyFilled(points, 6, color);
}

// The coin of a ranking medal: its colour and its place as a numeral in dark ink.
void DrawMedal(ImVec2 at, float size, Medal medal) {
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImU32 ink = IM_COL32(30, 26, 20, 255);
    const ImVec2 center(at.x + size * 0.5f, at.y + size * 0.5f);
    draw->AddCircleFilled(center, size * 0.46f, trg::Col(MedalColor(medal)), 24);
    draw->AddCircle(center, size * 0.36f, IM_COL32(30, 26, 20, 90), 24, std::max(1.0f, size * 0.05f));
    const char text[2] = {char('0' + (medal == Medal::kGold ? 1 : medal == Medal::kSilver ? 2 : 3)), 0};
    const ImVec2 extent = ImGui::CalcTextSize(text);
    draw->AddText(ImVec2(center.x - extent.x * 0.5f, center.y - extent.y * 0.5f), ink, text);
}

enum class Icon { kNone, kGlobe, kTrophy, kClock, kGroup, kShield, kStar };

struct MarkShape {
    enum class Kind { kDisc, kRect, kLine, kRing } kind;
    float v[5];
};
using Kind = MarkShape::Kind;
constexpr MarkShape kGlobeMark[] = {{Kind::kRing, {0.5f, 0.5f, 0.38f, 0.09f}}, {Kind::kLine, {0.12f, 0.5f, 0.88f, 0.5f, 0.07f}},
                                    {Kind::kLine, {0.5f, 0.12f, 0.5f, 0.88f, 0.07f}}, {Kind::kRing, {0.5f, 0.5f, 0.17f, 0.07f}}};
constexpr MarkShape kTrophyMark[] = {{Kind::kRect, {0.24f, 0.08f, 0.52f, 0.40f}}, {Kind::kDisc, {0.50f, 0.48f, 0.26f}},
                                     {Kind::kRing, {0.22f, 0.26f, 0.12f, 0.06f}}, {Kind::kRing, {0.78f, 0.26f, 0.12f, 0.06f}},
                                     {Kind::kRect, {0.44f, 0.70f, 0.12f, 0.12f}}, {Kind::kRect, {0.28f, 0.84f, 0.44f, 0.10f}}};
constexpr MarkShape kClockMark[] = {{Kind::kRing, {0.50f, 0.50f, 0.38f, 0.09f}}, {Kind::kLine, {0.50f, 0.50f, 0.50f, 0.26f, 0.08f}},
                                    {Kind::kLine, {0.50f, 0.50f, 0.68f, 0.60f, 0.08f}}, {Kind::kDisc, {0.50f, 0.50f, 0.05f}}};
constexpr MarkShape kGroupMark[] = {{Kind::kDisc, {0.18f, 0.40f, 0.10f}}, {Kind::kRect, {0.04f, 0.56f, 0.26f, 0.26f}},
                                    {Kind::kDisc, {0.82f, 0.40f, 0.10f}}, {Kind::kRect, {0.70f, 0.56f, 0.26f, 0.26f}},
                                    {Kind::kDisc, {0.50f, 0.30f, 0.14f}}, {Kind::kRect, {0.30f, 0.50f, 0.40f, 0.34f}}};

void DrawIcon(ImDrawList* draw, ImVec2 at, float size, Icon icon, ImU32 color) {
    const auto point = [&](float x, float y) { return ImVec2(at.x + x * size, at.y + y * size); };
    if (icon == Icon::kShield) {
        Shield(draw, at, size, color);
        return;
    }
    if (icon == Icon::kStar) {
        Star(draw, point(0.5f, 0.54f), size * 0.5f, color);
        return;
    }
    std::span<const MarkShape> shapes;
    switch (icon) {
    case Icon::kGlobe: shapes = kGlobeMark; break;
    case Icon::kTrophy: shapes = kTrophyMark; break;
    case Icon::kClock: shapes = kClockMark; break;
    case Icon::kGroup: shapes = kGroupMark; break;
    default: return;
    }
    for (const MarkShape& shape : shapes) {
        const float* v = shape.v;
        switch (shape.kind) {
        case Kind::kDisc: draw->AddCircleFilled(point(v[0], v[1]), v[2] * size, color, 20); break;
        case Kind::kRect: draw->AddRectFilled(point(v[0], v[1]), point(v[0] + v[2], v[1] + v[3]), color, size * 0.08f); break;
        case Kind::kLine: draw->AddLine(point(v[0], v[1]), point(v[2], v[3]), color, std::max(1.0f, v[4] * size)); break;
        case Kind::kRing: draw->AddCircle(point(v[0], v[1]), v[2] * size, color, 24, std::max(1.0f, v[3] * size)); break;
        }
    }
}

enum class Tone { kNone, kGood, kBad, kGold };

struct StatCard {
    std::string label, value;
    Icon icon = Icon::kNone;
    Tone tone = Tone::kNone;
    const char* tooltip = nullptr;
};

ImVec4 ToneTint(const trg::Theme& t, Tone tone) {
    switch (tone) {
    case Tone::kGood: return t.good_dot;
    case Tone::kBad: return kRed;
    case Tone::kGold: return kGold;
    case Tone::kNone: break;
    }
    return t.accent;
}

// Summary cards in one row, two per row when the page is narrow; an unknown value never takes the tone.
void DrawCards(trg::Ui& ui, const std::vector<StatCard>& cards, int columns) {
    if (cards.empty()) return;
    const trg::Theme& t = ui.theme();
    const float s = ui.scale();
    const float width = ImGui::GetContentRegionAvail().x;
    columns = std::min(CardColumns(width, s, columns), int(cards.size()));
    const float gap = 6.0f * s, pad = 7.0f * s;
    const float card_w = (width - gap * float(columns - 1)) / float(columns);
    ImGui::PushFont(ui.fonts().bold, kLabelSize + 2.0f);
    ImFont* number_font = ImGui::GetFont();
    const float number_h = ImGui::GetFontSize();
    ImGui::PopFont();
    ImGui::PushFont(ui.fonts().regular, kHelpSize);
    ImFont* label_font = ImGui::GetFont();
    const float label_h = ImGui::GetFontSize();
    ImGui::PopFont();
    const float card_h = std::round(pad * 2 + number_h + 2.0f * s + label_h);
    const float mark = std::round(number_h * 0.72f);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const int count = int(cards.size());
    for (int i = 0; i < count; ++i) {
        const ImVec2 min(std::floor(origin.x + float(i % columns) * (card_w + gap)), std::floor(origin.y + float(i / columns) * (card_h + gap)));
        const ImVec2 max(std::floor(min.x + card_w), min.y + card_h);
        const StatCard& card = cards[size_t(i)];
        const bool known = card.value != "--" && card.value != "...";
        const Tone tone = known ? card.tone : Tone::kNone;
        const ImVec4 tint = ToneTint(t, tone);
        const ImVec4 fill = tone == Tone::kNone ? Panel(t) : Mix(Panel(t), tint, 0.14f);
        draw->AddRectFilled(min, max, tone == Tone::kNone ? trg::Col(t.border_panel) : trg::Col(tint, 0.6f), 7.0f * s);
        draw->AddRectFilled(ImVec2(min.x + 1, min.y + 1), ImVec2(max.x - 1, max.y - 1), trg::Col(fill), 7.0f * s);
        draw->PushClipRect(min, max, true);
        float value_x = pad;
        if (card.icon != Icon::kNone) {
            DrawIcon(draw, ImVec2(min.x + pad, std::round(min.y + pad + (number_h - mark) * 0.5f)), mark, card.icon,
                     trg::Col(tone == Tone::kNone ? t.dim : tint));
            value_x = pad + mark + std::round(6.0f * s);
        }
        draw->AddText(number_font, number_h, ImVec2(min.x + value_x, min.y + pad), trg::Col(known ? tint : t.dim), card.value.c_str());
        draw->AddText(label_font, label_h, ImVec2(min.x + pad, min.y + pad + number_h + 2.0f * s), trg::Col(t.text, 0.72f),
                      Tr(card.label.c_str()));
        draw->PopClipRect();
        if (card.tooltip && ImGui::IsMouseHoveringRect(min, max) && ImGui::IsWindowHovered()) ImGui::SetTooltip("%s", Tr(card.tooltip));
    }
    const int rows = (count + columns - 1) / columns;
    ImGui::Dummy(ImVec2(width, float(rows) * card_h + float(rows - 1) * gap));
    ui.Spacer(2);
}

// Filters side by side at one height, wrapping to a new line only when the next one does not fit.
class FlowRow {
public:
    FlowRow(float avail, float gap) : avail_(avail), gap_(gap) {}
    void Item(float width) {
        width = std::min(width, avail_);
        if (!first_ && used_ + gap_ + width <= avail_ + 0.5f) {
            ImGui::SameLine(0.0f, gap_);
            used_ += gap_ + width;
        } else {
            used_ = width;
        }
        first_ = false;
        ImGui::SetNextItemWidth(width);
    }

private:
    float avail_, gap_, used_ = 0;
    bool first_ = true;
};

template <typename Label>
bool PickIndex(const char* id, const char* tooltip, int count, Label label, int& index) {
    bool changed = false;
    index = std::clamp(index, 0, count - 1);
    if (ImGui::BeginCombo(id, Tr(label(index)), ImGuiComboFlags_HeightLarge)) {
        for (int i = 0; i < count; ++i) {
            const bool selected = i == index;
            if (ImGui::Selectable(Tr(label(i)), selected)) {
                changed = i != index;
                index = i;
            }
            if (selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", Tr(tooltip));
    return changed;
}

void PushTable(const trg::Theme& t) {
    ImGui::PushStyleColor(ImGuiCol_TableHeaderBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_TableRowBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_TableRowBgAlt, ImVec4(t.text.x, t.text.y, t.text.z, 0.035f));
    const float s = ImGui::GetFontSize() / trg::layout::kTextBody;
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(7.0f * s, 4.0f * s));
}

void PopTable() {
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(3);
}

void RightAligned(const std::string& text, const ImVec4& color) {
    const float width = ImGui::CalcTextSize(text.c_str()).x;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - width));
    ImGui::TextColored(color, "%s", text.c_str());
}

void SetupColumns(std::initializer_list<float> widths) {
    for (const float width : widths) {
        ImGui::TableSetupColumn("", width > 0 ? ImGuiTableColumnFlags_WidthFixed : ImGuiTableColumnFlags_WidthStretch, width);
    }
}

struct HeaderCell {
    const char* label;
    bool right;
};

void HeaderRow(trg::Ui& ui, std::initializer_list<HeaderCell> cells) {
    ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
    ImGui::PushFont(ui.fonts().semibold, kHelpSize);
    for (const HeaderCell& cell : cells) {
        ImGui::TableNextColumn();
        if (cell.right) RightAligned(Tr(cell.label), ui.theme().dim);
        else ImGui::TextColored(ui.theme().dim, "%s", Tr(cell.label));
    }
    ImGui::PopFont();
}

// One row of a ranking table: cells centred on a common height whatever their content.
struct RowLayout {
    float scale, medal, row_height, inner, top = 0.0f;
    explicit RowLayout(float s) : scale(s) {
        medal = std::round(22.0f * s);
        const float text_row = ImGui::GetTextLineHeight() + ImGui::GetStyle().CellPadding.y * 2.0f + 2.0f * s;
        row_height = std::round(std::max(text_row, medal + 4.0f * s));
        inner = row_height - ImGui::GetStyle().CellPadding.y * 2.0f;
    }
    void Next() {
        ImGui::TableNextColumn();
        top = ImGui::GetCursorPosY();
    }
    void Center(float height) { ImGui::SetCursorPosY(top + std::floor((inner - height) * 0.5f)); }
    void CenterText() { Center(ImGui::GetTextLineHeight()); }
    void Row(bool own, const trg::Theme& t) const {
        ImGui::TableNextRow(ImGuiTableRowFlags_None, row_height);
        if (own) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, trg::Col(Accent(t, 0.10f)));
    }
};

void RankCell(RowLayout& row, int rank, bool own, const trg::Theme& t) {
    row.Next();
    const Medal medal = MedalOf(rank);
    if (medal != Medal::kNone) {
        row.Center(row.medal);
        DrawMedal(ImGui::GetCursorScreenPos(), row.medal, medal);
        ImGui::Dummy(ImVec2(row.medal, row.medal));
        return;
    }
    row.CenterText();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (row.medal - ImGui::CalcTextSize("00").x) * 0.5f));
    ImGui::TextColored(own ? t.accent : t.dim, "%d", rank);
}

std::string FitText(const std::string& text, float width) {
    if (ImGui::CalcTextSize(text.c_str()).x <= width) return text;
    for (size_t chars = std::min<size_t>(text.size(), 40); chars > 4; --chars) {
        const std::string cut = Ellipsize(text, chars);
        if (ImGui::CalcTextSize(cut.c_str()).x <= width) return cut;
    }
    return Ellipsize(text, 4);
}

void CodeBadge(trg::Ui& ui, const std::string& code) {
    const trg::Theme& t = ui.theme();
    const float s = ui.scale();
    std::string label = code.empty() ? "--" : code;
    for (char& c : label) c = char(std::toupper(static_cast<unsigned char>(c)));
    const ImVec2 text = ImGui::CalcTextSize(label.c_str());
    const ImVec2 pad(6.0f * s, 1.0f * s);
    const ImVec2 min = ImGui::GetCursorScreenPos();
    const ImVec2 size(text.x + pad.x * 2.0f, text.y + pad.y * 2.0f);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(min, ImVec2(min.x + size.x, min.y + size.y), trg::Col(t.frame), 4.0f * s);
    draw->AddText(ImVec2(min.x + pad.x, min.y + pad.y), trg::Col(t.dim), label.c_str());
    ImGui::Dummy(size);
}

ImVec2 FlagSize(float line) {
    const float height = std::round(line * 0.9f);
    return ImVec2(std::round(height * 4.0f / 3.0f), height);
}

void DrawFlag(trg::Ui& ui, const RankingsHooks& hooks, const std::string& code, float line) {
    const ImVec2 size = FlagSize(line);
    const ImTextureID texture = hooks.flag && !code.empty() ? hooks.flag(code, int(size.y + 0.5f)) : ImTextureID{};
    if (texture == ImTextureID{}) {
        CodeBadge(ui, code);
        return;
    }
    ImGui::Image(ImTextureRef(texture), size);
}

void FlagCell(RowLayout& row, trg::Ui& ui, const RankingsHooks& hooks, const std::string& code) {
    row.Next();
    row.Center(FlagSize(ImGui::GetTextLineHeight()).y);
    DrawFlag(ui, hooks, code, ImGui::GetTextLineHeight());
}

// The name with the star of the player's own row, bold for the medals and the player.
void NameCell(RowLayout& row, trg::Ui& ui, const std::string& name, bool own, bool medal) {
    const trg::Theme& t = ui.theme();
    const float s = row.scale;
    row.Next();
    float available = ImGui::GetContentRegionAvail().x;
    if (own) {
        const float star = std::round(12.0f * s);
        row.Center(star);
        const ImVec2 at = ImGui::GetCursorScreenPos();
        Star(ImGui::GetWindowDrawList(), ImVec2(at.x + star * 0.5f, at.y + star * 0.5f), star * 0.5f, trg::Col(t.accent));
        ImGui::Dummy(ImVec2(star, star));
        ImGui::SameLine(0.0f, 4.0f * s);
        available -= star + 4.0f * s;
    }
    const std::string full = name.empty() ? std::string("Player") : name;
    ImGui::PushFont(own || medal ? ui.fonts().semibold : nullptr, 0.0f);
    const std::string shown = FitText(full, std::max(available, 24.0f * s));
    row.CenterText();
    ImGui::TextColored(own ? t.accent : t.text, "%s", shown.c_str());
    ImGui::PopFont();
    if (shown != full && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", full.c_str());
}

std::string RankText(int rank) { return "#" + std::to_string(rank); }

} // namespace

RankingsPage::RankingsPage(RankingsHooks hooks) : hooks_(std::move(hooks)) {}

RankingsPage::~RankingsPage() = default;

const OnlineClient::State* RankingsPage::LinkState() const {
    if (hooks_.state) return hooks_.state();
    OnlineClient* client = hooks_.client ? hooks_.client() : nullptr;
    return client ? &client->state() : nullptr;
}

RankingsPage::Access RankingsPage::AccessNow(bool online_on) const {
    if (!online_on) return Access::kOnlineOff;
    const OnlineClient::State* state = LinkState();
    if (!state) return Access::kConnecting;
    switch (state->link) {
    case OnlineLink::kUnreachable: return Access::kUnreachable;
    case OnlineLink::kUp: return state->unx_version >= 1 ? Access::kReady : Access::kUnsupported;
    default: return Access::kConnecting;
    }
}

void RankingsPage::Want(const std::string& key, const char* op, net::Json body) {
    wanted_.push_back({key, op, std::move(body)});
}

// One request in flight: the first wanted key that is due goes, in the order the visible tab asked for them.
void RankingsPage::SendWanted(double now) {
    std::vector<Wanted> wanted;
    wanted.swap(wanted_);
    cache_->Expire(now);
    OnlineClient* client = hooks_.client ? hooks_.client() : nullptr;
    if (!client || cache_->Busy()) return;
    for (Wanted& w : wanted) {
        if (!cache_->Due(w.key, now)) continue;
        const std::weak_ptr<AnswerCache> cache = cache_;
        const uint64_t generation = cache_->generation();
        const std::string key = w.key;
        const std::string op = w.op;
        if (client->Call(w.op, std::move(w.body), [cache, generation, key, op](const net::LobbyMessage& message) {
                const std::shared_ptr<AnswerCache> answers = cache.lock();
                if (!answers || answers->generation() != generation) return;
                const double at = ImGui::GetTime();
                if (op == kUnxOp) {
                    const UnxReply reply = ClassifyUnx(message.code, message.body);
                    if (reply.ok) {
                        answers->Answer(key, message.body, at);
                        return;
                    }
                    std::printf("Rankings: %s answered %s\n", key.c_str(), reply.code.c_str());
                    answers->Fail(key, reply.code, at, reply.retry_ms);
                    return;
                }
                if (message.code == "ok") {
                    answers->Answer(key, message.body, at);
                    return;
                }
                std::printf("Rankings: %s answered %s\n", op.c_str(), message.code.c_str());
                answers->Fail(key, message.code, at, message.body["retry_ms"].as_int());
            })) {
            cache_->Begin(key, now);
        }
        return;
    }
}

bool RankingsPage::Failed(const std::string& key) const {
    const AnswerCache::Entry* entry = cache_->Find(key);
    return entry && !entry->body && !entry->error.empty();
}

// The answer for `key`, or null after saying why there is none.
const net::Json* RankingsPage::Answer(trg::Ui& ui, const std::string& key, double now) {
    (void)now;
    const AnswerCache::Entry* entry = cache_->Find(key);
    if (entry && entry->body) {
        if (!entry->error.empty()) {
            ImGui::PushFont(nullptr, kHelpSize);
            ImGui::TextColored(ui.theme().warn_dot, "%s", Tr("Could not refresh; showing the last answer."));
            ImGui::PopFont();
        }
        return &*entry->body;
    }
    ui.Spacer(8);
    if (!entry || entry->loading || entry->error.empty()) {
        Dim(ui, Tr("Loading..."));
        return nullptr;
    }
    const auto problem = [&](const char* title, const char* text) {
        ImGui::PushFont(ui.fonts().semibold, kLabelSize);
        ImGui::TextColored(ui.theme().warn_dot, "%s", Tr(title));
        ImGui::PopFont();
        Dim(ui, Tr(text));
    };
    switch (entry->failure) {
    case AnswerCache::Failure::kRefused:
    case AnswerCache::Failure::kUnsupported:
        problem("Not available", "This online service does not offer this ranking yet.");
        break;
    case AnswerCache::Failure::kLimited:
        problem("Too many requests", "The online service asked for a short pause. Trying again...");
        break;
    default:
        problem("Could not load", "The online service did not answer. Check your connection and try again.");
        if (ImGui::Button(Tr("Try again"))) cache_->Retry(key);
        break;
    }
    return nullptr;
}

void RankingsPage::DrawInvalid(trg::Ui& ui) {
    ui.Spacer(8);
    Title(ui, "Unexpected answer");
    Dim(ui, Tr("The online service sent an answer this launcher does not understand. Try again later."));
}

const Standing* RankingsPage::OwnStanding() const { return standing_ ? &*standing_ : nullptr; }

std::string RankingsPage::CountryName(const std::string& code) const {
    for (const net::Country& country : net::map_countries())
        if (code == country.code) return country.name;
    std::string upper = code;
    for (char& c : upper) c = char(std::toupper(static_cast<unsigned char>(c)));
    return upper;
}

std::string RankingsPage::OwnCountry() const {
    const OnlineClient::State* state = LinkState();
    return state ? state->profile_country : std::string();
}

std::string RankingsPage::Build() const { return hooks_.build ? hooks_.build() : std::string(); }

void RankingsPage::ReadAnswers(double now) {
    const auto result_of = [&](const char* key) -> const net::Json* {
        const AnswerCache::Entry* entry = cache_->Find(key);
        return entry && entry->body ? UnxResult(*entry->body) : nullptr;
    };
    const AnswerCache::Entry* me = cache_->Find(kMeKey);
    standing_ = me && me->body ? ParseStanding(*me->body) : std::nullopt;
    const net::Json* country = result_of(kCountryKey);
    country_ = country ? ParseCountryReport(*country) : std::nullopt;
    const net::Json* league = result_of(kLeagueKey);
    league_state_ = league ? ParseLeague(*league) : std::nullopt;
    league_view_ = {};
    if (!league_state_ || !league_state_->current) return;
    league_view_.league = &*league_state_->current;
    if (const OnlineClient::State* state = LinkState()) {
        league_view_.clock.server_ms = state->server_time_ms;
        league_view_.clock.local_s = state->server_time_local;
        league_view_.clock.known = league_view_.clock.server_ms > 0;
    }
    league_view_.remaining_ms = RemainingMs(league_view_.league->ends_ms, league_view_.clock, now);
    if (league_view_.clock.known && league_view_.remaining_ms <= 0 && now - league_refreshed_at_ >= 15.0) {
        league_refreshed_at_ = now;
        cache_->MarkStale(kLeagueKey);
    }
    if (const Standing* standing = OwnStanding(); standing && standing->player_id != 0) {
        for (const LeagueMember& member : league_view_.league->members)
            if (member.id == standing->player_id) league_view_.own = &member;
    }
}

void RankingsPage::Draw(trg::Ui& ui) {
    const double now = ImGui::GetTime();
    const int frame = ImGui::GetFrameCount();
    const bool reopened = frame > last_frame_ + 1;
    last_frame_ = frame;

    const bool online_on = ResolveOnlinePlay(ui.settings().GetBool(kOnlineEnabledKey, false)).on;
    const Access access = AccessNow(online_on);
    if (access == Access::kOnlineOff || access == Access::kUnreachable) {
        cache_->Clear();
    } else if (reopened) {
        cache_->Refresh(now);
    }
    const bool sharing_now = ui.settings().GetBool(kUnxStatisticsKey, true);
    if (online_on && sharing_seen_ && *sharing_seen_ != sharing_now) cache_->Refresh(now);
    sharing_seen_ = sharing_now;
    ReadAnswers(now);

    KeepClearOfScrollbar(std::floor(trg::layout::kContentPadding * ui.scale()));
    ImGui::PushFont(nullptr, kBodySize);
    DrawBanner(ui, online_on);
    DrawTop(ui, access);
    DrawTabs(ui, access, now);
    if (!DrawGate(ui, access)) {
        switch (tab_) {
        case Tab::kCountry: DrawCountry(ui, now); break;
        case Tab::kArkShip: DrawBoardTab(ui, false, now); break;
        case Tab::kInvasion: DrawBoardTab(ui, true, now); break;
        case Tab::kLeagues: DrawLeagues(ui, now); break;
        case Tab::kMyRecords: DrawMyRecords(ui, now); break;
        }
    }
    if (access == Access::kReady) {
        Want(kCountryKey, kUnxOp, UnxBody("countryStatsReport"));
        Want(kLeagueKey, kUnxOp, UnxBody("getCurrentLeagueGroupData"));
        Want(kMeKey, kMeOp, net::Json::Object());
        SendWanted(now);
    } else {
        wanted_.clear();
    }
    ImGui::PopFont();
    ui.EndRows();
}

void RankingsPage::DrawBanner(trg::Ui& ui, bool online_on) {
    if (!online_on) return;
    trg::SettingsStore& settings = ui.settings();
    const bool sharing = settings.GetBool(kUnxStatisticsKey, true);
    const bool unx = settings.GetBool(kUnxEnabledKey, true);
    if (sharing && unx) return;
    const bool open = AttentionCard(ui, "rankings-notice", !unx ? "Original online services are off" : "Share statistics is off",
                                    !unx ? kUnxOffText : kSharingOffText, hooks_.open_online_page ? "Open Online settings" : nullptr);
    if (open) hooks_.open_online_page();
}

// The four counters above the tabs, each from an answer the page already holds; one that is unknown or failed is left out,
// never shown as zero. The Leagues tab shows its own round instead of repeating them.
void RankingsPage::DrawTop(trg::Ui& ui, Access access) {
    if (access != Access::kReady) return;
    std::vector<StatCard> cards;
    const std::string build = Build();
    const auto loading = [&](const char* key) {
        const AnswerCache::Entry* entry = cache_->Find(key);
        return !entry || (!entry->body && entry->loading) || (!entry->body && entry->error.empty());
    };
    if (tab_ == Tab::kLeagues) {
        if (league_view_.league) {
            const LeagueView& v = league_view_;
            cards.push_back({"Current League", TierTitle(v.league->tier, build), Icon::kTrophy, Tone::kNone});
            if (v.own) {
                cards.push_back({"Your Rank", RankText(v.own->rank) + " of " + std::to_string(v.league->members.size()), Icon::kStar});
                cards.push_back({"Round Ends", v.clock.known ? FormatRemaining(v.remaining_ms) : std::string("--"), Icon::kClock});
                const Zone zone = v.own->zone;
                cards.push_back({"Status", Tr(ZoneLabel(zone)), Icon::kShield,
                                 zone == Zone::kPromote ? Tone::kGood : zone == Zone::kDemote ? Tone::kBad : Tone::kNone});
            } else {
                cards.push_back({"Round Ends", v.clock.known ? FormatRemaining(v.remaining_ms) : std::string("--"), Icon::kClock});
            }
        } else if (league_state_) {
            cards.push_back({"Current League", "None", Icon::kTrophy});
        } else if (loading(kLeagueKey)) {
            cards.push_back({"Current League", "...", Icon::kTrophy});
        }
        DrawCards(ui, cards, 4);
        return;
    }
    const std::string mine = OwnCountry();
    if (country_) {
        cards.push_back({"Ranked Countries", FormatNumber(int64_t(country_->rows.size())), Icon::kGlobe});
        if (!mine.empty()) {
            const CountryRow* row = country_->Find(mine);
            cards.push_back({"Country Rank", row ? RankText(row->rank) : std::string("--"), Icon::kStar,
                             row && row->rank <= 3 ? Tone::kGold : Tone::kNone, "Your country's place by average XP."});
        }
    } else if (loading(kCountryKey)) {
        cards.push_back({"Ranked Countries", "...", Icon::kGlobe});
    }
    if (league_view_.league) {
        cards.push_back({"Current League", TierTitle(league_view_.league->tier, build), Icon::kTrophy});
        if (league_view_.own) {
            cards.push_back({"League Rank", RankText(league_view_.own->rank) + " of " + std::to_string(league_view_.league->members.size()),
                             Icon::kGroup});
        }
    } else if (league_state_) {
        cards.push_back({"Current League", "None", Icon::kTrophy});
    } else if (loading(kLeagueKey)) {
        cards.push_back({"Current League", "...", Icon::kTrophy});
    }
    DrawCards(ui, cards, 4);
}

// Pill tabs: plain buttons, so keyboard and controller navigation work as anywhere else. Updated and Refresh share the row.
void RankingsPage::DrawTabs(trg::Ui& ui, Access access, double now) {
    ui.EndRows();
    const trg::Theme& t = ui.theme();
    const float s = ui.scale();
    const float left = ImGui::GetCursorPosX();
    const float right = left + ImGui::GetContentRegionAvail().x;
    float row_top = ImGui::GetCursorPosY();
    ImGui::PushFont(ui.fonts().semibold, kHelpSize + 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f * s, 5.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 7.0f * s);
    float tabs_right = 0.0f, tab_height = 0.0f;
    for (const Tab tab : kTabs) {
        const bool selected = tab == tab_;
        const float width = ImGui::CalcTextSize(Tr(TabLabel(tab))).x + ImGui::GetStyle().FramePadding.x * 2.0f;
        if (tab != kTabs[0] && tabs_right + 5.0f * s + width <= right) {
            ImGui::SameLine(0.0f, 5.0f * s);
        } else if (tab != kTabs[0]) {
            ImGui::SetCursorPosX(left);
            row_top = ImGui::GetCursorPosY();
        }
        ImGui::PushID(static_cast<int>(tab));
        ImGui::PushStyleColor(ImGuiCol_Button, selected ? t.accent : t.frame);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, selected ? t.accent_hot : t.frame_hot);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, selected ? t.accent : t.frame_active);
        ImGui::PushStyleColor(ImGuiCol_Text, selected ? t.on_accent : t.text);
        if (ImGui::Button(Tr(TabLabel(tab)))) tab_ = tab;
        ImGui::PopStyleColor(4);
        ImGui::PopID();
        tabs_right = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x + ImGui::GetScrollX();
        tab_height = ImGui::GetItemRectSize().y;
    }
    if (access == Access::kReady) {
        const char* refresh = Tr("Refresh");
        const float button = ImGui::CalcTextSize(refresh).x + ImGui::GetStyle().FramePadding.x * 2.0f;
        std::string status;
        if (cache_->Busy()) {
            status = Tr("Updating...");
        } else if (cache_->last_success()) {
            const int minutes = int((now - *cache_->last_success()) / 60.0);
            status = minutes < 1 ? Tr("Updated just now") : TrValue("Updated " + std::to_string(minutes) + " min ago");
        }
        ImGui::PushFont(nullptr, kHelpSize);
        const float status_w = ImGui::CalcTextSize(status.c_str()).x, status_h = ImGui::GetTextLineHeight();
        ImGui::PopFont();
        const float gap = 8.0f * s;
        const bool both = right - button - gap - status_w > tabs_right + 12.0f * s;
        const bool refresh_only = !both && right - button > tabs_right + 8.0f * s;
        if (both || refresh_only) {
            if (both) {
                ImGui::SameLine(right - button - gap - status_w);
                ImGui::SetCursorPosY(row_top + std::floor((tab_height - status_h) * 0.5f));
                ImGui::PushFont(nullptr, kHelpSize);
                ImGui::TextColored(t.dim, "%s", status.c_str());
                ImGui::PopFont();
            }
            ImGui::SameLine(right - button);
            ImGui::SetCursorPosY(row_top);
        } else {
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 4.0f * s);
            ImGui::SetCursorPosX(std::max(left, right - button - gap - status_w));
            ImGui::PushFont(nullptr, kHelpSize);
            ImGui::TextColored(t.dim, "%s", status.c_str());
            ImGui::PopFont();
            ImGui::SameLine(right - button);
        }
        if (ImGui::Button((std::string(refresh) + "###rankings_refresh").c_str(), ImVec2(button, 0))) cache_->Refresh(now);
    }
    ImGui::PopStyleVar(2);
    ImGui::PopFont();
    ui.Spacer(3);
}

// Everything that keeps a tab from showing data, in plain words; true when the tab stops here.
bool RankingsPage::DrawGate(trg::Ui& ui, Access access) {
    const auto state = [&](const char* title, const char* text, bool go_online) {
        if (go_online) {
            if (AttentionCard(ui, "rankings-offline", title, text, hooks_.open_online_page ? "Go to Online" : nullptr)) {
                hooks_.open_online_page();
            }
            return true;
        }
        ui.Spacer(8);
        Title(ui, title);
        if (text) Dim(ui, Tr(text));
        return true;
    };
    switch (access) {
    case Access::kOnlineOff: return state("Online Play is off", kOfflineText, true);
    case Access::kConnecting: ui.Spacer(8); Dim(ui, Tr("Connecting...")); return true;
    case Access::kUnreachable:
        return state("Connection failed", "The online service cannot be reached right now.", false);
    case Access::kUnsupported:
        return state("Unsupported server version", "This online service does not offer the original rankings yet.", false);
    case Access::kReady: break;
    }
    return false;
}

void RankingsPage::DrawCountry(trg::Ui& ui, double now) {
    Want(kCountryKey, kUnxOp, UnxBody("countryStatsReport"));
    const net::Json* body = Answer(ui, kCountryKey, now);
    if (!body) return;
    if (!country_) {
        DrawInvalid(ui);
        return;
    }
    const CountryReport& report = *country_;
    const std::string mine = OwnCountry();
    const trg::Theme& t = ui.theme();
    const float s = ui.scale();
    const CountryRow* own_row = mine.empty() ? nullptr : report.Find(mine);

    BeginCard("your-country", Panel(t), Accent(t, 0.45f), 1.0f);
    if (mine.empty()) {
        ImGui::PushFont(ui.fonts().semibold, 0.0f);
        ImGui::TextUnformatted(Tr("Your Country / Region"));
        ImGui::PopFont();
        Dim(ui, Tr("Not shared. Choose your country on the Online page to be counted for it."));
        if (hooks_.open_online_page && ImGui::Button(Tr("Open Online settings"))) hooks_.open_online_page();
    } else {
        const float line = ImGui::GetTextLineHeight();
        const float top = ImGui::GetCursorPosY();
        ImGui::SetCursorPosY(top + std::max(0.0f, std::floor((line - FlagSize(line).y) * 0.5f)));
        DrawFlag(ui, hooks_, mine, line);
        ImGui::SameLine(0.0f, 8.0f * s);
        ImGui::SetCursorPosY(top);
        ImGui::PushFont(ui.fonts().semibold, 0.0f);
        ImGui::TextUnformatted(CountryName(mine).c_str());
        ImGui::PopFont();
        const std::string detail = own_row ? RankText(own_row->rank) + "   " + FormatNumber(own_row->average_xp) + " " + Tr("average XP")
                                           : std::string(Tr("Not ranked yet"));
        ImGui::SameLine(0.0f, 12.0f * s);
        ImGui::TextColored(own_row ? t.accent : t.dim, "%s", detail.c_str());
    }
    EndCard();
    ui.Spacer(4);

    Dim(ui, TrValue(std::string(Tr("Average XP per ranked player over all counted missions, as of ")) + FormatDate(report.created_ms) +
                    " (UTC)."));
    if (report.rows.empty()) {
        ui.Spacer(4);
        Title(ui, "No country has ranked results yet.");
        return;
    }
    ui.Spacer(2);
    PushTable(t);
    RowLayout layout(s);
    if (ImGui::BeginTable("##country_rankings", 4, kTableFlags)) {
        SetupColumns({std::round(56.0f * s), std::round(60.0f * s), 0.0f, std::round(120.0f * s)});
        HeaderRow(ui, {{"Rank", false}, {"Flag", false}, {"Country / Region", false}, {"Average XP", true}});
        for (const CountryRow& row : report.rows) {
            const bool own = !mine.empty() && row.code == mine;
            layout.Row(own, t);
            RankCell(layout, row.rank, own, t);
            FlagCell(layout, ui, hooks_, row.code);
            NameCell(layout, ui, row.name, own, MedalOf(row.rank) != Medal::kNone);
            layout.Next();
            layout.CenterText();
            RightAligned(FormatNumber(row.average_xp), own ? t.accent : MedalOf(row.rank) != Medal::kNone ? MedalColor(MedalOf(row.rank)) : t.text);
        }
        ImGui::EndTable();
    }
    PopTable();
}

void RankingsPage::DrawBoardFilters(trg::Ui& ui, bool invasion) {
    const float s = ui.scale();
    int& type = invasion ? invasion_type_ : ark_type_;
    bool& friends = invasion ? invasion_friends_ : ark_friends_;
    int& page = invasion ? invasion_page_ : ark_page_;
    FlowRow row(ImGui::GetContentRegionAvail().x, 6.0f * s);
    bool changed = false;
    if (invasion) {
        row.Item(160.0f * s);
        changed |= PickIndex("##invasion_type", "Invasion or Defense", kInvasionTypes, InvasionTypeLabel, type);
    } else {
        row.Item(190.0f * s);
        changed |= PickIndex("##ark_type", "Squad Type", kArkShipTypes, ArkShipTypeLabel, type);
        row.Item(120.0f * s);
        int mode = ark_hardcore_ ? 1 : 0;
        if (PickIndex("##ark_mode", "Game Mode", 2, [](int i) { return i == 0 ? "Normal" : "Hardcore"; }, mode)) {
            ark_hardcore_ = mode == 1;
            changed = true;
        }
    }
    row.Item(130.0f * s);
    int scope = friends ? 1 : 0;
    if (PickIndex(invasion ? "##invasion_friends" : "##ark_friends", "Global ranking or your friends only", 2,
                  [](int i) { return i == 0 ? "Global" : "Friends Only"; }, scope)) {
        friends = scope == 1;
        changed = true;
    }
    if (changed) {
        page = 0;
        scroll_to_own_ = false;
    }
}

void RankingsPage::DrawBoardTab(trg::Ui& ui, bool invasion, double now) {
    if (invasion) NoteCard(ui, "invasion-notice", kInvasionText);
    DrawBoardFilters(ui, invasion);
    const int board = invasion ? InvasionBoard(invasion_type_) : ArkShipBoard(ark_type_, ark_hardcore_);
    const bool friends = invasion ? invasion_friends_ : ark_friends_;
    if (DrawShowMe(ui)) {
        const AnswerCache::Entry* entry = cache_->Find(OwnKey(board, friends));
        const net::Json* result = entry && entry->body ? UnxResult(*entry->body) : nullptr;
        const std::optional<OwnRank> own = result ? ParseOwnRank(*result) : std::nullopt;
        if (own && own->ranked && own->own_index >= 0) {
            (invasion ? invasion_page_ : ark_page_) = PageOfIndex(own->own_index);
            scroll_to_own_ = true;
        } else {
            not_ranked_until_ = now + kNotRankedSeconds;
        }
    }
    if (now < not_ranked_until_) Dim(ui, Tr("You are not ranked in this category yet."));
    DrawBoard(ui, board, invasion, now);
}

bool RankingsPage::DrawShowMe(trg::Ui& ui) {
    const char* label = Tr("Show Me");
    const float s = ui.scale();
    const float star = std::round(12.0f * s), gap = std::round(6.0f * s);
    const float width = star + gap + ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2.0f;
    const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    const float row_end = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x + ImGui::GetScrollX();
    if (right - width >= row_end + 8.0f * s) ImGui::SameLine(right - width);
    else ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), right - width));
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const bool pressed = ImGui::Button("##show_me", ImVec2(width, 0));
    const float height = ImGui::GetItemRectSize().y, middle = at.y + std::floor(height * 0.5f);
    const float left = at.x + ImGui::GetStyle().FramePadding.x;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    Star(draw, ImVec2(left + star * 0.5f, middle), star * 0.5f, trg::Col(ui.theme().accent));
    const ImVec2 text = ImGui::CalcTextSize(label);
    draw->AddText(ImVec2(left + star + gap, middle - std::floor(text.y * 0.5f)), ImGui::GetColorU32(ImGuiCol_Text), label);
    return pressed;
}

void RankingsPage::DrawPager(trg::Ui& ui, int64_t total, int pages, int& page) {
    ui.Spacer(3);
    const trg::Theme& t = ui.theme();
    const float s = ui.scale();
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(t.dim, "%s", TrValue(FormatNumber(total) + (total == 1 ? " ranked player" : " ranked players")).c_str());
    ImGui::SameLine(0.0f, 12.0f * s);
    ImGui::PushFont(ui.fonts().semibold, kHelpSize);
    ImGui::TextColored(t.good_dot, "%s", Tr("Clean Play Only"));
    ImGui::PopFont();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", Tr(kCleanPlayHelp));
    if (pages <= 1) return;
    const ImGuiStyle& style = ImGui::GetStyle();
    const std::string label = std::to_string(page + 1) + " / " + std::to_string(pages);
    const float arrow = ImGui::GetFrameHeight();
    const float width = arrow * 2.0f + ImGui::CalcTextSize(label.c_str()).x + style.ItemSpacing.x * 2.0f;
    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - width));
    ImGui::BeginDisabled(page <= 0);
    if (ImGui::Button("<##previous", ImVec2(arrow, 0))) --page;
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label.c_str());
    ImGui::SameLine();
    ImGui::BeginDisabled(page + 1 >= pages);
    if (ImGui::Button(">##next", ImVec2(arrow, 0))) ++page;
    ImGui::EndDisabled();
}

void RankingsPage::DrawBoard(trg::Ui& ui, int board, bool invasion, double now) {
    int& page = invasion ? invasion_page_ : ark_page_;
    const bool friends = invasion ? invasion_friends_ : ark_friends_;
    const trg::Theme& t = ui.theme();
    const float s = ui.scale();
    const std::string own_key = OwnKey(board, friends);
    const std::string range_key = RangeKey(board, page, friends);
    Want(own_key, kUnxOp, OwnBody(board, friends));
    Want(range_key, kUnxOp, RangeBody(board, page, friends));

    std::optional<OwnRank> own;
    const AnswerCache::Entry* own_entry = cache_->Find(own_key);
    if (own_entry && own_entry->body) {
        if (const net::Json* result = UnxResult(*own_entry->body)) own = ParseOwnRank(*result);
    }
    const AnswerCache::Entry* range_entry = cache_->Find(range_key);
    std::optional<RankPage> ranks;
    if (range_entry && range_entry->body) {
        if (const net::Json* result = UnxResult(*range_entry->body)) ranks = ParseRankPage(*result);
    }

    const bool own_loading = !own && !Failed(own_key);
    const bool ranked = own && own->ranked;
    const auto personal = [&](const std::string& value) { return ranked ? value : own_loading ? std::string("...") : std::string("--"); };
    const int shown_rank = ranked ? DisplayRank(*own, friends) : 0;
    DrawCards(ui,
              {{"Your Rank", personal(RankText(shown_rank)), Icon::kStar, MedalOf(shown_rank) != Medal::kNone ? Tone::kGold : Tone::kNone,
                ranked || own_loading ? nullptr : "You are not ranked on this board yet."},
               {"Your Score", personal(ranked ? FormatNumber(own->score) : std::string()), Icon::kTrophy},
               {"Set On", personal(ranked ? FormatDate(own->time_ms) : std::string()), Icon::kClock},
               {friends ? "Ranked Friends" : "Ranked Players",
                ranks ? FormatNumber(ranks->total) : range_entry && !range_entry->body && !range_entry->error.empty() ? "--" : "...",
                Icon::kGroup}},
              4);

    const net::Json* body = Answer(ui, range_key, now);
    if (!body) return;
    if (!ranks) {
        DrawInvalid(ui);
        return;
    }
    const int pages = PageCount(ranks->total);
    if (page >= pages) {
        page = pages - 1;
        return;
    }
    if (ranks->rows.empty()) {
        ui.Spacer(8);
        Title(ui, friends ? "None of your friends has a ranked result on this board yet." : "No ranked results on this board yet.");
        if (!invasion && !friends) Dim(ui, Tr("Results appear once players finish Ark Ship missions with a verified character."));
        return;
    }
    PushTable(t);
    RowLayout layout(s);
    if (ImGui::BeginTable(invasion ? "##invasion_rankings" : "##ark_rankings", 4, kTableFlags)) {
        SetupColumns({std::round(56.0f * s), 0.0f, std::round(120.0f * s), std::round(110.0f * s)});
        HeaderRow(ui, {{"Rank", false}, {"Player", false}, {"Score", true}, {"Date", true}});
        for (const ScoreRow& row : ranks->rows) {
            const bool mine_row = own && own->own_index == row.index;
            const Medal medal = MedalOf(row.rank);
            layout.Row(mine_row, t);
            if (mine_row && scroll_to_own_) {
                ImGui::TableSetColumnIndex(0);
                ImGui::SetScrollHereY(0.5f);
                scroll_to_own_ = false;
            }
            RankCell(layout, row.rank, mine_row, t);
            NameCell(layout, ui, row.name, mine_row, medal != Medal::kNone);
            layout.Next();
            layout.CenterText();
            RightAligned(FormatNumber(row.score), mine_row ? t.accent : medal != Medal::kNone ? MedalColor(medal) : t.text);
            layout.Next();
            layout.CenterText();
            RightAligned(FormatDate(row.time_ms), t.dim);
        }
        ImGui::EndTable();
    }
    PopTable();
    DrawPager(ui, ranks->total, pages, page);
    if (!invasion) Dim(ui, Tr("Score is the number of Mothership rounds cleared."));
}

void RankingsPage::DrawLeagueLadder(trg::Ui& ui, int current_tier, float width, bool vertical) {
    const trg::Theme& t = ui.theme();
    const float s = ui.scale();
    const std::string build = Build();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float line = ImGui::GetTextLineHeight();
    const float row_h = std::round(line + 6.0f * s), gap = std::round(2.0f * s), round = 6.0f * s;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    float x = 0.0f, y = 0.0f;
    float bottom = 0.0f;
    for (int tier = kLeagueTiers - 1; tier >= 0; --tier) {
        const bool current = tier == current_tier;
        const std::string label = TierLabel(tier, build);
        const float label_w = ImGui::CalcTextSize(label.c_str()).x;
        const float chip_w = vertical ? width : std::round(label_w + 26.0f * s);
        if (!vertical && x > 0.0f && x + chip_w > width) {
            x = 0.0f;
            y += row_h + gap;
        }
        const ImVec2 min(origin.x + x, origin.y + y), max(min.x + chip_w, min.y + row_h);
        const float ramp = 0.06f + 0.022f * float(tier);
        draw->AddRectFilled(min, max, current ? trg::Col(t.accent) : trg::Col(Mix(Panel(t), t.accent, ramp)), round);
        draw->AddRect(min, max, trg::Col(t.accent, current ? 1.0f : 0.28f), round, 0, std::max(1.0f, std::round(s)));
        const ImU32 ink = trg::Col(current ? t.on_accent : t.text);
        draw->PushClipRect(min, max, true);
        const float text_x = min.x + 10.0f * s;
        draw->AddText(ImVec2(text_x, min.y + std::floor((row_h - line) * 0.5f)), ink, label.c_str());
        if (current) {
            const float star = std::round(12.0f * s);
            Star(draw, ImVec2(max.x - 10.0f * s - star * 0.5f, min.y + row_h * 0.5f), star * 0.5f, ink);
        }
        draw->PopClipRect();
        bottom = y + row_h;
        if (vertical) y += row_h + gap;
        else x += chip_w + gap;
    }
    ImGui::Dummy(ImVec2(width, bottom));
}

void RankingsPage::DrawLeagueTable(trg::Ui& ui) {
    const trg::Theme& t = ui.theme();
    const float s = ui.scale();
    const League& league = *league_view_.league;
    PushTable(t);
    RowLayout layout(s);
    if (ImGui::BeginTable("##league_rankings", 4, kTableFlags)) {
        SetupColumns({std::round(52.0f * s), 0.0f, std::round(84.0f * s), std::round(92.0f * s)});
        HeaderRow(ui, {{"Rank", false}, {"Player", false}, {"Score", true}, {"Status", true}});
        for (const LeagueMember& member : league.members) {
            const bool mine_row = league_view_.own == &member;
            const Medal medal = MedalOf(member.rank);
            layout.Row(mine_row, t);
            RankCell(layout, member.rank, mine_row, t);
            layout.Next();
            float available = ImGui::GetContentRegionAvail().x;
            const float line = ImGui::GetTextLineHeight();
            const float flag_w = FlagSize(line).x + 6.0f * s;
            if (!member.country.empty()) {
                layout.Center(FlagSize(line).y);
                DrawFlag(ui, hooks_, member.country, line);
                ImGui::SameLine(0.0f, 6.0f * s);
                available -= flag_w;
            }
            if (mine_row) {
                const float star = std::round(12.0f * s);
                layout.Center(star);
                const ImVec2 at = ImGui::GetCursorScreenPos();
                Star(ImGui::GetWindowDrawList(), ImVec2(at.x + star * 0.5f, at.y + star * 0.5f), star * 0.5f, trg::Col(t.accent));
                ImGui::Dummy(ImVec2(star, star));
                ImGui::SameLine(0.0f, 4.0f * s);
                available -= star + 4.0f * s;
            }
            const std::string full = member.name.empty() ? std::string("Player") : member.name;
            ImGui::PushFont(mine_row || medal != Medal::kNone ? ui.fonts().semibold : nullptr, 0.0f);
            const std::string shown = FitText(full, std::max(available, 24.0f * s));
            layout.CenterText();
            ImGui::TextColored(mine_row ? t.accent : t.text, "%s", shown.c_str());
            ImGui::PopFont();
            if (shown != full && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", full.c_str());
            layout.Next();
            layout.CenterText();
            RightAligned(FormatNumber(member.score), mine_row ? t.accent : medal != Medal::kNone ? MedalColor(medal) : t.text);
            layout.Next();
            layout.CenterText();
            const ImVec4& tone = member.zone == Zone::kPromote ? t.good_dot : member.zone == Zone::kDemote ? kRed : t.dim;
            RightAligned(Tr(ZoneLabel(member.zone)), tone);
        }
        ImGui::EndTable();
    }
    PopTable();
}

void RankingsPage::DrawLeagues(trg::Ui& ui, double now) {
    Want(kLeagueKey, kUnxOp, UnxBody("getCurrentLeagueGroupData"));
    Want(kMeKey, kMeOp, net::Json::Object());
    const net::Json* body = Answer(ui, kLeagueKey, now);
    if (!body) return;
    if (!league_state_) {
        DrawInvalid(ui);
        return;
    }
    const float s = ui.scale();
    if (!league_view_.league) {
        ui.Spacer(8);
        Title(ui, "No active league");
        Dim(ui, Tr("Play a mission to join the next league round. Only verified characters that share statistics join a league."));
        return;
    }
    const float width = ImGui::GetContentRegionAvail().x;
    const int tier = league_view_.league->tier;
    if (LeagueSideBySide(width, s)) {
        if (ImGui::BeginTable("##league_layout", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoSavedSettings)) {
            ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch, kLeagueTableShare);
            ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch, 1.0f - kLeagueTableShare);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            Title(ui, "League Rankings");
            DrawLeagueTable(ui);
            ImGui::TableNextColumn();
            Title(ui, "League Ladder");
            ui.Spacer(2);
            DrawLeagueLadder(ui, tier, ImGui::GetContentRegionAvail().x, true);
            ImGui::EndTable();
        }
    } else {
        Title(ui, "League Ladder");
        ui.Spacer(2);
        DrawLeagueLadder(ui, tier, width, false);
        ui.Spacer(6);
        Title(ui, "League Rankings");
        DrawLeagueTable(ui);
    }
    ui.Spacer(4);
    Dim(ui, Tr(kLeagueNote));
}

void RankingsPage::DrawMyRecords(trg::Ui& ui, double now) {
    (void)now;
    trg::SettingsStore& settings = ui.settings();
    const trg::Theme& t = ui.theme();
    const float s = ui.scale();
    Want(kMeKey, kMeOp, net::Json::Object());
    Want(kCountryKey, kUnxOp, UnxBody("countryStatsReport"));
    Want(kLeagueKey, kUnxOp, UnxBody("getCurrentLeagueGroupData"));
    for (int board = 0; board < kBoardCount; ++board) Want(OwnKey(board, false), kUnxOp, OwnBody(board, false));

    const auto result_of = [&](const std::string& key) -> const net::Json* {
        const AnswerCache::Entry* entry = cache_->Find(key);
        return entry && entry->body ? UnxResult(*entry->body) : nullptr;
    };

    const Standing* standing = OwnStanding();
    const std::string country = OwnCountry();
    const std::string build = Build();

    std::string country_rank = "--";
    if (country.empty()) {
        country_rank = "Not shared";
    } else if (country_) {
        const CountryRow* row = country_->Find(country);
        country_rank = row ? RankText(row->rank) : "--";
    } else if (!Failed(kCountryKey)) {
        country_rank = "...";
    }
    std::string league = "--", league_rank = "--", league_score = "--";
    if (league_view_.league) {
        league = TierTitle(league_view_.league->tier, build);
        if (league_view_.own) {
            league_rank = RankText(league_view_.own->rank) + " of " + std::to_string(league_view_.league->members.size());
            league_score = FormatNumber(league_view_.own->score);
        }
    } else if (league_state_) {
        league = "None";
    } else if (!Failed(kLeagueKey)) {
        league = "...";
    }

    int ark_ranked = 0, invasion_ranked = 0, answered = 0, failed = 0;
    for (int board = 0; board < kBoardCount; ++board) {
        const net::Json* result = result_of(OwnKey(board, false));
        if (!result) {
            failed += Failed(OwnKey(board, false)) ? 1 : 0;
            continue;
        }
        ++answered;
        const std::optional<OwnRank> own = ParseOwnRank(*result);
        if (own && own->ranked) (board >= kFirstInvasionBoard ? invasion_ranked : ark_ranked)++;
    }
    const bool boards_known = answered == kBoardCount;
    const auto board_count = [&](int ranked, int of) {
        if (boards_known) return std::to_string(ranked) + " / " + std::to_string(of);
        return std::string(answered + failed == kBoardCount ? "--" : "...");
    };

    const bool sharing_local = settings.GetBool(kUnxStatisticsKey, true);
    std::string eligibility = "--";
    Tone eligibility_tone = Tone::kNone;
    const char* eligibility_tip = nullptr;
    if (standing) {
        if (standing->counted) {
            eligibility = "Eligible";
            eligibility_tone = Tone::kGood;
            eligibility_tip = "Your results are ranked.";
        } else if (!standing->known) {
            eligibility = "Not yet";
            eligibility_tip = "The game has not signed in online.";
        } else if (!standing->participating) {
            eligibility = "Not ranked";
            eligibility_tip = "Statistics are not shared.";
        } else {
            eligibility = "Not ranked";
            eligibility_tip = "The character is not verified.";
        }
    } else if (Failed(kMeKey)) {
        eligibility = "--";
        eligibility_tip = "Unavailable from this online service.";
    }

    const OnlineClient::State* state = LinkState();
    const std::string name = state && !state->name.empty() ? state->name : std::string();
    BeginCard("profile", Panel(t), Accent(t, 0.45f), 1.0f);
    {
        const float line = ImGui::GetTextLineHeight();
        if (!country.empty()) {
            DrawFlag(ui, hooks_, country, line);
            ImGui::SameLine(0.0f, 8.0f * s);
        }
        ImGui::PushFont(ui.fonts().semibold, kLabelSize);
        ImGui::TextUnformatted(name.empty() ? Tr("Online name unknown") : name.c_str());
        ImGui::PopFont();
        ImGui::SameLine(0.0f, 14.0f * s);
        const std::string integrity_state = standing && standing->known ? standing->integrity : std::string("none");
        const IntegrityTone tone = IntegrityToneOf(integrity_state);
        const IntegrityText text = DescribeIntegrity(integrity_state);
        const ImVec4 color = ToneColor(t, tone);
        const float mark = std::round(line * 0.95f);
        const ImVec2 at = ImGui::GetCursorScreenPos();
        if (tone == IntegrityTone::kIneligible) {
            const ImVec2 c(at.x + mark * 0.5f, at.y + mark * 0.5f);
            const float r = mark * 0.42f, w = std::max(1.0f, mark * 0.12f);
            ImDrawList* draw = ImGui::GetWindowDrawList();
            draw->AddCircle(c, r, trg::Col(color), 20, w);
            draw->AddLine(ImVec2(c.x - r * 0.62f, c.y + r * 0.62f), ImVec2(c.x + r * 0.62f, c.y - r * 0.62f), trg::Col(color), w);
        } else {
            Shield(ImGui::GetWindowDrawList(), at, mark, trg::Col(color));
        }
        ImGui::Dummy(ImVec2(mark, mark));
        ImGui::SameLine(0.0f, 5.0f * s);
        ImGui::PushFont(ui.fonts().semibold, 0.0f);
        ImGui::TextColored(color, "%s", Tr(standing && standing->known ? text.label : "No character yet"));
        ImGui::PopFont();
        if (standing) Dim(ui, Tr(standing->known ? text.detail : DescribeIntegrity("none").detail));
        else if (Failed(kMeKey)) Dim(ui, Tr("Unavailable from this online service."));
    }
    EndCard();
    ui.Spacer(4);

    DrawCards(ui,
              {{"Country Rank", country_rank, Icon::kGlobe, Tone::kNone, "Your country's place by average XP."},
               {"Current League", league, Icon::kTrophy},
               {"League Position", league_rank, Icon::kStar},
               {"League Score", league_score, Icon::kTrophy},
               {"Ark Ship Boards", board_count(ark_ranked, kFirstInvasionBoard), Icon::kGroup, Tone::kNone,
                "Ark Ship boards you are ranked on."},
               {"Invasion Boards", board_count(invasion_ranked, kBoardCount - kFirstInvasionBoard), Icon::kGroup, Tone::kNone,
                "Invasion boards you are ranked on."},
               {"Eligibility", eligibility, Icon::kShield, eligibility_tone, eligibility_tip},
               {"Share Statistics", sharing_local ? "On" : "Off", Icon::kGlobe, sharing_local ? Tone::kGood : Tone::kNone,
                "Whether other players can see your entries."}},
              4);
    if (standing && standing->known && standing->participating != sharing_local) {
        Dim(ui, Tr("The online service is being updated, or takes Share statistics at the game's next sign-in."));
    }

    PushTable(t);
    bool any = false;
    RowLayout layout(s);
    if (ImGui::BeginTable("##my_records", 4, kTableFlags)) {
        SetupColumns({0.0f, std::round(56.0f * s), std::round(120.0f * s), std::round(110.0f * s)});
        HeaderRow(ui, {{"Board", false}, {"Rank", false}, {"Score", true}, {"Date", true}});
        for (int board = 0; board < kBoardCount; ++board) {
            const net::Json* result = result_of(OwnKey(board, false));
            if (!result) continue;
            const std::optional<OwnRank> own = ParseOwnRank(*result);
            if (!own || !own->ranked) continue;
            any = true;
            layout.Row(false, t);
            layout.Next();
            layout.CenterText();
            ImGui::TextUnformatted(BoardName(board).c_str());
            RankCell(layout, own->rank, false, t);
            layout.Next();
            layout.CenterText();
            RightAligned(FormatNumber(own->score), t.text);
            layout.Next();
            layout.CenterText();
            RightAligned(FormatDate(own->time_ms), t.dim);
        }
        ImGui::EndTable();
    }
    PopTable();
    if (!any) Dim(ui, Tr(boards_known ? "No ranked Ark Ship or Invasion results yet." : answered + failed == kBoardCount ? "Unavailable from this online service." : "Loading..."));
    ui.Spacer(4);
    Dim(ui, Tr("Only your online name, country, rank and score are shown to other players, and only while Share statistics "
               "is on and your character is verified. Turning it off hides your entries; nothing is deleted."));
    if (hooks_.open_online_page && ImGui::Button(Tr("Open Online settings"))) hooks_.open_online_page();
}

} // namespace aln
