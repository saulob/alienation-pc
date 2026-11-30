"""ALN-ISSUE15: recomplauncher.json against RecompLauncher's format 1 schema and against this repository: the programs the
packagers ship, the loader's options, real alienation.ini keys and values, a save list that holds only game saves, and
the manifest's place in the Windows ZIP and the AppImage, and how the updaters of the published releases (read from
their git tags) treat that ZIP. No network, no build, nothing is started.

The schema (GPL-3.0, not copied into this repository) is read from ALN_RECOMPLAUNCHER_SCHEMA or
cache/recomplauncher/recomplauncher.schema.json, a copy of https://recomplauncher.com/schema/recomplauncher.json.

Usage: python tests/recomplauncher_manifest_tests.py
"""
from pathlib import Path
import copy
import hashlib
import json
import os
import re
import runpy
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parent.parent
isolated_temp_directory = runpy.run_path(str(ROOT / "tests" / "support" / "test_temp_dir.py"))["isolated_temp_directory"]
failures = []
checks = 0


def check(condition, text):
    global checks
    checks += 1
    if not condition:
        failures.append(text)


def read(relative):
    return (ROOT / relative).read_text(encoding='utf-8')


def load_strict(text):
    def pairs(items):
        keys = [key for key, _ in items]
        if len(keys) != len(set(keys)):
            raise ValueError(f'duplicate keys: {keys}')
        return dict(items)
    return json.loads(text, object_pairs_hook=pairs)


# --- A draft-07 validator for the keywords the schema uses; any other keyword stops the test instead of passing. ---

ANNOTATIONS = {'$schema', '$id', 'title', 'description', 'default', 'examples', 'deprecated', 'deprecationMessage',
               '$comment', 'definitions'}
KEYWORDS = {'type', 'properties', 'required', 'additionalProperties', 'enum', 'const', 'pattern', 'items', 'minItems',
            'maxItems', 'uniqueItems', 'minLength', 'minimum', 'maximum', 'exclusiveMinimum', '$ref', 'allOf', 'anyOf',
            'if', 'then', 'else', 'not', 'propertyNames'}


class UnsupportedSchema(Exception):
    pass


def json_type(value):
    if value is None:
        return 'null'
    if isinstance(value, bool):
        return 'boolean'
    if isinstance(value, int):
        return 'integer'
    if isinstance(value, float):
        return 'number'
    if isinstance(value, str):
        return 'string'
    if isinstance(value, list):
        return 'array'
    if isinstance(value, dict):
        return 'object'
    raise TypeError(value)


def json_equal(a, b):
    if json_type(a) in ('integer', 'number') and json_type(b) in ('integer', 'number'):
        return a == b
    if json_type(a) != json_type(b):
        return False
    if isinstance(a, list):
        return len(a) == len(b) and all(json_equal(x, y) for x, y in zip(a, b))
    if isinstance(a, dict):
        return a.keys() == b.keys() and all(json_equal(a[k], b[k]) for k in a)
    return a == b


def has_type(value, wanted):
    actual = json_type(value)
    return actual == wanted or (wanted == 'number' and actual == 'integer') or (
        wanted == 'integer' and actual == 'number' and float(value).is_integer())


