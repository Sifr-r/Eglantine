#!/usr/bin/env python3

# SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

"""Contract tests enforcing parity between the canonical GPUI JSON protocol schema and all
three implementations: Rust GPUI (`session.rs`/`host_tool.rs`/`controller.rs`), C++ `yuzu_cmd`
(`gpui_session.cpp`), and C++ Dolphin (`src/emulation/dolphin/gpui_protocol.cpp`)."""

import json
import os
import re
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SCHEMA_PATH = os.path.join(
    ROOT, "docs", "content", "developer", "gpui-core-worker-protocol.schema.json"
)
RUST_SESSION = os.path.join(ROOT, "rust", "apps", "eglantine_gpui", "src", "session.rs")
RUST_HOST_TOOL = os.path.join(ROOT, "rust", "apps", "eglantine_gpui", "src", "host_tool.rs")
RUST_CONTROLLER = os.path.join(ROOT, "rust", "apps", "eglantine_gpui", "src", "controller.rs")
RUST_SWKBD = os.path.join(ROOT, "rust", "apps", "eglantine_gpui", "src", "software_keyboard.rs")
CPP_IPC_PIPE_H = os.path.join(ROOT, "src", "gpui_ipc", "gpui_pipe.h")
CPP_IPC_WIRE_CPP = os.path.join(ROOT, "src", "gpui_ipc", "gpui_wire.cpp")
CPP_YUZU_SESSION = os.path.join(ROOT, "src", "yuzu_cmd", "gpui_session.cpp")
CPP_YUZU_EVENT_SOURCES = [
    os.path.join(ROOT, "src", "yuzu_cmd", "gpui_session.cpp"),
    os.path.join(ROOT, "src", "yuzu_cmd", "yuzu.cpp"),
    os.path.join(ROOT, "src", "yuzu_cmd", "classic_session.cpp"),
    os.path.join(ROOT, "src", "yuzu_cmd", "libretro_session.cpp"),
]
CPP_DOLPHIN_PROTOCOL = os.path.join(ROOT, "src", "emulation", "dolphin", "gpui_protocol.cpp")
CPP_DOLPHIN_MAIN = os.path.join(ROOT, "src", "emulation", "dolphin", "main.cpp")

COMMAND_ENVELOPE_FIELDS = {"version", "id", "command"}
EVENT_ENVELOPE_FIELDS = {"version", "event"}


def read_text(path: str) -> str:
    with open(path, encoding="utf-8") as handle:
        return handle.read()


def pascal_to_snake(name: str) -> str:
    return re.sub(r"(?<!^)(?=[A-Z])", "_", name).lower()


def extract_balanced_block(text: str, open_pos: int, open_ch: str = "{", close_ch: str = "}") -> str:
    depth = 0
    in_string = False
    escape = False
    for idx in range(open_pos, len(text)):
        ch = text[idx]
        if in_string:
            if escape:
                escape = False
            elif ch == "\\":
                escape = True
            elif ch == '"':
                in_string = False
            continue
        if ch == '"':
            in_string = True
        elif ch == open_ch:
            depth += 1
        elif ch == close_ch:
            depth -= 1
            if depth == 0:
                return text[open_pos + 1 : idx]
    raise ValueError(f"Unclosed {open_ch!r} starting at {open_pos}")


def strip_line_comments(text: str) -> str:
    return re.sub(r"//[^\n]*", "", text)


