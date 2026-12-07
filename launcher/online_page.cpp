#include "online_page.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <exception>
#include <fstream>

#include "imgui.h"
#include "imgui_internal.h"
#include "localization/ui_text.h"
#include "net/hosting.h"
#include "net/online_version.h"
#include "online_settings.h"
#include "net/countries.h"
#include "page_margin.h"
#include "settings.h"
#include "status_icons.h"

namespace aln {
namespace {

const char* kOnlineHelp =
    "Lets the game's own squad menus create, find and join squads, and friends invite each other. Players meet in the "
    "online service; the game itself runs directly between your PCs, or through the service's relay when they cannot "
    "reach each other.";
const char* kOfflineHelp = "The game runs offline: the launcher and the game make no online connections.";
const char* kJoinHelp = "Starts the game and enters the squad.";
const char* kLobbyAddHelp = "Sends a friend request.";
const char* kLobbyHelp = "Players in the Lobby and the public squads of your game version, one entry per player.";
const char* kHostingIntro = "Starting choices for the missions you host. They are only initial: you can still change them in the game, and the game then keeps its own choice until you restart it.";
const char* kHostingVisibilityHelp = "Who can join the missions you start. Use Game Setting keeps what the game's mission screen holds.";
const char* kHostingInvasionHelp = "Whether other players can invade the missions you start. Use Game Setting keeps what the game's mission screen holds.";
const char* kHostingRules = "Hardcore missions always allow invasion. Invite Only missions never do.";
const char* kHostingApplied = "Applied when the game starts with Online play on. Your saved game options are not changed.";
const char* kLobbyHiddenListHelp = "Public squads of your game version. Turn on Show me in Lobby to see the other players too.";
const char* kInvadeHelp = "Starts the game and enters the squad as its invader (player versus player). Only a verified "
                          "Normal character without cheats may invade; the host's game decides at the door.";
const char* kFindInvasionHelp = "Lists only the public squads of your game version you can invade. Choose one and press "
                                "Invade; nothing starts by itself. Press again to list every squad.";
const char* kNameHelp = "What other players see: up to 16 letters, digits, - or _.";
const char* kFriendCodeHelp = "Share this code so another player can add you.";
const char* kTestHelp = "Checks that you can reach the online service and that other players can reach you. Takes a few "
                        "seconds.";
const char* kUnreachable = "Cannot reach the online service right now. Run the Connection test for details.";
const char* kLobbyHiddenHelp =
    "Enable this option to let other Alienation players see your Online name and send you a friend request.";
const char* kLobbyShownHelp = "Other Alienation players can see your Online name and send you a friend request.";
const char* kLobbyEmpty = "No players or public squads are visible right now.";
constexpr float kLobbyListMinHeight = 180.0f;

bool OnWindows() { return net::host_platform() == "Windows"; }

float ButtonWidth(const char* label) {
    return ImGui::CalcTextSize(Tr(label)).x + ImGui::GetStyle().FramePadding.x * 2.0f;
}

LobbyLayout MeasureLobby(float scale) {
    LobbyLayout layout;
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    layout.gap = gap;
    layout.pad = std::round(5.0f * scale);
    layout.flag_width = std::round(ImGui::GetTextLineHeight() * 0.9f * 4.0f / 3.0f) + gap;
    layout.join_width = ButtonWidth("Join");
    layout.invade_width = ButtonWidth("Invade");
    float single = 0.0f;
    for (const char* label : {"Add Friend", "Pending", "Friend"}) single = std::max(single, ButtonWidth(label));
    layout.friend_width = std::max(single, ButtonWidth("Accept") + gap + ButtonWidth("Decline"));
    layout.actions_width = layout.join_width + layout.invade_width + layout.friend_width + gap * 2.0f;
    return layout;
}

// A disabled button's tooltip is its reason; an enabled one shows `help`. Invade is the one red accent of the list.
bool CompactButton(const char* label, float width, const std::string& blocker, const char* help, bool red) {
    const bool usable = blocker.empty();
    if (red && usable) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.60f, 0.14f, 0.14f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.74f, 0.18f, 0.18f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.48f, 0.10f, 0.10f, 1.0f));
    }
    ImGui::BeginDisabled(!usable);
    const bool pressed = ImGui::Button(Tr(label), ImVec2(width, 0));
    ImGui::EndDisabled();
    if (red && usable) ImGui::PopStyleColor(3);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        const std::string text = usable ? std::string(help ? help : "") : blocker;
        if (!text.empty()) ImGui::SetTooltip("%s", TrValue(text).c_str());
    }
    return pressed;
}

ImVec4 StateColor(const trg::Theme& t, ConnectionState state) {
    switch (state) {
    case ConnectionState::kConnected: return t.good_dot;
    case ConnectionState::kLimited:
    case ConnectionState::kConnecting: return t.accent;
    case ConnectionState::kNotReady: return t.warn_dot;
    case ConnectionState::kOffline: break;
    }
    return t.dim;
}

ImVec4 Mix(const ImVec4& a, const ImVec4& b, float t) {
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}

// A height of 0 fits the card to its content; any other scrolls inside it.
void BeginCard(const ImVec4& background, const ImVec4& border, float border_width, ImGuiChildFlags flags = 0,
               float height = 0.0f) {
    const float s = ImGui::GetFontSize() / trg::layout::kTextBody;
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10.0f * s);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, border_width * s);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f * s, 10.0f * s));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, background);
    ImGui::PushStyleColor(ImGuiCol_Border, border);
    ImGui::BeginChild("##card", ImVec2(-FLT_MIN, height),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding |
                          (height > 0.0f ? ImGuiChildFlags_None : ImGuiChildFlags_AutoResizeY) | flags);
}

