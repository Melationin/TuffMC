"""Strict metadata grammar and selection against the original Clang inventory."""
from dataclasses import dataclass
import json
import re


class Problem(ValueError):
    pass


def check(condition, message, code="MX001"):
    if not condition:
        raise Problem(f"{code}: {message}")


@dataclass(frozen=True)
class Call:
    name: str
    args: tuple


class Parser:
    token = re.compile(r'\s*("(?:[^"\\\n]|\\.)*"|[A-Za-z_]\w*|[0-9]+|[(),])')

    def __init__(self, source):
        self.source = source.strip()
        self.pos = 0

    def take(self):
        match = self.token.match(self.source, self.pos)
        check(match, f"invalid metadata near {self.source[self.pos:self.pos + 32]!r}")
        self.pos = match.end()
        return match[1]

    def sequence(self, depth=0):
        check(depth < 12, "metadata nested too deeply")
        values = []
        while True:
            value = self.take()
            if value == ")" and depth and not values:
                return ()
            if value.startswith('"'):
                value = json.loads(value)
                check(value and value.isprintable(), "empty or non-printable string")
            elif value.isdecimal():
                check(len(value) < 10, "number too large")
                value = int(value)
            else:
                check(value.isidentifier() and self.take() == "(", "expected name(...)")
                value = Call(value, self.sequence(depth + 1))
            values.append(value)
            if not depth and self.pos == len(self.source):
                return tuple(values)
            sep = self.take()
            if depth and sep == ")":
                return tuple(values)
            check(sep == ",", "expected ','")


def one(node, name, kind):
    check(isinstance(node, Call) and node.name == name and len(node.args) == 1
          and isinstance(node.args[0], kind), f"expected {name}({kind.__name__})")
    return node.args[0]


def anchor(expr):
    check(isinstance(expr, Call), "expected location selector")
    arity = {"head": 0, "invoke": 1, "return_value": 0, "local_decl": 2}
    check(len(expr.args) == arity.get(expr.name) and all(isinstance(s, str) for s in expr.args),
          f"invalid anchor {expr.name}")
    return expr


def declaration(record, mod):
    scope, binding = record["owner"].split(":", 1)
    owner = one(Call(scope, Parser(binding).sequence()), scope, str)
    op, spec = record["spec"].split(":", 1)
    fields = {}
    for node in Parser(spec).sequence():
        check(isinstance(node, Call) and node.name in {
            "id", "method", "at", "count", "ordinal", "raw_count", "slice", "cancellable"
        }, f"unsupported metadata {node}")
        check(node.name not in fields, f"duplicate {node.name}")
        fields[node.name] = node
    name = one(fields.get("id"), "id", str)
    check(re.fullmatch(r"[\w.-]+", name, re.ASCII), f"invalid injection id {name}")
    method = one(fields.get("method"), "method", str)
    check("(" in method and ")" in method, f"explicit method signature required: {method}")
    if scope == "type":
        check(re.fullmatch(r"[A-Za-z_]\w*", method.split("(", 1)[0].strip(), re.ASCII),
              f"expected an unqualified member of {owner}", "MX101")
        method = owner + "::" + method
    else:
        check(scope == "file" and not owner.startswith("/") and ".." not in owner.split("/"),
              f"invalid TUFF_FILE path {owner}")
    if op == "overwrite":
        check(not (fields.keys() & {"at", "ordinal", "slice"}), "overwrite selects a whole body")
        loc = Call("body", ())
    else:
        loc = one(fields.get("at"), "at", Call)
    cancel = "cancellable" in fields
    if cancel:
        check(op == "inject" and not fields["cancellable"].args,
              "cancellable() requires TUFF_INJECT and no arguments", "MX201")
    phase = op
    if op == "inject" and loc.name in ("before", "after"):
        phase = loc.name
        loc = one(loc, phase, Call)
    allowed = {"inject": {"head"}, "before": {"invoke", "local_decl"},
               "after": {"invoke", "local_decl"}, "wrap": {"invoke"},
               "modify_return": {"return_value"}, "redirect": {"invoke"}, "overwrite": {"body"}}
    check(loc.name in allowed.get(phase, ()), f"unsupported {phase} at {loc.name}", "MX201")
    if phase != "overwrite":
        anchor(loc)
    bounds = None
    if "slice" in fields:
        args = fields["slice"].args
        check(len(args) == 2, "slice requires from and to")
        bounds = [anchor(one(v, k, Call)) for v, k in zip(args, ("from", "to"))]
    counts = {}
    for key in ("count", "raw_count"):
        if key in fields:
            counts[key] = one(one(fields[key], key, Call), "exactly", int)
            check(counts[key] > 0, "required match counts must be positive")
    check(("ordinal" in fields) == ("raw_count" in fields), "ordinal requires raw_count(exactly(n))")
    ordinal = one(fields["ordinal"], "ordinal", int) if "ordinal" in fields else None
    return dict(id=mod + "#" + name, method=method, member=scope == "type",
                file=owner if scope == "file" else None, loc=loc, phase=phase, cancellable=cancel,
                bounds=bounds, ordinal=ordinal, count=counts.get("count", 1),
                raw=counts.get("raw_count"), handler=record)


def norm(text):
    # Retain word boundaries (e.g. 'unsigned int' must not match 'unsignedint').
    return re.sub(r"\s*(::|&&|[(),*&<>])\s*", r"\1", " ".join(text.split())).removeprefix("::")


def signature(fn, requested):
    return norm(requested) in (norm(fn["signature"]), norm(fn["spelling"]))


