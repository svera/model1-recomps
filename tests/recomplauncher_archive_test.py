"""Check the contents of a combined desktop release archive."""
import json
from pathlib import Path
import plistlib
import struct
import sys
import tarfile
import zipfile


if len(sys.argv) != 3 or sys.argv[1] not in ("mac", "win", "linux"):
    raise SystemExit("usage: recomplauncher_archive_test.py mac|win|linux ARCHIVE")

platform, archive = sys.argv[1], Path(sys.argv[2])
expected = {
    "win": [
        "Model1Recomp.exe", "SDL3.dll",
        "games/vr/VirtuaRacingRefueled.exe", "games/swa/StarWarsArcade.exe",
        "games/wingwar/WingWar.exe",
    ],
    "mac": [
        "Model1Recomp.app/Contents/MacOS/Model1Recomp",
        "games/vr/Virtua Racing Refueled.app/Contents/MacOS/Virtua Racing Refueled",
        "games/swa/Star Wars Arcade Recomp.app/Contents/MacOS/Star Wars Arcade Recomp",
        "games/wingwar/Wing War Recomp.app/Contents/MacOS/Wing War Recomp",
    ],
    "linux": [
        "AppRun", "Model1Recomp", "games/vr/vr", "games/swa/swa", "games/wingwar/wingwar",
        "APPIMAGE-LICENSE.txt",
        "games/vr/lib/libSDL3.so.0",
    ],
}[platform]

assets = Path(__file__).resolve().parents[1] / "assets/pack"
if platform == "linux":
    with tarfile.open(archive, "r:gz") as package:
        members = {member.name.removeprefix("./"): member for member in package.getmembers()}
        assert all(name in members and members[name].isfile() for name in expected), expected
        assert all(members[name].mode & 0o111 for name in expected[:5])
        manifest = json.load(package.extractfile(members["recomplauncher.json"]))
        assert package.extractfile(members["model1-recomp.png"]).read() == (assets / "icon.png").read_bytes()
        names = members
else:
    with zipfile.ZipFile(archive) as package:
        names = package.namelist()
        assert all(name in names for name in expected), expected
        assert package.testzip() is None
        if platform == "mac":
            assert all((package.getinfo(name).external_attr >> 16) & 0o111 for name in expected)
            info = plistlib.loads(package.read("Model1Recomp.app/Contents/Info.plist"))
            assert info["CFBundleIconFile"] == "Model1Recomp.icns"
            assert package.read("Model1Recomp.app/Contents/Resources/Model1Recomp.icns") == (assets / "Model1Recomp.icns").read_bytes()
        else:
            icon = (assets / "Model1Recomp.ico").read_bytes()
            size, offset = struct.unpack_from("<II", icon, 6 + 8)
            assert icon[offset:offset + size] in package.read("Model1Recomp.exe")
        manifest = json.loads(package.read("recomplauncher.json"))

source = json.loads((Path(__file__).resolve().parents[1] / "tools/release/recomplauncher.json").read_text())
assert manifest == source
assert not any(Path(name).name.lower() in
               {"vr.zip", "swa.zip", "wingwar.zip", "model1io.zip", "model1io2.zip"} for name in names)
print(f"{platform} pack archive checks passed")
