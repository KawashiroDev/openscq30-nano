#!/usr/bin/env python3
"""Turn OpenSCQ30's device tests into C test cases for this port.

OpenSCQ30 tests each Soundcore model by feeding a test device real state packets and checking the
settings it shows (assert_setting_values) and the packets it sends when a setting changes
(assert_set_settings_response). This reads those tests from the Rust source and writes them out as
tests/openscq30_cases.h, so `make test` checks this port against the same packets and expectations.

Tests that build their packets in code (struct literals, loops) cannot be read this way; they are
listed as skipped on stderr.

usage: extract_tests.py <path to OpenSCQ30> > tests/openscq30_cases.h
SPDX-License-Identifier: GPL-3.0-or-later
"""
import os
import re
import sys


def parse_int(tok):
    tok = tok.strip().replace("_", "")
    tok = re.sub(r"(u8|i8|u16|i16|u32|i32|usize)$", "", tok)
    if tok.startswith(("0x", "0X")):
        return int(tok, 16)
    if tok.startswith("0b"):
        return int(tok[2:], 2)
    if tok.startswith("b'") and tok.endswith("'"):
        return ord(tok[2:-1])
    return int(tok)


def strip_comments(src):
    src = re.sub(r"/\*.*?\*/", "", src, flags=re.S)
    return re.sub(r"//[^\n]*", "", src)


def matching(src, i, open_ch, close_ch):
    """Index just past the bracket that closes the one at src[i]."""
    depth = 0
    in_str = False
    j = i
    while j < len(src):
        c = src[j]
        if in_str:
            if c == "\\":
                j += 1
            elif c == '"':
                in_str = False
        elif c == '"':
            in_str = True
        elif c == open_ch:
            depth += 1
        elif c == close_ch:
            depth -= 1
            if depth == 0:
                return j + 1
        j += 1
    raise ValueError("unbalanced")


def split_top(s, sep=","):
    out, depth, cur, in_str = [], 0, [], False
    for c in s:
        if in_str:
            cur.append(c)
            if c == '"':
                in_str = False
            continue
        if c == '"':
            in_str = True
        elif c in "([{":
            depth += 1
        elif c in ")]}":
            depth -= 1
        if c == sep and depth == 0:
            out.append("".join(cur))
            cur = []
        else:
            cur.append(c)
    if "".join(cur).strip():
        out.append("".join(cur))
    return [x.strip() for x in out]


def byte_list(body):
    """[1, 2, 0x03] or vec![...] contents -> list of ints, or None if not plain literals."""
    out = []
    for tok in split_top(body):
        if not tok:
            continue
        m = re.fullmatch(r"\[\s*(\w+)\s*;\s*(\w+)\s*\]", tok)
        if m:
            return None
        try:
            out.append(parse_int(tok))
        except ValueError:
            return None
    return out


class Ctx:
    def __init__(self, src):
        self.consts = {}
        for m in re.finditer(r"const\s+(\w+)\s*:\s*\[u8\s*;\s*\d+\]\s*=\s*\[", src):
            start = m.end() - 1
            end = matching(src, start, "[", "]")
            vals = byte_list(src[start + 1:end - 1])
            if vals is not None:
                self.consts[m.group(1)] = vals

    def bytes_expr(self, expr, local):
        """A Rust expression for packet bytes -> list, or None."""
        expr = expr.strip()
        if expr.startswith("&"):
            expr = expr[1:].strip()
        m = re.fullmatch(r"vec!\s*\[(.*)\]", expr, re.S)
        if m:
            return byte_list(m.group(1))
        m = re.fullmatch(r"\[(.*)\]", expr, re.S)
        if m:
            return byte_list(m.group(1))
        m = re.fullmatch(r"(\w+)(?:\.to_vec\(\)|\.into\(\))?", expr)
        if m:
            name = m.group(1)
            if name in local:
                return list(local[name])
            if name in self.consts:
                return list(self.consts[name])
        return None


# Command constants the tests use by name.
NAMED_COMMANDS = {"REQUEST_VOICE_PROMPT_COMMAND": (0x01, 0x10)}


