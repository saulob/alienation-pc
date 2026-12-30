"""The release contract, without building or network: one version source, the updater's release address and asset
names against the packaging scripts, the desktop entry and AppStream metadata, the forbidden-file and licence lists of
both packagers, the FFmpeg pin, the release notes and the names of the tracked files.

Usage: python tests/release_contract_tests.py
"""
from pathlib import Path
import hashlib
import re
import subprocess
import sys
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parent.parent
failures = []
checks = 0


def check(condition, text):
    global checks
    checks += 1
    if not condition:
        failures.append(text)


def read(relative):
    return (ROOT / relative).read_text(encoding='utf-8')


VERSION_PATTERN = r'project\(alienation_pc VERSION ([0-9]+\.[0-9]+\.[0-9]+)'
REPOSITORY = 'saulob/alienation-pc'
APP_ID = 'io.github.saulob.alienation_pc'


def version():
    found = re.findall(r'(?m)^' + VERSION_PATTERN, read('CMakeLists.txt'))
    check(len(found) == 1, 'CMakeLists.txt must declare the project VERSION exactly once')
    return found[0] if found else '0.0.0'


def check_version_source(current):
    for script in ('tools/package.ps1', 'tools/package-release.ps1'):
        check(r"project\(alienation_pc VERSION ([0-9]+\.[0-9]+\.[0-9]+)" in read(script),
              f'{script} does not read the version from CMakeLists.txt')
    check(r"s/^project\(alienation_pc VERSION ([0-9]+\.[0-9]+\.[0-9]+).*/\1/p" in read('tools/package-linux.sh'),
          'tools/package-linux.sh does not read the version from CMakeLists.txt')
    cmake = read('CMakeLists.txt')
    check('set(ALN_PORT_VERSION "${PROJECT_VERSION}")' in cmake, 'ALN_PORT_VERSION is not the project VERSION')
    check('#define ALN_VERSION_STRING \\"${PROJECT_VERSION}\\"' in cmake, 'the Windows version resource has its own version')
    check('ALN_PORT_VERSION="${PROJECT_VERSION}"' in read('launcher/CMakeLists.txt'), 'the launcher has its own version')
    check('"v" ALN_PORT_VERSION' in read('launcher/launcher.cpp'), 'the launcher does not show ALN_PORT_VERSION')
    check('config.current_version = ALN_PORT_VERSION;' in read('launcher/update_config.cpp'),
          'the updater does not compare against ALN_PORT_VERSION')
    for template in ('packaging/README.txt', 'packaging/README-linux.txt', f'packaging/linux/{APP_ID}.appdata.xml'):
        text = read(template)
        check('@VERSION@' in text, f'{template} does not take the version from the packager')
        check(f'v{current}' not in text and f'Version {current}' not in text, f'{template} spells the version')
    # Sources must not spell the release version (only CMakeLists.txt holds it) nor keep temporary diagnostics.
    literal = re.compile(r'["\']v?' + re.escape(current) + r'["\']')
    for folder in ('src', 'launcher', 'gpu/shim', 'gpu/shadps4'):
        for path in (ROOT / folder).rglob('*'):
            if path.suffix in ('.c', '.cpp', '.h', '.hpp', '.inc') and 'third_party' not in path.parts:
                text = path.read_text(encoding='utf-8', errors='replace')
                check(not literal.search(text), f'{path.relative_to(ROOT)} spells the version {current}')
                check('DEBUG_SAULO' not in text, f'{path.relative_to(ROOT)} keeps a DEBUG_SAULO diagnostic')


def check_updater(current):
    config = read('launcher/update_config.cpp')
    check(f'"https://api.github.com/repos/{REPOSITORY}/releases/latest"' in config, 'the update address is not this repository')
    check(f'"https://github.com/{REPOSITORY}/releases/download/"' in config, 'downloads are not limited to this repository')
    check(f'"github.com/{REPOSITORY}"' in read('launcher/game_profile.h'), 'the launcher names another repository')
    windows = re.search(r'"AlienationPC-v" \+ version\.CoreString\(\) \+ "-windows-x64\.zip"', config)
    linux = re.search(r'"AlienationPC-v" \+ version\.CoreString\(\) \+ "-x86_64\.AppImage"', config)
    check(windows and linux, 'the updater looks for other asset names')
    check('"-windows-x64.zip.sha256"' in config and '"-x86_64.AppImage.sha256"' in config, 'no checksum asset names')
    check('$name = "AlienationPC-v$version-windows-x64"' in read('tools/package.ps1'), 'the Windows package has another name')
    check('name=AlienationPC-v$version-x86_64' in read('tools/package-linux.sh'), 'the AppImage has another name')
    release = read('tools/package-release.ps1')
    check('"AlienationPC-v$version-windows-x64"' in release and '"AlienationPC-v$version-x86_64"' in release,
          'tools/package-release.ps1 expects other artifact names')
    controller = read('launcher/updater/update_controller.cpp')
    check('report.status == 404' in controller and 'outcome->no_release = true' in controller,
          'a missing first release is reported as an error')
    check(re.search(r"'aln-update-network-tests'", read('tools/test.ps1')) is not None and
          'aln-update-network-tests' in read('tools/build.sh'), 'the updater network tests are not run on both platforms')


