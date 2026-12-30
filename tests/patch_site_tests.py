"""Checks every guest patch site of every supported build against its prepared executable and stream.dat: the
resolution, frame rate, Skip Intro, Exit Game, menu button and Issue5Diag stepper sites, and the stream.dat blocks the Exit Game bytecode
and the Xbox prompts rewrite. No two sites of one build may overlap.

A build whose prepared folder is missing fails unless --allow-missing-data is passed.
Usage: python tests/patch_site_tests.py [--require-data|--allow-missing-data]
"""
from pathlib import Path
import re
import struct
import sys
import zlib

ROOT = Path(__file__).resolve().parent.parent
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / 'scripts'))
import feature_parity  # noqa: E402
import prepare_image  # noqa: E402
from ps4_module import read_module  # noqa: E402

failures = []
ALLOW_MISSING_DATA = '--allow-missing-data' in sys.argv
HEAP_LITERALS = (0x3bb, 0x47b)  # the startup functions that set the three GPU heap sizes, in every build
WAS_PRESSED = bytes.fromhex('554889e541565348 89fb4189f6488b03ff5028 84c074 0f4889df4489f6 e8'.replace(' ', ''))
WAS_PRESSED_TAIL = bytes.fromhex('3401eb0231c05b415e5dc3')
UPDATE = bytes.fromhex('554889e54156534889fb8b7b1085ff78') + b'\0' + bytes.fromhex('c5fc104318c5fc104b38c5fc105358c5fc105b70')
DISPATCH = bytes.fromhex('89f083fe0f7603 31c0c3488d0d'.replace(' ', ''))
CROSS_NOW = bytes.fromhex('8a47192440c0e806c3')
CROSS_BEFORE = bytes.fromhex('8a87910000002440c0e806c3')
CROSS = 13


def check(condition, text):
    if not condition:
        failures.append(text)


def sites(source, name):
    body = re.search(rf'{name}\[\] = \{{(.*?)\n\}};', source, re.S).group(1)
    found = []
    for offset, length, opcode, value, height, budget in re.findall(
            r'\{(0x[0-9a-f]+), (\d+), \{([^}]*)\}, (\w+), (\d), (\d)\}', body):
        found.append((int(offset, 16), int(length), bytes(int(b, 16) for b in opcode.split(',')), int(value, 0), int(height),
                      int(budget)))
    return found


def frame_rate(source, name):
    match = re.search(rf'{name} = \{{(0x[0-9a-f]+), \{{([^}}]*)\}}, \{{([^}}]*)\}}, (0x[0-9a-f]+)\}};', source)
    to_bytes = lambda text: bytes(int(b, 16) for b in text.split(','))
    return int(match.group(1), 16), to_bytes(match.group(2)), to_bytes(match.group(3)), int(match.group(4), 16)


def skip_intro_site(source, build):
    match = re.search(r'\{"' + build + r'", (0x[0-9a-f]+), (0x[0-9a-f]+), (0x[0-9a-f]+), (0x[0-9a-f]+)\}', source)
    return tuple(int(group, 16) for group in match.groups()) if match else None


def count_pattern(image, prefix, tail, gap):
    return [m.start() for m in re.finditer(re.escape(prefix) + b'.' * gap + re.escape(tail), bytes(image), re.S)]


def dword(image, at):
    return int.from_bytes(image[at:at + 4], 'little', signed=True)


def cross_entry(image, function):
    if bytes(image[function:function + len(DISPATCH)]) != DISPATCH:
        return -1
    table = function + 17 + dword(image, function + 13)
    return table + dword(image, table + CROSS * 4)


def check_skip_intro(label, image, relocs, skip_source, build, spans):
    site = skip_intro_site(skip_source, build)
    check(site is not None, f'{label}: no Skip Intro site')
    if not site:
        return
    is_down, was_pressed, update, slot = site
    check(bytes(image[was_pressed:was_pressed + len(WAS_PRESSED)]) == WAS_PRESSED, f'{label}: wasPressed differs')
    check(bytes(image[was_pressed + 34:was_pressed + 34 + len(WAS_PRESSED_TAIL)]) == WAS_PRESSED_TAIL,
          f'{label}: wasPressed tail differs')
    helper = was_pressed + 34 + dword(image, was_pressed + 30)
    entry = cross_entry(image, helper)
    check(bytes(image[entry:entry + len(CROSS_BEFORE)]) == CROSS_BEFORE, f'{label}: previous-state Cross test differs')
    entry = cross_entry(image, is_down)
    check(bytes(image[entry:entry + len(CROSS_NOW)]) == CROSS_NOW, f'{label}: isDown Cross test differs')
    slots = {target: value for target, kind, value, addend in relocs if kind == 0}
    check(slots.get(slot) == is_down and slots.get(slot + 0x10) == was_pressed, f'{label}: isDown is not the vtable slot')
    mask = bytes(image[update:update + len(UPDATE)])
    check(mask[:16] == UPDATE[:16] and mask[17:] == UPDATE[17:], f'{label}: update differs')
    whole = bytes(image)
    check(len(count_pattern(image, WAS_PRESSED, WAS_PRESSED_TAIL, 4)) == 1, f'{label}: wasPressed is not unique')
    check(len(re.findall(re.escape(UPDATE[:16]) + b'.' + re.escape(UPDATE[17:]), whole, re.S)) == 1,
          f'{label}: update is not unique')
    spans.append((is_down, is_down + 5))
    spans.append((update, update + 10))


# The game's own frame timing, never patched. The Frame rate setting is presentation only because every build runs at
# least one fixed simulation step per frame and paces its frames by waiting for each flip, which completes on the guest
# vblank (tests/frame_pacing_tests.cpp models it). Entries: stepper, frame update, flip rate, end of frame, SetFps(59.94).
TIMING = {
    'CUSA00062-1.00': (0xf1b90, 0xf20e0, 0x1fbc20, 0x1fb700, 0x1402f4f),
    'CUSA00062-1.06': (0xf48f0, 0xf4e40, 0x1fecd0, 0x1fe7b0, 0x140996f),
    'CUSA04430-1.00': (0xf2750, 0xf2ca0, 0x1fc830, 0x1fc310, 0x140518f),
}
# (entry index, offset, bytes with ?? for relocated operands)
TIMING_SHAPES = (
    # stop catching up after a step slower than real time or after 1 + max frame skip steps
    (0, 0x139, 'c5f82e4594448b7d88488b9d70ffffff0f96c0443bad7cffffff0f9cc184c8750341b701c5fa10459041ffc5'),
    # advance the step clock and step again while the wall-clock lag is a whole step or more
    (0, 0x1c5, 'c5fa1045944889dfc5fa114594e8????????c5fa104590c5fa104d944531f6c5fa5cc1c5f82ec10f83????????'),
    # the stepper gets the measured delta, 1 / fps, 8 / fps and the max frame skip
    (1, 0x58, '488b7b08c5fa1043204c8b7b18c5fa104f0c488b07c5fa1145c4c5fa114dbcc5f2590d????????c5fa114dc0ff5040'
              'c5fa1045c4c5fa104dbcc5fa105dc04c89ff89c6e8????????'),
    # the render update: a fixed delta with sasquatch__fixed_render_frame_rate, else the measured one
    (1, 0xb4, '803d????????004c8b30498b064c8b7810740ac5fa1005????????eb19488b7b08c5fa104320488b07c5fa1145c0ff5038'
              'c5fa5945c04c89f741ffd7'),
    # flip rate = clamp(round(1 / (fps * vblank period)) - 1, 0, 2)
    (2, 0, '554889e553504889fbc5fa100d????????c5fa594340c5f25ec0e8????????c5fa2cc031c9be02000000ffc80f48c183f803'
           '0f4cf08973448b7b084883c4085b5de9????????'),
    # submit and flip, then wait for the flip
    (3, 0, '554889e553504889fbe8????????48837b7800742d8b4344ffc0c5fa2ac0c5fa594340c5f82e83f80000007615be009f2400'
           '4889dfe8????????c5fa1183f8000000'),
)


def masked(text):
    return re.compile(b''.join(b'.' if text[i:i + 2] == '??' else re.escape(bytes.fromhex(text[i:i + 2]))
                               for i in range(0, len(text), 2)), re.S)


def f32(image, at):
    return struct.unpack_from('<f', image, at)[0]


def check_timing(label, image, build, set_fps_binding):
    entries = TIMING.get(build)
    check(entries is not None, f'{label}: no timing entries')
    if not entries:
        return
    stepper, tick, _, _, set_fps = entries
    code = bytes(image[:0x1e90000])
    for index, offset, shape in TIMING_SHAPES:
        at = entries[index] + offset
        hits = [m.start() for m in masked(shape).finditer(code)]
        check(hits == [at], f'{label}: timing shape at {at:#x} differs or is not unique ({[hex(h) for h in hits]})')
    stepper_call = tick + 0x58 + 0x43
    check(rip(image, stepper_call + 1) == stepper, f'{label}: the frame update does not call the stepper')
    check(f32(image, rip(image, tick + 0x58 + 0x23)) == 8.0, f'{label}: the delta clamp is not 8 steps')
    check(abs(f32(image, rip(image, tick + 0xb4 + 0x17)) - 1 / 30) < 1e-7, f'{label}: the fixed render delta is not 1/30')
    check(bytes(image[set_fps:set_fps + 3]) == b'\x48\x8d\x05' and bytes(image[set_fps + 7:set_fps + 11]) ==
          bytes.fromhex('c5fa1005'), f'{label}: SetFps(59.94) differs')
    check(abs(f32(image, rip(image, set_fps + 11)) - 59.94) < 1e-4, f'{label}: the startup rate is not 59.94')
    check(rip(image, set_fps + 3) == rip(image, set_fps_binding + 0x3f),
          f'{label}: startup SetFps and engine_set_fps use different engines')


