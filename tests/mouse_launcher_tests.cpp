// The launcher's own Controls page, drawn by the launcher's code on Dear ImGui without a window or a renderer: the Mouse
// section with the mouse, the keyboard and a controller, what it saves for the game and for F1, and its layout.
#include "launcher.cpp"
#include "mutant_switch.h"

#include <cmath>
#include <set>
#include <sstream>
#include <stdexcept>

#include "aln_settings.h"
#include "drawn_text.h"
#include "test_temp_dir.h"

namespace fs = std::filesystem;

#define NEED(condition, seen) \
    do { \
        if (!(condition)) return seen; \
    } while (0)
#define STEP(call) \
    do { \
        if (std::string seen = call; !seen.empty()) return seen; \
    } while (0)

// ---- The window and the lobby link: neither exists here ----

namespace aln {
void ShowNativeError(const std::string&, const std::string&) {}
bool LauncherHost::Open(const HostOptions&) { return false; }
void LauncherHost::Show() {}
void LauncherHost::Close() {}
bool LauncherHost::WaitForFrame() { return false; }
bool LauncherHost::Focused() const { return true; }
void LauncherHost::BeginFrame() {}
void LauncherHost::EndFrame(const ImVec4&, const char*) {}
bool LauncherHost::Fullscreen() const { return false; }
void LauncherHost::SetFullscreen(bool) {}
std::optional<WindowState> LauncherHost::State() const { return std::nullopt; }
ImTextureID LauncherHost::CreateTexture(const uint8_t*, int, int) { return ImTextureID(2); }
void LauncherHost::DestroyTexture(ImTextureID) {}
void LauncherHost::LogPlacement(std::string_view, const WindowPlacement&) const {}

OnlinePage::~OnlinePage() = default;
void OnlinePage::Tick(LauncherSettings&, const std::string&, double) {}
bool OnlinePage::PlayNeedsTest(const trg::SettingsStore&) const { return false; }
void OnlinePage::Draw(trg::Ui&) {}
} // namespace aln

// ---- What Dear ImGui tells about its items ----

namespace {
struct Item {
    ImGuiID id;
    std::string window, label;
    ImRect box;
};
std::vector<Item> g_items;
std::map<ImGuiID, std::string> g_labels; // Dear ImGui names an item only while it is in view
} // namespace

void ImGuiTestEngineHook_ItemAdd(ImGuiContext* context, ImGuiID id, const ImRect& box, const ImGuiLastItemData*) {
    const auto known = g_labels.find(id);
    if (id && context->CurrentWindow) g_items.push_back({id, context->CurrentWindow->Name, known == g_labels.end() ? "" : known->second, box});
}
void ImGuiTestEngineHook_ItemInfo(ImGuiContext*, ImGuiID id, const char* label, ImGuiItemStatusFlags) {
    for (auto item = g_items.rbegin(); item != g_items.rend(); ++item) {
        if (item->id == id) {
            item->label = g_labels[id] = label ? label : "";
            return;
        }
    }
}
void ImGuiTestEngineHook_Log(ImGuiContext*, const char*, ...) {}
const char* ImGuiTestEngine_FindItemDebugLabel(ImGuiContext*, ImGuiID) { return ""; }

namespace {

using aln::kMouseEnabledKey;

std::string ReadFile(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    std::stringstream text;
    text << file.rdbuf();
    return text.str();
}

// ---- One open launcher ----

class Opened {
public:
    Opened(const fs::path& folder, int width, int height, float scale, bool linux_font)
        : user_((folder / "user").string()), logs_((folder / "logs").string()), settings(folder / "alienation.ini") {
        config_.user_dir = user_.c_str();
        config_.logs_dir = logs_.c_str();
        context_ = ImGui::CreateContext();
        GImGui->TestEngineHookItems = true;
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_HasGamepad;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        Size(width, height, scale);
        app_ = std::make_unique<aln::LauncherApp>(config_, settings, aln::GamePaths{folder / "game", folder / "image"}, aln::GameCheck{});
        app_->fonts_ = linux_font ? DejaVu() : trg::LoadSystemFonts(trg::layout::kTextBody);
        app_->online_page_ = std::make_unique<aln::OnlinePage>(folder / "user");
        app_->incident_page_ = std::make_unique<aln::IncidentPage>(app_->IncidentPlaces());
        trg::SetTranslator(&aln::TranslateLauncherText);
        app_->launcher_ = std::make_unique<trg::Launcher>(app_->MakeConfig());
        app_->launcher_->GoToPage(app_->launcher_->FindPage("Controls"));
        Frame(4);
        if (!Body()) throw std::runtime_error("the Controls page did not open");
        ReadPage();
    }
    ~Opened() {
        g_labels.clear();
        app_.reset();
        ImGui::DestroyContext(context_);
    }
    Opened(const Opened&) = delete;
    Opened& operator=(const Opened&) = delete;

