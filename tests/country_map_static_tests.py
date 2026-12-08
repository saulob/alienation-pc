"""The original Country ranking map in every prepared build (docs/UNX.md, Country map selection): the 60 entries of the
script's country list against src/net/countries.cpp and the localization keys, the selection that indexes that list with
the red byte of the pixel under the cursor, the render script's pixel read of the RGBA8 material target, the engine's
position-to-texel conversion in the executable, and the port's texel readback wiring. A build that is not prepared is
skipped; with none, the test fails. The coordinate checks evaluate a model of the verified instructions, not the GPU."""
import hashlib
import re
import struct
import sys
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / 'scripts'))
import prepare_image  # noqa: E402
from ps4_module import read_module  # noqa: E402

BUILDS = {'CUSA00062-1.00': 0x475f6c00, 'CUSA00062-1.06': 0x493718c0, 'CUSA04430-1.00': 0x489456c0}
LENGTH = {op: 1 for op in range(0x75)}
LENGTH.update({op: 2 for op in (0x00, 0x06, 0x0a, 0x0b, 0x0d, 0x0e, 0x0f, 0x3c, 0x3d, 0x3e, 0x3f)})
LENGTH.update({op: 3 for op in (0x08, 0x0c, 0x1f)})
LENGTH.update({op: 3 for op in range(0x48, 0x75)})
LENGTH.update({op: 5 for op in (0x05, 0x07, 0x09, 0x10, 0x11, 0x12, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x1b, 0x1c,
                                0x1d, 0x34, 0x35)})
CODE_END = 0x1780000
failures = 0
checked = 0


def check(condition, text):
    global failures, checked
    checked += 1
    if not condition:
        failures += 1
        print('FAILED:', text)


def name_hash(name):
    return struct.unpack('<I', hashlib.md5(name.encode().upper()).digest()[:4])[0]


def inflate(raw):
    for at in range(0x18, min(len(raw) - 1, 0x80)):
        if raw[at] == 0x78 and raw[at + 1] in (0x9c, 0xda, 0x01, 0x5e):
            try:
                return zlib.decompressobj().decompress(raw[at:])
            except zlib.error:
                continue
    return None


def block(stream, offset):
    stream.seek(offset)
    units = struct.unpack_from('<I', stream.read(24), 12)[0]
    stream.seek(offset)
    return inflate(stream.read(units * 64))


def script_blocks(stream):
    """The Lua script blocks, by walking the block headers."""
    offset = 0
    while True:
        stream.seek(offset)
        head = stream.read(24)
        if len(head) < 24:
            return
        units, kind = struct.unpack_from('<I', head, 12)[0], struct.unpack_from('<I', head, 20)[0]
        if not units:
            return
        if kind == 0x53435249:  # "IRCS" in the file
            stream.seek(offset)
            data = inflate(stream.read(units * 64))
            if data:
                yield data
        offset += units * 64


class Script:
    def __init__(self, data):
        self.d = data
        u32 = lambda o: struct.unpack_from('<I', data, o)[0]
        self.imports = u32(0x0c)
        table, count = u32(0x20) + 4, u32(0x24)
        self.strings = []
        for i in range(count):
            at = u32(table + 8 * i)
            self.strings.append(data[at:data.index(b'\0', at)].decode('latin1'))
        self.ins = []
        pc, end = u32(0x14), u32(0x14) + u32(0x18)
        while pc < end:
            op = data[pc]
            self.ins.append((op, data[pc + 1:pc + LENGTH[op]]))
            pc += LENGTH[op]

    def const(self, i):
        op, arg = self.ins[i]
        return self.strings[struct.unpack('<H', arg)[0]] if op == 0x08 else None

    def call(self, i):
        op, arg = self.ins[i]
        if op != 0x1f:
            return None
        return self.strings[struct.unpack_from('<H', self.d, self.imports + 4 * struct.unpack('<H', arg)[0])[0]]

    def field(self, i, op, name):
        return self.ins[i][0] == op and struct.unpack('<I', self.ins[i][1])[0] == name_hash(name)

    def number(self, i):
        op, arg = self.ins[i]
        return round(struct.unpack('<f', arg)[0], 4) if op == 0x05 else None


def port_countries():
    text = (ROOT / 'src' / 'net' / 'countries.cpp').read_text(encoding='utf8')
    return re.findall(r'\{"([a-z]{2})", "', text)


