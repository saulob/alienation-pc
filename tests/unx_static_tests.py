"""Static checks of the original UNX protocol constants against each prepared build (docs/UNX.md): the connection key, the
client's own ping frame, the PSN client id, and the 32-bit field-name hashes in src/unx/unx_names.inc against the string
table of each build's Stated bytecode block. A build that is not prepared is skipped; with none, the test fails.
"""
import re
import struct
import sys
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
KEY = bytes.fromhex('78b7e430519a89517b8dbe78270b5ccb2848f6fd991f2f3bb2e13576423a34ce')
PING_FRAME = bytes.fromhex('0000001d00000000' '040002' '721a4ece' '03' '00000004' '70696e67' '99d22658' '00' '00000000')
CLIENT_ID = b'03eb6ace-3ae0-4d01-a399-c2d9ba8a409a'
SCOPE = b'psn:s2s'
HOSTS = [b'prod.alienation.online.scee.com', b'prod.show.alienation.online.scee.com', b'prod.beta.alienation.online.scee.com',
         b'prod-qa.show.alienation.online.scee.com', b'qa.nonprod.alienation.online.scee.com']
# build -> (stream.dat offset of the Stated block, compressed size); the sites of launcher/exit_game_script.c
BLOCKS = {
    'CUSA00062-1.00': (0x475f6c00, 0x28cb48),
    'CUSA00062-1.06': (0x493718c0, 0x2abcdc),
    'CUSA04430-1.00': (0x489456c0, 0x293956),
}
failures = 0
OP_GET, OP_GETQ, OP_STRING, OP_EQ, OP_JUMP_IF_FALSE = 0x11, 0x12, 0x08, 0x2c, 0x1d


def check(condition, text):
    global failures
    if not condition:
        failures += 1
        print('FAILED:', text)


def names():
    text = (ROOT / 'src' / 'unx' / 'unx_names.inc').read_text(encoding='utf8')
    return {m.group(1): int(m.group(2), 16) for m in re.finditer(r'UNX_NAME\((\w+), (0x[0-9a-f]+)\)', text)}


def check_names_listed(ours):
    """name_hash() of a name the table lacks is empty, and the router dereferences it."""
    for path in sorted((ROOT / 'src' / 'unx').glob('*.cpp')):
        text = path.read_text(encoding='utf8')
        for name in re.findall(r'(?:name_hash|\bnumber)\("(\w+)"\)', text):
            check(name in ours, f'{path.name}: the field name "{name}" is in src/unx/unx_names.inc')


def check_viewing_requests(build, block, table):
    """The Battles map's startViewingOnlineMissions always carries a world level: a request without one on the port's side
    is a field the port failed to read, never a value of the game."""
    code_base = struct.unpack_from('<I', block, 0x14)[0]
    code = block[code_base:code_base + struct.unpack_from('<I', block, 0x18)[0]]

    def sets(field):
        return [b'\x14' + struct.pack('<I', h) for h in table[field]]

    name = struct.pack('<H', string_index(block, b'startViewingOnlineMissions')[0])
    sends = [at for req in sets('req') for at in
             (m.start() for m in re.finditer(re.escape(b'\x08' + name + b'\x0b\x01' + req), code))]
    check(len(sends) == 5, f'{build}: five places send startViewingOnlineMissions ({len(sends)})')
    for at in sends:
        ends = [e for e in (code.find(d, at, at + 200) for d in sets('data')) if e >= 0]
        body = code[at:min(ends)] if ends else b''
        for field in ('matchmaking_value', 'world_level'):
            check(any(s in body for s in sets(field)), f'{build}: the viewing request at {at + code_base:#x} sets {field}')


def map_countries():
    text = (ROOT / 'src' / 'net' / 'countries.cpp').read_text(encoding='utf8')
    return re.findall(r'\{"([a-z]{2})", "([^"]+)"\}', text)


def string_table(block):
    base = struct.unpack_from('<I', block, 0x20)[0]
    count = struct.unpack_from('<I', block, 0x24)[0]
    table = {}
    for i in range(count):
        h, off = struct.unpack_from('<II', block, base + 8 * i)
        end = block.index(b'\0', off)
        table.setdefault(block[off:end].decode('latin1').lower(), set()).add(h)
    return table


