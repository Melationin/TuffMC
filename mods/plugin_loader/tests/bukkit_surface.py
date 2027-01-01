"""Map official Javadoc indexes to audit candidates. Never a compatibility score."""
import argparse
import collections
import csv
import hashlib
import json
from pathlib import Path
import re
import urllib.request

BASE = "https://hub.spigotmc.org/javadocs/bukkit/"
# Conservative name-to-hook links for manual review. Different lifecycle, payload
# and cancellation contracts are enough to rule out a full parity claim.
LINKS = {
    "JOIN": "PlayerJoin", "LEAVE": "PlayerQuit",
    "BREAK_BEFORE": "BlockBreak", "PLACE": "BlockPlace BlockMultiPlace",
    "INTERACT": "PlayerInteract", "BUCKET": "PlayerBucketFill PlayerBucketEmpty",
    "PICKUP": "EntityPickupItem PlayerPickupItem",
    "HAND_DROP": "PlayerDropItem", "DROP": "EntityDropItem",
    "SPAWN": "EntitySpawn CreatureSpawn ItemSpawn", "REMOVE": "EntityRemove",
    "DAMAGE": "EntityDamage EntityDamageByEntity",
    "DEATH": "EntityDeath PlayerDeath",
    "TELEPORT": "EntityTeleport EntityPortal PlayerTeleport PlayerPortal",
    "MENU_CLICK": "InventoryClick InventoryDrag", "MENU_CLOSE": "InventoryClose",
    "CHAT": "PlayerChat AsyncPlayerChat", "COMMAND": "PlayerCommandPreprocess",
    "MOVE": "PlayerMove", "HELD_SLOT": "PlayerItemHeld", "SWING": "PlayerAnimation",
    "RESPAWN": "PlayerRespawn", "CHUNK_LOAD": "ChunkLoad", "CHUNK_UNLOAD": "ChunkUnload",
    "SWAP_HANDS": "PlayerSwapHandItems", "CREATIVE_SLOT": "InventoryCreative",
    "INTERACT_ENTITY": "PlayerInteractAtEntity PlayerInteractEntity",
    "SPRINT": "PlayerToggleSprint", "SNEAK": "PlayerToggleSneak",
    "FLIGHT": "PlayerToggleFlight", "WEATHER": "WeatherChange", "TRADE_SELECT": "TradeSelect",
    "EXPLODE": "BlockExplode EntityExplode",
    "REDSTONE": "BlockRedstone", "PISTON": "BlockPistonExtend BlockPistonRetract",
    "FLOW": "BlockFromTo", "CRAFT": "CraftItem CrafterCraft",
    "FUEL": "FurnaceBurn", "SMELT": "FurnaceSmelt", "ENCHANT": "EnchantItem",
    "MOUNT": "EntityMount VehicleEnter", "DISMOUNT": "EntityDismount VehicleExit",
    "VEHICLE_MOVE": "VehicleMove",
    "HEAL": "EntityRegainHealth", "RESURRECT": "EntityResurrect",
    "COMBUST": "EntityCombust", "PROJECTILE_LAUNCH": "ProjectileLaunch",
    "PROJECTILE_HIT": "ProjectileHit", "SHOOT_BOW": "EntityShootBow",
    "LIGHTNING": "LightningStrike", "THUNDER": "ThunderChange",
}


def index(folder, kind):
    path = folder / (kind + "-search-index.js")
    if not path.exists():
        with urllib.request.urlopen(BASE + path.name, timeout=30) as resp:
            data = resp.read()
        path.write_bytes(data)
    data = path.read_bytes()
    print(path.name, hashlib.sha256(data).hexdigest())
    return json.JSONDecoder().raw_decode(data.decode().split("=", 1)[1].lstrip())[0]


def main(folder):
    folder.mkdir(exist_ok=True, parents=True)
    sdk = Path(__file__).resolve().parents[1] / "sdk/include/tuff_plugin"
    events = {item["p"]+"."+item["l"] for item in index(folder, "type")
              if item.get("p", "").startswith("org.bukkit.event.") and item["l"].endswith("Event")}
    mapping = {name+"Event": "TP_"+k for k,v in LINKS.items() for name in v.split()}
    known = set(re.findall(r"\bTP_\w+", (sdk/"abi.h").read_text()))
    assert set(mapping.values()) <= known
    counts = collections.Counter()
    linked = collections.Counter()
    with (folder/"events.csv").open("w", newline="", encoding="utf8") as file:
        out = csv.writer(file)
        out.writerow(["event", "candidate", "review"])
        for event in sorted(events):
            group, name = event.split(".")[-2:]
            match = mapping.get(name,"")
            counts[group] += 1
            linked[group] += bool(match)
            out.writerow([event, match, "partial" if match else "unmapped"])
    print("event type candidates", sum(linked.values()), "of",len(events))
    for k in sorted(counts):
        print(k, linked[k], counts[k])
    members = index(folder, "member")
    with (folder/"members.csv").open("w", newline="", encoding="utf8") as file:
        out = csv.writer(file)
        out.writerow(["package", "class", "signature"])
        methods = sorted((t["p"], t["c"], t["l"]) for t in members if
                         t.get("p","").startswith("org.bukkit") and "c" in t and "(" in t["l"])
        out.writerows(methods)
        print("callable entries, including overloads and constructors", len(methods))
    for f in sorted(sdk.glob("*.h")):
        if f.name != "abi.h":
            print(f.name, len(re.findall(r"\(TP_CALL\s*\*", f.read_text().split("Api {")[-1])))

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    main(parser.parse_args().folder)
