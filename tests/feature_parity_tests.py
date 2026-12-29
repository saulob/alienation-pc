"""Checks the feature parity contract (scripts/feature_parity.py) against the build profiles, every guest patch table,
the tests that carry its evidence and docs/GAME_BUILDS.md, without game files. tests/patch_site_tests.py checks the same
sites on the real executables.

Usage: python tests/feature_parity_tests.py
"""
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parent.parent
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / 'scripts'))
sys.path.insert(0, str(ROOT / 'tests'))
import feature_parity as parity  # noqa: E402
import game_profiles  # noqa: E402
import prompt_language_tests  # noqa: E402

failures = []
STATUSES = (parity.SUPPORTED, parity.DIFFERENT, parity.UNAVAILABLE)
LEVELS = (parity.STATIC, parity.HEADLESS, parity.MANUAL)
# Only playing the game shows these; no table or headless run can claim more.
MANUAL_ONLY = ('Boot', 'Save', 'Trophies', 'Audio', 'Controller support', 'SMAA', 'FSR', 'Texture filtering', 'Online',
               'Matching2', 'P2P')


def check(condition, text):
    if not condition:
        failures.append(text)


def read(relative):
    return (ROOT / relative).read_text(encoding='utf-8')


def keys():
    return [f'{title}-{version}' for title, version, _ in game_profiles.builds()]


def columns():
    return [key for key, _ in parity.COLUMNS]


def cpp_builds():
    """build key -> (resolution sites array name, frame rate) from launcher/game_profile.cpp."""
    source = read('launcher/game_profile.cpp')
    table = re.search(r'constexpr GameBuild kGameBuilds\[\] = \{(.*?)\n\};', source, re.S).group(1)
    found = {}
    for entry in re.findall(r'\n    \{(.*?)\n    \},', table, re.S):
        fields = [f.strip().rstrip(',') for f in entry.strip().split('\n')]
        found[fields[3].strip('"')] = (fields[9], fields[10])
    return source, found


def resolution_sites(source, name):
    body = re.search(rf'{name}\[\] = \{{(.*?)\n\}};', source, re.S)
    if not body:
        return []
    return [(int(offset, 16), int(length), int(budget))
            for offset, length, budget in re.findall(r'\{(0x[0-9a-f]+), (\d+), \{[^}]*\}, \w+, \d, (\d)\}', body.group(1))]


def table_keys(relative):
    return set(re.findall(r'\{"(CUSA\d{5}-\d+\.\d\d)"', read(relative)))


def check_declarations():
    """Every build and form declares every feature with a status and a verification level, and nothing else."""
    check(set(parity.PARITY) == set(keys()), f'parity builds {sorted(parity.PARITY)} are not the supported {keys()}')
    for key, features in parity.PARITY.items():
        check(set(features) == set(parity.FEATURES), f'{key}: features {sorted(set(parity.FEATURES) ^ set(features))}')
    for column in columns():
        check(column in parity.PARITY or column in parity.PACKAGE_FORMS, f'docs column {column} is no build or form')
        for feature in parity.FEATURES:
            state, level, note = parity.status(column, feature)
            check(state in STATUSES, f'{column} {feature}: unknown status {state}')
            check(level in LEVELS, f'{column} {feature}: unknown verification {level}')
            check(state == parity.SUPPORTED or len(note.strip()) >= 12, f'{column} {feature}: {state} without a reason')
            check(feature not in MANUAL_ONLY or level == parity.MANUAL,
                  f'{column} {feature}: {level}, but only the game can show it')
            check(level != parity.HEADLESS or re.search(r'tests/\w+\.(c|cpp|py)', note),
                  f'{column} {feature}: headless verification without naming its test')


