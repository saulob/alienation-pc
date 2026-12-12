"""ALN-C94WCH: the Stated custom-value destroy path in every prepared executable.

The destroy command (2) looks its key up and dereferences the value object without checking the hash map's end sentinel;
the safe getter in the same class compares the lookup node with `manager + 0xc0`. A destroy for a value that is already
gone therefore reads the sentinel's uninitialized value slot, which the report saw as pointer 1 and fault address 0x21.
src/custom_value_guard.c installs a verified guest hook at the command load; this test checks the same instruction
fingerprints in the real executables and that the unchecked destroy path is still where the hook expects it.
"""
from pathlib import Path
import struct
import sys

ROOT = Path(__file__).resolve().parent.parent
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / 'scripts'))
import prepare_image  # noqa: E402
from ps4_module import read_module  # noqa: E402

BUILDS = {
    'CUSA00062 1.00 EUR': ('CUSA00062-1.00', 0x2aba30, 0x2abab4, 0x2abc50),
    'CUSA00062 1.06 EUR': ('CUSA00062-1.06', 0x2b0b10, 0x2b0b94, 0x2b0d30),
    'CUSA04430 1.00 ASIA/KR': ('CUSA04430-1.00', 0x2ad030, 0x2ad0b4, 0x2ad250),
}
COMMAND_LOAD = bytes.fromhex('418b0424')
COMMAND_COMPARE = bytes.fromhex('83f802')
EVENT_STATE = COMMAND_LOAD + COMMAND_COMPARE
MANAGER_STORE = bytes.fromhex('48899570feffff')
NODE_LOAD = bytes.fromhex('488b8510ffffff')
END_CHECK = bytes.fromhex('493b87c0000000')
FAULT = bytes.fromhex('4c8b7020')
NODE_WRITE_RCX = bytes.fromhex('48894f10')
NODE_WRITE_END = bytes.fromhex('4c894f10')
LOOKUP_LEA = bytes.fromhex('488dbd00ffffff')
LOOKUP_KEY = bytes.fromhex('4c89ea')
failures = []


def check(condition, text):
    if not condition:
        failures.append(text)


def check_build(label, folder, function, site, fault):
    eboot = ROOT / 'game' / 'prepared' / folder / 'eboot.bin'
    if not eboot.exists():
        print(f'skipped {label}: {eboot} not found')
        return
    image, _, _, _, _, _ = prepare_image.map_eboot(read_module(eboot))
    image = bytes(image)
    check(image[site:site + len(EVENT_STATE)] == EVENT_STATE,
          f'{label}: the command load at {site:#x} differs')
    check(image[function + 0x1e:function + 0x1e + len(MANAGER_STORE)] == MANAGER_STORE,
          f'{label}: the manager frame slot differs')
    check(image[function + 0x200:function + 0x200 + len(NODE_LOAD)] == NODE_LOAD,
          f'{label}: the lookup node load differs')
    check(image[function + 0x780 + 0x45:function + 0x780 + 0x45 + len(END_CHECK)] == END_CHECK,
          f'{label}: the safe getter end-sentinel check differs')
    check(image[fault:fault + len(FAULT)] == FAULT, f'{label}: the faulting load at {fault:#x} differs')

    # The 7 replaced bytes are whole instructions: mov eax,[r12] and cmp eax,2.
    check(EVENT_STATE[:4] == COMMAND_LOAD and EVENT_STATE[4:] == COMMAND_COMPARE,
          f'{label}: the hook would split an instruction')
    # The continuation is the je of the destroy branch, which lands on the lookup node load.
    check(image[site + 7:site + 9] == b'\x0f\x84', f'{label}: the continuation is not the destroy je')
    jump = site + 13 + struct.unpack_from('<i', image, site + 9)[0]
    check(jump == function + 0x200, f'{label}: the destroy je lands at {jump:#x}, not the node load')

    # The command load follows the map lookup: lea rdi,[rbp-0x100]; mov rdx,key; call lookup.
    check(image[site - 0xf:site - 8] == LOOKUP_LEA, f'{label}: the lookup result slot is not rbp-0xf0')
    check(image[site - 8:site - 5] == LOOKUP_KEY, f'{label}: the lookup key argument differs')
    check(image[site - 5] == 0xe8, f'{label}: the lookup call is missing')
    lookup = site + struct.unpack_from('<i', image, site - 4)[0]
    block = image[lookup:lookup + 0x200]
    # The lookup writes the found node (or the end sentinel) to out+0x10, which is rbp-0xf0.
    check(NODE_WRITE_RCX in block and NODE_WRITE_END in block,
          f'{label}: the lookup at {lookup:#x} does not write the node slot')

    # The destroy branch reaches the load without comparing the lookup node with the sentinel.
    branch = image[site:site + (fault - site)]
    check(END_CHECK not in branch, f'{label}: the destroy branch now checks the sentinel; update the guard')
    check(b'\x48\x8b\x40\x18' in branch, f'{label}: the destroy value load is missing')


for label, (folder, function, site, fault) in BUILDS.items():
    check_build(label, folder, function, site, fault)

if failures:
    print('\n'.join(failures))
    sys.exit(1)
print('custom value guard static tests passed')