def validate(instance, schema, root, path='$'):
    errors = []
    if schema is True:
        return errors
    if schema is False:
        return [f'{path}: not allowed']
    unknown = set(schema) - KEYWORDS - ANNOTATIONS
    if unknown:
        raise UnsupportedSchema(f'{path}: schema keywords this validator does not implement: {sorted(unknown)}')
    if '$ref' in schema:
        ref = schema['$ref']
        if not ref.startswith('#/'):
            raise UnsupportedSchema(f'{path}: external $ref {ref}')
        target = root
        for part in ref[2:].split('/'):
            target = target[part.replace('~1', '/').replace('~0', '~')]
        return validate(instance, target, root, path)
    if 'type' in schema:
        types = schema['type'] if isinstance(schema['type'], list) else [schema['type']]
        if not any(has_type(instance, t) for t in types):
            return [f'{path}: {json_type(instance)} is not {types}']
    if 'enum' in schema and not any(json_equal(instance, option) for option in schema['enum']):
        errors.append(f'{path}: {instance!r} not in {schema["enum"]}')
    if 'const' in schema and not json_equal(instance, schema['const']):
        errors.append(f'{path}: {instance!r} is not {schema["const"]!r}')
    if isinstance(instance, str):
        if 'pattern' in schema and not re.search(schema['pattern'], instance):
            errors.append(f'{path}: {instance!r} does not match {schema["pattern"]}')
        if 'minLength' in schema and len(instance) < schema['minLength']:
            errors.append(f'{path}: shorter than {schema["minLength"]}')
    if json_type(instance) in ('integer', 'number'):
        if 'minimum' in schema and instance < schema['minimum']:
            errors.append(f'{path}: below {schema["minimum"]}')
        if 'maximum' in schema and instance > schema['maximum']:
            errors.append(f'{path}: above {schema["maximum"]}')
        if 'exclusiveMinimum' in schema and instance <= schema['exclusiveMinimum']:
            errors.append(f'{path}: not above {schema["exclusiveMinimum"]}')
    if isinstance(instance, list):
        if 'minItems' in schema and len(instance) < schema['minItems']:
            errors.append(f'{path}: fewer than {schema["minItems"]} items')
        if 'maxItems' in schema and len(instance) > schema['maxItems']:
            errors.append(f'{path}: more than {schema["maxItems"]} items')
        if schema.get('uniqueItems') and any(json_equal(a, b) for i, a in enumerate(instance) for b in instance[i + 1:]):
            errors.append(f'{path}: items are not unique')
        if 'items' in schema:
            items = schema['items']
            if isinstance(items, list):
                raise UnsupportedSchema(f'{path}: tuple items')
            for i, item in enumerate(instance):
                errors += validate(item, items, root, f'{path}[{i}]')
    if isinstance(instance, dict):
        properties = schema.get('properties', {})
        for key in schema.get('required', []):
            if key not in instance:
                errors.append(f'{path}: {key} is required')
        for key, value in instance.items():
            if key in properties:
                errors += validate(value, properties[key], root, f'{path}.{key}')
            elif 'additionalProperties' in schema:
                errors += validate(value, schema['additionalProperties'], root, f'{path}.{key}')
            if 'propertyNames' in schema:
                errors += validate(key, schema['propertyNames'], root, f'{path} key {key!r}')
    for sub in schema.get('allOf', []):
        errors += validate(instance, sub, root, path)
    if 'anyOf' in schema and not any(not validate(instance, sub, root, path) for sub in schema['anyOf']):
        errors.append(f'{path}: matches none of anyOf')
    if 'not' in schema and not validate(instance, schema['not'], root, path):
        errors.append(f'{path}: matches the "not" schema')
    if 'if' in schema:
        branch = 'then' if not validate(instance, schema['if'], root, path) else 'else'
        if branch in schema:
            errors += validate(instance, schema[branch], root, path)
    return errors


def check_validator():
    schema = {'type': 'object', 'required': ['a'], 'additionalProperties': False,
              'properties': {'a': {'type': 'integer', 'minimum': 1}, 'b': {'$ref': '#/definitions/s'}},
              'definitions': {'s': {'type': 'string', 'pattern': '^x+$'}}}
    check(not validate({'a': 1, 'b': 'xx'}, schema, schema), 'validator: a valid instance fails')
    for bad in ({}, {'a': 0}, {'a': True}, {'a': 1, 'c': 1}, {'a': 1, 'b': 'y'}, {'a': 1.5}):
        check(validate(bad, schema, schema), f'validator: {bad} passes')
    conditional = {'if': {'properties': {'k': {'const': 1}}, 'required': ['k']}, 'then': {'required': ['v']},
                   'not': {'required': ['z']}, 'anyOf': [{'required': ['k']}, {'required': ['w']}]}
    check(not validate({'k': 1, 'v': 0}, conditional, conditional), 'validator: if/then passes wrongly')
    check(validate({'k': 1}, conditional, conditional), 'validator: if/then is ignored')
    check(validate({'w': 1, 'z': 1}, conditional, conditional), 'validator: not is ignored')
    check(validate({'q': 1}, conditional, conditional), 'validator: anyOf is ignored')
    try:
        validate({}, {'oneOf': []}, {})
        check(False, 'validator: an unknown keyword is ignored')
    except UnsupportedSchema:
        pass