def check_guest_patches():
    """A supported guest patch names the build in its table; an unsupported one never does."""
    source, builds = cpp_builds()
    tables = {name: table_keys(name) for name in ('src/skip_intro.c', 'src/exit_game.c', 'launcher/exit_game_script.c',
                                                  'launcher/controller_prompts_data.c',
                                                  'launcher/controller_prompts_glyphs_data.c', 'launcher/menu_buttons.c',
                                                  'src/online_status.c', 'launcher/unx_assignments_script.c')}
    prompts, glyphs = read('launcher/controller_prompts_data.c'), read('launcher/controller_prompts_glyphs_data.c')
    for key in keys():
        resolution_name, frame_rate = builds[key]
        sites = resolution_sites(source, resolution_name)
        exit_game = key in tables['src/exit_game.c'] and key in tables['launcher/exit_game_script.c']
        atlases = re.search(r'(\d+) glyph atlases', parity.PARITY[key]['Xbox prompts'][2])
        evidence = {
            '60 FPS': frame_rate != 'nullptr',
            'Render Resolution': len([s for s in sites if not s[2]]) == 2,
            'Aspect Ratio': len([s for s in sites if not s[2]]) == 2,
            'True Ultrawide': len([s for s in sites if not s[2]]) == 2,
            'GPU heap scaling': len([s for s in sites if s[2]]) == 2,
            'Skip Intro': key in tables['src/skip_intro.c'],
            'Exit Game: Options': exit_game,
            'Exit Game: Select Campaign': exit_game,
            'Xbox prompts': prompts.count(f'{{"{key}",') == 9 and atlases is not None and
                            glyphs.count(f'{{"{key}",') == int(atlases.group(1)),
            'Asian Menu Buttons': key in tables['launcher/menu_buttons.c'],
            'Online status': key in tables['src/online_status.c'],
            'Unlock UNX Assignments Early': key in tables['launcher/unx_assignments_script.c'],
        }
        for feature, present in evidence.items():
            state = parity.PARITY[key][feature][0]
            check(present == (state == parity.SUPPORTED), f'{key} {feature}: {state} but the patch tables say {present}')
    for name, found in tables.items():
        check(found <= set(keys()), f'{name} names unsupported builds {sorted(found - set(keys()))}')
    patch_sites = read('tests/patch_site_tests.py')
    for key in keys():
        check(f"'{key}'" in patch_sites, f'tests/patch_site_tests.py does not check {key} on its executable')


def registered(test):
    """tools/test.ps1 runs the Python test, or builds and runs the test target."""
    runner = read('tools/test.ps1')
    if test.endswith('.py'):
        return f'tests\\{test}' in runner
    cmake = read('CMakeLists.txt') + read('launcher/CMakeLists.txt')
    return f"'{test}'" in runner and f'add_executable({test} ' in cmake


