"""Permanent cheat parity gate.

Discovers every registered cheat and action from src/aln_cheats.h, every script hook from src/script_hook.cpp and
src/script_hook.h, and checks the inventory against every supported build, the DLC configurations the port actually
implements, the regression tests that carry the behaviour, and the prepared game data.

Usage: python tests/cheat_parity_tests.py [--platform Windows|Linux] [--skip-game-data]
"""
from __future__ import annotations

from pathlib import Path
import hashlib
import platform
import re
import sys

ROOT = Path(__file__).resolve().parent.parent
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / 'scripts'))
sys.path.insert(0, str(ROOT / 'tests'))
import feature_parity  # noqa: E402
import game_profiles  # noqa: E402

FAILURES: list[str] = []
CHECKS = 0
PLATFORM = platform.system() or 'unknown'
REQUIRE_GAME_DATA = True


def check(condition, message):
    global CHECKS
    CHECKS += 1
    if not condition:
        FAILURES.append(f'[{PLATFORM}] {message}')


def read(relative):
    return (ROOT / relative).read_text(encoding='utf-8')


def parse_enum(text, name):
    body = re.search(rf'enum class {name}\s*:\s*\w+\s*\{{(.*?)\}};', text, re.S)
    return re.findall(r'\b([A-Z]\w*)\b', body.group(1)) if body else []


def parse_script_actions(text):
    body = re.search(r'typedef enum \{(.*?)\} ScriptAction;', text, re.S)
    return [name.removeprefix('SCRIPT_ACTION_')
            for name in re.findall(r'\b(SCRIPT_ACTION_\w+)\b', body.group(1))] if body else []


def parse_choices(text):
    tables = {}
    for name, body in re.findall(r'(?:inline )?constexpr Choice (\w+)\[\] = \{(.*?)\};', text, re.S):
        tables[name] = [(int(value), saved, label)
                        for value, saved, label in re.findall(r'\{(-?\d+),\s*"([^"]*)",\s*"([^"]*)"\}', body)]
    return tables


def parse_cheats(text):
    body = re.search(r'kCheats\[\]\s*=\s*\{(.*?)\n\};', text, re.S)
    rows = []
    for match in re.finditer(r'\{Cheat::(\w+),\s*"([^"]+)",\s*"([^"]+)",\s*"((?:[^"\\]|\\.)*)",\s*(\w+)(?:,\s*(true|false))?\s*\}',
                             body.group(1), re.S):
        rows.append({'enum': match.group(1), 'key': match.group(2), 'label': match.group(3), 'help': match.group(4),
                     'choices': match.group(5), 'session_only': match.group(6) == 'true'})
    return rows


def parse_actions(text):
    body = re.search(r'kActions\[\]\s*=\s*\{(.*?)\n\};', text, re.S)
    return [{'enum': enum, 'after': after, 'label': label, 'verb': verb}
            for enum, after, label, verb in
            re.findall(r'\{Action::(\w+),\s*Cheat::(\w+),\s*"([^"]+)",\s*"([^"]+)"\}', body.group(1))]


def parse_site_tables(text):
    return {name: re.findall(r'\{SCRIPT_ACTION_(\w+),', body)
            for name, body in re.findall(r'constexpr ScriptSite (\w+)\[\] = \{(.*?)\n\};', text, re.S)}


def parse_build_rows(text):
    body = re.search(r'constexpr ScriptBuild kBuilds\[\]\s*=\s*\{(.*?)\n\};', text, re.S).group(1)
    rows = {}
    for match in re.finditer(r'\{"([^"]+)",', body):
        end = body.find('}', match.start())
        row = body[match.start():end]
        sites = re.search(r'(k\w+Sites)\b', row)
        if sites:
            rows[match.group(1)] = sites.group(1)
    return rows


def parse_site_map(text):
    body = re.search(r'script_site_cheat_bit\(ScriptAction action\)\s*\{(.*?)\n\}', text, re.S).group(1)
    mapping = {}
    for match in re.finditer(r'((?:\s*case SCRIPT_ACTION_\w+:\s*)+)return\s+([^;]+);', body, re.S):
        names = set(re.findall(r'Bit\((?:[A-Za-z_]\w*::)*(?:Cheat|Action)::(\w+)\)', match.group(2)))
        for action in re.findall(r'case (SCRIPT_ACTION_\w+):', match.group(1)):
            mapping[action.removeprefix('SCRIPT_ACTION_')] = names
    return mapping


