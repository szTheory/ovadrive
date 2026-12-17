#!/usr/bin/env python3
"""Run the packaged core in a headless RetroArch and judge the recording.

The core comes from the archive tools/package-preview.sh writes. RetroArch
(tools/build-retroarch.sh) records lossless video and PCM while its test input
driver holds port-0 A for part of the run. A second run without the press is
planted as a failure the judge has to reject.

The approach (SDL dummy drivers, test input driver, FFV1/PCM recording) follows
scripts/retroarch-fixture.py in github.com/szTheory/duospool.
"""

import argparse
import array
import hashlib
import json
import subprocess
import sys
import tarfile
from pathlib import Path

ARCHIVE = "ovadrive-preview-linux-x86_64.tar.gz"
WIDTH, HEIGHT, SAMPLE_RATE, SAMPLES_PER_FRAME = 32, 24, 48000, 800
RUN_FRAMES, PRESS_FRAME, RELEASE_FRAME = 120, 40, 80
# Frames the frontend and guest pad scan may take to show an input change.
INPUT_SLACK = 4
RETRO_A = 8  # RETRO_DEVICE_ID_JOYPAD_A
BLACK, GRAY = bytes((0, 0, 0)), bytes((1, 1, 1))
# The diagnostic guest's square wave has two levels. Its PSG frequency word is
# 128, or 129 while A is held: half periods of 256 samples, or about 254.
LEVELS = {-8192, 7680}
NEUTRAL_HALVES, A_HALVES = {256}, {254, 255}


class Rejected(Exception):
    pass


def need(ok, message):
    if not ok:
        raise Rejected(message)


def extract(package, destination):
    archive = package / ARCHIVE
    expected = (package / (ARCHIVE + ".sha256")).read_text().split()[0]
    actual = hashlib.sha256(archive.read_bytes()).hexdigest()
    need(actual == expected, "the archive does not match its checksum file")
    destination.mkdir()
    with tarfile.open(archive) as tar:
        tar.extractall(destination, filter="data")
    return actual


def record(retroarch, install, case, press):
    """Run RetroArch in an empty profile and return the recording's path."""
    case.mkdir()
    steps = [{"frame": 0, "action": 1, "param_num": 0,
              "param_str": "(0001:0002) Ovadrive Test Pad"}]
    if press:
        # Actions 16 and 32 press and release the buttons in the bit mask.
        steps += [{"frame": PRESS_FRAME, "action": 16, "param_num": 1 << RETRO_A},
                  {"frame": RELEASE_FRAME, "action": 32, "param_num": 1 << RETRO_A}]
    (case / "joypad.json").write_text(json.dumps(steps))
    (case / "record.cfg").write_text(
        'vcodec = "ffv1"\nacodec = "pcm_s16le"\nformat = "matroska"\n'
        'pix_fmt = "bgr0"\n')
    settings = {
        "video_driver": "sdl2", "audio_driver": "sdl2", "menu_driver": "rgui",
        "input_driver": "test", "input_joypad_driver": "test",
        "test_input_file_joypad": case / "joypad.json",
        "input_player1_joypad_index": 0, "input_player1_a_btn": RETRO_A,
        "input_autodetect_enable": "false",
        "libretro_info_path": install, "video_gpu_record": "false",
        "config_save_on_exit": "false", "content_history_enable": "false",
    }
    (case / "retroarch.cfg").write_text(
        "".join(f'{key} = "{value}"\n' for key, value in settings.items()))
    env = {"PATH": "/usr/bin:/bin", "LC_ALL": "C", "HOME": str(case),
           "XDG_CONFIG_HOME": str(case / "config"), "SDL_VIDEODRIVER": "dummy",
           "SDL_AUDIODRIVER": "dummy", "SDL_RENDER_DRIVER": "software"}
    core = install / "ovadrive_libretro.so"
    movie = case / "capture.mkv"
    log_path = case / "retroarch.log"
    with log_path.open("wb") as log:
        result = subprocess.run(
            [str(retroarch), "--config", str(case / "retroarch.cfg"), "--verbose",
             "-L", str(core), f"--max-frames={RUN_FRAMES}",
             "--record", str(movie), "--recordconfig", str(case / "record.cfg"),
             str(install / "diagnostic.ovd")],
            cwd=case, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=120)
    text = log_path.read_text(errors="replace")
    if result.returncode != 0 or str(core) not in text or not movie.is_file():
        sys.stderr.write(text[-4000:])
        need(False, f"RetroArch did not run the packaged core (exit {result.returncode})")
    return movie


def tool(*command):
    return subprocess.run(command, check=True, capture_output=True, timeout=60).stdout


