#!/usr/bin/env python3
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[3]
REFERENCE = ROOT / "docs" / "api.md"
START = "<!-- methods:start -->"
END = "<!-- methods:end -->"


def names(source: str, table: str) -> list[str]:
    body = re.search(r"\b%s\[\] = \{(.*?)\n\};" % re.escape(table), source, re.S)
    assert body, f"no table {table}"
    return re.findall(r'"(\w+)"', re.sub(r"/\*.*?\*/", "", body.group(1), flags=re.S))


def sections() -> str:
    control = (ROOT / "components/control_protocol/jetkvm_control.c").read_text()
    core = (ROOT / "components/jetkvm_api/api_core.c").read_text()
    methods = set(names(control, "s_rpc_methods"))
    assert len(methods) > 100, "the method table was not read"
    listed = {
        "View": names(core, "s_view_methods"),
        "Control": names(core, "s_input_methods") + names(core, "s_control_methods"),
        "Certificate": names(core, "s_certificate_methods"),
        "Web UI only": names(core, "s_web_ui_methods"),
    }
    # JetKVM has methods that the Mini does not have; a role table that names
    # one changes nothing.
    by_role = {role: sorted(methods.intersection(found), key=str.lower)
               for role, found in listed.items()}
    taken = set().union(*by_role.values())
    by_role["Admin"] = sorted(methods - taken, key=str.lower)
    for role in ("View", "Control", "Certificate", "Web UI only"):
        assert by_role[role], f"no method has the role {role}"
    lines = []
    for role in ("View", "Control", "Admin", "Certificate", "Web UI only"):
        lines += [f"### {role}", "", ", ".join(f"`{name}`" for name in by_role[role]), ""]
    return "\n".join(lines)


def main() -> None:
    text = REFERENCE.read_text()
    assert text.count(START) == 1 and text.count(END) == 1, "docs/api.md has no method lists"
    head, rest = text.split(START)
    current, tail = rest.split(END)
    wanted = "\n" + sections()
    if "--update" in sys.argv:
        REFERENCE.write_text(head + START + wanted + END + tail)
        return
    assert current == wanted, (
        "docs/api.md does not match the method table. Run "
        "components/jetkvm_api/tests/test_api_reference.py --update")
    print("API reference lists every method under its role: OK")


if __name__ == "__main__":
    main()