def country_list(script):
    """The entries (newtab; const <code>; pick 1; setf code) of the list the screen stores as map_countries."""
    ends = [i for i in range(1, len(script.ins))
            if script.field(i, 0x19, 'map_countries') and script.ins[i - 1] == (0x3f, b'\x3c')]  # a list of 60
    if len(ends) != 1:
        return []
    entries, last = [], ends[0]
    for i in range(ends[0] - 3, 0, -1):
        if (script.ins[i - 1][0] == 0x13 and script.const(i) and re.fullmatch('[a-z]{2}', script.const(i))
                and script.ins[i + 1] == (0x0b, b'\x01') and script.field(i + 2, 0x14, 'code')):
            entries.append((i, script.const(i)))
            last = i
        elif last - i > 12:
            break
    return entries[::-1]


def check_script(build, script):
    entries = country_list(script)
    codes = [code for _, code in entries]
    check(codes == port_countries(), f'{build}: the map list is the 60 codes of src/net/countries.cpp in its order')
    check(len(codes) == 60 and codes == sorted(codes) and len(set(codes)) == 60, f'{build}: 60 distinct codes in order')
    sample = {'ar': 2, 'br': 8, 'cz': 15, 'de': 16, 'tr': 56}
    check(all(codes.index(code) + 1 == value for code, value in sample.items() if code in codes) and
          {'au', 'ca', 'fr', 'gb', 'jp', 'kr', 'us'} <= set(codes),
          f'{build}: the pixel value of a country is its 1-based list position (ar 2, br 8, cz 15, de 16, tr 56)')
    flagged = [code for i, code in entries if script.ins[i + 3][0] == 0x04]
    check(flagged == ['cn'], f'{build}: only China has no overlay mesh of its own ({flagged})')
    for code in codes:
        check(f'menu__country__name_{code}' in script.strings, f'{build}: localized name of {code}')

    reads = [i for i in range(len(script.ins) - 3)
             if script.const(i) == 'read_world_map' and script.call(i + 1) == 'pixel_read_get'
             and script.call(i + 2) == 'vec_x' and script.call(i + 3) == 'to_int']
    check(len(reads) == 2, f'{build}: the screen takes the x byte of the read_world_map pixel as the index ({len(reads)})')
    sets = [i for i in range(len(script.ins)) if script.call(i) == 'pixel_read_set']
    clamped = [i for i in sets
               if {-1.77, 1.77, -0.99, 0.99} <= {script.number(k) for k in range(max(0, i - 24), i)}]
    check(len(sets) == 3 and len(clamped) == 2,
          f'{build}: the cursor position is clamped to the 16:9 screen before each moving read')
    lookups = [i for i in range(len(script.ins) - 6)
               if script.field(i, 0x17, 'map_countries') and script.field(i + 1, 0x17, 'cursor')
               and script.field(i + 2, 0x11, 'country') and script.ins[i + 3] == (0x06, b'\x01')
               and script.ins[i + 4][0] == 0x2a and script.call(i + 5) == 'list_get']
    check(len(lookups) == 2, f'{build}: the selected entry is list_get(map_countries, index - 1) ({len(lookups)})')
    matches = [i for i in range(len(script.ins) - 3)
               if script.field(i, 0x11, 'country') and script.ins[i + 1] == (0x0b, b'\x05')
               and script.field(i + 2, 0x11, 'code') and script.ins[i + 3][0] == 0x2c]
    check(len(matches) >= 1, f'{build}: ranking entries are matched to the map by their country code')


def check_render_script(build, texts):
    reading = [t for t in texts if 'Node_Read_Pixel(' in t]
    check(len(reading) == 1 and reading[0].count('Node_Read_Pixel(') == 1,
          f'{build}: the render script has exactly one pixel read node')
    check(bool(reading) and re.search(
        r'Waitfor\(\s*"draw menu world map"\s*\)\s*Node_Read_Pixel\("read_world_map"\)\s*'
        r'Read_Pixel_Set_Source_Rendertarget\(\s*struct_node_names\.rt_ssao_material\s*\)', reading[0]) is not None,
          f'{build}: read_world_map reads the material target after the menu map is drawn')
    check(any(re.search(r'Rendertarget_Create_Rendertarget\(struct_node_names\.rt_ssao_material,\s*FMT_B4,', t)
              for t in texts), f'{build}: the material target is 8 bits a channel at render resolution')


