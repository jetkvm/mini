"""tools/keyboard_layouts/generate.py: the committed table, the rules of
JetKVM's internal/keyboard/layout.go on layout files that the test writes, and
the characters of each layout typed on the key tables of Linux (xkb) and
macOS in tools/keyboard_layouts/linux.json and macos.json."""
import importlib.util
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

SCRIPT = Path(__file__).parents[1] / "keyboard_layouts/generate.py"
spec = importlib.util.spec_from_file_location("generate_keyboard_layouts", SCRIPT)
generate = importlib.util.module_from_spec(spec)
spec.loader.exec_module(generate)


def layout(**fields):
    return {"name": "Test", "template": "iso", "keys": {}, **fields}


class CharsTest(unittest.TestCase):
    def test_a_letter_key_wins_over_an_earlier_key_with_the_same_legend(self):
        chars = generate.chars_of(layout(keys={"Digit1": ["q"], "KeyQ": ["q", "Q"]}))
        self.assertEqual(chars["q"], [("KeyQ", [])])
        self.assertEqual(chars["Q"], [("KeyQ", ["ShiftLeft"])])

    def test_a_lower_layer_wins_and_prefer_names_the_key(self):
        chars = generate.chars_of(layout(
            keys={"KeyA": ["a", "A", "@"], "Digit2": ["2", "@"], "Digit9": ["9", ")", "{"], "Quote": ["{"]},
            prefer={"{": "Digit9"}))
        self.assertEqual(chars["@"], [("Digit2", ["ShiftLeft"])])
        self.assertEqual(chars["{"], [("Digit9", ["AltRight"])])

    def test_a_dead_key_composes_with_a_base_of_one_stroke(self):
        chars = generate.chars_of(layout(
            keys={"BracketLeft": ["^"], "KeyE": ["e", "E"], "KeyA": ["a"], "Quote": ["à"]},
            dead={"BracketLeft": [0]},
            compose={"^": {"e": "ê", "E": "Ê", "a": "à", " ": "^"}}))
        self.assertNotIn("^", chars)
        self.assertEqual(chars["ê"], [("BracketLeft", []), ("KeyE", [])])
        self.assertEqual(chars["Ê"], [("BracketLeft", []), ("KeyE", ["ShiftLeft"])])
        self.assertEqual(chars["à"], [("Quote", [])])

    def test_a_dead_layer_leaves_a_literal_on_another_layer_of_its_key(self):
        chars = generate.chars_of(layout(
            template="ansi",
            keys={"Backquote": ["`", "~", "`"], "KeyE": ["e", "E"], "Space": [" "]},
            dead={"Backquote": [2]},
            compose={"`": {" ": "`", "e": "è"}}))
        self.assertEqual(chars["`"], [("Backquote", [])])
        self.assertEqual(chars["è"], [("Backquote", ["AltRight"]), ("KeyE", [])])

    def test_a_dead_key_can_follow_a_dead_key(self):
        chars = generate.chars_of(layout(
            keys={"Equal": ["´", "`"], "KeyA": ["a", "A"], "Space": [" "]},
            dead={"Equal": [0, 1]},
            compose={"´": {" ": "'", "´": "´", "a": "á"}, "`": {"´": "x", "a": "à"}}))
        self.assertEqual(chars["´"], [("Equal", []), ("Equal", [])])
        self.assertEqual(chars["'"], [("Equal", []), ("Space", [])])
        self.assertEqual(chars["x"], [("Equal", ["ShiftLeft"]), ("Equal", [])])

    def test_enter_tab_and_backspace_are_on_every_layout(self):
        chars = generate.chars_of(layout())
        self.assertEqual(chars, {"\n": [("Enter", [])], "\t": [("Tab", [])], "\b": [("Backspace", [])]})


