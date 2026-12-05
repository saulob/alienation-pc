"""INV-D8C742: Invasion against each prepared build's Stated block (docs/ONLINE.md, Invasion). The invader-join site of
src/script_hook.cpp is the store of join_game_invader, once, on an instruction, named by the same hashes; the host's own
admission strings and the [INVASION/DEFENSE] score submission are there; the refusal codes of the Worker and the runtime
agree. A build that is not prepared is skipped; with none, the test fails."""
import re
import struct
import sys
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BLOCKS = {'CUSA00062-1.00': 0x475f6c00, 'CUSA00062-1.06': 0x493718c0, 'CUSA04430-1.00': 0x489456c0}
# The host refuses an invader into a room that does not allow invasion only from 1.06 (and the KR build); 1.00 checks
# only for a second invader. The Worker refuses both for every build.
NOT_ALLOWED = {'CUSA00062-1.00': False, 'CUSA00062-1.06': True, 'CUSA04430-1.00': True}
LENGTH = {op: 1 for op in range(0x75)}
LENGTH.update({op: 2 for op in (0x00, 0x06, 0x0a, 0x0b, 0x0d, 0x0e, 0x0f, 0x3c, 0x3d, 0x3e, 0x3f)})
LENGTH.update({op: 3 for op in (0x08, 0x0c, 0x1f)})
LENGTH.update({op: 3 for op in range(0x48, 0x75)})
LENGTH.update({op: 5 for op in (0x05, 0x07, 0x09, 0x10, 0x11, 0x12, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x1b, 0x1c,
                                0x1d, 0x34, 0x35)})
failures = 0
checked = 0


def check(condition, text):
    global failures, checked
    checked += 1
    if not condition:
        failures += 1
        print('FAILED:', text)


def inflate(stream, offset):
    stream.seek(offset)
    units = struct.unpack_from('<I', stream.read(0x10), 12)[0]
    stream.seek(offset)
    raw = stream.read(units * 64)
    for at in range(0x28, 0x70):
        if raw[at] == 0x78 and raw[at + 1] in (0x9c, 0xda, 0x01, 0x5e):
            try:
                return zlib.decompressobj().decompress(raw[at:])
            except zlib.error:
                continue
    raise ValueError(f'{offset:#x}: no zlib payload')


def names(data):
    """name -> hash: the string table pairs each string with the hash stored beside the string before it."""
    u32 = lambda o: struct.unpack_from('<I', data, o)[0]
    table, count = u32(0x20) + 4, u32(0x24)
    strings, hashes = [], []
    for i in range(count):
        at = u32(table + 8 * i)
        hashes.append(u32(table + 8 * i + 4))
        strings.append(data[at:data.index(b'\0', at)].decode('latin1'))
    return {s: h for s, h in zip(strings[1:], hashes[:-1])}, set(strings)


def source_sites():
    source = (ROOT / 'src' / 'script_hook.cpp').read_text(encoding='utf-8')
    window = re.search(r'kInvaderJoinWindow\[\] = "([0-9a-f]+)"', source)
    rows = re.findall(r'\{"(CUSA\d{5}-\d\.\d\d)", \{SCRIPT_ACTION_INVADER_JOIN, (0x[0-9a-f]+)u, (0x[0-9a-f]+), (\d+), '
                      r'kInvaderJoinWindow\}\}', source)
    bases = dict(re.findall(r'\{"(CUSA\d{5}-\d\.\d\d)", 0x[0-9a-f]+u, 0x[0-9a-f]+u, 0x[0-9a-f]+u, (0x[0-9a-f]+)u, ', source))
    return (bytes.fromhex(window.group(1)) if window else b''), {b: (int(o, 16), int(op, 16), int(n)) for b, o, op, n in rows}, \
        {b: int(v, 16) for b, v in bases.items()}


def request_sites():
    """INV-C9F274: build -> (offset, opcode, before, window) of the is_invader store of the Join_Invite request."""
    source = (ROOT / 'src' / 'script_hook.cpp').read_text(encoding='utf-8')
    windows = dict(re.findall(r'(kInvaderRequestWindow\w+)\[\] = "([0-9a-f]+)"', source))
    rows = re.findall(r'\{"(CUSA\d{5}-\d\.\d\d)", \{SCRIPT_ACTION_INVADER_REQUEST, (0x[0-9a-f]+)u, (0x[0-9a-f]+), (\d+), '
                      r'(kInvaderRequestWindow\w+)\}\}', source)
    return {b: (int(o, 16), int(op, 16), int(n), bytes.fromhex(windows.get(w, ''))) for b, o, op, n, w in rows}