def string_index(block, text):
    base = struct.unpack_from('<I', block, 0x20)[0]
    count = struct.unpack_from('<I', block, 0x24)[0]
    found = []
    for i in range(count):
        off = struct.unpack_from('<I', block, base + 8 * i + 4)[0]
        if block[off:block.index(b'\0', off)] == text:
            found.append(i)
    return found


def assignment_gates(block):
    """UNX-C7E591: the world level compares in front of the Assignments tab, its entry and its getBounties request, found from
    the strings they lead to, without the port's own table: {role: [(code offset of the int8 op, operand, compare op)]}."""
    code_base = struct.unpack_from('<I', block, 0x14)[0]
    code = block[code_base:code_base + struct.unpack_from('<I', block, 0x18)[0]]
    bounties, request = string_index(block, b'Bounties')[0], string_index(block, b'getBounties')[0]
    too_low = (string_index(block, b'player world level too low to access bounties') or [None])[0]
    pushed = string_index(block, b'new_bounties')[0]

    def pushes(at, length, index):
        return index is not None and any(code[a] == 8 and code[a + 1:a + 3] == struct.pack('<H', index) for a in range(at, at + length))

    level = b'\x11' + struct.pack('<I', next(iter(string_table(block)['world_level'])))

    def reads_world_level(at):
        if code[at - len(level):at] == level:
            return True
        call = code.find(b'	' + struct.pack('<I', at - 2), max(0, at - 4000), at + 4000)
        if call < 0 or code[call + 5] != 0x1b:
            return False
        function = struct.unpack_from('<I', code, call + 6)[0]
        return level in code[function:function + 100]

    found = {'menu': [], 'network': [], 'entry': [], 'push': []}
    for at in range(len(code) - 13):
        if code[at] != 6 or code[at + 2] not in (0x31, 0x2f) or code[at + 3] != 0x1d or code[at + 8] != 0x1b or not reads_world_level(at):
            continue
        on_false, on_true = struct.unpack_from('<I', code, at + 4)[0], struct.unpack_from('<I', code, at + 9)[0]
        hit = (code[at + 1], code[at + 2])
        if on_true < len(code) - 8 and pushes(on_true, 6, request):
            found['network'].append((at,) + hit)
        elif on_true < len(code) - 80 and code[at + 2] == 0x2f and pushes(on_true, 60, pushed):
            found['push'].append((at,) + hit)
        elif on_true < len(code) - 8 and pushes(on_true, 6, too_low):
            found['entry'].append((at,) + hit)
        elif on_false < len(code) - 200 and code[at + 2] == 0x31 and pushes(on_false, 160, bounties):
            found['menu'].append((at,) + hit)
    return found


def check_assignment_gates(build, block):
    source = (ROOT / 'launcher' / 'unx_assignments_script.c').read_text(encoding='utf8')
    row = re.search(r'\{"' + re.escape(build) + r'", (0x[0-9a-f]+)u, (0x[0-9a-f]+)u, \d+, \d+, \d+, \d+, (\d),\s*\{(.*?)\n     \}\}', source, re.S)
    check(row is not None, f'{build}: launcher/unx_assignments_script.c has a row')
    if row is None:
        return
    check(struct.unpack_from('<I', block, 0x14)[0] == int(row.group(1), 16) and struct.unpack_from('<I', block, 0x18)[0] == int(row.group(2), 16),
          f'{build}: the row names the block\'s code base and size')
    table = {'MENU': [], 'NETWORK': [], 'ENTRY': [], 'PUSH': []}
    for role, offset, window in re.findall(r'\{UNX_GATE_(\w+), (0x[0-9a-f]+)u, "([0-9a-f]+)"\}', row.group(4)):
        table[role].append(int(offset, 16))
    check(sum(len(v) for v in table.values()) == int(row.group(3)), f'{build}: the row counts its gates')
    found = assignment_gates(block)
    for role, key in (('MENU', 'menu'), ('NETWORK', 'network'), ('ENTRY', 'entry'), ('PUSH', 'push')):
        check([f[0] for f in found[key]] == table[role], f'{build}: the {key} gate the strings lead to is the table\'s ({found[key]} vs {table[role]})')
    for at, operand, compare in found['menu'] + found['entry']:
        check((operand, compare) == (1, 0x31), f'{build}: the Assignments tab and entry need world level 1 (`level < 1` hides them)')
    for at, operand, compare in found['network']:
        check((operand, compare) == (0, 0x2f), f'{build}: getBounties is only requested above world level 0')
    for at, operand, compare in found['push']:
        check((operand, compare) == (0, 0x2f), f'{build}: bountiesUpdated is only handled above world level 0')
    check(len(found['push']) == 1, f'{build}: exactly one world level check in front of the bountiesUpdated message')
    check(not found['entry'] or build == 'CUSA00062-1.06', f'{build}: only 1.06 checks the level at the Assignments entry')


