#include "build_features.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <optional>

#include <zlib.h>

#include "aln_frame_rate.h"
#include "aln_menu_buttons.h"
#include "aln_resolution.h"
#include "boot_image.h"
#include "controller_prompts.h"
#include "exit_game.h"
#include "exit_game_script.h"
#include "game_files.h"
#include "game_profile.h"
#include "online_status.h"
#include "online_status_script.h"
#include "script_hook.h"
#include "skip_intro.h"
#include "stepper_diag.h"
#include "store_shortcut_script.h"
#include "text_fix.h"
#include "ultrawide_camera.h"
#include "ultrawide_screen.h"
#include "ultrawide_script.h"
#include "unx_assignments_script.h"

namespace aln::features {
namespace {

using Bytes = std::vector<uint8_t>;
using scan::Hex;

constexpr uint32_t kDats = 0x53544144u, kScene = 0x53434E45u, kScript = 0x53435249u, kTexture = 0x54455820u,
                   kLocalization = 0x52415744u;
constexpr uint32_t kBlockUnit = 64;
constexpr uint64_t kBlockHeader = 24;
constexpr size_t kMovedCandidates = 4;
constexpr size_t kMenuGetterBytes = 64;

constexpr const char* kNotBuildSpecific[] = {
    "frame pacing and presentation", "Vulkan renderer and GPU hardening", "SMAA, FSR and texture filtering",
    "gamepad, cursor and Xbox mapping database", "saves and trophies", "online lobby, friends and Worker",
    "Bug Report and crash reports", "updater"};

std::string Short(const GameBuild& build) {
    return std::string(build.version) + " " + build.region;
}

std::string Join(const std::vector<std::string>& items, const char* separator = ", ") {
    std::string text;
    for (const std::string& item : items) {
        text += (text.empty() ? "" : separator) + item;
    }
    return text;
}

template <typename Has> std::string SupportedBy(std::span<const GameBuild> builds, Has has) {
    std::vector<std::string> labels;
    for (const GameBuild& build : builds) {
        if (has(build)) {
            labels.push_back(build.label);
        }
    }
    return labels.empty() ? "none" : Join(labels);
}

class Mapper {
public:
    explicit Mapper(const Inputs& in) : in_(in) {}

    std::vector<Feature> Run() {
        if (in_.image) {
            Resolution();
            FrameRate();
            MenuButtons();
            SkipIntro();
            Stepper();
            ExitGameHooks();
            OnlineStatusHooks();
            CheatInterpreter();
            UltrawideCamera();
        } else {
            for (const char* name : {"Render Resolution", "GPU heap scaling", "Aspect Ratio", "Frame rate (engine_set_fps)",
                                     "Asian Menu Buttons", "Skip Intro", "Stepper diagnostics (Issue5Diag)",
                                     "Exit Game: native hooks", "Online status: native hooks", "Cheats: interpreter hooks",
                                     "True Ultrawide: menu camera"}) {
                Feature& f = Add(name, name == std::string("Aspect Ratio") ? Truth::kBuildProfile : Truth::kExecutableSite);
                f.discovery = Discovery::kNotAnalyzed;
                f.limitation = in_.image_absent;
            }
        }
        BytecodeBlock();
        ExitGameScript();
        OnlineStatusScript();
        CheatScriptSites();
        StoreShortcut();
        UnxAssignments();
        UltrawideScript();
        LocalCoop();
        DataBlocks("True Ultrawide: menu screen", "aln_ultrawide_menu_screen_install (launcher/ultrawide_screen.cpp)",
                   "aln_menu_screen_pieces (launcher/ultrawide_screen_pieces.c)", MenuScreenRefs());
        DataBlocks("True Ultrawide: menu layout", "aln_ultrawide_layout_install (launcher/ultrawide_layout.cpp)",
                   "AlnControllerScenePatches \"menu_layout\" (launcher/controller_prompts_data.c)", SceneRefs(true));
        PromptBlocks();
        TextFix();
        return std::move(features_);
    }

private:
    struct BlockRef {
        std::string build;
        std::string name;
        uint64_t offset = 0;
        uint32_t zsize = 0, dsize = 0, units = 0, crc = 0, payload = 0, type = 0, alternate = 0;
    };
    enum class BlockState { kIdentical, kChanged, kAbsent, kUnread };

    Feature& Add(const std::string& name, Truth truth) {
        features_.push_back({});
        Feature& f = features_.back();
        f.name = name;
        f.truth = truth;
        return f;
    }

    bool Cancelled() const { return in_.cancelled && in_.cancelled(); }

    std::string At(uint64_t offset) const {
        uint64_t file = 0;
        if (in_.image && in_.image->layout && offset < in_.image->size && SelfFileOffset(*in_.image->layout, offset, file)) {
            return Hex(offset) + " (file " + Hex(file) + ")";
        }
        return Hex(offset);
    }

    // A writable copy of the mapped image for the functions that check a site and then patch it.
    uint8_t* Scratch() {
        const ImageInput& image = *in_.image;
        if (scratch_.size() != image.size + kImageGuard) {
            scratch_.assign(image.size + kImageGuard, 0);
        }
        std::memcpy(scratch_.data(), image.image, image.size);
        return scratch_.data();
    }

    void Anchors(Feature& f, const AlnSiteScan& found) const {
        for (unsigned i = 0; i < found.count; ++i) {
            const AlnSiteAnchor& a = found.anchors[i];
            std::string line = std::string(a.name) + ": ";
            if (a.matches == 1) {
                line += "unique at " + At(a.first);
            } else if (a.matches > 1) {
                line += std::to_string(a.matches) + " matches, first " + At(a.first);
            } else {
                line += "no match";
                if (a.partial) {
                    line += "; its leading " + std::to_string(ALN_SITE_PARTIAL_BYTES) + " bytes match " +
                            std::to_string(a.partial) + " times";
                }
            }
            f.evidence.push_back(line);
        }
    }

    static Discovery FromScan(const AlnSiteScan& found, bool located) {
        if (located) {
            return Discovery::kUnique;
        }
        bool any_found = false, partial = false;
        for (unsigned i = 0; i < found.count; ++i) {
            if (found.anchors[i].matches > 1) {
                return Discovery::kAmbiguous;
            }
            any_found = any_found || found.anchors[i].matches == 1;
            partial = partial || found.anchors[i].partial > 0;
        }
        return any_found || partial ? Discovery::kPartial : Discovery::kMissing;
    }

    static void Judge(Feature& f, bool accepted, const char* why, const std::string& detail = {}) {
        f.located = accepted ? Verdict::kAccepted : Verdict::kRejected;
        f.located_detail = accepted ? detail : std::string(why ? why : "rejected");
    }

    void Profile(Feature& f, const GameBuild& build, Verdict verdict, const std::string& detail) {
        f.profiles.push_back({build.label, verdict, detail});
    }

    // ---- executable sites -------------------------------------------------------------------------------------------