def check_semantic_evidence():
    """A headless claim is carried by a test that runs the build, and says what that test proves."""
    menu_test = read('tests/exit_game_menu_tests.c')
    builds = re.search(r'builds\[\] = \{(.*?)\};', menu_test)
    check(registered('aln-exit-game-menu-tests'), 'the Exit Game menu test is not run by tools/test.ps1')
    check(registered('prompt_language_tests.py'), 'the prompt language test is not run by tools/test.ps1')
    check(registered('aln-online-status-tests'), 'the online status test is not run by tools/test.ps1')
    check(registered('aln-frame-pacing-tests'), 'the frame pacing test is not run by tools/test.ps1')
    timing = read('tests/patch_site_tests.py')
    for key in keys():
        check(parity.PARITY[key]['Frame rate'][0] != parity.SUPPORTED or re.search(rf"'{key}': \(0x[0-9a-f]+, ", timing),
              f'{key}: Frame rate without the game\'s timing checked on its executable')
    for key in keys():
        check(builds is not None and f'"{key}"' in builds.group(1), f'{key}: the Exit Game menus are not executed')
        languages = prompt_language_tests.LANGUAGES.get(key, {})
        note = parity.PARITY[key]['Xbox prompts in every language'][2]
        check(note.startswith(f'{len(languages)} languages'), f'{key}: the language note does not count '
                                                              f'{len(languages)} languages')
        check(('kr, jp, cn' in note) == ('kr' in languages), f'{key}: the note and the test disagree on kr, jp, cn')

    # Asian Menu Buttons: off by default, the build's own answer in the note, and Cross fixed where there is no getter.
    check('{kAsianMenuButtonsKey, "0"}' in read('launcher/settings.cpp'), 'Asian Menu Buttons is not off by default')
    check('kAsianMenuButtonsKey, false, "Off", "On"' in read('launcher/launcher.cpp'),
          'the Asian Menu Buttons toggle does not default to Off')
    menu_test = read('tests/menu_buttons_tests.c')
    check(registered('aln-menu-buttons-tests'), 'the menu buttons test is not run by tools/test.ps1')
    for key in keys():
        state, _, note = parity.PARITY[key]['Asian Menu Buttons']
        native = re.search(r'chosen_layout\("' + re.escape(key) + r'", (\d)\)', menu_test)
        if state == parity.SUPPORTED:
            check(native is not None, f'{key}: Asian Menu Buttons is not run by tests/menu_buttons_tests.c')
            if native:
                check(('native On' in note) == (native.group(1) == '1'), f'{key}: the note has the wrong native layout')
        else:
            check('Cross always confirms' in note and native is None, f'{key}: unavailable without the scripts\' Cross')

    install = read('launcher/game_install.cpp')
    install_test = read('tests/game_install_tests.cpp')
    check('TestInstallLineage(scratch);' in install_test and registered('aln-game-install-tests'),
          'the install lineage is not tested')
    for name, form in parity.PACKAGE_FORMS.items():
        update, remove = form['differs'].get('Install Update'), form['differs'].get('Remove Update')
        check(update is not None and update[0] == parity.DIFFERENT and 'refused before any change' in update[2],
              f'{name}: Install Update is not refused')
        check(remove is not None and remove[0] == parity.UNAVAILABLE, f'{name}: Remove Update is offered')
    check('RefuseUpdateOverCompletePackage(roots, hooks, builds, build)' in install and
          'InstallStatus::kAlreadyContainsUpdate' in install, 'an update over a complete package is not refused')
    check('== InstallProvenance::kUpdateLayers' in install, 'Remove update does not require official update layers')


def check_overlaps():
    """No two guest sites of one build touch the same bytes (static: from the tables)."""
    source, builds = cpp_builds()
    skip = read('src/skip_intro.c')
    exit_game = read('src/exit_game.c')
    menu = read('launcher/menu_buttons.c')
    frame_rates = dict(re.findall(r'constexpr AlnFrameRatePatch (\w+) = \{(0x[0-9a-f]+),', source))
    for key in keys():
        resolution_name, frame_rate = builds[key]
        spans = [(offset, offset + length + 4) for offset, length, _ in resolution_sites(source, resolution_name)]
        if frame_rate != 'nullptr':
            at = int(frame_rates[frame_rate.lstrip('&')], 16)
            spans.append((at, at + 4))
        row = re.search(r'\{"' + key + r'", (0x[0-9a-f]+), (0x[0-9a-f]+), (0x[0-9a-f]+), (0x[0-9a-f]+)\}', skip)
        check((row is not None) == (f'"{key}"' in skip), f'{key}: the Skip Intro row does not parse')
        if row:
            is_down, _, update, _ = (int(v, 16) for v in row.groups())
            spans += [(is_down, is_down + 5), (update, update + 10)]
        row = re.search(r'\{"' + key + r'",' + r',\s*'.join([r'\s*(0x[0-9a-f]+)u'] * 10) + r'\}', exit_game)
        check((row is not None) == (f'"{key}"' in exit_game), f'{key}: the Exit Game row does not parse')
        if row:
            exit_app, _, text_copy, _, box_text = (int(v, 16) for v in row.groups()[:5])
            spans += [(exit_app + 7, exit_app + 13), (text_copy, text_copy + 5), (box_text, box_text + 5)]
        row = re.search(r'\{"' + key + r'", (0x[0-9a-f]+)u, (0x[0-9a-f]+)u, 0x[0-9a-f]+u, 0x[0-9a-f]+u\}', menu)
        check((row is not None) == (f'"{key}"' in menu), f'{key}: the menu button row does not parse')
        if row:
            spans += [(int(v, 16) + 3, int(v, 16) + 7) for v in row.groups()]
        check(len(spans) >= 9, f'{key}: only {len(spans)} guest sites found')
        spans.sort()
        check(all(a[1] <= b[0] for a, b in zip(spans, spans[1:])), f'{key}: guest patch sites overlap: {spans}')


