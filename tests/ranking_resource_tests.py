"""The original ranking mappings against each prepared build (docs/UNX.md, Rankings page): the Ark Ship board a score is
submitted to and the boards the Leaderboard screen cycles through, read from the Stated bytecode, and the league tier names
of each build's English localization against the launcher's table. A build that is not prepared is skipped; with none, the
test fails."""
import re
import struct
import sys
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
# build -> (Stated block, English localization block, tier names expected in its localization)
BUILDS = {
    'CUSA00062-1.00': (0x475f6c00, 0x3ade0140, None),
    'CUSA00062-1.06': (0x493718c0, 0x3cac1840, 'bronze'),
    'CUSA04430-1.00': (0x489456c0, 0x3c09dfc0, 'recruit'),
}
LENGTH = {op: 1 for op in range(0x75)}
LENGTH.update({op: 2 for op in (0x00, 0x06, 0x0a, 0x0b, 0x0d, 0x0e, 0x0f, 0x3c, 0x3d, 0x3e, 0x3f)})
LENGTH.update({op: 3 for op in (0x08, 0x0c, 0x1f)})
LENGTH.update({op: 3 for op in range(0x48, 0x75)})
LENGTH.update({op: 5 for op in (0x05, 0x07, 0x09, 0x10, 0x11, 0x12, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x34, 0x35)})
failures = 0
checked = 0


def check(condition, text):
    global failures, checked
    checked += 1
    if not condition:
        failures += 1
        print('FAILED:', text)


def block(stream, offset, header_probe=0x70):
    stream.seek(offset)
    head = stream.read(0x28)
    zsize, units = struct.unpack_from('<II', head, 4)[0], struct.unpack_from('<I', head, 12)[0]
    stream.seek(offset)
    raw = stream.read(units * 64)
    for at in range(0x28, header_probe):
        if raw[at] == 0x78 and raw[at + 1] in (0x9c, 0xda, 0x01, 0x5e):
            try:
                return zlib.decompressobj().decompress(raw[at:])
            except zlib.error:
                continue
    raise ValueError(f'{offset:#x}: no zlib payload (compressed size {zsize})')


class Script:
    def __init__(self, data):
        self.d = data
        u32 = lambda o: struct.unpack_from('<I', data, o)[0]
        self.code, self.size, self.imports = u32(0x14), u32(0x18), u32(0x0c)
        table, count = u32(0x20) + 4, u32(0x24)
        self.strings = []
        for i in range(count):
            at = u32(table + 8 * i)
            self.strings.append(data[at:data.index(b'\0', at)].decode('latin1'))

    def native(self, index):
        return self.strings[struct.unpack_from('<H', self.d, self.imports + 4 * index)[0]]

    def instructions(self):
        out, pc, end = [], self.code, self.code + self.size
        while pc < end:
            op = self.d[pc]
            text = f'{op:02x}'
            arg = self.d[pc + 1:pc + LENGTH[op]]
            if op == 0x08:
                s = self.strings[struct.unpack('<H', arg)[0]]
                text += ' S ' + (s if s in ('normal', 'health_regen', 'shield_armor') else '*')
            elif op == 0x1f:
                text += ' CALL ' + self.native(struct.unpack('<H', arg)[0])
            elif op in (0x1b, 0x1c, 0x1d):
                text += ' ->'
            elif arg:
                text += ' ' + arg.hex()
            out.append((pc, text))
            pc += LENGTH[op]
        return out


# Hardcore offset 6 (not 'normal'), then the squad: 1 player by armor 0/1/2, 2 players 3, 3 players 4, 4 players 5; board = sum.
PLAYERS = ['00 01', '06 06', '00 02', '06 01', '0b 02', '2c', '1c ->', '00 02', '06 02', '0b 02', '2c', '1c ->', '00 02', '06 03',
           '0b 02', '2c', '1c ->', '00 01', '06 05', '00 04', '0b 01', '23']
ARMOR = ['00 02', '08 S health_regen', '0b 03', '2c', '1d ->', '1b ->', '00 01', '06 03', '1b ->', '00 01', '06 04', '1b ->']
INVASION = ['06 0c', '06 0d', '1f CALL wrap_range_closed']


def count(texts, sequence):
    return sum(texts[i:i + len(sequence)] == sequence for i in range(len(texts) - len(sequence)))


def tier_names(loc):
    start = loc.index(b'Failed to submit mission results to the game server.\0')
    end = loc.index(b'FINAL RESULTS\0', start)
    entries = re.findall(rb'....\x00\x00([\x20-\x7e]+)\x00', loc[start:end], re.S)
    return [e.decode() for e in entries]


def launcher_names():
    text = (ROOT / 'launcher' / 'rankings_model.cpp').read_text(encoding='utf8')
    tables = {}
    for name, body in re.findall(r'(kBronzeToElite|kRecruitToElite)\[kLeagueTiers\] = \{([^}]*)\}', text):
        tables[name] = re.findall(r'"([A-Za-z]+)"', body)
    return tables


def main():
    tables = launcher_names()
    check(len(tables.get('kBronzeToElite', [])) == 9 and len(tables.get('kRecruitToElite', [])) == 9, 'the launcher has both nine-name tables')
    seen = 0
    for build, (script_at, loc_at, family) in BUILDS.items():
        path = ROOT / 'game' / 'prepared' / build / 'stream.dat'
        if not path.exists():
            print('skipped (not prepared):', build)
            continue
        seen += 1
        with path.open('rb') as stream:
            script = Script(block(stream, script_at))
            loc = block(stream, loc_at)
        texts = [t for _, t in script.instructions()]
        check(count(texts, PLAYERS) >= 1, f'{build}: the submitted board is hardcore offset 6 plus the squad index')
        check(count(texts, ARMOR) == 1, f'{build}: one player: health_regen 0, shield_armor 1, otherwise 2')
        check(count(texts, INVASION) == 1, f'{build}: the Invasion boards cycle over 12 and 13')
        for name in ('TABLE%d_NAME', 'TABLE%d_NAME_INVASION', '1 Bio-specialist', '1 Tank', '1 Saboteur', '2 Players', '3 Players',
                     '4 Players', 'Invasion', 'Defense', 'ROUNDS CLEARED'):
            check(name in script.strings, f'{build}: the screen has {name}')
        keys = sorted(s for s in script.strings if s.startswith('menu__league__'))
        if family is None:
            check(not any(k.startswith('menu__league__tier') and k[-1].isdigit() for k in keys) or b'BRONZE\0' not in loc,
                  f'{build}: no tier names')
            continue
        between = keys[keys.index('menu__league__submit_failed') + 1:keys.index('menu__league__tier_title_finished_suffix')]
        expected = [f'menu__league__tier{n}{s}' for n in range(9) for s in ('', '_title')]
        check(between == expected, f'{build}: the 18 keys between submit_failed and tier_title_finished_suffix are the tier keys')
        names = tier_names(loc)
        check(len(names) == 18 and all(names[2 * i + 1] == names[2 * i] + ' LEAGUE' for i in range(9)), f'{build}: localization tier entries')
        table = tables['kBronzeToElite' if family == 'bronze' else 'kRecruitToElite']
        check([names[2 * i].title() for i in range(9)] == table, f'{build}: the launcher names match {names[0::2]}')
    check(seen > 0, 'at least one build is prepared')
    print(f'ranking resources: {checked} checks, {failures} failed')
    return 1 if failures else 0


sys.exit(main())