void EndCard() {
    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
}

net::OnlineConfig ConfigOf(const trg::SettingsStore& settings) {
    net::OnlineConfig config = OnlineConfigOf(settings);
    net::apply_environment(config);
    return config;
}

bool AcceptButton(trg::Ui& ui, const char* id) {
    const trg::Theme& t = ui.theme();
    ImGui::PushStyleColor(ImGuiCol_Button, t.accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, t.accent_hot);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, t.accent);
    ImGui::PushStyleColor(ImGuiCol_Text, t.on_accent);
    const float mark = ImGui::GetFontSize() * 0.8f;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::Button(id);
    const ImVec2 pad = ImGui::GetStyle().FramePadding;
    ImGui::RenderCheckMark(ImGui::GetWindowDrawList(), ImVec2(at.x + pad.x, at.y + pad.y + ImGui::GetFontSize() * 0.1f),
                           ImGui::GetColorU32(t.on_accent), mark);
    ImGui::PopStyleColor(4);
    return clicked;
}

// The name, then the status line in the row's help style with "Incompatible" in the attention colour.
void FriendRow(trg::Ui& ui, const OnlinePlayer& player, const std::string& local_build) {
    const FriendStatus status = FriendStatusOf(player, local_build);
    ui.RowLeft(player.name.c_str());
    ImGui::PushFont(nullptr, trg::layout::kTextHelp);
    std::string status_text = status.text;
    const std::string presence = FriendPresence(player);
    if (status_text.rfind(presence, 0) == 0) {
        status_text.replace(0, presence.size(), Tr(presence));
    }
    ImGui::TextColored(ui.theme().dim, "%s", status_text.c_str());
    if (status.incompatible) {
        ImGui::SameLine(0.0f, 0.0f);
        ImGui::TextColored(ui.theme().dim, " \xC2\xB7 ");
        ImGui::SameLine(0.0f, 0.0f);
        ImGui::TextColored(ui.theme().warn_dot, "%s", Tr("Incompatible"));
    }
    ImGui::PopFont();
    ui.RowControl();
}

} // namespace

OnlinePage::~OnlinePage() {
    if (worker_.joinable()) worker_.join();
}

void OnlinePage::Tick(LauncherSettings& settings, const std::string& build, double now) {
    build_ = build;
    const net::OnlineConfig config = ConfigOf(settings);
    const bool on = config.enabled;
    if (on != was_on_) {
        was_on_ = on;
        ClearTest();
        tab_ = OnlineTab::kSettings;
    }
    ForgetConnectionTestWhenOff(settings, on);
    RecordFinishedTest(settings, on);
    online_on_ = on;
    if (const std::string text = settings.Get(kConnectionTestResultKey, ""); text != last_test_text_) {
        last_test_text_ = text;
        has_last_test_ = net::decode_connection_facts(text, last_test_, last_test_at_);
    }
    client_.Update(on, config, net::kOnlineGame, build, now);
    if (const std::optional<OnlineClient::PendingJoin> join = client_.TakeJoin()) StartJoin(*join);
}

// The game reads the pending join at start and enters the squad through the session, as when a PS4 game is started
// from an invitation.
void OnlinePage::StartJoin(const OnlineClient::PendingJoin& join) {
    std::error_code ec;
    std::filesystem::create_directories(user_dir_, ec);
    std::ofstream out(user_dir_ / net::kPendingJoinFile, std::ios::binary | std::ios::trunc);
    out << PendingJoinText(join.session, join.invitation, int64_t(std::time(nullptr)), join.invade);
    out.close();
    if (!out) {
        std::printf("Online: could not save the Join for the game\n");
        return;
    }
    std::printf("Online: %s %s's squad; starting the game\n",
                join.invade ? "Invade" : join.invitation.empty() ? "Join" : "invitation accepted, joining", join.who.c_str());
    play_request_ = join.who;
}

ConnectionStatus OnlinePage::Status() const {
    return ConnectionStatusOf(online_on_, client_.state().link, has_last_test_ ? &last_test_ : nullptr, testing_);
}

bool OnlinePage::PlayNeedsTest(const trg::SettingsStore& settings) const {
    const net::OnlineConfig config = ConfigOf(settings);
    return ConnectionTestNeeded(settings, config.enabled, testing_, net::connection_test_port(config));
}

void OnlinePage::RunTest(trg::Ui& ui) {
    if (testing_.exchange(true)) return;
    if (worker_.joinable()) worker_.join();
    const net::OnlineConfig config = ConfigOf(ui.settings());
    const uint16_t port = net::connection_test_port(config);
    worker_ = std::thread([this, config, port, user_dir = user_dir_, game = std::string(net::kOnlineGame)] {
        net::ConnectionReport report;
        try {
            const net::Identity identity = net::load_identity(user_dir);
            report = net::run_connection_test(config, identity, net::online_id(config.name, identity.account), game, port);
        } catch (const std::exception& e) {
            std::printf("Connection test: stopped: %s\n", e.what());
            testing_ = false;
            return;
        }
        for (const std::string& detail : report.details) std::printf("Connection test: %s\n", detail.c_str());
        std::printf("Connection test: %s\n", report.verdict.c_str());
        {
            std::lock_guard<std::mutex> lock(mutex_);
            test_ = {true, std::move(report), port};
        }
        testing_ = false;
    });
}

