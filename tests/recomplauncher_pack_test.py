"""Nonvisual tests for the RecompLauncher desktop pack."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]
manifest = json.loads((ROOT / "tools/release/recomplauncher.json").read_text())
games = {game["id"]: game for game in manifest["games"]}
inputs = {item["id"]: item for item in manifest["inputs"]}
assert set(games) == {"vr", "swa", "wingwar"}
for game_id, game in games.items():
    assert game["opens"] == "game"
    assert f"--game={game_id}" in game["args"]
    assert set(game["inputs"]) == {game_id, game_id + "io"}
    assert inputs[game_id]["role"] == "game"
    assert inputs[game_id + "io"]["role"] == "other"
    assert inputs[game_id + "io"]["optional"]
    assert f"--game-zip={{input:{game_id}}}" in game["args"]
    assert f"--io-zip={{input:{game_id}io}}" in game["args"]
    assert all(path.startswith(f"{{data}}/{game_id}/") for path in game["saves"])

if len(sys.argv) > 1:
    built_starter = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory(prefix="model1 pack ") as tmp:
        root = Path(tmp) / "pack ü"
        root.mkdir()
        if sys.platform == "darwin" and built_starter.is_dir():
            app = root / "Model1Recomp.app"
            shutil.copytree(built_starter, app)
            starter = app / "Contents/MacOS/Model1Recomp"
            paths = {
                "vr": "games/vr/Virtua Racing Refueled.app/Contents/MacOS/Virtua Racing Refueled",
                "swa": "games/swa/Star Wars Arcade Recomp.app/Contents/MacOS/Star Wars Arcade Recomp",
                "wingwar": "games/wingwar/Wing War Recomp.app/Contents/MacOS/Wing War Recomp",
            }
        elif sys.platform.startswith("linux") and built_starter.is_file():
            starter = root / "Model1Recomp"
            shutil.copy2(built_starter, starter)
            lib = root / "games/vr/lib"
            lib.mkdir(parents=True)
            shutil.copy2(built_starter.parent / "games/vr/lib/libSDL3.so.0", lib)
            paths = {game_id: f"games/{game_id}/{game_id}" for game_id in games}
        else:
            raise SystemExit("pass a built macOS starter .app or Linux starter binary")
        for game_id, relative in paths.items():
            target = root / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(
                f"#!{sys.executable}\n"
                "import json, os, sys\n"
                "with open(os.environ['PACK_TEST_OUT'], 'w') as f: json.dump({'args': sys.argv, 'cwd': os.getcwd()}, f)\n"
                "sys.exit(17)\n"
            )
            target.chmod(0o755)
            output = root / "arguments.json"
            env = dict(os.environ, PACK_TEST_OUT=str(output))
            game_zip = str(root / "game copy ü.zip")
            io_zip = str(root / "I O.zip")
            result = subprocess.run(
                [str(starter), f"--game={game_id}", f"--game-zip={game_zip}", f"--io-zip={io_zip}"],
                cwd=tmp, env=env, timeout=30
            )
            assert result.returncode == 17, (game_id, result.returncode)
            actual = json.loads(output.read_text())
            assert actual["args"][1:] == [f"--game-zip={game_zip}", f"--io-zip={io_zip}"], actual
            assert Path(actual["cwd"]).resolve() == target.parent.resolve(), actual

print("RecompLauncher pack manifest and starter checks passed")