# INV-P8D641: the run_game copy of the mission (acting) and the game's own invasion steps (observed), per build.
NATIVE_ACTIONS = {
    'INVADER_MISSION': 0x0b, 'INVADER_REQUEST_MENU': 0x14, 'INVADER_GAME_INIT': 0x1d, 'INVADER_HOST_ADMISSION': 0x1d,
    'INVADER_HOST_PRESENT': 0x08, 'INVADER_HOST_DISABLED': 0x08, 'INVADER_PERMISSION': 0x1c,
    'INVASION_KILLED_INVADER': 0x08, 'INVASION_KILLED_DEFENDER': 0x08, 'INVASION_INVADER_DIED': 0x04,
    'INVASION_DEFENDER_DIED': 0x08,
}
SITE_STRINGS = {
    'INVADER_HOST_PRESENT': 'another invader trying to join game',
    'INVADER_HOST_DISABLED': 'invader trying to join game when invasion is not allowed',
    'INVASION_KILLED_INVADER': 'inc_killed_invaders', 'INVASION_KILLED_DEFENDER': 'inc_killed_defenders',
    'INVASION_DEFENDER_DIED': 'defender died...',
}
REQUEST_MENU_SITES = {'CUSA00062-1.00': 4, 'CUSA00062-1.06': 2, 'CUSA04430-1.00': 2}


def native_sites():
    """build -> [(action, offset, opcode, before, window)] of the INV-P8D641 rows."""
    source = (ROOT / 'src' / 'script_hook.cpp').read_text(encoding='utf-8')
    constants = dict(re.findall(r'(k\w+Window\w*)\[\] = "([0-9a-f]+)"', source))
    rows = re.findall(r'\{"(CUSA\d{5}-\d\.\d\d)", \{SCRIPT_ACTION_(\w+), (0x[0-9a-f]+)u, (0x[0-9a-f]+), (\d+), '
                      r'(?:"([0-9a-f]+)"|(k\w+))\}\}', source)
    out = {}
    for build, action, offset, opcode, before, literal, constant in rows:
        if action in NATIVE_ACTIONS:
            window = bytes.fromhex(literal or constants.get(constant, ''))
            out.setdefault(build, []).append((action, int(offset, 16), int(opcode, 16), int(before), window))
    return out


def check_native(build, data, code, rows):
    by_name, _ = names(data)
    u32 = lambda o: struct.unpack_from('<I', data, o)[0]
    table, count = u32(0x20) + 4, u32(0x24)
    text = lambda i: data[u32(table + 8 * i):data.index(b'\0', u32(table + 8 * i))].decode('latin1') if i < count else ''
    h = lambda name: struct.pack('<I', by_name.get(name, 0))
    at = starts(code)
    actions = [r[0] for r in rows]
    wanted = set(NATIVE_ACTIONS) - (set() if NOT_ALLOWED[build] else {'INVADER_HOST_DISABLED'})
    check(set(actions) == wanted, f'{build}: native sites {sorted(set(actions))}')
    check(actions.count('INVADER_REQUEST_MENU') == REQUEST_MENU_SITES[build], f'{build}: menu request sites')
    for action, offset, opcode, before, window in rows:
        where = f'{build}: {action} {offset:#x}'
        check(opcode == NATIVE_ACTIONS[action] and code[offset] == opcode and offset in at, f'{where}: not the instruction')
        check(code.count(window) == 1 and code[offset - before:offset - before + len(window)] == window, f'{where}: window')
        if action == 'INVADER_MISSION':
            check(window == b'\x19' + h('selected_mission') + b'\x18' + h('selected_mission') + b'\x0b\x00', f'{where}: not run_game\'s copy')
            check(b'\x11' + h('mission') + b'\x1f' in code[offset - 18:offset - 10], f'{where}: not a copy of the message mission')
        if action == 'INVADER_REQUEST_MENU':
            check(code[offset - 2:offset] == b'\x0b\x01' and code[offset + 1:offset + 5] == h('is_invader'), f'{where}: not setf is_invader')
        if action == 'INVADER_GAME_INIT':
            check(window[:5] == b'\x10' + h('invade'), f'{where}: not the invade test')
        if action == 'INVADER_HOST_ADMISSION':
            check(window[:5] == b'\x11' + h('is_invader'), f'{where}: not the is_invader test')
        if action == 'INVADER_PERMISSION':
            check(window[:5] == b'\x12' + h('result') and window[5:7] == b'\x04\x2c', f'{where}: not result == true')
        if action == 'INVASION_INVADER_DIED':
            check(code[offset + 1:offset + 11] == b'\x17' + h('selected_mission') + b'\x14' + h('invader_killed'),
                  f'{where}: not invader_killed = true')
        if action in SITE_STRINGS:
            check(text(struct.unpack_from('<H', code, offset + 1)[0]) == SITE_STRINGS[action], f'{where}: string differs')
        if action.startswith('INVASION_KILLED'):
            check(window[:5] == b'\x17' + h('Data'), f'{where}: not the Data counter')


