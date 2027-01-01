"""Nonvisual LAN checks through the desktop's real menu/event path."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile


binary, regions = (Path(arg).resolve() for arg in sys.argv[1:3])
count = int(sys.argv[3]) if len(sys.argv) > 3 else 2
time_scale = float(sys.argv[4]) if len(sys.argv) > 4 else 2.0
test_worker = os.environ.get("M1_MULTIPLAYER_GAME_THREAD") is not None
quit_race = os.environ.get("M1_TEST_QUIT_RACE")
attract_no_pause = os.environ.get("M1_TEST_ATTRACT_NO_PAUSE")
assert 2 <= count <= 4
assert time_scale > 0
assert not quit_race or (count == 2 and quit_race in ("host", "guest"))
assert not attract_no_pause or (count == 2 and not quit_race)


def menu_events(first):
    events = [f"{first}:escape"]
    events += [f"{first + 2 + i * 2}:down" for i in range(5)]
    return events + [f"{first + 16}:return"]


with tempfile.TemporaryDirectory(prefix="vr-lan-desktop-") as directory:
    root = Path(directory)
    processes = []
    logs = []
    for player in range(count):
        data = root / str(player)
        data.mkdir()
        for region in regions.glob("*.bin"):
            (data / region.name).symlink_to(region)
        # No GPU startup verification, captures, screenshots or pixel comparisons.
        (data / "settings.ini").write_text(
            f"renderer_3d = 0\nscale = 1\nantialiasing = 1\nfps = {120 if test_worker else 30}\n")
        events = [f"{1000 + (int(at) - 10) * 40}:{name}"
                  for at, name in (event.split(":", 1) for event in menu_events(10))]
        if player == 0:
            events += ["2000:return", f"{15000 if count > 2 else 6500}:return", "20000:1", "21000:1", "55000:status",
                       "60000:escape", "61000:status", "62000:status", "64000:escape",
                       "69000:status", "70000:p", "71000:status", "72000:status",
                       "74000:p", "78000:escape", "79000:status", "82000:status",
                       "90000:status", "92000:close"]
        elif player == 1:
            events += ["2000:down", "2200:return", "4500:down", "4700:return",
                       "20000:1", "21000:1", "52000:escape", "53000:status", "54000:escape",
                       "55000:status", "57000:p", "61000:status", "62000:status",
                       "69000:status", "71000:status", "71500:p", "72000:status",
                       "85000:close"]
        else:
            search_at = 2000 + (player - 1) * 3000
            events += [f"{search_at}:down", f"{search_at + 200}:return", f"{search_at + 2300}:down",
                       f"{search_at + 2500}:return", "20000:1", "21000:1", "55000:status",
                       "61000:status", "62000:status"]
            if player == 2:
                events += ["69000:status", "71000:status", "72000:status", "80000:close"]
            else:
                events += ["65000:close"]
        if quit_race:
            events = events[:7]
            events += (["2000:return", "6500:return"] if player == 0 else
                       ["2000:down", "2200:return", "4500:down", "4700:return"])
            events += ["10000:status", "20000:1", "21000:1", "55000:status"]
            if player == (0 if quit_race == "host" else 1):
                events += ["56000:escape", "56500:up", "57000:return", "59000:status", "62000:status"]
            else:
                events += ["62000:status"]
            events += ["65000:close"]
        if attract_no_pause:
            events = ["1000:escape", "1080:down", "1160:down", "1240:down",
                      "1320:down", "1400:down", "1560:return"]
            events += (["2000:return", "6500:return"] if player == 0 else
                       ["2000:down", "2200:return", "4500:down", "4700:return"])
            events += (["10500:status", "10700:p", "11000:status", "11200:escape",
                        "11300:down", "11400:down", "11500:down", "11600:down", "11700:down",
                        "11900:return", "12500:status", "13000:status", "13200:escape",
                        "13400:escape", "14000:status", "15000:close"]
                       if player == 0 else
                       ["10500:status", "11000:status", "12000:status", "13000:status",
                        "14000:status", "15000:close"])
        if not quit_race and not attract_no_pause:
            events += [f"{18500 if count > 2 else 10000}:status"]
        events = [f"{int(int(at) * time_scale) if int(at) >= 20000 else at}:{name}"
                  for at, name in (event.split(":", 1) for event in events)]
        env = dict(os.environ, M1_HIDDEN="1", M1_QUIT_AFTER="-1", M1_SAVE="1",
                   M1_EVENTS_MS=",".join(events), M1_CPU_2D="1",
                   SDL_VIDEODRIVER="dummy", SDL_RENDER_DRIVER="software", SDL_AUDIODRIVER="dummy",
                   SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT="0x1209/0x0001")
        env["M1_EVENTS_AT"] = "10:tab,600:up-tab"
        log = (root / f"{player}.log").open("w+")
        logs.append(log)
        processes.append(subprocess.Popen([str(binary), str(data)], env=env,
                                          stdout=log, stderr=log))
    try:
        for process in processes:
            assert process.wait(timeout=360) == 0
    finally:
        for process in processes:
            if process.poll() is None:
                process.terminate()
        for process in processes:
            if process.poll() is None:
                try:
                    process.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=10)
        outputs = []
        for log in logs:
            log.seek(0)
            output = log.read(128 * 1024)
            if log.read(1):
                output += "\nDesktop log truncated at 128 KB; investigate repeated diagnostics.\n"
            outputs.append(output)
            log.close()
        for output in outputs:
            print(output)
    identities = []
    for output in outputs:
        assert "Model 1 renderer: invalid" not in output, output
        if test_worker:
            ahead = re.search(r"(\d+) ahead frames \((\d+) LAN, (\d+) early\)", output)
            assert ahead and int(ahead[2]) > 0, output
        prepared = re.search(r"LAN: preparing cabinet (\d+),", output)
        assert prepared, output
        player = int(prepared[1])
        identities.append(player)
        boot_complete = f"LAN: cabinet {player} boot complete; showing game"
        assert output.count(boot_complete) == 1, output
        assert output.index(f"LAN: preparing cabinet {player}") < output.index(boot_complete)
        assert output.index(boot_complete) < output.index(f"LAN: status cabinet={player}"), output
    assert sorted(identities) == list(range(1, count + 1)), identities
    if attract_no_pause:
        for player, output in enumerate(outputs):
            states = re.findall(
                r"LAN: status cabinet=\d+ running=(\d+) ticks=(\d+) phase=(\w+) .*menu=(\d+) "
                r"frame=(\d+) ready=\d+ paused=(\d+)", output)
            assert len(states) == 5, output
            assert all(row[0] == "1" and row[2] in ("03", "07") and row[5] == "0" for row in states), output
            assert [row[3] for row in states] == (["0", "0", "1", "1", "0"] if player == 0 else ["0"] * 5), output
            assert all(int(states[i + 1][1]) > int(states[i][1]) for i in range(4)), output
            if not test_worker:
                frames = [int(value) for value in re.findall(
                    r"two cabinets: player=1 .*machine_frame=(\d+)", output)]
                draws = [int(value) for value in re.findall(
                    r"two cabinets: player=1 arcade_draws=(\d+)", output)]
                assert len(frames) == len(draws) == len(states), output
                frame_delta, draw_delta = frames[-1] - frames[0], draws[-1] - draws[0]
                assert frame_delta > 20 and 0.3 * frame_delta <= draw_delta <= 0.6 * frame_delta, output
        print("LAN attract: host pause and menu leave both cabinets running")
        sys.exit(0)
    if quit_race:
        leaving = outputs[0 if quit_race == "host" else 1]
        staying = outputs[1 if quit_race == "host" else 0]
        states = re.findall(r"two cabinets: status frame=(\d+) cabinets=(\d+) .*phase=([0-9a-f]+).*role=(\d+).*menu=(\d+)", leaving)
        assert len(states) >= 4, leaving
        assert any(row[2] in ("12", "13", "14") and row[3] != "0" for row in states), leaving
        assert all(row[1] == "1" and row[2] in ("03", "07") and row[3:] == ("0", "0") for row in states[-2:]), leaving
        assert int(states[-1][0]) > int(states[-2][0]), leaving
        assert re.findall(r"two cabinets: audio paused=(-?\d+)", leaving)[-2:] == ["0", "0"], leaving
        assert "reset complete, 1 cabinet(s) running" in leaving, leaving
        notice = ("The host disconnected. The linked game has ended." if quit_race == "host" else
                  "Fewer than two players remain. The linked game has ended.")
        assert notice in staying, staying
        assert (root / str(0 if quit_race == "host" else 1) / "eeprom_93c46.sav").read_bytes()[12] == 0
        print(f"LAN Quit race ({quit_race}): leaves the room and returns to running solo attract mode")
        sys.exit(0)
    host_status = re.findall(
        r"LAN: status cabinet=(\d+) running=(\d+) ticks=(\d+) phase=(\w+) "
        r"participants=(\d+) menu=(\d+) frame=(\d+)", outputs[0])
    host_status = host_status[1:]
    assert len(host_status) >= 7, host_status
    assert any(int(row[2]) > 100 and row[1] == "1" for row in host_status)
    assert any(row[4] == str(count) and row[3] == "14" for row in host_status), host_status
    for output in outputs:
        assert f"participants={count}" in output, output
    assert host_status[1][2] == host_status[2][2], host_status
    assert host_status[1][6] == host_status[2][6], host_status
    assert int(host_status[3][2]) > int(host_status[2][2]), host_status
    assert host_status[4][2] == host_status[5][2], host_status
    assert host_status[-2][0] == "1" and host_status[-2][5] == "1", host_status
    for output in outputs[:2]:
        for value in (3, 2, 1):
            assert f"LAN: resuming in {value}..." in output, output
        assert "LAN: paused by host" in output, output
        paused_status = re.findall(r"LAN: status .*frame=(\d+) ready=\d+ paused=1 countdown=0", output)
        assert len(paused_status) >= 4, output
        assert paused_status[0] == paused_status[1], paused_status
        assert paused_status[2] == paused_status[3], paused_status
    guest_status = re.findall(
        r"LAN: status .*ticks=(\d+) .*menu=(\d+) frame=(\d+) ready=\d+ paused=(\d+)", outputs[1])
    guest_status = guest_status[1:]
    assert guest_status[0][1] == "1" and guest_status[0][3] == "0", guest_status
    assert int(guest_status[1][0]) > int(guest_status[0][0]), guest_status
    assert host_status[-1][0] == "0", host_status  # guest closed: returned to room
    assert host_status[-1][3] in ("03", "07", "10"), host_status  # can start again from the room
    assert "Fewer than two players remain. The linked game has ended." in outputs[0]
    if count > 2:
        assert re.search(r"LAN: status cabinet=1 running=1 .*racers=2", outputs[0]), outputs[0]
        assert f"cabinet {identities[-1]} disconnected" in outputs[0], outputs[0]
    for player in range(count):
        # Session master/slave roles must never replace the standalone EEPROM.
        eeprom = (root / str(player) / "eeprom_93c46.sav").read_bytes()
        assert eeprom[12] == 0
    local_env = dict(os.environ, M1_HIDDEN="1", M1_QUIT_AFTER="2000", M1_CPU_2D="1",
                     SDL_VIDEODRIVER="dummy", SDL_RENDER_DRIVER="software", SDL_AUDIODRIVER="dummy",
                     M1_EVENTS_AT="10:pad2,120:status,140:disconnect2,180:status,200:close",
                     SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT="0x1209/0x0001")
    local = subprocess.run([str(binary), str(root / "0")], env=local_env,
                           capture_output=True, text=True, timeout=120)
    print(local.stderr)
    assert local.returncode == 0, local.stderr
    assert "player 2 joined" in local.stderr
    assert re.search(r"status .*cabinets=2 .*role=1", local.stderr)
    assert "player 2 controller disconnected; returned to solo play" in local.stderr
    assert re.search(r"status .*cabinets=1 .*role=0", local.stderr)
    print(f"LAN desktop ({count} racers): create/find/join/start, host-only pause, "
          "3-2-1 resume, guest loss, last-racer teardown and saves passed")
    print("Local split-screen join/disconnect still works after a LAN session")
