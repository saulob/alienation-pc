"""Resolves <use> elements of the flag SVGs in assets/launcher/flags into plain groups and shapes, which the launcher's SVG
rasterizer draws (it has no <use>). The artwork is unchanged; run it again on files fetched from flag-icons.
usage: python tools/flatten-flag-svgs.py [directory]"""
import copy
import re
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

SVG = 'http://www.w3.org/2000/svg'
XLINK = 'http://www.w3.org/1999/xlink'
ET.register_namespace('', SVG)
ET.register_namespace('xlink', XLINK)
HREF = '{%s}href' % XLINK


def tag(element):
    return element.tag.split('}')[-1]


def expand(element, by_id, used, depth=0):
    if depth > 16:
        raise ValueError('use nesting too deep')
    for i, child in enumerate(list(element)):
        if tag(child) == 'use':
            ref = (child.get(HREF) or child.get('href') or '').lstrip('#')
            target = by_id[ref]
            used.add(ref)
            group = ET.Element('{%s}g' % SVG)
            transform = child.get('transform', '')
            if child.get('x') or child.get('y'):
                transform = f"translate({child.get('x', '0')} {child.get('y', '0')}){transform}"
            if transform:
                group.set('transform', transform)
            for name, value in child.attrib.items():
                if name not in ('transform', 'x', 'y', 'width', 'height', HREF, 'href', 'id'):
                    group.set(name, value)
            clone = copy.deepcopy(target)
            for node in clone.iter():
                node.attrib.pop('id', None)
            expand(clone, by_id, used, depth + 1)
            group.append(clone)
            element[i] = group
        else:
            expand(child, by_id, used, depth)


def flatten(path):
    tree = ET.parse(path)
    root = tree.getroot()
    if not any(tag(e) == 'use' for e in root.iter()):
        return False
    by_id = {e.get('id'): e for e in root.iter() if e.get('id')}
    used = set()
    expand(root, by_id, used)
    for defs in [e for e in root.iter() if tag(e) == 'defs']:
        for child in list(defs):
            if child.get('id') in used:
                defs.remove(child)
    for parent in list(root.iter()):
        for child in list(parent):
            if tag(child) == 'defs' and len(child) == 0:
                parent.remove(child)
    for node in root.iter():
        node.attrib.pop('id', None) if node is not root and node.get('id') in used else None
    text = ET.tostring(root, encoding='unicode')
    text = re.sub(r'\s+xmlns:xlink="[^"]*"', '', text) if 'xlink:' not in text else text
    path.write_text(text + '\n', encoding='utf8')
    return True


def main():
    folder = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parent.parent / 'assets' / 'launcher' / 'flags'
    changed = [p.name for p in sorted(folder.glob('*.svg')) if flatten(p)]
    print('flattened:', ' '.join(changed) or 'nothing')


main()
