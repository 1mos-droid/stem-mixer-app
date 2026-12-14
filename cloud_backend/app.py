"""Stem Studio audio processing API. Originals are request-scoped."""
import os
import re
import logging
import tempfile
from contextlib import asynccontextmanager
from pathlib import Path
import shutil
import subprocess
import sys
import time
import uuid

import anyio
import librosa
import numpy as np
import torch
from demucs.audio import save_audio
from fastapi import FastAPI, HTTPException, Request
from starlette.requests import ClientDisconnect
from fastapi.staticfiles import StaticFiles
from scipy.ndimage import median_filter

MODEL = "htdemucs_6s"
STEMS = ["vocals", "drums", "bass", "piano", "guitar", "other"]
MP3_BITRATE = 192
ROOT = Path(os.environ.get("STEM_DATA_ROOT", "output")).resolve()
TASKS_DIR = ROOT / "tasks"
MAX_UPLOAD_BYTES = 80 * 1024 * 1024
JOB_TIMEOUT_SECONDS = 15 * 60
TASK_ID = re.compile(r"[a-f0-9]{32}\Z")
log = logging.getLogger(__name__)
TASK_TTL_SECONDS = 2 * 60 * 60  # results are removed after two hours
ANALYSIS_SR = 22050
HOP = 512
NOTES = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"]

TASKS_DIR.mkdir(parents=True, exist_ok=True)


async def _reap_results():
    while True:
        await anyio.to_thread.run_sync(_purge_old_tasks)
        await anyio.sleep(60)


@asynccontextmanager
async def lifespan(app):
    async with anyio.create_task_group() as group:
        group.start_soon(_reap_results)
        yield
        group.cancel_scope.cancel()


app = FastAPI(lifespan=lifespan)
_active_tasks = set()


@app.get("/")
@app.get("/health")
def health():
    return {"service": "Stem Studio", "api_version": 1, "upload_limit_bytes": MAX_UPLOAD_BYTES}


@app.post("/api/v1/separations")
async def run_separation(request: Request):
    # Use a raw stream to avoid the web framework's multipart/cache copies.
    length = request.headers.get("content-length")
    if length is not None and (not length.isdecimal() or int(length) > MAX_UPLOAD_BYTES):
        raise HTTPException(413, "Choose an audio file under 80 MB.")
    if not request.headers.get("content-type", "").lower().startswith(("audio/", "application/octet-stream")):
        raise HTTPException(415, "Send the audio file as the request body.")
    # A single worker processes one song at a time; do not keep uploads waiting on disk.
    if _active_tasks:
        raise HTTPException(503, "The separator is busy. Please try again shortly.")
    task_id = uuid.uuid4().hex
    _active_tasks.add(task_id)
    task_dir = TASKS_DIR / task_id
    try:
        with tempfile.TemporaryDirectory(prefix="stem-input-") as work:
            source = Path(work) / "audio"
            size = 0
            with source.open("wb") as target:
                with anyio.fail_after(120):
                    async for block in request.stream():
                        size += len(block)
                        if size > MAX_UPLOAD_BYTES:
                            raise HTTPException(413, "Choose an audio file under 80 MB.")
                        target.write(block)
            if size == 0:
                raise HTTPException(400, "The audio file is empty.")
            result = await anyio.to_thread.run_sync(_separate_audio, source, task_dir)
        # The original has already been removed before the result is sent.
        return result
    except (subprocess.CalledProcessError, ValueError):
        shutil.rmtree(task_dir, ignore_errors=True)
        raise HTTPException(422, "Could not separate that file. Try a valid audio recording.")
    except ClientDisconnect:
        shutil.rmtree(task_dir, ignore_errors=True)
        raise HTTPException(400, "Upload disconnected.")
    except (subprocess.TimeoutExpired, TimeoutError):
        shutil.rmtree(task_dir, ignore_errors=True)
        raise HTTPException(504, "Processing timed out. Try a shorter recording.")
    except BaseException:
        shutil.rmtree(task_dir, ignore_errors=True)
        raise
    finally:
        _active_tasks.discard(task_id)


def _purge_old_tasks():
    now = time.time()
    for name in os.listdir(TASKS_DIR):
        path = os.path.join(TASKS_DIR, name)
        if name not in _active_tasks and TASK_ID.fullmatch(name) and os.path.isdir(path) and now - os.path.getmtime(path) > TASK_TTL_SECONDS:
            shutil.rmtree(path, ignore_errors=True)


@app.delete("/cleanup/{task_id}")
async def cleanup_task(task_id: str):
    if not TASK_ID.fullmatch(task_id):
        raise HTTPException(404, "Result not found.")
    if task_id in _active_tasks:
        raise HTTPException(409, "Processing has not finished.")
    path = TASKS_DIR / task_id
    if path.is_dir():
        await anyio.to_thread.run_sync(shutil.rmtree, path)
    return {"status": "success"}


# ---------------------------------------------------------------- analysis