def desktop_entries(text):
    sections, current = {}, None
    for line in text.splitlines():
        if line.startswith('[') and line.endswith(']'):
            current = sections.setdefault(line[1:-1], {})
        elif '=' in line and current is not None:
            key, value = line.split('=', 1)
            current[key] = value
    return sections


def check_desktop_and_metainfo(current):
    desktop_path = f'packaging/linux/{APP_ID}.desktop'
    entries = desktop_entries(read(desktop_path))
    main = entries.get('Desktop Entry', {})
    expected = {'Type': 'Application', 'Name': 'Alienation PC', 'Exec': 'AppRun', 'Icon': 'alienation-pc',
                'Terminal': 'false', 'StartupWMClass': 'alienation', 'Actions': 'Launcher;'}
    for key, value in expected.items():
        check(main.get(key) == value, f'{desktop_path}: {key} is {main.get(key)!r}, not {value!r}')
    check('Game;' in main.get('Categories', ''), f'{desktop_path}: not in the Game category')
    check(main.get('Comment', '').startswith('PC port of Alienation'), f'{desktop_path}: Comment')
    action = entries.get('Desktop Action Launcher', {})
    check(action.get('Exec') == 'AppRun --launcher' and action.get('Name') == 'Show launcher',
          f'{desktop_path}: no Show launcher action with --launcher')
    check('"--launcher"' in read('src/loader.c'), 'the loader does not accept --launcher')

    metainfo_path = f'packaging/linux/{APP_ID}.appdata.xml'
    root = ET.fromstring(read(metainfo_path))
    check(root.tag == 'component' and root.get('type') == 'desktop-application', f'{metainfo_path}: component type')
    check(root.findtext('id') == APP_ID, f'{metainfo_path}: id is not {APP_ID}')
    check(root.findtext('launchable') == f'{APP_ID}.desktop', f'{metainfo_path}: launchable is not the desktop file')
    check(root.findtext('name') == main.get('Name'), f'{metainfo_path}: name differs from the desktop entry')
    check(root.findtext('summary') == main.get('Comment'), f'{metainfo_path}: summary differs from the desktop entry')
    check(root.findtext('metadata_license') == 'CC0-1.0', f'{metainfo_path}: metadata licence')
    check('GPL-2.0-only' in (root.findtext('project_license') or ''), f'{metainfo_path}: project licence')
    for url in root.findall('url'):
        check((url.text or '').startswith(f'https://github.com/{REPOSITORY}') or
              url.text == 'https://github.com/sponsors/saulob', f'{metainfo_path}: unexpected url {url.text}')
    check({url.get('type') for url in root.findall('url')} >= {'homepage', 'bugtracker'}, f'{metainfo_path}: urls')
    release = root.find('releases/release')
    check(release is not None and release.get('version') == '@VERSION@' and release.get('date') == '@DATE@',
          f'{metainfo_path}: the release entry must be filled by tools/package-linux.sh')
    check(root.find('content_rating') is not None, f'{metainfo_path}: no content rating')
    package = read('tools/package-linux.sh')
    check(f'app_id={APP_ID}' in package and 'desktop-file-validate "$appdir/$desktop_file" ||' in package,
          'tools/package-linux.sh does not stage and validate this desktop entry')
    check('"$metainfo"' in package and 'appstreamcli validate' in package, 'the metainfo is not staged or validated')
    check('patchelf --remove-rpath "$appdir/usr/bin/alienation"' in package and
          "patchelf --force-rpath --set-rpath '$ORIGIN/../lib'" in package and "'(RPATH)" in package,
          'the AppImage binary may keep a DT_RUNPATH, which LD_LIBRARY_PATH overrides')
    for path in (desktop_path, metainfo_path):
        text = read(path)
        check(not re.search(r'[A-Za-z]:\\|/home/|/root/|VisualStudio', text), f'{path} names a local path')


