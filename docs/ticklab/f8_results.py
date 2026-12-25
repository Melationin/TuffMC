"""Verify the single F8 window per server and export charts from the same CSV files."""

import csv
import json
import shutil
from pathlib import Path
from statistics import mean

ROOT = Path(__file__).resolve().parent
SERVERS = {
    "tuff": ("TUFF", "#00796d"),
    "fab": ("Fabric + Lithium", "#5059bf"),
    "cal": ("Calcite", "#b46919"),
    "hor": ("Horizon", "#7952b3"),
}


def read(name):
    with (ROOT / name).open(encoding="utf-8", newline="") as stream:
        return list(csv.DictReader(stream))


def results():
    runs = read("f8-runs.csv")
    segments = read("f8-segments.csv")
    if [r["engine"] for r in runs] != list(SERVERS) or len(segments) != 50:
        raise ValueError("Expected four F8 runs and 50 segments")
    for i, row in enumerate(segments):
        if (int(row["start_gt"]), int(row["end_gt"])) != (12*i + 1, 12*i + 12):
            raise ValueError(f"Missing or misplaced F8 segment {i}")
    for run in runs:
        key = run["engine"]
        expected = dict(case="F8", round="1", warmup="120", ticks="600", gates="720", dispensers="60")
        expected.update({f"hits{i}": "21600" for i in range(6)})
        expected.update(dict.fromkeys(["wrong", "bad", "empty", "alarm", "piglinNBT", "deadNBT"], "0"))
        for field, value in expected.items():
            if run[field] != value:
                raise ValueError(f"{key} failed F8 check {field}")
        values = [float(row[key + "_mspt"]) for row in segments]
        elapsed = (float(run["end_s"]) - float(run["begin_s"])) * 1000 / 600
        if not (all(v > 0 for v in values) and abs(mean(values) - elapsed) < 1e-7
                and abs(float(run["mspt"]) - elapsed) < 1e-7):
            raise ValueError(f"Inconsistent F8 timings for {key}")
        yield dict(name=SERVERS[key][0], color=SERVERS[key][1], version=run["minecraft"],
                   build=run["build"].split("+")[0][:7], mspt=float(run["mspt"]),
                   segments=[round(mean(values[i:i+10]), 2) for i in range(0, 50, 10)])


def render(website=None):
    rows = list(results())
    svg = [
        '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 940 286" width="940" height="286" role="img">',
        '<title>F8 六层猪人塔，600 刻平均 MSPT</title>',
        '<rect width="100%" height="100%" fill="white" rx="12"/>',
        '<g font-family="Segoe UI, Microsoft YaHei, sans-serif" fill="#1b2b42" font-size="16">',
        '<text x="20" y="33" font-weight="700" font-size="21">F8 六层猪人塔</text>',
        '<text x="252" y="32" fill="#526379">平均 MSPT · 越低越好</text>',
        '<text x="918" y="32" text-anchor="end">预热 120 刻 · 计时 600 刻 · 各 1 轮</text>',
    ]
    for i in range(8):
        x = 252 + 84*i
        svg.append(f'<path d="M{x} 72v202" stroke="#e2e8ef"/>')
        svg.append(f'<text x="{x}" y="64" text-anchor="middle" fill="#526379">{100*i}</text>')
    for i, row in enumerate(rows):
        y = 98 + 50*i
        ms = row["mspt"]
        svg.extend([
            f'<text x="20" y="{y-2}" font-weight="600">{row["name"]}</text>',
            f'<text x="20" y="{y+16}" fill="#526379" font-size="13">{row["version"]} · {row["build"]}</text>',
            f'<rect x="252" y="{y-9}" width="{ms*0.84:.3f}" height="18" rx="3" fill="{row["color"]}"/>',
            f'<text x="918" y="{y+6}" text-anchor="end" font-weight="600">{ms:.2f}</text>',
        ])
    (ROOT / "pig-farm.svg").write_bytes(("\n".join(svg) + "\n</g></svg>\n").encode())
    if website:
        data = website / "data"
        for name in ("f8-runs.csv", "f8-segments.csv"):
            shutil.copyfile(ROOT / name, data / name)
        script = "window.pigFarm = " + json.dumps(rows, indent=2) + ";\n"
        (data / "pig-farm.js").write_bytes(script.encode())