void OnlinePage::RecordFinishedTest(LauncherSettings& settings, bool online_on) {
    uint16_t port = 0;
    std::string result;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!test_.done || test_.recorded) return;
        test_.recorded = true;
        port = test_.port;
        result = net::encode_connection_facts(test_.report.facts, int64_t(std::time(nullptr)));
    }
    if (online_on && !RecordConnectionTest(settings, port, result)) {
        std::printf("Connection test: could not save that it finished\n");
    }
}

void OnlinePage::ClearTest() {
    std::lock_guard<std::mutex> lock(mutex_);
    test_ = {};
}

namespace {

constexpr char kCountryHelp[] =
    "The country your finished missions count for on the original Country ranking. It is only what you choose here, never "
    "taken from your connection. Not shared: your missions count for no country.";
constexpr char kStatisticsHelp[] =
    "Lets other players see your name, country, armor and level in the original UNX screens, and counts your results in the "
    "Rankings. Off keeps them private and out of every ranking; nothing is deleted.";

std::vector<trg::Option> CountryOptions() {
    std::vector<trg::Option> options{{"", "Not shared"}};
    for (const net::Country& country : net::map_countries()) options.push_back({country.code, country.name});
    return options;
}

} // namespace

void OnlinePage::Draw(trg::Ui& ui) {
    const OnlinePlaySwitch online = ResolveOnlinePlay(ui.settings().GetBool(kOnlineEnabledKey, false));
    const OnlineClient::State& state = client_.state();
    KeepClearOfScrollbar(std::floor(trg::layout::kContentPadding * ui.scale()));
    for (const OnlineSection section :
         OnlinePageSections(online.on, tab_, state.incoming.size(), state.invitations.size())) {
        switch (section) {
        case OnlineSection::kOnlinePlay: DrawOnlinePlay(ui, online); break;
        case OnlineSection::kTabs: DrawTabs(ui, state.incoming.size() + state.invitations.size()); break;
        case OnlineSection::kInvitations: DrawInvitations(ui); break;
        case OnlineSection::kStatusLine: DrawStatusLine(ui); break;
        case OnlineSection::kFriendRequests: DrawFriendRequests(ui); break;
        case OnlineSection::kOnlineName: ui.InputText("Online name", kNameHelp, kOnlineNameKey, net::kDefaultOnlineName); break;
        case OnlineSection::kUnxCountry: DrawCountry(ui); break;
        case OnlineSection::kUnxStatistics: ui.Toggle("Share statistics", kStatisticsHelp, kUnxStatisticsKey, true); break;
        case OnlineSection::kHostingPreferences: DrawHostingPreferences(ui); break;
        case OnlineSection::kFriendCode: DrawFriendCode(ui); break;
        case OnlineSection::kConnectionTest: DrawConnectionTest(ui); break;
        case OnlineSection::kFriends: DrawFriends(ui); break;
        case OnlineSection::kLobbyVisibility: DrawLobbyVisibility(ui); break;
        case OnlineSection::kLobbyList: DrawLobby(ui); break;
        }
    }
    ui.EndRows();
}

// The Worker's account profile is the authority: a sign-in brings its country into the launcher's copy, an account that
// never chose one takes the launcher's, and only a change made here afterwards is sent.
void OnlinePage::DrawCountry(trg::Ui& ui) {
    const OnlineClient::State& state = client_.state();
    trg::SettingsStore& settings = ui.settings();
    const auto local = [&] { return net::normalize_country(settings.Get(kUnxCountryKey, "")); };
    if (state.profile_known && !state.profile_saving) {
        if (state.profile_epoch != country_epoch_) {
            country_epoch_ = state.profile_epoch;
            if (!state.profile_country.empty() && local() != state.profile_country) {
                settings.Set(kUnxCountryKey, state.profile_country);
                settings.Save();
            } else if (state.profile_country.empty() && !state.profile_chosen && !local().empty()) {
                client_.SetCountry(local());
            } else if (state.profile_country.empty() && state.profile_chosen && !local().empty()) {
                settings.Set(kUnxCountryKey, "");
                settings.Save();
            }
            country_seen_ = local();
        } else if (local() != country_seen_) {
            country_seen_ = local();
            client_.SetCountry(country_seen_);
        }
    }
    ui.Combo("Country", kCountryHelp, kUnxCountryKey, "", CountryOptions());
    std::string text;
    if (state.profile_failed) text = Tr("Could not save the country to your online profile. Choose it again to retry.");
    else if (state.profile_saving) text = Tr("Saving the country to your online profile...");
    else if (!state.profile_known) text = Tr("Connect to the online service to save the country to your profile.");
    else if (state.profile_country.empty()) text = Tr("No country is saved in your online profile.");
    else {
        std::string name = state.profile_country;
        for (const net::Country& country : net::map_countries())
            if (state.profile_country == country.code) name = country.name;
        text = std::string(Tr("Saved in your online profile: ")) + name;
    }
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(state.profile_failed ? ui.theme().warn : ui.theme().dim, "%s", text.c_str());
    ImGui::PopTextWrapPos();
    ui.Spacer(4);
}

void OnlinePage::DrawOnlinePlay(trg::Ui& ui, const OnlinePlaySwitch& online) {
    if (!online.locked) {
        ui.Toggle("Online play", online.on ? kOnlineHelp : kOfflineHelp, kOnlineEnabledKey, false);
        return;
    }
    ui.Info("Online play", online.on ? "On" : "Off");
}