def starts(code):
    seen, pc = set(), 0
    while pc < len(code):
        seen.add(pc)
        pc += LENGTH.get(code[pc], 1)
    return seen


def check_refusal_codes():
    worker = (ROOT / 'server' / 'lobby' / 'src' / 'invasion.js').read_text(encoding='utf-8')
    runtime = (ROOT / 'src' / 'runtime_invasion.cpp').read_text(encoding='utf-8')
    listed = re.search(r'INVASION_REFUSALS = \[(.*?)\];', worker, re.S)
    codes = set(re.findall(r"'(\w+)'", listed.group(1))) if listed else set()
    known = set(re.findall(r'\{"(\w+)", "', runtime))
    check(len(codes) == 6 and codes == known, f'refusal codes: Worker {sorted(codes)} vs runtime {sorted(known)}')


def read(*parts):
    return (ROOT.joinpath(*parts)).read_text(encoding='utf-8')


def check_wiring():
    """INV-E7B319: the session id follows the join to the room.join; no path joins the Invade squad cooperatively; the
    Worker reads the description only whole and takes scores of the two boards only after an encounter."""
    webapi, matching, integrity = read('src', 'runtime_webapi.cpp'), read('src', 'runtime_matching2.cpp'), read('src', 'runtime_integrity.cpp')
    hook, worker = read('src', 'script_hook.cpp'), read('server', 'lobby', 'src', 'invasion.js')
    check('runtime_invasion_session_join(p[2].c_str())' in webapi and 'return {403, ""}' in webapi, 'session.join is not gated by the intent')
    check('runtime_invasion_session_room(session.c_str(), room)' in webapi, 'session data does not record the room')
    check('runtime_invasion_dispatched()' in webapi and 'runtime_invasion_cancel(' in webapi and 'runtime_invasion_take_notice(' in webapi, 'the intent lifecycle is not wired in sessions_pump')
    check('runtime_invasion_take_role(room)' in matching and 'INVASION_ROLE_REFUSED' in matching, 'room.join does not take the role by room')
    check('runtime_invasion_room_result(' in matching and 'runtime_invasion_room_left(' in matching, 'room.join result / leave are not reported')
    check('runtime_invasion_set_blocker(InvasionBlocker)' in integrity and 'g_login_flags' in integrity, 'the integrity blocker is not set')
    check('runtime_invasion_set_cheat_source' not in integrity + hook + webapi + matching, 'the cooperative fallback hook is back')
    check('DESCRIPTION_BYTES = 0x3c' in worker and 'hex.length < DESCRIPTION_BYTES * 2' in worker, 'the Worker reads a short description')
    lobby, ranks = read('server', 'lobby', 'src', 'lobby.js'), read('server', 'lobby', 'src', 'rankings.js')
    check('recordEncounter(' in lobby and 'INVASION_ENCOUNTER_MIGRATION' in lobby, 'the Worker does not record encounters')
    check('encounterAllows(' in ranks and 'BOARD_SIDE' in read('server', 'lobby', 'src', 'encounters.js'), 'scores of boards 12/13 need no encounter of their side')


