"""Install portable working copies without resurrecting removed stock files."""
import hashlib
import json
import shutil
import sys
from pathlib import Path


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def provision(engine, home, roaming):
    settings = home / "Settings"
    settings.mkdir(parents=True, exist_ok=True)
    manifest = settings / "Library.json"
    previous = json.loads(manifest.read_text(encoding="utf-8")) if manifest.exists() else {}
    catalog = dict(previous)
    for kind, extension in (("Amps", ".nam"), ("Cabinets", ".wav"), ("Presets", ".tubforge")):
        stock = home / kind / "Stock"
        stock.mkdir(parents=True, exist_ok=True)
        (home / kind / "Yours").mkdir(exist_ok=True)
        for source in (engine / "Captures" / kind).glob("*" + extension):
            target = stock / source.name
            key = target.relative_to(home).as_posix()
            current = digest(source)
            # Update only unedited copies. Missing known entries are intentional deletions.
            if key not in previous and not target.exists():
                shutil.copyfile(source, target)
            elif key in previous and previous[key] != current and target.is_file() and digest(target) == previous[key]:
                shutil.copyfile(source, target)
            catalog[key] = current

    if not manifest.exists():
        for name in ("TubeForge.settings", "Updates.settings"):
            source = roaming / name
            if source.is_file() and not (settings / name).exists():
                shutil.copyfile(source, settings / name)
        for old, kind, ext in ((home / "Presets", "Presets", ".tubforge"),
                               (home / "Captures/My amps", "Amps", ".nam"),
                               (home / "Captures/My cabinets", "Cabinets", ".wav"),
                               (engine / "Models/User_NAMs", "Amps", ".nam")):
            for source in list(old.rglob("*" + ext)):
                rel = source.relative_to(old)
                if kind == "Presets" and rel.parts[0].lower() in ("stock", "yours"):
                    continue
                dst = home / kind / "Yours" / rel
                dst.parent.mkdir(parents=True, exist_ok=True)
                ix = 1
                while dst.exists() and digest(dst) != digest(source):
                    ix += 1
                    dst = dst.with_name(f"{source.stem} ({ix}){ext}")
                if not dst.exists():
                    shutil.copyfile(source, dst)
                flag = source.with_name(source.name + ".tubmatch")
                if flag.exists() and not Path(str(dst)+".tubmatch").exists():
                    shutil.copyfile(flag, str(dst)+".tubmatch")
    temp = manifest.with_suffix(".json.tmp")
    temp.write_text(json.dumps(catalog, indent=2), encoding="utf-8")
    temp.replace(manifest)


if __name__ == "__main__":
    provision(*(Path(x) for x in sys.argv[1:]))
