#!/usr/bin/env python3
"""Generate the Mini's keyboard layout tables from the JetKVM layout files.

    tools/keyboard_layouts/generate.py [--check]

The layout files in components/control_protocol/keyboard_layouts are the ones
of JetKVM (internal/keyboard/layouts), made from Windows KLC files. This
script reads them as JetKVM's internal/keyboard/layout.go does: the same
checks, and the same derivation of `chars`, the strokes that type each
character. It writes components/control_protocol/keyboard_layouts_table.h:

- for each layout, the start of its getKeyboardLayoutData JSON, from "id" to
  "chars", written as Go's encoding/json writes it, and its characters sorted
  by code point, each with one stroke or two (a dead key and a base);
- the canonical compositions (base, mark -> character) and singletons that
  give a character of some layout, or a mark that composes into one, for the
  NFC of typed text.

--check fails when the committed table is not what the layout files give.
"""
from pathlib import Path
import argparse
import json
import re
import sys
import unicodedata

ROOT = Path(__file__).resolve().parents[2]
LAYOUTS = ROOT / 'components/control_protocol/keyboard_layouts'
OUTPUT = ROOT / 'components/control_protocol/keyboard_layouts_table.h'
KEY_NAMES = ROOT / 'components/control_protocol/keyboard_key_names.inc'
KEY_CODES = ROOT / 'components/control_protocol/keyboard_key_codes.inc'

LAYOUT_KEYS = [
    'Backquote', 'Digit1', 'Digit2', 'Digit3', 'Digit4', 'Digit5', 'Digit6', 'Digit7', 'Digit8', 'Digit9',
    'Digit0', 'Minus', 'Equal', 'Yen',
    'KeyQ', 'KeyW', 'KeyE', 'KeyR', 'KeyT', 'KeyY', 'KeyU', 'KeyI', 'KeyO', 'KeyP', 'BracketLeft',
    'BracketRight', 'Backslash',
    'KeyA', 'KeyS', 'KeyD', 'KeyF', 'KeyG', 'KeyH', 'KeyJ', 'KeyK', 'KeyL', 'Semicolon', 'Quote',
    'IntlBackslash', 'KeyZ', 'KeyX', 'KeyC', 'KeyV', 'KeyB', 'KeyN', 'KeyM', 'Comma', 'Period', 'Slash', 'KeyRO',
    'Space',
]
STROKE_KEYS = LAYOUT_KEYS + ['Enter', 'Tab', 'Backspace']
TYPING_ORDER = sorted(LAYOUT_KEYS, key=lambda key: not (len(key) == 4 and key.startswith('Key')))
TEMPLATE_EXCLUDED_KEYS = {
    'ansi': ['IntlBackslash', 'Yen', 'KeyRO'],
    'iso': ['Yen', 'KeyRO'],
    'jis': ['IntlBackslash'],
}
LAYER_MODIFIERS = [[], ['ShiftLeft'], ['AltRight'], ['ShiftLeft', 'AltRight']]
MODIFIER_MASKS = {'ShiftLeft': 0x02, 'AltRight': 0x40}
FIXED_CHARS = {'\n': 'Enter', '\t': 'Tab', '\b': 'Backspace'}


def go_json(value):
    """value as Go's encoding/json writes it: HTML characters escaped, map keys sorted."""
    if isinstance(value, str):
        out = '"'
        for char in value:
            code = ord(char)
            if char in '"\\':
                out += '\\' + char
            elif char in '\b\f\n\r\t':
                out += {'\b': '\\b', '\f': '\\f', '\n': '\\n', '\r': '\\r', '\t': '\\t'}[char]
            elif code < 0x20 or char in '<>&' or code in (0x2028, 0x2029):
                out += f'\\u{code:04x}'
            else:
                out += char
        return out + '"'
    if isinstance(value, list):
        return '[' + ','.join(go_json(item) for item in value) + ']'
    if isinstance(value, dict):
        items = sorted(value.items(), key=lambda item: item[0].encode())
        return '{' + ','.join(go_json(key) + ':' + go_json(item) for key, item in items) + '}'
    raise TypeError(value)