def parse_patch_counts(text):
    body = re.search(r'SCRIPT_SITE_COUNTS\s*=\s*\{(.*?)\}', text, re.S).group(1)
    return {action: int(count) for action, count in re.findall(r"'(\w+)':\s*(\d+)", body)}


def dlc_catalog(text):
    return [(label, bundle == 'true') for label, bundle in
            re.findall(r'"EP9000-CUSA00062_00-([A-Z0-9]{16})", "\1", kDlcRequiredVersion, (true|false)\}', text)]


def main(argv):
    global PLATFORM, REQUIRE_GAME_DATA
    if '--platform' in argv:
        PLATFORM = argv[argv.index('--platform') + 1]
    REQUIRE_GAME_DATA = '--skip-game-data' not in argv

    cheats_source = read('src/aln_cheats.h')
    menu_source = read('src/aln_cheat_menu.h')
    script_header = read('src/script_hook.h')
    script_source = read('src/script_hook.cpp')
    runtime_pad = read('src/runtime_pad.c')
    noclip_input = read('src/aln_noclip_input.h')
    noclip = read('src/aln_noclip.h')
    cheats_tests = read('tests/cheats_tests.cpp')
    script_tests = read('tests/script_hook_tests.cpp')
    launcher_tests = read('tests/launcher_ui_tests.cpp')
    local_pad_tests = read('tests/local_pad_tests.c')
    addon_tests = read('tests/addon_install_tests.cpp')
    content_tests = read('tests/content_tests.c')
    runtime_addons = read('src/runtime_addons.cpp')
    patch_sites = read('tests/patch_site_tests.py')
    win_runner = read('tools/test.ps1')
    linux_runner = read('tools/build.sh')

    cheat_names = parse_enum(cheats_source, 'Cheat')
    action_names = parse_enum(cheats_source, 'Action')
    cheats = parse_cheats(cheats_source)
    actions = parse_actions(cheats_source)
    choices = parse_choices(cheats_source)
    supported = re.findall(r'"(CUSA\d{5}-\d+\.\d\d)"',
                           re.search(r'kSupportedBuilds\[\]\s*=\s*\{(.*?)\};', cheats_source, re.S).group(1))
    hooked = set(re.findall(r'Bit\((?:[A-Za-z_]\w*::)*(?:Cheat|Action)::(\w+)\)',
                            re.search(r'kHookedEverywhere\s*=\s*(.*?);', cheats_source, re.S).group(1)))
    menu_order = re.findall(r'Cheat::(\w+)',
                            re.search(r'kMenuCheatOrder\[\]\s*=\s*\{(.*?)\};', menu_source, re.S).group(1))

    table_rows = parse_build_rows(script_source)
    site_tables = parse_site_tables(script_source)
    site_map = parse_site_map(script_source)
    script_actions = parse_script_actions(script_header)
    patch_counts = parse_patch_counts(patch_sites)
    fall_builds = set(re.findall(r"'(CUSA\d{5}-\d+\.\d\d)'",
                                 re.search(r'NOCLIP_FALL_BUILDS\s*=\s*\(([^)]*)\)', patch_sites, re.S).group(1)))

    # Inventory: every enum, row, choice table and menu/supported declaration agrees.
    cheat_count = int(re.search(r'kCheatCount\s*=\s*(\d+)', cheats_source).group(1))
    action_count = int(re.search(r'kActionCount\s*=\s*(\d+)', cheats_source).group(1))
    check(len(cheat_names) == cheat_count and len(cheats) == cheat_count,
          f'inventory: {len(cheat_names)} Cheat names, {len(cheats)} rows, kCheatCount {cheat_count}')
    check(len(action_names) == action_count and len(actions) == action_count,
          f'inventory: {len(action_names)} Action names, {len(actions)} rows, kActionCount {action_count}')
    check([row['enum'] for row in cheats] == cheat_names,
          f"inventory: kCheats rows {[row['enum'] for row in cheats]} do not follow the Cheat enum {cheat_names}")
    check([row['enum'] for row in actions] == action_names,
          f"inventory: kActions rows {[row['enum'] for row in actions]} do not follow the Action enum {action_names}")
    check(len({row['key'] for row in cheats}) == len(cheats), 'inventory: two cheats share an alienation.ini key')
    check(len({row['label'] for row in cheats + actions}) == len(cheats) + len(actions),
          'inventory: two rows share a label')
    check(set(menu_order) == set(cheat_names) and len(menu_order) == len(cheat_names),
          f'inventory: kMenuCheatOrder {menu_order} does not list every cheat exactly once')
    check(set(hooked) == set(cheat_names) | set(action_names),
          f'inventory: kHookedEverywhere {sorted(hooked)} is not every registered cheat and action')
    for row in cheats:
        table = choices.get(row['choices'], [])
        check(len(table) >= 2 and len({value for value, _, _ in table}) == len(table),
              f"{row['label']}: choices {row['choices']} is missing, empty or repeats a value")
        check(table and table[0][2] == 'Off', f"{row['label']}: the first choice is not Off")

    builds = [f'{title}-{version}' for title, version, _ in game_profiles.builds()]
    check(builds == ['CUSA00062-1.00', 'CUSA00062-1.06', 'CUSA04430-1.00'],
          f'inventory: the game profiles are {builds}, not the three supported builds')
    check(supported == builds, f'inventory: kSupportedBuilds {supported} is not the profile builds {builds}')
    check(set(table_rows) == set(supported), f'inventory: script hook rows {sorted(table_rows)} are not the supported builds')
    check(set(game_profiles.PROFILES) == {'CUSA00062', 'CUSA04430'},
          'inventory: the game profiles no longer list exactly the two supported titles')

    # Every row has a hook in every build, and every site belongs to a registered hook.
    check(set(script_actions) == set(site_map),
          f'hooks: script_site_cheat_bit does not map {sorted(set(script_actions) - set(site_map))}')
    for row in cheats + actions:
        label = row['label']
        check(label in feature_parity.CHEATS, f'{label}: missing from scripts/feature_parity.py CHEATS')
        check((label in feature_parity.PLATFORM_CHEATS) == (row in cheats),
              f'{label}: platform cheat membership does not follow its row kind')
        for build in builds:
            state, level, note = feature_parity.PARITY[build][label]
            check(state == feature_parity.SUPPORTED, f'{label} [{build}]: {state}, expected SUPPORTED')
            check(level == feature_parity.HEADLESS, f'{label} [{build}]: {level}, expected a headless verification')
            check('Off under Online Play' in note, f'{label} [{build}]: the note does not state the Online Play lockout')

    for build in supported:
        table = site_tables[table_rows[build]]
        mapped = set()
        for action in table:
            if action == 'AIM_PLAYER':  # mouse aiming reads a place there; it is no cheat
                check(action in site_map and not site_map[action], f'{build}: mouse aiming counts as a cheat')
                continue
            check(action in site_map and site_map[action], f'{build}: site action {action} has no cheat mapping')
            mapped |= site_map.get(action, set())
        missing = (set(cheat_names) | set(action_names)) - mapped
        check(not missing, f'{build}: registered rows without a script site: {sorted(missing)}')
        for action in table:
            expected = dict(patch_counts, **({'NOCLIP_FALL': 1} if build in fall_builds else {}))
            check(action in expected, f'{build}: {action} has no patch-site count in tests/patch_site_tests.py')
        for action, count in patch_counts.items():
            actual = table.count(action)
            check(actual == count, f'{build}: {action} has {actual} sites, tests/patch_site_tests.py expects {count}')
        check(table.count('NOCLIP_FALL') == (1 if build in fall_builds else 0),
              f'{build}: the fall_through site does not follow NOCLIP_FALL_BUILDS')
        check(menu_order and set(menu_order) == set(cheat_names), f'{build}: the in-game menu order is incomplete')

    # Every registered row has a test that can fail when its behaviour changes, in both metadata and handler paths.
    combined_tests = cheats_tests + script_tests
    for row in cheats + actions:
        ident = f"{'Cheat' if row in cheats else 'Action'}::{row['enum']}"
        check(ident in cheats_tests, f"{row['label']}: no launcher/session test references {ident}")
        check(ident in script_tests, f"{row['label']}: no script-handler test references {ident}")
        check(row['label'] in cheats_tests, f"{row['label']}: the canonical menu/label test does not name it")
        for choice in choices.get(row.get('choices', ''), []):
            if choice[2] not in ('Off', 'On'):
                check(choice[2] in combined_tests,
                      f"{row['label']}: choice {choice[2]} has no regression evidence")
    for row in cheats:
        if row['session_only']:
            check(row['label'] in launcher_tests, f"{row['label']}: session-only row is not in the launcher test")
    check('for (const CheatInfo& info : kCheats)' in cheats_tests and 'Persisted(info.cheat)' in cheats_tests,
          'persistence: tests/cheats_tests.cpp no longer checks every persisted row')
    check('ManagedSettings()' in cheats_tests and 'ValueFromSaved' in cheats_tests,
          'persistence: saved parsing and managed settings are not covered')
    check('managed == kCheatCount - 1' in cheats_tests,
          'persistence: the managed settings count is not every persisted row')
    check('runtime_cheats_set_online(1)' in cheats_tests and 'for (const CheatInfo& info : kCheats)' in cheats_tests,
          'Online Play: the lock is not checked over every registered row')
    check('Session session;' in cheats_tests and 'Overridden' in cheats_tests,
          'session: the session layer is not checked over every registered row')

    # No Clip's reset has its own input, probe, height/marker and interaction evidence.
    sources = {'src/aln_noclip.h': noclip, 'src/script_hook.cpp': script_source, 'src/runtime_pad.c': runtime_pad,
               'src/aln_noclip_input.h': noclip_input}
    for needle, where in [
        ('RequestGroundReset', 'src/aln_noclip.h'), ('GroundResetFailed', 'src/aln_noclip.h'),
        ('reset_pending_', 'src/aln_noclip.h'), ('script_noclip_request_ground_reset', 'src/script_hook.cpp'),
        ('SDL_GAMEPAD_BUTTON_LEFT_SHOULDER', 'src/runtime_pad.c'),
        ('SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER', 'src/runtime_pad.c'),
        ('SDL_SCANCODE_HOME', 'src/runtime_pad.c'), ('alngpu_visual_diag_key', 'src/runtime_pad.c'),
        ('ALN_NOCLIP_RESET_BUTTONS', 'src/aln_noclip_input.h'), ('hide_chord', 'src/aln_noclip_input.h')]:
        check(needle in sources[where], f'No Clip [{where}]: the ground reset lost {needle}')
    for needle in ('TestNoClipControlGroundReset', 'TestNoClipHandlerGroundReset', 'TestNoClipInteractions',
                   'TestNoClipMovementSpeed', 'GroundResetFailed', 'game.marker.y', 'std::fabs(game.pos.x - x)',
                   'game.placements == placements', 'Cheat::Stealth'):
        check(needle in script_tests, f'No Clip: the handler tests lost {needle}')
    for needle in ('noclip_reset_tests', 'noclip_reset_state_tests', 'alngpu_visual_diag_key',
                   'SDL_SCANCODE_HOME', 'ALN_NOCLIP_RESET_BUTTONS', 'hide_chord', 'visual_diag_key=SDL_SCANCODE_HOME'):
        check(needle in local_pad_tests, f'No Clip: the pad tests lost {needle}')

    # DLC configurations that the port implements: no DLC, installed but disabled, one active, all active. They all
    # share each build's eboot.bin and stream.dat; the runtime only registers and mounts add-on content.
    catalog = dlc_catalog(read('launcher/dlc_catalog.cpp'))
    addons = {label for label, bundle in catalog if not bundle}
    bundles = {label for label, bundle in catalog if bundle}
    check(len(catalog) == 21 and len(addons) == 18 and len(bundles) == 3,
          f'DLC: catalog is {len(catalog)} entries ({len(addons)} add-ons, {len(bundles)} bundles)')
    check('BuildSupportsDlc(title, identity.build->version)' in read('src/runtime_addons.cpp'),
          'DLC: runtime add-on loading no longer follows BuildSupportsDlc')
    check('runtime_content_addon' in runtime_addons and 'IsDlcBundle' in runtime_addons,
          'DLC: runtime add-on loading no longer separates bundles from add-ons')
    check('SCRIPT_ACTION' not in runtime_addons and 'stream.dat' not in runtime_addons,
          'DLC: the add-on overlay reaches script or stream data; it must only register content')
    check('--empty' in win_runner and 'aln-content-tests" --empty' in linux_runner,
          'DLC [all builds, no DLC]: the configuration is not run by both gates')
    check('0 installed, 0 active' in addon_tests, 'DLC [all builds, no DLC]: the startup log is not covered')
    check('kNotUsed' in addon_tests and 'DlcItemState::kInactive' in addon_tests,
          'DLC [CUSA00062-1.06 installed-disabled bundles; CUSA00062-1.00/CUSA04430-1.00 inactive]: '
          'the disabled state is not covered')
    check('registered_addons.empty()' in addon_tests and 'Inactive' in addon_tests,
          'DLC [CUSA00062-1.00/CUSA04430-1.00, installed-disabled]: inactive add-ons are not covered')
    check('--one' in win_runner and 'aln-content-tests" --one' in linux_runner,
          'DLC [CUSA00062-1.06, individual]: the configuration is not run by both gates')
    check('registered_addons.size() == 1' in addon_tests,
          'DLC [CUSA00062-1.06, individual]: one active add-on is not covered')
    check('DLC: 21 installed, 18 active' in addon_tests and 'expected_runtime_active' in addon_tests,
          'DLC [CUSA00062-1.06, all]: all compatible add-ons active is not covered')
    check('check_dlc_support(label, build, code)' in patch_sites and 'def check_dlc_support' in patch_sites,
          'DLC: actual game data no longer checks each build\'s DLC compatibility')
    for name in ('check_script_interpreter', 'check_script_loader', 'check_script_sites', 'check_exit_game', 'check_stream'):
        check(f'def {name}(' in patch_sites, f'actual game data: tests/patch_site_tests.py lost {name}')
    check('check_script_sites(label, build, code)' in patch_sites and 'def check_script_sites' in patch_sites,
          'actual game data: script sites are no longer checked per build')

    # The permanent gates on both platforms.
    check('tests\\cheat_parity_tests.py' in win_runner, 'platform: tools/test.ps1 no longer runs the cheat parity gate')
    check('tests/cheat_parity_tests.py' in linux_runner, 'platform: tools/build.sh no longer runs the cheat parity gate')
    for target in ('aln-script-hook-tests', 'aln-cheats-tests', 'aln-local-pad-tests', 'aln-launcher-ui-tests',
                   'aln-options-shortcut-tests', 'aln-content-tests', 'aln-addon-install-tests', 'aln-exit-game-tests'):
        check(f"'{target}'" in win_runner and target in linux_runner,
              f'platform: {target} is not run by both test gates')
    for path in ('src/aln_cheats.h', 'src/aln_noclip.h', 'src/aln_noclip_input.h', 'src/script_hook.cpp'):
        text = read(path)
        check('_WIN32' not in text and '__linux__' not in text, f'platform: {path} has a cheat platform branch')
    check('aln-script-hook-tests" --noclip' in linux_runner and 'aln-script-hook-tests" --stealth' in linux_runner,
          'platform: Linux does not run the No Clip and Stealth suites')

    # Prepared game data: a missing build is unavailable, never a pass; present builds must be the expected ones.
    for title, version, build in game_profiles.builds():
        key = f'{title}-{version}'
        folder = build['folder']
        for name in ('eboot.bin', 'stream.dat'):
            path = ROOT / 'game' / 'prepared' / folder / name
            if not path.exists():
                message = (f'game data [{key}, {PLATFORM}, all DLC configurations]: unavailable: '
                           f'{path.relative_to(ROOT)} is missing')
                if REQUIRE_GAME_DATA:
                    check(False, message)
                else:
                    print(f'UNAVAILABLE GAME DATA: {message}')
            elif name == 'eboot.bin':
                digest = hashlib.sha256(path.read_bytes()).hexdigest()
                check(digest == build['eboot_sha256'],
                      f'game data [{key}, {PLATFORM}]: eboot.bin fingerprint {digest} is not {build["eboot_sha256"]}')
            else:
                check(path.stat().st_size > 0, f'game data [{key}, {PLATFORM}]: stream.dat is empty')
    complete = feature_parity.PACKAGE_FORMS['COMPLETE']
    check(complete['build'] == 'CUSA00062-1.06' and
          complete['eboot_sha256'] == game_profiles.PROFILES['CUSA00062']['versions']['1.06']['eboot_sha256'],
          'game data: the complete package does not share CUSA00062 1.06\'s executable')

    for text in FAILURES:
        print(f'FAILED: {text}')
    if not FAILURES:
        print(f'cheat parity tests passed ({len(cheats)} cheats, {len(actions)} actions, {len(builds)} builds, '
              f'{len(catalog)} DLC entries, {CHECKS} checks, platform {PLATFORM})')
    return 1 if FAILURES else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