def decode(movie):
    """Return the recording's RGB frames and interleaved signed 16-bit PCM."""
    streams = json.loads(tool("ffprobe", "-v", "error", "-show_streams",
                              "-of", "json", str(movie)))["streams"]
    found = sorted(
        (s["codec_name"], s.get("width"), s.get("height"),
         s.get("sample_rate"), s.get("channels")) for s in streams)
    need(found == [("ffv1", WIDTH, HEIGHT, None, None),
                   ("pcm_s16le", None, None, str(SAMPLE_RATE), 2)],
         f"unexpected recording streams: {found}")
    video = tool("ffmpeg", "-v", "error", "-i", str(movie), "-map", "0:v:0",
                 "-fps_mode", "passthrough", "-pix_fmt", "rgb24",
                 "-f", "rawvideo", "-")
    size = WIDTH * HEIGHT * 3
    need(len(video) % size == 0, "the video ends inside a frame")
    frames = [video[i:i + size] for i in range(0, len(video), size)]
    pcm = array.array("h", tool("ffmpeg", "-v", "error", "-i", str(movie),
                                "-map", "0:a:0", "-f", "s16le", "-"))
    return frames, pcm


def runs(values):
    """Collapse values into [value, first index, length] runs."""
    found = []
    for index, value in enumerate(values):
        if found and found[-1][0] == value:
            found[-1][2] += 1
        else:
            found.append([value, index, 1])
    return found


def judge(frames, pcm):
    """Accept only the authored diagnostic with one press and release of A."""
    need(len(frames) == RUN_FRAMES, f"expected {RUN_FRAMES} frames, got {len(frames)}")
    colors = []
    for index, frame in enumerate(frames):
        need(frame == frame[:3] * (WIDTH * HEIGHT), f"frame {index} is not one color")
        colors.append(frame[:3])
    changes = runs(colors)
    shown = [run[0] for run in changes]
    need(shown == [BLACK, GRAY, BLACK],
         f"no press-A change: expected black, gray, black, got "
         f"{[color.hex() for color in shown]}")
    pressed, released = changes[1][1], changes[2][1]
    for name, at, scheduled in (("press", pressed, PRESS_FRAME),
                                ("release", released, RELEASE_FRAME)):
        need(scheduled <= at <= scheduled + INPUT_SLACK,
             f"the {name} showed at frame {at}, scheduled at {scheduled}")

    left, right = pcm[0::2], pcm[1::2]
    need(len(left) == RUN_FRAMES * SAMPLES_PER_FRAME,
         f"expected {RUN_FRAMES * SAMPLES_PER_FRAME} stereo samples, got {len(left)}")
    need(left == right, "the stereo channels differ")
    need(set(left) == LEVELS, f"audio levels are {sorted(set(left))[:8]}")
    # Half periods wholly inside each stretch, one frame clear of the changes.
    halves = runs(left)[1:-1]
    for name, first, last, expected in (
            ("before the press", 0, pressed - 1, NEUTRAL_HALVES),
            ("while A is held", pressed + 1, released - 1, A_HALVES),
            ("after the release", released + 1, RUN_FRAMES, NEUTRAL_HALVES)):
        lengths = {length for _, start, length in halves
                   if start >= first * SAMPLES_PER_FRAME
                   and start + length <= last * SAMPLES_PER_FRAME}
        need(lengths and lengths <= expected,
             f"audio pitch {name}: half periods are {sorted(lengths)[:8]}, "
             f"expected {sorted(expected)}")
    return pressed, released


def must_reject(label, reason, frames, pcm):
    try:
        judge(frames, pcm)
    except Rejected as error:
        need(reason in str(error), f"{label} was rejected for another reason: {error}")
        print(f"planted {label}: rejected ({error})")
        return
    raise Rejected(f"the judge accepted the planted {label}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--retroarch", required=True, type=Path)
    parser.add_argument("--package", required=True, type=Path,
                        help="output directory of tools/package-preview.sh")
    parser.add_argument("--out", required=True, type=Path, help="new directory")
    args = parser.parse_args()
    try:
        args.out.mkdir(parents=True)
        out = args.out.resolve()
        retroarch = args.retroarch.resolve(strict=True)
        install = out / "installed"
        print(f"archive sha256={extract(args.package.resolve(), install)}")

        frames, pcm = decode(record(retroarch, install, out / "press", True))
        pressed, released = judge(frames, pcm)
        print(f"capture accepted: {len(frames)} frames, {len(pcm) // 2} stereo "
              f"samples at {SAMPLE_RATE} Hz; black, gray from frame {pressed}, "
              f"black from frame {released}; the pitch follows A")

        # The same pipeline without the press, its unchanged pitch under the
        # good video, and the good video with no sound.
        plain_frames, plain_pcm = decode(
            record(retroarch, install, out / "no-press", False))
        must_reject("run without the A press", "no press-A change",
                    plain_frames, plain_pcm)
        must_reject("audio without the A press", "audio pitch while A is held",
                    frames, plain_pcm)
        must_reject("silent audio", "audio levels",
                    frames, array.array("h", bytes(len(pcm) * pcm.itemsize)))
    except (Rejected, OSError, subprocess.SubprocessError, tarfile.TarError) as error:
        print(f"retroarch capture failed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