def check_regions():
    expected = {'CUSA00062': ('EUR', 'EP'), 'CUSA04430': ('ASIA/KR', 'HP')}
    for title, profile in game_profiles.PROFILES.items():
        check(title in expected, f'{title} has no expected region')
        if title in expected:
            region, prefix = expected[title]
            check(profile['region'] == region, f'{title}: region {profile["region"]}, expected {region}')
            check(profile['content_id'].startswith(prefix), f'{title}: content id {profile["content_id"]} is not {prefix}')
        check(not re.search(r'\bUSA\b', profile['region']), f'{title}: region says USA')
    for relative in ('docs/GAME_BUILDS.md', 'README.md'):
        for line in read(relative).splitlines():
            if 'CUSA04430' in line:
                check(not re.search(r'\bUSA\b', line), f'{relative} calls CUSA04430 USA: {line.strip()}')
            if 'CUSA04181' in line:
                check(re.search(r'not supported|unsupported|no game data|not owned', line, re.I) is not None,
                      f'{relative} names CUSA04181 without saying it is unsupported: {line.strip()}')
    check('CUSA04181' not in game_profiles.PROFILES, 'CUSA04181 is supported without game data')
    for relative in ('launcher/game_profile.cpp', 'src/skip_intro.c', 'src/exit_game.c', 'launcher/exit_game_script.c',
                     'launcher/menu_buttons.c', 'launcher/controller_prompts_data.c'):
        check('CUSA04181' not in read(relative), f'{relative} names CUSA04181')


def check_package_forms():
    """A package form runs as its build only through that build's executable fingerprint, and keeps its online key."""
    install = read('launcher/game_install.cpp')
    files = read('launcher/game_files.cpp')
    for name, form in parity.PACKAGE_FORMS.items():
        title, version = form['build'].split('-')
        build = game_profiles.PROFILES[title]['versions'][version]
        aliases = [a for a in build.get('package_aliases', ()) if a['name'] == form['alias']]
        check(len(aliases) == 1, f'{name}: {form["build"]} has no {form["alias"]} alias')
        check(form['eboot_sha256'] == build['eboot_sha256'], f'{name}: executable fingerprint is not {form["build"]}\'s')
        check(name not in keys() and f'"{name}' not in read('launcher/game_profile.cpp'),
              f'{name} became a build key of its own')
        for feature in form['differs']:
            check(feature in parity.FEATURES, f'{name}: {feature} is no feature')
    check('sha == identity.build->eboot_sha256 || (sha.empty() && !identity.alias)' in install,
          'a complete package is not refused without a readable, matching eboot.bin')
    check('identity.alias ? "eboot.bin of the complete package is not the supported build\'s"' in files,
          'an installed complete package is not checked against the build\'s eboot.bin')


def check_identity():
    """Runtime identity and installation provenance are separate: a complete package runs as its build without its lineage."""
    check(set(parity.IDENTITY) == set(columns()), 'the identity table does not cover every column')
    for column in columns():
        runtime, provenance, online = parity.IDENTITY[column]
        build = parity.PACKAGE_FORMS[column]['build'] if column in parity.PACKAGE_FORMS else column
        check(runtime == build, f'{column}: runs as {runtime}, not {build}')
        check(online == runtime and f'lobby key {online}' in parity.status(column, 'Online')[2],
              f'{column}: the online key is not the runtime identity')
        title, version = build.split('-')
        layers = game_profiles.PROFILES[title]['versions'][version]['layers']
        update = any(layer['update'] for layer in layers)
        layered = 'update layers' in provenance and 'no update layer' not in provenance
        check(layered == (update and column not in parity.PACKAGE_FORMS),
              f'{column}: provenance "{provenance}" does not match how it is installed')
        removable = parity.status(column, 'Remove Update')[0] == parity.SUPPORTED
        check(removable == layered, f'{column}: Remove Update does not follow the provenance')