    void Resolution() {
        const ImageInput& image = *in_.image;
        Feature& f = Add("Render Resolution", Truth::kExecutableSite);
        f.supported = SupportedBy(in_.builds, [](const GameBuild& b) { return !b.resolution_sites.empty(); });
        f.source = "GameBuild::resolution_sites (launcher/game_profile.cpp)";
        f.production = "aln_apply_resolution (launcher/resolution.c), on a scratch copy";
        const GameBuild* reference = nullptr;
        for (const GameBuild& build : in_.builds) {
            if (!build.resolution_sites.empty()) {
                reference = &build;
                break;
            }
        }
        if (!reference) {
            f.discovery = Discovery::kUnavailable;
            f.limitation = "no supported build has resolution sites to search for";
            return;
        }
        const std::span<const AlnResolutionSite> sites = reference->resolution_sites;
        std::map<Bytes, std::vector<size_t>> groups;
        for (size_t i = 0; i < sites.size(); ++i) {
            groups[SiteBytes(sites[i])].push_back(i);
        }
        std::vector<std::optional<uint32_t>> found(sites.size());
        std::map<Bytes, scan::Matches> matches;
        for (const auto& [bytes, members] : groups) {
            std::vector<int16_t> pattern(bytes.begin(), bytes.end());
            matches[bytes] = scan::Find({image.image, image.size}, image.code, pattern, 8);
        }
        const auto height = std::find_if(sites.begin(), sites.end(), [](const AlnResolutionSite& s) { return s.height && !s.pixel_budget; });
        const auto width = std::find_if(sites.begin(), sites.end(), [](const AlnResolutionSite& s) { return !s.height && !s.pixel_budget; });
        std::optional<int64_t> delta;
        if (height != sites.end() && width != sites.end()) {
            delta = int64_t(width->offset) - int64_t(height->offset);
            for (const GameBuild& build : in_.builds) {
                const auto h = std::find_if(build.resolution_sites.begin(), build.resolution_sites.end(),
                                            [](const AlnResolutionSite& s) { return s.height && !s.pixel_budget; });
                const auto w = std::find_if(build.resolution_sites.begin(), build.resolution_sites.end(),
                                            [](const AlnResolutionSite& s) { return !s.height && !s.pixel_budget; });
                if (h != build.resolution_sites.end() && w != build.resolution_sites.end() &&
                    int64_t(w->offset) - int64_t(h->offset) != *delta) {
                    delta.reset();
                    break;
                }
            }
        }
        bool ambiguous = false, missing = false;
        for (const auto& [bytes, members] : groups) {
            const scan::Matches& m = matches[bytes];
            const AlnResolutionSite& first = sites[members[0]];
            const char* role = first.pixel_budget ? "GPU heap literal" : first.height ? "display height store" : "display width store";
            std::string line = std::string(role) + " `" + scan::HexBytes(bytes) + "`: " + std::to_string(m.count) +
                               " (expected " + std::to_string(members.size()) + ")";
            for (const uint64_t at : m.first) {
                line += " " + At(at);
            }
            if (m.count == 0) {
                Bytes opcode(first.opcode, first.opcode + first.opcode_length);
                std::vector<int16_t> any(opcode.begin(), opcode.end());
                any.insert(any.end(), 4, -1);
                const scan::Matches other = scan::Find({image.image, image.size}, image.code, any, 2);
                line += "; the opcode with any immediate: " + std::to_string(other.count);
                missing = true;
            }
            f.evidence.push_back(line);
            if (m.count == members.size()) {
                std::vector<uint64_t> ordered(m.first.begin(), m.first.end());
                std::vector<size_t> by_offset = members;
                std::sort(by_offset.begin(), by_offset.end(), [&](size_t a, size_t b) { return sites[a].offset < sites[b].offset; });
                for (size_t i = 0; i < by_offset.size() && i < ordered.size(); ++i) {
                    found[by_offset[i]] = uint32_t(ordered[i]);
                }
            } else if (m.count > members.size()) {
                ambiguous = true;
            }
        }
        if (height != sites.end() && width != sites.end() && delta) {
            const size_t h = size_t(height - sites.begin()), w = size_t(width - sites.begin());
            const scan::Matches& heights = matches[SiteBytes(*height)];
            std::vector<uint64_t> paired;
            for (const uint64_t at : heights.first) {
                if (Holds(image, int64_t(at) + *delta, SiteBytes(*width))) {
                    paired.push_back(at);
                }
            }
            f.evidence.push_back("relation: width store at height store " + std::string(*delta >= 0 ? "+" : "-") +
                                 Hex(uint64_t(*delta >= 0 ? *delta : -*delta)) + " (every supported build): " +
                                 (paired.size() == 1 ? "holds" : std::to_string(paired.size()) + " pairs"));
            if (paired.size() == 1) {
                found[h] = uint32_t(paired[0]);
                found[w] = uint32_t(int64_t(paired[0]) + *delta);
            } else {
                found[h].reset();
                found[w].reset();
            }
        }
        const bool complete = std::all_of(found.begin(), found.end(), [](const auto& at) { return at.has_value(); });
        f.discovery = complete ? Discovery::kUnique : ambiguous ? Discovery::kAmbiguous : missing ? Discovery::kMissing : Discovery::kPartial;
        AlnResolution target{};
        target.width = 2560;
        target.height = 1440;
        char error[200] = "";
        if (complete) {
            std::vector<AlnResolutionSite> candidate(sites.begin(), sites.end());
            for (size_t i = 0; i < candidate.size(); ++i) {
                candidate[i].offset = *found[i];
            }
            const bool ok = aln_apply_resolution(Scratch(), image.size, candidate.data(), candidate.size(), &target, error,
                                                 sizeof(error)) != 0;
            Judge(f, ok, error, std::to_string(candidate.size()) + " of " + std::to_string(candidate.size()) +
                                    " sites hold the original instructions");
        } else {
            f.located = Verdict::kNotAnalyzable;
            f.located_detail = "not every site was found once";
        }
        for (const GameBuild& build : in_.builds) {
            if (build.resolution_sites.empty()) {
                Profile(f, build, Verdict::kNotApplicable, "no sites in its table");
                continue;
            }
            error[0] = 0;
            const bool ok = aln_apply_resolution(Scratch(), image.size, build.resolution_sites.data(),
                                                 build.resolution_sites.size(), &target, error, sizeof(error)) != 0;
            Profile(f, build, ok ? Verdict::kAccepted : Verdict::kRejected, ok ? "its sites hold the original instructions" : error);
        }

        Feature heap = f;
        heap.name = "GPU heap scaling";
        heap.evidence.clear();
        for (const std::string& line : f.evidence) {
            if (line.starts_with("GPU heap literal")) {
                heap.evidence.push_back(line);
            }
        }
        heap.production += "; the heap literals are sites of the same call";
        Feature aspect;
        aspect.name = "Aspect Ratio";
        aspect.truth = Truth::kBuildProfile;
        aspect.supported = f.supported;
        aspect.source = "the Render Resolution sites with the VideoOut status";
        aspect.production = "aln_apply_resolution, as Render Resolution";
        aspect.discovery = f.discovery;
        aspect.located = f.located;
        aspect.located_detail = "follows Render Resolution";
        aspect.limitation = "no site of its own";
        features_.push_back(std::move(heap));
        features_.push_back(std::move(aspect));
    }

    static Bytes SiteBytes(const AlnResolutionSite& site) {
        Bytes bytes(site.opcode, site.opcode + site.opcode_length);
        for (int i = 0; i < 4; ++i) {
            bytes.push_back(uint8_t(site.value >> (8 * i)));
        }
        return bytes;
    }

    static bool Holds(const ImageInput& image, int64_t at, const Bytes& bytes) {
        return at >= 0 && uint64_t(at) <= image.size && image.size - uint64_t(at) >= bytes.size() &&
               std::memcmp(image.image + at, bytes.data(), bytes.size()) == 0;
    }

    void Registration(Feature& f, const char* name, const scan::Registration& r) const {
        std::string line = std::string("native \"") + name + "\": name x" + std::to_string(r.names);
        if (r.names == 1) {
            line += " at " + Hex(r.name) + ", references x" + std::to_string(r.references);
        }
        line += r.found ? ", registered function " + At(r.function) : "; " + r.why;
        f.evidence.push_back(line);
    }

    static Discovery FromRegistration(const scan::Registration& r) {
        if (r.found) {
            return Discovery::kUnique;
        }
        if (r.names > 1 || r.references > 1) {
            return Discovery::kAmbiguous;
        }
        return r.names == 0 ? Discovery::kMissing : Discovery::kPartial;
    }

