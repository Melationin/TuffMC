"""Insert at Clang byte offsets, then check bindings in the re-parsed TU."""
from collections import Counter, defaultdict
import hashlib
import json
from pathlib import Path
import tempfile

from rules import check


def publish(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    if path.is_file() and path.read_bytes() == data:
        return
    with tempfile.TemporaryDirectory(dir=path.parent) as tmp:
        ready = Path(tmp) / path.name
        ready.write_bytes(data)
        ready.replace(path)


def include(path):
    check(not any(c in str(path) for c in '"\\\r\n'), f"unsupported include path {path}", "MX201")
    return f'#include "{path}"\n'


def rewrite(path, source, groups, original, handlers, headers, verify):
    # Keep every original byte. A common boundary can host an AFTER and the
    # next BEFORE, or HEAD and the first statement, in that order.
    insertions = defaultdict(list)
    for g in groups:
        fn, node, chain = original[g["usr"]], g["site"], g["chain"]
        check(fn["forwardable"], f"{g['method']}: unnamed or rvalue parameter", "MX201")
        check(not (chain.keys() & {"redirect", "overwrite"}),
              "exclusive operations are diagnostic only", "MX201")
        inputs = (["*this"] if fn["self"] else []) + fn["parameters"]
        start, end = node["begin"], node["end"]

        def add(pos, text, entry=None):
            insertions[pos].append((text.encode(), entry and (entry["id"], fn)))

        def begin(pos, entry, more=False):
            args = ", ".join(inputs) + (", " if more and inputs else "")
            add(pos, f"::{entry['handler']}({args}", entry)

        for phase in ("inject", "before", "after"):
            for entry in chain.get(phase, []):
                pos = end if phase == "after" else start
                if not entry.get("cancellable"):
                    begin(pos, entry)
                    add(pos, "); ")
                    continue
                # Insert a real return at the original statement boundary.
                # It must bypass every original return modifier, even on false.
                name = "tuff_mx_" + hashlib.sha256(entry["id"].encode()).hexdigest()[:16]
                check(name.encode() not in source, f"{entry['id']}: local name collision", "MX201")
                ret = fn["return"]
                callback = "::mx::Callback" if ret == "void" else f"::mx::CallbackReturn<{ret}>"
                value = "" if ret == "void" else f" {name}.value"
                add(pos, f"{{ {callback}::State {name}{{}}; {callback} {name}_cb{{{name}}}; ")
                begin(pos, entry, True)
                add(pos, f"{name}_cb); if ({name}.cancelled) return{value}; }} ")
        if "wrap" in chain:
            for entry in chain["wrap"]:
                begin(start, entry, True)
                add(start, "[&]() -> void { ")
            # AFTER handlers were already queued at the end of the statement.
            insertions[end].insert(0, (b" });" * len(chain["wrap"]) + b" ", None))
        if "modify_return" in chain:
            value = node["value"]
            a, b = value["begin"], value["end"]
            check(not value["unsafe"] and not node["braced"] and start < a < b < end,
                  f"{g['method']}: unsupported return expression", "MX201")
            # Inner handler consumes the converted original value first.
            for entry in reversed(chain["modify_return"]):
                begin(a, entry, True)
            add(a, "(")
            add(b, ")" * (1 + len(chain["modify_return"])))

    preamble = "".join(include(f) for f in headers) + f'#line 1 {json.dumps(str(path), ensure_ascii=False)}\n'
    out = bytearray(preamble.encode())
    cursor = 0
    mapped = {}
    expected = []
    # Also map each original call start to its new position for binding checks.
    offsets = {c["offset"] for fn in original.values() for c in fn["calls"]}
    for pos in sorted(offsets | insertions.keys()):
        out.extend(source[cursor:pos])
        cursor = pos
        for text, marker in insertions.get(pos, ()):
            if marker:
                key, fn = marker
                expected.append((len(out), key, fn))
            out.extend(text)
        mapped[pos] = len(out)
    out.extend(source[cursor:])
    result = bytes(out)
    final = {fn["usr"]: fn for fn in verify(result)}
    check(original.keys() == final.keys(), f"{path}: definition set changed", "MX401")
    for identity, fn in original.items():
        after = final[identity]
        check(fn["signature"] == after["signature"] and fn["return"] == after["return"],
              f"{fn['signature']}: signature changed", "MX401")
        actual = Counter((c["offset"], c["usr"], c["argc"], c["type"], c["category"])
                         for c in after["calls"])
        for call in fn["calls"]:
            key = (mapped[call["offset"]], call["usr"], call["argc"], call["type"], call["category"])
            check(actual[key] > 0, f"{fn['signature']}: changed original call {key}", "MX401")
            actual[key] -= 1
        for pos, key, owner in expected:
            if owner is not fn:
                continue
            handler = handlers[key]
            calls = [c for c in after["calls"] if c["offset"] == pos and c["usr"] == handler["usr"]]
            check(len(calls) == 1, f"{key}: missing or rebound handler at {pos}", "MX401")
            call = calls[0]
            first = int(fn["self"])
            slots = list(range(len(fn["parameters"])))
            check(call["params"][first:first + len(slots)] == slots,
                  f"{key}: parameter shadowed or rebound", "MX401")
            actual[pos, call["usr"], call["argc"], call["type"], call["category"]] -= 1
        check(not any(actual.values()), f"{fn['signature']}: unexpected calls after rewrite", "MX401")
    return result


def generate(root, destination, files, mods, functions, rules, report, verify, parallel_map=map):
    handlers = {key: rule["handler"] for key, rule in rules.items()}
    available = {f"{name}/{f.relative_to(mod['base'])}": f
                 for name, mod in mods.items() for f in mod["headers"]}
    pending = {}
    report["generated"] = {}
    def transform(path):
        rel = path.relative_to(root).as_posix()
        source = path.read_bytes()
        check(hashlib.sha256(source).hexdigest() == report["sources"][rel],
              f"{rel}: source changed before rewrite", "MX401")
        groups = [g for g in report["sites"] if g["file"] == rel]
        needed = {handlers[entry["id"]]["header"] for g in groups
                  for chain in g["chain"].values() for entry in chain}
        headers = [f for key, f in available.items() if key in needed]
        originals = {fn["usr"]: fn for fn in functions if fn["file"] == rel}
        data = rewrite(path, source, groups, originals, handlers, headers,
                       lambda text: verify(path, text))
        return rel, data, len(groups)

    for rel, data, sites in parallel_map(transform, files):
        pending[rel] = data
        report["generated"][rel] = dict(sha256=hashlib.sha256(data).hexdigest(),
                                        sites=sites, verified=True)
    # No generated translation unit is published until all of them verify.
    for rel, data in pending.items():
        publish(destination / rel, data)
