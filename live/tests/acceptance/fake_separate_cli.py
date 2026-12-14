"""Stand-in for cloud_backend/separate_cli.py, for SIMULATE runs of the
failure demo. Copies the WAV stems from FAKE_STEMS into --out, slowly, and
prints Demucs-style progress, so the worker can be killed partway through.
Standard library only."""
import argparse, os, shutil, sys, time

ap = argparse.ArgumentParser()
ap.add_argument("input")
ap.add_argument("--out", required=True)
a = ap.parse_args()
src = os.environ["FAKE_STEMS"]
seconds = float(os.environ.get("FAKE_SECONDS", "20"))
os.makedirs(a.out, exist_ok=True)
names = ["vocals", "drums", "bass", "piano", "guitar", "other", "click"]
for i, n in enumerate(names):
    time.sleep(seconds / len(names))
    shutil.copy(os.path.join(src, n + ".wav"), os.path.join(a.out, n + ".wav"))
    print(f"{int(100 * (i + 1) / len(names))}%|", file=sys.stderr, flush=True)
print("done")
