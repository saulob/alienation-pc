// ALN-B2J5JN: the Leagues and My Records tabs of the launcher's own Rankings page with every length of XP, on headless ImGui
// frames: whole numbers, no text past its cell or card. No window is opened and nothing is drawn on a screen.
#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>

#include "aln_launcher.h"
#include "mutant_switch.h"
#include "online_settings.h"
#include "rankings_page.h"
#include "trg/launcher.h"
#include "trg/layout.h"

namespace {

constexpr int64_t kExact = (int64_t{1} << 53) - 1;
constexpr int64_t kTotals[] = {0, 999, 1000, 999'999, 1'000'000, 999'999'999, 1'000'000'000, 2'147'483'647, 2'147'483'648, 4'294'967'295, 4'294'967'296,
    4'326'665'701, 4'332'612'883, 4'616'497'043, 4'973'592'691, 9'999'999'999, 10'000'000'000, 99'999'999'999, 100'000'000'000, 999'999'999'999,
    1'000'000'000'000, 9'999'999'999'999, 10'000'000'000'000, 99'999'999'999'999, 100'000'000'000'000, 999'999'999'999'999, 1'000'000'000'000'000,
    4'444'444'444'444'444, 8'888'888'888'888'888, kExact};
constexpr float kScales[] = {1.0f, 1.5f, 2.25f};
struct Window {
    float width, height;
};
// The smallest window, the usual one, one narrow enough to stack the page, and a wide one.
constexpr Window kWindows[] = {{900, 560}, {1280, 720}, {760, 560}, {1720, 900}};
constexpr const char* kNames[] = {"Al", "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW", "J\u00f3s\u00e9 \u00c5ngstr\u00f6m", "", "\u5916\u661f\u4eba\u72e9\u730e\u8005"};

struct Label {
    ImGuiID id;
    ImRect rect;
    std::string text;
};
std::vector<Label> g_labels;

class Settings final : public trg::SettingsStore {
public:
    std::string Get(std::string_view key, std::string_view def) const override {
        const auto found = values.find(std::string(key));
        return found == values.end() ? std::string(def) : found->second;
    }
    void Set(std::string_view key, std::string value) override { values[std::string(key)] = std::move(value); }
    bool Save() override { return true; }

private:
    std::map<std::string, std::string> values;
};

enum class Sent { kWhole, kCapped };

/// A group of ten, the player in the middle, as this Worker or an older one answers.
std::string GroupOf(int64_t xp, Sent sent) {
    std::string zones[3];
    for (int i = 0; i < 10; ++i) {
        const int64_t own = std::max<int64_t>(0, xp - i * 1'111);
        const int64_t shown = std::min<int64_t>(own, INT32_MAX);
        std::string row = "{\"id\":" + std::to_string(i + 1) + ",\"user_id\":\"" + kNames[size_t(i) % std::size(kNames)] + "\",\"country\":29282,\"score\":" + std::to_string(shown);
        if (sent == Sent::kWhole && own >= INT32_MAX)
            row += ",\"score_high_bits\":" + std::to_string(own >> 32) + ",\"score_low_bits\":" + std::to_string(own & UINT32_MAX);
        std::string& zone = zones[i < 3 ? 0 : i < 7 ? 1 : 2];
        zone += (zone.empty() ? "" : ",") + row + "}";
    }
    return R"({"id":7,"tier_index":3,"starts_at":"2026-11-30T00:00:00Z","end_time":"2026-12-07T00:00:00Z","members_promote":[)" + zones[0] +
           "],\"members_remain\":[" + zones[1] + "],\"members_demote\":[" + zones[2] + "]}";
}

class Page {
public:
    Page(const Window& window, float scale_) : scale{scale_}, context{ImGui::CreateContext()} {
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        io.Fonts->AddFontDefault();
        ImGui::GetStyle().FontScaleDpi = scale;
        GImGui->TestEngineHookItems = true;
        Resize(window);
        state.link = aln::OnlineLink::kUp;
        state.unx_version = 1;
        state.profile_country = "br";
        state.name = "Player";
        state.server_time_ms = aln::rankings::ParseUtcMs("2026-12-03T00:00:00Z").value();
        aln::RankingsHooks hooks;
        hooks.state = [this] { return &state; };
        hooks.build = [] { return std::string("CUSA00062-1.06"); };
        hooks.flag = [](const std::string&, int) { return ImTextureID(7); };
        hooks.open_online_page = [] {};
        page = std::make_unique<aln::RankingsPage>(std::move(hooks));
        trg::LauncherConfig config;
        config.settings = &settings;
        config.fonts.size = trg::layout::kTextBody;
        trg::Page rankings;
        rankings.name = "Rankings";
        rankings.draw = [this](trg::Ui& ui) { page->Draw(ui); };
        config.pages.push_back(std::move(rankings));
        launcher = std::make_unique<trg::Launcher>(std::move(config));
        Frames(3);
    }
    ~Page() {
        launcher.reset();
        page.reset();
        ImGui::DestroyContext(context);
    }
    Page(const Page&) = delete;
    Page& operator=(const Page&) = delete;

    void Resize(const Window& window) { ImGui::GetIO().DisplaySize = ImVec2(window.width * scale, window.height * scale); }
    void Frames(int count) {
        while (count-- > 0) {
            g_labels.clear();
            ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
            ImGui::NewFrame();
            launcher->Frame();
            ImGui::Render();
        }
    }
    void Answer(int64_t xp, Sent sent = Sent::kWhole) {
        const auto json = [](const std::string& text) { return aln::net::Json::parse(text).value_or(aln::net::Json()); };
        const std::string group = GroupOf(xp, sent);
        page->cache().Answer(aln::rankings::kLeagueKey, json("{\"status\":\"ok\",\"result\":{\"current\":" + group + ",\"concluded\":[" + group + "]}}"), ImGui::GetTime());
        page->cache().Answer(aln::rankings::kMeKey, json(R"({"known":true,"participating":true,"counted":true,"integrity":"verified","country":"br","player_id":1})"), ImGui::GetTime());
        Frames(3);
    }
    void Open(std::string_view tab) {
        for (const Label& label : g_labels) {
            if (std::string_view(label.text).substr(0, label.text.find("##")) != tab) continue;
            const ImVec2 at = label.rect.GetCenter();
            ImGui::GetIO().AddMousePosEvent(at.x, at.y);
            Frames(1);
            ImGui::GetIO().AddMouseButtonEvent(0, true);
            Frames(1);
            ImGui::GetIO().AddMouseButtonEvent(0, false);
            Frames(3);
            return;
        }
        throw std::runtime_error("no tab " + std::string{tab});
    }
    const ImGuiTable* League() const {
        for (int i = 0; i < GImGui->Tables.GetMapSize(); ++i) {
            const ImGuiTable* table = GImGui->Tables.TryGetMapData(i);
            if (table && table->LastFrameActive >= GImGui->FrameCount - 1 && table->ColumnsCount == 4) return table;
        }
        return nullptr;
    }
    /// Letters drawn past the right end of what they are clipped to.
    int CutLetters() const {
        int cut = 0;
        const ImVec2 white = ImGui::GetIO().Fonts->TexUvWhitePixel;
        for (const ImDrawList* list : ImGui::GetDrawData()->CmdLists) {
            for (const ImDrawCmd& command : list->CmdBuffer) {
                for (unsigned i = 0; i + 5 < command.ElemCount; i += 6) {
                    const ImDrawVert& corner = list->VtxBuffer[int(command.VtxOffset + list->IdxBuffer[int(command.IdxOffset + i + 2)])];
                    if (command.GetTexID() != ImTextureID(7) && corner.uv.x != white.x && corner.pos.x > command.ClipRect.z + 1.0f) ++cut;
                }
            }
        }
        return cut;
    }
    const float scale;

private:
    ImGuiContext* context;
    Settings settings;
    aln::OnlineClient::State state;
    std::unique_ptr<aln::RankingsPage> page;
    std::unique_ptr<trg::Launcher> launcher;
};

std::string At(const Window& window, float scale, int64_t xp) {
    return std::to_string(int(window.width)) + "x" + std::to_string(int(window.height)) + " at " + std::to_string(int(scale * 100)) + "%, " + aln::rankings::FormatNumber(xp) + " XP: ";
}

/// What does not fit in the table of ten players.
std::string Crowded(const Page& page) {
    const ImGuiTable* table = page.League();
    if (table == nullptr) return "no table of the league";
    const char* const columns[] = {"place", "name", "XP", "status"};
    for (int i = 0; i < 4; ++i) {
        const ImGuiTableColumn& column = table->Columns[i];
        if (column.ContentMaxXUnfrozen > column.WorkMaxX + 1.0f)
            return std::string{"the "} + columns[i] + " is cut by " + std::to_string(int(column.ContentMaxXUnfrozen - column.WorkMaxX)) + " pixels";
        if (i > 0 && column.MinX < table->Columns[i - 1].MaxX - 1.0f) return std::string{"the "} + columns[i] + " begins in the column before";
    }
    if (table->Columns[1].WidthGiven < 70.0f * page.scale) return "only " + std::to_string(int(table->Columns[1].WidthGiven)) + " pixels are left for a name";
    if (table->OuterRect.Max.x > table->OuterWindow->InnerRect.Max.x + 1.0f) return "the table leaves the page";
    return {};
}

std::string LeagueTablesFit() {
    for (const Window& window : kWindows) {
        for (const float scale : kScales) {
            Page page(window, scale);
            page.Answer(0);
            page.Open("Leagues");
            for (const int64_t xp : kTotals) {
                page.Answer(xp);
                if (const std::string seen = Crowded(page); !seen.empty()) return At(window, scale, xp) + seen;
            }
        }
    }
    return {};
}

/// Numbers that fitted leave the columns where they were.
std::string SmallNumbersKeepTheirColumns() {
    Page page({1280, 720}, 1.0f);
    page.Answer(0);
    page.Open("Leagues");
    for (const int64_t xp : {int64_t{0}, int64_t{999}, int64_t{999'999}, int64_t{4'999'999}}) {
        page.Answer(xp);
        const ImGuiTable* table = page.League();
        if (table == nullptr || table->Columns[2].WidthGiven != 84.0f)
            return At({1280, 720}, 1.0f, xp) + "a column of " + std::to_string(table ? table->Columns[2].WidthGiven : 0.0f) + " pixels";
    }
    return {};
}

std::string CardsShowWholeNumbers() {
    for (const Window& window : kWindows) {
        for (const float scale : kScales) {
            Page page(window, scale);
            page.Answer(0);
            page.Open("My Records");
            const int before = page.CutLetters();
            for (const int64_t xp : kTotals) {
                page.Answer(xp);
                if (const int cut = page.CutLetters(); cut > before) return At(window, scale, xp) + "a card cuts " + std::to_string(cut - before) + " letters";
            }
        }
    }
    return {};
}

/// The table follows a window that changes its size and answers that change their length.
std::string TablesFollowTheWindow() {
    Page page({1720, 900}, 1.5f);
    page.Answer(kExact);
    page.Open("Leagues");
    for (const Window& window : {Window{900, 560}, Window{1720, 900}, Window{760, 560}, Window{1280, 720}}) {
        page.Resize(window);
        for (const int64_t xp : {kExact, int64_t{5}, kExact}) {
            page.Answer(xp);
            if (const std::string seen = Crowded(page); !seen.empty()) return "resized, " + At(window, 1.5f, xp) + seen;
        }
    }
    return {};
}

struct Property {
    const char* name;
    std::string (*check)();
};
constexpr Property Properties[] = {
    {"every XP has its room in the league's table", LeagueTablesFit},
    {"small numbers keep their columns", SmallNumbersKeepTheirColumns},
    {"a card shows its whole number", CardsShowWholeNumbers},
    {"the table follows the window", TablesFollowTheWindow},
};
struct Proof {
    const char* mutant;
    const char* symptom;
    int property;
};
constexpr Proof Proofs[] = {
    {"launcher-column-fixed", "the XP is cut", 0},
    {"launcher-column-of-ten-digits", "10,000,000,000 XP: the XP is cut", 0},
    {"launcher-names-not-cut", "the name is cut", 0},
    {"launcher-always-side-by-side", "left for a name", 0},
    {"launcher-column-always-wide", "a column of", 1},
    {"launcher-cards-not-fitted", "a card cuts", 2},
    {"launcher-column-of-the-first-frame", "resized", 3},
};

} // namespace

/// The width of the XP in the copy of rankings_page.cpp (bugreports07_mutants.cmake).
float MutatedColumn(float width, float least) {
    if (MutantOn("launcher-column-fixed")) return least;
    if (MutantOn("launcher-column-of-ten-digits")) return std::max(least, std::min(width, ImGui::CalcTextSize("9,999,999,999").x));
    if (MutantOn("launcher-column-always-wide")) return std::max(width, 2.0f * least);
    if (MutantOn("launcher-column-of-the-first-frame")) return ImGui::GetFrameCount() < 12 ? width : least;
    return width;
}

void ImGuiTestEngineHook_ItemAdd(ImGuiContext*, ImGuiID id, const ImRect& rect, const ImGuiLastItemData*) {
    if (id != 0) g_labels.push_back({id, rect, {}});
}
void ImGuiTestEngineHook_ItemInfo(ImGuiContext*, ImGuiID id, const char* label, ImGuiItemStatusFlags) {
    for (auto it = g_labels.rbegin(); it != g_labels.rend(); ++it) {
        if (it->id != id) continue;
        if (label) it->text = label;
        return;
    }
}
void ImGuiTestEngineHook_Log(ImGuiContext*, const char*, ...) {}
const char* ImGuiTestEngine_FindItemDebugLabel(ImGuiContext*, ImGuiID) { return nullptr; }

int main() {
    std::setvbuf(stdout, nullptr, _IOLBF, 1 << 16);
#ifdef _WIN32
    _putenv_s("ALN_ONLINE", "1");
#else
    setenv("ALN_ONLINE", "1", 1);
#endif
    std::string seen[std::size(Properties)];
    for (size_t i = 0; i < std::size(Properties); ++i) seen[i] = CheckProperty(Properties[i].name, Properties[i].check);
    for (const Proof& proof : Proofs) {
        const Property& property = Properties[proof.property];
        CheckMutant({proof.mutant, property.name, proof.symptom}, seen[proof.property], [&] {
            const ActiveMutant on(proof.mutant);
            return property.check();
        });
    }
    for (const float scale : kScales) {
        Page page({900, 560}, scale);
        page.Answer(kExact);
        page.Open("Leagues");
        for (const auto& [xp, sent] : {std::pair{kExact, Sent::kWhole}, std::pair{kExact, Sent::kCapped}, std::pair{int64_t{4'973'592'691}, Sent::kCapped}}) {
            page.Answer(xp, sent);
            CHECK_SEEN(Crowded(page).empty(), At({900, 560}, scale, xp) + Crowded(page));
            CHECK_SEEN(page.League() && page.League()->CurrentRow == 10, "the rows of ten players");
        }
        CHECK_SEEN(page.League() && page.League()->Columns[2].WidthGiven < 130.0f * scale, "an older Worker's numbers take no more room");
    }
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
