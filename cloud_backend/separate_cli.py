"""Command-line separator for Stem Studio Live.

Runs the same Demucs model as app.py (htdemucs_6s) but writes WAV stems and a
WAV click track into one folder, for the Stem Studio Live job queue:

    python separate_cli.py --out OUT_DIR song.mp3

OUT_DIR gets vocals.wav, drums.wav, bass.wav, piano.wav, guitar.wav,
other.wav, click.wav and separation.json. The job queue gives every attempt a
fresh OUT_DIR and only publishes it after checking every file, so this script
can be killed at any point. It does not change how app.py works.
"""

import argparse
import json
import os
import shutil
import sys
import wave

import numpy as np

MODEL = "htdemucs_6s"
STEMS = ["vocals", "drums", "bass", "piano", "guitar", "other"]
ANALYSIS_SR = 22050
HOP = 512


def write_click(audio_path, out_path, rate, frames):
    """Beat-track the mix and write a 16-bit stereo click at the stems' rate."""
    import librosa  # imported here so --help works without it

    y, sr = librosa.load(audio_path, sr=ANALYSIS_SR, mono=True)
    tempo, beats = librosa.beat.beat_track(y=y, sr=sr, hop_length=HOP)
    times = librosa.frames_to_time(beats, sr=sr, hop_length=HOP)
    click = np.zeros(frames, dtype=np.float32)
    burst = int(0.025 * rate)
    t = np.arange(burst) / rate
    env = np.minimum(1.0, t * 1000.0) * (1.0 - t / t[-1] if burst > 1 else 1.0)
    tone = 0.4 * env * np.sin(2 * np.pi * 1000.0 * t)
    for bt in times:
        start = int(round(bt * rate))
        end = min(frames, start + burst)
        if 0 <= start < frames:
            click[start:end] += tone[: end - start]
    pcm = (np.clip(click, -1, 1) * 32767).astype("<i2")
    stereo = np.repeat(pcm[:, None], 2, axis=1).tobytes()
    with wave.open(out_path, "wb") as w:
        w.setnchannels(2)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(stereo)
    return float(np.atleast_1d(tempo)[0]), len(times)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("input", help="audio file to separate")
    ap.add_argument("--out", required=True, help="folder for the stems (created if missing)")
    ap.add_argument("--device", default=None, help="cpu or cuda (default: Demucs picks)")
    ap.add_argument("--no-click", action="store_true", help="skip the click track")
    args = ap.parse_args()

    out = os.path.abspath(args.out)
    os.makedirs(out, exist_ok=True)
    work = os.path.join(out, ".demucs")
    opts = ["-n", MODEL, "-o", work, "--filename", "{stem}.{ext}"]
    if args.device:
        opts += ["-d", args.device]
    opts.append(os.path.abspath(args.input))
    print("demucs", " ".join(opts), flush=True)
    # Run Demucs in this process (not a child process), so stopping this
    # worker stops the separation too.
    from demucs.separate import main as demucs_main

    demucs_main(opts)

    model_dir = os.path.join(work, MODEL)
    for stem in STEMS:
        src = os.path.join(model_dir, stem + ".wav")
        if not os.path.exists(src):
            sys.exit(f"Demucs did not write {stem}.wav")
        shutil.move(src, os.path.join(out, stem + ".wav"))
    shutil.rmtree(work, ignore_errors=True)

    with wave.open(os.path.join(out, "vocals.wav"), "rb") as w:
        rate, frames = w.getframerate(), w.getnframes()

    info = {"model": MODEL, "rate": rate, "frames": frames, "input": os.path.basename(args.input)}
    if not args.no_click:
        try:
            bpm, beats = write_click(args.input, os.path.join(out, "click.wav"), rate, frames)
            info.update({"bpm": round(bpm, 2), "beats": beats})
        except Exception as e:  # the stems are what matter; a missing click is not fatal
            print(f"click track failed: {e}", file=sys.stderr)
    with open(os.path.join(out, "separation.json"), "w") as f:
        json.dump(info, f, indent=2)
    print("done", flush=True)


if __name__ == "__main__":
    main()