def parse_cmd(s):
    m = re.search(r"Command\(\[\s*(\w+)\s*,\s*(\w+)\s*\]\)", s)
    if not m:
        for name, cmd in NAMED_COMMANDS.items():
            if re.search(r"\b" + name + r"\b", s):
                return cmd
        return None
    return parse_int(m.group(1)), parse_int(m.group(2))


def parse_value(expr):
    """The value side of (SettingId::X, value) -> ('s', str) / ('i', int) / ('b', bool) / ('none',) /
    ('v', [ints]) or None."""
    e = expr.strip().rstrip(",").strip()
    for _ in range(3):
        e = re.sub(r"\.into\(\)$", "", e).strip()
        e = re.sub(r"^settings::", "", e)
        m = re.fullmatch(r"(?:Value::(?:from|I16Vec|OptionalString|String)|Cow::from)\((.*)\)", e, re.S)
        if m:
            e = m.group(1).strip()
    m = re.fullmatch(r"Some\((.*)\)", e, re.S)
    if m:
        e = 'Some(' + re.sub(r"\.into\(\)$", "", m.group(1).strip()) + ')'
    m = re.fullmatch(r"vec!\s*\[\s*(-?\w+)\s*;\s*(\w+)\s*\]", e)
    if m:
        return ("v", [parse_int(m.group(1))] * parse_int(m.group(2)))
    m = re.fullmatch(r'Some\("([^"]*)"\)', e)
    if m:
        return ("s", m.group(1))
    if re.fullmatch(r"None(::<[^>]*>)?", e):
        return ("none",)
    m = re.fullmatch(r'"([^"]*)"', e)
    if m:
        return ("s", m.group(1))
    if e in ("true", "false"):
        return ("b", e == "true")
    m = re.fullmatch(r"vec!\s*\[(.*)\]", e, re.S)
    if m:
        vals = []
        for tok in split_top(m.group(1)):
            try:
                vals.append(parse_int(tok))
            except ValueError:
                return None
        return ("v", vals)
    m = re.fullmatch(r"\(?(-?\s*[0-9_]+)(?:i32|u8|i16|u16)?\)?", e)
    if m:
        return ("i", int(m.group(1).replace(" ", "")))
    return None


def setting_pairs(text):
    out = []
    for item in split_top(text):
        m = re.fullmatch(r"\(\s*SettingId::(\w+)\s*,(.*)\)", item, re.S)
        if not m:
            return None
        v = parse_value(m.group(2))
        if v is None:
            return None
        out.append((m.group(1), v))
    return out


def call_args(body, name, with_pos=False):
    """Yield the argument text of every name(...) call in body (with its position if with_pos)."""
    for m in re.finditer(r"\." + name + r"\s*\(", body):
        start = m.end() - 1
        end = matching(body, start, "(", ")")
        yield (m.start(), body[start + 1:end - 1]) if with_pos else body[start + 1:end - 1]


def helper_responses(src, ctx):
    """async fn new_device(state_update_body: &[u8]) helpers: name -> (param, {cmd: bytes-expr})."""
    helpers = {}
    for m in re.finditer(r"(?:async\s+)?fn\s+(\w+)\s*\(\s*(\w+)\s*:\s*&\[u8\]\s*\)[^{]*\{", src):
        start = m.end() - 1
        end = matching(src, start, "{", "}")
        body = src[start:end]
        if "TestSoundcoreDevice" in body:
            helpers[m.group(1)] = (m.group(2), body)
    return helpers


def responses_in(body, ctx, local):
    """Inbound packets the test device answers with: {(c0, c1): bytes}."""
    out = {}
    for m in re.finditer(r"Inbound::new\s*\(", body):
        start = m.end() - 1
        end = matching(body, start, "(", ")")
        args = split_top(body[start + 1:end - 1])
        if len(args) != 2:
            continue
        cmd = parse_cmd(args[0])
        if cmd is None:
            continue
        data = ctx.bytes_expr(args[1], local)
        if data is None:
            return None
        out[cmd] = data
    return out


