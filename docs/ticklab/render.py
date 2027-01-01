"""Rebuild the TickLab charts from the archived window measurements."""

import argparse
import csv
from pathlib import Path
from xml.sax.saxutils import escape

import f8_results

ROOT = Path(__file__).resolve().parent
CHARTS = [
    ("redstone", "红石与活塞", 7, 7, "R0 R1 R2 R3 R3s R4 R4s R6"),
    ("devices", "发射器与投掷器", 8, 4, "D1 D1s D2 D2s D3 D3s D4 D4s D4c D4cs D5 D5s"),
    ("collection", "掉落与收集", 7, 7, "F1 F3 F4 F5 E5"),
    ("entities", "实体与乘载", 9, 6, "E1 E2 E2T0 E2T4 E3"),
    ("idle", "空载与空漏斗", 0.4, 4, "idle E4"),
    ("parked", "空箱子矿车停靠", 2, 4, "E4c"),
    ("eater", "世吞 800 × 800", 30, 6, "W1 W1-3k W1-A W1-B W1-C"),
]
ENGINES = [("tuff", "TUFF", "#00796d"), ("fab", "Fabric + Lithium", "#5059bf")]


def chart(title, limit, divisions, cases, data):
    height = 90 + 52 * len(cases)
    svg = [
        f'<svg xmlns="http://www.w3.org/2000/svg" width="940" height="{height}" '
        f'viewBox="0 0 940 {height}" role="img" aria-labelledby="title">',
        f'<title id="title">{title}，平均 MSPT，越低越好</title>',
        '<rect width="100%" height="100%" fill="#fff" rx="12"/>',
        '<g font-family="Segoe UI, Microsoft YaHei, Noto Sans CJK SC, sans-serif">',
    ]

    def text(x, y, label, size=16, color="#1b2b42", weight=400, anchor="start"):
        svg.append(f'<text x="{x}" y="{y}" font-size="{size}" fill="{color}" '
                   f'font-weight="{weight}" text-anchor="{anchor}">{escape(label)}</text>')

    text(20, 33, title, 21, weight=700)
    text(252, 32, "平均 MSPT  ·  越低越好", 15, "#526379")
    for i, (_, name, color) in enumerate(ENGINES):
        x = 670 + i * 100
        svg.append(f'<rect x="{x}" y="20" width="16" height="12" rx="2" fill="{color}"/>')
        text(x + 23, 32, name, 16, color, 600)
    for i in range(divisions + 1):
        x = 252 + 588 * i / divisions
        text(x, 61, f"{limit * i / divisions:g}", 14, "#526379", anchor="middle")
        svg.append(f'<path d="M{x} 70 V{height - 15}" stroke="#dfe6ed"/>')
    for j, case in enumerate(cases):
        y = 98 + 52 * j
        label = "独立 1,000 刻" if case == "W1" else data[case, "tuff"]["title"]
        text(20, y + 5, case, 14, "#526379", 600)
        text(80, y + 5, label)
        if j:
            svg.append(f'<path d="M20 {y-26} H920" stroke="#eef1f5"/>')
        for i, (engine, _, color) in enumerate(ENGINES):
            value = float(data[case, engine]["mspt"])
            assert 0 <= value <= limit
            width = 588 * value / limit
            top = y - 16 + 19 * i
            svg.append(f'<rect x="252" y="{top}" width="{width:.3f}" height="13" '
                       f'rx="2" fill="{color}"/>')
            text(918, top + 12, f"{value:.3f}", 16, color, 600, "end")
    svg += ["</g>", "</svg>", ""]
    return "\n".join(svg)


def load_samples():
    runs = {}
    with (ROOT / "samples.csv").open(encoding="utf-8") as source:
        for row in csv.DictReader(source):
            key = row["case"], row["engine"]
            group = runs.setdefault(key, {})
            number = int(row["round"])
            assert number not in group, (key, number)
            group[number] = row

    samples = {}
    for key, group in runs.items():
        single = key[0].startswith("W1")
        assert set(group) == ({1} if single else {1, 2, 3, 4, 5}), key
        assert len({(r["ticks"], r["log"], r["pid"]) for r in group.values()}) == 1
        for number, row in group.items():
            assert int(row["included"]) == int(single or number >= 4)
            mspt = (float(row["end_s"]) - float(row["begin_s"])) * 1000 / int(row["ticks"])
            assert abs(mspt - float(row["mspt"])) < 1e-7
        values = [float(r["mspt"]) for r in group.values() if r["included"] == "1"]
        samples[key] = {**group[1], "mspt": sum(values) / len(values)}
    return samples


def render_e6():
    # Two independent five-round batches, with the server order reversed.
    runs = {}
    with (ROOT / "e6-runs.csv").open(encoding="utf-8", newline="") as source:
        for row in csv.DictReader(source):
            key = row["engine"], row["batch"], int(row["round"])
            assert key not in runs and int(row["ticks"]) == 640
            assert int(row["included"]) == int(key[2] >= 4)
            mspt = (float(row["end_s"]) - float(row["begin_s"])) * 1000 / 640
            assert abs(mspt - float(row["mspt"])) < 1e-7
            runs[key] = mspt

    servers = f8_results.SERVERS
    assert set(runs) == {(v, b, n) for v in servers for b in ("five", "reverse")
                         for n in range(1, 6)}
    svg = [
        '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 940 266" width="940" height="266" role="img">',
        '<title>E6 同点堆积，2,048 个物品实体，每个 63 件石头</title>',
        '<rect width="100%" height="100%" rx="12" fill="white"/>',
        '<g font-family="Segoe UI, Microsoft YaHei, sans-serif" fill="#1b2b42" font-size="16">',
        '<text x="20" y="33" font-weight="700" font-size="21">E6 同点堆积 · 63 件石头</text>',
        '<text x="918" y="33" text-anchor="end">每组取第 4、5 轮 · 两组均值 · MSPT 越低越好</text>',
    ]
    values = {v: sum(runs[v, b, n] for b in ("five", "reverse") for n in (4, 5)) / 4
              for v in servers}
    step = max(1, int(max(values.values()) / 6) + 1)
    for i in range(7):
        x = 220 + 100 * i
        svg.append(f'<path d="M{x} 72v176" stroke="#dfe6ed"/>')
        svg.append(f'<text x="{x}" y="62" text-anchor="middle" fill="#526379">{step*i}</text>')
    for i, (v, (name, color)) in enumerate(servers.items()):
        y = 94 + 44 * i
        width = 100 * values[v] / step
        svg.extend([
            f'<text x="20" y="{y+5}" font-weight="600">{name}</text>',
            f'<rect x="220" y="{y-10}" width="{width:.3f}" height="20" rx="3" fill="{color}"/>',
            f'<text x="918" y="{y+5}" text-anchor="end" font-weight="600">{values[v]:.3f}</text>',
        ])
    svg += ["</g>", "</svg>", ""]
    (ROOT / "e6.svg").write_bytes("\n".join(svg).encode("utf-8"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--website", type=Path, help="Also export F8 data to a TuffMC-Website checkout")
    args = parser.parse_args()
    samples = load_samples()
    for filename, title, limit, divisions, codes in CHARTS:
        content = chart(title, limit, divisions, codes.split(), samples)
        (ROOT / (filename + ".svg")).write_bytes(content.encode("utf-8"))
    render_e6()
    f8_results.render(args.website)
