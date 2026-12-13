"""Builds the Captures pack in <project>/Captures from the 41 stock amps listed in Models/bank_config.json.

Captures/
  Amps/          the 41 community NAM amp captures (from github.com/pelennor2170/NAM_models, GPL-3.0)
  Presets/       the stock presets (kept as they are)
  captures.json  name, file, kind and author of each stock amp (the engine and the plugin read this)
  COPYING.txt    GPL-3.0, as shipped with the NAM collection
  CREDITS.txt    who made each capture, and where they come from
  README.txt     how to add your own amp captures

Run from anywhere: python installer/make-captures-pack.py
"""
import json, os, shutil

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC_REPO = "https://github.com/pelennor2170/NAM_models"
SRC_COMMIT = "944ca6718581c60cc5365586d2f378d740e181f3"

cfg = json.load(open(os.path.join(ROOT, "Models", "bank_config.json"), encoding="utf-8"))
pack = os.path.join(ROOT, "Captures")
amps_dir = os.path.join(pack, "Amps")
os.makedirs(amps_dir, exist_ok=True)

amps = []
for a in cfg["amps"]:
    src = os.path.join(ROOT, a["path"])
    fn = os.path.basename(src)
    words = fn.split(" ")
    author = " ".join(words[:2]) if len(words) > 2 else ""
    shutil.copy2(src, os.path.join(amps_dir, fn))
    amps.append({"name": a["name"], "file": fn, "category": a.get("category", "metal"), "author": author})

json.dump({"source": SRC_REPO, "commit": SRC_COMMIT, "licence": "GPL-3.0", "amps": amps},
          open(os.path.join(pack, "captures.json"), "w", encoding="utf-8"), indent=2)
shutil.copy2(os.path.join(ROOT, "Models", "NAM_models", "COPYING"), os.path.join(pack, "COPYING.txt"))

with open(os.path.join(pack, "CREDITS.txt"), "w", encoding="utf-8") as f:
    f.write("TubeForge Captures - stock amp captures\n\n")
    f.write("The 41 files in Amps are Neural Amp Modeler (NAM) captures made by members of the NAM community and\n")
    f.write("collected in %s (commit %s),\n" % (SRC_REPO, SRC_COMMIT))
    f.write("which is licensed under the GNU GPL v3 (see COPYING.txt). They are included unchanged.\n")
    f.write("Thank you to everyone who made and shared them.\n\n")
    f.write("%-40s %-12s %s\n" % ("Amp (as TubeForge names it)", "Captured by", "File"))
    for a in amps:
        f.write("%-40s %-12s %s\n" % (a["name"], a["author"], a["file"]))
    f.write("\nThe stock presets in Presets each contain one of these captures (Peavey 6505+ Red MXR Drive V2 by Helga B;\n")
    f.write("KSR Ceres Purple by Jason Z; Driftwood Purple Nightmare TS by Luis R; Mesa Mark IV Lead by Roman A;\n")
    f.write("all trained further by the TubeForge engine), so they are under the GPL v3 too.\n")

with open(os.path.join(pack, "README.txt"), "w", encoding="utf-8") as f:
    f.write("TubeForge Captures\n\n")
    f.write("Amps     the stock amp captures the engine picks from (do not change; updates replace this folder)\n")
    f.write("Presets  the stock presets\n\n")
    f.write("Your own amp captures go in Documents\\TubeForge\\Captures\\My amps (TubeForge's Captures tab opens it).\n")
    f.write("Use WaveNet .nam files of the amp alone, without a cabinet: TubeForge matches the cabinet itself.\n")
    f.write("Press Refresh on the Captures tab; the next CAPTURE TONE tries them along with the stock amps.\n")

print(len(amps), "amps,", sum(os.path.getsize(os.path.join(amps_dir, a["file"])) for a in amps) // 1000, "KB")