// Plain buttons so keyboard navigation and its highlight work as anywhere else on the page.
void OnlinePage::DrawTabs(trg::Ui& ui, size_t friend_requests) {
    ui.EndRows();
    ui.Spacer(4);
    const trg::Theme& t = ui.theme();
    const float s = ui.scale();
    const float left = ImGui::GetCursorScreenPos().x;
    const float width = ImGui::GetContentRegionAvail().x;
    float bottom = 0.0f;
    ImVec2 selected_min, selected_max;
    ImGui::PushFont(ui.fonts().semibold, trg::layout::kTextLabel);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(14.0f * s, 7.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, t.frame_hot);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, t.frame_active);
    for (const OnlineTab tab : kOnlineTabs) {
        const bool selected = tab == tab_;
        std::string label = Tr(OnlineTabLabel(tab));
        if (tab == OnlineTab::kFriends && friend_requests > 0) label += " (" + std::to_string(friend_requests) + ")";
        if (tab != kOnlineTabs[0]) ImGui::SameLine(0.0f, 0.0f);
        ImGui::PushID(static_cast<int>(tab));
        ImGui::PushStyleColor(ImGuiCol_Text, selected ? t.accent : t.dim);
        if (ImGui::Button(label.c_str())) tab_ = tab;
        ImGui::PopStyleColor();
        ImGui::PopID();
        const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
        bottom = max.y;
        if (selected) {
            selected_min = min;
            selected_max = max;
        }
    }
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar(3);
    ImGui::PopFont();
    // Pixel-aligned rectangles, as the row separators are: a long antialiased line is not drawn completely everywhere.
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float base = std::floor(bottom) - 1.0f;
    draw->AddRectFilled(ImVec2(left, base), ImVec2(left + width, base + 1.0f), trg::Col(t.border_row));
    const float thick = std::max(2.0f, std::round(2.0f * s));
    draw->AddRectFilled(ImVec2(selected_min.x, std::floor(bottom) - thick), ImVec2(selected_max.x, std::floor(bottom)),
                        trg::Col(t.accent));
    ui.Spacer(4);
}

void OnlinePage::DrawFriendRequests(trg::Ui& ui) {
    const std::vector<OnlinePlayer> incoming = client_.state().incoming;
    const trg::Theme& t = ui.theme();
    const float s = ui.scale();
    ui.Heading(FriendSectionTitle(Tr("Incoming requests"), incoming.size()).c_str());
    ui.Spacer(4);
    for (const OnlinePlayer& sender : incoming) {
        ImGui::PushID(("request" + sender.account).c_str());
        BeginCard(ImVec4(t.panel.x, t.panel.y, t.panel.z, 0.96f), ImVec4(t.accent.x, t.accent.y, t.accent.z, 0.55f), 1.0f);
        ImGui::PushFont(ui.fonts().semibold, 0.0f);
        ImGui::TextUnformatted(Tr("New friend request"));
        ImGui::PopFont();
        ImGui::PushStyleColor(ImGuiCol_Text, t.dim);
        ImGui::TextUnformatted((sender.name + Tr(" wants to be your friend")).c_str());
        ImGui::PopStyleColor();
        ImGui::Dummy(ImVec2(0, 2.0f * s));
        if (AcceptButton(ui, Tr("     Accept"))) client_.Accept(sender.account);
        ImGui::SameLine();
        if (ImGui::Button(Tr("Decline"))) client_.Decline(sender.account);
        EndCard();
        ImGui::PopID();
        ui.Spacer(4);
    }
}

void OnlinePage::DrawInvitations(trg::Ui& ui) {
    const std::vector<SquadInvitation> invitations = client_.state().invitations;
    const trg::Theme& t = ui.theme();
    const float s = ui.scale();
    ui.Spacer(4);
    for (const SquadInvitation& invitation : invitations) {
        ImGui::PushID(("invite" + invitation.invitation).c_str());
        BeginCard(ImVec4(t.panel.x, t.panel.y, t.panel.z, 0.96f), ImVec4(t.accent.x, t.accent.y, t.accent.z, 0.55f), 1.0f);
        ImGui::PushFont(ui.fonts().semibold, 0.0f);
        ImGui::TextUnformatted((invitation.name + Tr(" invited you to their squad")).c_str());
        ImGui::PopFont();
        ImGui::PushStyleColor(ImGuiCol_Text, t.dim);
        ImGui::TextUnformatted(TrValue(SquadInvitationText(invitation, build_)).c_str());
        ImGui::PopStyleColor();
        ImGui::Dummy(ImVec2(0, 2.0f * s));
        const bool can_accept = CanAcceptInvitation(invitation, build_);
        ImGui::BeginDisabled(!can_accept);
        if (AcceptButton(ui, Tr("     Accept and play"))) client_.AcceptInvitation(invitation.invitation);
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(Tr("Decline"))) client_.DeclineInvitation(invitation.invitation);
        EndCard();
        ImGui::PopID();
        ui.Spacer(4);
    }
}

void OnlinePage::DrawFriendCode(trg::Ui& ui) {
    const OnlineClient::State& state = client_.state();
    ui.RowEmphasized("Your friend code", kFriendCodeHelp);
    ImGui::AlignTextToFramePadding();
    if (state.friend_code.empty()) {
        ImGui::TextDisabled("%s", Tr(state.link == OnlineClient::Link::kUnreachable ? "Not available right now"
                                                                                    : "Connecting..."));
        return;
    }
    ImGui::PushFont(ui.fonts().semibold, trg::layout::kTextLabel);
    ImGui::TextUnformatted(state.friend_code.c_str());
    ImGui::PopFont();
    ImGui::SameLine();
    if (ImGui::Button(Tr("Copy"), ImVec2(-FLT_MIN, 0))) {
        ImGui::SetClipboardText(state.friend_code.c_str());
        ui.SetStatus("Friend code copied.");
    }
}