def check_packagers():
    windows = read('tools/package.ps1')
    checker = read('tools/check-release-folder.ps1')
    linux = read('tools/package-linux.sh')
    names_windows = set(re.findall(r"'([\w.-]+)'", re.search(r'\$ForbiddenNames = @\((.*?)\)', checker, re.S).group(1)))
    names_linux = set(n.replace('\\', '') for n in
                      re.search(r"forbidden_names='\^\((.*?)\)\$'", linux).group(1).split('|'))
    check(names_windows == names_linux, f'the packagers forbid different names: {sorted(names_windows ^ names_linux)}')
    check('alienation.ini' in names_windows, 'the settings file is not forbidden in a package')
    secrets_windows = re.findall(r"'([^']+)'", re.search(r'\$SecretPatterns = @\((.*?)\) \|', checker, re.S).group(1))
    secrets_linux = re.findall(r"'([^']+)'", re.search(r'(?m)^secret_patterns=\((.*?)\)$', linux, re.S).group(1))
    check(secrets_windows == secrets_linux and len(secrets_linux) > 5, 'the packagers search for different secrets')
    for word in ('DEBUG_SAULO', 'VisualStudio'):
        check(word in checker and word in linux, f'a packager does not search for {word}')
    built_windows = set(re.findall(r"^\s+'([\w-]+)'\s+= '", re.search(r'\$BuiltInLicenses = \[ordered\]@\{(.*?)\n\}',
                                                                     windows, re.S).group(1), re.M))
    built_linux = set(re.findall(r'\[([\w-]+)\]=', re.search(r'declare -A built_in=\((.*?)\)\n', linux, re.S).group(1)))
    check(built_windows == built_linux, f'the packagers ship different licence texts: {sorted(built_windows ^ built_linux)}')
    third = read('packaging/licenses/THIRD-PARTY-LICENSES.txt')
    for component in ('shadPS4', 'AnyPS5', 'sirit', 'SPIRV-Headers', 'SMAA', 'FidelityFX', 'Dear ImGui', 'miniz',
                      'nanosvg', 'xbyak', 'TRG Launcher', 'SDL3', 'Zydis', 'xxHash', 'OpenSSL', 'FFmpeg', 'Noto Sans',
                      'DejaVu', 'libstdc++', 'Boost', 'robin-map', 'Vulkan Memory Allocator', 'Vulkan headers',
                      'compiler-rt'):
        check(component in third, f'THIRD-PARTY-LICENSES.txt does not list {component}')

    compiled_in = {'boost': ('Boost Software License - Version 1.0',),
                   'robin-map': ('MIT License', 'Thibaut Goetghebuer-Planchon'),
                   'VulkanMemoryAllocator': ('Advanced Micro Devices', 'Permission is hereby granted'),
                   'vulkan-headers': ('Khronos', 'Apache License', 'Version 2.0'),
                   'compiler-rt': ('Apache License', 'LLVM Exceptions')}
    check(compiled_in.keys() <= built_windows and compiled_in.keys() <= built_linux,
          'a packager does not stage the compiled-in header licences')
    required_folders = re.search(r'\$RequiredLicenseFolders = @\((.*?)\)', checker, re.S).group(1)
    for component, markers in compiled_in.items():
        path = ROOT / 'packaging' / 'licenses' / component / 'LICENSE'
        check(path.is_file() and path.stat().st_size != 0, f'missing licence text: {path.relative_to(ROOT)}')
        text = path.read_text(encoding='utf-8') if path.is_file() else ''
        for marker in markers:
            check(marker in text, f'{path.relative_to(ROOT)} lacks {marker!r}')
        check(f"'{component}'" in required_folders, f'the Windows checker does not require licenses\\{component}')
        check(f'usr/share/licenses/AlienationPC/{component}/LICENSE' in linux,
              f'the AppImage checker does not require {component}/LICENSE')
    for text in ('boost 1.83.0', 'robin-map 1.2.1', 'Vulkan Memory Allocator 3.4.0',
                 'Vulkan headers 1.4.350.1', 'Clang 20'):
        check(text in linux, f'the Linux licence manifest does not name {text}')
    ci_deps = read('packaging/linux/ci-deps.sh')
    for text in ('BOOST_VERSION=1.83.0', 'VMA_VERSION=v3.4.0', 'robin-map.git v1.2.1',
                 'Vulkan-Headers.git vulkan-sdk-1.4.350.1'):
        check(text in ci_deps, f'packaging/linux/ci-deps.sh no longer pins {text}')
    check('ANGLE' not in third and 'Sync-AngleRuntime' not in windows and 'Get-AngleDlls' not in checker,
          'the packages ship or credit ANGLE')
    build_windows = read('tools/build.ps1')
    build_linux = read('tools/build.sh')
    check("$Config = 'RelWithDebInfo'" in build_windows and 'config=RelWithDebInfo' in build_linux,
          'the development build no longer defaults to RelWithDebInfo')
    check("$config = 'Release'" in windows and 'Get-ReleaseBuildProblems' in windows and 'Get-BuildConfigDirectory $config' in windows,
          'tools/package.ps1 does not build and verify Release')
    check('--config Release' in linux and 'check-release-build.sh' in linux and 'build/cmake/linux-release' in linux,
          'tools/package-linux.sh does not build and verify Release')
    check('--clean' in read('tools/package-release-linux.sh') and 'rm -rf build/cmake/linux' not in read('tools/package-release-linux.sh'),
          'tools/package-release-linux.sh removes a build directory outside the packager')
    check('--strip-all' in windows and '--strip-debug' in linux,
          'the packages do not strip the debug information of the Release build')
    for script in ('tools/package.ps1', 'tools/package-release.ps1', 'tools/package-linux.sh', 'tools/package-release-linux.sh'):
        text = read(script)
        check(not re.search(r'build\.sh[^\n]*\s--run\b', text) and not re.search(r'build\.ps1[^\n]*\s-Run\b', text) and
              "@{ Run = $true }" not in text, f'{script} starts the game')


