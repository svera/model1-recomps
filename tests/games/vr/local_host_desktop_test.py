"""Nonvisual checks for the shared local-cabinet host."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile


vr, wingwar, regions, test_host = (Path(arg).resolve() for arg in sys.argv[1:5])
with tempfile.TemporaryDirectory(prefix="vr-local-host-") as directory:
    data = Path(directory)
    for region in regions.glob("*.bin"):
        (data / region.name).symlink_to(region)
    (data / "settings.ini").write_text("renderer_3d = 0\n", encoding="utf-8")
    env = dict(os.environ, M1_HIDDEN="1", M1_QUIT_AFTER="2000", M1_SAVE="1",
               M1_NO_GPU_RENDERER="1", SDL_RENDER_DRIVER="software")
    for key in ("M1_SHOT_AT", "M1_EVENTS_MS", "M1_SCRIPT", "M1_GPU_CHECK", "M1_GPU3D_CHECK"):
        env.pop(key, None)

    def run(events, *options, binary=vr, frames=2000, timed_events=None):
        test_env = dict(env, M1_EVENTS_AT=events, M1_QUIT_AFTER=str(frames))
        if timed_events is not None:
            test_env["M1_EVENTS_MS"] = timed_events
        result = subprocess.run(
            [str(binary), str(data), "--scale", "1", *options],
            env=test_env,
            capture_output=True, text=True, timeout=120)
        assert result.returncode == 0, result.stderr
        return result.stderr

    if sys.argv[5:] == ["--solo-arcade-cadence"]:
        for fps in (30, 120):
            (data / "settings.ini").write_text(f"renderer_3d = 0\nfps = {fps}\n", encoding="utf-8")
            output = run("200:status,600:status,610:close", frames=10000)
            frames = [int(value) for value in re.findall(
                r"two cabinets: player=1 .*machine_frame=(\d+)", output)]
            draws = [int(value) for value in re.findall(
                r"two cabinets: player=1 arcade_draws=(\d+)", output)]
            assert len(frames) == len(draws) == 2, output
            frame_delta, draw_delta = frames[1] - frames[0], draws[1] - draws[0]
            assert frame_delta > 20, output
            if fps == 30:
                assert 0.3 * frame_delta <= draw_delta <= 0.6 * frame_delta, output
            else:
                assert draw_delta == 0, output
        print("VR solo arcade cadence: skipped board ticks and smooth rendering passed")
        sys.exit(0)

    if sys.argv[5:] == ["--split-arcade-cadence"]:
        (data / "settings.ini").write_text("renderer_3d = 0\nfps = 30\n", encoding="utf-8")
        output = run("10:2,250:status,650:status,660:close", frames=10000)
        assert "player 2 joined" in output, output
        for player in (1, 2):
            frames = [int(value) for value in re.findall(
                rf"two cabinets: player={player} .*machine_frame=(\d+)", output)]
            draws = [int(value) for value in re.findall(
                rf"two cabinets: player={player} arcade_draws=(\d+)", output)]
            assert len(frames) == len(draws) == 2, output
            frame_delta, draw_delta = frames[1] - frames[0], draws[1] - draws[0]
            assert frame_delta > 20 and 0.3 * frame_delta <= draw_delta <= 0.6 * frame_delta, output
        print("VR split-screen arcade cadence: both cabinets skip undisplayed board ticks")
        sys.exit(0)

    if sys.argv[5:] == ["--rankings-files"]:
        for single in (False, True):
            folder = data / ("single" if single else "local")
            folder.mkdir()
            for region in regions.glob("*.bin"):
                (folder / region.name).symlink_to(region)
            (folder / "settings.ini").write_text("renderer_3d = 0\n", encoding="utf-8")
            test_env = dict(env, SDL_AUDIO_DRIVER="dummy", M1_EVENTS_AT="100:close")
            test_env.pop("M1_QUIT_AFTER", None)
            if single:
                script = folder / "input.script"
                script.write_text("wait 10000\n", encoding="utf-8")
                test_env["M1_SCRIPT"] = str(script)
                test_env["M1_EVENTS_AT"] = "100:esc,110:up,120:return"

            def launch():
                return subprocess.run([str(vr), str(folder), "--scale", "1"], env=test_env,
                                      capture_output=True, text=True, timeout=120)

            result = launch()
            assert result.returncode == 0, result.stderr
            normal = folder / "rankings-normal.sav"
            gp = folder / "rankings-grand-prix.sav"
            saved = bytearray(normal.read_bytes())
            assert len(saved) == 0x6cc
            saved[4:8] = (12345).to_bytes(4, "little")
            normal.write_bytes(saved)
            alternate = bytearray(saved)
            alternate[4:8] = (30000).to_bytes(4, "little")
            gp.write_bytes(alternate)
            result = launch()
            assert result.returncode == 0, result.stderr
            assert int.from_bytes((folder / "nvram.sav").read_bytes()[0xe004:0xe008], "little") == 12345
            assert gp.read_bytes() == alternate
            normal.write_bytes(b"bad")
            result = launch()
            assert result.returncode != 0 and "invalid or unreadable save" in result.stderr, result.stderr
            assert normal.read_bytes() == b"bad"

        shared = data / "shared"
        shared.mkdir()
        for region in regions.glob("*.bin"):
            (shared / region.name).symlink_to(region)
        (shared / "settings.ini").write_text("renderer_3d = 0\n", encoding="utf-8")
        player_two = shared / "two-cabinets" / "2"
        player_two.mkdir(parents=True)
        for directory, normal_time, gp_time in ((shared, 1234, 5000), (player_two, 2345, 6000)):
            for name, time in (("rankings-normal.sav", normal_time), ("rankings-grand-prix.sav", gp_time)):
                entry = bytearray(saved)
                entry[4:8] = time.to_bytes(4, "little")
                entry[0x10:0x14] = time.to_bytes(4, "little")
                (directory / name).write_bytes(entry)
        test_env = dict(env, SDL_AUDIO_DRIVER="dummy", M1_EVENTS_AT="10:2,800:close")
        test_env.pop("M1_QUIT_AFTER", None)
        result = subprocess.run([str(vr), str(shared), "--scale", "1"], env=test_env,
                                capture_output=True, text=True, timeout=120)
        assert result.returncode == 0, result.stderr
        assert "2 cabinet(s) running" in result.stderr, result.stderr
        for name, times in (("rankings-normal.sav", (1234, 2345)), ("rankings-grand-prix.sav", (5000, 6000))):
            merged = (shared / name).read_bytes()
            assert merged == (player_two / name).read_bytes()
            assert tuple(int.from_bytes(merged[i:i + 4], "little") for i in (4, 0x1c)) == times
        primary = bytearray((shared / "rankings-normal.sav").read_bytes())
        primary[4:8] = (1111).to_bytes(4, "little")
        primary[0x10:0x14] = (1111).to_bytes(4, "little")
        (shared / "rankings-normal.sav").write_bytes(primary)
        result = subprocess.run([str(vr), str(shared), "--scale", "1"], env=test_env,
                                capture_output=True, text=True, timeout=120)
        assert result.returncode == 0, result.stderr
        merged = (shared / "rankings-normal.sav").read_bytes()
        assert merged == (player_two / "rankings-normal.sav").read_bytes()
        assert tuple(int.from_bytes(merged[i:i + 4], "little") for i in (4, 0x1c, 0x34)) == (1111, 1234, 2345)

        legacy = data / "legacy"
        legacy.mkdir()
        for region in regions.glob("*.bin"):
            (legacy / region.name).symlink_to(region)
        (legacy / "settings.ini").write_text("renderer_3d = 0\n", encoding="utf-8")
        legacy_player = legacy / "two-cabinets" / "2"
        legacy_player.mkdir(parents=True)
        legacy_primary = bytearray(saved)
        legacy_primary[4:8] = (1234).to_bytes(4, "little")
        legacy_primary[0x10:0x14] = (1234).to_bytes(4, "little")
        (legacy / "rankings-normal.sav").write_bytes(legacy_primary)
        old_nvram = bytearray((folder / "nvram.sav").read_bytes())
        old_nvram[0xe004:0xe008] = (2345).to_bytes(4, "little")
        old_nvram[0xe010:0xe014] = (2345).to_bytes(4, "little")
        (legacy_player / "nvram.sav").write_bytes(old_nvram)
        result = subprocess.run([str(vr), str(legacy), "--scale", "1"], env=test_env,
                                capture_output=True, text=True, timeout=120)
        assert result.returncode == 0, result.stderr
        merged = (legacy / "rankings-normal.sav").read_bytes()
        assert merged == (legacy_player / "rankings-normal.sav").read_bytes()
        assert tuple(int.from_bytes(merged[i:i + 4], "little") for i in (4, 0x1c)) == (1234, 2345)
        print("VR rankings: local players merge mode files and legacy NVRAM across restarts")
        sys.exit(0)

    if sys.argv[5:] == ["--replay-boundary-multiplayer"]:
        env["SDL_AUDIO_DRIVER"] = "dummy"
        output = run(
            "10:fourpads,20:tap1,100:tap2,300:tab,2500:escape,"
            "2502:down,2504:return,2506:up-tab", frames=100000,
            timed_events="200:left,1000:status,1500:status,1600:dpadright,2000:status,2100:close")
        for player in (1, 2):
            states = [tuple(map(int, row)) for row in re.findall(
                rf"two cabinets: replay player={player} position=(\d+) .*paused=(\d+) .*length=(\d+)",
                output)]
            assert len(states) == 3, output
            assert states[0][:2] == states[1][:2] == (0, 1), output
            assert 1 < states[2][0] < states[2][2] and states[2][1] == 0, output
        print("VR multiplayer replay: controller resumes both players after the beginning")
        sys.exit(0)

    if sys.argv[5:] == ["--game-settings"]:
        env["SDL_AUDIO_DRIVER"] = "dummy"
        env["SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT"] = "0x1209/0x0001"
        for players in (1, 2):
            events = (
                "10:escape,12:down,14:down,16:down,18:return,"
                "20:up,22:up,24:right,26:escape,28:escape,30:status,40:close"
                if players == 1 else
                "10:2,100:escape,102:down,104:down,106:down,108:down,110:return,"
                "112:up,114:up,116:right,118:escape,120:escape,122:status,140:close")
            output = run(events)
            assert f"reset complete, {players} cabinet(s) running" in output, output
            assert re.search(rf"cabinets={players} .*menu=0", output), output
        print("VR Game pages: settings directly precede Back; changes restart and preserve local players")
        sys.exit(0)

    if sys.argv[5:] == ["--single-filtered-composition"]:
        script = data / "single-cabinet.script"
        script.write_text("wait 100\npress 0 01 6\nwait 46\npress 0 10 6\nwait 200\npress 0 10 6\nwait 10000\n",
                          encoding="utf-8")
        for show_fps in (False, True):
            (data / "settings.ini").write_text(
                f"renderer_3d = 0\nscreen_filter = 2\ncrt_colours = 1\nshow_fps = {int(show_fps)}\n",
                encoding="utf-8")
            single_env = dict(env, SDL_RENDER_DRIVER="gpu", SDL_AUDIO_DRIVER="dummy", M1_SCRIPT=str(script),
                              M1_WINDOW="640x480", M1_QUIT_AFTER="6300",
                              M1_EVENTS_AT="10:Tab,6000:status,6002:esc,6004:Down,6006:Return,"
                                           "6010:status,6012:esc,6014:status,6016:esc,6018:f4,6020:status,6040:close")
            single_env.pop("M1_NO_GPU_RENDERER", None)
            single = subprocess.run([str(vr), str(data), "--scale", "1"], env=single_env,
                                    capture_output=True, text=True, timeout=120)
            assert single.returncode == 0, single.stderr
            states = re.findall(r"single cabinet: status phase=([0-9a-f]+) frame=(\d+) menu=(\d+) paused=(\d+) replay=(\d+)",
                                single.stderr)
            assert len(states) == 4 and [row[2:] for row in states[1:]] == [
                ("0", "1", "1"), ("1", "1", "1"), ("0", "1", "1")
            ], single.stderr
            assert "CRT colours, brightness and gamma: not on this renderer" not in single.stderr, single.stderr
            assert "unsupported ROM font character" not in single.stderr, single.stderr
        print("VR single-cabinet replay: filtered toast, FPS and menu transitions passed")
        sys.exit(0)

    if sys.argv[5:] in (["--single-quit-race"], ["--single-restart-race"]):
        restart = sys.argv[5] == "--single-restart-race"
        env["SDL_AUDIO_DRIVER"] = "dummy"
        env["SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT"] = "0x1209/0x0001"
        script = data / "single-cabinet.script"
        script.write_text("wait 100\npress 0 01 6\nwait 46\npress 0 10 6\nwait 200\npress 0 10 6\nwait 10000\n", encoding="utf-8")
        for replay in (False, True):
            select = "Up,3014:Up,3016:Return" if restart else "Up,3014:Return"
            events = ("3002:esc,3004:Down,3006:Return,3008:esc,3010:status,"
                      f"3012:{select},3020:status,3100:status" if replay else
                      ("3002:esc,3004:Up,3006:Up,3008:Return,3020:status,3100:status" if restart else
                       "3002:esc,3004:Up,3006:Return,3010:status,3100:status"))
            single_env = dict(env, M1_SCRIPT=str(script), M1_QUIT_AFTER="3200",
                              M1_EVENTS_AT=f"10:Tab,3000:status,{events}")
            single = subprocess.run([str(vr), str(data), "--scale", "1"], env=single_env,
                                    capture_output=True, text=True, timeout=120)
            assert single.returncode == 0, single.stderr
            states = re.findall(r"single cabinet: status phase=([0-9a-f]+) frame=(\d+) menu=(\d+) paused=(\d+) replay=(\d+)", single.stderr)
            assert len(states) == (4 if replay else 3) and states[0][0] in ("12", "13", "14"), single.stderr
            if replay:
                assert states[1][2:] == ("1", "1", "1"), single.stderr
            phases = ("12", "13", "14") if restart else ("03", "07")
            assert all(row[0] in phases and row[2:] == ("0", "0", "0") for row in states[-2:]), single.stderr
            if restart:
                assert states[-2][0] == "12", single.stderr
            assert int(states[-1][1]) > int(states[-2][1]), single.stderr
        print(f"VR single-cabinet {'Restart' if restart else 'Quit'} race: live and instant replay")
        sys.exit(0)

    if sys.argv[5:] == ["--restart-race"]:
        env["SDL_AUDIO_DRIVER"] = "dummy"
        env["SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT"] = "0x1209/0x0001"
        for replay in (False, True):
            enter = "1500:p,1502:down,1504:return,1506:escape" if replay else "1500:escape"
            output = run(f"10:fourpads,20:tap1,100:tab,{enter},1508:status,"
                         "1510:up,1512:up,1514:return,1516:status,1600:status,1602:close", frames=20000)
            states = re.findall(r"two cabinets: status frame=(\d+) cabinets=(\d+) .*phase=([0-9a-f]+).*menu=(\d+)", output)
            assert len(states) == 3 and states[0][1:] == ("1", "14", "1"), output
            assert states[1][1:] == ("1", "12", "0"), output
            assert states[2][1] == "1" and states[2][2] in ("12", "13", "14") and states[2][3] == "0", output
            assert int(states[2][0]) > int(states[1][0]), output
            assert re.findall(r"two cabinets: audio paused=(-?\d+)", output)[1:] == ["0", "0"], output
            assert output.count("restarted the solo race") == 1, output
            assert "two cabinets: replay player=" not in output[output.index("restarted the solo race"):], output
        multiplayer = run(
            "10:fourpads,20:tap1,100:tap2,300:tab,1500:escape,"
            "1502:up,1504:up,1506:return,1508:status,1510:close", frames=20000)
        assert re.search(r"two cabinets: status frame=\d+ cabinets=2 .*phase=14 .*menu=1", multiplayer), multiplayer
        assert "restarted the solo race" not in multiplayer, multiplayer
        print("VR Restart race: solo and instant replay restart the countdown; multiplayer has no restart action")
        sys.exit(0)

    if sys.argv[5:] == ["--quit-race"]:
        env["SDL_AUDIO_DRIVER"] = "dummy"
        env["SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT"] = "0x1209/0x0001"
        for players, replay in ((1, False), (1, True), (2, False)):
            bootstrap = "10:fourpads,20:tap1,100:tab" if players == 1 else "10:fourpads,20:tap1,100:tap2,300:tab"
            enter = "1500:p,1502:down,1504:return,1506:escape" if replay else "1500:escape"
            output = run(
                f"{bootstrap},{enter},1508:status,1510:up,1512:return,"
                "1520:status,1600:status,1602:close", frames=20000)
            states = re.findall(r"two cabinets: status frame=(\d+) cabinets=(\d+) .*phase=([0-9a-f]+).*menu=(\d+)", output)
            assert len(states) == 3, output
            assert states[0][1:] == (str(players), "14", "1"), output
            assert all(row[1] == str(players) and row[2] in ("03", "07") and row[3] == "0" for row in states[1:]), output
            assert int(states[2][0]) > int(states[1][0]), output
            audio = re.findall(r"two cabinets: audio paused=(-?\d+)", output)
            assert audio[1:] == ["0", "0"], output
            assert f"reset complete, {players} cabinet(s) running" in output, output
            assert "two cabinets: replay player=" not in output[output.index("reset complete"):], output
        attract = run("10:escape,12:up,14:return,16:status,18:close", frames=1000)
        assert "two cabinets: status frame=" not in attract, attract
        print("VR Quit race: solo, instant replay and local multiplayer return to running attract mode")
        sys.exit(0)

    if sys.argv[5:] == ["--replay-audio"]:
        env["SDL_AUDIO_DRIVER"] = "dummy"
        output = run(
            "10:fourpads,20:tap1,100:tab,1500:up-tab", frames=100000,
            timed_events="200:p,230:down,260:return,300:home,500:status,"
                         "600:down,800:status,900:down,1100:status,"
                         "1200:up,1400:up,1600:up,1800:status,1900:up,2100:status,"
                         "2200:space,2400:status,2500:left,2600:space,2600:left,2650:status,2700:right,2750:status,"
                         "2800:escape,2900:return,3100:status,3200:close")
        audio_states = [(float(speed), int(eligible)) for speed, eligible in re.findall(
            r"two cabinets: audio paused=-?\d+ queued=-?\d+ speed=([0-9.]+) replay=(\d+)", output)]
        assert audio_states == [(1, 1), (0.5, 1), (0.25, 1), (2, 1), (4, 1), (4, 0), (4, 1), (4, 1), (1, 0)], output
        print("VR replay audio: 0.25x-4x forward/reverse playback, pause mute and exit restores 1x")
        sys.exit(0)

    if sys.argv[5:] == ["--attract-mode-collision"]:
        env["SDL_AUDIO_DRIVER"] = "dummy"
        env["SDL_VIDEODRIVER"] = "dummy"
        env["SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT"] = "0x1209/0x0001"
        bootstrap = "10:tab,900:up-tab"
        output = run(
            bootstrap, frames=100000,
            timed_events="100:status,200:escape,400:status,1000:status,"
                         "1200:escape,1400:status,1500:close")
        states = [(int(frame), int(mode), phase, int(menu)) for frame, mode, phase, menu in re.findall(
            r"two cabinets: status frame=(\d+) cabinets=1 mode=(\d+) phase=([0-9a-f]+).*menu=(\d+)", output)]
        assert len(states) == 4, output
        assert states[0][1:3] == states[1][1:3] == (18, "03"), output
        assert [state[3] for state in states] == [0, 1, 1, 0], output
        assert all(states[i + 1][0] > states[i][0] for i in range(3)), output
        audio = [int(value) for value in re.findall(r"two cabinets: audio paused=(-?\d+)", output)]
        assert audio == [0, 1, 1, 0], output

        unpaused = run(
            bootstrap, frames=100000,
            timed_events="100:status,200:p,300:escape,500:status,900:status,"
                         "1000:escape,1200:status,1300:close")
        states = [(int(frame), int(mode), phase, int(menu)) for frame, mode, phase, menu in re.findall(
            r"two cabinets: status frame=(\d+) cabinets=1 mode=(\d+) phase=([0-9a-f]+).*menu=(\d+)", unpaused)]
        assert len(states) == 4 and states[0][1:3] == (18, "03"), unpaused
        assert [state[3] for state in states] == [0, 1, 1, 0], unpaused
        assert all(states[i + 1][0] > states[i][0] for i in range(3)), unpaused
        print("VR attract menu: mode-byte collision keeps running and ignores pause")
        sys.exit(0)

    if sys.argv[5:] == ["--attract-menu"]:
        env["SDL_AUDIO_DRIVER"] = "dummy"
        env["SDL_VIDEODRIVER"] = "dummy"
        attract = run(
            "10:tab,600:up-tab", frames=100000,
            timed_events="200:status,300:escape,500:status,700:2,750:down,800:return,"
                         "1000:status,1100:escape,1500:status,"
                         "1600:escape,1800:status,1900:close")
        states = [(int(frame), int(cabinets), phase, int(menu)) for frame, cabinets, phase, menu in re.findall(
            r"two cabinets: status frame=(\d+) cabinets=(\d+) .*phase=([0-9a-f]+).*menu=(\d+)", attract)]
        audio = [tuple(map(int, row)) for row in re.findall(r"two cabinets: audio paused=(-?\d+) queued=(-?\d+)", attract)]
        assert len(states) == len(audio) == 5, attract
        assert states[0][2] in ("03", "07") and states[1][2] in ("03", "07"), attract
        assert [state[3] for state in states] == [0, 1, 1, 1, 0], attract
        assert all(state[1] == 1 for state in states), attract
        assert all(states[i + 1][0] > states[i][0] for i in range(1, 4)), attract
        assert [row[0] for row in audio] == [0, 1, 1, 1, 0], attract
        assert all(row[1] == 0 for row in audio[1:4]), attract

        unpaused = run(
            "10:tab,600:up-tab", frames=100000,
            timed_events="200:p,300:escape,500:status,1500:status,"
                         "1600:escape,1800:status,1900:close")
        frames = [int(frame) for frame in re.findall(r"two cabinets: status frame=(\d+)", unpaused)]
        assert len(frames) == 3 and frames[0] < frames[1] < frames[2], unpaused
        print("VR attract menu: dismissal restores audio; simulation continues and ignores pause")
        sys.exit(0)

    if sys.argv[5:] == ["--single-attract-no-pause"]:
        script = data / "single-attract.script"
        script.write_text("wait 100000\n", encoding="utf-8")
        single_env = dict(env, SDL_AUDIO_DRIVER="dummy", SDL_VIDEODRIVER="dummy", M1_SCRIPT=str(script),
                          M1_QUIT_AFTER="850",
                          M1_EVENTS_AT="10:tab,600:up-tab,700:status,702:p,720:status,722:p,740:status,"
                                       "742:escape,760:status,762:escape,780:status,800:close")
        single = subprocess.run([str(vr), str(data), "--scale", "1"], env=single_env,
                                capture_output=True, text=True, timeout=120)
        assert single.returncode == 0, single.stderr
        states = re.findall(r"single cabinet: status phase=([0-9a-f]+) frame=(\d+) menu=(\d+) paused=(\d+) replay=(\d+)",
                            single.stderr)
        assert len(states) == 5 and all(row[0] in ("03", "07") for row in states), single.stderr
        assert [row[2:] for row in states] == [
            ("0", "0", "0"), ("0", "0", "0"), ("0", "0", "0"), ("1", "0", "0"), ("0", "0", "0")
        ], single.stderr
        assert all(int(states[i + 1][1]) > int(states[i][1]) for i in range(4)), single.stderr
        print("VR single-cabinet attract: pause ignored and menu leaves simulation running")
        sys.exit(0)

    if sys.argv[5:] == ["--background-filter"]:
        steps = ",".join(f"{1518 + 4 * i}:down" for i in range(8 + (os.name == "nt")))
        last = 1518 + 4 * (8 + (os.name == "nt"))
        output = run(
            "10:fourpads,20:tap1,100:tab,1494:p,1496:down,1498:return,1502:escape,1504:down,1506:down,1508:return,"
            f"1510:down,1512:return,{steps},{last}:right,{last + 2}:status,"
            f"{last + 4}:escape,{last + 6}:escape,{last + 8}:escape,"
            f"{last + 10}:p,{last + 12}:close",
            frames=20000)
        assert "replay player=1 " in output, output
        assert re.search(r"^background_filter\s*=\s*1\s*$",
                         (data / "settings.ini").read_text(encoding="utf-8"), re.MULTILINE), output
        print("VR replay settings: Background filter can be enabled and saved")
        sys.exit(0)

    if sys.argv[5:] == ["--replay-menu"]:
        instant = run(
            "10:fourpads,20:tap1,100:tab,1500:up-tab",
            frames=100000,
            timed_events="200:p,230:down,260:return,300:home,700:status,800:escape,1000:status,2000:status,"
                         "2100:escape,2500:status,2600:space,2700:status,2800:escape,"
                         "3000:status,4000:status,4100:escape,4200:status,"
                         "4300:escape,4350:down,4400:return,4500:status,4600:escape,"
                         "4800:return,5000:status,5200:close")
        states = [tuple(map(int, row)) for row in re.findall(
            r"two cabinets: replay player=1 position=(\d+) .*paused=(\d+)", instant)]
        live = [(phase, int(frame)) for phase, frame in re.findall(
            r"player=1 phase=([0-9a-f]+) .*machine_frame=(\d+)", instant)]
        assert len(states) == 9 and len(live) == 10, instant
        assert states[0][1] == states[1][1] == states[2][1] == states[3][1] == 0, instant
        assert states[1][0] == states[2][0] and states[3][0] > states[2][0], instant
        assert all(state[1] == 1 for state in states[4:]), instant
        assert len({state[0] for state in states[4:]}) == 1, instant
        assert all(phase == "14" for phase, _ in live), instant
        assert len(set(live[:9])) == 1 and live[9][1] > live[8][1], instant
        assert "restarted the solo race" not in instant, instant

        for players in (1, 2):
            bootstrap = "10:fourpads,20:tap1,100:tab" if players == 1 else "10:fourpads,20:tap1,100:tap2,300:tab"
            completed = run(
                bootstrap + ",2500:escape,2504:down,2506:return,2510:up-tab",
                frames=100000,
                timed_events="200:status,300:escape,500:status,1500:status,1600:escape,"
                             "2000:status,2100:escape,2200:return,2300:status,"
                             "2400:escape,2450:down,2500:down,2550:return,2600:return,"
                             "2650:down,2700:down,2750:down,2800:down,2850:return,"
                             "2900:escape,2950:escape,3000:status,3100:escape,"
                             "3150:down,3200:down,3250:down,3300:down,3350:down,"
                             "3450:return,3500:status,3600:escape,3700:down,3800:return,"
                             "4000:status,4200:close")
            states = [tuple(map(int, row)) for row in re.findall(
                r"two cabinets: replay player=1 position=(\d+) .*paused=(\d+)", completed)]
            live = [int(frame) for frame in re.findall(r"player=1 phase=[0-9a-f]+ .*machine_frame=(\d+)", completed)]
            menu_states = re.findall(r"two cabinets: status frame=\d+ .*menu=(\d+)", completed)
            assert len(states) == 7 and len(live) == 8, completed
            assert menu_states == ["0", "1", "1", "0", "0", "0", "0", "0"], completed
            assert all(state[1] == 0 for state in states), completed
            assert states[1][0] == states[2][0] and states[3][0] > states[2][0], completed
            assert live[-1] > live[-2] and "restarted the solo race" not in completed, completed
            if players == 2:
                peers = [tuple(map(int, row)) for row in re.findall(
                    r"two cabinets: replay player=2 position=(\d+) .*paused=(\d+)", completed)]
                assert len(peers) == 7 and peers[1][0] == peers[2][0], completed
                assert peers[3][0] > peers[2][0], completed
        print("VR replay menu: playback holds while open, Back preserves playback and Exit returns to live play")
        sys.exit(0)

    if sys.argv[5:] == ["--solo-pause-menu"]:
        env["SDL_AUDIO_DRIVER"] = "dummy"
        output = run(
            "10:fourpads,20:tap1,100:tab,1500:p,1502:status,"
            "1504:down,1506:return,1508:status,1510:escape,1512:down,"
            "1514:return,1516:status,1518:escape,1520:down,1522:down,1524:down,"
            "1526:return,1528:left,1530:escape,1532:escape,1534:status,"
            "1536:escape,1538:return,1540:status,1542:close", frames=20000)
        live = re.findall(r"two cabinets: status frame=(\d+) .*phase=([0-9a-f]+).*menu=(\d+)", output)
        replay = re.findall(r"two cabinets: replay player=1 position=(\d+) .*paused=(\d+)", output)
        audio = re.findall(r"two cabinets: audio paused=(-?\d+) queued=(-?\d+)", output)
        assert len(live) == 5 and [row[2] for row in live] == ["1", "0", "0", "0", "0"], output
        assert all(row[1] == "14" for row in live), output
        assert len(replay) == 3 and all(row[1] == "1" for row in replay), output
        assert len({row[0] for row in replay}) == 1, output
        assert [row[0] for row in audio] == ["1", "1", "1", "1", "0"], output
        assert len({row[0] for row in live[:4]}) == 1 and int(live[4][0]) > int(live[3][0]), output
        assert re.search(r"^volume\s*=\s*90\s*$", (data / "settings.ini").read_text(encoding="utf-8"), re.MULTILINE), output
        assert "restarted the solo race" not in output, output
        for trigger in ("tap1", "menu1"):
            result = run(
                f"10:fourpads,20:tap1,100:tab,1500:{trigger},1502:status,"
                "1504:return,1506:status,1508:close", frames=20000)
            states = re.findall(r"two cabinets: status frame=(\d+) .*phase=([0-9a-f]+).*menu=(\d+)", result)
            assert len(states) == 2 and [row[2] for row in states] == ["1", "0"], (trigger, result)
            assert all(row[1] == "14" for row in states) and int(states[1][0]) > int(states[0][0]), result
            assert "two cabinets: replay player=" not in result, result
        for trigger in ("p", "tap1"):
            result = run(
                f"10:fourpads,20:tap1,100:tab,1500:p,1502:down,1504:return,1506:home,"
                f"1508:status,1510:{trigger},1512:status,1514:down,1516:return,1518:status,"
                f"1520:{trigger},1522:status,1524:return,1526:status,1528:close", frames=20000)
            states = re.findall(r"two cabinets: status frame=(\d+) .*menu=(\d+)", result)
            replay = re.findall(r"two cabinets: replay player=1 .*paused=(\d+)", result)
            assert len(states) == 5 and [menu for _, menu in states] == ["0", "1", "0", "1", "0"], result
            assert replay == ["0"] * 4, result
            assert len({frame for frame, _ in states[:4]}) == 1 and int(states[4][0]) > int(states[3][0]), result
        combo = run(
            "10:fourpads,20:tap1,100:tab,1500:menucombo1,1502:status,"
            "1504:menu1,1506:status,1508:return,1510:status,1512:close", frames=20000)
        combo_states = re.findall(r"two cabinets: status frame=\d+ .*menu=(\d+)", combo)
        assert combo_states == ["0", "1", "0"], combo
        held = run(
            "10:fourpads,20:tap1,100:tab,1500:up-tab", frames=100000,
            timed_events="200:holdmenu1,1600:status,1700:upmenu1,1900:status,2000:close")
        held_states = re.findall(r"two cabinets: status frame=\d+ .*menu=(\d+)", held)
        assert held_states == ["0", "0"] and held.count("restarted the solo race") == 1, held
        multiplayer = run(
            "10:fourpads,20:tap1,100:tap2,300:tab,1500:p,1502:status,"
            "1504:p,1506:status,1508:tap1,1510:status,1512:close", frames=20000)
        linked = re.findall(r"two cabinets: status frame=(\d+) cabinets=(\d+) .*menu=(\d+)", multiplayer)
        assert len(linked) == 3 and all(row[1:] == ("2", "0") for row in linked), multiplayer
        assert int(linked[1][0]) > int(linked[0][0]) and int(linked[2][0]) > int(linked[1][0]), multiplayer
        assert "two cabinets: replay player=" not in multiplayer, multiplayer
        print("VR solo pause menu: P, Start and Select open the menu; Replay and Resume preserve the live race")
        sys.exit(0)

    if sys.argv[5:] == ["--race-menu"]:
        env["SDL_AUDIO_DRIVER"] = "dummy"
        env["SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT"] = "0x1209/0x0001"
        for players in (1, 2):
            bootstrap = "10:fourpads,20:tap1,100:tab" if players == 1 else "10:fourpads,20:tap1,100:tap2,300:tab"
            # Back must follow Controls in Settings and Free camera in Picture.
            race = run(
                bootstrap + ",1500:escape,1502:status,"
                "1504:return,1506:status,1508:escape,1510:down," +
                ("1512:down," if players == 1 else "") +
                "1514:return,1516:down,1518:return,1520:left,1522:escape,"
                "1524:down,1526:down,1528:return,1530:escape,1532:status,"
                "1540:escape,1542:down," +
                ("1544:down," if players == 1 else "") +
                "1546:return,1548:return,1550:return,"
                "1552:down,1554:down,1556:down,1558:down,1560:down,"
                "1564:left,1566:return,1568:escape,1570:escape,1572:escape,"
                "1574:status,1576:close",
                frames=20000)
            states = re.findall(r"two cabinets: status frame=(\d+) cabinets=(\d+) .*phase=([0-9a-f]+).*menu=(\d+)", race)
            assert len(states) == 4, race
            assert [menu for _, _, _, menu in states] == ["1", "0", "0", "0"], race
            assert all(count == str(players) and phase == "14" for _, count, phase, _ in states), race
            assert int(states[-1][0]) > int(states[0][0]), race
            assert "restarted the solo race" not in race and "reset complete" not in race, race
            assert "Live Monitor: status" not in race, race
            assert re.search(rf"^volume\s*=\s*{100 - 10 * players}\s*$",
                             (data / "settings.ini").read_text(encoding="utf-8"), re.MULTILINE), race
        print("VR race menu: race-safe actions, sound accessible, no Live Monitor restart")
        sys.exit(0)

    removed_shortcuts = run(
        "10:fourpads,20:tap1,100:tab,1500:f8,1502:status,"
        "1504:share,1506:status,1508:tap1,1509:down,1509:return,1510:status,"
        "1512:f8,1514:status,1516:share,1518:status,1520:p,1522:status,"
        "1524:return,1526:status,1528:close",
        frames=20000)
    live_states = re.findall(r"two cabinets: status frame=(\d+) .*menu=(\d+)", removed_shortcuts)
    replay_states = re.findall(r"two cabinets: replay player=1 .*paused=(\d+)", removed_shortcuts)
    assert len(live_states) == 7 and replay_states == ["1"] * 4, removed_shortcuts
    assert int(live_states[1][0]) > int(live_states[0][0]), removed_shortcuts
    assert live_states[2][0] == live_states[3][0] == live_states[4][0], removed_shortcuts
    assert live_states[5] == (live_states[4][0], "1"), removed_shortcuts
    assert int(live_states[6][0]) > int(live_states[5][0]), removed_shortcuts
    print("VR replay entry: F8 and Share do nothing; P opens the menu and Resume race exits replay")

    free_camera_replay = run(
        "10:fourpads,20:tap1,100:tab,2500:escape,2502:status,"
        "2504:down,2506:return,2508:status,2510:f8,2512:share,2514:status,"
        "2516:escape,2517:down,2518:return,2520:status,2522:escape,2524:down,"
        "2526:return,2528:status,2529:f4,2530:status,2531:f4,2532:status,2534:close",
        frames=100000)
    free_camera_states = re.findall(
        r"two cabinets: status frame=\d+ .*free_camera=(\d+) menu=", free_camera_replay)
    assert len(free_camera_states) == 7 and free_camera_states[-3:] == ["0", "1", "0"], free_camera_replay
    print("VR replay free camera: F4 toggles the replay view without changing the live camera")
    if sys.argv[5:] == ["--replay-free-camera"]:
        sys.exit(0)

    for players in (1, 2):
        bootstrap = "10:fourpads,20:tap1,100:tab" if players == 1 else "10:fourpads,20:tap1,100:tap2,300:tab"
        completed_replay = run(
            bootstrap + ",2500:escape,2502:status,2504:down,2506:return,2508:status,"
            "2510:f8,2512:share,2514:status,2516:escape,2517:down,2518:return,2520:status,"
            "2522:escape,2524:down," +
            f"2526:return,2528:status,2530:tap{players},2532:status,2534:close",
            frames=100000)
        states = [
            tuple(map(int, row)) for row in re.findall(
                r"two cabinets: replay player=1 position=(\d+) .*paused=(\d+) .*length=(\d+)",
                completed_replay)
        ]
        live_states = re.findall(r"two cabinets: status frame=(\d+) .*menu=(\d+)", completed_replay)
        assert len(states) == 3 and len(live_states) == 6, completed_replay
        assert all(paused == 0 and length > 60 for _, paused, length in states), completed_replay
        assert states[0][0] < 60 and states[2][0] < 60, completed_replay
        assert states[1][0] >= states[0][0] and states[0][2] == states[1][2] == states[2][2], completed_replay
        if players == 1:
            assert live_states[1][0] == live_states[2][0], completed_replay
        else:
            assert int(live_states[2][0]) > int(live_states[1][0]), completed_replay
            assert len(re.findall(r"two cabinets: replay player=2 ", completed_replay)) == 3, completed_replay
        assert int(live_states[3][0]) > int(live_states[2][0]), completed_replay
        assert int(live_states[5][0]) > int(live_states[4][0]), completed_replay
    print("VR Watch replay: completed solo/multiplayer recordings start at the beginning; Exit replay/Start return to live play")
    if sys.argv[5:] == ["--replay-entry"]:
        sys.exit(0)

    replay_controls = run(
        "10:fourpads,20:tap1,100:tab,1494:tap1,1496:down,1498:return,1502:status,"
        "1504:menu1,1506:status,1508:escape,1510:status,"
        "1512:replayend,1514:status,1516:replaypause,1518:status,"
        "1520:menu1,1522:status,1524:escape,1526:status,"
        "1528:tap1,1530:status,1532:down,1534:return,1536:status,"
        "1538:tap1,1540:status,1542:return,1544:status,1546:close",
        frames=20000)
    states = re.findall(r"two cabinets: status frame=(\d+) .*menu=(\d+)", replay_controls)
    replay_states = re.findall(
        r"two cabinets: replay player=1 .*paused=(\d+)", replay_controls)
    assert len(states) == 11 and all(frame == states[0][0] for frame, _ in states[:10]), replay_controls
    assert [menu for _, menu in states] == ["0", "1", "0", "0", "0", "1", "0", "1", "0", "1", "0"], replay_controls
    assert replay_states == ["1"] * 4 + ["0"] * 6, replay_controls
    assert int(states[10][0]) > int(states[9][0]), replay_controls
    print("VR replay controller events: Start opens the menu, A pauses playback, B is unused, Select opens settings")

    escape_menu = run(
        "10:fourpads,20:tap1,100:tab,1500:escape,1502:status,"
        "1504:escape,1506:status,1508:p,1509:down,1509:return,1510:status,"
        "1512:escape,1514:status,1516:escape,1518:status,"
        "1520:p,1522:status,1524:return,1526:status,1528:close",
        frames=20000)
    menu_states = re.findall(r"two cabinets: status frame=(\d+) .*menu=(\d+)", escape_menu)
    assert len(menu_states) == 7, escape_menu
    assert [menu for _, menu in menu_states] == ["1", "0", "0", "1", "0", "1", "0"], escape_menu
    replay_states = re.findall(r"two cabinets: replay player=1 .*paused=(\d+)", escape_menu)
    assert replay_states == ["1", "1", "1", "1"], escape_menu
    assert int(menu_states[1][0]) > int(menu_states[0][0]), escape_menu
    assert menu_states[2][0] == menu_states[3][0] == menu_states[4][0], escape_menu
    assert menu_states[5][0] == menu_states[4][0] and int(menu_states[6][0]) > int(menu_states[5][0]), escape_menu
    print("VR Escape: opens/closes settings during live play and replay; P opens the solo pause menu")

    multiplayer_escape = run(
        "10:fourpads,20:tap1,100:tap2,300:tab,1500:escape,1502:status,"
        "1504:escape,1506:status,1508:close",
        frames=20000)
    menu_states = re.findall(r"two cabinets: status frame=\d+ .*menu=(\d+)", multiplayer_escape)
    assert menu_states == ["1", "0"], multiplayer_escape
    players = re.findall(r"two cabinets: player=(\d+) phase=14", multiplayer_escape)
    assert players == ["1", "2"] * 2, multiplayer_escape
    print("VR multiplayer Escape: opens/closes settings and retains both players")

    def replay_actions(controller, camera_key="c"):
        actions = [
            ("end-step", ["right"], ["dpadright"]),
            ("unused-pageup", ["pageup"], ["pageup"]),
            ("restart", ["home", "space"], ["replayrestart", "replaypause"]),
            ("unused-pagedown", ["pagedown"], ["pagedown"]),
            ("step", ["right"], ["dpadright"]),
            ("step", ["right"], ["dpadright"]),
            ("restart", ["home", "space"], ["replayrestart", "replaypause"]),
            ("faster", ["up"], ["replayfaster"]),
            ("slower", ["down"], ["replayslower"]),
            ("unused-x", ["x"], ["replayx"]),
            ("pause", ["return"], ["replaypause"]),
            ("restart", ["home", "space"], ["replayrestart", "replaypause"]),
            ("live", ["l"], ["replaylive"]),
            ("view", [camera_key], ["replayview"]),
            ("view", [camera_key], ["replayview"]),
            ("game", ["l"], ["replaylive"]),
            *[("view", [camera_key], ["replayview"]) for _ in range(4)],
            ("live", ["l"], ["replaylive"]),
        ]
        events = ["10:fourpads", "20:tap1", "100:tab", "1494:tap1", "1496:down", "1498:return", "1502:status"]
        for index, (_, keyboard, pad) in enumerate(actions):
            at = 1504 + index * 4
            for event in pad if controller else keyboard:
                events.append(f"{at}:{event}")
                if event in ("replayview", "replaylive", camera_key):
                    events.append(f"{at + 1}:up-{event}")
            events.append(f"{at + 2}:status")
        at += 4
        events.extend([f"{at}:{'menu1' if controller else 'escape'}", f"{at + 2}:status"])
        if not controller:
            events.extend([f"{at + 4}:l", f"{at + 4}:{camera_key}", f"{at + 4}:x",
                           f"{at + 5}:up-{camera_key}"])
        events.extend([f"{at + 6}:status", f"{at + 8}:escape",
                       f"{at + 10}:{'tap1' if controller else 'p'}",
                       f"{at + 12}:return", f"{at + 14}:status", f"{at + 16}:close"])
        output = run(",".join(events), frames=20000)
        states = [
            {key: value for key, value in re.findall(r"(\w+)=([-\d.]+)", line)}
            for line in output.splitlines()
            if line.startswith("two cabinets: replay player=1 ")
        ]
        assert len(states) == len(actions) + 3, output
        initial = states[0]
        assert initial["paused"] == "1" and initial["position"] == initial["length"], output
        position = int(initial["position"])
        speed, paused = "1.00", "1"
        game_view = view = int(initial["view"])
        next_view = {0: 3, 3: 2, 2: 1, 1: 0, 4: 5, 5: 4}
        normalized = []
        for (action, _, _), state in zip(actions, states[1:]):
            if action == "step":
                position += 1
            elif action == "restart":
                position, paused = 0, "1"
            elif action == "faster":
                speed = "2.00"
            elif action == "slower":
                speed = "1.00"
            elif action == "pause":
                paused = "0"
            elif action == "live":
                game_view, view = view, 5
            elif action == "view":
                view = next_view[view]
            elif action == "game":
                view = game_view
            expected = (speed, paused, "1", str(view))
            actual = tuple(state[key] for key in ("speed", "paused", "direction", "view"))
            assert actual == expected, (action, state, output)
            if paused == "1":
                assert int(state["position"]) == position, (action, state, output)
            normalized.append(actual)
        held_keys = ("position", "speed", "paused", "length", "direction", "view")
        assert all(all(state[key] == states[-3][key] for key in held_keys)
                   for state in states[-2:]), output
        live_states = re.findall(r"two cabinets: status frame=(\d+) .*menu=(\d+)", output)
        assert len(live_states) == len(states) + 1, output
        assert all(frame == live_states[0][0] for frame, _ in live_states[:-1]), output
        assert [menu for _, menu in live_states[-3:]] == ["1", "1", "0"], output
        assert int(live_states[-1][0]) > int(live_states[0][0]), output
        return normalized

    keyboard_actions = replay_actions(False)
    assert keyboard_actions == replay_actions(True)
    (data / "settings.ini").write_text(
        "renderer_3d = 0\np1_key_camera = F8\n", encoding="utf-8")
    assert keyboard_actions == replay_actions(False, "f8")
    (data / "settings.ini").write_text("renderer_3d = 0\n", encoding="utf-8")
    print("VR replay keyboard/controller parity: frame steps, speed, restart, pause, camera groups, "
          "remapped Camera key and menu isolation; live race remains frozen until replay ends")
    if sys.argv[5:] == ["--replay-controls"]:
        sys.exit(0)

    solo = run("10:p,20:p,40:status,60:close", "--split-screen", "--split-layout", "top-bottom")
    assert "1 cabinet(s) running, 0/0 link exchanges" in solo
    assert "cabinet 2 compiled" not in solo
    assert "on-demand split-screen top-bottom" in solo
    for action in ("paused", "resumed"):
        assert re.search(rf"local session: {action} at frame \d+ "
                         r"\(player cabinets=1, live monitor=off, retired cabinets=0\)", solo)

    (data / "settings.ini").write_text("renderer_3d = 0\nlive_monitor = 1\n", encoding="utf-8")
    monitor = run("10:p,20:p,40:status,60:close")
    assert "Live Monitor: status role=" in monitor
    assert re.search(r"local session: paused at frame \d+ "
                     r"\(player cabinets=1, live monitor=on, retired cabinets=0\)", monitor)
    (data / "settings.ini").write_text("renderer_3d = 0\nlive_monitor = 0\n", encoding="utf-8")

    controllers = run("10:fourpads,20:tap4,100:tap1,180:tap3,260:tap2,340:status,360:tap3,400:status,420:close")
    assert "claimed player 1; starting solo play" in controllers
    assert "player 4 joined, 4 cabinets running" in controllers
    assert controllers.count("player 4 joined") == 1
    for player in range(1, 5):
        assert re.search(rf"player={player} .*participants=4", controllers)

    for monitor_mode, count in ((0, 4), (1, 3)):
        (data / "settings.ini").write_text(
            f"renderer_3d = 0\nlive_monitor = {monitor_mode}\n", encoding="utf-8")
        joins = "10:fourpads,20:tap1,100:tap2,180:tap3" + (",260:tap4" if count == 4 else "")
        events = joins + ",300:tab,1500:status,1501:unplug2,1520:status,1521:unplug1,1540:status"
        if count == 4:
            events += ",1541:unplug3,1560:status"
        race = run(events + ",1561:p,1563:p,1565:close", frames=20000)
        states = re.findall(
            r"player=(\d+) phase=([0-9a-f]+) .*participants=(\d+) machine_frame=(\d+)", race)
        assert len(states) == sum(range(1, count + 1)), race
        previous_frames = None
        offset = 0
        for remaining in range(count, 0, -1):
            batch = states[offset:offset + remaining]
            assert all(phase == "14" and int(participants) == count
                       for _, phase, participants, _ in batch), race
            current_frames = [int(frame) for _, _, _, frame in batch]
            if previous_frames is not None:
                removed = 1 if remaining == count - 1 else 0
                survivors = previous_frames[:removed] + previous_frames[removed + 1:]
                assert all(0 < after - before <= 100
                           for before, after in zip(survivors, current_frames)), race
            previous_frames = current_frames
            offset += remaining
        assert "reset complete" not in race, race
        assert re.search(rf"local session: paused at frame \d+ "
                         rf"\(player cabinets=1, live monitor={'on' if monitor_mode else 'off'}, "
                         rf"retired cabinets={count - 1}\)", race), race
        if monitor_mode:
            assert re.search(r"Live Monitor: status .*racers=3 .*layout=above", race), race
    (data / "settings.ini").write_text("renderer_3d = 0\nlive_monitor = 0\n", encoding="utf-8")
    for player in range(2, 5):
        (data / f"two-cabinets/{player}/settings.ini").write_text("renderer_3d = 0\n", encoding="utf-8")

    disconnected = run("10:fourpads,20:tap1,100:tap2,180:tap3,260:tap4,"
                       "340:unplug2,420:status,440:tap4,480:status,"
                       "500:unplug1,580:status,600:unplug3,680:status,700:close")
    assert "player 2 controller disconnected; keeping split-screen session (3 player(s) remain)" in disconnected
    assert "player 1 controller disconnected; keeping split-screen session (2 player(s) remain)" in disconnected
    assert "player 1 controller disconnected; returned to solo play (1 player(s) remain)" in disconnected
    for count in (3, 2):
        assert re.search(rf"cabinets={count} .*join=0 role=1", disconnected)
        for player in range(1, count + 1):
            assert re.search(rf"player={player} .*participants={count}", disconnected), disconnected
    assert re.search(r"cabinets=1 .*join=0 role=0", disconnected)
    assert disconnected.count("player 4 joined") == 1
    assert "p1_key_start = none" in (data / "settings.ini").read_text()
    (data / "settings.ini").write_text("renderer_3d = 0\nlive_monitor = 1\n", encoding="utf-8")
    monitor_disconnect = run("10:fourpads,20:tap1,100:tap2,180:tap3,"
                             "260:unplug2,340:status,360:tap4,440:status,460:close")
    assert "keeping split-screen session (2 player(s) remain)" in monitor_disconnect
    for count in (2, 3):
        assert re.search(rf"Live Monitor: status .*racers={count} .*layout=above", monitor_disconnect)
    assert "player 3 joined, 3 cabinets running" in monitor_disconnect
    assert re.search(r"player=3 .*participants=3", monitor_disconnect)
    (data / "settings.ini").write_text("renderer_3d = 0\nlive_monitor = 0\n", encoding="utf-8")
    (data / "two-cabinets/2/settings.ini").write_text("renderer_3d = 0\n", encoding="utf-8")

    joined = run("10:2,120:status,130:p,140:p,160:f3,240:status,260:close")
    assert "on-demand split-screen side-by-side" in joined
    assert "player 2 joined, two cabinets running" in joined
    assert re.search(r"cabinets=2 .*join=0 role=1", joined)
    assert re.search(r"local session: paused at frame \d+ "
                     r"\(player cabinets=2, live monitor=off, retired cabinets=0\)", joined)
    assert re.search(r"cabinets=1 .*join=0 role=0", joined)
    assert "reset complete, 1 cabinet(s) running" in joined

    for monitor_mode in (0, 1, 2):
        (data / "settings.ini").write_text(
            f"renderer_3d = 0\nlive_monitor = {monitor_mode}\n", encoding="utf-8")
        group = run("10:pad2,100:pad3,180:status,200:pad4,280:status,300:pad4,320:status,340:f3,420:status,440:close")
        assert "player 3 joined, 3 cabinets running" in group
        assert "player 4 joined, 4 cabinets running" in group
        assert re.search(r"player=3 .*participants=3", group)
        for player in range(1, 5):
            assert re.search(rf"player={player} .*participants=4", group)
        assert group.count("player 4 joined") == 1
        assert "reset complete, 1 cabinet(s) running" in group
        if monitor_mode:
            assert re.search(r"Live Monitor: status .*racers=3 .*layout=above", group)
            assert "Live Monitor: disabled for four players" in group
        assert (data / "two-cabinets/3/settings.ini").exists()
        assert (data / "two-cabinets/4/settings.ini").exists()
    (data / "settings.ini").write_text("renderer_3d = 0\nlive_monitor = 0\n", encoding="utf-8")

    solo_options = run("10:escape,12:down,14:down,16:down,18:down,20:down,22:return,24:return,26:escape,28:escape,40:close",
                       binary=test_host)
    assert "test host: option cabinet 0" in solo_options
    assert (data / "local-menu-test.txt").read_text() == "option0"

    linked_options = run("10:2,100:escape,102:down,104:down,106:down,108:down,110:down,112:down,114:return,116:return,118:return,120:escape,122:escape,124:escape,140:close",
                         binary=test_host)
    assert "test host: option cabinet 2" in linked_options
    assert "test host: custom link created" in linked_options
    assert "test host: loaded option0 for cabinet 0" in linked_options
    assert (data / "local-menu-test.txt").read_text() == "option0"
    assert (data / "two-cabinets/2/local-menu-test.txt").read_text() == "option2"

    sound = run("10:escape,12:down,14:down,16:return,18:down,20:down,22:down,24:return,26:escape,28:escape,40:close",
                binary=test_host)
    assert "test host: sound cabinet 0" in sound
    capture = run("10:escape,12:down,14:down,16:down,18:down,20:down,22:return,24:down,26:return,28:t,30:escape,32:escape,40:close",
                  binary=test_host)
    assert "test host: captured cabinet 0" in capture
    linked_sound = run("10:2,100:escape,102:down,104:down,106:return,108:down,110:down,112:down,114:down,116:return,118:return,120:escape,122:escape,124:escape,140:close",
                       binary=test_host)
    assert "test host: sound cabinet 2" in linked_sound
    assert "test host: loaded option2 for cabinet 2" in linked_sound

    unsupported = subprocess.run(
        [str(wingwar), str(data), "--split-screen", "--arcade"],
        env=env, capture_output=True, text=True, timeout=30)
    assert unsupported.returncode == 2
    assert "require a game supporting local multiplayer" in unsupported.stderr

print("Local host: one to four players, controller join order, monitor limits, reset and unsupported-game gating passed")