def check_bounties_updated_event(build, block, table):
    """UNX-6E2B91: the original `bountiesUpdated` event is {event, data}: the network machine compares `.event` with the name,
    reads `.data` (getq, tested with is_list), and hands that list to the same new_bounties message as the answer to
    getBounties, so the Worker's list is the event's data as it is, behind the one world level check the port lowers."""
    code_base = struct.unpack_from('<I', block, 0x14)[0]
    code = block[code_base:code_base + struct.unpack_from('<I', block, 0x18)[0]]
    event, data = struct.pack('<I', next(iter(table['event']))), struct.pack('<I', next(iter(table['data'])))
    names = string_index(block, b'bountiesUpdated')
    check(len(names) == 1, f'{build}: one bountiesUpdated constant')
    read_event = bytes([OP_GET]) + event + bytes([OP_STRING]) + struct.pack('<H', names[0])
    compare = read_event + bytes([OP_EQ, OP_JUMP_IF_FALSE])
    sites = [i for i in range(len(code)) if code.startswith(compare, i)]
    check(len(sites) == 1, f'{build}: the machine compares .event with bountiesUpdated once ({len(sites)})')
    for at in sites:
        on_equal = struct.unpack_from('<I', code, at + len(compare) + 5)[0]
        check(code.find(bytes([OP_GETQ]) + data, on_equal, on_equal + 24) >= 0, f'{build}: bountiesUpdated reads .data with getq')
    check(code.count(read_event) == 1, f'{build}: nothing else reads the event name')


def script_field_hashes(block):
    """name -> hash of a script field: the hash stored beside a string is that string's field hash."""
    base = struct.unpack_from('<I', block, 0x20)[0]
    count = struct.unpack_from('<I', block, 0x24)[0]
    strings, hashes = [], []
    for i in range(count):
        off = struct.unpack_from('<I', block, base + 8 * i + 4)[0]
        strings.append(block[off:block.index(b'\0', off)])
        hashes.append(struct.unpack_from('<I', block, base + 8 * i)[0])
    return {s: h for s, h in zip(strings, hashes)}