def check_renderer_policy():
    for document in ('README.md', 'docs/LINUX.md', 'docs/releases/v0.1.0.md', 'docs/release.md', 'packaging/README.txt'):
        text = read(document)
        check(not re.search(r'OpenGL|Direct3D|D3D11|ANGLE', text) or document == 'docs/release.md' and
              not re.search(r'OpenGL|Direct3D|D3D11', text), f'{document} advertises another renderer than Vulkan')
    check('requires Vulkan' in read('docs/releases/v0.1.0.md'), 'the release notes do not state that Vulkan is required')


def check_update_infrastructure():
    paths = read('launcher/updater/update_paths.cpp')
    check('IsLinkReparsePoint' in paths and 'IsReparseTagNameSurrogate' in paths,
          'ordinary cloud-folder reparse points must not stop an update')
    check('constexpr std::string_view kPrefix = "AlienationPC-v";' in paths and
          'constexpr std::string_view kSuffix = "-x86_64.AppImage";' in paths,
          'the AppImage target check does not match the artifact name')
    platform = read('launcher/updater/update_platform.cpp')
    check('IsRunningAppImage(candidate, appdir, CurrentExecutablePath())' in platform,
          'the AppImage updater does not check APPDIR')
    check('IsSafeRelativePath(path' not in read('launcher/updater/update_zip.cpp'),
          'staging paths are checked before their separators are normalized')
    config = read('launcher/update_config.cpp')
    check('UpdateRestartArguments(trg::update::CurrentProcessArguments())' in config, 'the restart arguments are not filtered')
    restart = read('launcher/update_restart_arguments.h')
    loader = read('src/loader.c')
    check('"--aln-skip-launcher"' in restart and '"--launcher"' in restart, 'the restart arguments name other launcher flags')
    check('"--aln-skip-launcher"' in loader and '"--launcher"' in loader, 'the loader does not accept the flags the updater uses')
    names = ['ALN_UPDATE_TEST', 'ALN_UPDATE_TEST_CURRENT_VERSION', 'ALN_UPDATE_TEST_RELEASE_JSON', 'ALN_UPDATE_TEST_ASSET_SHA256']
    check('Environment("ALN_UPDATE_TEST")' in config and 'if (!TestMode())' in config and
          re.findall(r'"(ALN_UPDATE_TEST[A-Z0-9_]*)"', config) == names,
          'the updater test variables are not the master switch plus three overrides')
    for variable in names:
        check(f'L"{variable}"' in platform and f'"{variable}"' in platform,
              f'{variable} is not removed from the environment of the restarted program')
    cmake = read('launcher/CMakeLists.txt')
    check(re.search(r'add_executable\(trg-updater WIN32 .*?target_link_options\(trg-updater PRIVATE -static[ )]', cmake, re.S),
          'trg-updater is not linked statically')
    checker = read('tools/check-release-folder.ps1')
    check('trg-updater.exe imports' in checker, 'the release checker does not verify the helper imports')
    packager = read('tools/package.ps1')
    check('check-release-folder.ps1' in packager and "'-Zip'" in packager and "'-Folder'" in packager,
          'tools/package.ps1 does not check the staged folder and the ZIP')
    check('tools\\test-release-check.ps1' in read('tools/test.ps1'), 'the release checker test is not run by tools/test.ps1')
    release = read('docs/release.md')
    for text in names + ['trg-updater.log', 'AlienationPC-v<version>-windows-x64.zip']:
        check(text in release, f'docs/release.md does not mention {text}')