    // What a Linux desktop shows, its bold missing; wider than Segoe UI.
    static trg::Fonts DejaVu() {
        trg::Fonts fonts;
        fonts.size = trg::layout::kTextBody;
        fonts.regular = ImGui::GetIO().Fonts->AddFontFromFileTTF(ALN_SOURCE_DIR "/gpu/third_party/fonts/DejaVuSans.ttf", fonts.size);
        fonts.semibold = fonts.bold = fonts.regular;
        return fonts;
    }

    void Size(int width, int height, float scale) {
        ImGui::GetIO().DisplaySize = ImVec2(float(width), float(height));
        ImGui::GetStyle().FontScaleDpi = scale;
        scale_ = scale;
    }

    void Frame(int count = 1) {
        for (int i = 0; i < count; ++i) {
            ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
            g_items.clear();
            ImGui::NewFrame();
            outcome = app_->Frame();
            ImGui::Render();
            for (ImTextureData* texture : *ImGui::GetDrawData()->Textures) {
                if (texture->Status == ImTextureStatus_WantCreate || texture->Status == ImTextureStatus_WantUpdates) {
                    texture->SetTexID(ImTextureID(1));
                    texture->SetStatus(ImTextureStatus_OK);
                } else if (texture->Status == ImTextureStatus_WantDestroy) {
                    texture->SetTexID(ImTextureID_Invalid);
                    texture->SetStatus(ImTextureStatus_Destroyed);
                }
            }
        }
    }

    ImGuiWindow* Body() const {
        for (ImGuiWindow* window : GImGui->Windows)
            if (window->Active && std::strstr(window->Name, "/##page_body_")) return window;
        return nullptr;
    }
    // The open list or question, over the page.
    ImGuiWindow* Popup() const {
        return GImGui->OpenPopupStack.Size ? GImGui->OpenPopupStack.back().Window : nullptr;
    }

    // Dear ImGui gives a closed list no name.
    std::vector<Item> ItemsIn(ImGuiWindow* window) const {
        std::vector<Item> items;
        for (const Item& item : g_items) {
            if (!window || item.window != window->Name || item.label.rfind("##", 0) == 0 || item.id == window->ID) continue;
            if (item.id != ImGui::GetWindowScrollbarID(window, ImGuiAxis_Y) && item.id != ImGui::GetWindowScrollbarID(window, ImGuiAxis_X)) items.push_back(item);
        }
        return items;
    }

    // The Mouse section's own controls: from its header to the next one.
    std::vector<Item> Mouse() const {
        std::vector<Item> items = ItemsIn(Body());
        const auto labelled = [](const char* label) { return [label](const Item& item) { return item.label == label; }; };
        const auto first = std::find_if(items.begin(), items.end(), labelled("Mouse"));
        return {first, std::find_if(first, items.end(), labelled("Keyboard controls"))};
    }

    // Passes the whole page by once, so that every control's name is known.
    void ReadPage() {
        const float from = Body()->Scroll.y;
        for (float y = 0.0f;; y += Body()->InnerRect.GetHeight() * 0.8f) {
            ImGui::SetScrollY(Body(), std::min(y, Body()->ScrollMax.y));
            Frame(2);
            if (y >= Body()->ScrollMax.y) break;
        }
        ImGui::SetScrollY(Body(), from);
        Frame(2);
    }

    void ScrollTo(const ImRect& box) {
        ImGuiWindow* body = Body();
        const float to = body->Scroll.y + box.GetCenter().y - body->InnerRect.GetCenter().y;
        ImGui::SetScrollY(body, std::clamp(to, 0.0f, body->ScrollMax.y));
        Frame(2);
    }