def parse_test(name, body, ctx, helpers, model):
    local = {}
    # let mut x = CONST; and simple mutations x[i] = v;
    for m in re.finditer(r"let\s+(?:mut\s+)?(\w+)\s*(?::[^=]+)?=\s*([^;]+);", body):
        val = ctx.bytes_expr(m.group(2), local)
        if val is not None:
            local[m.group(1)] = val
    for m in re.finditer(r"(\w+)\[(\w+)\]\s*=\s*(\w+)\s*;", body):
        if m.group(1) in local:
            local[m.group(1)][parse_int(m.group(2))] = parse_int(m.group(3))

    responses = None
    if "TestSoundcoreDevice::new" in body:
        responses = responses_in(body, ctx, local)
    else:
        for hname, (param, hbody) in helpers.items():
            m = re.search(r"\b" + hname + r"\s*\(\s*&?\s*([^)]*)\)", body)
            if m:
                arg = ctx.bytes_expr(m.group(1), local)
                if arg is None:
                    return None, "helper argument"
                responses = responses_in(hbody, ctx, {param: arg})
                break
    if not responses or (1, 1) not in responses:
        return None, "no state packet"
    case = {"name": name, "model": model, "responses": responses, "values": [], "sets": []}
    # Checks and changes in the order the test makes them: checks before the first change go in
    # "values", checks after a change go with that change.
    steps = [(pos, "v", a) for pos, a in call_args(body, "assert_setting_values", True)]
    steps += [(pos, "s", a) for pos, a in call_args(body, "assert_set_settings_response(?:_unordered)?", True)]
    for _, kind, args in sorted(steps):
        if kind == "v":
            a = re.sub(r"^\[|\]$", "", args.strip())
            pairs = setting_pairs(a)
            if pairs is None:
                return None, "setting values"
            if case["sets"]:
                case["sets"][-1][2].extend(pairs)
            else:
                case["values"] += pairs
            continue
        parts = split_top(args)
        if len(parts) != 2:
            return None, "set response arguments"
        sm = re.fullmatch(r"vec!\s*\[(.*)\]", parts[0], re.S)
        pm = re.fullmatch(r"vec!\s*\[(.*)\]", parts[1], re.S)
        if not sm or not pm:
            return None, "set response vectors"
        settings = setting_pairs(sm.group(1))
        if settings is None:
            return None, "set settings"
        packets = []
        for p in split_top(pm.group(1)):
            m = re.fullmatch(r"(?:packet::)?Outbound::new\s*\((.*)\)", p, re.S)
            if not m:
                return None, "expected packet"
            pargs = split_top(m.group(1))
            cmd = parse_cmd(pargs[0])
            data = ctx.bytes_expr(pargs[1], local) if len(pargs) == 2 else None
            if cmd is None or data is None:
                return None, "expected packet bytes"
            packets.append((cmd, data))
        case["sets"].append((settings, packets, []))
    if not case["values"] and not case["sets"]:
        case["parse_only"] = True
    return case, None


def tests_of(path, model_by_mod):
    src = strip_comments(open(path).read())
    if "#[cfg(test)]" not in src:
        return [], []
    src = src[src.index("#[cfg(test)]"):]
    ctx = Ctx(src)
    helpers = helper_responses(src, ctx)
    cases, skipped = [], []
    for m in re.finditer(r"#\[tokio::test[^\]]*\]\s*async\s+fn\s+(\w+)\s*\(\s*\)\s*\{", src):
        start = m.end() - 1
        end = matching(src, start, "{", "}")
        body = src[start:end]
        mm = re.search(r"DeviceModel::Soundcore(\w+)", body)
        model = mm.group(1) if mm else None
        if model is None:
            for hname, (_, hbody) in helpers.items():
                if hname in body:
                    mm = re.search(r"DeviceModel::Soundcore(\w+)", hbody)
                    model = mm.group(1) if mm else None
        # The test runs the module's own device_registry whatever model it names (a3952.rs tests
        # with DeviceModel::SoundcoreA3959): the code under test is this file's model.
        uses = body + "".join(hb for hn, (_, hb) in helpers.items() if hn in body)
        if "super::device_registry" in uses:
            model = os.path.basename(path)[:-3].upper()
        if model is None:
            skipped.append((path, m.group(1), "no device model"))
            continue
        case, why = parse_test(m.group(1), body, ctx, helpers, model)
        if case is None:
            skipped.append((path, m.group(1), why))
        else:
            cases.append(case)
    return cases, skipped


def c_bytes(vals):
    return "{" + ",".join(str(v) for v in vals) + "}"