bool OnlinePage::DrawRequiredTestRow(trg::Ui& ui, const ConnectionTestLook& look, const char* button, bool focus) {
    ui.RowLeft("Connection test", kTestHelp);
    ImGui::PushFont(ui.fonts().semibold, 0.0f);
    ImGui::TextColored(ui.theme().accent, "%s", Tr(look.required_text));
    ImGui::PopFont();
    ui.RowControl();
    ImGui::PushID("Connection test");
    if (focus) ImGui::SetKeyboardFocusHere();
    const bool clicked = look.primary_button ? ui.AccentButton(button) : ImGui::Button(button, ImVec2(-FLT_MIN, 0));
    ImGui::PopID();
    return clicked;
}

void OnlinePage::DrawConnectionTest(trg::Ui& ui) {
    const bool testing = testing_;
    const ConnectionTestLook look = ConnectionTestLookOf(PlayNeedsTest(ui.settings()));
    const char* button = Tr(testing ? "Testing..." : "Run test");
    const bool point = look.panel && pointed_;
    pointed_ = false;
    bool run = false;
    if (look.panel) {
        const trg::Theme& t = ui.theme();
        ui.EndRows();
        if (point) {
            pointed_at_ = ImGui::GetTime();
            ImGui::SetScrollHereY(0.3f);
        }
        const float emphasis = ConnectionTestEmphasis(ImGui::GetTime() - pointed_at_);
        const ImVec4 background = Mix(ImVec4(t.panel.x, t.panel.y, t.panel.z, 0.96f),
                                      ImVec4(t.accent.x, t.accent.y, t.accent.z, 0.96f), 0.06f + 0.12f * emphasis);
        const ImVec4 border = Mix(ImVec4(t.accent.x, t.accent.y, t.accent.z, 0.85f),
                                  ImVec4(t.accent_hot.x, t.accent_hot.y, t.accent_hot.z, 1.0f), emphasis);
        ui.Spacer(4);
        ImGui::PushID("connection-test");
        BeginCard(background, border, 1.5f + 1.5f * emphasis, ImGuiChildFlags_NavFlattened);
        run = DrawRequiredTestRow(ui, look, button, point);
        ui.EndRows();
        if (testing) {
            if (const char* note = ConnectionTestRunningNote(OnWindows())) ui.Help(Tr(note));
        }
        EndCard();
        ImGui::PopID();
        ui.Spacer(4);
    } else {
        run = ui.ButtonRow("Connection test", kTestHelp, button);
    }
    if (run && !testing) RunTest(ui);
    ui.EndRows();
    DrawStatusRows(ui, Status());
    ui.Spacer();
}

void OnlinePage::DrawStatusLine(trg::Ui& ui) {
    const ConnectionStatus status = Status();
    const trg::Theme& t = ui.theme();
    const float size = ImGui::GetFontSize();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(at.x + size * 0.3f, at.y + size * 0.55f), size * 0.3f,
                                                ImGui::GetColorU32(StateColor(t, status.state)));
    ImGui::Dummy(ImVec2(size * 0.6f, size));
    ImGui::SameLine();
    ImGui::PushFont(ui.fonts().semibold, 0.0f);
    ImGui::TextColored(StateColor(t, status.state), "%s", Tr(ConnectionStateText(status.state)));
    ImGui::PopFont();
    ImGui::SameLine();
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(t.dim, "%s", TrValue(status.headline).c_str());
    ImGui::PopTextWrapPos();
    ui.Spacer(4);
}

// One row per area: its name, its status in the status colour, then what was measured.
void OnlinePage::DrawStatusRows(trg::Ui& ui, const ConnectionStatus& status) {
    using Mark = net::ConnectionReport::Mark;
    const trg::Theme& t = ui.theme();
    const std::string title = std::string(Tr("Connection status")) + ": " + Tr(ConnectionStateText(status.state));
    ui.Heading(title.c_str());
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(StateColor(t, status.state), "%s", TrValue(status.headline).c_str());
    ImGui::PopTextWrapPos();
    if (status.tested) {
        ImGui::PushFont(nullptr, trg::layout::kTextHelp);
        ImGui::TextColored(t.dim, "%s", TrValue(TestedAgoText(int64_t(std::time(nullptr)) - last_test_at_)).c_str());
        ImGui::PopFont();
    }
    ui.Spacer(4);
    const float label_width = ImGui::CalcTextSize(Tr("Router")).x * 1.6f;
    const float status_width = std::max(ImGui::CalcTextSize(Tr("Connecting")).x, ImGui::CalcTextSize(Tr("Not tested")).x) +
                               ImGui::GetStyle().ItemSpacing.x * 2.0f;
    for (const ConnectionStatusRow& row : status.rows) {
        const bool measured = std::string(row.status) != "Not tested";
        const ImVec4 color = !measured                ? t.dim
                             : row.mark == Mark::kOk   ? t.good_dot
                             : row.mark == Mark::kNote ? t.accent
                                                       : t.warn_dot;
        const float left = ImGui::GetCursorPosX();
        ImGui::PushFont(ui.fonts().semibold, 0.0f);
        ImGui::TextUnformatted(Tr(row.label.c_str()));
        ImGui::PopFont();
        ImGui::SameLine(left + label_width);
        ImGui::TextColored(color, "%s", Tr(row.status));
        ImGui::SameLine(left + label_width + status_width);
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(t.dim, "%s", TrValue(row.text).c_str());
        ImGui::PopTextWrapPos();
    }
}