    void Point(ImVec2 at) {
        ImGui::GetIO().AddMousePosEvent(at.x, at.y);
        Frame(2);
    }
    void Click(ImVec2 at) {
        Point(at);
        ImGui::GetIO().AddMouseButtonEvent(0, true);
        Frame();
        ImGui::GetIO().AddMouseButtonEvent(0, false);
        Frame(3);
    }
    // The section's control number `index`: 0 its header, 1 Off, 2 On, then one list per input and the reset.
    bool ClickMouse(size_t index) {
        if (index >= Mouse().size()) return false;
        ScrollTo(Mouse()[index].box);
        Click(Mouse()[index].box.GetCenter());
        if (!Popup()) ReadPage();
        return true;
    }
    bool ClickIn(ImGuiWindow* window, const std::string& label) {
        for (int turn = 0; turn < 40 && window; ++turn) {
            for (const Item& item : ItemsIn(window)) {
                if (item.label != label) continue;
                if (window->InnerRect.Contains(item.box.GetCenter())) {
                    Click(item.box.GetCenter());
                    return true;
                }
                ImGui::GetIO().AddMousePosEvent(window->InnerRect.GetCenter().x, window->InnerRect.GetCenter().y);
                ImGui::GetIO().AddMouseWheelEvent(0.0f, item.box.Min.y > window->InnerRect.Max.y ? -1.0f : 1.0f);
                break;
            }
            Frame(2);
        }
        return false;
    }
    void Key(ImGuiKey key) {
        ImGui::GetIO().AddKeyEvent(key, true);
        Frame();
        ImGui::GetIO().AddKeyEvent(key, false);
        Frame(3);
    }
    void Save() {
        ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, true);
        Key(ImGuiKey_S);
        ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, false);
        Frame(2);
    }

    // The control the keyboard or the controller is on, by its place in the section; -1 outside it.
    int Focused() const {
        const std::vector<Item> mouse = Mouse();
        for (size_t i = 0; i < mouse.size(); ++i)
            if (mouse[i].id == GImGui->NavId) return int(i);
        return -1;
    }
    aln::LauncherApp& App() { return *app_; }
    float Scale() const { return scale_; }

private:
    std::string user_, logs_;
    AlnLauncherConfig config_{};
    ImGuiContext* context_ = nullptr;
    float scale_ = 1.0f;

public:
    aln::LauncherSettings settings;
    aln::Outcome outcome = aln::Outcome::kRunning;

private:
    std::unique_ptr<aln::LauncherApp> app_;
};

struct Folder {
    TestTempDir temp{"aln-mouse-launcher"};
    fs::path File() const { return temp.path / "alienation.ini"; }
    void Write(const std::string& text) const { std::ofstream(File(), std::ios::binary) << text; }
    std::unique_ptr<Opened> Open(int width = 1280, int height = 720, float scale = 1.0f, bool linux_font = false) const {
        return std::make_unique<Opened>(temp.path, width, height, scale, linux_font);
    }
};

constexpr size_t kOff = 1, kOn = 2, kFirstInput = 3, kReset = kFirstInput + ALN_MOUSE_INPUTS, kControls = kReset + 1;

int Bound(const Opened& launcher, int input) {
    return aln_mouse_action_from_name(
        launcher.settings.Get(aln_mouse_input_keys[input], aln_mouse_action_names[aln_mouse_input_defaults[input]]).c_str());
}
bool On(const Opened& launcher) { return launcher.settings.Get(kMouseEnabledKey, "0") == "1"; }

std::string Defaults(const Opened& launcher, const std::string& when) {
    for (int input = 0; input < ALN_MOUSE_INPUTS; ++input)
        NEED(Bound(launcher, input) == aln_mouse_input_defaults[input],
             when + ": " + aln_mouse_input_labels[input] + " is " + aln_mouse_action_labels[Bound(launcher, input)]);
    return {};
}

// What the game and its F1 menu read from the saved file.
std::string GameReads(const Folder& folder, bool on, const int (&actions)[ALN_MOUSE_INPUTS], const std::string& when) {
    AlnSettings::Values game;
    AlnSettings::Read(folder.File().string(), game);
    NEED(game.mouse_enabled == on, when + ": the game reads the mouse " + (game.mouse_enabled ? "on" : "off"));
    for (int input = 0; input < ALN_MOUSE_INPUTS; ++input)
        NEED(game.mouse_bind[input] == actions[input], when + ": the game reads another action for " + aln_mouse_input_labels[input]);
    return {};
}

// ---- The section ----