def check_online_keys():
    online = {key: parity.PARITY[key]['Online'][2] for key in keys()}
    for key, note in online.items():
        check(key in note, f'{key}: the online note does not name its lobby key')
    check(len(set(online.values())) == len(online), 'two builds share an online note')
    for name, form in parity.PACKAGE_FORMS.items():
        check(form['build'] in keys(), f'{name}: online key {form["build"]} is not a build key')


# Suites that exist on one platform only, with what covers the same ground on the other.
WINDOWS_ONLY_SUITES = {
    'aln-memory-windows-tests': 'aln-runtime-tests (Linux memory and fiber layers)',
    'aln-crash-guard-tests': 'the loader\'s POSIX fault handler; no Windows crash guard on Linux',
    'aln-log-tests': 'runtime_log_posix.c; the Windows test covers closed standard handles',
    'aln-update-helper-tests': 'the AppImage replaces itself without trg-updater.exe (aln-update-tests)',
    'aln-windows-hardening-tests': 'none: section views, the DLL search path and trg-updater.exe are Windows only',
}
LINUX_ONLY_SUITES = ('aln-runtime-tests', 'aln-sigpipe-tests')
# Linux has no Windows API for these; everything else must be offered on Linux too.
LINUX_UNAVAILABLE = ('Allow overlay programs',)


def windows_suites():
    return set(re.findall(r"'(aln-[a-z0-9-]+-tests)'", read('tools/test.ps1')))


def linux_suites():
    script = read('tools/build.sh')
    found = set()
    for name in ('tests', 'lobby_tests'):
        match = re.search(rf'^{name}=\(([^)]*)\)', script, re.M)
        check(match is not None, f'tools/build.sh has no {name}=(...) list')
        if match:
            found |= set(match.group(1).split())
    return found, script