    void FrameRate() {
        const ImageInput& image = *in_.image;
        Feature& f = Add("Frame rate (engine_set_fps)", Truth::kExecutableSite);
        f.supported = SupportedBy(in_.builds, [](const GameBuild& b) { return b.frame_rate != nullptr; });
        f.source = "GameBuild::frame_rate (launcher/game_profile.cpp)";
        f.production = "aln_apply_frame_rate and aln_apply_gameplay_frame_rate (launcher/frame_rate.c), on a scratch copy";
        const scan::Registration r = scan::FindRegisteredNative({image.image, image.size}, image.code, "engine_set_fps");
        Registration(f, "engine_set_fps", r);
        f.discovery = FromRegistration(r);
        const AlnFrameRatePatch* reference = nullptr;
        for (const GameBuild& build : in_.builds) {
            reference = reference ? reference : build.frame_rate;
        }
        char error[200] = "";
        if (r.found && reference && r.function <= UINT32_MAX) {
            AlnFrameRatePatch candidate = *reference;
            candidate.offset = uint32_t(r.function);
            const bool ok = aln_apply_frame_rate(Scratch(), image.size, &candidate, error, sizeof(error)) != 0;
            Judge(f, ok, error, "the registered function starts with `" +
                                    scan::HexBytes({candidate.original, sizeof(candidate.original)}) + "`");
        } else {
            f.located = Verdict::kNotAnalyzable;
            f.located_detail = r.found ? "no supported build has a frame rate patch" : "the native was not found";
        }
        for (const GameBuild& build : in_.builds) {
            if (!build.frame_rate) {
                Profile(f, build, Verdict::kNotApplicable, "no patch in its table");
                continue;
            }
            error[0] = 0;
            const bool ok = aln_apply_frame_rate(Scratch(), image.size, build.frame_rate, error, sizeof(error)) != 0 &&
                            aln_apply_gameplay_frame_rate(Scratch(), image.size, build.frame_rate, ALN_GAMEPLAY_FPS_ORIGINAL,
                                                          error, sizeof(error)) != 0;
            Profile(f, build, ok ? Verdict::kAccepted : Verdict::kRejected,
                    ok ? "binding at " + Hex(build.frame_rate->offset) + ", startup at " + Hex(build.frame_rate->startup) : error);
        }
    }

    // The getter's `lea rsi, [name]`: its offset, 0 when the function's first bytes hold none.
    uint64_t GetterLea(uint64_t function) const {
        const ImageInput& image = *in_.image;
        for (uint64_t at = function; at < function + kMenuGetterBytes && at + 7 <= image.size; ++at) {
            if (scan::LeaRsiTarget({image.image, image.size}, at)) {
                return at;
            }
        }
        return 0;
    }

    bool HoldsText(uint64_t at, const char* text) const {
        const ImageInput& image = *in_.image;
        const size_t length = std::strlen(text) + 1;
        return at <= image.size && image.size - at >= length && std::memcmp(image.image + at, text, length) == 0;
    }

    void MenuButtons() {
        const ImageInput& image = *in_.image;
        Feature& f = Add("Asian Menu Buttons", Truth::kExecutableSite);
        f.supported = SupportedBy(in_.builds, [](const GameBuild& b) { return aln_menu_button_site(BuildKey(b).c_str()) != nullptr; });
        f.source = "kSites (launcher/menu_buttons.c)";
        f.production = "aln_menu_buttons_confirm (launcher/menu_buttons.c)";
        const std::span<const uint8_t> view{image.image, image.size};
        const scan::Registration confirm = scan::FindRegisteredNative(view, image.code, "engine_get_confirm_button");
        const scan::Registration cancel = scan::FindRegisteredNative(view, image.code, "engine_get_cancel_button");
        Registration(f, "engine_get_confirm_button", confirm);
        Registration(f, "engine_get_cancel_button", cancel);
        f.discovery = confirm.found && cancel.found ? Discovery::kUnique
                      : confirm.names > 1 || cancel.names > 1 || confirm.references > 1 || cancel.references > 1
                          ? Discovery::kAmbiguous
                      : confirm.names == 0 && cancel.names == 0 ? Discovery::kMissing
                                                                : Discovery::kPartial;
        if (!confirm.found && !cancel.found && confirm.names == 0 && cancel.names == 0) {
            f.located = Verdict::kNotApplicable;
            f.located_detail = "no button getter natives: the scripts choose the buttons themselves";
        } else if (confirm.found && cancel.found) {
            AlnMenuButtonSite candidate{"located", 0, 0, 0, 0};
            const uint64_t confirm_lea = GetterLea(confirm.function), cancel_lea = GetterLea(cancel.function);
            const uint64_t a = confirm_lea ? scan::LeaRsiTarget(view, confirm_lea) : 0;
            const uint64_t b = cancel_lea ? scan::LeaRsiTarget(view, cancel_lea) : 0;
            const bool a_cross = HoldsText(a, "cross");
            if (!confirm_lea || !cancel_lea || confirm_lea > UINT32_MAX || cancel_lea > UINT32_MAX || a > UINT32_MAX || b > UINT32_MAX) {
                f.located = Verdict::kNotAnalyzable;
                f.located_detail = "a getter loads no name with `lea rsi`";
            } else {
                candidate.confirm = uint32_t(confirm_lea);
                candidate.cancel = uint32_t(cancel_lea);
                candidate.cross = uint32_t(a_cross ? a : b);
                candidate.circle = uint32_t(a_cross ? b : a);
                f.evidence.push_back("getters load " + At(a) + " and " + At(b) + " at " + At(confirm_lea) + " and " + At(cancel_lea));
                const char* own = aln_menu_buttons_confirm(image.image, image.size, &candidate);
                Judge(f, own != nullptr, "the confirm and cancel getters differ",
                      std::string("this build confirms with ") + (own && !std::strcmp(own, "circle") ? "Circle" : "Cross"));
            }
        } else {
            f.located = Verdict::kNotAnalyzable;
            f.located_detail = "only one button getter was found";
        }
        for (const GameBuild& build : in_.builds) {
            const AlnMenuButtonSite* site = aln_menu_button_site(BuildKey(build).c_str());
            if (!site) {
                Profile(f, build, Verdict::kNotApplicable, "no getters in its table: Cross is fixed by its scripts");
                continue;
            }
            const char* own = aln_menu_buttons_confirm(image.image, image.size, site);
            Profile(f, build, own ? Verdict::kAccepted : Verdict::kRejected,
                    own ? std::string("confirms with ") + own : "the confirm and cancel getters differ");
        }
    }

    void SkipIntro() {
        const ImageInput& image = *in_.image;
        Feature& f = Add("Skip Intro", Truth::kExecutableSite);
        f.supported = SupportedBy(in_.builds, [](const GameBuild& b) { return skip_intro_site(BuildKey(b).c_str()) != nullptr; });
        f.source = "kSites (src/skip_intro.c)";
        f.production = "skip_intro_locate and skip_intro_verify (src/skip_intro.c)";
        SkipIntroSite candidate;
        AlnSiteScan found{};
        const char* why = "";
        const bool located = skip_intro_locate(image.image, image.size, &candidate, &found, &why) != 0;
        Anchors(f, found);
        f.discovery = FromScan(found, located);
        SkipIntroHooks hooks{};
        if (located) {
            const bool ok = skip_intro_verify(image.image, image.size, &candidate, &hooks, &why) != 0;
            Judge(f, ok, why, "isDown " + At(candidate.is_down) + ", wasPressed " + At(candidate.was_pressed) + ", update " +
                                  At(candidate.update) + ", vtable slot " + Hex(candidate.is_down_slot));
        } else {
            f.located = Verdict::kNotAnalyzable;
            f.located_detail = why;
        }
        for (const GameBuild& build : in_.builds) {
            const SkipIntroSite* site = skip_intro_site(BuildKey(build).c_str());
            if (!site) {
                Profile(f, build, Verdict::kNotApplicable, "no site in its table");
                continue;
            }
            why = "";
            const bool ok = skip_intro_verify(image.image, image.size, site, &hooks, &why) != 0;
            Profile(f, build, ok ? Verdict::kAccepted : Verdict::kRejected, ok ? "its sites verify" : why);
        }
    }