def check_ffmpeg():
    pin = {}
    for line in read('gpu/ffmpeg.txt').splitlines():
        if line.strip() and not line.startswith('#'):
            key, _, value = line.partition(' ')
            pin[key] = value
    check(re.fullmatch(r'[0-9a-f]{64}', pin.get('sha256', '')) is not None, 'gpu/ffmpeg.txt: sha256')
    check(pin.get('url') == f'https://ffmpeg.org/releases/ffmpeg-{pin.get("version")}.tar.xz', 'gpu/ffmpeg.txt: url')
    options = ' '.join(pin.get(k, '') for k in ('configure', 'windows', 'linux'))
    for forbidden in ('--enable-gpl', '--enable-nonfree', '--enable-version3'):
        check(forbidden not in options, f'gpu/ffmpeg.txt: {forbidden} would change FFmpeg\'s licence')
    for needed in ('--disable-everything', '--disable-autodetect', '--disable-network', '--enable-shared',
                   '--enable-decoder=h264,hevc,aac', '--enable-demuxer=mov', '--enable-protocol=file'):
        check(needed in pin.get('configure', ''), f'gpu/ffmpeg.txt: {needed} missing')
    check('--enable-w32threads' in pin.get('windows', '') and '--enable-pthreads' in pin.get('linux', ''),
          'gpu/ffmpeg.txt: threads must be enabled on both platforms (autodetect is off)')
    codecs = read('gpu/shadps4/core/libraries/avplayer/avplayer_source.cpp')
    check('AV_CODEC_ID_H264' in codecs and 'AV_CODEC_ID_HEVC' in codecs and 'AV_CODEC_ID_AAC' in codecs,
          'AvPlayer accepts codecs the FFmpeg build does not decode')
    check('tools/build-ffmpeg.sh' in read('packaging/linux/ci-deps.sh'), 'the Linux release environment has no FFmpeg')
    check('Sync-FFmpeg' in read('tools/build.ps1') and 'ALN_FFMPEG_PREFIX' in read('gpu/CMakeLists.txt'),
          'the Windows build may link MSYS2\'s GPL FFmpeg')
    check('Test-LgplFFmpegDll' in read('tools/package.ps1') and "'LGPL version 2.1 or later'" in read('tools/package-linux.sh'),
          'a packager does not refuse a GPL FFmpeg')


VIRUSTOTAL_LINK = re.compile(r'https?://(?:www\.)?virustotal\.com/[^\s)>\]]*', re.I)
VIRUSTOTAL_FILE = re.compile(r'https://www\.virustotal\.com/gui/file/([0-9a-f]{64})(?:\?nocache=1)?')


def virustotal_problems(text):
    """A VirusTotal link is only the report of a real file of this release: the file URL of a 64-digit SHA-256 that the
    notes list as that file's hash. Until the files exist the section says pending and links nothing; no placeholder
    stands in for a hash."""
    problems = []
    listed = set(re.findall(r'`[^`]+` \| `([0-9a-f]{64})`', text))
    for link in VIRUSTOTAL_LINK.findall(text):
        match = VIRUSTOTAL_FILE.fullmatch(link)
        if not match:
            problems.append(f'VirusTotal link is not a file report: {link}')
        elif match.group(1) not in listed:
            problems.append(f'VirusTotal report of a hash the notes do not list: {match.group(1)}')
    if re.search(r'SHA256_[A-Z_]+|<sha256 of|0{64}|f{64}', text):
        problems.append('a placeholder stands in for a SHA-256')
    return problems


def check_virustotal(text, name):
    for problem in virustotal_problems(text):
        check(False, f'{name}: {problem}')
    real = 'a' * 63 + 'b'
    row = f'| `AlienationPC-v9.9.9-windows-x64.zip` | `{real}` |'
    link = f'https://www.virustotal.com/gui/file/{real}?nocache=1'
    check(not virustotal_problems('## VirusTotal\n\nPending: not checked yet.'), 'a pending VirusTotal section is refused')
    check(not virustotal_problems(f'{row}\n[VirusTotal]({link})'), 'a listed file report is refused')
    check(virustotal_problems(f'[VirusTotal]({link})') != [], 'a report of an unlisted hash is accepted')
    check(virustotal_problems('[VirusTotal](https://www.virustotal.com/gui/home/upload)') != [],
          'a VirusTotal link that is no file report is accepted')
    check(virustotal_problems('| `x.zip` | SHA256_WINDOWS_ZIP |') != [], 'a SHA-256 placeholder is accepted')


PROGRAMS = re.compile(r'alienation\.exe|trg-updater', re.I)