def check_platforms():
    """Every platform feature is declared for Windows, Linux and the Steam Deck, and the sources agree."""
    states = (parity.SUPPORTED, parity.EQUIVALENT, parity.UNAVAILABLE)
    for feature, entry in parity.PLATFORM_FEATURES.items():
        check(len(entry) == 5, f'{feature}: not (Windows, Linux, Steam Deck, builds, note)')
        windows, linux, deck, builds, note = entry
        check(all(state in states for state in (windows, linux, deck)), f'{feature}: unknown platform state')
        check(windows == parity.SUPPORTED, f'{feature}: Windows is the reference and supports every feature')
        check(bool(note.strip()), f'{feature}: no note')
        check(builds == parity.ALL_BUILDS or builds in parity.FEATURES, f'{feature}: builds {builds!r} is no build feature')
        check(parity.platform_builds(feature), f'{feature}: no build has it')
        check((linux == parity.UNAVAILABLE) == (feature in LINUX_UNAVAILABLE),
              f'{feature}: Linux leaves it out without a platform reason, or offers what it cannot')
        check(deck != parity.UNAVAILABLE or linux == parity.UNAVAILABLE, f'{feature}: the Steam Deck drops a Linux feature')
    check(parity.platform_builds('Local co-op') == ['CUSA00062-1.06', 'COMPLETE'],
          'Local co-op is offered where the game has none')

    renderers = [feature for feature in parity.PLATFORM_FEATURES if 'renderer' in feature.lower()]
    check(renderers == ['Vulkan renderer'], f'Vulkan must be the only released renderer, the table lists {renderers}')
    check(not re.search(r'opengl|direct3d|d3d11', ' '.join(parity.PLATFORM_FEATURES) + ' ' +
                        ' '.join(entry[4] for entry in parity.PLATFORM_FEATURES.values()), re.I),
          'the platform table advertises OpenGL or Direct3D 11')
    process = read('launcher/game_process.h')
    check(re.search(r'#ifdef _WIN32\s*\n(?:.*\n)*?inline constexpr bool kSeparateGameProcessAvailable = true;\s*\n#else\s*\n'
                    r'inline constexpr bool kSeparateGameProcessAvailable = false;', process) is not None,
          'Allow overlay programs is not Windows only')
    modes = re.search(r'kFrameRateModes\{([^}]*)\}', read('gpu/shim/aln_frame_pacing.h')).group(1)
    named = next(feature for feature in parity.PLATFORM_FEATURES if feature.startswith('Frame rate ('))
    shown = ['Unlimited' if mode.strip() == '0' else mode.strip() for mode in modes.split(',')]
    check(named == f'Frame rate ({", ".join(shown)})', f'the Frame rate modes are {shown}, the table says {named}')
    choices = re.findall(r'\{"(\d+)", \d+, \d+, "[^"]+"\}', read('src/aln_frame_rate_choice.h'))
    check(choices == [mode.strip() for mode in modes.split(',')] and
          'for (const frame_rate::Choice& choice : frame_rate::kChoices)' in read('launcher/launcher.cpp'),
          'the launcher offers other Frame rates')
    check('CanRepeatFrames() const override { return true; }' in read('gpu/shadps4/video_core/renderer_vulkan/vk_presenter.h'),
          'the Vulkan presenter no longer repeats frames')
    present = read('gpu/shim/aln_present.h')
    check('GAMESCOPE_WAYLAND_DISPLAY' in present and 'return !windows && gamescope_wayland_display' in present,
          'Gamescope detection changed')
    paths = read('launcher/paths.cpp')
    for needle in ('"ALN_PORTABLE_DIR"', '"APPIMAGE"', '"XDG_DATA_HOME"', 'AlienationPC'):
        check(needle in paths, f'launcher/paths.cpp lost {needle}: the Linux data folder rules changed')
    config = read('launcher/update_config.cpp')
    check('-x86_64.AppImage"' in config and 'HasOriginalAppImage(appimage)' in config,
          'the Linux updater does not replace the original AppImage')
    check('sigaction(SIGPIPE, &ignore_pipe' in read('src/loader.c'), 'Linux would end on a closed peer (SIGPIPE)')
    check('runtime_integrity_flush(1);' in read('src/loader.c'), 'a power loss could cut the integrity record short')

    windows = windows_suites()
    linux, script = linux_suites()
    for suite in sorted(windows - linux):
        check(suite in WINDOWS_ONLY_SUITES, f'{suite} runs on Windows only: add it to tools/build.sh or name its '
                                            'Linux counterpart')
    for suite in sorted(linux - windows):
        check(suite in LINUX_ONLY_SUITES, f'{suite} runs on Linux only without a reason')
    for suite in WINDOWS_ONLY_SUITES:
        check(suite in windows, f'{suite} is listed as Windows only but tools/test.ps1 does not run it')
    python_linux = set(re.findall(r'(tests/\w+\.py|tools/prompts/\w+\.py)', script))
    python_windows = {name.replace('\\', '/') for name in re.findall(r"'python' '([^']+\.py)'", read('tools/test.ps1'))}
    check(python_windows <= python_linux, f'Python suites missing from tools/build.sh: {sorted(python_windows - python_linux)}')


