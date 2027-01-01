"""Disposable protocol 775 projectile test. Pass --server and --eula."""
import argparse
from pathlib import Path
import shutil
import struct
import sys
import tempfile

sys.dont_write_bytecode = True
from interaction import install
from mining import arena, check, vi

FIXTURE = r"""
#include <tuff_plugin/plugin.hpp>
#include <cmath>
#include <fstream>
#include <string_view>
struct Probe final : tp::Plugin {
  std::ofstream trace{"shots.tsv"};
  static TpStatus TP_CALL record(void *ctx, const TpEvent *e) noexcept {
    if (e->source != TP_PLAYER) return TP_OK;
    auto &out = static_cast<Probe *>(ctx)->trace;
    const char kind = e->kind == TP_SHOOT_BOW ? 'B' :
                      e->kind == TP_PROJECTILE_LAUNCH ? 'L' : 'H';
    const auto *v = e->destination;
    if (!e->actor.host || !e->action || e->readonly != (e->phase == TP_AFTER) ||
        !std::isfinite(e->value) || !e->text.size || !e->data.size ||
        (kind != 'H' && std::abs(std::hypot(v[0],v[1],v[2])-e->value) > 1e-9)) {
      out << "invalid" << std::endl;
      return TP_FAULT;
    }
    char deny = '-';
    std::ifstream("deny") >> deny;
    out << kind << e->phase << ' ' << e->action << ' ' << e->result << ' '
        << std::string_view(e->text.data,e->text.size) << ' '
        << std::string_view(e->data.data,e->data.size) << ' ' << e->value
        << ' ' << e->flags << ' ' << e->x << ' ' << e->y << ' ' << e->z;
    for (auto n : e->uuid) out << ' ' << n;
    out << std::endl;
    return !e->readonly && kind == deny ? TP_DENIED : TP_OK;
  }
  TpStatus onEnable() {
    uint64_t token{};
    for (auto kind : {TP_PROJECTILE_LAUNCH, TP_PROJECTILE_HIT, TP_SHOOT_BOW})
      if (api().listen(api().context,kind,1,TP_NORMAL,0,record,this,&token) != TP_OK)
        return TP_FAULT;
    return TP_OK;
  }
};
TUFF_PLUGIN_ENTRY(Probe, "test.projectile", "1.0.0")
"""

# src/generated/items_registry.inc
SNOW, BOW, ARROW, CROSSBOW = 1017, 895, 896, 1340


def exercise(game, folder):
    m, c = game.m, game.c
    trace = folder / "shots.tsv"
    offset = 0

    def expect(events):
        nonlocal offset
        game.sync()
        rows = [line.split() for line in trace.read_text().splitlines()[offset:]]
        offset += len(rows)
        check([r[0] for r in rows] == events.split(), (events, rows))
        for r in rows:
            if r[0].endswith("1"):
                check(any(b[0] == r[0][0] + "0" and b[1] == r[1] for b in rows), rows)
        return rows

    def equip(item, count=1, slot=36):
        m.send(56, struct.pack(">h", slot) + vi(count) + vi(item) + vi(0) + vi(0))
        m.fence()
        check(m.inventory[slot - 36][:2] == (item, count), "equip")

    def use(deny="-", yaw=0, pitch=90):
        (folder / "deny").write_text(deny)
        m.sequence += 1
        m.send(67, vi(0) + vi(m.sequence) + struct.pack(">ff", yaw, pitch))
        m.fence()

    def release(ticks):
        c.step(ticks)
        m.send(41, vi(5) + struct.pack(">QB", 0, 1) + vi(0))
        m.fence()

    equip(SNOW, 4)
    game.mode("survival")
    use("L")
    c.step(3)
    expect("L0")
    check(m.inventory[0][:2] == (SNOW, 4), "cancel consumed snowball")
    c.expect("unless entity @e[type=snowball]")
    use()
    c.step(3)
    rows = expect("L0 L1 H0 H1")
    check(rows[0][3:5] == ["minecraft:snowball"] * 2 and
          1.4 < float(rows[0][5]) < 1.6 and rows[2][4] == "minecraft:stone" and
          rows[2][6:10] == ["0", "2", "63", "3"] and
          rows[1][10:] == rows[2][10:] and any(map(int, rows[1][10:])), rows)
    check(m.inventory[0][:2] == (SNOW, 3), "missing consumption")
    use("H", -90, 0)  # arena watcher stands two blocks east
    c.step(4)
    hit = expect("L0 L1 H0")[-1]
    check(hit[4] == "minecraft:player" and int(hit[6]) > 0, hit)
    c.expect("unless entity @e[type=snowball]")

    game.mode("creative")
    equip(BOW)
    equip(ARROW, 6, 37)
    game.mode("survival")
    initial = m.inventory[0], m.inventory[1]
    use()
    release(1)
    expect("")  # below minimum draw
    for deny, events in [("B", "B0"), ("L", "B0 L0 B1"), ("-", "B0 L0 L1 B1")]:
        use(deny, pitch=-75)
        release(22)
        rows = expect(events)
        check(rows[0][3:5] == ["minecraft:arrow", "minecraft:bow"] and
              2.8 < float(rows[0][5]) < 3.2, rows)
        if deny != "-":
            check(initial == (m.inventory[0], m.inventory[1]), "cancel cost")
            c.expect("unless entity @e[type=arrow]")
            if deny == "L":
                check(rows[-1][2] != "0", "veto recorded as successful bow")
    check(m.inventory[0] == (BOW, 1, bytes([1, 0, 3, 1])) and
          m.inventory[1][:2] == (ARROW, 5), "bow wear/ammo")

    game.mode("creative")
    equip(CROSSBOW)
    game.mode("survival")
    use()
    release(32)
    expect("")  # loading alone is not a shot
    loaded = m.inventory[0], m.inventory[1]
    check(loaded[1][:2] == (ARROW, 4), "crossbow load")
    use("L")
    expect("B0 L0 B1")
    check(loaded == (m.inventory[0], m.inventory[1]), "lost charge on veto")
    use()
    rows = expect("B0 L0 L1 B1")
    check(rows[0][4] == "minecraft:crossbow" and m.inventory[0] != loaded[0]
          and m.inventory[1] == loaded[1], "crossbow retry")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--server", type=Path, required=True)
    parser.add_argument("--eula", type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="projectile-") as tmp:
        folder = Path(tmp)
        shutil.copyfile(args.eula, folder / "eula.txt")
        install(folder, "test.projectile", FIXTURE)
        with arena(args.server.resolve(strict=True), folder) as game:
            exercise(game, folder)
    print("PASS projectile protocol 775")