def package_names(release):
    return f'AlienationPC-v{release}-windows-x64.zip', f'AlienationPC-v{release}-x86_64.AppImage'


def section_rows(text, heading):
    """The table rows of one section as lists of cells, or None without the section."""
    section = re.search(rf'(?ms)^## {re.escape(heading)}\n(.*?)(?=^## |\Z)', text)
    if not section:
        return None
    rows = [[cell.strip() for cell in line.strip().strip('|').split('|')] for line in section.group(1).splitlines()
            if line.startswith('|')]
    return [row for row in rows[1:] if not set(''.join(row)) <= set('-: ')]


def package_table_problems(text, release, built=None):
    """Both tables of the notes list the two downloads and nothing else: a pending file has no link, another one its real
    SHA-256 and the report of that hash. `built` holds the SHA-256 of the packages at hand."""
    problems, listed = [], {}
    names = sorted(f'`{name}`' for name in package_names(release))
    for heading in ('SHA-256', 'VirusTotal'):
        rows = section_rows(text, heading)
        if rows is None:
            problems.append(f'no {heading} section')
            continue
        if sorted(row[0] for row in rows) != names:
            problems.append(f'the {heading} table does not list exactly the ZIP and the AppImage: {[row[0] for row in rows]}')
        for row in rows:
            digest = re.fullmatch(r'`([0-9a-f]{64})`', row[1]) if len(row) > 1 else None
            links = VIRUSTOTAL_FILE.findall(' '.join(row[2:]))
            if not digest and (row[1:2] != ['Pending'] or links):
                problems.append(f'{heading}: {row[0]} has neither a SHA-256 nor Pending')
            if digest and heading == 'VirusTotal' and links != [digest.group(1)]:
                problems.append(f'VirusTotal: {row[0]} does not link the report of its own SHA-256')
            value = digest.group(1) if digest else None
            if listed.setdefault(row[0], value) != value:
                problems.append(f'the tables give {row[0]} two hashes')
            real = (built or {}).get(row[0].strip('`'))
            if value and real and value != real:
                problems.append(f'{row[0]} in dist has SHA-256 {real}, not the one in the notes')
    return problems


def built_packages(release):
    found = {}
    for name in package_names(release):
        package = ROOT / 'dist' / name
        if package.is_file():
            with package.open('rb') as stream:
                found[name] = hashlib.file_digest(stream, 'sha256').hexdigest() if hasattr(hashlib, 'file_digest') else \
                    hashlib.sha256(stream.read()).hexdigest()
    return found


def check_package_tables(text, current):
    for problem in package_table_problems(text, current, built_packages(current)):
        check(False, f'docs/releases/v{current}.md: {problem}')

    windows, linux = package_names('9.9.9')
    first, second, other = 'a' * 63 + 'b', 'c' * 63 + 'd', 'e' * 63 + '1'
    link = 'https://www.virustotal.com/gui/file/'
    ready = ('## VirusTotal\n\n| File | SHA-256 | Result | VirusTotal |\n| --- | --- | --- | --- |\n'
             f'| `{windows}` | `{first}` | Pending | [VirusTotal]({link}{first}) |\n'
             f'| `{linux}` | `{second}` | 1 of 64 engines | [VirusTotal]({link}{second}?nocache=1) |\n\n'
             f'## SHA-256\n\n| File | SHA-256 |\n| --- | --- |\n| `{windows}` | `{first}` |\n| `{linux}` | `{second}` |\n')
    pending = re.sub(r'\[VirusTotal\]\([^)]*\)', 'Pending', re.sub(r'`[0-9a-f]{64}`', 'Pending', ready))
    real = {windows: first, linux: second}
    check(package_table_problems(ready, '9.9.9', real) == [], 'the two packages with their hashes and reports are refused')
    check(package_table_problems(pending, '9.9.9', real) == [], 'two pending packages are refused')
    last = f'| `{linux}` | `{second}` |\n'
    mistakes = {
        'a third row for a program': ready + f'| `alienation.exe` | `{other}` |\n',
        'a third row in the VirusTotal table': ready.replace('\n\n## SHA-256', f'\n| `trg-updater.exe` | `{other}` | 0 | '
                                                             f'[VirusTotal]({link}{other}) |\n\n## SHA-256'),
        'a missing AppImage': ready.replace(last, ''),
        'a package named twice': ready + last,
        'the package of another version': ready.replace('v9.9.9-windows', 'v9.9.8-windows'),
        'the report of the other package': ready.replace(f'{link}{first}', f'{link}{second}'),
        'a row without its report': ready.replace(f'[VirusTotal]({link}{first})', 'passed'),
        'two hashes for one file': ready.replace(last, f'| `{linux}` | `{other}` |\n'),
        'a hash of no file': ready.replace(first, other),
        'a shortened hash': ready.replace(f'`{first}`', f'`{first[:12]}`'),
        'a link of a pending file': pending.replace('| Pending | Pending | Pending |', f'| Pending | Pending | {link}{first} |', 1),
        'no VirusTotal section': ready.replace('## VirusTotal', '## Scans'),
        'no SHA-256 section': ready.replace('## SHA-256', '## Hashes'),
    }
    for name, text in mistakes.items():
        check(text not in (ready, pending) and package_table_problems(text, '9.9.9', real) != [], f'notes with {name} are accepted')