def validate(layout_id, data):
    def fail(message):
        raise SystemExit(f'layout {layout_id}: {message}')
    template = data.get('template')
    if template not in TEMPLATE_EXCLUDED_KEYS:
        fail(f'unknown template "{template}"')
    if not data.get('name'):
        fail('missing name')
    keys = data.get('keys', {})
    for key, legends in keys.items():
        if key not in LAYOUT_KEYS or key in TEMPLATE_EXCLUDED_KEYS[template]:
            fail(f'key {key} is not on the {template} template')
        if len(legends) > len(LAYER_MODIFIERS):
            fail(f'key {key} has {len(legends)} layers')
        for legend in legends:
            if len(legend) > 1:
                fail(f'key {key} has legend "{legend}" with more than one character')
    for key, dead in data.get('dead', {}).items():
        for legend in dead:
            if not legend or legend not in keys.get(key, []):
                fail(f'dead key "{legend}" is not on key {key}')
    for char, key in data.get('prefer', {}).items():
        if char not in keys.get(key, []):
            fail(f'preferred key {key} has no "{char}"')
    dead_legends = {legend for dead in data.get('dead', {}).values() for legend in dead}
    for dead in data.get('compose', {}):
        if dead not in dead_legends:
            fail(f'compose table for "{dead}" has no dead key')


def chars_of(data):
    """JetKVM's LayoutFile.chars(): character -> list of (key, modifiers)."""
    keys = data.get('keys', {})
    dead_keys = data.get('dead', {})
    prefer = data.get('prefer', {})
    chars = {char: [(key, [])] for char, key in FIXED_CHARS.items()}
    dead_strokes = []
    for layer, modifiers in enumerate(LAYER_MODIFIERS):
        for key in TYPING_ORDER:
            legends = keys.get(key, [])
            if layer >= len(legends) or legends[layer] == '':
                continue
            legend = legends[layer]
            stroke = (key, modifiers)
            if legend in dead_keys.get(key, []):
                dead_strokes.append((legend, stroke))
                continue
            if legend in prefer and prefer[legend] != key:
                continue
            chars.setdefault(legend, [stroke])
    for legend, stroke in dead_strokes:
        table = data.get('compose', {}).get(legend, {})
        for base in sorted(table, key=str.encode):
            result = table[base]
            base_strokes = chars.get(base)
            if not base_strokes or len(base_strokes) != 1 or result in chars:
                continue
            chars[result] = [stroke, base_strokes[0]]
    return chars


def compositions_for(targets):
    """(base, mark) -> character and singleton -> character, for NFC to give characters of targets."""
    pairs = {}
    pending = sorted(targets)
    seen = set()
    while pending:
        char = pending.pop()
        if char in seen:
            continue
        seen.add(char)
        decomposition = unicodedata.decomposition(char)
        if not decomposition or decomposition.startswith('<'):
            continue
        parts = [chr(int(code, 16)) for code in decomposition.split()]
        if len(parts) == 2 and unicodedata.normalize('NFC', parts[0] + parts[1]) == char:
            pairs[(parts[0], parts[1])] = char
            pending.append(parts[0])
    singletons = {}
    bases = {base for base, _ in pairs}
    for code in range(0x110000):
        if 0xd800 <= code <= 0xdfff:
            continue
        char = chr(code)
        normal = unicodedata.normalize('NFC', char)
        if normal != char and normal in targets:
            singletons[char] = normal
        mark = unicodedata.normalize('NFD', char)
        if (len(mark) == 1 and mark != char and unicodedata.combining(mark) and
                any(unicodedata.normalize('NFC', base + char) in targets for base in bases)):
            singletons[char] = mark
    return pairs, singletons


def hid_codes():
    names = re.findall(r'^\s*"([A-Za-z0-9_]+)",$', KEY_NAMES.read_text(), re.M)
    codes = [int(code, 16) for code in re.findall(r'^\s*(0x[0-9a-f]{2}),', KEY_CODES.read_text(), re.M)]
    if len(names) != len(codes):
        raise SystemExit('keyboard_key_names.inc and keyboard_key_codes.inc differ in length')
    return dict(zip(names, codes))