    void Stepper() {
        const ImageInput& image = *in_.image;
        Feature& f = Add("Stepper diagnostics (Issue5Diag)", Truth::kExecutableSite);
        f.supported = SupportedBy(in_.builds, [](const GameBuild& b) { return stepper_diag_site(BuildKey(b).c_str()) != nullptr; });
        f.source = "kSites (src/stepper_diag.c)";
        f.production = "stepper_diag_locate and stepper_diag_verify (src/stepper_diag.c)";
        StepperDiagSite candidate;
        AlnSiteScan found{};
        const char* why = "";
        const bool located = stepper_diag_locate(image.image, image.size, &candidate, &found, &why) != 0;
        Anchors(f, found);
        f.discovery = FromScan(found, located);
        if (located) {
            const bool ok = stepper_diag_verify(image.image, image.size, &candidate, &why) != 0;
            Judge(f, ok, why, "frame update " + At(candidate.frame_update) + ", stepper " + At(candidate.stepper) +
                                  ", state " + Hex(candidate.state));
        } else {
            f.located = Verdict::kNotAnalyzable;
            f.located_detail = why;
        }
        for (const GameBuild& build : in_.builds) {
            const StepperDiagSite* site = stepper_diag_site(BuildKey(build).c_str());
            if (!site) {
                Profile(f, build, Verdict::kNotApplicable, "no site in its table");
                continue;
            }
            why = "";
            const bool ok = stepper_diag_verify(image.image, image.size, site, &why) != 0;
            Profile(f, build, ok ? Verdict::kAccepted : Verdict::kRejected, ok ? "its sites verify" : why);
        }
    }

    void ExitGameHooks() {
        const ImageInput& image = *in_.image;
        Feature& f = Add("Exit Game: native hooks", Truth::kExecutableSite);
        f.supported = SupportedBy(in_.builds, [](const GameBuild& b) { return exit_game_site(BuildKey(b).c_str()) != nullptr; });
        f.source = "kSites (src/exit_game.c)";
        f.production = "exit_game_locate and exit_game_verify (src/exit_game.c)";
        const scan::Registration r = scan::FindRegisteredNative({image.image, image.size}, image.code, "exit_game_application");
        Registration(f, "exit_game_application", r);
        ExitGameSite candidate;
        AlnSiteScan found{};
        const char* why = "";
        const uint32_t native = r.found && r.function <= UINT32_MAX ? uint32_t(r.function) : 0;
        const bool located = exit_game_locate(image.image, image.size, native, &candidate, &found, &why) != 0;
        Anchors(f, found);
        f.discovery = FromScan(found, located);
        if (located) {
            const bool ok = exit_game_verify(image.image, image.size, &candidate, &why) != 0;
            Judge(f, ok, why, "native " + At(candidate.exit_app) + ", text copy " + At(candidate.text_copy) + ", box text " +
                                  At(candidate.box_new_text) + ", language getter " + At(candidate.language_name));
        } else {
            f.located = Verdict::kNotAnalyzable;
            f.located_detail = why;
        }
        for (const GameBuild& build : in_.builds) {
            const ExitGameSite* site = exit_game_site(BuildKey(build).c_str());
            if (!site) {
                Profile(f, build, Verdict::kNotApplicable, "no site in its table");
                continue;
            }
            why = "";
            const bool ok = exit_game_verify(image.image, image.size, site, &why) != 0;
            Profile(f, build, ok ? Verdict::kAccepted : Verdict::kRejected, ok ? "its sites verify" : why);
        }
    }

    void OnlineStatusHooks() {
        const ImageInput& image = *in_.image;
        Feature& f = Add("Online status: native hooks", Truth::kExecutableSite);
        f.supported = SupportedBy(in_.builds, [](const GameBuild& b) { return online_status_site(BuildKey(b).c_str()) != nullptr; });
        f.source = "kSites (src/online_status.c)";
        f.production = "online_status_locate and online_status_verify (src/online_status.c)";
        const scan::Registration r = scan::FindRegisteredNative({image.image, image.size}, image.code, "server_request_auth_code");
        Registration(f, "server_request_auth_code", r);
        OnlineStatusSite candidate;
        AlnSiteScan found{};
        const char* why = "";
        const uint32_t native = r.found && r.function <= UINT32_MAX ? uint32_t(r.function) : 0;
        const bool located = online_status_locate(image.image, image.size, native, &candidate, &found, &why) != 0;
        Anchors(f, found);
        f.discovery = FromScan(found, located);
        if (located) {
            const bool ok = online_status_verify(image.image, image.size, &candidate, &why) != 0;
            Judge(f, ok, why, "auth code " + At(candidate.auth_code) + ", lookups " + At(candidate.lookup_language) + " and " +
                                  At(candidate.lookup_default));
        } else {
            f.located = Verdict::kNotAnalyzable;
            f.located_detail = why;
        }
        for (const GameBuild& build : in_.builds) {
            const OnlineStatusSite* site = online_status_site(BuildKey(build).c_str());
            if (!site) {
                Profile(f, build, Verdict::kNotApplicable, "no site in its table");
                continue;
            }
            why = "";
            const bool ok = online_status_verify(image.image, image.size, site, &why) != 0;
            Profile(f, build, ok ? Verdict::kAccepted : Verdict::kRejected, ok ? "its sites verify" : why);
        }
    }

    // script_resolver_verify reads the field-access handler the opcode table names without bounds: only a table entry
    // inside the image is handed to it, as the loader only calls it after the interpreter verified.
    std::string Interpreter(const ScriptBuild& build, bool& accepted) const {
        const ImageInput& image = *in_.image;
        const char* why = "";
        accepted = script_interpreter_verify(image.image, image.size, &build, &why) != 0;
        if (!accepted) {
            return why;
        }
        int32_t entry;
        std::memcpy(&entry, image.image + build.table + 4u * 0x11, sizeof(entry));
        const int64_t handler = int64_t(build.table) + entry;
        if (handler < 0 || uint64_t(handler) >= image.size) {
            return "interpreter verified; owner checks: the field handler leaves the image";
        }
        const bool resolver = script_resolver_verify(image.image, image.size, &build, &why) != 0;
        return std::string("interpreter verified; owner checks ") + (resolver ? "verified" : std::string("unavailable: ") + why);
    }

    void CheatInterpreter() {
        const ImageInput& image = *in_.image;
        Feature& f = Add("Cheats: interpreter hooks", Truth::kExecutableSite);
        f.supported = SupportedBy(in_.builds, [](const GameBuild& b) { return script_hook_build(BuildKey(b).c_str()) != nullptr; });
        f.source = "kBuilds (src/script_hook.cpp)";
        f.production = "script_interpreter_locate, script_interpreter_verify and script_resolver_verify (src/script_hook.cpp)";
        ScriptBuild candidate;
        AlnSiteScan found{};
        const char* why = "";
        const bool located = script_interpreter_locate(image.image, image.size, &candidate, &found, &why) != 0;
        Anchors(f, found);
        f.discovery = FromScan(found, located);
        if (located) {
            bool ok = false;
            const std::string detail = Interpreter(candidate, ok);
            Judge(f, ok, detail.c_str(), "dispatch " + At(candidate.dispatch) + ", table " + Hex(candidate.table) + "; " + detail);
        } else {
            f.located = Verdict::kNotAnalyzable;
            f.located_detail = why;
        }
        for (const GameBuild& build : in_.builds) {
            const ScriptBuild* table = script_hook_build(BuildKey(build).c_str());
            if (!table) {
                Profile(f, build, Verdict::kNotApplicable, "no sites in its table");
                continue;
            }
            bool ok = false;
            const std::string detail = Interpreter(*table, ok);
            Profile(f, build, ok ? Verdict::kAccepted : Verdict::kRejected, detail);
        }
    }

