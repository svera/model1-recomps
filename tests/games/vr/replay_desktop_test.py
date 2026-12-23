"""Nonvisual checks for replay end holding and unified solo pause/replay controls."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile


binary, regions = (Path(arg).resolve() for arg in sys.argv[1:3])


def run_session(events, bootstrap="10:resize,20:1,30:tab,300:1,600:up-tab", filtered=False, show_fps=True):
    with tempfile.TemporaryDirectory(prefix="vr-replay-") as directory:
        data = Path(directory)
        for region in regions.glob("*.bin"):
            (data / region.name).symlink_to(region)
        (data / "settings.ini").write_text(
            "renderer_3d = 0\nlive_monitor = 0\nscale = 1\nfps = 60\n" +
            (f"screen_filter = 2\ncrt_colours = 1\nshow_fps = {int(show_fps)}\n" if filtered else ""),
            encoding="utf-8")
        env = {key: value for key, value in os.environ.items() if not key.startswith("M1_")}
        env.update(
            M1_HIDDEN="1", M1_NO_GPU_RENDERER="1", SDL_RENDER_DRIVER="software",
            SDL_AUDIO_DRIVER="dummy", M1_QUIT_AFTER="200000", M1_EVENTS_MS=events)
        if filtered:
            del env["M1_NO_GPU_RENDERER"]
            env["SDL_RENDER_DRIVER"] = "gpu"
        if bootstrap:
            env["M1_EVENTS_AT"] = bootstrap
        try:
            result = subprocess.run(
                [str(binary), str(data), "--scale", "1"],
                env=env, capture_output=True, text=True, timeout=120)
        except subprocess.TimeoutExpired as error:
            raise AssertionError((error.stderr or b"").decode()) from error
        assert result.returncode == 0, result.stderr
        assert "replay failed" not in result.stderr.lower(), result.stderr
        if filtered:
            assert "CRT colours, brightness and gamma: not on this renderer" not in result.stderr, result.stderr
        samples = [tuple(map(int, row)) for row in re.findall(
            r"replay player=1 position=(\d+) speed=[\d.]+ paused=(\d) "
            r"elapsed_ms=\d+ length=(\d+)", result.stderr)]
        live = [(phase, int(frame)) for phase, frame in re.findall(
            r"player=1 phase=([0-9a-f]+) .*machine_frame=(\d+)", result.stderr)]
        return samples, live, result.stderr


def paused_steps():
    samples, _, log = run_session(
        "3500:p,3520:down,3540:return,5700:left,5900:space,6000:status,"
        "6100:left,6200:status,6300:left,6400:status,6500:right,6600:status,"
        "6700:dpadleft,6800:status,7800:status,"
        "7900:space,7900:left,8900:status,"
        "9000:space,9100:home,9100:space,9200:left,9300:status,9400:close",
        bootstrap="10:resize,15:testpads,20:1,30:tab,300:1,600:up-tab")
    assert len(samples) == 8, log
    end = samples[0][0]
    assert 2 < end < samples[0][2] and samples[0][1] == 1, log
    assert [sample[:2] for sample in samples[1:6]] == [
        (end - 1, 1), (end - 2, 1), (end - 1, 1), (end - 2, 1), (end - 2, 1)
    ], log
    assert 0 < samples[6][0] < end - 2 and samples[6][1] == 0, log
    assert samples[7][:2] == (0, 1), log


def entry_rewind():
    for action in ("left", "dpadleft"):
        samples, _, log = run_session(
            f"3500:p,3520:down,3540:return,6000:status,6100:{action},"
            "6400:status,6700:status,6800:close",
            bootstrap="10:resize,15:testpads,20:1,30:tab,300:1,600:up-tab")
        assert len(samples) == 3, log
        end = samples[0][2]
        assert samples[0][:2] == (end, 1), log
        assert 0 < samples[2][0] < samples[1][0] < end - 1, log
        assert samples[1][1] == samples[2][1] == 0, log


def boundary_directions():
    samples, _, log = run_session(
        "3500:p,3520:down,3540:return,3600:home,3700:up,3800:up,"
        "13000:status,13100:down,13200:down,14000:status,"
        "14100:left,14400:status,14500:up,14600:up,22000:status,22500:status,"
        "22600:down,22650:down,22700:dpadright,23000:status,23200:close",
        bootstrap="10:resize,15:testpads,20:1,30:tab,300:1,600:up-tab")
    assert len(samples) == 6, log
    end = samples[0][2]
    assert end > 20 and samples[0][:2] == samples[1][:2] == (end, 1), log
    assert 0 < samples[2][0] < end - 1 and samples[2][1] == 0, log
    assert samples[3][:2] == samples[4][:2] == (0, 1), log
    assert 1 < samples[5][0] < end and samples[5][1] == 0, log
    audio = [int(value) for value in re.findall(
        r"two cabinets: audio paused=-?\d+ queued=-?\d+ speed=[\d.]+ replay=(\d+)", log)]
    assert audio == [0, 0, 1, 0, 0, 1], log


if sys.argv[3:] == ["--filtered-composition"]:
    for show_fps in (False, True):
        samples, _, log = run_session(
            "3500:p,3520:down,3540:return,6000:status,6100:left,6200:f4,6600:status,"
            "6700:escape,6800:status,7000:escape,7400:status,7600:close",
            filtered=True, show_fps=show_fps)
        assert len(samples) == 4 and samples[0][2] > 0, log
        menus = re.findall(r"two cabinets: status frame=\d+ .*menu=(\d+)", log)
        assert menus[-2:] == ["1", "0"], log
        assert "two cabinets: free camera on" in log, log
        assert "unsupported ROM font character" not in log, log
    print("Replay, menu, FPS and toast: filtered composition completes with the GPU renderer")
    sys.exit(0)

if sys.argv[3:] == ["--boundary-controls"]:
    boundary_directions()
    print("Replay: keyboard and controller resume continuous playback after boundary holds")
    sys.exit(0)

entry_rewind()
if sys.argv[3:] == ["--entry-rewind"]:
    print("Replay: keyboard and controller start continuous rewind immediately after entry")
    sys.exit(0)

paused_steps()
if sys.argv[3:] == ["--paused-steps"]:
    print("Replay: paused keyboard and controller steps stay paused; reverse playback still works")
    sys.exit(0)

boundary_directions()

samples, live, log = run_session(
    "3500:p,3520:down,3540:return,3600:home,3700:status,"
    "35000:status,37000:status,37100:pageup,37500:status,"
    "37600:home,42000:status,42100:p,42150:return,42500:status,43000:close")
assert len(samples) == 5, log
for position, paused, length in samples[1:4]:
    assert length > 0 and position == length and paused == 1, log
position, paused, length = samples[4]
assert 0 < position < length and paused == 0, log
assert len(live) == 6 and live[0][0] == "14", log
assert all(frame == live[0][1] for _, frame in live[:5]), log
assert live[-1][1] > live[0][1], log

samples, live, log = run_session(
    "3500:p,3520:down,3540:return,6500:status,"
    "6600:menu1,6800:escape,7200:menu1,7300:escape,7500:status,"
    "8100:pageup,11500:status,11600:space,15500:status,15600:p,15650:return,16000:status,"
    "16200:p,16220:down,16240:return,20500:status,20510:menu1,20600:return,21000:status,"
    "21200:escape,21300:escape,21400:return,22000:status,22500:close",
    bootstrap="10:resize,15:testpads,20:1,30:tab,300:1,600:up-tab")
assert len(samples) == 5 and len(live) == 8, log
for position, paused, length in samples[:2] + samples[4:]:
    assert length > 0 and position == length and paused == 1, log
position, paused, length = samples[2]
assert position == length and paused == 1, log
position, paused, length = samples[3]
assert 0 < position < length and paused == 0, log
assert all(frame == live[0][1] for _, frame in live[:4]), log
assert live[4][1] > live[3][1], log
assert samples[4][2] > samples[3][2], log
assert live[6][1] > live[5][1] and live[7][1] > live[6][1], log

samples, live, log = run_session(
    "100:p,300:status,500:p,900:status,1000:escape,1200:return,"
    "1600:status,2000:close", bootstrap=None)
assert not samples and len(live) == 3, log
assert live[1][1] > live[0][1] and live[2][1] > live[1][1], log

samples, live, log = run_session(
    "3500:p,3520:down,3540:return,6000:status,6100:left,7100:status,10100:status,10200:space,11000:status,"
    "11100:down,11200:down,11300:down,11400:status,"
    "11500:up,11600:up,11700:up,11800:up,11900:up,12000:status,"
    "12050:space,12100:left,12200:left,13000:status,13100:right,14500:status,"
    "14600:right,16000:status,16100:p,16150:return,16500:status,17000:close")
assert len(samples) == 9 and len(live) == 10, log
assert samples[0][0] == samples[0][2] and samples[0][1] == 1, log
assert samples[1][1] == samples[2][1] == 0, log
timed = [(int(position), float(speed), int(paused), int(elapsed)) for position, speed, paused, elapsed in re.findall(
    r"replay player=1 position=(\d+) speed=([\d.]+) paused=(\d) elapsed_ms=(\d+)", log)]
expected = (timed[2][3] - timed[1][3]) * (16000000 / (656 * 424)) / 1000
assert 0.7 * expected <= timed[1][0] - timed[2][0] <= 1.3 * expected, log
assert samples[3][1] == 1 and timed[4][1] == 0.25 and timed[5][1] == 4, log
assert 0 < samples[6][0] < samples[5][0] and samples[6][1] == 0, log
assert 0 < samples[7][0] < samples[7][2] and samples[7][1] == 0, log
assert samples[8][0] == samples[8][2] and samples[8][1] == 1, log
assert all(frame == live[0][1] for _, frame in live[:9]), log
assert live[-1][1] > live[-2][1], log

samples, live, log = run_session(
    "3500:p,3520:down,3540:return,6000:status,6100:dpadleft,8500:status,8600:dpadleft,9500:status,"
    "9600:dpadright,11000:status,11100:dpadright,12500:status,"
    "12600:replayslower,12700:replayslower,12800:status,12900:replayfaster,13000:status,13500:close",
    bootstrap="10:resize,15:testpads,20:1,30:tab,300:1,600:up-tab")
assert len(samples) == 7, log
assert samples[1][0] < samples[0][0] and samples[1][1] == 0, log
assert 0 < samples[2][0] < samples[1][0] and samples[2][1] == 0, log
assert 0 < samples[3][0] < samples[3][2] and samples[3][1] == 0, log
assert samples[3][0] < samples[4][0] <= samples[4][2], log
assert samples[4][1] == int(samples[4][0] == samples[4][2]), log
assert "speed=0.25" in log and "speed=0.50" in log, log
assert all(frame == live[0][1] for _, frame in live), log

samples, live, log = run_session(
    "3500:p,3520:down,3540:return,6000:down,6100:down,6200:left,7200:status,10200:status,"
    "10300:up,10400:up,10500:up,10600:up,11000:status,13000:status,13200:close")
timed = [(int(position), float(speed), int(elapsed)) for position, speed, elapsed in re.findall(
    r"replay player=1 position=(\d+) speed=([\d.]+) paused=0 elapsed_ms=(\d+)", log)]
assert len(timed) == 4, log
for first, last, speed in [(timed[0], timed[1], 0.25), (timed[2], timed[3], 4)]:
    assert first[1] == last[1] == speed, log
    expected = (last[2] - first[2]) * (16000000 / (656 * 424)) * speed / 1000
    assert 0.65 * expected <= first[0] - last[0] <= 1.35 * expected, log
assert all(frame == live[0][1] for _, frame in live), log

quality_down = ",".join(f"{6600 + 100 * i}:down" for i in range(6 + (os.name == "nt")))
samples, live, log = run_session(
    "3500:p,3520:down,3540:return,6000:status,6100:escape,6200:down,6250:down,6300:return,6400:down,6500:return,"
    f"{quality_down},7300:right,11000:status,11100:right,15000:status,"
    "15100:down,15200:right,19000:status,19500:close")
settings = re.findall(
    r"replay raytracing shadows=(\d) reflections=(\d) shadow_half=(\d) reflection_half=(\d) gpu=(\d)",
    log)
assert [entry[:4] for entry in settings] == [
    ("0", "0", "0", "0"), ("1", "0", "1", "0"),
    ("1", "0", "0", "0"), ("1", "1", "0", "1")], log
assert len(samples) == 4 and all(frame == live[0][1] for _, frame in live), log

print("Instant replay: holds at end, ignores Page Up and plays again after restart; explicit exit resumes live")
print("Pause replay: latest frame, playback and settings with live race frozen; menu Resume race returns live")
print("Pause without recording: normal pause/resume and settings Resume preserved")
print("Replay: cursor keys and d-pad keep playback direction; keyboard and bumpers select 0.25x-4x speed")
print("Replay: ray-tracing quality changes apply while paused in settings")
