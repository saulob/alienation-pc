"""INV-F6A283: Hosting Preferences against each prepared build's Stated block (docs/ONLINE.md, Hosting Preferences). Every
site of src/script_hook.cpp's kHostingSites is a setf of the mission screen's invasion_allowed, is_private or friends_only,
once, on an instruction, named by the same hashes and surrounded by the instructions the handlers rely on: the restore of the
saved options into the selected mission, the squad message built from them (1.06 and KR only), the stores of the player's own
changes, the Invite Only transition that clears invasion, and the game-mode test that hides the invasion switch outside Normal
missions. A build that is not prepared is skipped; with none, the test fails."""
import re
import struct
import sys
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import invasion_static_tests as base  # noqa: E402

ROOT, BLOCKS, check, inflate, names, starts = base.ROOT, base.BLOCKS, base.check, base.inflate, base.names, base.starts
EXPECTED = {'CUSA00062-1.00': 8, 'CUSA00062-1.06': 11, 'CUSA04430-1.00': 11}
FIELD = {'RESTORE_INVASION': 'invasion_allowed', 'RESTORE_PRIVATE': 'is_private', 'RESTORE_FRIENDS': 'friends_only',
         'SQUAD_PRIVATE': 'is_private', 'SQUAD_FRIENDS': 'friends_only', 'SQUAD_INVASION': 'invasion_allowed',
         'TOUCH_VISIBILITY': 'friends_only', 'TOUCH_INVASION': 'invasion_allowed'}
SQUAD = {'SQUAD_PRIVATE', 'SQUAD_FRIENDS', 'SQUAD_INVASION'}
ROW = re.compile(r'\{"(CUSA\d{5}-\d\.\d\d)", \{SCRIPT_ACTION_HOSTING_(\w+), (0x[0-9a-f]+)u, (0x[0-9a-f]+), (\d+), "([0-9a-f]+)"\}\}')


def source_rows():
    text = (ROOT / 'src' / 'script_hook.cpp').read_text(encoding='utf-8')
    table = re.search(r'constexpr GroupSite kHostingSites\[\] = \{(.*?)\n\};', text, re.S)
    rows = {}
    for build, action, offset, opcode, before, window in ROW.findall(table.group(1) if table else ''):
        rows.setdefault(build, []).append((action, int(offset, 16), int(opcode, 16), int(before), bytes.fromhex(window)))
    bases = dict(re.findall(r'\{"(CUSA\d{5}-\d\.\d\d)", 0x[0-9a-f]+u, 0x[0-9a-f]+u, 0x[0-9a-f]+u, (0x[0-9a-f]+)u, ', text))
    return rows, {b: int(v, 16) for b, v in bases.items()}


def h(by_name, name):
    return struct.pack('<I', by_name.get(name, 0))


