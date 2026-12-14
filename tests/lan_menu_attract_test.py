"""Nonvisual attract-mode checks through each game's LAN menu."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile


binary, regions = (Path(arg).resolve() for arg in sys.argv[1:3])
downs = int(sys.argv[3])

with tempfile.TemporaryDirectory(prefix="lan-menu-attract-") as directory:
    data = Path(directory)
    for region in regions.glob("*.bin"):
        (data / region.name).symlink_to(region)
    (data / "settings.ini").write_text("renderer_3d = 0\nscale = 1\nfps = 30\n")

    for role in ("host", "search"):
        events = ["1000:escape"] + [f"{1080 + i * 80}:down" for i in range(downs)]
        events += ["1640:return", "1800:status", "2200:status"]
        if role == "search":
            events += ["2400:down", "2480:return"]
        else:
            events += ["2480:return"]
        events += ["3000:status", "3600:status", "3900:escape", "4100:escape", "4500:escape"]
        events += [f"{4580 + i * 80}:down" for i in range(downs)]
        events += ["5200:return", "5500:status", "6100:status", "6300:down"]
        if role == "search":
            events += ["6380:down"]
        events += ["6460:return", "6900:status", "7500:status", "8000:close"]
        env = dict(os.environ, M1_HIDDEN="1", M1_QUIT_AFTER="-1", M1_CPU_2D="1",
                   M1_NO_GPU_RENDERER="1", M1_EVENTS_MS=",".join(events),
                   SDL_VIDEODRIVER="dummy", SDL_RENDER_DRIVER="software", SDL_AUDIODRIVER="dummy",
                   SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT="0x1209/0x0001")
        for key in ("M1_EVENTS_AT", "M1_MENU_KEYS", "M1_SCRIPT", "M1_SHOT_AT"):
            env.pop(key, None)
        run = subprocess.run([str(binary), str(data)], env=env, capture_output=True, text=True, timeout=120)
        assert run.returncode == 0, run.stderr
        states = re.findall(r"two cabinets: status frame=(\d+).*menu=(\d+)", run.stderr)
        assert len(states) == 8, run.stderr
        for first, second in zip(states[::2], states[1::2]):
            assert first[1] == second[1] == "1" and int(second[0]) > int(first[0]), run.stderr
        assert len(re.findall(r"LAN: status cabinet=", run.stderr)) == 4, run.stderr
        print(f"LAN {role}: attract continues on entry, in the lobby, after reopening and leaving")

    events = ["700:p", "1000:escape"] + [f"{1080 + i * 80}:down" for i in range(downs + 1)]
    events += ["1640:return", "1800:status", "2200:status", "2500:close"]
    env["M1_EVENTS_MS"] = ",".join(events)
    run = subprocess.run([str(binary), str(data)], env=env, capture_output=True, text=True, timeout=120)
    assert run.returncode == 0, run.stderr
    states = re.findall(r"two cabinets: status frame=(\d+).*menu=(\d+)", run.stderr)
    assert len(states) == 2 and states[0] == states[1] and states[0][1] == "1", run.stderr
    print("LAN menu: explicitly paused attract mode stays paused")

    events = ["1000:escape", "1080:down", "1160:down", "1240:down", "1320:return",
              "1400:down", "1480:right", "1560:escape"]
    events += [f"{1640 + i * 80}:down" for i in range(downs - 3)]
    events += ["1880:return", "2500:status", "3100:status", "3500:close"]
    env["M1_EVENTS_MS"] = ",".join(events)
    run = subprocess.run([str(binary), str(data)], env=env, capture_output=True, text=True, timeout=120)
    assert run.returncode == 0, run.stderr
    states = re.findall(r"two cabinets: status frame=(\d+).*menu=(\d+)", run.stderr)
    assert "reset complete, 1 cabinet(s) running" in run.stderr, run.stderr
    assert len(states) == 2 and states[0][1] == states[1][1] == "1" and int(states[1][0]) > int(states[0][0]), run.stderr
    print("LAN menu: attract resumes after applying a restart-required game setting")