def c_string(text):
    escaped = text.replace('\\', '\\\\').replace('"', '\\"')
    return '"' + ''.join(f'\\{ord(c):03o}' if ord(c) < 0x20 or ord(c) == 0x7f else c
                         for c in escaped) + '"'


def render(layouts_dir=LAYOUTS):
    codes = hid_codes()
    layouts = []
    for path in sorted(layouts_dir.glob('*.json')):
        layout_id = path.stem
        data = json.loads(path.read_text())
        validate(layout_id, data)
        chars = chars_of(data)
        for char in chars:
            if len(char) != 1:
                raise SystemExit(f'layout {layout_id}: character "{char}" is more than one code point')
        layouts.append((layout_id, data, chars))

    text = ('/* Generated by tools/keyboard_layouts/generate.py from components/control_protocol/keyboard_layouts;\n'
            ' * do not edit by hand. */\n')
    text += 'static const char *const s_stroke_key_names[] = {\n'
    text += ''.join(f'    "{key}",\n' for key in STROKE_KEYS) + '};\n'
    text += 'static const uint8_t s_stroke_key_codes[] = {\n'
    text += ''.join(f'    0x{codes[key]:02x},\n' for key in STROKE_KEYS) + '};\n'

    targets = set()
    for layout_id, data, chars in layouts:
        targets.update(chars)
        ident = layout_id.replace('-', '_')
        text += f'static const keyboard_char_t s_chars_{ident}[] = {{\n'
        for char in sorted(chars, key=ord):
            strokes = chars[char]
            keys = [STROKE_KEYS.index(key) for key, _ in strokes] + [NO_STROKE] * (2 - len(strokes))
            masks = [sum(MODIFIER_MASKS[name] for name in modifiers) for _, modifiers in strokes]
            masks += [0] * (2 - len(masks))
            text += (f'    {{0x{ord(char):04x}, {{{keys[0]}, {keys[1]}}}, '
                     f'{{0x{masks[0]:02x}, 0x{masks[1]:02x}}}}},\n')
        text += '};\n'

    text += 'static const keyboard_layout_t s_layouts[] = {\n'
    for layout_id, data, chars in layouts:
        ident = layout_id.replace('-', '_')
        head = ('{"id":' + go_json(layout_id) + ',"name":' + go_json(data['name']) +
                ',"template":' + go_json(data['template']) + ',"keys":' + go_json(data['keys']))
        if data.get('dead'):
            head += ',"dead":' + go_json(data['dead'])
        head += ',"chars":'
        text += (f'    {{{c_string(layout_id)}, {c_string(data["name"])},\n'
                 f'     {c_string(head)},\n'
                 f'     s_chars_{ident}, {len(chars)}U}},\n')
    text += '};\n'

    pairs, singletons = compositions_for(targets)
    text += 'static const keyboard_composition_t s_compositions[] = {\n'
    for (base, mark), char in sorted(pairs.items(), key=lambda item: (ord(item[0][0]), ord(item[0][1]))):
        text += f'    {{0x{ord(base):04x}, 0x{ord(mark):04x}, 0x{ord(char):04x}}},\n'
    text += '};\n'
    text += 'static const keyboard_singleton_t s_singletons[] = {\n'
    for source, char in sorted(singletons.items(), key=lambda item: ord(item[0])):
        text += f'    {{0x{ord(source):04x}, 0x{ord(char):04x}}},\n'
    return text + '};\n'


NO_STROKE = 0xff

if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--layouts', type=Path, default=LAYOUTS)
    parser.add_argument('--output', type=Path, default=OUTPUT)
    parser.add_argument('--check', action='store_true')
    args = parser.parse_args()
    text = render(args.layouts)
    if args.check:
        if not args.output.exists() or args.output.read_text() != text:
            sys.exit(f'{args.output} is not what the layout files give; run tools/keyboard_layouts/generate.py')
    else:
        args.output.write_text(text)
