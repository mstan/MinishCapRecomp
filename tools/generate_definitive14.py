#!/usr/bin/env python3
"""Generate stock + the exact separately supplied USA Definitive Edition 1.4.

This developer build step accepts only the supported original ROM and author
patch. Runtime players select the original cartridge and the same exact IPS
through the Mods required-input picker. Neither original input is changed.
Only native program sources are generated; the Definitive Edition overlay is
compiled directly from memory.
"""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess

STOCK = "b4bd50e4131b027c334547b4524e2dbbd4227130"
PATCH = "c96b61dff8563d4b9e1fe5730c985f1523aca57f89a6f0a4655b11313c6c24b2"
PROGRAM = "5de00d88ecc367c9d374c6b2601caa51a17ca743"

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, required=True)
    parser.add_argument("--rom", type=Path, required=True)
    parser.add_argument("--ips", type=Path, required=True)
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    root = Path(__file__).resolve().parent.parent
    out = (args.out or root / "build/generated").resolve()
    original = args.rom.read_bytes()
    patch = args.ips.read_bytes()
    if len(original) != 0x1000000 or hashlib.sha1(original).hexdigest() != STOCK:
        parser.error("Expected the supported original USA cartridge")
    if len(patch) != 26644 or hashlib.sha256(patch).hexdigest() != PATCH:
        parser.error("Expected the exact Definitive Edition USA 1.4 IPS")
    # Remove the obsolete runtime-data header from older generated trees. The
    # runtime now reads this data only from the player's selected original IPS.
    (out / "definitive14/de14_rom_data.h").unlink(missing_ok=True)
    source_configs = [root / "symbols/minishcap.toml", root / "symbols/minishcap_reviewed.toml"]
    inputs = [args.compiler.resolve(), Path(__file__).resolve(), *source_configs]
    identity = {"original": hashlib.sha1(original).hexdigest(),
                "patch": hashlib.sha256(patch).hexdigest(),
                "inputs": [[str(path), hashlib.sha256(path.read_bytes()).hexdigest()]
                           for path in inputs]}
    stamp = out / "minish_generation.json"
    if stamp.is_file():
        previous = json.loads(stamp.read_text(encoding="utf-8"))
        outputs = previous.get("outputs", [])
        if (previous.get("identity") == identity and outputs
                and all((out / name).is_file() for name in outputs)):
            print(f"Native stock and Definitive Edition sources current: {out}")
            return
    subprocess.run([str(args.compiler.resolve()), "--rom", str(args.rom.resolve()),
        *[arg for config in source_configs for arg in ("--config", str(config))],
        "--out", str(out)], check=True)
    subprocess.run([str(args.compiler.resolve()), "--rom", str(args.rom.resolve()),
        *[arg for config in source_configs for arg in ("--config", str(config))],
        "--rom-ips", str(args.ips.resolve()), "--rom-ips-sha1", hashlib.sha1(patch).hexdigest(),
        "--overlay-sha1", PROGRAM, "--output-prefix", "de14_", "--no-symbol-map",
        "--out", str(out / "definitive14")], check=True)
    outputs = [str(path.relative_to(out).as_posix())
               for directory in (out, out / "definitive14")
               for path in sorted(directory.iterdir())
               if path.is_file() and path.suffix in (".cpp", ".c", ".h")]
    stamp.write_text(json.dumps({"identity": identity, "outputs": outputs}, indent=2)
                     + "\n", encoding="utf-8")

if __name__ == "__main__":
    main()