def candidates(fn, loc):
    if loc.name in ("head", "body"):
        start = fn["begin"]
        body = loc.name == "body"
        return [dict(kind=loc.name, begin=start if body else start + 1,
                     end=fn["end"] if body else start + 1, line=fn["line"],
                     unsafe=body and fn["unsafe"])]
    nodes = [n for n in fn["nodes"] if n["kind"] == loc.name]
    if loc.name == "invoke":
        name, = loc.args
        if "(" in name:
            nodes = [n for n in nodes if signature(n, name)]
        else:
            nodes = [n for n in nodes if norm(n["name"]) == norm(name)]
        check(len({n["usr"] for n in nodes}) <= 1,
              f"ambiguous callee {name}: {sorted({n['signature'] for n in nodes})}", "MX101")
    if loc.name == "local_decl":
        name, typ = loc.args
        nodes = [n for n in nodes if n["name"] == name and norm(n["type"]) == norm(typ)]
        check(len(nodes) <= 1, f"shadowed local {name}", "MX101")
    return nodes


def select(rule, functions):
    scope = [fn for fn in functions if fn["member"] == rule["member"]
             and (not rule["file"] or fn["file"] == rule["file"])]
    found = [fn for fn in scope if signature(fn, rule["method"])]
    close = [f"{fn['signature']} in {fn['file']}" for fn in scope
             if norm(fn["name"]) == norm(rule["method"].split("(")[0])]
    check(len(found) == 1, f"{rule['method']}: {len(found)} definitions, candidates {close}", "MX101")
    fn = found[0]
    check(not fn["unsupported"], f"unsupported function {fn['signature']}", "MX201")
    phase = rule["phase"]
    inputs = list(fn["inputs"])
    result = "void"
    if phase == "modify_return":
        check(fn["scalar"], "return must be scalar by value", "MX201")
        result = fn["return"]
        inputs.append(result)
    if rule["cancellable"]:
        ret = fn["return"]
        check(ret == "void" or fn["scalar"], "cancellation requires void or a scalar result", "MX201")
        callback = "mx::Callback" if ret == "void" else f"mx::CallbackReturn<{ret}>"
        inputs.append(callback + " &")
    h = rule["handler"]
    if phase not in ("redirect", "overwrite"):
        check(h["params"] == inputs and h["return"] == result,
              f"{h['name']} expected {result}{inputs}, got {h['return']}{h['params']}", "MX201")
    nodes = candidates(fn, rule["loc"])
    if rule["bounds"]:
        positions = []
        for bound in rule["bounds"]:
            matches = candidates(fn, bound)
            check(len(matches) == 1 and not matches[0]["unsafe"],
                  f"slice needs unique file-spelled {bound}", "MX101")
            positions.append(matches[0]["begin"])
        a, b = positions
        check(a < b, "empty/reversed slice", "MX102")
        nodes = [n for n in nodes if a <= n["begin"] < b]
    unique = {}
    for n in nodes:
        key = n["begin"], n["end"]
        check(key not in unique or unique[key] == n, "ambiguous source range", "MX301")
        unique[key] = n
    selected = [unique[k] for k in sorted(unique)]
    stats = dict(raw=len(nodes), unique=len(selected))
    if rule["ordinal"] is not None:
        check(len(selected) == rule["raw"], f"{stats}, expected raw {rule['raw']}", "MX102")
        i = rule["ordinal"]
        selected = selected[i:i + 1]
    stats["selected"] = len(selected)
    check(len(selected) == rule["count"],
          f"{fn['file']}:{fn['line']} {rule['loc']} {stats}, expected {rule['count']}", "MX102")
    for node in selected:
        where = f"{fn['file']}:{node['line']}"
        check(not node["unsafe"], f"{where} macro or invalid file range", "MX201")
        if phase in ("before", "after", "wrap", "redirect"):
            check(node["full"], f"{where} not a complete statement in a block", "MX201")
        if phase == "wrap":
            check(node["type"] == "void", f"{where} wrapping requires void", "MX201")
    return fn, selected, stats


def compose(bindings):
    """Bindings already follow dependency order and the stable id tie-break."""
    groups = {}
    for rule, fn, node in bindings:
        key = fn["file"], node["begin"], node["end"]
        h = rule["handler"]
        entry = dict(id=rule["id"], handler=h["name"], origin=f"{h['header']}:{h['line']}",
                     phase=rule["phase"])
        if rule["cancellable"]:
            entry["cancellable"] = True
        group = groups.setdefault(key, dict(file=fn["file"], method=fn["signature"],
                                             usr=fn["usr"], site=node, chain={}))
        check(group["site"] == node and group["usr"] == fn["usr"],
              f"incompatible sites at {key}", "MX301")
        group["chain"].setdefault(entry["phase"], []).append(entry)

    def conflict(left, right, reason):
        def describe(g):
            s = g["site"]
            refs = ", ".join(f"{v['id']} ({v['origin']})"
                             for chain in g["chain"].values() for v in chain)
            return f"{refs} at {g['file']}:{s['line']} [{s['begin']},{s['end']})"
        other = "" if left is right else " vs " + describe(right)
        raise Problem(f"MX301: {reason}: {describe(left)}{other}. "
                      "Prefer composable wrappers, or choose distinct sites.")

    result = []
    for key in sorted(groups):
        group = groups[key]
        chain = group["chain"]
        if ("overwrite" in chain or "redirect" in chain) and sum(map(len, chain.values())) > 1:
            conflict(group, group, "exclusive edit")
        if result and result[-1]["file"] == group["file"] and result[-1]["site"]["end"] > key[1]:
            conflict(result[-1], group, "overlapping ranges")
        if "after" in chain:
            chain["after"].reverse()
        result.append(group)
    return result