    void UltrawideCamera() {
        const ImageInput& image = *in_.image;
        Feature& f = Add("True Ultrawide: menu camera", Truth::kExecutableSite);
        f.supported = SupportedBy(in_.builds, [](const GameBuild& b) { return ultrawide_camera_site(BuildKey(b).c_str()) != nullptr; });
        f.source = "kSites (src/ultrawide_camera.c)";
        f.production = "ultrawide_camera_locate and ultrawide_camera_verify (src/ultrawide_camera.c)";
        UltrawideCameraSite candidate;
        AlnSiteScan found{};
        const char* why = "";
        const bool located = ultrawide_camera_locate(image.image, image.size, &candidate, &found, &why) != 0;
        Anchors(f, found);
        f.discovery = FromScan(found, located);
        if (located) {
            const bool ok = ultrawide_camera_verify(image.image, image.size, &candidate, &why) != 0;
            Judge(f, ok, why, "constructor call " + At(candidate.camera_new) + ", fov stores " + At(candidate.fov_float_store));
        } else {
            f.located = Verdict::kNotAnalyzable;
            f.located_detail = why;
        }
        for (const GameBuild& build : in_.builds) {
            const UltrawideCameraSite* site = ultrawide_camera_site(BuildKey(build).c_str());
            if (!site) {
                Profile(f, build, Verdict::kNotApplicable, "no site in its table");
                continue;
            }
            why = "";
            const bool ok = ultrawide_camera_verify(image.image, image.size, site, &why) != 0;
            Profile(f, build, ok ? Verdict::kAccepted : Verdict::kRejected, ok ? "its sites verify" : why);
        }
    }

    // ---- stream.dat blocks ------------------------------------------------------------------------------------------

    bool ReadStream(uint64_t offset, size_t length, Bytes& out) {
        const StreamInput& stream = *in_.stream;
        if (offset > stream.size || stream.size - offset < length) {
            return false;
        }
        if (length > 64 && payload_read_ + length > stream.payload_budget) {
            budget_hit_ = true;
            return false;
        }
        payload_read_ += length > 64 ? length : 0;
        return stream.read(offset, length, out) && out.size() == length;
    }

    bool TypeMatches(const BlockRef& ref, uint32_t type) const {
        return ref.type == 0 || type == ref.type || (ref.alternate && type == ref.alternate);
    }

    // The production identity check: the header at the block's offset and the CRC-32 of its compressed payload.
    BlockState CheckAt(const BlockRef& ref, uint64_t offset) {
        Bytes header;
        if (!ReadStream(offset, kBlockHeader, header)) {
            return BlockState::kAbsent;
        }
        uint32_t words[6];
        std::memcpy(words, header.data(), sizeof(words));
        const uint32_t id = uint32_t(offset / kBlockUnit);
        if (words[0] != id || words[4] != id || !TypeMatches(ref, words[5]) || words[1] != ref.zsize || words[2] != ref.dsize ||
            words[3] != ref.units) {
            return BlockState::kChanged;
        }
        Bytes payload;
        if (!ReadStream(offset + ref.payload, ref.zsize, payload)) {
            return budget_hit_ ? BlockState::kUnread : BlockState::kAbsent;
        }
        return crc32(0L, payload.data(), uInt(payload.size())) == ref.crc ? BlockState::kIdentical : BlockState::kChanged;
    }

    std::optional<uint64_t> FindMoved(const BlockRef& ref) {
        size_t tried = 0;
        for (const StreamBlock& block : in_.stream->blocks) {
            if (block.offset == ref.offset || block.zsize != ref.zsize || block.dsize != ref.dsize || block.units != ref.units ||
                !TypeMatches(ref, block.type)) {
                continue;
            }
            if (tried++ >= kMovedCandidates || Cancelled()) {
                break;
            }
            if (CheckAt(ref, block.offset) == BlockState::kIdentical) {
                return block.offset;
            }
        }
        return std::nullopt;
    }

    struct ProfileBlocks {
        size_t identical = 0, moved = 0, changed = 0, unread = 0;
        std::string first_moved;
    };

    ProfileBlocks CheckProfile(const std::vector<BlockRef>& refs) {
        ProfileBlocks result;
        for (const BlockRef& ref : refs) {
            if (Cancelled()) {
                ++result.unread;
                continue;
            }
            const BlockState state = CheckAt(ref, ref.offset);
            if (state == BlockState::kIdentical) {
                ++result.identical;
            } else if (state == BlockState::kUnread) {
                ++result.unread;
            } else if (const std::optional<uint64_t> moved = FindMoved(ref)) {
                ++result.moved;
                if (result.first_moved.empty()) {
                    result.first_moved = ref.name + " " + Hex(ref.offset) + " -> " + Hex(*moved);
                }
            } else {
                ++result.changed;
            }
        }
        return result;
    }

    void DataBlocks(const std::string& name, const std::string& production, const std::string& source,
                    const std::vector<BlockRef>& refs, Feature* existing = nullptr) {
        Feature& f = existing ? *existing : Add(name, Truth::kDataSite);
        f.production = production;
        f.source = source;
        std::map<std::string, std::vector<BlockRef>> by_build;
        for (const BlockRef& ref : refs) {
            by_build[ref.build].push_back(ref);
        }
        f.supported = SupportedBy(in_.builds, [&](const GameBuild& b) { return by_build.contains(BuildKey(b)); });
        if (!in_.stream) {
            f.discovery = Discovery::kNotAnalyzed;
            f.limitation = in_.stream_absent;
            return;
        }
        size_t best_found = 0, best_total = 0;
        for (const GameBuild& build : in_.builds) {
            const auto it = by_build.find(BuildKey(build));
            if (it == by_build.end()) {
                Profile(f, build, Verdict::kNotApplicable, "no blocks in its table");
                continue;
            }
            const ProfileBlocks blocks = CheckProfile(it->second);
            const size_t total = it->second.size();
            std::string detail = std::to_string(blocks.identical) + "/" + std::to_string(total) + " identical at its offsets";
            if (blocks.moved) {
                detail += ", " + std::to_string(blocks.moved) + " identical elsewhere (" + blocks.first_moved + ")";
            }
            if (blocks.changed) {
                detail += ", " + std::to_string(blocks.changed) + " not found";
            }
            if (blocks.unread) {
                detail += ", " + std::to_string(blocks.unread) + " not read (payload budget or cancel)";
            }
            Profile(f, build, blocks.identical == total ? Verdict::kAccepted
                              : blocks.unread         ? Verdict::kNotAnalyzable
                                                      : Verdict::kRejected,
                    detail);
            if (blocks.identical + blocks.moved > best_found || best_total == 0) {
                best_found = blocks.identical + blocks.moved;
                best_total = total;
            }
        }
        f.discovery = best_total == 0           ? Discovery::kNotAnalyzed
                      : best_found == best_total ? Discovery::kUnique
                      : best_found              ? Discovery::kPartial
                                                : Discovery::kMissing;
        f.located = Verdict::kNotAnalyzable;
        f.located_detail = "keyed by block offset and CRC-32: a moved block needs a new table entry";
    }

    std::vector<BlockRef> BytecodeRefs() const {
        std::vector<BlockRef> refs;
        for (const GameBuild& build : in_.builds) {
            if (const ExitGameScriptSite* site = exit_game_script_site(BuildKey(build).c_str())) {
                refs.push_back({BuildKey(build), "DATS", site->block, site->zsize, site->dsize, site->units, site->crc,
                                EXIT_GAME_BLOCK_HEADER, kDats, 0});
            }
        }
        return refs;
    }