def schema_path():
    given = os.environ.get('ALN_RECOMPLAUNCHER_SCHEMA')
    return Path(given) if given else ROOT / 'cache' / 'recomplauncher' / 'recomplauncher.schema.json'


def check_schema(manifest):
    path = schema_path()
    if not path.is_file():
        check(False, f'the RecompLauncher schema is missing: save https://recomplauncher.com/schema/recomplauncher.json '
                     f'as {path} (or set ALN_RECOMPLAUNCHER_SCHEMA)')
        return
    data = path.read_bytes()
    schema = load_strict(data.decode('utf-8'))
    print(f'schema {path.name}: sha256 {hashlib.sha256(data).hexdigest()}, {len(data)} bytes')
    check(schema.get('$id') == 'https://recomplauncher.com/schema/recomplauncher.json', 'not the RecompLauncher schema')
    check(schema['properties']['format'].get('const') == 1, 'the schema is not format 1')
    try:
        errors = validate(manifest, schema, schema)
        for error in errors:
            check(False, f'schema: {error}')
        check(not errors, 'recomplauncher.json does not pass the schema')
        mutations = {
            'unknown top-level key': lambda m: m.__setitem__('launcher', {}),
            'format 2': lambda m: m.__setitem__('format', 2),
            'no format': lambda m: m.pop('format'),
            'unknown input role': lambda m: m['inputs'][0].__setitem__('role', 'patch'),
            'input without formats': lambda m: m['inputs'][0].pop('formats'),
            'bad input id': lambda m: m['inputs'][0].__setitem__('id', 'game files'),
            'setting without choices': lambda m: m['settings'][0].pop('choices'),
            'one choice': lambda m: m['settings'][0].__setitem__('choices', m['settings'][0]['choices'][:1]),
            'start without program': lambda m: m['start'].pop('program'),
            'unknown graphics api': lambda m: m['system']['windows']['graphics'].__setitem__('directx', '12'),
            'bad glibc': lambda m: m['system']['linux'].__setitem__('glibc', '2.31-ubuntu'),
            'saves not a list': lambda m: m.__setitem__('saves', '{data}/user/savedata'),
        }
        for name, mutate in mutations.items():
            changed = copy.deepcopy(manifest)
            mutate(changed)
            check(validate(changed, schema, schema), f'schema: a manifest with {name} passes')
    except UnsupportedSchema as error:
        check(False, f'the schema changed beyond this validator: {error}')


# --- The manifest against this repository ----------------------------------------------------------------------------

PROGRAMS = ['alienation.exe', 'AlienationPC-x86_64.AppImage']


def check_programs(manifest):
    check(manifest.get('format') == 1 and manifest.get('repo') == 'saulob/alienation-pc', 'format or repo')
    check('game' not in manifest, 'the deprecated top-level game field is used')
    check(manifest['start']['program'] == PROGRAMS and manifest['prepare']['program'] == PROGRAMS,
          'start and prepare must run the release programs')
    check('$stage' in read('tools/package.ps1') and "(Join-Path $stage 'alienation.exe')" in read('tools/package.ps1'),
          'tools/package.ps1 does not stage alienation.exe at the release root')
    check('config.restart_executable = install_dir / "alienation.exe";' in read('launcher/update_config.cpp'),
          'the Windows program is not alienation.exe')
    linux = read('tools/package-linux.sh')
    check('name=AlienationPC-v$version-x86_64' in linux and '"$dist/$name.AppImage"' in linux,
          'the AppImage is not AlienationPC-v<version>-x86_64.AppImage')
    appimage = PROGRAMS[1]
    check(appimage.startswith('AlienationPC-') and appimage.endswith('-x86_64.AppImage'),
          'the AppImage entry does not name the AppImage')
    text = read('recomplauncher.json')
    version = re.search(r'project\(alienation_pc VERSION ([0-9.]+)', read('CMakeLists.txt')).group(1)
    check(version not in text and not re.search(r'\bv\d+\.\d+', text), 'the manifest names a release version')
    loader = read('src/loader.c')
    check(manifest['start']['args'] == ['--aln-skip-launcher'] and '"--aln-skip-launcher"' in loader,
          'Play must start the game through --aln-skip-launcher')
    check(manifest['prepare']['args'] == ['--aln-prepare', '--game={input:game}', '--update={input:update}'],
          'prepare arguments')
    check('!strcmp(argv[1], "--aln-prepare")' in loader, 'the loader has no --aln-prepare')
    check(not {'done', 'keeps_copy', 'options'} & manifest['prepare'].keys(), 'prepare claims more than it does')
    check(not {'folders', 'actions', 'looks', 'mods', 'exit_codes', 'games'} & manifest.keys(),
          'the manifest claims features this port does not support')


