"""INV-D8C742: Invasion against each prepared build's Stated block (docs/ONLINE.md, Invasion). The player's invader
choice is trapped where the mission screens store join_invader, the only stores of it; the Network_Manager's copy into
join_game_invader is the game's own. The host's own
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


def code_bases():
    source = (ROOT / 'src' / 'script_hook.cpp').read_text(encoding='utf-8')
    bases = re.findall(r'\{"(CUSA\d{5}-\d\.\d\d)", 0x[0-9a-f]+u, 0x[0-9a-f]+u, 0x[0-9a-f]+u, (0x[0-9a-f]+)u, ', source)
    return {b: int(v, 16) for b, v in bases}


def invasion_offsets(build):
    source = (ROOT / 'src' / 'script_hook.cpp').read_text(encoding='utf-8')
    rows = re.findall(r'\{"(CUSA\d{5}-\d\.\d\d)", \{SCRIPT_ACTION_\w+, (0x[0-9a-f]+)u, ', source)
    return {int(offset, 16) for b, offset in rows if b == build}


def request_sites():
    """INV-C9F274: build -> (offset, opcode, before, window) of the is_invader store of the Join_Invite request."""
    source = (ROOT / 'src' / 'script_hook.cpp').read_text(encoding='utf-8')
    windows = dict(re.findall(r'(kInvaderRequestWindow\w+)\[\] = "([0-9a-f]+)"', source))
    rows = re.findall(r'\{"(CUSA\d{5}-\d\.\d\d)", \{SCRIPT_ACTION_INVADER_REQUEST, (0x[0-9a-f]+)u, (0x[0-9a-f]+), (\d+), '
                      r'(kInvaderRequestWindow\w+)\}\}', source)
    return {b: (int(o, 16), int(op, 16), int(n), bytes.fromhex(windows.get(w, ''))) for b, o, op, n, w in rows}


# INV-P8D641: the run_game copy of the mission (acting) and the game's own invasion steps (observed), per build.
NATIVE_ACTIONS = {
    'INVADER_CHOICE': 0x14, 'INVADER_MISSION': 0x0b, 'INVADER_REQUEST_MENU': 0x14, 'INVADER_GAME_INIT': 0x1d, 'INVADER_HOST_ADMISSION': 0x1d,
    'INVADER_HOST_PRESENT': 0x08, 'INVADER_HOST_DISABLED': 0x08, 'INVADER_PERMISSION': 0x1c,
    'INVASION_KILLED_INVADER': 0x08, 'INVASION_KILLED_DEFENDER': 0x08, 'INVASION_INVADER_DIED': 0x04,
    'INVASION_DEFENDER_DIED': 0x08, 'INVITE_TIMEOUT': 0x1c, 'ONLINE_MISSION_ADDED': 0x08,
    'ONLINE_MISSION_LISTED': 0x14, 'ONLINE_MISSION_TOO_MANY': 0x08, 'ONLINE_MISSION_PSN_REFUSED': 0x08,
    'ONLINE_MISSION_BROKEN': 0x08,
}
# INV-N6F842: Data's add_online_mission has four "new_mission" messages; the UNX event helper prints a broken record twice.
SITE_COUNTS = {'INVADER_CHOICE': 3, 'ONLINE_MISSION_LISTED': 4, 'ONLINE_MISSION_BROKEN': 2}
SITE_STRINGS = {
    'INVADER_HOST_PRESENT': 'another invader trying to join game',
    'INVADER_HOST_DISABLED': 'invader trying to join game when invasion is not allowed',
    'INVASION_KILLED_INVADER': 'inc_killed_invaders', 'INVASION_KILLED_DEFENDER': 'inc_killed_defenders',
    'INVASION_DEFENDER_DIED': 'defender died...', 'ONLINE_MISSION_ADDED': 'add_online_mission',
    'ONLINE_MISSION_TOO_MANY': 'too many online missions',
    'ONLINE_MISSION_PSN_REFUSED': 'trying to add PSN online game while server is connected',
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


# INV-D8F316: the observers of the UNX online-mission event path (observe only): action -> opcode, sites per build.
UNX_ACTIONS = {
    'UNX_RECV_MESSAGE': 0x1c, 'UNX_EVENT_NAME': 0x2c, 'UNX_EVENT_TABLE': 0x1d, 'UNX_EVENT_USER': 0x2c,
    'UNX_HELPER_ENTRY': 0x00, 'UNX_BASE_TYPE': 0x1d, 'UNX_BASE_ID': 0x1d, 'UNX_PLATFORM': 0x2c, 'UNX_TEST_PROP': 0x1d,
    'UNX_TEST_META': 0x1d, 'UNX_DROP_RECORD': 0x08, 'UNX_DROP_TEST': 0x14, 'UNX_DROP_PLATFORM': 0x14,
    'UNX_DROP_BASE': 0x14, 'UNX_TO_DATA': 0x08, 'UNX_DATA_ENTRY': 0x00, 'UNX_DATA_DUPLICATE': 0x00, 'UNX_MAP_NEW': 0x00,
    'UNX_MAP_NO_TYPE': 0x08, 'UNX_DATA_NO_BASE': 0x08,
}
UNX_COUNTS = {'UNX_EVENT_NAME': 4, 'UNX_TEST_META': 2}
UNX_EVENTS = ('onlineMissionAvailable', 'onlineMissionCreated', 'onlineMissionUpdated', 'onlineMissionDeleted')


def unx_sites():
    source = (ROOT / 'src' / 'script_hook.cpp').read_text(encoding='utf-8')
    rows = re.findall(r'\{"(CUSA\d{5}-\d\.\d\d)", \{SCRIPT_ACTION_(UNX_\w+), (0x[0-9a-f]+)u, (0x[0-9a-f]+), (\d+), "([0-9a-f]+)"\}\}',
                      source)
    out = {}
    for build, action, offset, opcode, before, window in rows:
        out.setdefault(build, []).append((action, int(offset, 16), int(opcode, 16), int(before), bytes.fromhex(window)))
    return out


def check_unx(build, data, code, rows):
    """Each site is the instruction its action names, once, with the operands the observer reads laid out as probed
    with the game's own interpreter: the received message and its Event, the dispatcher's compares, the helper's
    host_platform / test_mode / base_type / base_id tests and drops, Data's add_online_mission and the map's new_mission."""
    by_name, _ = names(data)
    u32 = lambda o: struct.unpack_from('<I', data, o)[0]
    table, count = u32(0x20) + 4, u32(0x24)
    text = lambda i: data[u32(table + 8 * i):data.index(b'\0', u32(table + 8 * i))].decode('latin1') if i < count else ''
    native = lambda index: text(struct.unpack_from('<H', data, u32(0x0c) + 4 * index)[0])
    const = lambda pc: text(struct.unpack_from('<H', code, pc + 1)[0])
    h = lambda name: struct.pack('<I', by_name.get(name, 0))
    at = starts(code)
    actions = [r[0] for r in rows]
    wanted = set(UNX_ACTIONS) - ({'UNX_EVENT_USER'} if build != 'CUSA00062-1.06' else set())
    check(set(actions) == wanted, f'{build}: UNX sites {sorted(set(actions) ^ wanted)}')
    for action in wanted:
        check(actions.count(action) == UNX_COUNTS.get(action, 1), f'{build}: {action} sites {actions.count(action)}')
    for action, offset, opcode, before, window in rows:
        where = f'{build}: {action} {offset:#x}'
        check(opcode == UNX_ACTIONS[action] and code[offset] == opcode and offset in at, f'{where}: not the instruction')
        check(code.count(window) == 1 and code[offset - before:offset - before + len(window)] == window, f'{where}: window')
        before_bytes = lambda n: code[offset - n:offset]
        if action == 'UNX_RECV_MESSAGE':
            check(before_bytes(5) == b'\x10' + h('Event') and code[offset + 5:offset + 9] == b'\x00\x01\x0b\x00' and
                  code[offset + 9:offset + 14] == b'\x10' + h('seq'), f'{where}: not the Event presence test of the received message')
        if action == 'UNX_EVENT_NAME':
            check(const(offset - 3) in UNX_EVENTS and code[offset - 3] == 0x08 and before_bytes(8)[:5] == b'\x11' + h('Event'),
                  f'{where}: not the compare of Event with an online mission event name')
        if action == 'UNX_EVENT_TABLE':
            check(before_bytes(8)[:5] == b'\x12' + h('Data') and native(struct.unpack_from('<H', code, offset - 2)[0]) == 'is_table',
                  f'{where}: not is_table of the message Data')
        if action == 'UNX_EVENT_USER':
            check(before_bytes(7)[:5] == b'\x17' + h('user_idx') and before_bytes(2) == b'\x06\x00', f'{where}: not user_idx == 0')
        if action == 'UNX_HELPER_ENTRY':
            check(code[offset:offset + 2] == b'\x00\x01', f'{where}: not the helper entry')
            callers = [pc for pc in at if code[pc] == 0x1b and struct.unpack_from('<I', code, pc + 1)[0] == offset and code[pc - 5] == 0x09
                       and code[pc - 8] == 0x08 and const(pc - 8) == 'event']
            check(len(callers) >= 1, f'{where}: no event caller (online_mission, Data, event) enters the helper')
        if action in ('UNX_BASE_ID', 'UNX_BASE_TYPE'):
            check(before_bytes(5) == b'\x10' + h(action[4:].lower()), f'{where}: not the presence test of {action[4:].lower()}')
        if action == 'UNX_PLATFORM':
            check(native(struct.unpack_from('<H', code, offset - 2)[0]) == 'platform' and before_bytes(8)[:5] == b'\x11' + h('host_platform'),
                  f'{where}: not host_platform == platform()')
        if action == 'UNX_TEST_PROP':
            check(before_bytes(4) == b'\x00\x01\x0b\x00', f'{where}: not the test of the property value')
        if action == 'UNX_TEST_META':
            check(before_bytes(10) == b'\x12' + h('metadata') + b'\x12' + h('test_mode'), f'{where}: not metadata.test_mode')
        if action in ('UNX_DROP_TEST', 'UNX_DROP_PLATFORM', 'UNX_DROP_BASE'):
            check(code[offset + 1:offset + 5] == h('broken'), f'{where}: not setf broken')
            check(before_bytes(3)[0] == 0x04 and before_bytes(3)[1] == 0x0b, f'{where}: broken is not set to true on a picked table')
        if action == 'UNX_DROP_RECORD':
            check(const(offset).startswith('broken '), f'{where}: not the broken record print')
        if action == 'UNX_TO_DATA':
            check(const(offset) == 'add_online_mission' and code[offset - 3] == 0x08 and const(offset - 3) == 'Data' and code[offset + 3] == 0x13,
                  f'{where}: not the add_online_mission message to Data')
        if action == 'UNX_DATA_ENTRY':
            check(code[offset:offset + 3] == b'\x00\x03\x36' and const(offset + 3) == 'menu_data_online_missions', f'{where}: not the handler entry')
        if action == 'UNX_DATA_DUPLICATE':
            check(code[offset:offset + 4] == b'\x00\x01\x01\x1b', f'{where}: not the ignore exit')
        if action == 'UNX_MAP_NEW':
            check(code[offset:offset + 4] == b'\x00\x02\x0b\x00' and code[offset + 4:offset + 9] == b'\x11' + h('target'), f'{where}: not the target copy of new_mission')
        if action == 'UNX_DATA_NO_BASE':
            check(const(offset).startswith('unknown base mission for online mission'), f'{where}: not the unknown base print')
        if action == 'UNX_MAP_NO_TYPE':
            check(const(offset).startswith('ERROR, target type missing'), f'{where}: not the missing type error')


def check_native(build, data, code, rows):
    by_name, _ = names(data)
    u32 = lambda o: struct.unpack_from('<I', data, o)[0]
    table, count = u32(0x20) + 4, u32(0x24)
    text = lambda i: data[u32(table + 8 * i):data.index(b'\0', u32(table + 8 * i))].decode('latin1') if i < count else ''
    h = lambda name: struct.pack('<I', by_name.get(name, 0))
    native = lambda index: text(struct.unpack_from('<H', data, u32(0x0c) + 4 * index)[0])
    at = starts(code)
    actions = [r[0] for r in rows]
    wanted = set(NATIVE_ACTIONS) - (set() if NOT_ALLOWED[build] else {'INVADER_HOST_DISABLED'})
    check(set(actions) == wanted, f'{build}: native sites {sorted(set(actions))}')
    check(actions.count('INVADER_REQUEST_MENU') == REQUEST_MENU_SITES[build], f'{build}: menu request sites')
    for action in NATIVE_ACTIONS:
        if action not in ('INVADER_REQUEST_MENU', 'INVADER_HOST_DISABLED'):
            check(actions.count(action) == SITE_COUNTS.get(action, 1), f'{build}: {action} sites')
    for action, offset, opcode, before, window in rows:
        where = f'{build}: {action} {offset:#x}'
        check(opcode == NATIVE_ACTIONS[action] and code[offset] == opcode and offset in at, f'{where}: not the instruction')
        check(code.count(window) == 1 and code[offset - before:offset - before + len(window)] == window, f'{where}: window')
        if action == 'INVADER_CHOICE':
            check(window[:-1] == b'' + h('invade') + b',' + h('join_invader'), f'{where}: not invade == true')
            check(b'' + h('join_game') in code[offset - 48:offset], f'{where}: not beside join_game')
            stores = sorted(pc for pc in at if code[pc] == 0x14 and code[pc + 1:pc + 5] == h('join_invader'))
            check(stores == sorted(r[1] for r in rows if r[0] == action), f'{where}: join_invader stores {stores}')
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
        if action == 'ONLINE_MISSION_ADDED':
            # INV-J8E563: right after the print of the room it lists; the room is pick 4 and the mission pick 1 at the push.
            check(code[offset - 5:offset - 3] == b'\x0a\x04' and native(struct.unpack_from('<H', code, offset - 2)[0]) == 'print',
                  f'{where}: not after the print of the listed room')
            printed = [pc for pc in at if code[pc] == 0x08 and code[pc + 1:pc + 3] == code[offset + 1:offset + 3] and
                       code[pc - 3] == 0x1f and native(struct.unpack_from('<H', code, pc - 2)[0]) == 'print']
            check(printed == [offset], f'{where}: not the one add_online_mission of a printed room')
            after = code[offset:offset + 0x40]
            check(b'\x0b\x04\x11' + h('type') in after and b'\x0b\x07\x11' + h('owner_id') in after,
                  f'{where}: the mission (pick 4 after three pushes) or the room owner (pick 7) is not read next')
            # INV-K9D472: the mission is a table of Type and id (stored as the listing's base_type and base_id), its
            # LEVEL_NAME and invasion_allowed; base_type and base_id are not fields of the mission the trap sees.
            listing = code[offset:offset + 0xa0]
            for field, stored in (('type', 'base_type'), ('id', 'base_id')):
                check(b'\x0b\x04\x11' + h(field) + b'\x0b\x01\x14' + h(stored) in listing,
                      f"{where}: the mission's {field} is not stored as {stored}")
            check(b'\x0b\x07\x11' + h('owner_id') + b'\x0b\x01\x14' + h('id') in listing,
                  f"{where}: the room's owner_id is not the listing's id")
            for field in ('LEVEL_NAME', 'invasion_allowed'):
                check(b'\x0b\x04\x11' + h(field) in listing, f"{where}: the mission's {field} is not read next")
            check(b'\x11' + h('base_type') not in code[offset - 0x60:offset], f'{where}: base_type is read before the listing exists')
        if action == 'ONLINE_MISSION_LISTED':
            # The `setf target` of a "new_mission" screen message built of Data's menu_data_online_missions list, the listed
            # mission at pick 1 (top - 16) when it runs.
            new_mission = [i for i in range(count) if text(i) == 'new_mission']
            listing = [i for i in range(count) if text(i) == 'menu_data_online_missions']
            check(code[offset + 1:offset + 5] == h('target') and window[:5] == bytes([0x13, 0x0b, 0x04, 0x0b, 0x01]),
                  f'{where}: not setf target of the pushed mission')
            check(len(new_mission) == 1 and code[offset - 8:offset - 5] == b'\x08' + struct.pack('<H', new_mission[0]),
                  f'{where}: not the new_mission message')
            check(len(listing) == 1 and b'\x08' + struct.pack('<H', listing[0]) in code[offset - 0x30:offset],
                  f"{where}: not after Data's menu_data_online_missions")
        if action == 'ONLINE_MISSION_BROKEN':
            check(text(struct.unpack_from('<H', code, offset + 1)[0]).startswith('broken online mission from server'),
                  f'{where}: not the broken online mission print')
            calls = [native(struct.unpack_from('<H', code, pc + 1)[0]) for pc in range(offset + 3, offset + 20)
                     if pc in at and code[pc] == 0x1f]
            check('print_error' in calls, f'{where}: not printed as an error')
        if action == 'INVITE_TIMEOUT':
            # INV-M4C872: Join_Invite's `45 < join_wait` jt, its target the game's timeout branch, session_id tested before.
            timeout = [i for i in range(count) if text(i) == 'invitation join timeout']
            target = struct.unpack_from('<I', code, offset + 1)[0]
            check(window[:5] == b'\x17' + h('join_wait') and window[8:11] == b'\x22\x06\x2d' and window[-2:] == b'\x31\x1c',
                  f'{where}: not 45 < join_wait')
            check(len(timeout) == 1 and b'\x08' + struct.pack('<H', timeout[0] if timeout else 0) in code[target:target + 0x30],
                  f'{where}: the jt does not reach the invitation join timeout')
            check(b'\x16' + h('session_id') in code[offset - 0x60:offset - before], f'{where}: session_id is not tested before')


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
    check(len(codes) == 10 and codes == known, f'refusal codes: Worker {sorted(codes)} vs runtime {sorted(known)}')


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


def check_diagnostics():
    """FIX-D9C471: the removed trap and its lines stay out; every genuine admission failure is still reported."""
    hook, runtime = read('src', 'script_hook.cpp'), read('src', 'runtime_invasion.cpp')
    for gone in ('SCRIPT_ACTION_INVADER_JOIN', 'could not read the join message', 'join trap'):
        check(gone not in hook + runtime, f'{gone!r} is back')
    check("the mission screen's join choice could not be read" in hook, 'an unreadable choice is not reported')
    for line in ('refused here: %s', 'the lobby refused the invader join: %s', 'the invader join did not finish in time',
                 'the game did not start the join in time', 'session identifier mismatch'):
        check(line in runtime, f'{line!r} is not reported')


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


def check_build(build, path, base, request):
    with path.open('rb') as stream:
        data = inflate(stream, BLOCKS[build])
    code_base, code_size = struct.unpack_from('<II', data, 0x14)
    check(code_base == base, f'{build}: code base {code_base:#x}, script_hook.cpp says {base:#x}')
    code = data[code_base:code_base + code_size]
    check_request(build, data, code, request)
    by_name, strings = names(data)
    flag, stored = (struct.pack('<I', by_name.get(name, 0)) for name in ('join_invader', 'join_game_invader'))
    at = starts(code)
    copies = [pc for pc in at if code[pc] == 0x19 and code[pc + 1:pc + 5] == stored]
    check(len(copies) == 1, f'{build}: join_game_invader is stored {len(copies)} times')
    for pc in copies:
        check(code[pc - 7:pc] == b'\x0b\x01\x12' + flag, f"{build}: join_game_invader is not the message's join_invader")
        check(pc not in invasion_offsets(build), f"{build}: the Network_Manager's copy {pc:#x} is trapped")
    for text in ('game_mode', 'normal', 'hardcore', 'is_invader', 'another invader trying to join game', '[INVASION/DEFENSE] Score ', ' submit to board ',
                 'INVADERS_KILLED', 'DEFENDERS_KILLED'):
        check(text in strings, f'{build}: {text!r} is missing')
    allowed = 'invader trying to join game when invasion is not allowed' in strings
    check(allowed == NOT_ALLOWED[build], f'{build}: the "invasion is not allowed" refusal is {"present" if allowed else "absent"}')


def main():
    bases = code_bases()
    requests = request_sites()
    natives = native_sites()
    unx = unx_sites()
    check(set(natives) == set(BLOCKS), f'script_hook.cpp: native invasion sites {sorted(natives)}')
    check(set(unx) == set(BLOCKS), f'script_hook.cpp: UNX event path sites {sorted(unx)}')
    check(set(requests) == set(BLOCKS), f'script_hook.cpp: invasion request sites {sorted(requests)}')
    check(set(bases) >= set(BLOCKS), f'script_hook.cpp: code bases {sorted(bases)}')
    check_refusal_codes()
    check_wiring()
    check_diagnostics()
    prepared = 0
    for build in BLOCKS:
        path = ROOT / 'game' / 'prepared' / build / 'stream.dat'
        if not path.exists() or build not in requests:
            print(f'skipped {build}: not prepared')
            continue
        prepared += 1
        check_build(build, path, bases.get(build, -1), requests[build])
        with path.open('rb') as stream:
            data = inflate(stream, BLOCKS[build])
        code_base, code_size = struct.unpack_from('<II', data, 0x14)
        check_native(build, data, data[code_base:code_base + code_size], natives.get(build, []))
        check_unx(build, data, data[code_base:code_base + code_size], unx.get(build, []))
    check(prepared > 0, 'no prepared build')
    print(f'invasion static: {checked} checks, {failures} failed')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