void OnlinePage::DrawFriends(trg::Ui& ui) {
    const OnlineClient::State state = client_.state();
    if (state.link == OnlineClient::Link::kUnreachable) {
        ui.Help(kUnreachable);
    } else if (!state.notice.empty()) {
        ui.Help(TrValue(state.notice).c_str());
    }
    ui.Row("Add a friend", "Their friend code, for example ABCD-EFGH.");
    const char* send = Tr("Send request");
    const float send_width = ImGui::CalcTextSize(send).x + ImGui::GetStyle().FramePadding.x * 2.0f;
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - send_width - ImGui::GetStyle().ItemSpacing.x);
    ImGui::InputTextWithHint("##add_code", "XXXX-XXXX", add_code_, sizeof(add_code_), ImGuiInputTextFlags_CharsUppercase);
    ImGui::SameLine();
    if (ImGui::Button(send) && add_code_[0]) {
        client_.AddFriend(add_code_);
        add_code_[0] = 0;
    }
    if (!state.outgoing.empty()) {
        ui.EndRows();
        ui.Heading(FriendSectionTitle(Tr("Outgoing requests"), state.outgoing.size()).c_str());
    }
    for (const OnlinePlayer& r : state.outgoing) {
        ui.Row(r.name.c_str(), "Not a friend yet: your request is waiting for an answer.");
        ImGui::PushID(("out" + r.account).c_str());
        if (ImGui::Button(Tr("Cancel request"), ImVec2(-FLT_MIN, 0))) client_.Decline(r.account);
        ImGui::PopID();
    }
    ui.EndRows();
    ui.Heading(FriendSectionTitle(Tr("Friends"), state.friends.size()).c_str());
    for (const OnlinePlayer& f : state.friends) {
        FriendRow(ui, f, build_);
        ImGui::PushID(("f" + f.account).c_str());
        if (CanJoinFriend(f, build_)) {
            const float gap = ImGui::GetStyle().ItemSpacing.x;
            const float half = (ImGui::GetContentRegionAvail().x - gap) * 0.5f;
            if (ui.AccentButton(Tr("Join"), ImVec2(half, 0))) client_.Join(f.session, f.name);
            ImGui::SameLine(0.0f, gap);
            if (ImGui::Button(Tr("Remove"), ImVec2(half, 0))) client_.Remove(f.account);
        } else if (ImGui::Button(Tr("Remove"), ImVec2(-FLT_MIN, 0))) {
            client_.Remove(f.account);
        }
        ImGui::PopID();
    }
    if (state.fetched && state.friends.empty()) {
        ui.EndRows();
        ui.Help("No friends yet. Share your friend code, or add a friend's code above.");
        ui.Help(kFriendsOnlyByRequest);
    }
    ui.EndRows();
}

void OnlinePage::DrawHostingPreferences(trg::Ui& ui) {
    ui.Heading(Tr("Hosting Preferences"));
    ui.Help(kHostingIntro);
    ui.Combo("Default Visibility", kHostingVisibilityHelp, kHostingVisibilityKey, net::kHostingGame,
             {{net::kHostingGame, "Use Game Setting"}, {net::kHostingPublic, "Public"}, {net::kHostingFriends, "Friends Only"},
              {net::kHostingInvite, "Invite Only"}});
    ui.Combo("Allow Invasion", kHostingInvasionHelp, kHostingInvasionKey, net::kHostingGame,
             {{net::kHostingGame, "Use Game Setting"}, {net::kHostingOn, "On"}, {net::kHostingOff, "Off"}});
    ui.EndRows();
    ui.Help(kHostingRules);
    ui.Help(kHostingApplied);
}

void OnlinePage::DrawLobbyVisibility(trg::Ui& ui) {
    const bool visible = ui.settings().GetBool(kLobbyVisibleKey, false);
    ui.Toggle("Show me in Lobby", visible ? kLobbyShownHelp : kLobbyHiddenHelp, kLobbyVisibleKey, false, "Off", "On");
    ui.EndRows();
}

void OnlinePage::DrawLobbyFlag(trg::Ui& ui, const std::string& country, float line) {
    const float height = std::round(line * 0.9f);
    const ImVec2 size(std::round(height * 4.0f / 3.0f), height);
    ImTextureID texture{};
    if (flag_ && !country.empty()) texture = flag_(country, int(size.y + 0.5f));
    if (texture != ImTextureID{}) {
        ImGui::Image(ImTextureRef(texture), size);
    } else if (!country.empty()) {
        std::string code = country;
        for (char& c : code) c = char(std::toupper(static_cast<unsigned char>(c)));
        ImGui::TextColored(ui.theme().dim, "%s", code.c_str());
    } else {
        ImGui::Dummy(size);
    }
}