def check_build(build, path, rows, code_base_expected):
    with path.open('rb') as stream:
        data = inflate(stream, BLOCKS[build])
    code_base, code_size = struct.unpack_from('<II', data, 0x14)
    check(code_base == code_base_expected, f'{build}: code base {code_base:#x}, script_hook.cpp says {code_base_expected:#x}')
    code = data[code_base:code_base + code_size]
    by_name, strings = names(data)
    walk = starts(code)
    check(len(rows) == EXPECTED[build], f'{build}: {len(rows)} hosting sites, expected {EXPECTED[build]}')
    counts = {}
    for action, offset, opcode, before, window in rows:
        counts[action] = counts.get(action, 0) + 1
        where = f'{build} {action} {offset:#x}'
        check(opcode == 0x14 and code[offset] == 0x14, f'{where}: not a setf')
        check(offset in walk, f'{where}: not on an instruction')
        check(code.count(window) == 1, f'{where}: the window occurs {code.count(window)} times')
        check(code[offset - before:offset - before + len(window)] == window, f'{where}: the window is not there')
        check(code[offset + 1:offset + 5] == h(by_name, FIELD[action]), f'{where}: the stored field is not {FIELD[action]}')
        sd, sm = b'\x12' + h(by_name, 'savedata'), b'\x17' + h(by_name, 'selected_mission')
        field = lambda op: bytes([op]) + h(by_name, FIELD[action])
        if action == 'RESTORE_INVASION':
            check(code[offset - 5:offset] == bytes([0x03, 0x00, 0x01, 0x0b, 0x01]), f'{where}: the default is not false')
        elif action in ('RESTORE_PRIVATE', 'RESTORE_FRIENDS'):
            check(code[offset - 12:offset] == sd + field(0x12) + b'\x0d\x01', f'{where}: not savedata.{FIELD[action]} swapped in')
        elif action in SQUAD:
            pick = b'\x0b\x03' if action == 'SQUAD_INVASION' else b'\x0b\x01'
            check(code[offset - 12:offset - 2] == sd + field(0x12) and code[offset - 2:offset] == pick,
                  f'{where}: not savedata.{FIELD[action]} for the squad message')
        elif action == 'TOUCH_VISIBILITY':
            check(code[offset - 5:offset] == sm and code[offset - 6] in (0x03, 0x04), f'{where}: not selected_mission.friends_only = true/false')
        elif action == 'TOUCH_INVASION':
            check(code[offset - 5] == 0x04 and code[offset - 4:offset] == b'\x00\x01\x0b\x01', f'{where}: not the switch\'s own store')
    want = {'RESTORE_INVASION': 1, 'RESTORE_PRIVATE': 1, 'RESTORE_FRIENDS': 1, 'TOUCH_VISIBILITY': 4, 'TOUCH_INVASION': 1}
    if build != 'CUSA00062-1.00':
        want.update({'SQUAD_PRIVATE': 1, 'SQUAD_FRIENDS': 1, 'SQUAD_INVASION': 1})
    check(counts == want, f'{build}: site counts {counts}, expected {want}')
    fr, priv, inv = (bytes([op]) + h(by_name, n) for op, n in ((0x14, 'friends_only'), (0x14, 'is_private'), (0x14, 'invasion_allowed')))
    sm = b'\x17' + h(by_name, 'selected_mission')
    invite = b'\x03' + sm + fr + b'\x04' + sm + priv + b'\x03' + sm + inv + b'\x09'
    check(code.count(invite) == 2, f'{build}: the Invite Only transition (friends off, private on, invasion off) occurs {code.count(invite)} times, once per direction')
    clear = b'\x03' + sm + inv
    check(code.count(clear) >= 2, f'{build}: invasion is not cleared by the screen itself')
    mode = b'\x17' + h(by_name, 'Data') + b'\x11' + h(by_name, 'game_mode') + b'\x08'
    check(code.count(mode) >= 3, f'{build}: the screen does not test Data.game_mode')
    for text in ('normal', 'hardcore', 'game_mode', 'savedata', 'menu_mission_select', 'stop_scan', 'is_private', 'friends_only',
                 'invasion_allowed', 'INVADE_OPTION_NO', 'ONLINE_OPTION_PUBLIC'):
        check(text in strings, f'{build}: {text!r} is missing')
    check(('invader trying to join game when invasion is not allowed' in strings) == base.NOT_ALLOWED[build],
          f'{build}: the host\'s "invasion is not allowed" refusal differs')


def check_wiring():
    hook = (ROOT / 'src' / 'script_hook.cpp').read_text(encoding='utf-8')
    runtime = (ROOT / 'src' / 'runtime_hosting.cpp').read_text(encoding='utf-8')
    stream = (ROOT / 'launcher' / 'exit_game_stream.cpp').read_text(encoding='utf-8')
    loader = (ROOT / 'src' / 'loader.c').read_text(encoding='utf-8')
    online = (ROOT / 'src' / 'runtime_online.cpp').read_text(encoding='utf-8')
    check('script_site_cheat_bit(trap->action) == SCRIPT_HOSTING_BIT' in hook, 'the hosting traps are not outside the cheat lock')
    check('HostingStartOf(' in runtime and 'g_touched' in runtime, 'runtime_hosting.cpp does not use the shared rules or the player\'s changes')
    check('ALN_SCRIPT_HOSTING' in stream and 'script_build_hosting' in stream, 'the stream patcher does not verify the hosting sites')
    check('runtime_hosting_wanted()' in loader, 'the loader traps the hosting sites for Use Game Setting too')
    check('runtime_hosting_configure(s.config.hosting_visibility' in online, 'the saved choices are not given to the runtime')
    check('runtime_cheats' not in runtime, 'the hosting runtime depends on the cheats')


def main():
    rows, bases = source_rows()
    check(set(rows) == set(BLOCKS), f'script_hook.cpp: hosting sites for {sorted(rows)}')
    check_wiring()
    prepared = 0
    for build in BLOCKS:
        path = ROOT / 'game' / 'prepared' / build / 'stream.dat'
        if not path.exists() or build not in rows:
            print(f'skipped {build}: not prepared')
            continue
        prepared += 1
        check_build(build, path, rows[build], bases.get(build, -1))
    check(prepared > 0, 'no prepared build')
    print(f'hosting static: {base.checked} checks, {base.failures} failed')
    return 1 if base.failures else 0


if __name__ == '__main__':
    sys.exit(main())
