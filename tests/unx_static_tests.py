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


def check(condition, text):
    global failures
    if not condition:
        failures += 1
        print('FAILED:', text)


def names():
    text = (ROOT / 'src' / 'unx' / 'unx_names.inc').read_text(encoding='utf8')
    return {m.group(1): int(m.group(2), 16) for m in re.finditer(r'UNX_NAME\((\w+), (0x[0-9a-f]+)\)', text)}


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


def main():
    ours = names()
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
        table = string_table(block)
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