def check_request(build, data, code, site):
    offset, opcode, before, window = site
    by_name, _ = names(data)
    check(len(window) == before + 15, f'{build}: the request window is {len(window)} bytes')
    check(code.count(window) == 1, f'{build}: the request window occurs {code.count(window)} times')
    check(code[offset - before:offset - before + len(window)] == window, f'{build}: the request window is not at {offset:#x}')
    check(code[offset] == opcode == 0x14 and offset in starts(code), f'{build}: the request site is not a setf instruction')
    check(code[offset - 3:offset] == bytes([0x03, 0x0b, 0x01]), f'{build}: the pushed value is not false, picked table 1')
    check(code[offset + 1:offset + 5] == struct.pack('<I', by_name.get('is_invader', 0)), f'{build}: the stored field is not is_invader')
    check(struct.pack('<I', by_name.get('paragon_level', 0)) in code[offset - 0x100:offset], f'{build}: the request is not recognised by paragon_level')
    check(b'client_join_game_request' in data and 'host_permission' in by_name or b'host_permission' in data,
          f'{build}: the Join_Invite names are missing')


def check_build(build, path, window, site, base, request):
    with path.open('rb') as stream:
        data = inflate(stream, BLOCKS[build])
    code_base, code_size = struct.unpack_from('<II', data, 0x14)
    check(code_base == base, f'{build}: code base {code_base:#x}, script_hook.cpp says {base:#x}')
    code = data[code_base:code_base + code_size]
    offset, opcode, before = site
    check(code.count(window) == 1, f'{build}: the invader-join window occurs {code.count(window)} times')
    check(code[offset - before:offset - before + len(window)] == window, f'{build}: the window is not at {offset:#x}')
    check(code[offset] == opcode == 0x19, f'{build}: the site is not a setvar')
    check(offset in starts(code), f'{build}: {offset:#x} is not an instruction')
    check_request(build, data, code, request)
    by_name, strings = names(data)
    hashes = {name: struct.pack('<I', by_name.get(name, 0)) for name in
              ('join_game', 'join_game_id', 'join_invader', 'join_game_invader')}
    check(window[2:6] == hashes['join_game'] and window[17:21] == hashes['join_game_id'], f'{build}: copied names differ')
    check(window[32:36] == hashes['join_invader'] and window[37:41] == hashes['join_game_invader'],
          f'{build}: the flag names differ')
    for text in ('game_mode', 'normal', 'hardcore', 'is_invader', 'another invader trying to join game', '[INVASION/DEFENSE] Score ', ' submit to board ',
                 'INVADERS_KILLED', 'DEFENDERS_KILLED'):
        check(text in strings, f'{build}: {text!r} is missing')
    allowed = 'invader trying to join game when invasion is not allowed' in strings
    check(allowed == NOT_ALLOWED[build], f'{build}: the "invasion is not allowed" refusal is {"present" if allowed else "absent"}')


def main():
    window, sites, bases = source_sites()
    requests = request_sites()
    natives = native_sites()
    check(set(natives) == set(BLOCKS), f'script_hook.cpp: native invasion sites {sorted(natives)}')
    check(set(requests) == set(BLOCKS), f'script_hook.cpp: invasion request sites {sorted(requests)}')
    check(len(window) == 41 and set(sites) == set(BLOCKS), f'script_hook.cpp: invasion sites {sorted(sites)}')
    check_refusal_codes()
    check_wiring()
    prepared = 0
    for build in BLOCKS:
        path = ROOT / 'game' / 'prepared' / build / 'stream.dat'
        if not path.exists() or build not in sites or build not in requests:
            print(f'skipped {build}: not prepared')
            continue
        prepared += 1
        check_build(build, path, window, sites[build], bases.get(build, -1), requests[build])
        with path.open('rb') as stream:
            data = inflate(stream, BLOCKS[build])
        code_base, code_size = struct.unpack_from('<II', data, 0x14)
        check_native(build, data, data[code_base:code_base + code_size], natives.get(build, []))
    check(prepared > 0, 'no prepared build')
    print(f'invasion static: {checked} checks, {failures} failed')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