// The entry's two status lines: the plain primary line, then one coloured indicator after another, each with its small
// mark; an indicator that does not fit moves to the next line.
void OnlinePage::DrawLobbyStatus(trg::Ui& ui, const LobbyEntryLines& lines, float left, float right) {
    const trg::Theme& t = ui.theme();
    ImGui::PushFont(nullptr, trg::layout::kTextHelp);
    ImGui::PushTextWrapPos(right);
    ImGui::TextColored(t.dim, "%s", TrValue(lines.primary).c_str());
    ImGui::PopTextWrapPos();
    const float line = ImGui::GetTextLineHeight();
    const float mark = std::round(line * 0.82f);
    const float gap = std::round(4.0f * ui.scale());
    const char* separator = " \xC2\xB7 ";
    const float separator_width = ImGui::CalcTextSize(separator).x;
    float x = left;
    bool line_start = true;
    for (const LobbyIndicator& indicator : lines.indicators) {
        const std::string text = TrValue(indicator.text);
        const float width = ImGui::CalcTextSize(text.c_str()).x + (indicator.mark == LobbyMark::kNone ? 0.0f : mark + gap);
        if (!line_start && x + separator_width + width > right) {
            ImGui::NewLine();
            line_start = true;
            x = left;
        }
        if (line_start) {
            ImGui::SetCursorPosX(left);
        } else {
            ImGui::SameLine(0.0f, 0.0f);
            ImGui::TextColored(t.dim, "%s", separator);
            ImGui::SameLine(0.0f, 0.0f);
            x += separator_width;
        }
        const ImVec4 color = indicator.tone == LobbyTone::kGood     ? t.good_dot
                             : indicator.tone == LobbyTone::kWarn   ? t.warn_dot
                             : indicator.tone == LobbyTone::kDanger ? ImVec4(0.93f, 0.33f, 0.31f, 1.0f)
                                                                    : t.dim;
        if (indicator.mark != LobbyMark::kNone) {
            const ImVec2 at = ImGui::GetCursorScreenPos();
            const Icon icon = indicator.mark == LobbyMark::kSwords   ? Icon::kSwords
                              : indicator.mark == LobbyMark::kShield ? Icon::kShield
                                                                     : Icon::kClock;
            DrawIcon(ImGui::GetWindowDrawList(), ImVec2(at.x, at.y + (line - mark) * 0.5f), mark, icon, trg::Col(color));
            ImGui::Dummy(ImVec2(mark, line));
            ImGui::SameLine(0.0f, gap);
        }
        ImGui::TextColored(color, "%s", text.c_str());
        x += width;
        line_start = false;
    }
    ImGui::PopFont();
}

void OnlinePage::DrawLobbyEntry(trg::Ui& ui, const LobbyEntry& entry, const OnlineClient::State& state, const LobbyLayout& layout) {
    const LobbyEntryActions actions = LobbyEntryActionsOf(entry, state.invasion_version, build_);
    ImGui::PushID((entry.player + "|" + entry.room.session + "|" + entry.name).c_str());
    const float x0 = ImGui::GetCursorPosX();
    const float y0 = ImGui::GetCursorPosY() + layout.pad;
    const float avail = ImGui::GetContentRegionAvail().x;
    const float text_right = x0 + std::max(avail - layout.actions_width - layout.gap * 2.0f, 140.0f * ui.scale());

    ImGui::SetCursorPos(ImVec2(x0, y0));
    DrawLobbyFlag(ui, entry.country, ImGui::GetTextLineHeight());
    ImGui::SameLine(x0 + layout.flag_width);
    ImGui::PushFont(ui.fonts().semibold, 0.0f);
    ImGui::TextUnformatted(entry.name.c_str());
    ImGui::PopFont();
    ImGui::SetCursorPosX(x0 + layout.flag_width);
    DrawLobbyStatus(ui, LobbyEntryLinesOf(entry), x0 + layout.flag_width, text_right);
    const float text_height = ImGui::GetCursorPosY() - y0 - ImGui::GetStyle().ItemSpacing.y;
    const float frame = ImGui::GetFrameHeight();

    ImGui::SetCursorPos(ImVec2(x0 + avail - layout.actions_width, y0 + std::max(0.0f, (text_height - frame) * 0.5f)));
    if (CompactButton("Join", layout.join_width, actions.join_blocker, kJoinHelp, false)) client_.Join(entry.room.session, entry.name);
    ImGui::SameLine(0.0f, layout.gap);
    if (CompactButton("Invade", layout.invade_width, actions.invade_blocker, kInvadeHelp, true)) {
        client_.Invade(entry.room.session, entry.name);
    }
    ImGui::SameLine(0.0f, layout.gap);
    const LobbyAction& action = actions.friend_action;
    if (action.decline && action.enabled) {
        const float half = (layout.friend_width - layout.gap) * 0.5f;
        if (CompactButton(action.text, half, {}, nullptr, false)) client_.RequestFromLobby(entry.player);
        ImGui::SameLine(0.0f, layout.gap);
        if (CompactButton("Decline", half, {}, nullptr, false)) client_.DeclineFromLobby(entry.player);
    } else {
        std::string blocker = actions.friend_blocker;
        if (blocker.empty() && !action.enabled) {
            blocker = entry.relation == LobbyRelation::kFriend ? "Already your friend." : "Your friend request is waiting for an answer.";
        }
        if (CompactButton(action.text, layout.friend_width, blocker, kLobbyAddHelp, false)) client_.RequestFromLobby(entry.player);
    }

    ImGui::SetCursorPos(ImVec2(x0, y0 + std::max(text_height, frame) + layout.pad));
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
    ImGui::PopID();
}