def check_world_level_rejection(build, block):
    """ALN-8SBSF3: the original Join_Invite refusal. The localized key and its text are prepared with the
    WRONG_WORLD_LEVEL field, and Menu_Join_Invite builds the table the screen reads (its printed reason and enum)."""
    key = string_index(block, b'menu__network__invite_wrong_world_level')
    text = string_index(block, b'GAME JOIN FAILED: WORLD LEVEL %d GAME REQUIRED.')
    wrong = string_index(block, b'WRONG_WORLD_LEVEL')
    reason = string_index(block, b'invitation from wrong world level')
    menu = string_index(block, b'Menu_Join_Invite')
    check(len(key) == len(text) == len(wrong) == len(reason) == len(menu) == 1,
          f'{build}: the World Level rejection strings occur once')
    if not all((key, text, wrong, reason, menu)):
        return
    code_base, code_size = struct.unpack_from('<II', block, 0x14)
    code = block[code_base:code_base + code_size]
    pushes = [i for i in range(len(code) - 5) if code[i] == 0x08 and struct.unpack_from('<H', code, i + 1)[0] == key[0]]
    check(len(pushes) == 1, f'{build}: one place prepares the World Level rejection text ({len(pushes)})')
    if not pushes:
        return
    at = pushes[0]
    check(code[at + 3] == 0x08 and struct.unpack_from('<H', code, at + 4)[0] == text[0],
          f'{build}: the refusal key is followed by its GAME JOIN FAILED text')
    field = script_field_hashes(block).get(b'WRONG_WORLD_LEVEL')
    check(field is not None, f'{build}: WRONG_WORLD_LEVEL is a script field')
    if field is not None:
        prepare = b'\x14' + struct.pack('<I', field)
        check(prepare in code[at:at + 80], f'{build}: the refusal text is stored as WRONG_WORLD_LEVEL')

    menus = [i for i in range(len(code) - 3) if code[i] == 0x08 and struct.unpack_from('<H', code, i + 1)[0] == menu[0]]
    check(len(menus) >= 1, f'{build}: Menu_Join_Invite is named')
    found = False
    for at in menus:
        window = code[max(0, at - 40):at + 96]
        if b'\x08' + struct.pack('<H', reason[0]) in window and b'\x08' + struct.pack('<H', wrong[0]) in window:
            found = True
    check(found, f'{build}: Menu_Join_Invite carries the wrong-level reason and its WRONG_WORLD_LEVEL entry')


def check_event_user_read(build, block, eboot):
    """UNX-D9F682: past its world level check, the 1.06 bountiesUpdated handler reads `var .user` (then `.idx`) for the
    new_bounties message. No script sets or tests a `user` variable and the executable holds no such name hash, so the read fails
    and the VM ends the handler: the list never reaches the Data machine. The getBounties answer path reads `var .user_idx`;
    1.00 and KR send no user at all. launcher/unx_assignments_script.c names the read for 1.06 only."""
    code_base = struct.unpack_from('<I', block, 0x14)[0]
    code = block[code_base:code_base + struct.unpack_from('<I', block, 0x18)[0]]
    user, user_idx = struct.pack('<I', 0x87ad402e), struct.pack('<I', 0x5b5eb3f3)
    push = assignment_gates(block)['push']
    check(len(push) == 1, f'{build}: one bountiesUpdated world level check')
    if not push:
        return
    at = push[0][0]
    on_true = struct.unpack_from('<I', code, at + 9)[0]
    path = code[on_true:on_true + 0x60]
    reads_user = path.find(bytes([0x17]) + user)
    check((reads_user >= 0) == (build == 'CUSA00062-1.06'), f'{build}: the event path reads `var .user` only in 1.06')
    for op in (0x16, 0x18, 0x19, 0x1a):
        check(code.count(bytes([op]) + user) == 0, f'{build}: no script tests, sets or clears a `user` variable')
    check(user not in eboot, f'{build}: the executable provides no `user` variable')
    check(build != 'CUSA00062-1.06' or code.count(bytes([0x17]) + user_idx) > 10, f'{build}: `user_idx` is a machine variable the scripts read')
    source = (ROOT / 'launcher' / 'unx_assignments_script.c').read_text(encoding='utf8')
    row = re.search(r'\{"' + re.escape(build) + r'", 0x[0-9a-f]+u, 0x[0-9a-f]+u, (0x[0-9a-f]+u|0), ', source)
    check(row is not None, f'{build}: the event table has a row')
    if row and reads_user >= 0:
        check(int(row.group(1).rstrip('u'), 16) == on_true + reads_user, f'{build}: the table names the read the gate leads to')
    elif row:
        check(row.group(1) == '0', f'{build}: nothing to fix in the event path')