std::string OffByDefault() {
    Folder folder;
    const auto launcher = folder.Open();
    NEED(!launcher->Mouse().empty(), "no Mouse section");
    NEED(!On(*launcher), "the mouse is on");
    const std::vector<Item> mouse = launcher->Mouse();
    NEED(mouse.size() == 3 && mouse[kOff].label == "Off" && mouse[kOn].label == "On",
         "while off the section has " + std::to_string(mouse.size()) + " controls");
    launcher->ScrollTo(mouse[kOff].box);
    // The chosen one of the two is filled with the action colour.
    const auto lit = [&](size_t index) {
        const ImRect box = launcher->Mouse()[index].box;
        const ImU32 action = trg::Col(aln::LauncherTheme().action);
        for (const ImDrawVert& vertex : launcher->Body()->DrawList->VtxBuffer)
            if (vertex.col == action && box.Contains(vertex.pos)) return true;
        return false;
    };
    launcher->Point(ImVec2(1, 1));
    NEED(lit(kOff) && !lit(kOn), "the page does not show Off");
    NEED(launcher->ClickMouse(0) && launcher->Mouse().size() == 1, "the section does not close");
    NEED(launcher->ClickMouse(0) && launcher->Mouse().size() == 3, "the section does not open again");
    NEED(launcher->ClickMouse(kOn) && On(*launcher), "a click on On does nothing");
    launcher->Point(ImVec2(1, 1));
    NEED(lit(kOn) && !lit(kOff), "the page does not show On");
    NEED(launcher->Mouse().size() == kControls, "while on the section has " + std::to_string(launcher->Mouse().size()) + " controls");
    STEP(Defaults(*launcher, "turned on for the first time"));
    NEED(launcher->ClickMouse(kOff) && !On(*launcher) && launcher->Mouse().size() == 3, "a click on Off leaves the rows");
    return {};
}

std::string Remap() {
    Folder folder;
    const auto launcher = folder.Open();
    launcher->ClickMouse(kOn);
    int actions[ALN_MOUSE_INPUTS];
    for (int input = 0; input < ALN_MOUSE_INPUTS; ++input) actions[input] = aln_mouse_input_defaults[input];
    for (int turn = 0; turn < 3; ++turn) {
        for (int input = 0; input < ALN_MOUSE_INPUTS; ++input) {
            actions[input] = (input * 5 + turn * 7 + 3) % ALN_MOUSE_ACTIONS;
            const std::string name = aln_mouse_input_labels[input];
            NEED(launcher->ClickMouse(kFirstInput + input) && launcher->Popup(), name + ": its list does not open");
            ImGuiWindow* list = launcher->Popup();
            NEED(launcher->ItemsIn(list).size() == ALN_MOUSE_ACTIONS, name + ": its list has other actions");
            const ImVec2 screen = ImGui::GetIO().DisplaySize;
            NEED(ImRect(ImVec2(0, 0), screen).Contains(list->Rect()), name + ": its list is cut by the screen");
            NEED(launcher->ClickIn(launcher->Popup(), aln_mouse_action_labels[actions[input]]), name + ": an action cannot be clicked");
            NEED(!launcher->Popup(), name + ": its list stays open");
            for (int other = 0; other < ALN_MOUSE_INPUTS; ++other)
                NEED(Bound(*launcher, other) == actions[other],
                     name + " set: " + aln_mouse_input_labels[other] + " is " + aln_mouse_action_labels[Bound(*launcher, other)]);
        }
        launcher->Save();
        STEP(GameReads(folder, true, actions, "saved"));
    }
    // Off keeps the buttons for the next time.
    launcher->ClickMouse(kOff);
    launcher->Save();
    STEP(GameReads(folder, false, actions, "turned off"));
    const auto again = folder.Open();
    NEED(!On(*again), "opened again: the mouse is on");
    again->ClickMouse(kOn);
    for (int input = 0; input < ALN_MOUSE_INPUTS; ++input)
        NEED(Bound(*again, input) == actions[input], std::string("opened again: lost ") + aln_mouse_input_labels[input]);
    return {};
}

std::string Reset() {
    Folder folder;
    std::string text = "mouse_enabled = 1\nkey_up = F7\n";
    for (int input = 0; input < ALN_MOUSE_INPUTS; ++input) text += std::string(aln_mouse_input_keys[input]) + " = triangle\n";
    folder.Write(text);
    const auto launcher = folder.Open();
    NEED(launcher->ClickMouse(kReset) && launcher->Popup(), "no question before the reset");
    NEED(launcher->ClickIn(launcher->Popup(), "Cancel") && !launcher->Popup(), "Cancel does not close the question");
    NEED(Bound(*launcher, 0) == ALN_MOUSE_TRIANGLE, "Cancel resets");
    launcher->ClickMouse(kReset);
    launcher->Key(ImGuiKey_Escape);
    NEED(!launcher->Popup() && launcher->outcome == aln::Outcome::kRunning && Bound(*launcher, 0) == ALN_MOUSE_TRIANGLE, "Escape does more than close the question");
    launcher->ClickMouse(kReset);
    NEED(launcher->ClickIn(launcher->Popup(), "Reset"), "the reset cannot be confirmed");
    STEP(Defaults(*launcher, "after the reset"));
    NEED(On(*launcher), "the reset turns the mouse off");
    launcher->Save();
    STEP(GameReads(folder, true, aln_mouse_input_defaults, "after the reset"));
    // The whole launcher's reset turns the mouse off as well.
    launcher->settings.ResetToDefaults();
    NEED(!On(*launcher), "Reset all settings leaves the mouse on");
    return Defaults(*launcher, "Reset all settings");
}