def check_dlc_parity():
    """DLC coverage and policy stay explicit across Windows, Linux and every supported build."""
    win_runner = read('tools/test.ps1')
    linux_set, linux_script = linux_suites()
    for target in ('aln-addon-install-tests', 'aln-content-tests'):
        check(registered(target), f'Windows/CMake DLC parity: {target} is not registered in CMake and tools/test.ps1')
        check(target in linux_set, f'Linux DLC parity: {target} is missing from tools/build.sh tests=(...)')
    for mode in ('--empty', '--one', '--limit', '--queue-full'):
        check(f"Args = @('{mode}')" in win_runner, f'Windows DLC parity: tools/test.ps1 lost aln-content-tests {mode}')
        check(f'aln-content-tests" {mode}' in linux_script,
              f'Linux DLC parity: tools/build.sh lost aln-content-tests {mode}')
    check('DlcPackages = $true' in win_runner, 'Windows DLC parity: tools/test.ps1 lost optional -DlcPackages wiring')

    expected_dlc_policy = {
        'CUSA00062-1.00': parity.UNAVAILABLE,
        'CUSA00062-1.06': parity.SUPPORTED,
        'CUSA04430-1.00': parity.UNAVAILABLE,
    }
    check(set(keys()) == set(expected_dlc_policy),
          f'DLC build policy: supported builds {keys()} do not match explicit DLC policies {sorted(expected_dlc_policy)}')
    for key in keys():
        state, level, note = parity.PARITY[key]['DLC']
        expected = expected_dlc_policy.get(key)
        check(state == expected, f'DLC build policy ({key}): status {state}, expected {expected}')
        check(level == parity.HEADLESS, f'DLC build policy ({key}): verification {level}, expected {parity.HEADLESS}')
        if key == 'CUSA00062-1.00':
            check('Inactive' in note and '1.06' in note, f'DLC build policy ({key}): note must explain Inactive/1.06')
        elif key == 'CUSA04430-1.00':
            check('incompatible' in note.lower() and '0 active' in note,
                  f'DLC build policy ({key}): note must state European DLC is incompatible with 0 active')
    catalog = read('launcher/dlc_catalog.h')
    total = re.search(r'kDlcCatalogCount = (\d+);', catalog)
    bundles = re.search(r'kDlcBundleCount = (\d+);', catalog)
    addons = int(total.group(1)) - int(bundles.group(1)) if total and bundles else -1
    check(parity.PARITY['CUSA00062-1.06']['DLC'][2].startswith(f'{addons} European CUSA00062 add-ons') and
          f'{bundles.group(1) if bundles else "?"} bundle packages are refused' in parity.PARITY['CUSA00062-1.06']['DLC'][2],
          f'DLC build policy: the 1.06 note does not count the {addons} add-ons and refused bundles of launcher/dlc_catalog.h')
    check('    check_dlc_support(label, build, code)' in read('tests/patch_site_tests.py'),
          'DLC build policy: tests/patch_site_tests.py no longer checks the add-on support of each executable')
    check(parity.platform_builds('DLC (European CUSA00062 1.06 add-ons)') == ['CUSA00062-1.06', 'COMPLETE'],
          'DLC platform parity: European DLC must apply only to CUSA00062-1.06 and its complete package form')

    addon_test = read('tests/addon_install_tests.cpp')
    content_test = read('tests/content_tests.c')
    check('CreateJunction' in addon_test and 'create_directory_symlink' in addon_test,
          'Windows/Linux DLC safety parity: tests/addon_install_tests.cpp must cover both junctions and POSIX symlinks')
    check('create_junction' in content_test and 'symlink(' in content_test and 'EROFS' in content_test,
          'Windows/Linux DLC safety parity: tests/content_tests.c must cover junctions, POSIX symlinks and EROFS')
    for path in ('tools/test.ps1', 'tools/build.sh', 'tests/addon_install_tests.cpp'):
        text = read(path)
        check(re.search(r'[A-Za-z]:\\[A-Za-z]', text) is None,
              f'DLC hygiene ({path}): local drive path must never be hardcoded')