class ValidateTest(unittest.TestCase):
    def test_bad_files_are_refused(self):
        bad = {
            "dead layer without legend": layout(keys={"KeyA": ["a"]}, dead={"KeyA": [1]}),
            "negative dead layer": layout(keys={"KeyA": ["a"]}, dead={"KeyA": [-1]}),
            "dead layer of an empty legend": layout(keys={"KeyA": ["a", ""]}, dead={"KeyA": [1]}),
            "compose without dead": layout(keys={"KeyA": ["a"]}, compose={"^": {"a": "â"}}),
            "compose for a literal": layout(keys={"KeyA": ["a"], "Digit6": ["^"]}, compose={"^": {"a": "â"}}),
            "preferred key lacks char": layout(keys={"KeyA": ["a"]}, prefer={"b": "KeyA"}),
        }
        for name, data in bad.items():
            with self.subTest(name), self.assertRaises(SystemExit):
                generate.validate("xx-XX", data)

    def test_a_good_file_passes(self):
        generate.validate("xx-XX", layout(keys={"KeyA": ["a"], "Digit6": ["^"]},
                                          dead={"Digit6": [0]}, compose={"^": {"a": "â"}}))


class CompositionsTest(unittest.TestCase):
    def test_a_mark_with_a_canonical_form_maps_to_it_when_it_composes(self):
        pairs, singletons = generate.compositions_for({"\u00e9", "e"})
        self.assertEqual(pairs[("e", "\u0301")], "\u00e9")
        self.assertEqual(singletons["\u0341"], "\u0301")
        self.assertNotIn("\u0340", singletons)


class CStringTest(unittest.TestCase):
    def test_a_name_with_control_characters_compiles_to_the_same_bytes(self):
        text = 'Custom\nlayout\r\t"q" \\ \x01\x7f 1 \u00e9'
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "name.c"
            source.write_text(
                "#include <stdio.h>\nint main(void) { fputs(" + generate.c_string(text) +
                ", stdout); return 0; }\n", encoding="utf-8")
            binary = Path(tmp) / "name"
            subprocess.run(["cc", "-o", str(binary), str(source)], check=True)
            out = subprocess.run([str(binary)], check=True, capture_output=True).stdout
        self.assertEqual(out, text.encode("utf-8"))


class GoJsonTest(unittest.TestCase):
    def test_strings_are_escaped_as_go_writes_them(self):
        self.assertEqual(generate.go_json("<a&b> \"\\\x01\n"),
                         '"\\u003ca\\u0026b\\u003e\\u2028\\"\\\\\\u0001\\n"')

    def test_map_keys_are_in_byte_order(self):
        self.assertEqual(generate.go_json({"b": ["ä"], "B": [], "a": []}),
                         '{"B":[],"a":[],"b":["ä"]}')


class GenerateTest(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp())
        self.addCleanup(subprocess.run, ["rm", "-rf", str(self.tmp)])

    def run_script(self, *args):
        return subprocess.run([sys.executable, str(SCRIPT), *args], capture_output=True, text=True, timeout=120)

    def test_the_committed_table_is_what_the_layout_files_give(self):
        result = self.run_script("--check")
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_a_key_that_is_not_on_the_template_is_refused(self):
        (self.tmp / "xx-XX.json").write_text(json.dumps(layout(template="ansi", keys={"IntlBackslash": ["<"]})))
        result = self.run_script("--layouts", str(self.tmp), "--output", str(self.tmp / "table.h"))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("IntlBackslash is not on the ansi template", result.stderr)

    def write(self, name, data):
        path = self.tmp / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(data))

    def test_the_table_has_each_character_with_its_keys_and_modifiers(self):
        self.write("xx-XX.json", layout(
            keys={"KeyQ": ["q", "Q", "@"], "BracketLeft": ["^"]},
            dead={"BracketLeft": [0]}, compose={"^": {"q": "ʠ"}}))
        self.write("linux/xx-XX.json", layout(keys={"KeyQ": ["q", "Q", "€"]}))
        output = self.tmp / "table.h"
        result = self.run_script("--layouts", str(self.tmp), "--output", str(output))
        self.assertEqual(result.returncode, 0, result.stderr)
        table = output.read_text()
        q, bracket = generate.STROKE_KEYS.index("KeyQ"), generate.STROKE_KEYS.index("BracketLeft")
        self.assertIn(f"{{0x0040, {{0x{q | 0x80:02x}, 0x3f}}}}", table)
        self.assertIn(f"{{0x0051, {{0x{q | 0x40:02x}, 0x3f}}}}", table)
        self.assertIn(f"{{0x02a0, {{0x{bracket:02x}, 0x{q:02x}}}}}", table)
        self.assertIn(f"{{0x20ac, {{0x{q | 0x80:02x}, 0x3f}}}}", table)
        self.assertIn("{s_linux_layouts, 1U},\n    {NULL, 0U},\n};", table)

    def test_a_system_file_needs_a_windows_file(self):
        self.write("xx-XX.json", layout(keys={"KeyQ": ["q"]}))
        self.write("macos/yy-YY.json", layout(keys={"KeyQ": ["q"]}))
        result = self.run_script("--layouts", str(self.tmp), "--output", str(self.tmp / "table.h"))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("macos layout yy-YY has no Windows layout", result.stderr)

    def test_a_system_file_that_types_as_windows_is_refused(self):
        self.write("xx-XX.json", layout(keys={"KeyQ": ["q"]}))
        self.write("linux/xx-XX.json", layout(name="Other", keys={"KeyQ": ["q"]}))
        result = self.run_script("--layouts", str(self.tmp), "--output", str(self.tmp / "table.h"))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("linux layout xx-XX types as the Windows layout does", result.stderr)