// Settings from before the mouse, damaged ones, and what F1 writes during a match.
std::string OtherFiles() {
    Folder folder;
    folder.Write("; kept\r\ndisplay_mode = borderless\r\nmy_own_line = 7\r\n");
    {
        const auto launcher = folder.Open();
        NEED(!On(*launcher), "a file from before the mouse: it is on");
        STEP(Defaults(*launcher, "a file from before the mouse"));
        launcher->ClickMouse(kOn);
        launcher->Save();
        const std::string saved = ReadFile(folder.File());
        NEED(saved.find("display_mode = borderless") != std::string::npos && saved.find("my_own_line = 7") != std::string::npos,
             "a file from before the mouse: other lines are lost");
        STEP(GameReads(folder, true, aln_mouse_input_defaults, "a file from before the mouse"));
    }
    folder.Write("mouse_enabled = maybe\nmouse_left = hammer\nmouse_right =\nmouse_middle = R2\nmouse_wheel_up = up\n");
    {
        const auto launcher = folder.Open();
        NEED(!On(*launcher), "a damaged file: the mouse is on");
        launcher->ClickMouse(kOn);
        NEED(Bound(*launcher, 0) == ALN_MOUSE_R2 && Bound(*launcher, 1) == ALN_MOUSE_R1 && Bound(*launcher, 5) == ALN_MOUSE_UP,
             "a damaged file: its good and bad lines are mixed up");
        launcher->Save();
        int read[ALN_MOUSE_INPUTS];
        for (int input = 0; input < ALN_MOUSE_INPUTS; ++input) read[input] = Bound(*launcher, input);
        STEP(GameReads(folder, true, read, "a damaged file"));
    }
    folder.Write("mouse_enabled = 0\n");
    AlnSettings::Load(folder.File().string());
    NEED(AlnSettings::SaveEntries({{"mouse_enabled", "1"}, {"mouse_x2", "l3"}}), "F1 cannot save");
    const auto launcher = folder.Open();
    NEED(On(*launcher) && Bound(*launcher, ALN_MOUSE_X2) == ALN_MOUSE_L3, "what F1 saved is not shown");
    return {};
}

// ---- Without a mouse ----

