"""Real plugin, two TCP clients, and three starts of the same temporary world."""
from pathlib import Path
import argparse
import shutil
import tempfile

from interaction import install
from live import check, session, string

FIXTURE = Path(__file__).with_name("world_loader.cpp").read_text(encoding="utf8")

if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--server", type=Path, required=True)
    parser.add_argument("--eula", type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="pl-domains-") as tmp:
        folder = Path(tmp)
        shutil.copyfile(args.eula, folder / "eula.txt")
        install(folder, "test.domains", FIXTURE)
        for phase in ("store", "load", "deleted"):
            with session(args.server.resolve(), folder) as (c,a,g):
                c.run("tp DemoAdmin 3 64 3","commands.teleport.success")
                c.step(4)
                a.suggest("plugi",set())
                a.send(7,string("domainprobe " + phase))
                a.suggest("plugi",set())
                check("domain-pass" in a.messages,(phase,a.messages[-6:]))
                print("PASS",phase)
                c.run("deop DemoAdmin","no longer a server operator")
