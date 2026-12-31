"""Exercise desktop ROM discovery with the player's own Virtua Fighter set."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


if len(sys.argv) != 4:
    raise SystemExit("usage: rom_discovery_test.py vf-native vf.zip model1io.zip")
binary, game_zip, io_zip = (Path(arg).resolve() for arg in sys.argv[1:])
if not all(path.is_file() for path in (binary, game_zip, io_zip)):
    raise SystemExit("the host and both ROM archives must exist")


def run_case(name, sources, expected, configured="", bundle=False):
    with tempfile.TemporaryDirectory(prefix="rom-discovery-") as tmp:
        root = Path(tmp)
        program, data, keep, custom = (root / part for part in ("program", "data", "keep", "custom"))
        for directory in (program, data, keep, custom):
            directory.mkdir()
        exe = program / binary.name
        if bundle:
            exe = program / "Game.app" / "Contents" / "MacOS" / binary.name
            exe.parent.mkdir(parents=True)
            (exe.parent.parent / "Resources").mkdir()
            (exe.parent.parent / "Info.plist").write_text(
                '<?xml version="1.0" encoding="UTF-8"?>'
                '<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" '
                '"http://www.apple.com/DTDs/PropertyList-1.0.dtd">'
                '<plist version="1.0"><dict><key>CFBundleExecutable</key><string>'
                + binary.name + '</string><key>CFBundleIdentifier</key>'
                '<string>test.rom-discovery</string><key>CFBundlePackageType</key>'
                '<string>APPL</string></dict></plist>', encoding="utf-8")
        shutil.copy2(binary, exe)
        locations = {"root": program, "sub": program / "roms", "own": data / "roms",
                     "kept": keep / "roms", "custom": custom}
        for location, valid in sources.items():
            folder = locations[location]
            folder.mkdir(parents=True, exist_ok=True)
            if valid:
                if valid != "io_only":
                    (folder / "vf.zip").symlink_to(game_zip)
                if valid != "no_io":
                    (folder / "model1io.zip").symlink_to(io_zip)
            else:
                (folder / "vf.zip").write_bytes(b"not a ROM archive")
        env = os.environ.copy()
        for key in ("M1_ROMS", "M1_SCRIPT", "M1_SAVE", "M1_SHOT_AT"):
            env.pop(key, None)
        env.update(M1_DATA=str(data), M1_KEEP=str(keep), M1_HIDDEN="1", M1_QUIT_AFTER="0",
                   M1_NO_GPU_RENDERER="1", SDL_RENDER_DRIVER="software", SDL_AUDIO_DRIVER="dummy")
        command = [str(exe), "--interp"]
        if configured == "argument":
            command += ["--roms", str(custom)]
        elif configured == "environment":
            env["M1_ROMS"] = str(custom)
        elif configured == "settings":
            (data / "settings.ini").write_text(f"roms_folder = {custom}\n", encoding="utf-8")
        result = subprocess.run(command, cwd=root, env=env, capture_output=True, text=True, timeout=120)
        log_file = data / "log.txt"
        log = (log_file.read_text(errors="replace") if log_file.exists() else "") + result.stderr
        if expected is None:
            assert result.returncode == 1 and "hidden: no picker" in log, (name, result.returncode, log)
        else:
            assert result.returncode == 0, (name, result.returncode, log)
            assert f"the game from {locations[expected]}\n" in log, (name, log)
        if configured and sources.get("custom") is False:
            assert (custom / "vf.zip").read_bytes() == b"not a ROM archive", name


run_case("root", {"root": True}, "root")
run_case("subfolder", {"sub": True}, "sub")
run_case("root before subfolder", {"root": True, "sub": True}, "root")
run_case("invalid root", {"root": False, "sub": True}, "sub")
run_case("incomplete root", {"root": "no_io", "sub": True}, "sub")
run_case("no merging folders", {"root": "no_io", "sub": "io_only"}, None)
for source in ("argument", "environment", "settings"):
    run_case(f"{source} folder first", {"root": True, "custom": True}, "custom", configured=source)
run_case("invalid configured folder", {"root": True, "custom": False}, "root", configured="argument")
run_case("saved after invalid candidates", {"root": False, "own": False, "kept": True}, "kept")
run_case("saved after missing configured folder", {"kept": True}, "kept", configured="argument")
run_case("no valid set", {"root": False, "sub": False}, None)
if sys.platform == "darwin":
    run_case("macOS app folder", {"root": True}, "root", bundle=True)
print("ROM discovery: search priority, invalid sets and saved fallback verified")