// Every control in turn, forwards and back, each in view; then a list and the question.
std::string Walk(ImGuiKey next, ImGuiKey back, ImGuiKey press, ImGuiKey leave, const std::string& with) {
    Folder folder;
    folder.Write("mouse_enabled = 1\n");
    const auto launcher = folder.Open();
    int at = -1;
    // The page's panel is one stop among the launcher's; pressing it goes inside.
    for (int i = 0; i < 40 && at != 0; ++i) {
        const ImGuiWindow *body = launcher->Body(), *content = body->ParentWindow;
        const bool panel = GImGui->NavId == body->ChildId || GImGui->NavId == content->ChildId;
        const bool inside = GImGui->NavWindow == body;
        launcher->Key(panel ? press : inside || next == ImGuiKey_Tab ? next : back);
        at = launcher->Focused();
    }
    NEED(at == 0, with + ": the section is out of reach");
    std::vector<int> down{0};
    while (down.size() < 30) {
        launcher->Key(next);
        at = launcher->Focused();
        if (at < 0) break;
        const ImRect box = launcher->Mouse()[size_t(at)].box, view = launcher->Body()->InnerRect;
        NEED(box.Min.y >= view.Min.y && box.Max.y <= view.Max.y, with + ": control " + std::to_string(at) + " is focused out of view");
        NEED(GImGui->NavCursorVisible, with + ": the focus is not shown");
        NEED(at > down.back(), with + ": the order goes back at " + std::to_string(at));
        down.push_back(at);
    }
    // Up and down take one of the two buttons of the On/Off row.
    const std::set<int> seen(down.begin(), down.end());
    for (size_t control = kFirstInput; control < kControls; ++control)
        NEED(seen.contains(int(control)), with + ": control " + std::to_string(control) + " is skipped");
    NEED(seen.contains(int(kOff)) || seen.contains(int(kOn)), with + ": Mouse Aiming is skipped");
    const bool tab = next == ImGuiKey_Tab;
    if (tab) ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, true);
    launcher->Key(back);
    if (tab) ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, false);
    launcher->Frame(2);
    NEED(launcher->Focused() == int(kReset), with + ": the way back starts elsewhere");
    const auto choose = [&](const char* button) {
        for (int i = 0; i < 6 && launcher->Popup(); ++i) {
            const auto items = launcher->ItemsIn(launcher->Popup());
            const bool there = std::any_of(items.begin(), items.end(), [&](const Item& item) { return item.label == button && item.id == GImGui->NavId; });
            launcher->Key(there ? press : tab ? ImGuiKey_Tab : next == ImGuiKey_DownArrow ? (i % 2 ? ImGuiKey_LeftArrow : ImGuiKey_RightArrow)
                                                                                          : (i % 2 ? ImGuiKey_GamepadDpadLeft : ImGuiKey_GamepadDpadRight));
        }
    };
    // The question: its two buttons, and no Play or Quit behind it.
    launcher->settings.Set("mouse_left", "l2");
    launcher->Key(press);
    NEED(launcher->Popup(), with + ": the reset does not ask");
    if (tab || next == ImGuiKey_DownArrow) launcher->Key(leave);
    else choose("Cancel"); // B leaves a list, not a question
    NEED(!launcher->Popup() && Bound(*launcher, 0) == ALN_MOUSE_L2 && launcher->outcome == aln::Outcome::kRunning, with + ": the question cannot be left");
    launcher->Key(press);
    choose("Reset");
    NEED(Bound(*launcher, 0) == ALN_MOUSE_R2, with + ": the reset cannot be confirmed");
    // The last input's list: one action further.
    launcher->Frame(3);
    for (int i = 0; i < 12 && launcher->Focused() != int(kReset) - 1; ++i) {
        if (tab) ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, true);
        launcher->Key(back);
        if (tab) ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, false);
        launcher->Frame(2);
    }
    NEED(launcher->Focused() == int(kReset) - 1, with + ": the last list is out of reach");
    launcher->Key(press);
    NEED(launcher->Popup(), with + ": the list does not open");
    launcher->Key(tab ? ImGuiKey_DownArrow : next);
    launcher->Key(press);
    NEED(!launcher->Popup() && Bound(*launcher, ALN_MOUSE_WHEEL_DOWN) == ALN_MOUSE_CROSS, with + ": the list does not change it");
    NEED(launcher->outcome == aln::Outcome::kRunning && !launcher->App().play_.starting(), with + ": the launcher left the page");
    return {};
}
std::string ByTab() { return Walk(ImGuiKey_Tab, ImGuiKey_Tab, ImGuiKey_Enter, ImGuiKey_Escape, "Tab"); }
std::string ByController() {
    return Walk(ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadFaceDown, ImGuiKey_GamepadFaceRight, "the controller");
}
std::string ByArrows() { return Walk(ImGuiKey_DownArrow, ImGuiKey_UpArrow, ImGuiKey_Enter, ImGuiKey_Escape, "the arrow keys"); }

// PLAY was pressed: for the moment the message shows, nothing can be changed.
std::string WhileStarting() {
    Folder folder;
    folder.Write("mouse_enabled = 1\n");
    const auto launcher = folder.Open();
    launcher->ScrollTo(launcher->Mouse()[kOff].box);
    launcher->App().play_.Request(false, true, [] { return true; });
    launcher->App().play_feedback_ = aln::PlayFeedback(1e9);
    launcher->Frame(2);
    launcher->Click(launcher->Mouse()[kOff].box.GetCenter());
    NEED(On(*launcher), "a click while the game starts turns the mouse off");
    launcher->App().play_.Cancel();
    launcher->Frame(2);
    launcher->Click(launcher->Mouse()[kOff].box.GetCenter());
    NEED(!On(*launcher), "the page stays locked after a failed start");
    return {};
}

// ---- The layout ----

bool Over(ImRect a, const ImRect& b, float slack) {
    a.Expand(-slack);
    return a.Min.x < b.Max.x && a.Max.x > b.Min.x && a.Min.y < b.Max.y && a.Max.y > b.Min.y;
}

