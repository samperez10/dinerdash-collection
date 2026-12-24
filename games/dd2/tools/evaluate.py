"""Local DD2 edition check and optional isolated Eurocondes translator probe."""
import argparse
from collections import Counter
import re
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

import pefile
from check_bindings import bindings

EDITION = {
    "dinerdash2.exe": "dbd67ceb586c90db33b494d2c1a652df1933d6a14905f6be3ee7f2aa437776f8",
    "pflib.dll": "fdbe0907b91759069b0ab8f1a7f3855cbd2c74f701059265efa7e8307e782a61",
}
REFERENCE = "a2a05a60c034f605872f40910c2fa2b57dc2a92a"
KIT = "f46e5e9e0a31bd7cf9cff1293aa40ad4cb051eec"


def inspect_edition(game):
    images = []
    for name, digest in EDITION.items():
        raw = (game / name).read_bytes()
        if hashlib.sha256(raw).hexdigest() != digest:
            raise ValueError(f"Unexpected edition of {name}")
        images.append(pefile.PE(data=raw))
    exe, engine = images
    slots = list(bindings(exe, engine))
    code = sorted({s["target"] for s in slots if s["kind"] == "code"})
    data = [s["symbol"] for s in slots if s["kind"] == "data"]
    if (len(slots), len(code), len(data)) != (299, 285, 2):
        raise ValueError("Unexpected PFLib export coverage")
    result = {"slots": len(slots), "unique_functions": len(code), "data": data}
    for name, image in zip(EDITION, images):
        header = image.OPTIONAL_HEADER
        result[name] = {"base": header.ImageBase, "size": header.SizeOfImage,
                        "entry": header.ImageBase + header.AddressOfEntryPoint,
                        "imports": sum(len(d.imports) for d in image.DIRECTORY_ENTRY_IMPORT)}
    return result, code


def probe(game, ref, work, info, targets):
    kit = ref / "recomp-kit"
    for repo, pin in [(ref, REFERENCE), (kit, KIT)]:
        head = subprocess.check_output(["git", "-C", repo, "rev-parse", "HEAD"], text=True).strip()
        if head != pin:
            raise ValueError(f"Expected {repo} at {pin}")
    objdump = shutil.which("llvm-objdump")
    if not objdump:
        raise RuntimeError("Install llvm-objdump for the listing exporter")
    # The macOS exporter assumes an absolute system path for LLVM objdump.
    tools = ref / "tools"
    exporter = (tools / "export_listings.py").read_text().replace("/usr/bin/objdump", objdump)
    (work / "export_listings.py").write_text(exporter)
    shutil.copyfile(tools / "pe_utils.py", work / "pe_utils.py")
    sys.path.insert(0, str(work))
    from export_listings import export_pe_listings

    exe = info["dinerdash2.exe"]
    dll = info["pflib.dll"]
    (work / "Game Files").symlink_to(game, target_is_directory=True)
    (work / "globals.toml").write_text("")
    (work / "game.toml").write_text(f"""
[game]
id = "dinerdash2"
name = "Diner Dash 2"
app_name = "DD2"
bundle_id = "com.dinerdash.collection.dd2"
executable = "dinerdash2.exe"
developer_exe = "Game Files/dinerdash2.exe"
sha256 = "{EDITION['dinerdash2.exe']}"
image_base = {exe['base']}
entry_point = {exe['entry']}
heap_base = 0x01000000
guest_size = 0x11000000
guest_root = 'C:\\DinerDash2'
[modules.aux.pflib]
name = "pflib.dll"
path = "Game Files/pflib.dll"
sha256 = "{EDITION['pflib.dll']}"
base = {dll['base']}
size = {dll['size']}
function_alignment = 16
listings = "analysis/pflib.dll"
entry_points = {[dll['entry'], *targets]}
[translate]
listings = "analysis/dinerdash2.exe"
animation_counter = 0
entry_points = {[exe['entry']]}
""")
    ready = True
    for name in EDITION:
        entry = info[name]["entry"]
        listings = work / "analysis" / name
        stats = export_pe_listings(game / name, listings, {entry: "ModuleEntry"})
        report = work / (name + ".json")
        out = work / ("exe" if name == "dinerdash2.exe" else "dll")
        cmd = [sys.executable, kit / "tools/recomp/translate.py", "--game", work,
               "--report", report, "--out", out, "--quiet"]
        if name == "pflib.dll":
            cmd.extend(["--module", "pflib"])
        run = subprocess.run(cmd, capture_output=True, text=True)
        print(f"{name}: {stats['exported_listings']} listings", flush=True)
        if run.returncode:
            ready = False
            print((run.stderr.strip() or "Translation failed").splitlines()[-1], flush=True)
            # Collect coverage even when strict translation stops before writing a report.
            if "TranslateError" not in run.stderr:
                raise RuntimeError(run.stderr)
            cmd.extend(["--allow-unmodelled", "local audit", "--allow-table-gaps", "local audit"])
            run = subprocess.run(cmd, capture_output=True, text=True)
        if not report.exists():
            raise RuntimeError(run.stderr)
        data = json.loads(report.read_text())
        gaps = {key: len(data[key]) for key in (
            "failures", "unmodelled", "table_gaps", "table_sites_undecoded", "blocks_withdrawn")}
        print(f"Translated {data['functions_ok']}/{data['functions_total']}, {gaps}")
        if run.returncode or any(gaps.values()):
            ready = False
        issues = Counter("missing dispatch" if reason.startswith("dispatches to ") else reason.split()[0]
                         for _, reason in data["unmodelled"])
        if issues:
            print("Unmodelled:", issues.most_common(5))
        table = (out / "table.c").read_text().split("func_addrs[] = {", 1)[1].split("};", 1)[0]
        addresses = {int(value, 16) for value in re.findall(r"0x([0-9a-fA-F]+)u", table)}
        expected = {entry}
        if name == "pflib.dll":
            expected.update(targets)
        missing = expected - addresses
        print(f"Missing required entry points: {len(missing)}", flush=True)
        if missing:
            print("Missing addresses:", [hex(a) for a in sorted(missing)])
            ready = False
    return ready


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("gamefiles", type=Path)
    parser.add_argument("--reference", type=Path)
    args = parser.parse_args()
    game = args.gamefiles.resolve()
    info, targets = inspect_edition(game)
    print(json.dumps(info, indent=2), flush=True)
    if args.reference:
        with tempfile.TemporaryDirectory() as folder:
            if not probe(game, args.reference.resolve(), Path(folder), info, targets):
                raise SystemExit("Strict translation incomplete. Diagnostic output discarded.")


if __name__ == "__main__":
    main()