    std::vector<BlockRef> MenuScreenRefs() const {
        std::vector<BlockRef> refs;
        for (const GameBuild& build : in_.builds) {
            const AlnMenuScreenPiece* pieces = aln_menu_screen_pieces(BuildKey(build).c_str());
            for (size_t i = 0; pieces && i < ALN_MENU_SCREEN_PIECES; ++i) {
                const AlnMenuScreenPiece& p = pieces[i];
                refs.push_back({BuildKey(build), "piece " + std::to_string(i), p.offset, p.zsize, p.dsize, p.units, p.crc,
                                p.payload_offset, kScene, 0});
            }
        }
        return refs;
    }

    std::vector<BlockRef> SceneRefs(bool layout) const {
        std::vector<BlockRef> refs;
        size_t count = 0;
        const AlnControllerScenePatch* scenes = AlnControllerScenePatches(&count);
        for (size_t i = 0; scenes && i < count; ++i) {
            const AlnControllerScenePatch& s = scenes[i];
            if ((std::strcmp(s.name, "menu_layout") == 0) != layout) {
                continue;
            }
            refs.push_back({s.build, s.name, s.offset, s.original_zsize, s.original_dsize, s.block_units, s.original_crc32,
                            s.payload_offset, layout ? kScript : kScene, layout ? 0 : kScript});
        }
        return refs;
    }

    void PromptBlocks() {
        std::vector<BlockRef> refs = SceneRefs(false);
        size_t count = 0;
        const AlnControllerPromptPatch* patches = AlnControllerPromptPatches(&count);
        for (size_t i = 0; patches && i < count; ++i) {
            const AlnControllerPromptPatch& p = patches[i];
            refs.push_back({p.build, p.name, p.offset, p.original_zsize, p.original_dsize, p.block_units, p.original_crc32, 40,
                            kTexture, 0});
        }
        const AlnPromptGlyphAtlas* atlases = AlnPromptGlyphAtlases(&count);
        for (size_t i = 0; atlases && i < count; ++i) {
            const AlnPromptGlyphAtlas& a = atlases[i];
            refs.push_back({a.build, a.name, a.offset, a.original_zsize, a.original_dsize, a.block_units, a.original_crc32, 40,
                            kTexture, 0});
        }
        DataBlocks("Xbox prompts", "aln_controller_prompts_install (launcher/controller_prompts.cpp)",
                   "launcher/controller_prompts_data.c and controller_prompts_glyphs_data.c", refs);
    }

    void TextFix() {
        std::vector<BlockRef> refs;
        std::vector<const AlnTextFix*> fixes;
        for (const GameBuild& build : in_.builds) {
            size_t count = 0;
            const AlnTextFix* first = aln_text_fixes(BuildKey(build).c_str(), &count);
            for (size_t i = 0; first && i < count; ++i) {
                refs.push_back({BuildKey(build), "text " + std::to_string(i), first[i].block, first[i].zsize, first[i].dsize,
                                first[i].units, first[i].crc, ALN_TEXT_FIX_PAYLOAD, kLocalization, 0});
                fixes.push_back(&first[i]);
            }
        }
        DataBlocks("Voice-Over Language text fix", "aln_text_fix_install and aln_text_fix_apply (launcher/text_fix*.c*)",
                   "kFixes (launcher/text_fix.c)", refs);
        Feature& f = features_.back();
        f.limitation = "only CUSA04430's two Portuguese texts have the defect; a build without them needs no fix";
        if (!in_.stream || Cancelled()) {
            return;
        }
        for (size_t i = 0; i < fixes.size(); ++i) {
            const AlnTextFix& fix = *fixes[i];
            const BlockRef& ref = refs[i];
            if (CheckAt(ref, ref.offset) != BlockState::kIdentical || fix.dsize > (4u << 20)) {
                continue;
            }
            Bytes compressed, text(fix.dsize + kImageGuard, 0);
            uLongf length = fix.dsize;
            if (!ReadStream(fix.block + ALN_TEXT_FIX_PAYLOAD, fix.zsize, compressed) ||
                uncompress(text.data(), &length, compressed.data(), uLong(compressed.size())) != Z_OK || length != fix.dsize) {
                continue;
            }
            const bool ok = aln_text_fix_apply(text.data(), fix.dsize, &fix) != 0;
            f.evidence.push_back(std::string(fix.build) + " " + ref.name + ": aln_text_fix_apply " +
                                 (ok ? "finds the original text" : "does not find the original text"));
        }
    }

    // ---- the Stated bytecode ----------------------------------------------------------------------------------------

    void BytecodeBlock() {
        Feature& f = Add("Stated bytecode block (DATS)", Truth::kDataSite);
        if (in_.stream) {
            size_t dats = 0;
            for (const StreamBlock& block : in_.stream->blocks) {
                if (block.type == kDats && dats++ < 2) {
                    f.evidence.push_back("DATS block at " + Hex(block.offset) + ", zsize " + Hex(block.zsize) + ", dsize " +
                                         Hex(block.dsize) + ", units " + Hex(block.units));
                }
            }
            f.evidence.push_back(std::to_string(dats) + " DATS block(s) in " + std::to_string(in_.stream->blocks.size()) +
                                 " walked blocks" + (in_.stream->complete ? "" : " (walk incomplete)"));
        }
        DataBlocks("", "aln_script_stream_install (launcher/exit_game_stream.cpp)", "kSites (launcher/exit_game_script.c)",
                   BytecodeRefs(), &f);
        f.limitation = "Exit Game rows, Online status, Cheats, Store shortcut and True Ultrawide covers are served from this "
                       "block: each needs it to be the build's own";
        gate_ = f.profiles;
    }

    std::string Gate(const GameBuild& build, bool& passed) const {
        for (const ProfileVerdict& v : gate_) {
            if (v.profile == build.label) {
                passed = v.verdict == Verdict::kAccepted;
                return v.verdict == Verdict::kAccepted ? "its bytecode block is identical" : "bytecode block: " + v.detail;
            }
        }
        passed = false;
        return in_.stream ? "no bytecode block in its table" : in_.stream_absent;
    }

    Bytes Copy(size_t capacity) const {
        const BytecodeInput& bytecode = *in_.bytecode;
        Bytes copy(std::max(capacity, bytecode.size) + kImageGuard, 0);
        std::memcpy(copy.data(), bytecode.sdat.data(), bytecode.size);
        return copy;
    }

    std::string StringAnchor(const char* text, const std::vector<std::pair<std::string, uint32_t>>& expected,
                             bool& found_once) const {
        const BytecodeInput& bytecode = *in_.bytecode;
        uint32_t count = 0;
        const int64_t index = exit_game_script_string_index(bytecode.sdat.data(), bytecode.size, text, &count);
        found_once = found_once && count == 1;
        std::string line = std::string("\"") + text + "\": " +
                           (index < 0 ? std::string("absent") : "#" + Hex(uint64_t(index)) + (count > 1 ? " x" + std::to_string(count) : ""));
        std::vector<std::string> references;
        for (const auto& [label, value] : expected) {
            references.push_back(label + " #" + Hex(value));
        }
        if (!references.empty()) {
            line += " (" + Join(references) + ")";
        }
        return line;
    }

    std::string ImportAnchor(const char* name, const std::vector<std::pair<std::string, uint32_t>>& expected,
                             bool& found) const {
        const BytecodeInput& bytecode = *in_.bytecode;
        const int64_t index = exit_game_script_import_index(bytecode.sdat.data(), bytecode.size, name);
        found = found && index >= 0;
        std::string line = std::string("import ") + name + ": " + (index < 0 ? std::string("absent") : "#" + Hex(uint64_t(index)));
        std::vector<std::string> references;
        for (const auto& [label, value] : expected) {
            references.push_back(label + " #" + Hex(value));
        }
        if (!references.empty()) {
            line += " (" + Join(references) + ")";
        }
        return line;
    }