void OnlinePage::DrawLobbyHeader(trg::Ui& ui, const OnlineClient::State& state, size_t count) {
    const std::string title = std::string(Tr("Lobby")) + " (" + std::to_string(count) + ")";
    ui.Heading(title.c_str());
    const float title_height = ImGui::GetItemRectSize().y;
    const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    const ImGuiStyle& style = ImGui::GetStyle();
    const char* idle = Tr("Refresh lobby");
    const char* busy = Tr("Refreshing...");
    const float button_width = std::max(ImGui::CalcTextSize(idle).x, ImGui::CalcTextSize(busy).x) + style.FramePadding.x * 2.0f;
    const float find_width = std::max({ButtonWidth("Find Invasion"), ButtonWidth("Stop search"), ButtonWidth("Show all squads")});
    float left = right - button_width - style.ItemSpacing.x - find_width;
    ImGui::SameLine();
    const float line = ImGui::GetCursorPosY();
    if (state.lobby_fetched) {
        const double now = ImGui::GetTime();
        const int minutes = static_cast<int>((now - state.lobby_updated_at) / 60.0);
        if (minutes != updated_minutes_) {
            updated_minutes_ = minutes;
            updated_text_ = TrValue(LobbyUpdatedText(minutes));
        }
        ImGui::PushFont(nullptr, trg::layout::kTextHelp);
        const ImVec2 text = ImGui::CalcTextSize(updated_text_.c_str());
        left -= text.x + style.ItemSpacing.x;
        ImGui::SameLine(left);
        ImGui::SetCursorPosY(line + (title_height - text.y) * 0.5f);
        ImGui::TextColored(ui.theme().dim, "%s", updated_text_.c_str());
        ImGui::PopFont();
    }
    const bool finding = client_.FindingInvasion();
    const bool filtering = state.invasion_filter;
    std::string find_blocker;
    if (state.link != OnlineClient::Link::kUp) find_blocker = "The lobby is not connected.";
    else if (build_.empty()) find_blocker = "Install the game to see its public squads.";
    else if (state.invasion_version < 1) find_blocker = "The lobby does not offer Invasion yet.";
    ImGui::SameLine(right - button_width - style.ItemSpacing.x - find_width);
    ImGui::SetCursorPosY(line + (title_height - ImGui::GetFrameHeight()) * 0.5f);
    ImGui::PushID("find_invasion");
    const char* find_label = finding ? "Stop search" : filtering ? "Show all squads" : "Find Invasion";
    if (CompactButton(find_label, find_width, finding || filtering ? std::string() : find_blocker, kFindInvasionHelp,
                      !finding && !filtering)) {
        client_.FindInvasion(ImGui::GetTime());
    }
    ImGui::PopID();
    const bool refreshing = client_.LobbyRefreshing();
    ImGui::SameLine(right - button_width);
    ImGui::SetCursorPosY(line + (title_height - ImGui::GetFrameHeight()) * 0.5f);
    ImGui::BeginDisabled(refreshing || state.link != OnlineClient::Link::kUp);
    if (ImGui::Button((std::string(refreshing ? busy : idle) + "###refresh_lobby").c_str(), ImVec2(button_width, 0))) {
        client_.RefreshLobby(ImGui::GetTime());
        client_.RefreshRooms(ImGui::GetTime());
    }
    ImGui::EndDisabled();
}

void OnlinePage::DrawLobbyList(trg::Ui& ui, const OnlineClient::State& state, const std::vector<LobbyEntry>& entries, bool visible) {
    const trg::Theme& t = ui.theme();
    const float s = ui.scale();
    ui.Spacer(4);
    const float height = std::max(ImGui::GetContentRegionAvail().y - 2.0f * s, kLobbyListMinHeight * s);
    ImGui::PushID("lobby-list");
    BeginCard(ImVec4(t.panel.x, t.panel.y, t.panel.z, 0.96f), t.border_panel, 1.0f, ImGuiChildFlags_NavFlattened, height);
    const bool waiting = (visible && !state.lobby_fetched && state.lobby_problem.empty()) ||
                         (!state.rooms_fetched && state.rooms_problem.empty());
    if (!entries.empty()) {
        const LobbyLayout layout = MeasureLobby(s);
        for (const LobbyEntry& entry : entries) DrawLobbyEntry(ui, entry, state, layout);
        ui.EndRows();
    } else if (state.link != OnlineClient::Link::kUnreachable) {
        ui.Help(waiting ? "Connecting..." : kLobbyEmpty);
    }
    if (state.lobby_fetched && state.lobby_total > state.lobby.size()) {
        ui.Help(TrValue(std::to_string(state.lobby_total - state.lobby.size()) + " more players are not shown.").c_str());
    }
    if (state.rooms_fetched && state.rooms_total > state.rooms.size()) {
        ui.Help(TrValue(std::to_string(state.rooms_total - state.rooms.size()) + " more rooms are not shown.").c_str());
    }
    if (state.rooms_fetched && state.rooms_incompatible) {
        ui.Help(TrValue(std::to_string(state.rooms_incompatible) +
                        " rooms of another game version or region are hidden: players only meet on the same game build.")
                    .c_str());
    }
    EndCard();
    ImGui::PopID();
}

void OnlinePage::DrawLobby(trg::Ui& ui) {
    client_.WatchLobby(ImGui::GetTime());
    const OnlineClient::State state = client_.state();
    const bool visible = ui.settings().GetBool(kLobbyVisibleKey, false);
    const std::vector<LobbyEntry> entries = state.invasion_filter
                                                ? InvasionLobby(state.lobby, state.rooms, state.invasion_version, build_)
                                                : MergeLobby(state.lobby, state.rooms);
    DrawLobbyHeader(ui, state, entries.size());
    if (state.link == OnlineClient::Link::kUnreachable) {
        ui.Help(kUnreachable);
    } else if (build_.empty()) {
        ui.Help("Install the game to see its public squads.");
    } else if (!state.lobby_problem.empty()) {
        ui.Help(TrValue(state.lobby_problem).c_str());
    } else if (!state.rooms_problem.empty()) {
        ui.Help(TrValue(state.rooms_problem).c_str());
    } else if (!state.find_status.empty()) {
        ui.Help(TrValue(state.find_status).c_str());
    } else if (!state.notice.empty()) {
        ui.Help(TrValue(state.notice).c_str());
    } else {
        ui.Help(visible ? kLobbyHelp : kLobbyHiddenListHelp);
    }
    DrawLobbyList(ui, state, entries, visible);
}

} // namespace aln
