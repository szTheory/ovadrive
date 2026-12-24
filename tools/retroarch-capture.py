#!/usr/bin/env python3
"""Run the packaged core in a headless RetroArch and judge the recording.

The core comes from the archive tools/package-preview.sh writes. RetroArch
(tools/build-retroarch.sh) records lossless video and PCM while its test input
driver holds port-0 Up for part of the run. A second run without the press is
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

WIDTH, HEIGHT, SAMPLE_RATE, SAMPLES_PER_FRAME = 32, 24, 48000, 800
RUN_FRAMES, PRESS_FRAME, RELEASE_FRAME = 120, 40, 80
# The authored seam fixture and its shipped wrong-palette control.
SEAM_WIDTH, SEAM_HEIGHT = 512, 480
SEAM_DIRECT = bytes((128, 128, 128))        # Y=U=V=0x80 -> 0x808080
SEAM_BACKDROP = bytes((64, 64, 64))         # palette entry 0 = 0x4088 -> 0x404040
CONTROL_BACKDROP = bytes((192, 192, 192))   # entry 0 = 0xC088 -> 0xC0C0C0
SEAM_BACKDROP_PIXELS = 30720
SEAM_DIRECT_PIXELS = 215040
SEAM_PIXELS = SEAM_WIDTH * SEAM_HEIGHT      # 245760
# Frames the frontend and guest pad scan may take to show an input change.
INPUT_SLACK = 4
RETRO_UP = 4  # RETRO_DEVICE_ID_JOYPAD_UP
BLACK, GRAY = bytes((0, 0, 0)), bytes((1, 1, 1))
# The diagnostic guest's square wave has two levels. Its PSG frequency word is
# 128, or 129 while Up is held: half periods of 256 samples, or about 254.
LEVELS = {-8192, 7680}
NEUTRAL_HALVES, PRESS_HALVES = {256}, {254, 255}


class Rejected(Exception):
    pass


def need(ok, message):
    if not ok:
        raise Rejected(message)


def find_archive(package):
    """Return the package's single archive, or reject an ambiguous package."""
    matches = sorted(package.glob("*.tar.gz"))
    need(len(matches) == 1,
         f"expected exactly one archive in the package, found {len(matches)}")
    return matches[0]


def extract(package, destination):
    archive = find_archive(package)
    expected = Path(str(archive) + ".sha256").read_text().split()[0]
    actual = hashlib.sha256(archive.read_bytes()).hexdigest()
    need(actual == expected, "the archive does not match its checksum file")
    destination.mkdir()
    with tarfile.open(archive) as tar:
        tar.extractall(destination, filter="data")
    return actual


def record(retroarch, install, case, content, press):
    """Run RetroArch in an empty profile and return the recording's path."""
    case.mkdir()
    steps = [{"frame": 0, "action": 1, "param_num": 0,
              "param_str": "(0001:0002) Ovadrive Test Pad"}]
    if press:
        # Actions 16 and 32 press and release the buttons in the bit mask.
        steps += [{"frame": PRESS_FRAME, "action": 16, "param_num": 1 << RETRO_UP},
                  {"frame": RELEASE_FRAME, "action": 32, "param_num": 1 << RETRO_UP}]
    (case / "joypad.json").write_text(json.dumps(steps))
    (case / "record.cfg").write_text(
        'vcodec = "ffv1"\nacodec = "pcm_s16le"\nformat = "matroska"\n'
        'pix_fmt = "bgr0"\n')
    settings = {
        "video_driver": "sdl2", "audio_driver": "sdl2", "menu_driver": "rgui",
        "input_driver": "test", "input_joypad_driver": "test",
        "test_input_file_joypad": case / "joypad.json",
        "input_player1_joypad_index": 0, "input_player1_up_btn": RETRO_UP,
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
             str(install / content)],
            cwd=case, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=120)
    text = log_path.read_text(errors="replace")
    if result.returncode != 0 or str(core) not in text or not movie.is_file():
        sys.stderr.write(text[-4000:])
        need(False, f"RetroArch did not run the packaged core (exit {result.returncode})")
    return movie


def tool(*command):
    return subprocess.run(command, check=True, capture_output=True, timeout=60).stdout


def decode(movie, width, height):
    """Return the recording's RGB frames and interleaved signed 16-bit PCM."""
    streams = json.loads(tool("ffprobe", "-v", "error", "-show_streams",
                              "-of", "json", str(movie)))["streams"]
    found = sorted(
        (s["codec_name"], s.get("width"), s.get("height"),
         s.get("sample_rate"), s.get("channels")) for s in streams)
    need(found == [("ffv1", width, height, None, None),
                   ("pcm_s16le", None, None, str(SAMPLE_RATE), 2)],
         f"unexpected recording streams: {found}")
    video = tool("ffmpeg", "-v", "error", "-i", str(movie), "-map", "0:v:0",
                 "-fps_mode", "passthrough", "-pix_fmt", "rgb24",
                 "-f", "rawvideo", "-")
    size = width * height * 3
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
    """Accept only the authored diagnostic with one press and release of Up."""
    need(len(frames) == RUN_FRAMES, f"expected {RUN_FRAMES} frames, got {len(frames)}")
    colors = []
    for index, frame in enumerate(frames):
        need(frame == frame[:3] * (WIDTH * HEIGHT), f"frame {index} is not one color")
        colors.append(frame[:3])
    changes = runs(colors)
    shown = [run[0] for run in changes]
    need(shown == [BLACK, GRAY, BLACK],
         f"no press-Up change: expected black, gray, black, got "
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
            ("while Up is held", pressed + 1, released - 1, PRESS_HALVES),
            ("after the release", released + 1, RUN_FRAMES, NEUTRAL_HALVES)):
        lengths = {length for _, start, length in halves
                   if start >= first * SAMPLES_PER_FRAME
                   and start + length <= last * SAMPLES_PER_FRAME}
        need(lengths and lengths <= expected,
             f"audio pitch {name}: half periods are {sorted(lengths)[:8]}, "
             f"expected {sorted(expected)}")
    return pressed, released