    bool ScriptFeature(Feature& f) {
        if (in_.bytecode) {
            return true;
        }
        f.discovery = Discovery::kNotAnalyzed;
        f.limitation = in_.bytecode_absent;
        for (const GameBuild& build : in_.builds) {
            bool passed = false;
            const std::string gate = Gate(build, passed);
            Profile(f, build, Verdict::kNotAnalyzable, gate);
        }
        return false;
    }

    template <typename Field> std::vector<std::pair<std::string, uint32_t>> ExitValues(Field field) const {
        std::vector<std::pair<std::string, uint32_t>> values;
        for (const GameBuild& build : in_.builds) {
            if (const ExitGameScriptSite* site = exit_game_script_site(BuildKey(build).c_str())) {
                values.emplace_back(Short(build), field(*site));
            }
        }
        return values;
    }

    void ExitGameScript() {
        Feature& f = Add("Exit Game: Options and Select Campaign rows", Truth::kScriptSite);
        f.supported = SupportedBy(in_.builds, [](const GameBuild& b) { return exit_game_script_site(BuildKey(b).c_str()) != nullptr; });
        f.source = "kSites (launcher/exit_game_script.c)";
        f.production = "exit_game_script_patch (launcher/exit_game_script.c), on a scratch copy";
        if (!ScriptFeature(f)) {
            return;
        }
        bool strings = true, imports = true;
        f.evidence.push_back(StringAnchor("credits", ExitValues([](const ExitGameScriptSite& s) { return uint32_t(s.credits); }), strings));
        f.evidence.push_back(StringAnchor(EXIT_GAME_MARKER, ExitValues([](const ExitGameScriptSite& s) { return uint32_t(s.marker); }), strings));
        f.evidence.push_back(StringAnchor("load", ExitValues([](const ExitGameScriptSite& s) { return uint32_t(s.load); }), strings));
        f.evidence.push_back(StringAnchor("LOAD", ExitValues([](const ExitGameScriptSite& s) { return uint32_t(s.load_box); }), strings));
        f.evidence.push_back(ImportAnchor("list_add", ExitValues([](const ExitGameScriptSite& s) { return uint32_t(s.list_add); }), imports));
        f.evidence.push_back(ImportAnchor("list_insert", ExitValues([](const ExitGameScriptSite& s) { return uint32_t(s.list_insert); }), imports));
        f.evidence.push_back(ImportAnchor(EXIT_GAME_MARKER, ExitValues([](const ExitGameScriptSite& s) { return uint32_t(s.exit_app); }), imports));
        f.discovery = strings && imports ? Discovery::kPartial : Discovery::kMissing;
        f.located = Verdict::kNotAnalyzable;
        f.located_detail = "the row sites are bytecode offsets of the build's table; no content locator exists for them";
        for (const GameBuild& build : in_.builds) {
            const ExitGameScriptSite* site = exit_game_script_site(BuildKey(build).c_str());
            if (!site) {
                Profile(f, build, Verdict::kNotApplicable, "no site in its table");
                continue;
            }
            bool passed = false;
            const std::string gate = Gate(build, passed);
            const size_t capacity = std::max<size_t>(site->dsize, in_.bytecode->size) + exit_game_script_extra(site);
            Bytes copy = Copy(capacity);
            const char* why = "";
            const bool ok = exit_game_script_patch(copy.data(), capacity, site, &why) != 0;
            if (passed) {
                Profile(f, build, ok ? Verdict::kAccepted : Verdict::kRejected, ok ? "rows added on a copy" : why);
            } else {
                Profile(f, build, Verdict::kRejected, gate + "; its row checks on this bytecode: " + (ok ? "hold" : why));
            }
        }
        f.limitation = "a row site counts only when the Credits and Load rows return into it (row_returns_to)";
    }

    void OnlineStatusScript() {
        Feature& f = Add("Online status: network box script", Truth::kScriptSite);
        f.supported = SupportedBy(in_.builds, [](const GameBuild& b) { return exit_game_script_site(BuildKey(b).c_str()) != nullptr; });
        f.source = "found by its code in the bytecode (launcher/online_status_script.c)";
        f.production = "online_status_script_patch (launcher/online_status_script.c), on a scratch copy";
        if (!ScriptFeature(f)) {
            return;
        }
        const size_t capacity = in_.bytecode->size + online_status_script_extra();
        Bytes copy = Copy(capacity);
        const char* why = "";
        const bool ok = online_status_script_patch(copy.data(), in_.bytecode->size, capacity, &why) != 0;
        f.discovery = ok ? Discovery::kUnique : Discovery::kMissing;
        Judge(f, ok, why, "its sites are found by their code in this bytecode");
        for (const GameBuild& build : in_.builds) {
            bool passed = false;
            const std::string gate = Gate(build, passed);
            Profile(f, build, passed ? Verdict::kAccepted : Verdict::kRejected, gate);
        }
        f.limitation = "served with the bytecode block: needs that block to be a supported build's";
    }

    void CheatScriptSites() {
        Feature& f = Add("Cheats: script sites", Truth::kScriptSite);
        f.supported = SupportedBy(in_.builds, [](const GameBuild& b) { return script_hook_build(BuildKey(b).c_str()) != nullptr; });
        f.source = "kBuilds (src/script_hook.cpp)";
        f.production = "script_sites_verify (src/script_hook.cpp)";
        if (!ScriptFeature(f)) {
            return;
        }
        bool strings = true;
        std::vector<std::pair<std::string, uint32_t>> player, charging, alien;
        for (const GameBuild& build : in_.builds) {
            if (const ScriptBuild* table = script_hook_build(BuildKey(build).c_str())) {
                player.emplace_back(Short(build), table->player_const);
                charging.emplace_back(Short(build), table->charging_const);
                alien.emplace_back(Short(build), table->enemy_tag_const);
            }
        }
        f.evidence.push_back(StringAnchor("AN.Player.Player_Character", player, strings));
        f.evidence.push_back(StringAnchor("charging", charging, strings));
        f.evidence.push_back(StringAnchor("alien", alien, strings));
        f.discovery = strings ? Discovery::kPartial : Discovery::kMissing;
        f.located = Verdict::kNotAnalyzable;
        f.located_detail = "the sites are windows at offsets of the build's table; no content locator exists for them";
        for (const GameBuild& build : in_.builds) {
            const ScriptBuild* table = script_hook_build(BuildKey(build).c_str());
            if (!table) {
                Profile(f, build, Verdict::kNotApplicable, "no sites in its table");
                continue;
            }
            const char* why = "";
            const unsigned wanted = script_build_cheats(table);
            const unsigned verified = script_sites_verify(in_.bytecode->sdat.data(), in_.bytecode->size, table, wanted, &why);
            Profile(f, build, verified == wanted ? Verdict::kAccepted : Verdict::kRejected,
                    verified == wanted ? "every cheat's sites verify" : why);
        }
    }