def _detect_key(chroma):
    major = np.array([6.35, 2.23, 3.48, 2.33, 4.38, 4.09, 2.52, 5.19, 2.39, 3.66, 2.29, 2.88])
    minor = np.array([6.33, 2.68, 3.52, 5.38, 2.60, 3.53, 2.54, 4.75, 3.98, 2.69, 3.34, 3.17])
    profile = chroma.sum(axis=1)
    if np.ptp(profile) <= 1e-8:
        return None
    best = (-2.0, "C Major", 0)
    for i in range(12):
        for template, scale in ((major, "Major"), (minor, "Minor")):
            corr = np.corrcoef(profile, np.roll(template, i))[0, 1]
            if corr > best[0]:
                best = (corr, f"{NOTES[i]} {scale}", i)
    return {"key_name": best[1], "root_index": int(best[2])}


def _extract_chords(chroma, sr):
    maj = np.array([1, 0, 0, 0, 1, 0, 0, 1, 0, 0, 0, 0])
    mnr = np.array([1, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0])
    templates, labels = [], []
    for i in range(12):
        templates += [np.roll(maj, i), np.roll(mnr, i)]
        labels += [f"{NOTES[i]} Major", f"{NOTES[i]} Minor"]
    templates = np.array(templates)

    # Smooth over ~0.5 s so the display doesn't flicker frame-to-frame.
    smoothed = median_filter(chroma, size=(1, 21), mode="nearest")
    best = np.argmax(templates @ smoothed, axis=0)
    silent = smoothed.sum(axis=0) == 0
    times = librosa.frames_to_time(np.arange(chroma.shape[1]), sr=sr, hop_length=HOP)

    # Require a candidate to persist before displaying a chord change.
    # Timestamp it at the start of the stable run (analysis is offline).
    min_frames = max(1, int(np.ceil(0.28 * sr / HOP)))
    sequence = ["N/A" if silent[i] else labels[idx] for i, idx in enumerate(best)]
    chords = []
    start = 0
    for i in range(1, len(sequence) + 1):
        if i < len(sequence) and sequence[i] == sequence[start]:
            continue
        label = sequence[start]
        if i - start >= min_frames and (not chords or chords[-1]["chord"] != label):
            chords.append({"time": round(float(times[start]), 2), "chord": label})
        start = i
    return chords


def _structure(chroma, sr, duration):
    n = min(8, max(2, int(duration // 30)))  # roughly one section per 30 s
    bounds = librosa.segment.agglomerative(chroma, n)
    times = librosa.frames_to_time(bounds, sr=sr, hop_length=HOP)
    times = np.unique(np.concatenate(([0.0], times, [duration])))
    return [
        {"label": f"Section {i + 1}", "start_time": round(float(a), 2), "end_time": round(float(b), 2)}
        for i, (a, b) in enumerate(zip(times[:-1], times[1:]))
        if b - a > 1.0
    ]


def _write_click_track(y, sr, out_path):
    _, beats = librosa.beat.beat_track(y=y, sr=sr, hop_length=HOP)
    click = librosa.clicks(frames=beats, sr=sr, hop_length=HOP, length=len(y))
    click = librosa.resample(click, orig_sr=sr, target_sr=44100)
    stereo = torch.from_numpy(np.stack([click, click]).astype(np.float32))
    # Match the 44.1 kHz stem encoder to avoid a different MP3 delay.
    save_audio(stereo, out_path, 44100, bitrate=MP3_BITRATE, clip="clamp")


def _analyze(audio_path, task_dir):
    y, sr = librosa.load(audio_path, sr=ANALYSIS_SR, mono=True)
    duration = len(y) / sr
    chroma = librosa.feature.chroma_cqt(y=y, sr=sr, hop_length=HOP)
    _write_click_track(y, sr, os.path.join(task_dir, "metronome.mp3"))
    return {
        "key": _detect_key(chroma),
        "chords": _extract_chords(chroma, sr),
        "structure": _structure(chroma, sr, duration),
    }


# ---------------------------------------------------------------- endpoints

def _separate_audio(source, task_dir):
    task_dir.mkdir()
    subprocess.run(
        [
            sys.executable, "-m", "demucs.separate", "-n", MODEL,
            "--mp3", "--mp3-bitrate", str(MP3_BITRATE), "-o", task_dir,
            "--filename", "{stem}.{ext}", source,
        ],
        check=True, capture_output=True, timeout=JOB_TIMEOUT_SECONDS,
    )
    model_dir = task_dir / MODEL
    expected = [model_dir / f"{stem}.mp3" for stem in STEMS]
    if not all(path.is_file() and path.stat().st_size > 0 for path in expected):
        raise ValueError("Demucs did not produce all six stems")
    for path in expected:
        path.rename(task_dir / path.name)
    shutil.rmtree(model_dir)
    try:
        analysis = _analyze(source, task_dir)
    except Exception:
        log.exception("Music analysis failed; stems remain available")
        (task_dir / "metronome.mp3").unlink(missing_ok=True)
        analysis = {"key": None, "chords": [], "structure": []}
    streams = {
        stem: f"/stream/{task_dir.name}/{stem}.mp3"
        for stem in STEMS + ["metronome"]
        if (task_dir / f"{stem}.mp3").is_file()
    }
    return {"task_id": task_dir.name, "streams": streams, **analysis}


app.mount("/stream", StaticFiles(directory=TASKS_DIR), name="stream")

if __name__ == "__main__":
    import uvicorn

    uvicorn.run(app, host="0.0.0.0", port=int(os.environ.get("PORT", 7860)))