SYSTEM_IDS = {
    "cs-CZ": ("cz", "Czech"), "da-DK": ("dk", "Danish"), "de-CH": ("ch", "SwissGerman"),
    "de-DE": ("de", "German"), "en-CA": ("ca:multix", "Canadian-CSA"), "en-UK": ("gb", "British"),
    "en-US": ("us", "US"), "es-ES": ("es", "Spanish-ISO"), "fr-CA": ("ca", "CanadianFrench-PC"),
    "fr-CH": ("ch:fr", "SwissFrench"), "fr-FR": ("fr", "French"), "hu-HU": ("hu", "Hungarian"),
    "it-IT": ("it", "Italian-Pro"), "ja-JP": ("jp", None), "nb-NO": ("no", "Norwegian"),
    "nl-BE": ("be", "Belgian"), "pl-PL": ("pl", "PolishPro"), "pt-PT": ("pt", "Portuguese"),
    "ru-RU": ("ru", "Russian"), "sl-SI": ("si", "Slovenian"), "sv-SE": ("se", "Swedish-Pro"),
}


def typing_layouts():
    systems = generate.load(generate.LAYOUTS)
    windows = {layout_id: (data, chars) for layout_id, data, chars in systems["windows"]}
    out = {}
    for system in generate.SYSTEMS:
        own = {layout_id: (data, chars) for layout_id, data, chars in systems[system]}
        for layout_id in windows:
            out[(system, layout_id)] = own.get(layout_id, windows[layout_id])
    return out


def stroke_name(key, modifiers):
    return f"{key}|{('ShiftLeft' in modifiers) | ('AltRight' in modifiers) << 1}"


def replay(table, strokes):
    out, pending = "", None
    for key, modifiers in strokes:
        name = stroke_name(key, modifiers)
        if pending:
            result = table["pairs"].get(pending, {}).get(name)
            if result is None:
                return out, False
            out, pending = out + result, None
            continue
        layer = int(name.split("|")[1])
        legends = table["keys"].get(key, [])
        if layer >= len(legends) or not legends[layer]:
            return out, False
        if layer in table.get("dead", {}).get(key, []):
            pending = name
            continue
        out += legends[layer]
    return out, pending is None


def typable(table, template):
    def on_template(key):
        return key in generate.LAYOUT_KEYS and key not in generate.TEMPLATE_EXCLUDED_KEYS[template]
    chars = {}
    for key, legends in table["keys"].items():
        for layer, legend in enumerate(legends):
            if not on_template(key) or not legend:
                continue
            if layer not in table.get("dead", {}).get(key, []):
                chars[legend] = f"{key}|{layer}"
                continue
            for following, result in table["pairs"].get(f"{key}|{layer}", {}).items():
                if on_template(following.split("|")[0]):
                    chars[result] = f"{key}|{layer} {following}"
    return chars