    void StoreShortcut() {
        Feature& f = Add("Store shortcut removal", Truth::kScriptSite);
        f.supported = SupportedBy(in_.builds, [](const GameBuild& b) {
            const StoreShortcutBuild* s = store_shortcut_script_build(BuildKey(b).c_str());
            return s && s->guide_store;
        });
        f.source = "kBuilds (launcher/store_shortcut_script.c)";
        f.production = "store_shortcut_script_patch (launcher/store_shortcut_script.c), on a scratch copy";
        if (!ScriptFeature(f)) {
            return;
        }
        bool strings = true;
        f.evidence.push_back(StringAnchor("GUIDE_STORE", {}, strings));
        bool category = true;
        f.evidence.push_back(StringAnchor("commerce_category", {}, category));
        f.discovery = strings && category ? Discovery::kPartial : Discovery::kMissing;
        f.located = Verdict::kNotAnalyzable;
        f.located_detail = "the sites are windows at offsets of the build's table";
        for (const GameBuild& build : in_.builds) {
            if (!store_shortcut_script_build(BuildKey(build).c_str())) {
                Profile(f, build, Verdict::kNotApplicable, "no entry in its table");
                continue;
            }
            Bytes copy = Copy(in_.bytecode->size);
            const char* why = "";
            const int result = store_shortcut_script_patch(copy.data(), in_.bytecode->size, BuildKey(build).c_str(), &why);
            Profile(f, build,
                    result == STORE_SHORTCUT_REMOVED  ? Verdict::kAccepted
                    : result == STORE_SHORTCUT_ABSENT ? Verdict::kNotApplicable
                                                      : Verdict::kRejected,
                    result == STORE_SHORTCUT_REMOVED  ? "removed on a copy"
                    : result == STORE_SHORTCUT_ABSENT ? "neither its table nor this bytecode has a store shortcut"
                                                      : why);
        }
    }

    void UnxAssignments() {
        Feature& f = Add("Unlock UNX Assignments Early", Truth::kScriptSite);
        f.supported = SupportedBy(in_.builds, [](const GameBuild& b) { return unx_assignments_script_build(BuildKey(b).c_str()) != nullptr; });
        f.source = "kBuilds (launcher/unx_assignments_script.c)";
        f.production = "unx_assignments_script_patch (launcher/unx_assignments_script.c), on a scratch copy";
        if (!ScriptFeature(f)) {
            return;
        }
        std::vector<std::pair<std::string, uint32_t>> bounties, requests;
        for (const GameBuild& build : in_.builds) {
            if (const UnxAssignmentsBuild* table = unx_assignments_script_build(BuildKey(build).c_str())) {
                bounties.emplace_back(Short(build), table->bounties);
                requests.emplace_back(Short(build), table->get_bounties);
            }
        }
        bool strings = true;
        f.evidence.push_back(StringAnchor("Bounties", bounties, strings));
        f.evidence.push_back(StringAnchor("getBounties", requests, strings));
        f.discovery = strings ? Discovery::kPartial : Discovery::kMissing;
        f.located = Verdict::kNotAnalyzable;
        f.located_detail = "the world level checks are windows at offsets of the build's table";
        for (const GameBuild& build : in_.builds) {
            if (!unx_assignments_script_build(BuildKey(build).c_str())) {
                Profile(f, build, Verdict::kNotApplicable, "no entry in its table");
                continue;
            }
            Bytes copy = Copy(in_.bytecode->size);
            const char* why = "";
            const bool patched = unx_assignments_script_patch(copy.data(), in_.bytecode->size, BuildKey(build).c_str(), &why) != 0;
            Profile(f, build, patched ? Verdict::kAccepted : Verdict::kRejected, patched ? "lowered on a copy" : why);
        }
    }

    void UltrawideScript() {
        Feature& f = Add("True Ultrawide: videos and pause covers", Truth::kScriptSite);
        f.supported = SupportedBy(in_.builds, [](const GameBuild& b) { return ultrawide_script_build(BuildKey(b).c_str()) != nullptr; });
        f.source = "kBuilds (launcher/ultrawide_script.c)";
        f.production = "ultrawide_script_patch (launcher/ultrawide_script.c), on a scratch copy";
        if (!ScriptFeature(f)) {
            return;
        }
        bool strings = true;
        std::vector<std::pair<std::string, uint32_t>> main, title, ranking;
        for (const GameBuild& build : in_.builds) {
            if (const UltrawideScriptBuild* table = ultrawide_script_build(BuildKey(build).c_str())) {
                main.emplace_back(Short(build), table->menu_main);
                title.emplace_back(Short(build), table->menu_title);
                ranking.emplace_back(Short(build), table->country_ranking);
            }
        }
        f.evidence.push_back(StringAnchor("Menu_Main", main, strings));
        f.evidence.push_back(StringAnchor("Menu_Title", title, strings));
        f.evidence.push_back(StringAnchor("Menu_Country_Ranking", ranking, strings));
        f.discovery = strings ? Discovery::kPartial : Discovery::kMissing;
        f.located = Verdict::kNotAnalyzable;
        f.located_detail = "the sites are windows at offsets of the build's table";
        for (const GameBuild& build : in_.builds) {
            if (!ultrawide_script_build(BuildKey(build).c_str())) {
                Profile(f, build, Verdict::kNotApplicable, "no entry in its table");
                continue;
            }
            Bytes copy = Copy(in_.bytecode->size);
            const char* why = "";
            const bool ok = ultrawide_script_patch(copy.data(), in_.bytecode->size, BuildKey(build).c_str(), &why) != 0;
            Profile(f, build, ok ? Verdict::kAccepted : Verdict::kRejected, ok ? "covers widened on a copy" : why);
        }
    }

    void LocalCoop() {
        Feature& f = Add("Local co-op", Truth::kResourceValidation);
        f.source = "the game's own menus and natives; the port adds no patch";
        f.production = "none: the game's own mode";
        f.supported = "the builds whose menus offer it";
        if (!in_.bytecode) {
            f.discovery = Discovery::kNotAnalyzed;
            f.limitation = in_.bytecode_absent;
            return;
        }
        bool join = true, user = true;
        f.evidence.push_back(StringAnchor("menu__missions__squad_join_local", {}, join));
        f.evidence.push_back(StringAnchor("local_user_join", {}, user));
        const bool offered = exit_game_script_string_index(in_.bytecode->sdat.data(), in_.bytecode->size,
                                                           "menu__missions__squad_join_local", nullptr) >= 0 &&
                             exit_game_script_string_index(in_.bytecode->sdat.data(), in_.bytecode->size, "local_user_join",
                                                           nullptr) >= 0;
        f.discovery = offered ? Discovery::kUnique : Discovery::kMissing;
        f.located = offered ? Verdict::kAccepted : Verdict::kNotApplicable;
        f.located_detail = offered ? "the menus offer local co-op" : "the menus do not offer local co-op";
    }

    const Inputs& in_;
    std::vector<Feature> features_;
    std::vector<ProfileVerdict> gate_;
    Bytes scratch_;
    uint64_t payload_read_ = 0;
    bool budget_hit_ = false;
};

} // namespace

const char* TruthName(Truth truth) {
    switch (truth) {
    case Truth::kExecutableSite: return "EXECUTABLE SITE";
    case Truth::kScriptSite: return "SCRIPT SITE";
    case Truth::kDataSite: return "DATA SITE";
    case Truth::kResourceValidation: return "RESOURCE VALIDATION";
    case Truth::kBuildProfile: return "BUILD PROFILE";
    }
    return "?";
}

const char* DiscoveryName(Discovery discovery) {
    switch (discovery) {
    case Discovery::kUnique: return "unique";
    case Discovery::kMissing: return "missing";
    case Discovery::kAmbiguous: return "ambiguous";
    case Discovery::kPartial: return "partial";
    case Discovery::kUnavailable: return "unavailable";
    case Discovery::kNotAnalyzed: return "not analyzed";
    }
    return "?";
}

const char* VerdictName(Verdict verdict) {
    switch (verdict) {
    case Verdict::kAccepted: return "accepted";
    case Verdict::kRejected: return "rejected";
    case Verdict::kNotApplicable: return "not applicable";
    case Verdict::kNotAnalyzable: return "not analyzable";
    }
    return "?";
}

std::vector<Feature> MapFeatures(const Inputs& inputs) {
    return Mapper(inputs).Run();
}

std::span<const char* const> NotBuildSpecific() {
    return kNotBuildSpecific;
}

} // namespace aln::features