def check_assignment_vocabulary(build, table, block):
    """The Worker only offers what the build's Assignments screen can describe and track (docs/UNX.md, Assignments): every
    objective and weapon pair of its catalogue has a description text, a HUD text and a progress test, and the screen reads
    `extra` without a guard, so no entry may lack it."""
    source = (ROOT / 'server' / 'lobby' / 'src' / 'bounties.js').read_text(encoding='utf8')

    def offered(name):
        return re.findall(r"'([a-z_0-9]+)'", re.search(r'export const ' + name + r' = \[(.*?)\];', source, re.S).group(1))

    enemies, weapons, extras = offered('ENEMIES'), offered('WEAPON_CLASSES'), offered('EXTRAS')
    check(len(enemies) >= 4 and len(set(enemies)) == len(enemies), f'{build}: the offered enemies are a real list')
    for enemy in enemies:
        check(f'name_{enemy}' in table and f'plural_name_{enemy}' in table, f'{build}: the screen names and pluralises "{enemy}"')
    check(weapons == ['any', 'primary', 'secondary', 'melee'], f'{build}: the offered weapons are the four a new character has')
    for weapon in weapons:
        check(weapon in table, f'{build}: the screen knows the weapon "{weapon}"')
        check(weapon in ('any', 'melee') or f'weapon_{weapon}' in table, f'{build}: the screen names the weapon class "{weapon}"')
    for group in ('any', 'named'):
        for suffix in ('', '_melee', '_weapon'):
            for key in (f'defeat_{group}_aliens{suffix}', f'hud_defeat_{group}_aliens{suffix}'):
                check(key in table, f'{build}: the screen has the text "{key}" for {group} enemies')
    check('without_dying' in table and 'defeat' in table and 'extra_without_dying' in table, f'{build}: the screen knows the extra and the command')
    check(extras[0] != 'without_dying' and 'without_dying' in extras and len(extras) == 2, f'{build}: the catalogue has a no-extra value and without_dying')
    extra = struct.pack('<I', next(iter(table['extra'])))
    code_base = struct.unpack_from('<I', block, 0x14)[0]
    code = block[code_base:code_base + struct.unpack_from('<I', block, 0x18)[0]]
    check(code.count(b'\x11' + extra) >= 3, f'{build}: the screen and the progress tracking read `extra` (get)')
    for guarded in (0x10, 0x12, 0x16, 0x18):
        check(code.count(bytes([guarded]) + extra) == 0, f'{build}: nothing guards `extra`, so an entry without it aborts the handler')


def check_no_temporary_debug():
    """UNX-F6B382: the F8 assignment test is gone: no hotkey, no preview state, no test rotation, no marker, no instrumentation."""
    marker = 'DEBUG_' + 'SAULO'
    words = (marker, 'ALN_' + marker, 'ALN_DEBUG_ASSIGNMENTS', 'unx_debug_arm', 'preview_guard', 'testRotation', 'debugAssignments')
    folders = ('src', 'launcher', 'server/lobby/src', 'server/lobby/local', 'tools')
    for folder in folders:
        for path in sorted((ROOT / folder).rglob('*')):
            if not path.is_file() or path.suffix not in ('.c', '.cpp', '.h', '.inc', '.js', '.ps1', '.sh', '.txt', '.cmake') or path.name in ('test.ps1', 'check-release-folder.ps1', 'test-release-check.ps1', 'package-linux.sh'):
                continue
            text = path.read_text(encoding='utf8', errors='replace')
            for word in words:
                check(word not in text, f'{path.relative_to(ROOT).as_posix()} still has {word}')
    for name in ('CMakeLists.txt', 'launcher/CMakeLists.txt'):
        check('ALN_' + marker not in (ROOT / name).read_text(encoding='utf8'), f'{name} defines no development macro')
    check('SCANCODE_F8' not in (ROOT / 'src' / 'runtime_pad.c').read_text(encoding='utf8'), 'the pad code has no F8 hotkey')