class SystemTablesTest(unittest.TestCase):
    def test_every_character_types_itself_on_its_system(self):
        layouts = typing_layouts()
        dumps = {system: json.loads((SCRIPT.parent / f"{system}.json").read_text())["layouts"]
                 for system in ("linux", "macos")}
        checked = 0
        for column, system in enumerate(("linux", "macos")):
            for layout_id, ids in SYSTEM_IDS.items():
                if ids[column] is None:
                    continue
                data, chars = layouts[(system, layout_id)]
                table = dumps[system][ids[column]]
                for char, strokes in chars.items():
                    if char in generate.FIXED_CHARS:
                        continue
                    with self.subTest(system=system, layout=layout_id, char=char):
                        self.assertEqual(replay(table, strokes), (char, True))
                    checked += 1
                for char, strokes in typable(table, data["template"]).items():
                    with self.subTest(system=system, layout=layout_id, missing=char):
                        self.assertIn(char, chars, f"the system types it with {strokes}")
        self.assertGreater(checked, 10000)

    def test_a_layout_typed_on_the_other_system_fails_the_replay(self):
        layouts = typing_layouts()
        table = json.loads((SCRIPT.parent / "macos.json").read_text())["layouts"]["German"]
        data, chars = layouts[("windows", "de-DE")]
        self.assertNotEqual(replay(table, chars["@"]), ("@", True))


DUMP = r"""
#include <stdio.h>
#include <stdlib.h>
#include "jetkvm_keyboard_layout.h"
int main(void)
{
    for (int system = 0; system < 3; ++system) {
        for (size_t i = 0; i < jetkvm_keyboard_layout_count(); ++i) {
            const jetkvm_keyboard_layout_t *layout = jetkvm_keyboard_layout_on_system(
                jetkvm_keyboard_layout_at(i), (jetkvm_keyboard_system_t)system);
            size_t length = jetkvm_keyboard_layout_json(layout, NULL, 0);
            char *json = malloc(length + 1);
            if (!json || jetkvm_keyboard_layout_json(layout, json, length + 1) != length) {
                return 1;
            }
            printf("%s %s %s\n", jetkvm_keyboard_system_name((jetkvm_keyboard_system_t)system),
                   jetkvm_keyboard_layout_id(jetkvm_keyboard_layout_at(i)), json);
            free(json);
        }
    }
    return 0;
}
"""


def go_layout_json(layout_id, data, chars):
    strokes = {char: [{"key": key, **({"modifiers": modifiers} if modifiers else {})}
                      for key, modifiers in sequence] for char, sequence in chars.items()}
    dead = (',"dead":' + generate.go_json(data["dead"])) if data.get("dead") else ""
    return ('{"id":' + generate.go_json(layout_id) + ',"name":' + generate.go_json(data["name"]) +
            ',"template":' + generate.go_json(data["template"]) + ',"keys":' + generate.go_json(data["keys"]) +
            dead + ',"chars":' + generate.go_json(strokes) + '}')


class FirmwareJsonTest(unittest.TestCase):
    def test_the_firmware_writes_each_layout_as_jetkvm_does(self):
        root = SCRIPT.parents[2]
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "dump.c"
            source.write_text(DUMP)
            binary = Path(tmp) / "dump"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-I", str(root / "components/control_protocol/include"),
                            str(source), str(root / "components/control_protocol/keyboard_layouts.c"),
                            "-o", str(binary)], check=True)
            lines = subprocess.run([str(binary)], check=True, capture_output=True,
                                   text=True).stdout.splitlines()
        layouts = typing_layouts()
        written = {}
        for line in lines:
            system, layout_id, text = line.split(" ", 2)
            written[(system, layout_id)] = text
        self.assertEqual(set(written), set(layouts))
        for (system, layout_id), (data, chars) in layouts.items():
            with self.subTest(system=system, layout=layout_id):
                self.assertEqual(written[(system, layout_id)], go_layout_json(layout_id, data, chars))


if __name__ == "__main__":
    unittest.main()
