"""Nonvisual timing trace checks using the actual local-cabinet host."""
import csv
import os
from pathlib import Path
import subprocess
import sys
import tempfile


vr, regions = (Path(arg).resolve() for arg in sys.argv[1:3])
with tempfile.TemporaryDirectory(prefix="vr-pacing-") as directory:
    data = Path(directory)
    for region in regions.glob("*.bin"):
        (data / region.name).symlink_to(region)
    (data / "settings.ini").write_text("renderer_3d = 0\nfps = 120\n", encoding="utf-8")
    env = dict(os.environ, M1_HIDDEN="1", M1_QUIT_AFTER="160", M1_NO_GPU_RENDERER="1",
               SDL_RENDER_DRIVER="software", SDL_AUDIO_DRIVER="dummy")
    for key in ("M1_SCRIPT", "M1_SHOT_AT", "M1_EVENTS_AT", "M1_EVENTS_MS",
                "M1_CABINET_TEST_STALL", "M1_CABINET_TEST_REFRESH_HZ", "M1_NO_EVEN_PACE",
                "M1_CABINET_PICTURE_NOW"):
        env.pop(key, None)

    def run(test_env):
        return subprocess.run([str(vr), str(data), "--scale", "1"], env=test_env,
                              capture_output=True, text=True, timeout=120)

    for name in ("baseline", "stall", "late-picture"):
        trace = data / (name + ".csv")
        test_env = dict(env, M1_CABINET_TRACE=str(trace))
        if name == "stall":
            test_env["M1_CABINET_TEST_STALL"] = "25:20"
            test_env["M1_CABINET_TEST_REFRESH_HZ"] = "120"
        elif name == "late-picture":
            test_env["M1_CABINET_PICTURE_NOW"] = "1"
        result = run(test_env)
        assert result.returncode == 0, result.stderr
        with trace.open(newline="", encoding="utf-8") as file:
            rows = list(csv.DictReader(file))
        assert rows and all(None not in row for row in rows)
        pictures = [row for row in rows if int(row["picture_ns"]) and int(row["present_end_ns"])
                    and int(row["render_done_ns"])]
        assert len(pictures) >= 20
        assert any(float(row["picture_frame"]) >= 0 for row in pictures)
        gaps = []
        for row in pictures:
            clock, picture, rendered, begin, end = (int(row[key]) for key in
                ("clock_ns", "picture_ns", "render_done_ns", "present_begin_ns", "present_end_ns"))
            assert clock <= picture <= rendered <= begin <= end
            assert row["fps"] == "120"
            gaps.append(begin - rendered)
        if name == "stall":
            assert max(gaps) >= 24_000_000
            assert any(float(row["pacing_hz"]) == 120 for row in pictures)
            assert any(0 < int(row["old_deadline_ns"]) + 8_333_333 <= int(row["picture_ns"])
                       for row in pictures)
            assert all(int(row["new_deadline_ns"]) > int(row["picture_ns"]) for row in pictures)
        if name in ("baseline", "late-picture"):
            sampled = [row for row in pictures if int(row["picture_sample_ns"]) and
                       0 < float(row["base_picture_frame"]) % 1 < 0.9]
            assert sampled
            for row in sampled:
                base = float(row["base_picture_frame"])
                actual = float(row["picture_frame"])
                elapsed = (int(row["picture_sample_ns"]) - int(row["clock_ns"])) / 1e9
                assert elapsed >= 0
                correction = min(elapsed * (16_000_000 / (656 * 424)), 1 - base % 1)
                expected = base + (correction if name == "late-picture" else 0)
                assert abs(actual - expected) < 1e-6
            if name == "late-picture":
                assert any(float(row["picture_frame"]) - float(row["base_picture_frame"]) > 0.001
                           for row in sampled)

    result = run(dict(env, M1_CABINET_TRACE=str(data)))
    assert result.returncode != 0 and "cannot open timing trace" in result.stderr, result.stderr
    for stall in ("invalid", "25:", "25:999999999999999999999999999999"):
        result = run(dict(env, M1_CABINET_TEST_STALL=stall))
        assert result.returncode != 0 and "M1_CABINET_TEST_STALL must be" in result.stderr, result.stderr
    result = run(dict(env, M1_CABINET_TEST_REFRESH_HZ="nan"))
    assert result.returncode != 0 and "M1_CABINET_TEST_REFRESH_HZ requires" in result.stderr, result.stderr
    print("VR pacing trace: actual host timestamps, injected delay, and errors verified")