def check_unlock_is_no_cheat():
    """UNX-C7E591: Unlock UNX Assignments Early is a setting, not a cheat: the integrity bookkeeping, the cheat list and the
    session cheat arguments never see it, and its patch module cannot touch a save."""
    unrelated = ['src/unx/unx_integrity.cpp', 'src/unx/unx_integrity.h', 'src/unx/cheat_listener.h', 'src/runtime_integrity.cpp',
                 'src/aln_cheats.h', 'launcher/cheats_page.cpp', 'launcher/cheats_page.h']
    for relative in unrelated:
        path = ROOT / relative
        if path.is_file():
            text = path.read_text(encoding='utf8').lower()
            check('unx_assignments' not in text and 'unlock_unx' not in text, f'{relative} must not know the early Assignments unlock')
    module = (ROOT / 'launcher' / 'unx_assignments_script.c').read_text(encoding='utf8')
    for forbidden in ('fopen', 'savedata', 'stdio', 'integrity', 'cheat', 'fwrite', 'remove('):
        check(forbidden not in module, f'launcher/unx_assignments_script.c mentions {forbidden}')
    stream = (ROOT / 'launcher' / 'exit_game_stream.cpp').read_text(encoding='utf8')
    check('unx_assignments_script_patch(bytecode.data(), site->dsize' in stream, 'the stream patch runs on the inflated bytecode only')
    settings = (ROOT / 'launcher' / 'settings.cpp').read_text(encoding='utf8')
    check('{kUnlockUnxAssignmentsEarlyKey, "0"}' in settings, 'the early unlock is Off by default')


def check_player_cache_keys(build, block):
    # The squad list and Invade Mission read a squad's host as player_info_get(known_players, host_id.id); that native
    # refuses a key that is not a string, which silently aborts Data's add_online_mission (INV-F8C293).
    read = bytes([OP_GET]) + struct.pack('<I', 0x5c68a405) + bytes([OP_GET]) + struct.pack('<I', 0xecad18b7)
    check(block.count(read) >= 2, f'{build}: the squad screens look a host up by host_id.id')
    check(b'player_info_get\0' in block and b'player_info_add\0' in block, f'{build}: the player cache natives are named')


def code_of(block):
    base = struct.unpack_from('<I', block, 0x14)[0]
    return block[base:base + struct.unpack_from('<I', block, 0x18)[0]]


def push(block, text):
    return [b'\x08' + struct.pack('<H', i) for i in string_index(block, text)]


def check_online_mission_contract(build, block):
    """INV-C7A946, what the Worker's records follow: members never include the host (Enter needs fewer than three of them
    beside host_id), a successful login empties the game's list, and help_call.invasion_allowed reaches the room description
    after every change while updateOnlineMission never carries it."""
    code = code_of(block)
    h = lambda v: struct.pack('<I', v)
    members, help_call, invasion, req, data = h(0x63f66f11), h(0x321a45f2), h(0x32988ef9), h(0x721a4ece), h(0x349e4fe4)
    seats = re.findall(re.escape(bytes([OP_GET]) + members) + rb'\x1f..\x06\x03\x31', code, re.S)
    check(len(seats) >= 2, f'{build}: the squad screens offer Enter only below three members besides the host ({len(seats)})')
    either = lambda pushes: b'(?:' + b'|'.join(re.escape(p) for p in pushes) + b')'
    stored = re.escape(bytes([OP_GETQ]) + h(0xecad18b7) + b'\x19' + h(0x1094b63e))
    cleared = stored + rb'.{0,30}?' + either(push(block, b'Data')) + either(push(block, b'remove_all_online_missions'))
    check(len(re.findall(cleared, code, re.S)) == 1, f'{build}: a successful UNX login empties the online-mission list')
    mirrored = b'\x17' + help_call + bytes([OP_GET]) + invasion + b'\x0b\x01\x14' + invasion
    check(code.count(mirrored) >= 1, f'{build}: the room description takes invasion_allowed from help_call')
    admission = b'\x18' + help_call + bytes([OP_GETQ]) + invasion + b'\x04' + bytes([OP_EQ, OP_JUMP_IF_FALSE])
    check(code.count(admission) == (0 if build == 'CUSA00062-1.00' else 2),
          f'{build}: the host admits an invader only when help_call.invasion_allowed is true (1.06 and KR)')
    for text, carries in ((b'createOnlineMission', True), (b'updateOnlineMission', False)):
        sends = [m.start() for p in push(block, text) for m in re.finditer(re.escape(p + b'\x0b\x01\x14' + req), code)]
        check(len(sends) >= 1, f'{build}: the script sends {text.decode()}')
        for start in sends:
            end = code.find(b'\x14' + data, start, start + 120)
            body = code[start:end]
            check(end > 0 and ((help_call in body) == carries) and invasion not in body,
                  f'{build}: {text.decode()} at {start:#x} {"copies help_call" if carries else "carries only its level fields"}')


