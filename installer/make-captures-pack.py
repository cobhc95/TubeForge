"""Builds the Captures pack in <project>/Captures from the stock amps listed in Models/bank_config.json.

Captures/
  Amps/          community NAM amp captures (from github.com/pelennor2170/NAM_models, GPL-3.0)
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
    entry = {"name": a["name"], "file": fn, "category": a.get("category", "metal"), "author": author,
             "frontEnd": a["frontEnd"]}
    if "embeddedDrive" in a:
        entry["embeddedDrive"] = a["embeddedDrive"]
    amps.append(entry)

json.dump({"source": SRC_REPO, "commit": SRC_COMMIT, "licence": "GPL-3.0", "amps": amps},
          open(os.path.join(pack, "captures.json"), "w", encoding="utf-8"), indent=2)
shutil.copy2(os.path.join(ROOT, "Models", "NAM_models", "COPYING"), os.path.join(pack, "COPYING.txt"))

with open(os.path.join(pack, "CREDITS.txt"), "w", encoding="utf-8") as f:
    f.write("TubeForge Captures - stock amp captures\n\n")
    f.write(f"The {len(amps)} files in Amps are Neural Amp Modeler (NAM) captures made by members of the NAM community and\n")
    f.write("collected in %s (commit %s),\n" % (SRC_REPO, SRC_COMMIT))
    f.write("which is licensed under the GNU GPL v3 (see COPYING.txt). They are included unchanged.\n")
    f.write("Thank you to everyone who made and shared them.\n\n")
    f.write("%-40s %-12s %s\n" % ("Amp (as TubeForge names it)", "Captured by", "File"))
    for a in amps:
        f.write("%-40s %-12s %s\n" % (a["name"], a["author"], a["file"]))
    f.write("\nThe stock presets contain further trained versions of the captures above (GPL v3).\n")
    f.write("See namModelName in each preset for the amp, and Cabinets/CREDITS.txt and index.json for measured IRs.\n")

with open(os.path.join(pack, "README.txt"), "w", encoding="utf-8") as f:
    f.write("TubeForge Captures\n\n")
    f.write("Amps     the stock captures, including fixed-drive models for manual use\n")
    f.write("Cabinets measured IRs, credits and source manifest\n")
    f.write("Presets  the stock presets\n\n")
    f.write("Your own amp captures go in Documents\\TubeForge\\Captures\\My amps (TubeForge's Library opens it).\n")
    f.write("Use WaveNet .nam files of the amp alone, without a cabinet: TubeForge matches the cabinet itself.\n")
    f.write("Press Refresh in the Library. Use amp-only captures for song matching.\n")

print(len(amps), "amps,", sum(os.path.getsize(os.path.join(amps_dir, a["file"])) for a in amps) // 1000, "KB")
