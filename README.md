# Stem Studio Pro

Split a song into **vocals, drums, bass, piano, guitar and other**, then mute or solo parts while you practise. The Flutter mixer plays downloaded files on your device. A Python server runs Demucs for stem separation and estimates the key, chords, sections and metronome clicks. The chord labels are estimates, not sheet music. The experimental C++/ONNX engine is not used by the app.

## Run this version

The current source uses the managed-upload API in this repository. The older APK and the original Gradio deployment do not implement that API. Use the self-hosted server below, or point the app at an HTTPS deployment of the same API. The app checks the API before uploading and does not search your network for alternate servers.

### Start the server

Use Docker, or Python 3.12 and FFmpeg:

```sh
docker build -t stem-studio ./cloud_backend
docker run --rm -p 127.0.0.1:7860:7860 stem-studio
```

```sh
python3.12 -m venv .venv
. .venv/bin/activate
python -m pip install --index-url https://download.pytorch.org/whl/cpu torch==2.8.0 torchaudio==2.8.0
python -m pip install -r cloud_backend/requirements.txt
python cloud_backend/app.py
```

Check `curl http://localhost:7860/health`: the response should contain `"api_version":1`. The first separation downloads Demucs weights.

### Open the Android app

Install Flutter 3.41.9 and the Android SDK. From `stem_ui/`, run:

```sh
flutter pub get
flutter run --dart-define=BACKEND_URL=http://10.0.2.2:7860
```

That address is for the **Android emulator**. On a physical phone, use an HTTPS server the phone can reach. For a debug build on a trusted local network, explicitly configure the host's LAN address and bind the server to that network. Release builds should use HTTPS. Do not expose the raw development server publicly without the deployment controls below.

For an arm64 test APK: `./build_lite.sh --dart-define=BACKEND_URL=https://your-server.example`.

### Try the main flow

1. Tap **Import song**, review which server will receive your audio, then choose an audio file you have permission to process.
2. After separation, **Solo** bass to hear the isolated part, then turn solo off and **Mute** bass to play along.
3. Swipe across the stems for the other instruments. Use **Share stems** to export the downloaded files. Key, chord, section and metronome results may be unavailable even when separation succeeded.

## Audio handling

- The supplied server uses a request-scoped temporary file. It removes that file after success, failure or upload interruption. It does not put original audio in its public results directory.
- Results use random IDs. The app requests deletion after downloading, and the server sweeps unclaimed outputs after two hours. Treat a result URL as private while it exists. This is not an authenticated service or a guarantee about copies made by external infrastructure.
- Keep the server private for personal use. Before putting a deployment on the public internet, configure HTTPS, access controls and rate limits. The app does not silently fall back to unfamiliar servers.
- The cleanup change does not delete historical files on older deployments. Migrate a hosted server before using it with this app.

## Checks

```sh
python -m pip install httpx
python -m unittest discover -s cloud_backend -v
cd stem_ui
flutter analyze
flutter test
```

The GitHub workflow builds a debug Android APK in addition to the automated tests. Device playback, audio synchronization and the Android share sheet should be checked on a phone before publishing a release.

## Licence

[PolyForm Noncommercial 1.0.0](LICENSE). Upstream models and libraries retain their own licences.
