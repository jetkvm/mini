"""tools/keyboard_layouts/generate.py: the committed table, and the rules of
JetKVM's internal/keyboard/layout.go on layout files that the test writes."""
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
            dead={"BracketLeft": ["^"]},
            compose={"^": {"e": "ê", "E": "Ê", "a": "à", " ": "^"}}))
        self.assertNotIn("^", chars)
        self.assertEqual(chars["ê"], [("BracketLeft", []), ("KeyE", [])])
        self.assertEqual(chars["Ê"], [("BracketLeft", []), ("KeyE", ["ShiftLeft"])])
        self.assertEqual(chars["à"], [("Quote", [])])

    def test_enter_tab_and_backspace_are_on_every_layout(self):
        chars = generate.chars_of(layout())
        self.assertEqual(chars, {"\n": [("Enter", [])], "\t": [("Tab", [])], "\b": [("Backspace", [])]})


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

    def test_the_table_has_each_character_with_its_keys_and_modifiers(self):
        (self.tmp / "xx-XX.json").write_text(json.dumps(layout(
            keys={"KeyQ": ["q", "Q", "@"], "BracketLeft": ["^"]},
            dead={"BracketLeft": ["^"]}, compose={"^": {"q": "ʠ"}})))
        output = self.tmp / "table.h"
        result = self.run_script("--layouts", str(self.tmp), "--output", str(output))
        self.assertEqual(result.returncode, 0, result.stderr)
        table = output.read_text()
        q, bracket = generate.STROKE_KEYS.index("KeyQ"), generate.STROKE_KEYS.index("BracketLeft")
        self.assertIn(f"{{0x0040, {{{q}, 255}}, {{0x40, 0x00}}}}", table)
        self.assertIn(f"{{0x0051, {{{q}, 255}}, {{0x02, 0x00}}}}", table)
        self.assertIn(f"{{0x02a0, {{{bracket}, {q}}}, {{0x00, 0x00}}}}", table)
        self.assertIn('\\"dead\\":{\\"BracketLeft\\":[\\"^\\"]},\\"chars\\":', table)


if __name__ == "__main__":
    unittest.main()