def check_worker_player_ids():
    worker = ROOT / 'server' / 'lobby' / 'src'
    unx = (worker / 'unx.js').read_text(encoding='utf8')
    missions = (worker / 'online_missions.js').read_text(encoding='utf8')
    check('export const wirePlayerId = (id) => String(id);' in unx, 'the Worker sends player ids as strings')
    check('id: wirePlayerId(p.player_id)' in unx, 'getOtherPlayerData answers string player ids')
    check('player_id: wirePlayerId(playerId)' in missions and 'host_player_id: wirePlayerId(hostId)' in missions,
          'an online-mission record carries string player ids')


def main():
    check_unlock_is_no_cheat()
    check_worker_player_ids()
    check_no_temporary_debug()
    ours = names()
    check_names_listed(ours)
    check(len(ours) >= 30 and len(set(ours.values())) == len(ours), 'the names table is large and has no duplicate hash')
    seen = 0
    for build, (offset, zsize) in BLOCKS.items():
        folder = ROOT / 'game' / 'prepared' / build
        eboot, stream = folder / 'eboot.bin', folder / 'stream.dat'
        if not eboot.is_file() or not stream.is_file():
            print(f'{build}: not prepared, skipped')
            continue
        seen += 1
        data = eboot.read_bytes()
        check(data.count(KEY) == 1, f'{build}: the connection key occurs once in the executable')
        check(data.count(PING_FRAME) == 1, f'{build}: the client\'s own ping frame occurs once')
        check(CLIENT_ID in data and SCOPE in data, f'{build}: the PSN client id and scope are in the executable')
        with open(stream, 'rb') as f:
            f.seek(offset + 0x28)
            block = zlib.decompress(f.read(zsize))
        check(struct.unpack_from('<I', block, 0)[0] == 0x214e0403, f'{build}: the Stated block is where the table says')
        check_assignment_gates(build, block)
        check_world_level_rejection(build, block)
        table = string_table(block)
        check_viewing_requests(build, block, table)
        check_bounties_updated_event(build, block, table)
        check_event_user_read(build, block, data)
        check_player_cache_keys(build, block)
        check_online_mission_contract(build, block)
        check_assignment_vocabulary(build, table, block)
        for name, h in ours.items():
            check(h in table.get(name, set()), f'{build}: hash of "{name}" is {h:#010x}')
        countries = map_countries()
        check(len(countries) == 60 and len({c for c, _ in countries}) == 60, 'the port lists the 60 countries of the Country map once each')
        for code, name in countries:
            check(f'menu__country__name_{code}'.encode() + b'\0' in data, f'{build}: the game has a localized name for "{code}" ({name})')
            check(code in table, f'{build}: the Country map script knows the code "{code}"')
        if b'menu__league__tier0\0' in data:
            tiers = [i for i in range(32) if f'menu__league__tier{i}'.encode() + b'\0' in data]
            check(tiers == list(range(9)), f'{build}: the game names nine league tiers (menu__league__tier0 to tier8)')
            check(all(f'league{i}' in table and f'league{i}_title' in table for i in range(9)) and 'league9' not in table,
                  f'{build}: the League screen has a layout style and a title for each of the nine tiers and no tenth')
        for host in HOSTS:
            check(host.decode() in table, f'{build}: the script dials {host.decode()}')
        for req in (b'login', b'getServerIP', b'getGlobalStats', b'getOtherPlayerData', b'updateOwnPlayerData'):
            check(req.decode().lower() in table, f'{build}: the script knows the request "{req.decode()}"')
    check(seen > 0, 'at least one prepared build is present')
    print(f'{"FAILED" if failures else "PASSED"}: {failures} failure(s) over {seen} build(s)')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