def check_inputs(manifest):
    inputs = {entry['id']: entry for entry in manifest['inputs']}
    check(list(inputs) == ['game', 'update'], 'inputs must be game and update')
    game, update = inputs.get('game', {}), inputs.get('update', {})
    check(game.get('role') == 'game' and not game.get('optional', False), 'the game input')
    check(game.get('formats') == [{'type': 'file', 'extensions': ['pkg']}, {'type': 'folder'}],
          'the game input takes a PKG or an extracted game folder')
    check(update.get('role') == 'update' and update.get('optional') is True, 'the optional update input')
    check(update.get('formats') == [{'type': 'file', 'extensions': ['pkg']}], 'the update input takes a PKG')
    for entry in inputs.values():
        # The installer decides what a copy is; nothing is placed in the release folder.
        check(not {'into', 'name', 'destination', 'sha256', 'check', 'dumps', 'extract'} & entry.keys(),
              f'input {entry.get("id")} places files in the release or checks identity outside the installer')
    for arg in manifest['prepare']['args']:
        tokens = re.findall(r'\{input:([^}]+)\}', arg)
        check(len(tokens) <= 1 and all(t in inputs for t in tokens), f'prepare argument {arg}')
    check('CUSA00062' in game['label'] and 'CUSA04430' in game['label'] and 'CUSA04181' not in json.dumps(manifest),
          'the game input names the supported titles only')


INI_VALUES = {
    'display_mode': {'windowed', 'borderless'},
    'vsync': {'0', '1'},
    'skip_intro': {'0', '1'},
    'frame_rate': {'30', '60', '90', '120', '144', '165', '240', '0'},
    'gameplay_frame_rate': {'30', '60'},
    'controller_prompts': {'playstation', 'xbox'},
}
PRIVATE_KEYS = re.compile(r'^(online_|show_in_lobby|show_ping|cheat|launcher_|graphics_card|allow_overlay|show_launcher|'
                          r'detailed_logging|key_)')


def check_settings(manifest):
    resolution = read('launcher/resolution.c')
    INI_VALUES['render_resolution'] = set(re.findall(r'\{"([^"]+)", "[^"]+", \d+, \d+, [01]\}', resolution))
    INI_VALUES['aspect_ratio'] = set(re.findall(r'\{"(\d+:\d+)", "[^"]+", \d+, \d+\}', resolution))
    check(len(INI_VALUES['render_resolution']) == 6 and len(INI_VALUES['aspect_ratio']) == 6, 'resolution tables')
    settings = manifest['settings']
    check([s['id'] for s in settings] == ['display_mode', 'render_resolution', 'aspect_ratio', 'vsync', 'frame_rate',
                                          'controller_prompts', 'skip_intro'],
          'the settings offered (ALN-FPS-UI: one Frame rate, no Gameplay frame rate)')
    check(manifest['config'] == [{'id': 'main', 'format': 'ini', 'file': [{'path': '{data}/user/alienation.ini'}]}],
          'one alienation.ini in the data folder, never reset at start (no always, ensure or new)')
    for setting in settings:
        key = setting['id']
        check(not PRIVATE_KEYS.match(key), f'{key} is private')
        check(setting.get('in', 'main') == 'main' and 'args' not in setting, f'{key} is not an alienation.ini key')
        if key == 'frame_rate':
            continue
        values = [choice['set'] for choice in setting['choices']]
        check(all(list(v) == [key] for v in values), f'{key}: a choice sets another key')
        offered = {v[key] for v in values}
        check(offered == INI_VALUES[key], f'{key}: offers {sorted(offered)}, the game takes {sorted(INI_VALUES[key])}')
        check(list(setting.get('defaults', {})) == [key] and setting['defaults'][key] in offered, f'{key}: default')
    check_frame_rate(next(s for s in settings if s['id'] == 'frame_rate'))


