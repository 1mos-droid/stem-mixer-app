"""Stem Studio backend.

One Gradio endpoint (`separate_audio`) does all of the work in a single pass:
6-stem separation (Demucs, written straight to MP3), key, chords, song
sections and a metronome click track. The audio is loaded once and the chroma
is computed once, so analysis adds little over the separation itself.

Stems are served as plain MP3 files under /stream/<task_id>/<stem>.mp3. URLs
are returned *relative*, so the same build works on localhost, on a LAN and on
Hugging Face Spaces without any host being hard-coded.
"""
import os
import shutil
import subprocess
import sys
import time
import uuid

import gradio as gr
import librosa
import numpy as np
import torch
from demucs.audio import save_audio
from fastapi import FastAPI
from fastapi.staticfiles import StaticFiles
from scipy.ndimage import median_filter

MODEL = "htdemucs_6s"
STEMS = ["vocals", "drums", "bass", "piano", "guitar", "other"]
MP3_BITRATE = 192
TASKS_DIR = os.path.abspath("output/tasks")
TASK_TTL_SECONDS = 2 * 60 * 60  # results are removed after two hours
ANALYSIS_SR = 22050
HOP = 512
NOTES = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"]

os.makedirs(TASKS_DIR, exist_ok=True)
app = FastAPI()


def _purge_old_tasks():
    now = time.time()
    for name in os.listdir(TASKS_DIR):
        path = os.path.join(TASKS_DIR, name)
        if os.path.isdir(path) and now - os.path.getmtime(path) > TASK_TTL_SECONDS:
            shutil.rmtree(path, ignore_errors=True)


@app.delete("/cleanup/{task_id}")
async def cleanup_task(task_id: str):
    path = os.path.join(TASKS_DIR, os.path.basename(task_id))
    if os.path.isdir(path):
        shutil.rmtree(path, ignore_errors=True)
        return {"status": "success"}
    return {"status": "not_found"}


# ---------------------------------------------------------------- analysis

def _detect_key(chroma):
    major = np.array([6.35, 2.23, 3.48, 2.33, 4.38, 4.09, 2.52, 5.19, 2.39, 3.66, 2.29, 2.88])
    minor = np.array([6.33, 2.68, 3.52, 5.38, 2.60, 3.53, 2.54, 4.75, 3.98, 2.69, 3.34, 3.17])
    profile = chroma.sum(axis=1)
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

    chords, last = [], None
    for i, idx in enumerate(best):
        chord = "N/A" if silent[i] else labels[idx]
        if chord != last:
            chords.append({"time": round(float(times[i]), 2), "chord": chord})
            last = chord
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
    stereo = torch.from_numpy(np.stack([click, click]).astype(np.float32))
    # Same encoder as the Demucs stems, so all files share the same MP3 delay.
    save_audio(stereo, out_path, sr, bitrate=MP3_BITRATE, clip="clamp")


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

def separate_audio(audio_filepath):
    if not audio_filepath:
        return {"error": "No audio file provided"}
    _purge_old_tasks()

    task_id = uuid.uuid4().hex
    task_dir = os.path.join(TASKS_DIR, task_id)
    os.makedirs(task_dir)

    try:
        subprocess.run(
            [
                sys.executable, "-m", "demucs.separate",
                "-n", MODEL,
                "--mp3", "--mp3-bitrate", str(MP3_BITRATE),
                "-o", task_dir,
                "--filename", "{stem}.{ext}",
                os.path.abspath(audio_filepath),
            ],
            check=True, capture_output=True,
        )
    except subprocess.CalledProcessError as e:
        shutil.rmtree(task_dir, ignore_errors=True)
        return {"error": f"Demucs failed: {e.stderr.decode(errors='ignore')[-2000:]}"}

    # Flatten output/tasks/<id>/htdemucs_6s/<stem>.mp3 -> output/tasks/<id>/<stem>.mp3
    model_dir = os.path.join(task_dir, MODEL)
    for name in os.listdir(model_dir):
        shutil.move(os.path.join(model_dir, name), os.path.join(task_dir, name))
    os.rmdir(model_dir)

    try:
        analysis = _analyze(audio_filepath, task_dir)
    except Exception as e:  # analysis is a bonus; never lose the stems over it
        print(f"Analysis failed: {e}")
        analysis = {"key": None, "chords": [], "structure": []}

    streams = {
        stem: f"/stream/{task_id}/{stem}.mp3"
        for stem in STEMS + ["metronome"]
        if os.path.exists(os.path.join(task_dir, f"{stem}.mp3"))
    }
    return {"task_id": task_id, "streams": streams, **analysis}


with gr.Blocks(title="Stem Studio Backend") as demo:
    gr.Markdown("# Stem Studio Backend")
    audio_in = gr.Audio(type="filepath", label="Upload Audio")
    run_btn = gr.Button("Separate + Analyze")
    result = gr.JSON(label="Result")
    run_btn.click(fn=separate_audio, inputs=audio_in, outputs=result, api_name="separate_audio")

# Static stems must be mounted before Gradio takes over "/".
app.mount("/stream", StaticFiles(directory=TASKS_DIR), name="stream")
app = gr.mount_gradio_app(app, demo, path="/")

if __name__ == "__main__":
    import uvicorn

    uvicorn.run(app, host="0.0.0.0", port=int(os.environ.get("PORT", 7860)))