# ALN-M6M8EG: 30 FPS replaces the binding's first 11 bytes with mov eax, 29.97f; vmovd xmm0, eax; jmp to the SetFps tail
# call, so every script call sets 29.97. The whole binding must be the shape launcher/frame_rate.c checks.
ORIGINAL_ENTRY_BYTES = 11
SET_FPS_TAIL = 0x3c
STARTUP_SET_FPS_BYTES = 24


def frame_rate_shape(name):
    frame_rate_c = (ROOT / 'launcher' / 'frame_rate.c').read_text(encoding='utf-8')
    return ''.join(re.findall(r'"([0-9a-f?]+)"', frame_rate_c.split(f'{name}[] =')[1].split(';')[0]))


def check_set_fps_shape(label, image, binding):
    shape = frame_rate_shape('aln_engine_set_fps_shape')
    check(len(shape) == 2 * 0x4f, f'{label}: the binding shape is not 0x4f bytes')
    check(masked(shape).fullmatch(bytes(image[binding:binding + len(shape) // 2])) is not None,
          f'{label}: engine_set_fps at {binding:#x} is not the shape the 30 FPS entry needs')
    tail = binding + SET_FPS_TAIL
    check(bytes(image[tail:tail + 3]) == bytes.fromhex('488d05') and
          bytes(image[tail + 7:tail + 19]) == bytes.fromhex('488b38488b07488b4018ffe0'),
          f'{label}: the binding does not tail-call SetFps at +0x3c')
    check(struct.pack('<f', 29.97) == bytes.fromhex('8fc2ef41'), 'the 30 FPS entry constant is not the scripts\' 29.97')


# 30 FPS also rewrites the native startup SetFps(59.94), which runs before any script, to load 29.97 into the same engine.
def check_startup_set_fps(label, image, build, binding, startup):
    check(startup == TIMING[build][4], f'{label}: the profile startup call {startup:#x} is not the timing table one')
    shape = frame_rate_shape('aln_startup_set_fps_shape')
    check(len(shape) == 2 * STARTUP_SET_FPS_BYTES, f'{label}: the startup shape is not {STARTUP_SET_FPS_BYTES} bytes')
    code = bytes(image[:0x1e90000])
    engine = rip(image, binding + SET_FPS_TAIL + 3)
    hits = [m.start() for m in masked(shape).finditer(code) if rip(image, m.start() + 3) == engine]
    check(hits == [startup], f'{label}: the startup SetFps of the binding engine is not unique at {startup:#x} ({hits})')
    check(abs(f32(image, rip(image, startup + 11)) - 59.94) < 1e-4, f'{label}: the startup call does not load 59.94')


# ALN-AWMHBY: the frame update's timing object (its [rbx+8]) starts with max frame skip 4; SetFps stores 1 / fps and
# tail-calls the display rate; the frame update reads max frame skip through slot 0x40, engine_set_max_frame_skip
# writes it through slot 0x48 (negative values become 0).
ENGINE_TIMING_CTOR = masked('488d15????????488d0d????????bf28000000' '4883c210' '488901' '488910'
                            'c74008' '00008000' 'c7400c' '0000807e' 'c74010' '00008000' 'c74014' '0000807e'
                            'c74018' '0000803f' 'c7401c' '????????' '48894308')
ENGINE_SET_FPS = masked('c5fa100d????????c5fa114708c5f25ec8c5fa114f0c488b07488b4028ffe0')
ENGINE_GET_MAX_SKIP = bytes.fromhex('8b471cc3')
ENGINE_SET_MAX_SKIP = bytes.fromhex('31c085f60f49c689471cc3')
MAX_SKIP_BINDING = masked('488b4728488b304889f048c1e8394883f8037513488d05????????488b38488b07488b4048ffe0')
STARTUP_SET_FPS_CALL = bytes.fromhex('488b38488b07ff5018')


def check_engine_timing(label, image, build, set_fps_binding):
    code = bytes(image[:0x1e90000])
    ctors = [m.start() for m in ENGINE_TIMING_CTOR.finditer(code)]
    check(len(ctors) == 1, f'{label}: the timing object constructor is not unique ({[hex(c) for c in ctors]})')
    if len(ctors) != 1:
        return
    ctor = ctors[0]
    engine = rip(image, ctor + 10)
    check(engine == rip(image, set_fps_binding + 0x3f), f'{label}: engine_set_fps addresses another timing object')
    check(struct.unpack_from('<i', image, ctor + 0x43)[0] == 4, f'{label}: the default max frame skip is not 4')
    vtable = rip(image, ctor + 3) + 0x10
    slot = lambda n: struct.unpack_from('<Q', image, vtable + n)[0]
    set_fps = slot(0x18)
    check(ENGINE_SET_FPS.fullmatch(code[set_fps:set_fps + 31]) is not None and f32(image, rip(image, set_fps + 4)) == 1.0,
          f'{label}: SetFps no longer stores 1 / fps and sets the display rate')
    check(code[slot(0x40):slot(0x40) + 4] == ENGINE_GET_MAX_SKIP, f'{label}: slot 0x40 is not the max frame skip getter')
    check(code[slot(0x48):slot(0x48) + 11] == ENGINE_SET_MAX_SKIP, f'{label}: slot 0x48 is not the max frame skip setter')
    startup = TIMING[build][4]
    check(code[startup + 15:startup + 24] == STARTUP_SET_FPS_CALL, f'{label}: the startup rate is not set through SetFps')
    binding = [at for at, name in registered_natives(image).items() if name == 'engine_set_max_frame_skip']
    check(len(binding) == 1 and MAX_SKIP_BINDING.fullmatch(code[binding[0]:binding[0] + 39]) is not None and
          rip(image, binding[0] + 0x17) == engine, f'{label}: engine_set_max_frame_skip does not set this object\'s slot 0x48')


# The scripts' rate changes, in code order: (rate, followed by engine_set_max_frame_skip(0)). Mission start and the main
# menu's accepted invitation ask 29.97; startup, the front end and loading ask 59.94.
SCRIPT_RATES = [(29.97, True), (29.97, False), (59.94, True), (59.94, True), (59.94, True)]


def check_script_timing(label, code):
    u32 = lambda at: struct.unpack_from('<I', code, at)[0]
    strings_at, string_count = u32(0x20) + 4, u32(0x24)
    text = lambda index: code[u32(strings_at + 8 * index):code.index(b'\0', u32(strings_at + 8 * index))]
    imports_at = u32(0x0c)
    names = {text(struct.unpack_from('<H', code, imports_at + 4 * i)[0]): i for i in range(u32(0x10))}
    check(string_count > 0 and b'engine_set_fps' in names and b'engine_set_max_frame_skip' in names,
          f'{label}: the scripts do not import the frame rate natives')
    fps_native, skip_native = names.get(b'engine_set_fps'), names.get(b'engine_set_max_frame_skip')
    base, size = u32(0x14), u32(0x18)
    body, lengths = code[base:base + size], script_lengths()
    pcs, pc = [], 0
    while pc < size and lengths[body[pc]]:
        pcs.append(pc)
        pc += lengths[body[pc]]
    calls = lambda native: [k for k, at in enumerate(pcs) if body[at] == 0x1f and
                            struct.unpack_from('<H', body, at + 1)[0] == native]
    rates = []
    for k in calls(fps_native):
        before, after = pcs[k - 1], pcs[k + 1:k + 3]
        rate = struct.unpack_from('<f', body, before + 1)[0] if body[before] == 0x05 else None
        skip = (len(after) == 2 and body[after[0]:after[0] + 2] == b'\x06\x00' and body[after[1]] == 0x1f and
                struct.unpack_from('<H', body, after[1] + 1)[0] == skip_native)
        rates.append((round(rate, 2) if rate is not None else None, skip))
    check(rates == SCRIPT_RATES, f'{label}: the scripts\' rate changes are {rates}')
    check(len(calls(skip_native)) == sum(skip for _, skip in SCRIPT_RATES),
          f'{label}: engine_set_max_frame_skip is called outside a rate change')


# Issue #5 Issue5Diag (src/stepper_diag.c): the stepper's per-frame steps (+4) and skips (+8), read where the frame
# update stores the stepper's milliseconds; the game's own debug text names them "upd" and "skip".
STEPPER_DIAG = (ROOT / 'src' / 'stepper_diag.c').read_text(encoding='utf-8')
STEPPER_HUD = b'FPS: %5.2f (min: %5.2f, max: %5.2f, upd: %d, skip: %d)\0'


def stepper_pattern(name):
    body = re.search(rf'const char {name}\[\] =\s*((?:"[0-9a-f?]+"\s*)+);', STEPPER_DIAG).group(1)
    return masked(''.join(re.findall(r'"([0-9a-f?]+)"', body)))


def stepper_sites():
    return {build: tuple(int(v, 16) for v in values) for build, *values in
            re.findall(r'\{"(CUSA\d+-\d\.\d\d)", (0x[0-9a-f]+), (0x[0-9a-f]+), (0x[0-9a-f]+)\}', STEPPER_DIAG)}


def check_stepper_diag(label, image, build, spans):
    sites = stepper_sites()
    check(set(sites) == set(TIMING), f'{label}: Issue5Diag sites are not the supported builds')
    site = sites.get(build)
    check(site is not None, f'{label}: no Issue5Diag site')
    if not site:
        return
    frame_update, stepper, state = site
    check((stepper, frame_update) == TIMING[build][:2], f'{label}: Issue5Diag stepper is not the timing table\'s')
    code = bytes(image[:0x1e90000])
    frame_pattern, stepper_code = stepper_pattern('stepper_diag_frame_update_pattern'), stepper_pattern(
        'stepper_diag_stepper_pattern')
    check([m.start() for m in frame_pattern.finditer(code)] == [frame_update],
          f'{label}: the Issue5Diag frame update fingerprint is not unique at {frame_update:#x}')
    check([m.start() for m in stepper_code.finditer(code)] == [stepper],
          f'{label}: the Issue5Diag stepper fingerprint is not unique at {stepper:#x}')
    for other, (other_update, other_stepper, _) in sites.items():
        if other != build:
            check(not frame_pattern.match(code, other_update) and not stepper_code.match(code, other_stepper),
                  f'{label}: {other}\'s Issue5Diag offsets match this build')
    check(rip(image, frame_update + 0x9b + 1) == stepper, f'{label}: Issue5Diag frame update does not call the stepper')
    # ALN-M6M8EG step recovery: esi is the max frame skip there, and [rbx+0x28] the time the frame's delta was taken at.
    check(bytes(image[frame_update + 0x4b:frame_update + 0x53]) == bytes.fromhex('488b45d048894328') and
          bytes(image[frame_update + 0x84:frame_update + 0xa0]).startswith(bytes.fromhex('ff5040')) and
          bytes(image[frame_update + 0x96:frame_update + 0x9c]) == bytes.fromhex('4c89ff89c6e8'),
          f'{label}: the stepper call does not take the max frame skip in esi')
    spans.append((frame_update + 0x9b, frame_update + 0xa0))
    hook = frame_update + 0x107
    check(image[hook] == 0xe8 and bytes(image[hook - 13:hook - 9]) == bytes.fromhex('c5fa5905') and
          f32(image, rip(image, hook - 9)) == 1000.0 and bytes(image[hook + 5:hook + 14]) == bytes.fromhex('c5fa1045c4c5fa1100'),
          f'{label}: the Issue5Diag hook is not where the stepper milliseconds are stored')
    accessor = rip(image, stepper + 0x243 + 1)
    check(stepper_pattern('stepper_diag_state_accessor_pattern').match(code, accessor) is not None,
          f'{label}: the stepper state accessor differs')
    check(rip(image, accessor + 0x40 + 3) == state, f'{label}: the stepper state is not at {state:#x}')
    check(rip(image, stepper + 0x253 + 1) == accessor, f'{label}: the skip setter takes another object')
    check(bytes(image[stepper + 0x248:stepper + 0x24e]) == bytes.fromhex('4889c74489ee') and
          bytes(image[stepper + 0x258:stepper + 0x25e]) == bytes.fromhex('4889c74489e6'),
          f'{label}: the setters do not take r13d (steps) and r12d (skips)')
    setters = (rip(image, stepper + 0x24e + 1), rip(image, stepper + 0x25e + 1))
    check(bytes(image[setters[0]:setters[0] + 4]) == bytes.fromhex('897704c3') and
          bytes(image[setters[1]:setters[1] + 4]) == bytes.fromhex('897708c3'), f'{label}: the stepper setters differ')
    getters = (setters[0] - 0x10, setters[1] - 0x10)
    check(bytes(image[getters[0]:getters[0] + 4]) == bytes.fromhex('8b4704c3') and
          bytes(image[getters[1]:getters[1] + 4]) == bytes.fromhex('8b4708c3'), f'{label}: the stepper getters differ')
    hud = re.compile(bytes.fromhex('e8') + b'(....)' + bytes.fromhex('4c89f74189c5e8') + b'(....).{24}' +
                     bytes.fromhex('4c8da5') + b'....' + bytes.fromhex('89c1488d35') + b'(....)' +
                     bytes.fromhex('b0034489ea'), re.S)
    named = [m for m in hud.finditer(code) if m.start() + 5 + struct.unpack('<i', m.group(1))[0] == getters[0] and
             m.start() + 11 + 5 + struct.unpack('<i', m.group(2))[0] == getters[1] and
             bytes(image[rip(image, m.start(3)):rip(image, m.start(3)) + len(STEPPER_HUD)]) == STEPPER_HUD]
    check(len(named) == 1, f'{label}: the debug text does not pass +4 as upd and +8 as skip ({len(named)} readers)')
    check(state + 12 <= len(image), f'{label}: the stepper state is outside the image')
    spans.append((hook, hook + 5))


EXIT_APP = re.compile(rb'\x48\x8d\x05....\x48\x8b\x38\x48\x8b\x07\xff\x60\x28', re.S)
TEXT_COPY = bytes.fromhex('4c8d65c8488d73204d8dbeb00000008b43104c89e7488d540320e8')
BOX_NEW_TEXT = bytes.fromhex('488d9dd8feffff4889dfe8')
BOX_OFFSET_STORE = bytes.fromhex('4189475c41894f6041c6474801')
LANGUAGE_NAME = re.compile(rb'\x48\x63\x05....\x48\x8d\x0d....\x48\xc1\xe0\x04\x48\x8d\x7c\x08\x08\xe9', re.S)
DISPLAY_DEFAULTS = bytes.fromhex('48c70700000040' '48c7470800000008' '48c7471000000020')
REGISTER_NATIVE = re.compile(rb'\x48\x8d\x35(....)\x48\x8d\x0d(....)\x48\x89\xda\xe8', re.S)


def rip(image, operand):
    return operand + 4 + dword(image, operand)


def table_row(source, build, count):
    match = re.search(r'\{"' + re.escape(build) + r'",\s*' + r',\s*'.join([r'(0x[0-9a-f]+)u?'] * count) + r'\}', source)
    return tuple(int(group, 16) for group in match.groups()) if match else None


_REGISTERED = {}


def registered_natives(image):
    """function -> registered name, for every `lea rsi, fn; lea rcx, name; mov rdx, rbx; call` in the code. The image is
    copied once and the result kept: copying it for every match took minutes."""
    if id(image) in _REGISTERED and _REGISTERED[id(image)][0] is image:
        return _REGISTERED[id(image)][1]
    data = bytes(image)
    found = {}
    for match in REGISTER_NATIVE.finditer(data, 0, 0x1ea0000):
        at = match.start()
        name = rip(data, at + 10)
        end = data.find(b'\0', name, name + 128)
        if end > 0:
            found[rip(data, at + 3)] = data[name:end].decode('latin-1')
    _REGISTERED[id(image)] = (image, found)
    return found


SCRIPT_DISPATCH = re.compile(rb'\x4d\x89\xf3\x41\x0f\xb6\x1b\x4d\x8d\x73\x01\x48\x83\xfb\x74\x0f\x87....\x48\x8d\x05(....)'
                             rb'\x41\xbc\xff\xff\xff\xff\x48\x89\xc1\x48\x63\x04\x99\x48\x01\xc8\xff\xe0', re.S)
SCRIPT_TRAP_HANDLER = bytes.fromhex('498b82980000004c89d3488b')
SCRIPT_FRAME_HANDLERS = {0x08: bytes.fromhex('498b8a98000000410fb74301488bb530fcffff'),
                         0x17: bytes.fromhex('4963829000000048b9ffffffffffffff00418b7b0131f6498b84c28000000048'
                                             '21c84c8b4010488b4018')}
SCRIPT_TRAP = 0x44
SCRIPT_SITE_COUNTS = {'HEALTH_FLOOR': 4, 'RUSH_KEEP': 4, 'MAGAZINE_KEEP': 4, 'MOVE_SPEED': 1, 'COOLDOWN_GRENADE': 1,
                      'COOLDOWN_ABILITY': 1, 'LEVEL_CHECK': 1, 'XP_TICK': 1, 'POINTS_PLAYER': 1, 'POINTS_MENU': 1,
                      'DAMAGE_SCALE': 27, 'NOCLIP_TOGGLE': 2, 'NOCLIP_PLACE': 1, 'NOCLIP_GROUND': 1, 'NOCLIP_ENTRY': 1, 'NOCLIP_RESUME': 1, 'NOCLIP_STEP': 3,
                      'STEALTH': 1, 'AIM_PLAYER': 1}
# Free movement's own fall_through branch exists in 1.06 and KR only (EU 1.00 just returns after the placement).
NOCLIP_FALL_BUILDS = ('CUSA00062-1.06', 'CUSA04430-1.00')
# The player stealth update's `_stealth.invisible` store and the instruction that follows it.
STEALTH_STORE = bytes.fromhex('110784c7be06002f00010b03145fb35156')
STEALTH_AFTER = bytes.fromhex('0b02112781b856')
# ALN-NOCLIP: the player's `wallhack` handler: `op18 debug_events; op10 player_toggle_wallhack` before each toggle branch,
# `add; setv wallhack_marker_pos` for the marker store, `pick 0; getf hit` before the ground probe's branch.
NOCLIP_TOGGLE_TEST = bytes.fromhex('18d6a5fedd1060107168')
NOCLIP_MARKER_STORE = bytes.fromhex('22197d4c199c')
NOCLIP_GROUND_HIT = bytes.fromhex('0b00114e5e3542')
NOCLIP_ENTRY_TEST = bytes.fromhex('171f66beeb042c')
LAYER_FIELD = 0x2fe1a0d2
PLACEMENT_SETTERS = ('havok_behavior_character_set_mtx', 'scene_set_transform', 'rigidbody_set_transform')
WALLHACK = 0xebbe661f
# The game's own XP multiplier, `_money.pocket_multiplier`: the write that grows it from XP, the HUD's store of the
# displayed number, the HUD helper that reads the field, and the player property defaults (money_use_pocket false,
# money_multiplier_max 5.0) that make the one-step increment valid.
NATIVE_XP = {
    'CUSA00062-1.00': {'grow': 0x1924d4, 'hud': 0x2805d8, 'helper': 0x2800df, 'use_pocket': 0x5a501b, 'cap': 0x5a5080},
    'CUSA00062-1.06': {'grow': 0x1d026a, 'hud': 0x2891cc, 'helper': 0x288c52, 'use_pocket': 0x41056d, 'cap': 0x4105d2},
    'CUSA04430-1.00': {'grow': 0x19d0b6, 'hud': 0x288829, 'helper': 0x288330, 'use_pocket': 0x5b2f5b, 'cap': 0x5b2fc0},
}
POCKET_MULTIPLIER, HUD_MULTIPLIER, MONEY_USE_POCKET, MONEY_MULTIPLIER_MAX = 0x2cdfb381, 0x21003b84, 0xf4f4ad02, 0x90258bb6
# The VM's equality (called by the `eq` opcode handler at +0x44): heap strings (type 0x1c) by the name hash at +0x14,
# then by the text at +0x20. Names are such strings, so the cheat handler must compare them this way.
SCRIPT_STRING_EQUAL = bytes.fromhex('8b4e1485c9740b8b571485d2740439ca753c4883c7204883c620')


def script_tables():
    """build -> (dispatch, table, trap handler, code base, code size, player constant, [(action, offset, opcode, before, window)])"""
    source = (ROOT / 'src' / 'script_hook.cpp').read_text(encoding='utf-8')
    arrays = {}
    for name, body in re.findall(r'constexpr ScriptSite (\w+)\[\] = \{(.*?)\n\};', source, re.S):
        arrays[name] = [(a, int(o, 16), int(op, 16), int(b), w) for a, o, op, b, w in
                        re.findall(r'\{SCRIPT_ACTION_(\w+), (0x[0-9a-f]+)u, (0x[0-9a-f]+), (\d+), "([0-9a-f]+)"\}', body)]
    builds = {}
    for row in re.findall(r'\{"(CUSA\d+-\d\.\d+)", (0x[0-9a-f]+)u, (0x[0-9a-f]+)u, (0x[0-9a-f]+)u, (0x[0-9a-f]+)u, '
                          r'(0x[0-9a-f]+)u, (\d+), (\w+), ', source):
        build, *numbers, sites = row
        builds[build] = tuple(int(x, 0) for x in numbers) + (arrays.get(sites, []),)
    return builds


def check_script_interpreter(label, image, build, spans):
    """The Stated interpreter the cheat traps rely on: its dispatch, opcode table, the trap opcode's handler and frame."""
    row = script_tables().get(build)
    check(row is not None, f'{label}: no script hook row')
    if not row:
        return
    dispatch, table, handler = row[:3]
    code = bytes(image[:0x1e90000])
    found = [m.start() for m in SCRIPT_DISPATCH.finditer(code)]
    check(found == [dispatch], f'{label}: the script dispatch is not the single one at {dispatch:#x}')
    check(dispatch + 0x1c + dword(image, dispatch + 0x18) == table, f'{label}: the opcode table moved')
    target = lambda op: table + dword(image, table + 4 * op)
    check(target(SCRIPT_TRAP) == handler and bytes(image[handler:handler + 12]) == SCRIPT_TRAP_HANDLER,
          f'{label}: the trap opcode handler differs')
    for op, pattern in SCRIPT_FRAME_HANDLERS.items():
        check(bytes(image[target(op):target(op) + len(pattern)]) == pattern, f'{label}: opcode {op:#x} handler differs')
    spans.append((table + 4 * SCRIPT_TRAP, table + 4 * SCRIPT_TRAP + 4))
    equal_call = target(0x2c) + 0x44
    check(image[equal_call] == 0xe8, f'{label}: the eq handler does not call the VM equality')
    equal = equal_call + 5 + struct.unpack_from('<i', image, equal_call + 1)[0]
    check(bytes(image[equal:equal + 0x400]).find(SCRIPT_STRING_EQUAL) > 0,
          f'{label}: the VM equality no longer compares heap strings by hash and text')
    check_script_resolver(label, image, build, table)
    check_body_native(label, image, build)
    check_script_loader(label, image)


# The game's script loader pass: `movzbl (%r12),%esi; lea 1(%r12),%rdx; cmp $0x3f,%rsi; ja; movslq (%rcx,%rsi,4),%rsi;
# add %rcx,%rsi; jmp *%rsi`, its 64-entry jump table loaded by the `lea rcx` before it.
SCRIPT_LOADER_LOOP = re.compile(rb'\x41\x0f\xb6\x34\x24\x49\x8d\x54\x24\x01\x48\x83\xfe\x3f\x77.\x48\x63\x34\xb1\x48\x01'
                                rb'\xce\xff\xe6', re.S)
SCRIPT_LOADER_REWRITE = bytes.fromhex('41883424' '41c644240147' '41c644240247')


def check_script_loader(label, image):
    """ALN-NOCLIP: the loader's instruction lengths and native-call rewrite are the ones src/script_hook.cpp walks with."""
    source = (ROOT / 'src' / 'script_hook.cpp').read_text(encoding='utf-8')
    body = re.search(r'kLoaderLengths\[0x40\] = \{([0-9,\s]+)\};', source)
    check(body is not None, f'{label}: no loader length table in the source')
    if not body:
        return
    expected = [int(x) for x in re.findall(r'\d+', body.group(1))]
    whole = bytes(image)
    loops = [m.start() for m in SCRIPT_LOADER_LOOP.finditer(whole[:0x1ea0000])]
    check(len(loops) == 1, f'{label}: script loader loop found {len(loops)} times')
    if len(loops) != 1:
        return
    lea = whole.rfind(bytes.fromhex('488d0d'), loops[0] - 0x40, loops[0])
    table = lea + 7 + struct.unpack_from('<i', whole, lea + 3)[0]
    lengths, calls = [], []
    for op in range(0x40):
        target = table + struct.unpack_from('<i', whole, table + 4 * op)[0]
        if whole[target:target + 3] == bytes.fromhex('4983c4'):
            lengths.append(whole[target + 3])
        elif whole[target:target + 6] == bytes.fromhex('490fbf742401'):
            lengths.append(3)
            calls.append(op)
        else:
            lengths.append(1)
    check(lengths == expected, f'{label}: the script loader lengths differ from the source')
    check(calls == [0x1f], f'{label}: the script loader rewrites opcodes {calls}')
    check(whole.find(SCRIPT_LOADER_REWRITE, loops[0] - 0x60, loops[0]) > 0,
          f'{label}: the script loader no longer rewrites intrinsic calls in place')


def build_rows(source):
    """The kBuilds table only: the site tables before it start their rows with the same build names."""
    return source[source.index('ScriptBuild kBuilds[]'):]


def check_body_native(label, image, build):
    """ALN-NOCLIP: rigidbody_set_transform, whose stored placement request No Clip's snapshot reads (read only)."""
    source = (ROOT / 'src' / 'script_hook.cpp').read_text(encoding='utf-8')
    row = re.search(r'\{"' + re.escape(build) + r'",.*?u, \d+, \d+, (0x[0-9a-f]+)u\}', build_rows(source), re.S)
    body = re.search(r'kTransformNativePattern\[\] =((?:\s*"[0-9a-f?]+")+);', source)
    check(row and body, f'{label}: no body native row or pattern')
    if not (row and body):
        return
    native = int(row.group(1), 16)
    pattern = ''.join(re.findall(r'"([0-9a-f?]+)"', body.group(1)))
    whole = bytes(image)
    check(all(pattern[2 * i] == '?' or int(pattern[2 * i:2 * i + 2], 16) == whole[native + i] for i in range(len(pattern) // 2)),
          f'{label}: rigidbody_set_transform differs at {native:#x}')
    check(registered_natives(image).get(native) == 'rigidbody_set_transform', f'{label}: {native:#x} is not the native')
    expression = re.compile(b''.join(b'.' if pattern[2 * i] == '?' else re.escape(bytes([int(pattern[2 * i:2 * i + 2], 16)]))
                                     for i in range(len(pattern) // 2)), re.S)
    check([m.start() for m in expression.finditer(whole[:0x1ea0000])] == [native], f'{label}: the body native is not unique')
    global_at = native + 0xd + 7 + dword(image, native + 0x10)
    check(0 < global_at < len(whole), f'{label}: the rigid body type global leaves the image')
    # The request the snapshot reads: the fourth matrix row at +0x110, dirty bit 0x04 at +0xc8.
    check(whole[native + 0xbb:native + 0xc3] == bytes.fromhex('c5f8299b10010000') and
          whole[native + 0xc3:native + 0xca] == bytes.fromhex('808bc800000004'), f'{label}: the placement request layout differs')


def check_script_resolver(label, image, build, table):
    """The machine reference resolver and the interpreter context it reads, as src/script_hook.cpp ports them."""
    source = (ROOT / 'src' / 'script_hook.cpp').read_text(encoding='utf-8')
    row = re.search(r'\{"' + re.escape(build) + r'",.*?std::size\(\w+\),\s*(0x[0-9a-f]+)u, (0x[0-9a-f]+)u, \d+, \d+, 0x[0-9a-f]+u\}',
                    build_rows(source), re.S)
    pattern = re.search(r'kResolverPattern\[\] = "([0-9a-f?]+)"', source)
    context = re.search(r'kContextSetupBytes\[\] =\s*"([0-9a-f]+)"\s*"([0-9a-f]+)"', source)
    check(row and pattern and context, f'{label}: no resolver row or pattern')
    if not (row and pattern and context):
        return
    interpreter, resolver = int(row.group(1), 16), int(row.group(2), 16)
    text = pattern.group(1)
    body = bytes(image[resolver:resolver + len(text) // 2])
    check(all(text[2 * i] == '?' or int(text[2 * i:2 * i + 2], 16) == body[i] for i in range(len(body))),
          f'{label}: the machine resolver differs at {resolver:#x}')
    setup = bytes.fromhex(context.group(1) + context.group(2))
    check(bytes(image[interpreter + 0x95:interpreter + 0x95 + len(setup)]) == setup, f'{label}: interpreter context differs')
    getf = table + dword(image, table + 4 * 0x11)
    check(image[getf + 0x1c] == 0xe8 and getf + 0x21 + dword(image, getf + 0x1d) == resolver,
          f'{label}: getf does not call the resolver')


def script_lengths():
    lengths = [1] * 0x75 + [0] * (0x100 - 0x75)
    for op in (0x00, 0x06, 0x0a, 0x0b, 0x0d, 0x0e, 0x0f, 0x3c, 0x3d, 0x3e, 0x3f):
        lengths[op] = 2
    for op in [0x08, 0x0c, 0x1f] + list(range(0x48, 0x75)):
        lengths[op] = 3
    for op in (0x05, 0x07, 0x09, 0x10, 0x11, 0x12, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x34, 0x35):
        lengths[op] = 5
    return lengths


def check_script_sites(label, build, code_block):
    """Every cheat site of the build is an instruction of its bytecode, its window exact and unique, the trap unused."""
    row = script_tables().get(build)
    if not row:
        return
    _, _, _, base, size, player, sites = row
    check(struct.unpack_from('<2I', code_block, 0x14) == (base, size), f'{label}: script code layout differs')
    code = code_block[base:base + size]
    lengths = script_lengths()
    starts, pc = set(), 0
    while pc < size and lengths[code[pc]] and code[pc] != SCRIPT_TRAP:
        starts.add(pc)
        pc += lengths[code[pc]]
    check(pc == size, f'{label}: the script code does not decode, or already holds the trap opcode')
    names, table = struct.unpack_from('<2I', code_block, 0x1c)
    name_offset = struct.unpack_from('<I', code_block, table + 8 * player + 4)[0]
    check(code_block[name_offset:code_block.index(b'\0', name_offset)] == b'AN.Player.Player_Character',
          f'{label}: constant {player} is not the player machine')
    source = (ROOT / 'src' / 'script_hook.cpp').read_text(encoding='utf-8')
    active = re.search(r'\{"' + re.escape(build) + r'",.*?u, (\d+), (\d+), 0x[0-9a-f]+u\}', build_rows(source), re.S)
    active_offset = struct.unpack_from('<I', code_block, table + 8 * int(active.group(1)) + 4)[0] if active else 0
    check(bool(active) and code_block[active_offset:code_block.index(b'\0', active_offset)] == b'charging',
          f'{label}: the ability state constant is not "charging"')
    enemy_offset = struct.unpack_from('<I', code_block, table + 8 * int(active.group(2)) + 4)[0] if active else 0
    check(bool(active) and code_block[enemy_offset:code_block.index(b'\0', enemy_offset)] == b'alien',
          f'{label}: the enemy tag constant is not "alien"')
    counts = {}
    for action, offset, opcode, before, window in sites:
        w = bytes.fromhex(window)
        counts[action] = counts.get(action, 0) + 1
        check(offset in starts and code[offset] == opcode and code[offset - before:offset - before + len(w)] == w,
              f'{label}: script site {offset:#x} differs')
        check(code.count(w) == 1, f'{label}: script site {offset:#x} is ambiguous')
    expected = dict(SCRIPT_SITE_COUNTS, **({'NOCLIP_FALL': 1} if build in NOCLIP_FALL_BUILDS else {}))
    check(counts == expected, f'{label}: script sites {counts}')
    check(len({offset for _, offset, *_ in sites}) == len(sites), f'{label}: two script sites share an instruction')
    check_stealth_sites(label, code, sites)
    check_noclip_sites(label, code, sites)
    check_noclip_ground(label, code, sites, script_imports(code_block), lengths)
    check_noclip_entry(label, code, sites)
    check_noclip_fall(label, code, sites, script_imports(code_block), build in NOCLIP_FALL_BUILDS)
    check_native_xp(label, build, code, lengths, starts, {offset for _, offset, *_ in sites})
    check_points_count(label, code_block, code, lengths, sites)


def check_stealth_sites(label, code, sites):
    """The player stealth update: `invisible_timer > 0; reserve 1; pick 3; set invisible`, then the desired check."""
    stores = [offset for action, offset, *_ in sites if action == 'STEALTH']
    check(len(stores) == 1, f'{label}: Stealth sites {stores}')
    for at in stores:
        before = len(STEALTH_STORE) - 5
        check(at >= before and code[at - before:at + 5] == STEALTH_STORE and
              code[at + 5:at + 5 + len(STEALTH_AFTER)] == STEALTH_AFTER,
              f'{label}: Stealth site {at:#x} is not the player _stealth.invisible store')


def check_noclip_ground(label, code, sites, imports, lengths):
    """The ground probe's branch: the `jt` on `hit` after the handler's one layer-20 raycast_instant, past the marker
    store. Its target places the character; the path No Clip forces when it refuses the ground places nothing."""
    grounds = [offset for action, offset, *_ in sites if action == 'NOCLIP_GROUND']
    places = [offset for action, offset, *_ in sites if action == 'NOCLIP_PLACE']
    check(len(grounds) == 1 and len(places) == 1, f'{label}: No Clip ground sites {grounds}')
    if len(grounds) != 1 or len(places) != 1:
        return
    at, place = grounds[0], places[0]
    shaped = code[at] == 0x1c and code[at - len(NOCLIP_GROUND_HIT):at] == NOCLIP_GROUND_HIT and place < at < place + 0x60
    check(shaped, f'{label}: No Clip ground site {at:#x} is not the probe\'s hit branch')
    if not shaped:
        return

    def calls(pc, stop):
        found, layer20 = [], False
        while pc < stop and lengths[code[pc]]:
            op = code[pc]
            if op == 0x1f:
                found.append(imports.get(struct.unpack_from('<H', code, pc + 1)[0]))
            layer20 = layer20 or (op == 0x06 and code[pc + 1] == 20 and code[pc + 4] == 0x14 and
                                  struct.unpack_from('<I', code, pc + 5)[0] == LAYER_FIELD)
            if op in (0x38, 0x1b, 0x09):
                break
            pc += lengths[op]
        return found, layer20

    probe, layer20 = calls(place, at)
    check(probe.count('raycast_instant') == 1 and layer20, f'{label}: no layer-20 ground probe before {at:#x}')
    hit, _ = calls(struct.unpack_from('<i', code, at + 1)[0], len(code))
    miss, _ = calls(at + 5, len(code))
    check([c for c in hit if c in PLACEMENT_SETTERS] == list(PLACEMENT_SETTERS),
          f'{label}: the probe\'s hit path does not place the character')
    check(not any(c in PLACEMENT_SETTERS or c == 'rigidbody_set_transform_teleport' for c in miss),
          f'{label}: the probe\'s no-ground path moves the character')


def check_noclip_entry(label, code, sites):
    """The free-movement block's own test: `getv wallhack; true; eq; jt` after the toggle branches, jumping forward into
    the block that holds the marker store."""
    entries = [offset for action, offset, *_ in sites if action == 'NOCLIP_ENTRY']
    toggles = [offset for action, offset, *_ in sites if action == 'NOCLIP_TOGGLE']
    places = [offset for action, offset, *_ in sites if action == 'NOCLIP_PLACE']
    check(len(entries) == 1 and len(places) == 1 and toggles, f'{label}: No Clip entry sites {entries}')
    if len(entries) != 1 or len(places) != 1 or not toggles:
        return
    at = entries[0]
    target = struct.unpack_from('<i', code, at + 1)[0]
    resumes = [offset for action, offset, *_ in sites if action == 'NOCLIP_RESUME']
    moving = [offset for action, offset, opcode, *_ in sites if action == 'NOCLIP_TOGGLE' and opcode == 0x1c]
    check(resumes == [at - 9] and moving == [at - 14] and code[at - 9] == 0x00,
          f'{label}: No Clip resume site {resumes} is not the instruction after the toggle branch')
    steps = sorted((offset, opcode) for action, offset, opcode, *_ in sites if action == 'NOCLIP_STEP')
    check(steps == [(at - 7, 0x17), (at - 2, 0x04), (at - 1, 0x2c)] and
          all(code[offset] == opcode for offset, opcode in steps) and
          struct.unpack_from('<I', code, at - 6)[0] == WALLHACK,
          f'{label}: No Clip step sites {steps} are not getv wallhack, true and eq before the block test')
    check(code[at] == 0x1c and code[at - len(NOCLIP_ENTRY_TEST):at] == NOCLIP_ENTRY_TEST and min(toggles) < at < places[0] and
          at < target < places[0], f'{label}: No Clip entry site {at:#x} is not the free-movement block test')


def check_noclip_fall(label, code, sites, imports, present):
    """ALN-NOCLIP (alienation_234): the `jf` on free movement's fall_through answer, which both of its paths return to;
    its other way teleports the body 10 units down."""
    falls = [offset for action, offset, *_ in sites if action == 'NOCLIP_FALL']
    check(len(falls) == (1 if present else 0), f'{label}: No Clip fall sites {falls}')
    for at in falls:
        returns = sum(1 for pc in range(len(code) - 5) if code[pc] == 0x09 and struct.unpack_from('<I', code, pc + 1)[0] == at - 2)
        drop = struct.unpack_from('<i', code, at + 6)[0]
        teleport = imports.get(struct.unpack_from('<H', code, drop + 23)[0])
        check(code[at] == 0x1d and code[at - 2:at] == bytes.fromhex('0e01') and returns == 2 and code[at + 5] == 0x1b and
              code[drop + 12:drop + 18] == bytes.fromhex('0600 06f6 0600'.replace(' ', '')) and code[drop + 22] == 0x1f and
              teleport == 'rigidbody_set_transform_teleport', f'{label}: No Clip fall site {at:#x} is not the fall-through drop')


def script_imports(code_block):
    """Native call index -> name, from the bytecode's import table (header words 3 and 4)."""
    offset, count = struct.unpack_from('<2I', code_block, 0x0c)
    table = struct.unpack_from('<I', code_block, 0x20)[0]
    names = {}
    for i in range(count):
        name = struct.unpack_from('<H', code_block, offset + 4 * i)[0]
        text = struct.unpack_from('<I', code_block, table + 8 * name + 4)[0]
        names[i] = code_block[text:code_block.index(b'\0', text)].decode('latin-1')
    return names


def check_noclip_sites(label, code, sites):
    """No Clip traps the two debug toggle branches of one handler, which reach the same toggle, and its marker store."""
    toggles = sorted((offset, opcode) for action, offset, opcode, *_ in sites if action == 'NOCLIP_TOGGLE')
    places = [offset for action, offset, *_ in sites if action == 'NOCLIP_PLACE']
    check(len(toggles) == 2 and len(places) == 1, f'{label}: No Clip sites {toggles} {places}')
    if len(toggles) != 2 or len(places) != 1:
        return
    for offset, _ in toggles:
        check(code[offset - len(NOCLIP_TOGGLE_TEST):offset] == NOCLIP_TOGGLE_TEST,
              f'{label}: No Clip site {offset:#x} is not the debug wallhack toggle branch')
    (moving, moving_op), (idle, idle_op) = sorted(toggles, key=lambda t: t[1])
    target = struct.unpack_from('<i', code, moving + 1)[0]
    check(moving_op == 0x1c and idle_op == 0x1d and code[idle + 5] == 0x1b and
          struct.unpack_from('<i', code, idle + 6)[0] == target, f'{label}: the No Clip branches reach different toggles')
    check(code[target + 2] == 0x17 and struct.unpack_from('<I', code, target + 3)[0] == WALLHACK,
          f'{label}: the No Clip toggle does not read wallhack')
    check(code[places[0] - 1:places[0] + 5] == NOCLIP_MARKER_STORE and moving < places[0] < idle,
          f'{label}: the No Clip marker store is not the handler\'s')


def check_points_count(label, code_block, code, lengths, sites):
    """The game's unused ability point count, where Add 10 Ability Points adds its bonus: it sums the level schedule and
    the inventory's active_talent_point / passive_talent_point resources, and every way out returns max(0, total). So a
    save whose upgrades used the bonus never shows a negative count after a restart; earned points first repay them."""
    starts = [offset - 4 for action, offset, *_ in sites if action == 'POINTS_PLAYER']
    check(len(starts) == 1 and code[starts[0]:starts[0] + 2] == b'\x00\x20',
          f'{label}: the unused point count does not start at its POINTS_PLAYER site')
    if len(starts) != 1:
        return
    imports = script_imports(code_block)
    table = struct.unpack_from('<I', code_block, 0x20)[0]

    def constant(index):
        text = struct.unpack_from('<I', code_block, table + 8 * index + 4)[0]
        return code_block[text:code_block.index(b'\0', text)].decode('latin-1')

    seen, pending, returns, constants, natives = set(), [starts[0]], [], set(), set()
    while pending:
        at = pending.pop()
        while at not in seen and at < len(code):
            seen.add(at)
            op = code[at]
            size = lengths[op] or 1
            if op == 0x08:
                constants.add(constant(struct.unpack_from('<H', code, at + 1)[0]))
            if op == 0x1f:
                natives.add(imports.get(struct.unpack_from('<H', code, at + 1)[0], '?'))
            if op in (0x1b, 0x1c, 0x1d, 0x35):
                pending.append(struct.unpack_from('<I', code, at + 1)[0])
            if op == 0x0c:
                returns.append(at)
            if op in (0x0c, 0x1e, 0x38, 0x1b):
                break
            at += size
    check({'active_talent_point', 'passive_talent_point'} <= constants and 'list_range' in natives,
          f'{label}: the unused point count no longer reads the talent point resources')
    check(len(returns) >= 2, f'{label}: the unused point count has {len(returns)} returns')
    for at in returns:
        clamp = code[at - 9:at]
        native = imports.get(struct.unpack_from('<H', clamp, 5)[0]) if len(clamp) == 9 else None
        check(clamp[:2] == b'\x06\x00' and clamp[2] == 0x0b and clamp[4] == 0x1f and native == 'max' and clamp[7] == 0x0b,
              f'{label}: the unused point count returns at {at:#x} without max(0, total)')


def check_native_xp(label, build, code, lengths, starts, trapped):
    native = NATIVE_XP.get(build)
    check(native is not None, f'{label}: no native XP multiplier sites')
    if not native:
        return
    order = sorted(starts)
    operand = lambda at: struct.unpack_from('<I', code, at + 1)[0]
    previous = lambda at: order[order.index(at) - 1]
    for name, at in native.items():
        check(at in starts, f'{label}: native XP site {name} {at:#x} is not an instruction')
        check(at not in trapped, f'{label}: native XP site {name} {at:#x} collides with a trap')
    check(code[native['grow']] == 0x14 and operand(native['grow']) == POCKET_MULTIPLIER,
          f'{label}: the XP growth write is not setf pocket_multiplier')
    check(code[native['hud']] == 0x19 and operand(native['hud']) == HUD_MULTIPLIER,
          f'{label}: the HUD store is not setv Multiplier')
    reads = [at for at in order if native['helper'] <= at < native['helper'] + 0x80 and code[at] == 0x11
             and operand(at) == POCKET_MULTIPLIER]
    check(len(reads) == 1, f'{label}: the HUD helper does not read pocket_multiplier once')
    check(code[native['use_pocket']] == 0x14 and operand(native['use_pocket']) == MONEY_USE_POCKET
          and code[previous(native['use_pocket'] - 0)] == 0x0b and code[previous(previous(native['use_pocket']))] == 0x03,
          f'{label}: money_use_pocket is not false by default')
    two = previous(previous(native['cap']))
    check(code[native['cap']] == 0x14 and operand(native['cap']) == MONEY_MULTIPLIER_MAX and code[two] == 0x05
          and code[two + 1:two + 5] == bytes.fromhex('0000a040'), f'{label}: money_multiplier_max is not 5.0 by default')
    writers = [at for at in order if code[at] == 0x14 and operand(at) == POCKET_MULTIPLIER]
    check(len(writers) == 7 and native['grow'] in writers, f'{label}: pocket_multiplier has {len(writers)} writers')


def check_exit_game(label, image, build, spans):
    site = table_row((ROOT / 'src' / 'exit_game.c').read_text(encoding='utf-8'), build, 10)
    check(site is not None, f'{label}: no Exit Game hook site')
    if not site:
        return
    exit_app, application, text_copy, text_target, box_text, box_copy, box_store, language, index, table = site
    whole = bytes(image)
    check(EXIT_APP.fullmatch(whole[exit_app:exit_app + 16]) is not None and rip(image, exit_app + 3) == application,
          f'{label}: exit_game_application differs')
    check(registered_natives(image).get(exit_app) == 'exit_game_application', f'{label}: {exit_app:#x} is not the native')
    check(whole[text_copy - 26:text_copy + 1] == TEXT_COPY and rip(image, text_copy + 1) == text_target,
          f'{label}: the hud text copy differs')
    check(whole[box_text - 10:box_text + 1] == BOX_NEW_TEXT and rip(image, box_text + 1) == box_copy,
          f'{label}: the layout box text parameter differs')
    check(whole[box_store:box_store + 13] == BOX_OFFSET_STORE and box_store < box_text < box_store + 0x1000,
          f'{label}: the layout box offset store differs')
    check(LANGUAGE_NAME.fullmatch(whole[language:language + 24]) is not None and rip(image, language + 3) == index and
          rip(image, language + 10) == table and index > table, f'{label}: the language getter differs')
    for pattern, at in ((TEXT_COPY, text_copy - 26), (BOX_OFFSET_STORE, box_store)):
        check(whole.count(pattern) == 1, f'{label}: {at:#x} is not unique')
    spans.extend([(exit_app + 7, exit_app + 13), (text_copy, text_copy + 5), (box_text, box_text + 5)])


def check_menu_buttons(label, image, build, spans):
    site = table_row((ROOT / 'launcher' / 'menu_buttons.c').read_text(encoding='utf-8'), build, 4)
    natives = registered_natives(image)
    names = set(natives.values())
    if site is None:
        check('engine_get_confirm_button' not in names and b'engine_get_confirm_button\0' not in bytes(image),
              f'{label}: the executable asks the engine for the Confirm button but has no menu button site')
        return
    confirm, cancel, cross, circle = site
    whole = bytes(image)
    check(whole[cross:cross + 6] == b'cross\0' and whole[circle:circle + 7] == b'circle\0', f'{label}: button names moved')
    for at, name in ((confirm, 'engine_get_confirm_button'), (cancel, 'engine_get_cancel_button')):
        check(whole[at:at + 3] == b'\x48\x8d\x35' and rip(image, at + 3) in (cross, circle), f'{label}: {name} differs')
        check(natives.get(at - 0x1b) == name, f'{label}: {at - 0x1b:#x} is not {name}')
        spans.append((at + 3, at + 7))
    check({rip(image, confirm + 3), rip(image, cancel + 3)} == {cross, circle}, f'{label}: Confirm and Cancel are the same')


STATUS_HOOKS = (('auth_code', 8), ('lookup_language', 5), ('lookup_default', 5))
# The network status box: its state names, the localization keys the box shows and the natives its script patch uses.
STATUS_SCRIPT = (b'CONNECTED', b'LOGIN', b'GENERIC_ERROR', b'WAITING_PSN', b'NETWORK_OFFLINE', b'USER_OFFLINE', b'vec4',
                 b'server_request_auth_code', b'layout_box_set_text_visible', b'layout_box_set_text_color',
                 b'layout_box_set_visible', b'is_string', b'hide_type_from_compiler', b'Network_Status',
                 b'menu__network__no_matching',
                 b'menu__network__login_wait_prompt', b'menu__network__connected', b'menu__network__error_general',
                 b'menu__network__platform_offline', b'menu__network__user_offline')


def source_pattern(source, name):
    body = re.search(r'static const short ' + name + r'\[\] = \{(.*?)\};', source, re.S).group(1)
    return [None if token.strip() == 'ANY' else int(token, 16) for token in body.split(',') if token.strip()]


def check_online_status(label, image, build, spans):
    """The status hooks: server_request_auth_code's prologue and the two lookups of the helper str_local calls."""
    source = (ROOT / 'src' / 'online_status.c').read_text(encoding='utf-8')
    row = re.search(r'\{"' + re.escape(build) + r'", (0x[0-9a-f]+), (0x[0-9a-f]+), (0x[0-9a-f]+)\}', source)
    check(row is not None, f'{label}: no online status site')
    if not row:
        return
    site = dict(zip(('auth_code', 'lookup_language', 'lookup_default'), (int(v, 16) for v in row.groups())))
    natives = registered_natives(image)
    whole = bytes(image)
    check(natives.get(site['auth_code']) == 'server_request_auth_code', f'{label}: {site["auth_code"]:#x} is not '
          'server_request_auth_code')
    for at, name in ((site['auth_code'], 'kAuthCode'), (site['lookup_language'] - 11, 'kLookup')):
        pattern = source_pattern(source, name)
        check(all(p is None or whole[at + i] == p for i, p in enumerate(pattern)), f'{label}: {name} differs at {at:#x}')
    check(site['lookup_default'] == site['lookup_language'] + 15, f'{label}: the lookups are not one call apart')
    str_local = next((at for at, name in natives.items() if name == 'str_local'), None)
    localize = str_local and whole.find(bytes.fromhex('baffffffff4c89f7e8'), str_local, str_local + 0x60)
    helper = rip(image, localize + 9) if localize and localize > 0 else None
    check(helper is not None and helper < site['lookup_language'] < helper + 0x400,
          f'{label}: the lookups are not in the helper str_local calls')
    for key, length in STATUS_HOOKS:
        spans.append((site[key], site[key] + length))


def check_status_script(label, code):
    """The status machine still speaks what the script patch and the box texts rely on."""
    for text in STATUS_SCRIPT:
        check(b'\0' + text + b'\0' in code, f'{label}: the status script has no {text.decode()}')


def check_display_defaults(label, image, resolution):
    """The width and height sites sit in the display configuration constructor and are the image's only such stores."""
    height = next(site[0] for site in resolution if not site[5] and site[4])
    ctor = height - 0x3a
    check(bytes(image[ctor:ctor + len(DISPLAY_DEFAULTS)]) == DISPLAY_DEFAULTS, f'{label}: {ctor:#x} is not the display ctor')
    for store in (bytes.fromhex('c7473438040000'), bytes.fromhex('c7473080070000')):
        check(bytes(image).count(store) == 1, f'{label}: the display size store {store.hex()} is not unique')


def check_build(label, folder, source, skip_source, build, resolution_name, frame_name):
    eboot = ROOT / 'game' / 'prepared' / folder / 'eboot.bin'
    if not eboot.exists():
        message = f'{label}: UNAVAILABLE GAME DATA: {eboot} not found'
        if ALLOW_MISSING_DATA:
            print(message)
        else:
            check(False, message)
        return
    module = read_module(eboot)
    check(module['sha256'] == re.search(r'"' + re.escape(build) + r'",\s*"([0-9a-f]{64})"', source).group(1),
          f'{label}: the prepared eboot.bin is not the build\'s')
    image, _, relocs = prepare_image.map_eboot(module)[:3]
    spans = []
    resolution = sites(source, resolution_name)
    check(len(resolution) == 4, f'{label}: expected two heap sites and the width and height sites')
    for offset, length, opcode, value, height, budget in resolution:
        check(bytes(image[offset:offset + length]) == opcode, f'{label}: opcode differs at {offset:#x}')
        check(int.from_bytes(image[offset + length:offset + length + 4], 'little') == value,
              f'{label}: original immediate differs at {offset:#x}')
        check(value == (0x40000000 if budget else 1080 if height else 1920), f'{label}: {offset:#x} is not the native value')
        spans.append((offset, offset + length + 4))
    check(sum(1 for site in resolution if site[5]) == 2, f'{label}: expected both startup functions')
    check({site[0] for site in resolution if site[5]} == set(HEAP_LITERALS), f'{label}: heap sites are not the startup literals')
    offset, original, replacement, startup = frame_rate(source, frame_name)
    check(bytes(image[offset:offset + 4]) == original, f'{label}: engine_set_fps entry differs at {offset:#x}')
    check(replacement == bytes.fromhex('31c0c390'), f'{label}: replacement is not xor eax,eax; ret')
    check_set_fps_shape(label, image, offset)
    spans.append((offset, offset + ORIGINAL_ENTRY_BYTES))
    check_startup_set_fps(label, image, build, offset, startup)
    spans.append((startup, startup + STARTUP_SET_FPS_BYTES))
    check(registered_natives(image).get(offset) == 'engine_set_fps', f'{label}: {offset:#x} is not engine_set_fps')
    check_timing(label, image, build, offset)
    check_engine_timing(label, image, build, offset)
    check_display_defaults(label, image, resolution)
    check_skip_intro(label, image, relocs, skip_source, build, spans)
    check_exit_game(label, image, build, spans)
    check_menu_buttons(label, image, build, spans)
    check_online_status(label, image, build, spans)
    check_stepper_diag(label, image, build, spans)
    check_script_interpreter(label, image, build, spans)
    spans.sort()
    check(all(a[1] <= b[0] for a, b in zip(spans, spans[1:])), f'{label}: patch sites overlap')
    for at in HEAP_LITERALS:
        check(bytes(image[at:at + 24]) == bytes.fromhex('48c7458800000040' '48c7459000000046' '48c7459800000014'),
              f'{label}: the startup GPU heap sizes moved at {at:#x}')
    check_stream(label, folder, build)


def block_header(stream, offset):
    stream.seek(offset)
    return struct.unpack('<6I', stream.read(24))


def payload_crc(stream, offset, payload_offset, zsize):
    stream.seek(offset + payload_offset)
    return zlib.crc32(stream.read(zsize)) & 0xFFFFFFFF


ADDCONT_INFO_NID = b'm47juOmH0VE'
DLC_NATIVES = ('is_bullet_color_installed', 'is_comms_messages_enabled', 'is_healer_level_upgrade_enabled',
               'is_lasergun_enabled', 'is_ninja_level_upgrade_enabled', 'is_spheregun_enabled', 'is_suit_paint_enabled',
               'is_tank_level_upgrade_enabled', 'is_vortex_grenade_enabled', 'is_weapon_hack_enabled')
DLC_CONTENT = (b'AN.Weapons.Bullets.Laser', b'Player.Devastator.DevastatorSpawner', b'Player.Collapser.CollapserSpawner',
               b'Player.VortexGrenade.VortexGrenadeSpawner', b'AN.Menu.Items.Bullet_Color_Item', b'an__drm__comms_messages')


def dlc_catalog():
    """(label, bundle) of every launcher/dlc_catalog.cpp entry."""
    text = (ROOT / 'launcher' / 'dlc_catalog.cpp').read_text(encoding='utf-8')
    return [(label, bundle == 'true') for label, bundle in
            re.findall(r'"EP9000-CUSA00062_00-([A-Z0-9]{16})", "\1", kDlcRequiredVersion, (true|false)\}', text)]


def eboot_dlc_labels(eboot):
    """The executable's add-on label table: 16-character labels, 17 bytes apart, from its first entry on."""
    start = eboot.find(b'ANBULLETCOLOR001\0')
    labels = []
    while start >= 0 and re.fullmatch(rb'[A-Z0-9]{16}\0', eboot[start:start + 17]):
        labels.append(eboot[start:start + 16].decode())
        start += 17
    return labels


def check_dlc_support(label, build, code_block):
    """DLC exists only where the game asks for it. 1.06 imports sceAppContentGetAddcontInfo, its label table is exactly
    the catalog's add-ons (never a bundle), and its scripts call the entitlement natives and hold the add-on content.
    1.00 and ASIA/KR have none of these, so there is nothing a port could switch on there."""
    eboot = (ROOT / 'game' / 'prepared' / build / 'eboot.bin').read_bytes()
    entries = dlc_catalog()
    addons = {name for name, bundle in entries if not bundle}
    check(len(entries) == 21 and len(addons) == 18, f'{label}: the DLC catalog has {len(entries)} entries')
    table = eboot_dlc_labels(eboot)
    natives = set(script_imports(code_block).values())
    content = [needle for needle in DLC_CONTENT if needle in code_block]
    supported = feature_parity.PARITY[build]['DLC'][0] == feature_parity.SUPPORTED
    if supported:
        check(eboot.count(ADDCONT_INFO_NID) == 1, f'{label}: sceAppContentGetAddcontInfo is not imported')
        check(len(table) == len(set(table)) and set(table) == addons,
              f'{label}: the add-on label table {table} is not the catalog\'s add-ons {sorted(addons)}')
        check(set(DLC_NATIVES) <= natives, f'{label}: entitlement natives missing: {sorted(set(DLC_NATIVES) - natives)}')
        check(len(content) == len(DLC_CONTENT), f'{label}: add-on content missing from the scripts')
    else:
        check(ADDCONT_INFO_NID not in eboot and not table and not any(name.encode() in eboot for name in addons),
              f'{label}: the executable asks for add-ons, unlike the parity table')
        check(not set(DLC_NATIVES) & natives and not content,
              f'{label}: the scripts hold add-on natives or content {sorted(set(DLC_NATIVES) & natives)} {content}')


def check_local_coop(label, build, stream, offset, zsize, dsize):
    """Local co-op is what the build's own menus offer: the join message exists only where the parity table says so."""
    stream.seek(offset + 0x28)
    payload = stream.read(zsize)
    code = payload if zsize == dsize else zlib.decompress(payload)
    check_status_script(label, code)
    check_script_sites(label, build, code)
    check_script_timing(label, code)
    check_dlc_support(label, build, code)
    offered = b'menu__missions__squad_join_local' in code and b'local_user_join' in code
    check(offered == (feature_parity.PARITY[build]['Local co-op'][0] == feature_parity.SUPPORTED),
          f'{label}: the menus {"offer" if offered else "do not offer"} local co-op, unlike the parity table')


def check_stream(label, folder, build):
    """Every stream.dat block a build's patches rewrite is the build's own original one."""
    path = ROOT / 'game' / 'prepared' / folder / 'stream.dat'
    if not path.exists():
        message = f'{label}: UNAVAILABLE GAME DATA: {path} not found'
        if ALLOW_MISSING_DATA:
            print(message)
        else:
            check(False, message)
        return
    script = (ROOT / 'launcher' / 'exit_game_script.c').read_text(encoding='utf-8')
    row = re.search(r'\{"' + re.escape(build) + r'", (0x[0-9a-f]+)u, (0x[0-9a-f]+)u, (0x[0-9a-f]+)u, (0x[0-9a-f]+)u, '
                    r'(0x[0-9a-f]+)u', script)
    blocks = []
    with path.open('rb') as stream:
        check(row is not None, f'{label}: no Exit Game bytecode site')
        if row:
            offset, zsize, dsize, units, crc = (int(group, 16) for group in row.groups())
            check(block_header(stream, offset) == (offset // 64, zsize, dsize, units, offset // 64, 0x53544144),
                  f'{label}: the Stated bytecode block differs')
            check(payload_crc(stream, offset, 0x28, zsize) == crc, f'{label}: the Stated bytecode CRC differs')
            check_local_coop(label, build, stream, offset, zsize, dsize)
            blocks.append((offset, units))
        data = (ROOT / 'launcher' / 'controller_prompts_data.c').read_text(encoding='utf-8')
        glyphs = (ROOT / 'launcher' / 'controller_prompts_glyphs_data.c').read_text(encoding='utf-8')
        prompt_rows = re.findall(r'\{"' + re.escape(build) + r'", "(\w+)", (0x[0-9a-f]+), (\d+)u, (\d+)u, (0x[0-9a-f]+)u, '
                                 r'(\d+)u, \d+u, (0x[0-9a-f]+u|\d+u)', data)
        glyph_rows = re.findall(r'\{"' + re.escape(build) + r'", "(\w+)", (0x[0-9a-f]+), (\d+)u, (\d+)u, (0x[0-9a-f]+)u, '
                                r'(\d+)u, k_\w+_masks', glyphs)
        # The three Latin fonts and the icons; CUSA04430 and 1.06 add their Korean, Japanese and two Chinese fonts.
        atlases = 4 if build == 'CUSA00062-1.00' else 8
        check(len(prompt_rows) == 9 and len(glyph_rows) == atlases, f'{label}: {len(prompt_rows)} prompt and '
              f'{len(glyph_rows)} glyph rows (expected 9 and {atlases})')
        for name, offset, zsize, dsize, crc, units, last in prompt_rows + [row + ('',) for row in glyph_rows]:
            offset, zsize, dsize, crc, units = int(offset, 16), int(zsize), int(dsize), int(crc, 16), int(units)
            kind = block_header(stream, offset)[5]
            payload = {0x54455820: 40, 0x53434E45: 0x94, 0x53435249: 0x30}.get(kind, 0)
            check(payload and block_header(stream, offset)[:5] == (offset // 64, zsize, dsize, units, offset // 64),
                  f'{label}: the {name} block differs')
            check(payload and payload_crc(stream, offset, payload, zsize) == crc, f'{label}: the {name} CRC differs')
            blocks.append((offset, units))
        fixes = re.findall(r'\{"' + re.escape(build) + r'", (0x[0-9a-f]+)u, (\d+)u, (\d+)u, (\d+)u, (0x[0-9a-f]+)u, \d+u\}',
                           (ROOT / 'launcher' / 'text_fix.c').read_text(encoding='utf-8'))
        check(len(fixes) == (2 if build == 'CUSA04430-1.00' else 0), f'{label}: {len(fixes)} text fixes')
        for offset, zsize, dsize, units, crc in fixes:
            offset, zsize, dsize, units, crc = int(offset, 16), int(zsize), int(dsize), int(units), int(crc, 16)
            check(block_header(stream, offset) == (offset // 64, zsize, dsize, units, offset // 64, 0x52415744),
                  f'{label}: the text fix block at {offset:#x} differs')
            check(payload_crc(stream, offset, 0x30, zsize) == crc, f'{label}: the text fix CRC at {offset:#x} differs')
            blocks.append((offset, units))
    blocks.sort()
    check(all(a[0] + a[1] * 64 <= b[0] for a, b in zip(blocks, blocks[1:])), f'{label}: stream.dat patch blocks overlap')


def main():
    source = (ROOT / 'launcher' / 'game_profile.cpp').read_text(encoding='utf-8')
    skip_source = (ROOT / 'src' / 'skip_intro.c').read_text(encoding='utf-8')
    check_build('CUSA00062 1.00', 'CUSA00062-1.00', source, skip_source, 'CUSA00062-1.00', 'kEurope100ResolutionSites',
                'kEurope100FrameRate')
    check_build('CUSA00062 1.06', 'CUSA00062-1.06', source, skip_source, 'CUSA00062-1.06', 'kEurope106ResolutionSites',
                'kEurope106FrameRate')
    check_build('CUSA04430 1.00', 'CUSA04430-1.00', source, skip_source, 'CUSA04430-1.00', 'kAsia100ResolutionSites',
                'kAsia100FrameRate')
    for text in failures:
        print(f'FAILED: {text}')
    if not failures:
        print('patch site tests passed')
    return 1 if failures else 0


sys.exit(main())