def check_executable(build, image):
    """Node_Read_Pixel: px = (x / aspect + 1) * 0.5 * width, py = 0.5 * (1 - y) * height, 4 raw bytes back."""
    convert = [m for m in re.finditer(
        rb'\xc5\xfa\x5e\x85....\xc5\xfa\x58\x05(....)\xc5\xfa\x59\xc1\xc5\xfa\x2a\x55\xc8\xc5\xfa\x59\xc2'
        rb'\xc4\xe1\xfa\x2c\xc0\xc5\xf2\x59\x85', image[:CODE_END], re.S)]
    check(len(convert) == 1, f'{build}: one position to texel conversion ({len(convert)})')
    if len(convert) != 1:
        return None
    start = convert[0].start()
    one_at = start + 16 + struct.unpack('<i', convert[0].group(1))[0]
    half = re.search(rb'\xc5\xfa\x10\x0d(....)', image[start - 0x20:start], re.S)
    check(half is not None, f'{build}: the 0.5 factor is loaded before the conversion')
    one = struct.unpack_from('<f', image, one_at)[0]
    scale = None
    if half:
        at = start - 0x20 + half.start()
        scale = struct.unpack_from('<f', image, at + 8 + struct.unpack('<i', half.group(1))[0])[0]
    check((one, scale) == (1.0, 0.5), f'{build}: conversion constants 1.0 and 0.5 ({one}, {scale})')
    result = re.search(rb'\xc4\xe2\x79\x31\x00\x48\x8b\x45\x80\xc5\xf9\xdb\x05(....)\xc5\xf8\x5b\xc0\xc5\xf8\x29\x44'
                       rb'\xd8\x10', image[start:start + 0x180], re.S)
    check(result is not None, f'{build}: the texel bytes become the result vector without conversion')
    if result:
        at = start + result.start() + 9
        mask = struct.unpack_from('<4I', image, at + 8 + struct.unpack('<i', result.group(1))[0])
        check(mask == (255, 255, 255, 255), f'{build}: each channel is one byte')
    return one, scale


def texel(x, y, width, height, one, scale):
    return int((x / (width / height) + one) * scale * width), int(scale * (one - y) * height)


def check_coordinates(build, one, scale):
    sizes = [(1280, 720), (1920, 1080), (2560, 1440), (3840, 2160), (2560, 1080), (3440, 1440), (5120, 1440)]
    points = [(0.0, 0.0), (-0.9, 0.9), (0.9, -0.9), (0.25, -0.4), (-0.5, 0.125)]
    for width, height in sizes:
        aspect = width / height
        for u, v in points:
            px, py = texel(u * aspect, v, width, height, one, scale)
            check(abs(px / width - (u + 1) / 2) <= 1 / width and abs(py / height - (1 - v) / 2) <= 1 / height,
                  f'{build}: {width}x{height} reads the same relative spot ({u}, {v}) -> {px},{py}')
        px, py = texel(min(1.77, aspect), -0.99, width, height, one, scale)
        check(0 <= px <= width and 0 <= py < height, f'{build}: {width}x{height} clamped cursor stays on the target')


def check_port():
    rasterizer = (ROOT / 'gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp').read_text(encoding='utf8')
    body = rasterizer[rasterizer.index('void Rasterizer::CopyBuffer('):]
    body = body[:body.index('\n}\n')]
    check('texture_cache.ReadTargetTexel(dst, src)' in body and
          body.index('ReadTargetTexel') < body.index('std::memcpy'),
          'port: a texel read is served from the render target before the guest memory shortcut')
    cache = (ROOT / 'gpu/shadps4/video_core/texture_cache/texture_cache.cpp').read_text(encoding='utf8')
    for text in ('LocateTexel(DescribeTexelSurface(image.info), offset)', '.imageExtent = {1, 1, 1}', 'TryWriteBacking',
                 'GPU: render target texel read', 'not read from its image'):
        check(text in cache, f'port: texel readback uses {text}')


def main():
    check_port()
    seen = 0
    for build, script_at in BUILDS.items():
        folder = ROOT / 'game' / 'prepared' / build
        if not (folder / 'stream.dat').exists() or not (folder / 'eboot.bin').exists():
            print('skipped (not prepared):', build)
            continue
        seen += 1
        with (folder / 'stream.dat').open('rb') as stream:
            check_script(build, Script(block(stream, script_at)))
            check_render_script(build, [d.decode('latin1') for d in script_blocks(stream)])
        image = bytes(prepare_image.map_eboot(read_module(folder / 'eboot.bin'))[0])
        constants = check_executable(build, image)
        if constants:
            check_coordinates(build, *constants)
    check(seen > 0, 'at least one build is prepared')
    print(f'country map: {checked} checks, {failures} failed')
    return 1 if failures else 0


sys.exit(main())
