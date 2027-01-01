"""Exercise launcher-selected ROMs and launcher data paths in desktop hosts."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


if len(sys.argv) not in (4, 5):
    raise SystemExit("usage: recomplauncher_host_test.py vr-native swa-native wingwar-native [rom-folder]")

binaries = dict(zip(("vr", "swa", "wingwar"), (Path(p).resolve() for p in sys.argv[1:4])))
roms = Path(sys.argv[4]).resolve() if len(sys.argv) == 5 else None
with tempfile.TemporaryDirectory(prefix="model1 launcher ") as tmp:
    root = Path(tmp)
    programs = root / "programs"
    programs.mkdir()
    (programs / "portable.txt").touch()
    data = root / "launcher data"
    other = root / "other data"
    selected = root / "selected ü"
    selected.mkdir()
    env = os.environ.copy()
    env.update(RECOMPLAUNCHER_DATA=str(data), M1_DATA=str(other), M1_HIDDEN="1",
               M1_VALIDATE_ROMS="1")
    for key in ("M1_ROMS", "M1_KEEP", "M1_SCRIPT"):
        env.pop(key, None)

    for game_id, source in binaries.items():
        program = programs / source.name
        shutil.copy2(source, program)
        game_zip = selected / f"{game_id}.zip"
        game_zip.write_bytes(b"not a zip")
        command = [str(program), "--interp", f"--game-zip={game_zip}"]
        result = subprocess.run(command, cwd=root, env=env, capture_output=True, timeout=120)
        log = (data / game_id / "log.txt").read_text(errors="replace")
        assert result.returncode != 0 and "Couldn't read" in log, (game_id, result.returncode, log)
        assert not other.exists()
        assert not (programs / "settings.ini").exists()
        result = subprocess.run([str(program), "--io-zip=missing.zip"], cwd=root, env=env,
                                capture_output=True, timeout=30)
        assert result.returncode == 2 and b"requires --game-zip" in result.stderr
        result = subprocess.run([str(program), "--game-zip="], cwd=root, env=env,
                                capture_output=True, timeout=30)
        assert result.returncode == 2 and b"needs a file path" in result.stderr
        if roms:
            game_zip.unlink()
            game_zip.symlink_to(roms / f"{game_id}.zip")
            io_zip = root / ("model1io2.zip" if game_id == "wingwar" else "model1io.zip")
            if not io_zip.exists():
                io_zip.symlink_to(roms / io_zip.name)
            result = subprocess.run(command + [f"--io-zip={io_zip}"], cwd=root, env=env,
                                    capture_output=True, timeout=120)
            log = (data / game_id / "log.txt").read_text(errors="replace")
            assert result.returncode == 0, (game_id, result.returncode, log, result.stderr)
            assert not (data / game_id / "roms").exists()
            assert game_zip.is_symlink() and io_zip.is_symlink()
            invalid_io = root / "invalid-io.zip"
            invalid_io.write_bytes(b"not a zip")
            result = subprocess.run(command + [f"--io-zip={invalid_io}"], cwd=root, env=env,
                                    capture_output=True, timeout=120)
            log = (data / game_id / "log.txt").read_text(errors="replace")
            assert result.returncode != 0 and str(invalid_io) in log, (game_id, log)
            beside = selected / io_zip.name
            beside.symlink_to(io_zip)
            result = subprocess.run(command, cwd=root, env=env, capture_output=True, timeout=120)
            log = (data / game_id / "log.txt").read_text(errors="replace")
            assert result.returncode == 0, (game_id, result.returncode, log)
            beside.unlink()

print("Launcher ROM and data-path checks passed")