// What is on screen at one scroll position. `read` takes in every text seen whole.
std::string PageLayout(Opened& launcher, const std::string& where, std::string& read) {
    ImGuiWindow* body = launcher.Body();
    const ImRect view = body->InnerRect;
    NEED(ImRect(ImVec2(0, 0), ImGui::GetIO().DisplaySize).Contains(body->Rect()), where + ": the page is cut by the window");
    std::vector<Item> controls = launcher.ItemsIn(body);
    std::vector<DrawnText> texts;
    for (DrawnText& text : TextsOf(*body->DrawList)) {
        NEED(!text.cut, where + ": a text is cut: " + text.text);
        if (!text.shown) continue;
        read += text.text;
        texts.push_back(std::move(text));
    }
    const float slack = launcher.Scale();
    for (size_t i = 0; i < controls.size(); ++i) {
        const ImRect& box = controls[i].box;
        NEED(box.Min.x >= view.Min.x - 0.5f && box.Max.x <= view.Max.x + 0.5f, where + ": " + controls[i].label + " leaves the page");
        for (size_t other = i + 1; other < controls.size(); ++other)
            NEED(!Over(box, controls[other].box, slack), where + ": " + controls[i].label + " lies over " + controls[other].label);
        for (const DrawnText& text : texts)
            NEED(!Over(text.box, box, slack) || (text.box.Min.x >= box.Min.x && text.box.Max.x <= box.Max.x),
                 where + ": " + text.text + " runs into " + controls[i].label);
    }
    for (size_t i = 0; i < texts.size(); ++i)
        for (size_t other = i + 1; other < texts.size(); ++other)
            NEED(!Over(texts[i].box, texts[other].box, slack), where + ": " + texts[i].text + " lies over " + texts[other].text);
    return {};
}

std::string OneLayout(const Folder& folder, int width, int height, float scale, bool mouse, bool linux_font, int& pages) {
    folder.Write(mouse ? "mouse_enabled = 1\nmouse_x2 = touchpad_right\nmouse_wheel_up = down\n" : "mouse_enabled = 0\n");
    const auto launcher = folder.Open(width, height, scale, linux_font);
    const std::string where = std::to_string(width) + "x" + std::to_string(height) + " at " + std::to_string(int(scale * 100)) + "%" +
                              (mouse ? ", mouse on" : ", mouse off") + (linux_font ? ", DejaVu Sans" : "");
    ImGuiWindow* body = launcher->Body();
    std::string read;
    const float step = std::max(body->InnerRect.GetHeight() * 0.4f, 20.0f);
    for (float y = 0.0f;; y += step) {
        ImGui::SetScrollY(launcher->Body(), std::min(y, launcher->Body()->ScrollMax.y));
        launcher->Frame(2);
        STEP(PageLayout(*launcher, where, read));
        ++pages;
        NEED(pages < 100000, where + ": the page has no end");
        if (y >= launcher->Body()->ScrollMax.y) break;
    }
    std::vector<std::string> expected{"Mouse Aiming", "Aim with the mouse cursor", "Off", "On"};
    if (mouse) {
        for (const char* label : aln_mouse_input_labels) expected.push_back(label);
        for (const char* text : {"R2", "R1", "None", "Touch pad right", "D-pad down", "Mouse defaults", "Reset to defaults"}) expected.push_back(text);
    }
    for (const std::string& text : expected)
        NEED(read.find(WithoutSpaces(text)) != std::string::npos, where + ": cannot be read anywhere: " + text);
    if (!mouse) return {};
    // One column, one height, one distance; and each label beside its list.
    launcher->ScrollTo(launcher->Mouse()[kFirstInput].box);
    const std::vector<Item> rows = launcher->Mouse();
    NEED(rows.size() == kControls, where + ": " + std::to_string(rows.size()) + " controls");
    const float pitch = rows[kFirstInput + 1].box.Min.y - rows[kFirstInput].box.Min.y;
    for (size_t i = kFirstInput; i + 1 < kControls; ++i) {
        const ImRect &a = rows[i].box, &b = rows[i + 1].box;
        NEED(std::abs(a.Min.x - b.Min.x) < 1.0f && std::abs(a.Max.x - b.Max.x) < 1.0f, where + ": control " + std::to_string(i + 1) + " is out of line");
        NEED(std::abs(a.GetHeight() - b.GetHeight()) < 1.0f, where + ": control " + std::to_string(i + 1) + " has another height");
        NEED(i + 1 == kReset || std::abs(b.Min.y - a.Min.y - pitch) <= 1.5f, where + ": control " + std::to_string(i + 1) + " is at another distance");
    }
    NEED(rows[kOff].box.Min.x == rows[kFirstInput].box.Min.x && std::abs(rows[kOn].box.Max.x - rows[kFirstInput].box.Max.x) < 1.0f,
         where + ": On and Off are out of line");
    // The focus stays in view on the way down.
    launcher->ScrollTo(launcher->Mouse()[kOn].box);
    launcher->Click(launcher->Mouse()[kOn].box.GetCenter());
    launcher->Key(ImGuiKey_Tab); // the first one only shows where the focus is
    NEED(launcher->Focused() == int(kOn), where + ": Tab starts elsewhere than at the last click");
    for (size_t control = kFirstInput; control < kControls; ++control) {
        launcher->Key(ImGuiKey_Tab);
        NEED(launcher->Focused() == int(control), where + ": Tab skips control " + std::to_string(control));
        const ImRect box = launcher->Mouse()[control].box, view = launcher->Body()->InnerRect;
        NEED(box.Min.y >= view.Min.y - 0.5f && box.Max.y <= view.Max.y + 0.5f, where + ": Tab goes out of view");
    }
    return {};
}