# ALN-FPS-UI: the launcher's choices (src/aln_frame_rate_choice.h), each storing both keys.
def check_frame_rate(setting):
    source = read('src/aln_frame_rate_choice.h')
    rows = re.findall(r'\{"(\d+)", (\d+), (\d+), "([^"]+)"\}', source)
    check([row[0] for row in rows] == ['30', '60', '90', '120', '144', '165', '240', '0'],
          'Frame rate choices in the launcher source')
    expected = [({'gameplay_frame_rate': gameplay, 'frame_rate': presented}, label)
                for _, gameplay, presented, label in rows]
    choices = setting['choices']
    check([(c['set'], c['label']) for c in choices] == expected,
          'Frame rate: the launcher labels, order and both keys of each choice')
    check(expected[0] == ({'gameplay_frame_rate': '30', 'frame_rate': '60'}, '30 FPS (Original, Recommended)'),
          'Frame rate: 30 Original shows menus at 60')
    for choice in choices:
        check(all(k in INI_VALUES and v in INI_VALUES[k] for k, v in choice['set'].items()),
              f'Frame rate {choice["label"]}: values the game takes')
    check(setting['defaults'] == {'gameplay_frame_rate': '30', 'frame_rate': '60'},
          'Frame rate defaults are the game defaults (30 Original)')
    check(setting['label'] == 'Frame rate', 'Frame rate label')
    help_text = ''.join(re.findall(r'"([^"]*)"', re.search(r'kHelp\[\] =\s*((?:"[^"]*"\s*)+);', source).group(1)))
    check(setting['help'] == help_text, 'Frame rate help matches the launcher')
    check('Gameplay frame rate' not in json.dumps(setting), 'no second gameplay rate control')
    check('{kFrameRateKey, "60"}' in read('launcher/settings.cpp') and 'kDefaultPresented = 60;' in source and
          'kDefaultGameplayFrameRate[] = "30"' in read('launcher/settings.h'), 'the launcher default is 30 Original')


def check_saves(manifest):
    saves = manifest['saves']
    check(saves == ['{data}/user/savedata'], f'saves: {saves}')
    check('"%s/savedata/%d/%s",runtime_file_user_dir()' in read('src/runtime_savedata.c'),
          'the game no longer keeps its saves in <user>/savedata')
    private = ['alienation.ini', 'online_identity.ini', 'bug_reports.json', 'keys.json', 'cache', 'shader', 'logs',
               'diagnostics', 'trophy', 'temp0', 'download0', 'game']
    check('kIdentityFileName[] = "online_identity.ini"' in read('src/net/identity.h') and
          'kReportHistoryFile[] = "bug_reports.json"' in read('launcher/report_history.h'), 'private file names')
    for entry in saves:
        check('*' not in entry and entry.startswith('{data}/user/savedata'), f'{entry} is wider than the game saves')
        for name in private:
            check(f'/{name}' not in entry, f'{entry} reaches {name}')


def check_requirements(manifest):
    system = manifest['system']
    check(set(system) == {'windows', 'linux'}, 'only Windows and Linux are declared')
    check(system['windows'] == {'version': '10.0.18362', 'graphics': {'vulkan': '1.3'}}, 'Windows 10 1903, Vulkan 1.3')
    check(system['linux'] == {'glibc': '2.31', 'graphics': {'vulkan': '1.3'}}, 'glibc 2.31, Vulkan 1.3')
    check('max_glibc=2.31' in read('tools/package-linux.sh'), 'the AppImage baseline is not glibc 2.31')
    check('NTDDI_VERSION=0x0A000007' in read('CMakeLists.txt'), 'the Windows build no longer targets 1903')
    readme = read('README.md')
    check('Windows 10 (1903)' in readme and 'Vulkan 1.3' in readme and 'AVX and LZCNT' in readme, 'README requirements')