def extract_rust_enum_variants(
    source: str, enum_name: str, struct_sources: list[str] | None = None
) -> dict[str, set[str]]:
    """Parse a serde snake_case enum into {wire_name: set(field_names)}, skipping #[serde(other)]."""
    match = re.search(rf"\benum\s+{re.escape(enum_name)}(?:<[^>]*>)?\s*\{{", source)
    if not match:
        raise AssertionError(f"Could not find Rust enum {enum_name}")
    body = strip_line_comments(extract_balanced_block(source, match.end() - 1))

    variants: dict[str, set[str]] = {}
    idx = 0
    pending_attrs: list[str] = []
    while idx < len(body):
        ws = re.match(r"[\s,]+", body[idx:])
        if ws:
            idx += ws.end()
            continue
        if body[idx:].startswith("#["):
            attr = extract_balanced_block(body, idx + 1, "[", "]")
            pending_attrs.append(attr)
            idx += len(attr) + 3
            continue
        ident = re.match(r"([A-Za-z_][A-Za-z0-9_]*)", body[idx:])
        if not ident:
            idx += 1
            continue
        name = ident.group(1)
        idx += ident.end()
        while idx < len(body) and body[idx].isspace():
            idx += 1

        fields: set[str] = set()
        if idx < len(body) and body[idx] == "{":
            struct_body = extract_balanced_block(body, idx, "{", "}")
            idx += len(struct_body) + 2
            fields = parse_rust_struct_field_names(struct_body)
        elif idx < len(body) and body[idx] == "(":
            tuple_body = extract_balanced_block(body, idx, "(", ")")
            idx += len(tuple_body) + 2
            inner_name = tuple_body.strip()
            if struct_sources and re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", inner_name):
                for struct_src in struct_sources:
                    if re.search(rf"\bstruct\s+{re.escape(inner_name)}\s*\{{", struct_src):
                        fields = extract_rust_struct_fields(struct_src, inner_name)
                        break

        if any("other" in attr for attr in pending_attrs):
            pending_attrs.clear()
            continue

        rename = None
        for attr in pending_attrs:
            r_match = re.search(r'rename\s*=\s*"([^"]+)"', attr)
            if r_match:
                rename = r_match.group(1)
        pending_attrs.clear()

        wire_name = rename if rename else pascal_to_snake(name)
        variants[wire_name] = fields
    return variants


def parse_rust_struct_field_names(body: str) -> set[str]:
    fields: set[str] = set()
    idx = 0
    pending_attrs: list[str] = []
    while idx < len(body):
        ws = re.match(r"[\s,]+", body[idx:])
        if ws:
            idx += ws.end()
            continue
        if body[idx:].startswith("#["):
            attr = extract_balanced_block(body, idx + 1, "[", "]")
            pending_attrs.append(attr)
            idx += len(attr) + 3
            continue
        field_match = re.match(r"(?:pub(?:\([^)]*\))?\s+)?([A-Za-z_][A-Za-z0-9_]*)\s*:", body[idx:])
        if not field_match:
            idx += 1
            continue
        raw_name = field_match.group(1)
        idx += field_match.end()
        # Advance past the field type to the next top-level comma.
        depth = 0
        while idx < len(body):
            ch = body[idx]
            if ch in "(<[{":
                depth += 1
            elif ch in ")>]}":
                depth -= 1
            elif ch == "," and depth == 0:
                idx += 1
                break
            idx += 1

        rename = None
        for attr in pending_attrs:
            r_match = re.search(r'rename\s*=\s*"([^"]+)"', attr)
            if r_match:
                rename = r_match.group(1)
        pending_attrs.clear()
        fields.add(rename if rename else raw_name)
    return fields


def extract_rust_struct_fields(source: str, struct_name: str) -> set[str]:
    match = re.search(rf"\bstruct\s+{re.escape(struct_name)}\s*\{{", source)
    if not match:
        raise AssertionError(f"Could not find Rust struct {struct_name}")
    body = strip_line_comments(extract_balanced_block(source, match.end() - 1))
    return parse_rust_struct_field_names(body)


def extract_rust_sent_commands(source: str) -> dict[str, set[str]]:
    """Extract all commands and extra payload keys sent via self.send / self.send_fields."""
    # Exclude #[cfg(test)] mod tests so test payloads don't mask production omissions.
    prod = source.split("#[cfg(test)]", 1)[0]
    commands: dict[str, set[str]] = {}

    for match in re.finditer(r'self\s*\.send\(\s*"([^"]+)"', prod):
        commands.setdefault(match.group(1), set())

    for match in re.finditer(r'self\s*\.send_fields\(\s*"([^"]+)"', prod):
        cmd_name = match.group(1)
        call_open = prod.find("(", match.start())
        call_body = extract_balanced_block(prod, call_open, "(", ")")
        json_match = re.search(r"serde_json::json!\(\s*\{", call_body)
        fields: set[str] = set()
        if json_match:
            obj_body = extract_balanced_block(call_body, json_match.end() - 1, "{", "}")
            fields.update(re.findall(r'"([a-zA-Z0-9_]+)"\s*:', obj_body))
        commands.setdefault(cmd_name, set()).update(fields)

    return commands


