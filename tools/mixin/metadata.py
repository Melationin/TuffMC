"""Create immutable server data from one verified emission, without host paths."""
from collections import defaultdict
import hashlib
import json


def canonical(obj):
    return json.dumps(obj, sort_keys=True, ensure_ascii=True, separators=(",", ":"))


def catalog(mods, report):
    counts = defaultdict(list)
    for key, match in sorted(report["matches"].items()):
        name, _ = key.split("#", 1)
        counts[name].append(match["selected"])
    entries = []
    for name, mod in mods.items():
        entries.append(dict(id=name, version=mod["version"], mixin_api=mod["api"],
                            target=report["target"], injections=len(counts[name]),
                            sites=sum(counts[name])))
    public = dict(schema_version=1, mods=entries)
    public["digest"] = hashlib.sha256(canonical(public).encode()).hexdigest()
    return public


def literal(value):
    # Emit UTF-8 bytes without relying on the compiler's execution charset.
    return '"' + "".join(chr(b) if 32 <= b < 127 and b not in (34, 92, 63)
                         else f"\\{b:03o}" for b in value.encode()) + '"'


def translation_unit(manifest):
    lines = ['#include "tuff/server/compiled_mods.hpp"', 'namespace tuff::server {',
             'CompiledMods compiledMods() noexcept {', '  static constexpr CompiledMod entries[] = {']
    for mod in manifest["mods"]:
        fields = [literal(mod[k]) for k in ("id", "version", "target")]
        fields += [str(mod[k]) for k in ("mixin_api", "injections", "sites")]
        lines.append("    {" + ", ".join(fields) + "},")
    lines += ["  };", "  return {entries, " + literal(manifest["digest"]) + ",",
              "          " + literal(canonical(manifest)) + "};", "}", "}"]
    return ("\n".join(lines) + "\n").encode()