# --- Packaging -------------------------------------------------------------------------------------------------------

def find_bash():
    if os.name != 'nt':
        return shutil.which('bash')
    try:
        exec_path = subprocess.run(['git', '--exec-path'], capture_output=True, text=True, check=True).stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        return None
    for parent in Path(exec_path).parents:
        candidate = parent / 'usr' / 'bin' / 'bash.exe'
        if candidate.is_file():
            return str(candidate)
    return None


def check_linux_packaging():
    linux = read('tools/package-linux.sh')
    check('install -m644 recomplauncher.json "$appdir/recomplauncher.json"' in linux,
          'the AppImage does not carry recomplauncher.json at the AppDir root')
    check("problem 'recomplauncher.json is not a regular file at the AppDir root'" in linux,
          'the AppImage check does not require the manifest')
    check("--exclude '/recomplauncher.json'" not in read('tools/package-release-linux.sh'), 'the WSL mirror drops it')
    patterns = re.search(r"^forbidden_patterns='([^']+)'$", linux, re.M)
    condition = re.search(r'^\s+(if \[\[ \$rel != usr/share/licenses/\*.*?\]\]; then)$', linux, re.M | re.S)
    check(patterns and '|json|' in patterns.group(1), 'JSON files are no longer forbidden in the AppImage')
    check(condition and '$rel != recomplauncher.json' in condition.group(1), 'the AppImage JSON allowance changed')
    bash = find_bash()
    check(bash is not None, 'bash is needed to run the AppImage name rule (Git for Windows on Windows)')
    if not (bash and patterns and condition):
        return
    cases = {'recomplauncher.json': True, 'usr/recomplauncher.json': False, 'usr/bin/recomplauncher.json': False,
             'settings.json': False, 'recomplauncher.json.bak': False, 'usr/share/doc/a.json': True,
             'usr/bin/alienation': True}
    with isolated_temp_directory(ROOT, 'aln-recomp-appdir') as appdir:
        script = [f"forbidden_patterns='{patterns.group(1)}'"]
        for rel, allowed in cases.items():
            item = Path(appdir) / rel
            item.parent.mkdir(parents=True, exist_ok=True)
            item.write_text('{}')
            script += [f"rel='{rel}' item='{item.as_posix()}' name='{item.name}'",
                       condition.group(1).replace('\n', ' ') + f" echo 'refused {rel}'; else echo 'allowed {rel}'; fi"]
        result = subprocess.run([bash, '--noprofile', '--norc', '-c', '\n'.join(script)], capture_output=True, text=True)
        for rel, allowed in cases.items():
            check(f"{'allowed' if allowed else 'refused'} {rel}" in result.stdout,
                  f'AppImage name rule for {rel}: {result.stdout.strip()} {result.stderr.strip()}')


def check_windows_packaging():
    package = read('tools/package.ps1')
    checker = read('tools/check-release-folder.ps1')
    check('RecompLauncherManifest' not in package + read('tools/package-release.ps1') and
          "Write-Step 'Staging recomplauncher.json'\nCopy-Item -LiteralPath (Join-Path $root 'recomplauncher.json') $stage"
          in package, 'tools/package.ps1 does not always put the manifest next to alienation.exe')
    check("$RecompManifest = 'recomplauncher.json'" in checker and "'*.json'" in checker and
          '$relative -ceq $RecompManifest' in checker, 'the release checker JSON allowance changed')
    check('$problems.Add("missing: $RecompManifest")' in checker and
          '$problems.Add("$RecompManifest differs from the repository copy")' in checker,
          'the release checker does not require the repository manifest')
    check("cmp -s \"$root/recomplauncher.json\" \"$dir/recomplauncher.json\"" in read('tools/package-linux.sh'),
          'the AppImage check does not require the repository manifest')


# --- The updaters players already have (git tags) -------------------------------------------------------------------

UPDATER_TAGS = ['v0.1.0', 'v0.1.1', 'v0.2.0']


def tagged(tag, relative):
    result = subprocess.run(['git', '-C', str(ROOT), 'show', f'{tag}:{relative}'], capture_output=True, text=True,
                            encoding='utf-8')
    return result.stdout if result.returncode == 0 else None