def extract_cpp_function_body(source: str, signature_regex: str) -> str:
    match = re.search(signature_regex, source)
    if not match:
        raise AssertionError(f"Could not find C++ function matching {signature_regex}")
    open_brace = source.find("{", match.end() - 1)
    return extract_balanced_block(source, open_brace, "{", "}")


def extract_cpp_state_names(source: str) -> set[str]:
    body = extract_cpp_function_body(source, r"StateName\s*\([^)]*\)\s*(?:noexcept\s*)?\{")
    return set(re.findall(r'return\s+"([a-z_]+)"\s*;', body))


def extract_cpp_if_chain_commands(
    body: str, cmd_var_regex: str, field_regex: str
) -> dict[str, set[str]]:
    """Extract {command_name: set(payload_fields)} from an if/else-if command dispatch chain."""
    commands: dict[str, set[str]] = {}
    branch_re = re.compile(rf"(?:if|else\s+if)\s*\(([^)]*{cmd_var_regex}[^)]*)\)\s*\{{")
    for match in branch_re.finditer(body):
        cond = match.group(1)
        cmd_names = re.findall(rf'{cmd_var_regex}\s*==\s*"([a-z0-9_]+)"', cond)
        if not cmd_names:
            continue
        branch_body = extract_balanced_block(body, match.end() - 1, "{", "}")
        fields = set(re.findall(field_regex, branch_body)) - COMMAND_ENVELOPE_FIELDS
        for name in cmd_names:
            commands.setdefault(name, set()).update(fields)
    return commands


def extract_json_keys_in_cpp_method(source: str, signature_regex: str) -> set[str]:
    body = extract_cpp_function_body(source, signature_regex)
    keys = set(re.findall(r'\{\s*"([a-z0-9_]+)"\s*,', body))
    keys.update(re.findall(r'\[\s*"([a-z0-9_]+)"\s*\]\s*=', body))
    return keys


class GpuiProtocolContractTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        with open(SCHEMA_PATH, encoding="utf-8") as handle:
            cls.schema = json.load(handle)
        cls.defs = cls.schema["$defs"]
        cls.rust_session = read_text(RUST_SESSION)
        cls.rust_host_tool = read_text(RUST_HOST_TOOL)
        cls.rust_controller = read_text(RUST_CONTROLLER)
        cls.rust_swkbd = read_text(RUST_SWKBD)
        cls.cpp_ipc_pipe_h = read_text(CPP_IPC_PIPE_H)
        cls.cpp_ipc_wire = read_text(CPP_IPC_WIRE_CPP)
        cls.cpp_yuzu = read_text(CPP_YUZU_SESSION)
        cls.cpp_dolphin = read_text(CPP_DOLPHIN_PROTOCOL)
        cls.cpp_dolphin_main = read_text(CPP_DOLPHIN_MAIN)

    def resolve_ref(self, ref: str) -> dict:
        self.assertTrue(ref.startswith("#/$defs/"), f"Unexpected $ref: {ref}")
        key = ref.removeprefix("#/$defs/")
        self.assertIn(key, self.defs, f"Unresolved $ref: {ref}")
        return self.defs[key]

    def schema_messages(self, group_key: str, discriminator: str) -> dict[str, dict]:
        out: dict[str, dict] = {}
        for entry in self.defs[group_key]["oneOf"]:
            spec = self.resolve_ref(entry["$ref"])
            name = spec["properties"][discriminator]["const"]
            self.assertNotIn(name, out, f"Duplicate {discriminator} in {group_key}: {name}")
            out[name] = spec
        return out

    def test_schema_structure_and_refs_are_valid(self) -> None:
        self.assertEqual(self.schema["x-protocol"]["version"], 1)
        self.assertEqual(self.defs["protocol_version"]["const"], 1)

        for group_key, disc, envelope in (
            ("session_command", "command", COMMAND_ENVELOPE_FIELDS),
            ("session_event", "event", EVENT_ENVELOPE_FIELDS),
            ("tool_event", "event", EVENT_ENVELOPE_FIELDS),
        ):
            msgs = self.schema_messages(group_key, disc)
            self.assertGreater(len(msgs), 0)
            for name, spec in msgs.items():
                with self.subTest(group=group_key, name=name):
                    self.assertEqual(spec["type"], "object")
                    self.assertIs(spec.get("additionalProperties"), False)
                    self.assertTrue(envelope.issubset(set(spec["required"])))
                    self.assertTrue(set(spec["required"]).issubset(set(spec["properties"])))
                    self.assertEqual(
                        spec["properties"]["version"], {"$ref": "#/$defs/protocol_version"}
                    )
                    self.assertIn("x-workers", spec)
                    self.assertTrue(set(spec["x-workers"]).issubset({"yuzu_cmd", "dolphin"}))

    def test_protocol_version_and_enums_match_across_all_implementations(self) -> None:
        version = self.schema["x-protocol"]["version"]
        self.assertRegex(self.rust_session, rf"const\s+PROTOCOL\s*:\s*u32\s*=\s*{version}\s*;")
        self.assertRegex(self.rust_controller, rf"const\s+BRIDGE_PROTOCOL_VERSION\s*:\s*u32\s*=\s*{version}\s*;")
        self.assertRegex(self.cpp_ipc_pipe_h, rf"ProtocolVersion\s*=\s*{version}\s*;")

        schema_states = set(self.defs["session_state"]["enum"])
        rust_states = set(extract_rust_enum_variants(self.rust_session, "State").keys())
        ipc_states = extract_cpp_state_names(self.cpp_ipc_pipe_h)

        self.assertEqual(rust_states, schema_states)
        self.assertEqual(ipc_states, schema_states)

        schema_tas = set(self.defs["tas_state"]["enum"])
        rust_tas = set(extract_rust_enum_variants(self.rust_session, "TasState").keys())
        self.assertEqual(rust_tas, schema_tas)

        schema_text_check = set(self.defs["swkbd_text_check_kind"]["enum"])
        rust_text_check = set(extract_rust_enum_variants(self.rust_swkbd, "SwkbdTextCheckKind").keys())
        self.assertEqual(rust_text_check, schema_text_check)

    def test_session_commands_match_schema_across_rust_yuzu_and_dolphin(self) -> None:
        schema_cmds = self.schema_messages("session_command", "command")

        # 1. Rust GPUI SessionCommand enum
        rust_cmds = extract_rust_enum_variants(self.rust_session, "SessionCommand")
        self.assertEqual(set(rust_cmds.keys()), set(schema_cmds.keys()))
        for name, fields in rust_cmds.items():
            with self.subTest(impl="rust", command=name):
                spec = schema_cmds[name]
                allowed = set(spec["properties"].keys()) - COMMAND_ENVELOPE_FIELDS
                required = set(spec["required"]) - COMMAND_ENVELOPE_FIELDS
                self.assertTrue(
                    fields.issubset(allowed),
                    f"Rust sends undeclared fields for {name}: {fields - allowed}",
                )
                self.assertTrue(
                    required.issubset(fields),
                    f"Rust omits required fields for {name}: {required - fields}",
                )

        # Shared C++ common command parser (gpui_wire.cpp)
        wire_parse_body = extract_cpp_function_body(
            self.cpp_ipc_wire, r"WireParseStatus\s+ParseCommonRequest\s*\([^)]*\)\s*\{"
        )
        wire_cmds_raw = extract_cpp_if_chain_commands(
            wire_parse_body,
            r"out\.command_name",
            r'(?:Parse(?:Int|Uint|Bool|String)Field|FindJsonField)\(\s*line\s*,\s*"([a-z0-9_]+)"',
        )
        wire_cmds = {cmd: set(fields) - COMMAND_ENVELOPE_FIELDS for cmd, fields in wire_cmds_raw.items()}

        # 2. C++ yuzu_cmd command parser
        yuzu_parse_body = extract_cpp_function_body(self.cpp_yuzu, r"void\s+Session::Parse\s*\([^)]*\)\s*\{")
        yuzu_cmds = extract_cpp_if_chain_commands(
            yuzu_parse_body,
            r"command",
            r'message(?:\.contains\(\s*"([a-z0-9_]+)"\s*\)|\[\s*"([a-z0-9_]+)"\s*\])',
        )
        # Normalize regex tuple groups from alternation
        yuzu_cmds_clean = dict(wire_cmds)
        for cmd, fields in yuzu_cmds.items():
            yuzu_cmds_clean[cmd] = {
                g for pair in fields for g in (pair if isinstance(pair, tuple) else (pair,)) if g
            } - COMMAND_ENVELOPE_FIELDS
        expected_yuzu = {
            name for name, spec in schema_cmds.items() if "yuzu_cmd" in spec["x-workers"]
        }
        self.assertEqual(set(yuzu_cmds_clean.keys()), expected_yuzu)
        for name, fields in yuzu_cmds_clean.items():
            with self.subTest(impl="yuzu_cmd", command=name):
                allowed = set(schema_cmds[name]["properties"].keys()) - COMMAND_ENVELOPE_FIELDS
                self.assertEqual(fields, allowed)

        # 3. C++ Dolphin command parser (delegates common commands to GpuiIpc::ParseCommonRequest)
        dolphin_parse_body = extract_cpp_function_body(
            self.cpp_dolphin, r"void\s+GpuiSession::ParseLine\s*\([^)]*\)\s*\{"
        )
        self.assertIn("GpuiIpc::ParseCommonRequest", dolphin_parse_body)
        dolphin_cmds = dict(wire_cmds)
        expected_dolphin = {
            name for name, spec in schema_cmds.items() if "dolphin" in spec["x-workers"]
        }
        self.assertEqual(set(dolphin_cmds.keys()), expected_dolphin)
        for name, fields in dolphin_cmds.items():
            with self.subTest(impl="dolphin", command=name):
                allowed = set(schema_cmds[name]["properties"].keys()) - COMMAND_ENVELOPE_FIELDS
                self.assertEqual(fields, allowed)

    def test_session_events_match_schema_across_rust_yuzu_and_dolphin(self) -> None:
        schema_events = self.schema_messages("session_event", "event")

        # 1. Rust GPUI WireEvent enum
        rust_events = extract_rust_enum_variants(
            self.rust_session, "WireEvent", struct_sources=[self.rust_session, self.rust_swkbd]
        )
        self.assertEqual(set(rust_events.keys()), set(schema_events.keys()))
        for name, fields in rust_events.items():
            with self.subTest(impl="rust", event=name):
                expected_fields = set(schema_events[name]["properties"].keys()) - EVENT_ENVELOPE_FIELDS
                self.assertEqual(fields, expected_fields)

        # Shared C++ wire event formatters (gpui_wire.cpp)
        wire_events: dict[str, set[str]] = {}
        for name, sig in (
            ("state", r"std::string\s+FormatStateEvent\s*\([^)]*\)\s*\{"),
            ("reply", r"std::string\s+FormatReply\s*\([^)]*\)\s*\{"),
            ("error", r"std::string\s+FormatError\s*\([^)]*\)\s*\{"),
        ):
            body = extract_cpp_function_body(self.cpp_ipc_wire, sig)
            wire_events[name] = set(re.findall(r'\\"([a-z0-9_]+)\\"\s*:', body))

        # 2. C++ yuzu_cmd emitted session events & payload keys
        for name, sig, formatter in (
            ("state", r"void\s+Session::SetState\s*\([^)]*\)\s*\{", "FormatStateEvent"),
            ("reply", r"void\s+Session::Reply\s*\([^)]*\)\s*\{", "FormatReply"),
            ("error", r"void\s+Session::Error\s*\([^)]*\)\s*\{", "FormatError"),
        ):
            with self.subTest(impl="yuzu_cmd", event=name):
                body = extract_cpp_function_body(self.cpp_yuzu, sig)
                self.assertIn(formatter, body)
                self.assertEqual(wire_events[name], set(schema_events[name]["properties"].keys()))

        yuzu_method_events = {
            "tas_status": r"void\s+Session::TasStatus\s*\([^)]*\)\s*\{",
            "swkbd_show": r"void\s+Session::ShowSoftwareKeyboard\s*\([^)]*\)\s*\{",
            "swkbd_text_check": r"void\s+Session::ShowSoftwareKeyboardTextCheck\s*\([^)]*\)\s*\{",
            "swkbd_close": r"void\s+Session::CloseSoftwareKeyboard\s*\([^)]*\)\s*\{",
        }
        for name, sig in yuzu_method_events.items():
            with self.subTest(impl="yuzu_cmd", event=name):
                emitted_keys = extract_json_keys_in_cpp_method(self.cpp_yuzu, sig)
                self.assertEqual(emitted_keys, set(schema_events[name]["properties"].keys()))

        yuzu_simple_events: set[str] = set()
        for path in CPP_YUZU_EVENT_SOURCES:
            yuzu_simple_events.update(re.findall(r'SendEvent\(\s*"([a-z0-9_]+)"\s*\)', read_text(path)))
        yuzu_session_simple = yuzu_simple_events - {"content_done"}
        self.assertEqual(
            {"state", "reply", "error"} | set(yuzu_method_events.keys()) | yuzu_session_simple,
            {name for name, spec in schema_events.items() if "yuzu_cmd" in spec["x-workers"]},
        )

        # 3. C++ Dolphin emitted session events & payload keys
        dolphin_events: dict[str, set[str]] = {}
        for name, sig, formatter in (
            ("state", r"void\s+GpuiSession::SetState\s*\([^)]*\)\s*\{", "FormatStateEvent"),
            ("reply", r"void\s+GpuiSession::Reply\s*\([^)]*\)\s*\{", "FormatReply"),
            ("error", r"void\s+GpuiSession::Error\s*\([^)]*\)\s*\{", "FormatError"),
        ):
            body = extract_cpp_function_body(self.cpp_dolphin, sig)
            self.assertIn(formatter, body)
            dolphin_events[name] = wire_events[name]
        for simple in re.findall(
            r'SendEvent\(\s*"([a-z0-9_]+)"\s*\)', self.cpp_dolphin + "\n" + self.cpp_dolphin_main
        ):
            dolphin_events[simple] = set(EVENT_ENVELOPE_FIELDS)

        expected_dolphin = {
            name for name, spec in schema_events.items() if "dolphin" in spec["x-workers"]
        }
        self.assertEqual(set(dolphin_events.keys()), expected_dolphin)
        for name, keys in dolphin_events.items():
            with self.subTest(impl="dolphin", event=name):
                self.assertEqual(keys, set(schema_events[name]["properties"].keys()))

    def test_tool_and_bridge_events_match_schema(self) -> None:
        tool_events = self.schema_messages("tool_event", "event")

        # Rust host_tool.rs (library/content tools)
        host_tool_variants = extract_rust_enum_variants(self.rust_host_tool, "Event")
        game_fields = extract_rust_struct_fields(self.rust_host_tool, "GameEvent")
        self.assertEqual(
            game_fields,
            set(tool_events["game"]["properties"].keys()) - EVENT_ENVELOPE_FIELDS,
        )
        self.assertEqual(
            host_tool_variants["library_done"],
            set(tool_events["library_done"]["properties"].keys()) - EVENT_ENVELOPE_FIELDS,
        )
        self.assertIn("content_done", host_tool_variants)
        self.assertEqual(host_tool_variants["content_done"], set())

        # Rust controller.rs (Switch 2 controller bridge)
        bridge_variants = extract_rust_enum_variants(self.rust_controller, "BridgeWireEvent")
        for name in ("controller", "controller_input"):
            with self.subTest(impl="rust_controller", event=name):
                self.assertEqual(
                    bridge_variants[name],
                    set(tool_events[name]["properties"].keys()) - EVENT_ENVELOPE_FIELDS,
                )

        # C++ yuzu_cmd emitters for tool/bridge events
        for name, sig in (
            ("game", r"void\s+Session::Game\s*\([^)]*\)\s*\{"),
            ("library_done", r"void\s+Session::LibraryDone\s*\([^)]*\)\s*\{"),
            ("controller", r"void\s+Session::ControllerState\s*\([^)]*\)\s*\{"),
            ("controller_input", r"void\s+Session::ControllerInput\s*\([^)]*\)\s*\{"),
        ):
            with self.subTest(impl="yuzu_cmd_tool", event=name):
                emitted_keys = extract_json_keys_in_cpp_method(self.cpp_yuzu, sig)
                self.assertEqual(emitted_keys, set(tool_events[name]["properties"].keys()))


if __name__ == "__main__":
    unittest.main()