def c_str(s):
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def c_value(v):
    kind = v[0]
    if kind == "s":
        return "VS(" + c_str(v[1]) + ")"
    if kind == "none":
        return "VNONE()"
    if kind == "b":
        return "VB(" + ("1" if v[1] else "0") + ")"
    if kind == "i":
        return "VI(" + str(v[1]) + ")"
    if kind == "v":
        return "VV(" + str(len(v[1])) + ", " + ", ".join(str(x) for x in v[1]) + ")"
    raise ValueError(v)


def main():
    root = os.path.join(sys.argv[1], "lib", "src", "devices", "soundcore")
    files = sorted(f for f in os.listdir(root) if re.fullmatch(r"[ad]\d+\.rs", f))
    all_cases, all_skipped = [], []
    for f in files:
        cases, skipped = tests_of(os.path.join(root, f), None)
        all_cases += cases
        all_skipped += skipped
    for path, name, why in all_skipped:
        print(f"skipped {os.path.basename(path)}::{name}: {why}", file=sys.stderr)

    out = []
    out.append("/* Generated by tools/extract_tests.py from OpenSCQ30's device tests. Do not edit. */")
    out.append("/* SPDX-License-Identifier: GPL-3.0-or-later */")
    out.append("#include \"test_cases.h\"")
    out.append("/* clang-format off */")
    out.append("")
    for i, c in enumerate(all_cases):
        resp = sorted(c["responses"].items())
        for j, (cmd, data) in enumerate(resp):
            out.append(f"static const uint8_t c{i}_r{j}[] = {c_bytes(data)};")
        out.append(f"static const tc_response_t c{i}_resp[] = {{")
        for j, (cmd, data) in enumerate(resp):
            out.append(f"    {{ {cmd[0]}, {cmd[1]}, c{i}_r{j}, {len(data)} }},")
        out.append("};")
        if c["values"]:
            out.append(f"static const tc_setting_t c{i}_values[] = {{")
            for sid, v in c["values"]:
                out.append(f"    {{ {c_str(sid)}, {c_value(v)} }},")
            out.append("};")
        for k, (settings, packets, after) in enumerate(c["sets"]):
            if after:
                out.append(f"static const tc_setting_t c{i}_s{k}_after[] = {{")
                for sid, v in after:
                    out.append(f"    {{ {c_str(sid)}, {c_value(v)} }},")
                out.append("};")
            out.append(f"static const tc_setting_t c{i}_s{k}_set[] = {{")
            for sid, v in settings:
                out.append(f"    {{ {c_str(sid)}, {c_value(v)} }},")
            out.append("};")
            for p, (cmd, data) in enumerate(packets):
                out.append(f"static const uint8_t c{i}_s{k}_p{p}[] = {c_bytes(data) if data else '{0}'};")
            out.append(f"static const tc_packet_t c{i}_s{k}_pk[] = {{")
            for p, (cmd, data) in enumerate(packets):
                out.append(f"    {{ {cmd[0]}, {cmd[1]}, c{i}_s{k}_p{p}, {len(data)} }},")
            if not packets:
                out.append("    { 0, 0, 0, 0 },")
            out.append("};")
        if c["sets"]:
            out.append(f"static const tc_set_t c{i}_sets[] = {{")
            for k, (settings, packets, after) in enumerate(c["sets"]):
                aft = f"c{i}_s{k}_after, {len(after)}" if after else "0, 0"
                out.append(f"    {{ c{i}_s{k}_set, {len(settings)}, c{i}_s{k}_pk, {len(packets)}, {aft} }},")
            out.append("};")
    out.append("")
    out.append("const tc_case_t tc_cases[] = {")
    for i, c in enumerate(all_cases):
        vals = f"c{i}_values, {len(c['values'])}" if c["values"] else "0, 0"
        sets = f"c{i}_sets, {len(c['sets'])}" if c["sets"] else "0, 0"
        out.append(f"    {{ {c_str(c['model'])}, {c_str(c['name'])}, c{i}_resp, {len(c['responses'])}, {vals}, {sets} }},")
    out.append("};")
    out.append(f"const unsigned tc_case_count = {len(all_cases)};")
    print("\n".join(out))
    print(f"{len(all_cases)} cases, {len(all_skipped)} skipped", file=sys.stderr)


if __name__ == "__main__":
    main()