def cpp_strings(source, array):
    body = re.search(rf'{array}\[\] = \{{(.*?)\}};', source, re.S)
    return re.findall(r'"([^"]*)"', body.group(1)) if body else []


def legacy_refuses(source, entry):
    """IsProtectedRelativePath of the v0.1.x updaters, applied to a ZIP entry with the lists they shipped."""
    names = set(cpp_strings(source, 'kProtectedNames') + cpp_strings(source, 'kProtectedFiles'))
    path = entry.lower()
    if any(segment in names for segment in path.split('/')):
        return True
    leaf = path.rsplit('/', 1)[-1]
    return '.' in leaf and leaf[leaf.rfind('.'):] in cpp_strings(source, 'kProtectedExtensions')


def release_entries(version):
    wrapper = f'AlienationPC-v{version}-windows-x64'
    leaves = ['alienation.exe', 'trg-updater.exe', 'SDL3.dll', 'avcodec-61.dll', 'README.txt', 'LICENSE.txt',
              'licenses/THIRD-PARTY-LICENSES.txt', 'licenses/MSYS2-PACKAGES.txt', 'licenses/xxhash/LICENSE',
              'assets/launcher/header-art.png', 'assets/launcher/sponsor-heart.png', 'recomplauncher.json']
    return [f'{wrapper}/{leaf}' for leaf in leaves]


def check_legacy_updaters():
    version = re.search(r'project\(alienation_pc VERSION ([0-9.]+)', read('CMakeLists.txt')).group(1)
    entries = release_entries(version)
    manifest_entry = entries[-1]
    for tag in UPDATER_TAGS:
        paths, zip_source, config = (tagged(tag, f) for f in ('launcher/updater/update_paths.cpp',
                                                               'launcher/updater/update_zip.cpp',
                                                               'launcher/update_config.cpp'))
        if not (paths and zip_source and config):
            check(False, f'{tag}: the shipped updater sources are not readable (git tag missing?)')
            continue
        check('"AlienationPC-v" + version.CoreString() + "-windows-x64.zip"' in config and
              '"AlienationPC-v" + version.CoreString() + "-x86_64.AppImage"' in config,
              f'{tag}: the updater no longer looks for the release asset names the packagers write')
        accepts_manifest = '!IsReleaseManifest(normalized, true)' in zip_source
        check(accepts_manifest == (tag == 'v0.2.0'), f'{tag}: unexpected manifest rule in the ZIP check')
        if accepts_manifest:
            continue
        check('.json' in cpp_strings(paths, 'kProtectedExtensions'), f'{tag}: protected extension list changed')
        check(legacy_refuses(paths, manifest_entry), f'{tag}: the legacy updater would install the manifest ZIP')
        for entry in entries[:-1]:
            check(not legacy_refuses(paths, entry), f'{tag}: the legacy updater also refuses {entry}')
        controller = tagged(tag, 'launcher/updater/update_controller.cpp') or ''
        check('ExtractZip(download_path, staging_path, limits, error)' in controller,
              f'{tag}: the refusal no longer happens in the staging folder, before the install')
    check('!IsReleaseManifest(normalized, true)' in read('launcher/updater/update_zip.cpp'),
          'the current updater no longer accepts the manifest the release ships')


def main():
    text = read('recomplauncher.json')
    try:
        manifest = load_strict(text)
    except ValueError as error:
        print(f'FAILED: recomplauncher.json does not parse: {error}')
        return 1
    check(text.endswith('\n') and '\r' not in text and text.isascii(), 'recomplauncher.json: ASCII, LF, final newline')
    check(len(text.encode()) < 1 << 20, 'recomplauncher.json is over 1 MiB')
    check_validator()
    check_schema(manifest)
    check_programs(manifest)
    check_inputs(manifest)
    check_settings(manifest)
    check_saves(manifest)
    check_requirements(manifest)
    check_linux_packaging()
    check_windows_packaging()
    check_legacy_updaters()
    for text in failures:
        print(f'FAILED: {text}')
    print(f'RecompLauncher manifest: {checks} checks, {len(failures)} failures')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