def judge_seam(frames, pcm, backdrop):
    """Accept only the authored 512x480 seam frame in the given palette."""
    need(len(frames) == RUN_FRAMES, f"expected {RUN_FRAMES} frames, got {len(frames)}")
    first = frames[0]
    need(len(first) == SEAM_PIXELS * 3,
         f"frame size is {len(first)} bytes, expected {SEAM_PIXELS * 3}")
    need(all(frame == first for frame in frames), "the seam frames changed")
    # Classify whole pixels: a byte-pattern count can be inflated by a match
    # that straddles a pixel boundary, so only a per-pixel pass can prove that
    # no third colour is present.
    pixels = [first[offset:offset + 3] for offset in range(0, len(first), 3)]
    direct = pixels.count(SEAM_DIRECT)
    backdrop_pixels = pixels.count(backdrop)
    others = len(pixels) - direct - backdrop_pixels
    need(others == 0,
         f"the seam frame contains a third colour in {others} pixels")
    need(direct == SEAM_DIRECT_PIXELS,
         f"direct pixels are {direct}, expected {SEAM_DIRECT_PIXELS}")
    need(backdrop_pixels == SEAM_BACKDROP_PIXELS,
         f"backdrop pixels are {backdrop_pixels}, "
         f"expected {SEAM_BACKDROP_PIXELS}")
    left, right = pcm[0::2], pcm[1::2]
    need(len(left) == RUN_FRAMES * SAMPLES_PER_FRAME,
         f"expected {RUN_FRAMES * SAMPLES_PER_FRAME} stereo samples, got {len(left)}")
    need(left == right, "the seam stereo channels differ")
    need(set(left) == {0}, f"the seam audio levels are {sorted(set(left))[:8]}")


def must_reject(label, reason, judge_case, frames, pcm):
    try:
        judge_case(frames, pcm)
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

        frames, pcm = decode(
            record(retroarch, install, out / "press", "diagnostic.ovd", True),
            WIDTH, HEIGHT)
        pressed, released = judge(frames, pcm)
        print(f"capture accepted: {len(frames)} frames, {len(pcm) // 2} stereo "
              f"samples at {SAMPLE_RATE} Hz; black, gray from frame {pressed}, "
              f"black from frame {released}; the pitch follows Up")

        # The same pipeline without the press, its unchanged pitch under the
        # good video, and the good video with no sound.
        plain_frames, plain_pcm = decode(
            record(retroarch, install, out / "no-press", "diagnostic.ovd", False),
            WIDTH, HEIGHT)
        must_reject("run without the Up press", "no press-Up change", judge,
                    plain_frames, plain_pcm)
        must_reject("audio without the Up press", "audio pitch while Up is held",
                    judge, frames, plain_pcm)
        must_reject("silent audio", "audio levels", judge, frames,
                    array.array("h", bytes(len(pcm) * pcm.itemsize)))

        # The packaged core on the authored seam fixture and its shipped
        # wrong-palette control: same geometry, one different colour.
        seam_frames, seam_pcm = decode(
            record(retroarch, install, out / "seam", "seam.ovm", False),
            SEAM_WIDTH, SEAM_HEIGHT)
        judge_seam(seam_frames, seam_pcm, SEAM_BACKDROP)
        control_frames, control_pcm = decode(
            record(retroarch, install, out / "seam-control", "seam-control.ovm",
                   False),
            SEAM_WIDTH, SEAM_HEIGHT)
        judge_seam(control_frames, control_pcm, CONTROL_BACKDROP)
        need(seam_frames[0] != control_frames[0],
             "the wrong-palette control matches the expected recording")
        must_reject("wrong-palette recording as the expected seam",
                    "third colour",
                    lambda f, p: judge_seam(f, p, SEAM_BACKDROP),
                    control_frames, control_pcm)
        # One planted third-colour pixel, in an otherwise accepted recording,
        # must fail the per-pixel classification.
        third = bytes((0x81, 0x81, 0x81))
        planted = seam_frames[0].replace(SEAM_DIRECT, third, 1)
        need(planted != seam_frames[0], "could not plant a third colour")
        must_reject("seam with a planted third colour", "third colour",
                    lambda f, p: judge_seam(f, p, SEAM_BACKDROP),
                    [planted] * RUN_FRAMES, seam_pcm)
        must_reject("32x24 diagnostic recording as the seam", "frame size",
                    lambda f, p: judge_seam(f, p, SEAM_BACKDROP), frames, pcm)
        print(f"capture accepted: {len(frames)} diagnostic frames; "
              f"{len(seam_frames)} seam frames at {SEAM_WIDTH}x{SEAM_HEIGHT} "
              f"with {SEAM_BACKDROP_PIXELS} backdrop and {SEAM_DIRECT_PIXELS} "
              f"direct pixels; the control differs only in the backdrop")
    except (Rejected, OSError, subprocess.SubprocessError, tarfile.TarError) as error:
        print(f"retroarch capture failed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