def program_scan_problems(sources):
    """No document or packager asks for a scan of a program inside the ZIP."""
    problems = []
    for name, text in sources.items():
        lines = text.splitlines()
        if name.endswith('.md'):
            rows = [row for heading in ('VirusTotal', 'Release report') for row in section_rows(text, heading) or []]
            asked = [' '.join(row) for row in rows]
            asked += [' '.join(part.split()) for part in text.split('\n\n') if 'VirusTotal tables list' in part]
        else:
            asked = [line for line in lines if 'VirusTotal' in line]
        problems += [f'{name}: {line}' for line in asked if PROGRAMS.search(line) or
                     re.search(r'(?i)\b(programs|executables)\b', line)]
    return problems


def check_scanned_files():
    names = ('docs/RELEASE_SECURITY.md', 'docs/release.md', 'tools/package.ps1', 'tools/package-release.ps1',
             'tools/package-linux.sh', 'tools/package-release-linux.sh')
    sources = {name: read(name) for name in names}
    problems = program_scan_problems(sources)
    check(not problems, f'a program inside the ZIP is to be scanned on its own: {problems}')
    security = section_rows(sources['docs/RELEASE_SECURITY.md'], 'VirusTotal') or []
    check([row[0] for row in security] == [f'`{name}`' for name in package_names('<version>')],
          'docs/RELEASE_SECURITY.md does not list exactly the ZIP and the AppImage for VirusTotal')
    check("'  VirusTotal: " in sources['tools/package.ps1'], 'tools/package.ps1 no longer says which files go to VirusTotal')
    for name, old, new in (
            ('docs/RELEASE_SECURITY.md', '| Linux AppImage | | |', '| Linux AppImage | | |\n| `alienation.exe` | | |'),
            ('docs/release.md', 'list the ZIP and the AppImage', 'list the ZIP, the AppImage and `trg-updater.exe`'),
            ('tools/package.ps1', 'VirusTotal: this ZIP', 'VirusTotal: both programs, this ZIP')):
        changed = {name: sources[name].replace(old, new)}
        check(changed[name] != sources[name] and program_scan_problems(changed) != [], f'{name} may ask for a program again')


def check_release_notes(current):
    notes = ROOT / 'docs' / 'releases' / f'v{current}.md'
    check(notes.is_file(), f'no release notes in docs/releases/v{current}.md')
    if notes.is_file():
        text = notes.read_text(encoding='utf-8')
        for name in (f'AlienationPC-v{current}-windows-x64.zip', f'AlienationPC-v{current}-x86_64.AppImage'):
            check(name in text, f'the release notes do not name {name}')
        check_virustotal(text, f'docs/releases/v{current}.md')
        check_package_tables(text, current)
        check(('Known issues' in text or 'Known limitations' in text) and 'No game files' in text,
              'the release notes lack known issues or the no-game-files note')