constexpr int kDisplays[][2] = {{1280, 720}, {1280, 800}, {1920, 1080}, {2560, 1440}, {3440, 1440}, {3840, 2160}};
constexpr float kScales[] = {1.0f, 1.5f, 2.25f};

std::string Layouts() {
    Folder folder;
    int pages = 0;
    std::set<std::tuple<int, int, float>> sizes;
    for (const auto& display : kDisplays) {
        for (const float scale : kScales) {
            const aln::HostOptions window;
            sizes.insert({display[0], display[1], scale});
            sizes.insert({std::min(int(window.width * scale), display[0]), std::min(int(window.height * scale), display[1]), scale});
            sizes.insert({aln::ScaledMinimum(window.min_width, scale, display[0]), aln::ScaledMinimum(window.min_height, scale, display[1]), scale});
        }
    }
    for (const auto& [width, height, scale] : sizes)
        for (const bool mouse : {true, false})
            for (const bool linux_font : {false, true}) STEP(OneLayout(folder, width, height, scale, mouse, linux_font, pages));
    std::printf("launcher layouts: %zu sizes, %d screens read\n", sizes.size(), pages);
    return {};
}

struct Scenario {
    const char* name;
    std::string (*run)();
};
constexpr Scenario kScenarios[] = {
    {"the Mouse section is there and off", OffByDefault},
    {"every mouse button can be changed", Remap},
    {"Reset to defaults asks and resets", Reset},
    {"older, damaged and F1's settings", OtherFiles},
    {"the section by Tab", ByTab},
    {"the section by the arrow keys", ByArrows},
    {"the section by a controller", ByController},
    {"nothing changes while the game starts", WhileStarting},
    {"the page fits every window", Layouts},
};

} // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::map<std::string, std::string> baseline;
    for (const Scenario& scenario : kScenarios) {
        if (argc > 1 && !std::strstr(scenario.name, argv[1])) continue;
        baseline[scenario.name] = CheckProperty(scenario.name, scenario.run);
    }
    const auto proof = [&](const char* mutant, std::string (*run)(), const char* symptom) {
        const Scenario& scenario = *std::find_if(std::begin(kScenarios), std::end(kScenarios), [&](const Scenario& s) { return s.run == run; });
        if (!baseline.contains(scenario.name)) return;
        CheckMutant({mutant, scenario.name, symptom}, baseline[scenario.name], [&] {
            ActiveMutant active(mutant);
            return run();
        });
    };
    proof("launcher-mouse-on-by-default", OffByDefault, "does not show Off");
    proof("launcher-rows-stay-while-off", OffByDefault, "while off the section has");
    proof("launcher-row-changes-another-button", Remap, "Left button set");
    proof("launcher-reset-forgets-a-button", Reset, "after the reset: Wheel down");
    proof("launcher-row-out-of-reach", ByTab, "is skipped");
    proof("launcher-row-out-of-reach", ByController, "is skipped");
    proof("launcher-rows-work-while-starting", WhileStarting, "while the game starts");
    proof("launcher-name-is-cut", Layouts, "a text is cut");
    proof("launcher-text-over-a-row", Layouts, "lies over");
    std::printf("mouse launcher: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
