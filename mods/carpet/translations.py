"""Embed the MIT-licensed Fabric Carpet v26.1 language subset into the Mod."""
from pathlib import Path
import json
import sys

rows = []
for path in sorted(Path(__file__).with_name("lang").glob("*.json")):
    rows.append('{"' + path.stem + '", {')
    for k, v in json.loads(path.read_text(encoding="utf8")).items():
        rows.append("  {" + json.dumps(k) + ", " + json.dumps(v, ensure_ascii=False) + "},")
    rows.append("}},")
Path(sys.argv[1]).write_text("\n".join(rows) + "\n", encoding="utf8")