def check_release_programs():
    """The Windows programs link without a PE time stamp and are staged without symbols, checked before the ZIP is
    written; the packager prints the hashes of the ZIP and both programs, and RELEASE_SECURITY.md keeps their local checks."""
    cmake = read('CMakeLists.txt')
    windows = re.search(r'if \(WIN32\)\n(.*?)\nelse\(\)', cmake[cmake.index('add_executable(alienation '):], re.S)
    check(windows is not None and 'target_link_options(alienation PRIVATE' in windows.group(1) and
          '-Wl,--no-insert-timestamp' in windows.group(1), 'alienation.exe is linked with a PE time stamp')
    launcher = read('launcher/CMakeLists.txt')
    check('target_link_options(trg-updater PRIVATE -static -Wl,--no-insert-timestamp)' in launcher,
          'trg-updater.exe is linked with a PE time stamp')
    check('-Wl,--no-insert-timestamp' not in cmake[:cmake.index('add_executable(alienation ')],
          'the time stamp option reaches targets other than the Windows programs')
    check(windows is not None and '-flto=thin' in windows.group(1) and '--lto-O2' in windows.group(1) and
          '-Wl,--lto-O3' not in windows.group(1) and 'trg-updater' not in windows.group(1).split('foreach(lto_target')[-1].split(')')[0],
          'alienation.exe Release is not linked with ThinLTO at -O2, or the update helper is in the LTO target list')
    lto_targets = set(windows.group(1).split('foreach(lto_target')[-1].split(')')[0].split()) if windows else set()
    missing = {'alienation', 'alngpu', 'aln_launcher', 'aln_launcher_core', 'trg_core', 'trg_launcher', 'aln_imgui_sdl',
               'aln_unx', 'aln_net', 'aln_keys', 'aln_startup_phase', 'aln_ui_text', 'aln_site_checks'} - lto_targets
    check(not missing, f'project libraries linked into alienation.exe are left out of ThinLTO: {sorted(missing)}')
    package = read('tools/package.ps1')
    check("& $objcopy --strip-all $loader (Join-Path $stage 'alienation.exe')" in package and
          package.count('& $objcopy --strip-all "--add-gnu-debuglink=') == 1 and '--strip-debug' not in package,
          'tools/package.ps1 stages alienation.exe with a debug link, or a program with its symbol table')
    check("Get-PeDebugMetadataProblems (Join-Path $stage 'alienation.exe')" in package,
          'tools/package.ps1 does not refuse an alienation.exe that still has debug metadata')
    check('Get-PeDebugMetadataProblems $exe' in read('tools/check-release-folder.ps1'),
          'tools/check-release-folder.ps1 does not check alienation.exe for debug metadata')
    check('function Test-ReleaseProgram' in package and "Test-ReleaseProgram (Join-Path $stage $program)" in package and
          'the PE header has a link time stamp' in package and 'it still has a COFF symbol table' in package,
          'tools/package.ps1 does not refuse a stamped or unstripped program')
    check("foreach ($program in 'alienation.exe', 'trg-updater.exe') {\n    Write-Host" in package.replace('\r\n', '\n'),
          'tools/package.ps1 does not print the hashes of both programs')
    security = read('docs/RELEASE_SECURITY.md')
    for name in ('AlienationPC-v<version>-windows-x64.zip', '`alienation.exe`', '`trg-updater.exe`',
                 'AlienationPC-v<version>-x86_64.AppImage', '--no-insert-timestamp', '--strip-all', 'no debug link',
                 'package.ps1 -VerifyOnly', 'package-linux.sh --verify-appimage'):
        check(name in security, f'docs/RELEASE_SECURITY.md does not name {name}')
    check(re.search(r'\bpack(ing|er)?\b.*obfuscat', security, re.S) is not None,
          'docs/RELEASE_SECURITY.md does not rule out packing and obfuscation')


def check_tracked_names():
    """Every tracked path is printable ASCII a Windows checkout can hold, and no archive or local AI agent instruction
    file is tracked: a mistyped shell command once committed its output under a file named after the commit message, and
    a ZIP of agent instructions was committed beside the sources."""
    try:
        listed = subprocess.run(['git', 'ls-files', '-z'], cwd=ROOT, capture_output=True, check=True, timeout=60)
    except (OSError, subprocess.SubprocessError):
        print('skipped: tracked file names (no git checkout)')
        return
    forbidden = set('"<>|:*?\\')
    archive = re.compile(r'(?i)\.(zip|7z|rar|tar|gz|tgz|xz|bz2|zst)$')
    agent = re.compile(r'(?i)^(AGENTS(\.override)?\.md|CLAUDE(\.local)?\.md|GEMINI\.md|\.claude/|\.agents/|\.ai-instructions/'
                       r'|\.github/copilot-instructions\.md)')
    problems = []
    for path in filter(None, listed.stdout.decode('utf-8', errors='replace').split('\0')):
        if not (ROOT / path).exists():
            continue
        if not all(0x20 <= ord(c) < 0x7f and c not in forbidden for c in path):
            problems.append(f'tracked file name {path!a}')
        elif archive.search(path):
            problems.append(f'{path} is an archive in the repository')
        elif agent.match(path):
            problems.append(f'{path} is a local AI agent instruction file')
    check(not problems, '; '.join(problems))


def main():
    current = version()
    check_tracked_names()
    check_version_source(current)
    check_updater(current)
    check_desktop_and_metainfo(current)
    check_packagers()
    check_renderer_policy()
    check_update_infrastructure()
    check_ffmpeg()
    check_release_notes(current)
    check_scanned_files()
    check_release_programs()
    for text in failures:
        print(f'FAILED: {text}')
    print(f'release contract: version {current}, {checks} checks, {len(failures)} failures')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