def check_cheats_and_options():
    """Cheat rows follow the builds with cheat sites; No Clip names its fall_through skip exactly where the game has one;
    the Store shortcut is removed only where it exists; every row's test is run by tools/test.ps1."""
    cheats = read('src/aln_cheats.h')
    listed = re.search(r'kSupportedBuilds\[\] = \{([^}]*)\}', cheats)
    cheat_builds = set(re.findall(r'"(CUSA\d{5}-\d+\.\d\d)"', listed.group(1))) if listed else set()
    hook_builds = set(re.findall(r'\{"(CUSA\d{5}-\d+\.\d\d)", 0x[0-9a-f]+u, ', read('src/script_hook.cpp')))
    rows = set(re.findall(r'\{Cheat::\w+, "[^"]+", "([^"]+)"', cheats))
    action_rows = {'Add 10 Ability Points', 'Level Up (+1 Level)', 'Add XP Multiplier (+1x)'}
    check(rows == set(parity.CHEATS) - action_rows, f'cheat rows {sorted(rows)} do not match the parity contract')
    check(set(parity.PLATFORM_CHEATS) == rows, 'the platform cheat rows are not the eight cheat rows')
    for feature in parity.CHEATS:
        check(feature in parity.FEATURES, f'{feature} is not a declared feature')
        for key in keys():
            check(parity.PARITY[key][feature][0] == parity.SUPPORTED,
                  f'{key} {feature}: a cheat must be supported on every build')
    for feature in ('Cheats (offline and local play)', 'Stealth Mode'):
        check(all(parity.PLATFORM_FEATURES[feature][i] == parity.SUPPORTED for i in range(3)),
              f'{feature}: cheats must be supported on Windows, Linux and Steam Deck')
    sites = read('tests/patch_site_tests.py')
    fall = re.search(r'^NOCLIP_FALL_BUILDS = \(([^)]*)\)', sites, re.M)
    fall_builds = set(re.findall(r"'(CUSA\d{5}-\d+\.\d\d)'", fall.group(1))) if fall else set()
    check(fall is not None, 'tests/patch_site_tests.py lost NOCLIP_FALL_BUILDS')
    store = read('launcher/store_shortcut_script.c')
    for key in keys():
        offered = key in cheat_builds and key in hook_builds
        for feature in parity.CHEATS:
            state = parity.PARITY[key][feature][0]
            check((state == parity.SUPPORTED) == offered, f'{key} {feature}: {state}, but the cheat tables say {offered}')
        note = parity.PARITY[key]['No Clip'][2]
        check(('fall_through drop skipped' in note) == (key in fall_builds) and
              ('no fall_through drop' in note) == (key not in fall_builds),
              f'{key} No Clip: the note and NOCLIP_FALL_BUILDS disagree on the fall_through drop')
        check(('confirmed in game' in note) == (key == 'CUSA00062-1.06'),
              f'{key} No Clip: only CUSA00062 1.06 was confirmed in game')
        row = re.search(r'\{"' + re.escape(key) + r'", 0x[0-9a-f]+u, 0x[0-9a-f]+u, (\d+),', store)
        removable = row is not None and row.group(1) != '0'
        check(row is not None, f'{key}: launcher/store_shortcut_script.c has no row')
        check((parity.PARITY[key]['Store shortcut removal'][0] == parity.SUPPORTED) == removable,
              f'{key} Store shortcut removal: the table and launcher/store_shortcut_script.c disagree')
    check(registered('cheat_parity_tests.py'), 'the permanent cheat parity gate is not run by tools/test.ps1')
    for target in ('aln-cheats-tests', 'aln-script-hook-tests', 'aln-options-shortcut-tests', 'aln-store-shortcut-tests',
                   'aln-unx-assignments-tests'):
        check(registered(target), f'{target} is not run by tools/test.ps1')
    check("Args = @('--noclip')" in read('tools/test.ps1'), 'tools/test.ps1 does not run the No Clip scenarios')
    check("Args = @('--stealth')" in read('tools/test.ps1') and '--stealth' in read('tools/build.sh'),
          'the Stealth Mode scenarios are not in both test gates')
    for key in keys():
        for feature in parity.CHEATS:
            check('Off under Online Play' in parity.PARITY[key][feature][2],
                  f'{key} {feature}: the note does not state the Online Play lockout')


def check_docs():
    text = read('docs/GAME_BUILDS.md')
    check(parity.markdown_table() in text and parity.identity_table() in text,
          'docs/GAME_BUILDS.md does not hold the current parity tables (python scripts/feature_parity.py)')
    check(parity.platform_table() in read('docs/LINUX.md'),
          'docs/LINUX.md does not hold the current platform table (python scripts/feature_parity.py --platforms)')


def main():
    check_declarations()
    check_guest_patches()
    check_semantic_evidence()
    check_overlaps()
    check_regions()
    check_package_forms()
    check_identity()
    check_online_keys()
    check_platforms()
    check_dlc_parity()
    check_cheats_and_options()
    check_docs()
    for text in failures:
        print(f'FAILED: {text}')
    if not failures:
        print(f'feature parity tests passed ({len(parity.PARITY)} builds, {len(parity.PACKAGE_FORMS)} package form, '
              f'{len(parity.FEATURES)} features, {len(parity.PLATFORM_FEATURES)} platform features)')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
