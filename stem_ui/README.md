# stem_ui

Flutter front end for Stem Studio. All separation runs on the backend in `../cloud_backend`.

```bash
flutter pub get
flutter run                                              # auto-discovers a backend
flutter run --dart-define=BACKEND_URL=http://host:7860   # or pin one
```

- `lib/core/cloud_api.dart`: upload, the single `separate_audio` call, stem downloads
- `lib/core/mixer_controller.dart`: players, sync, mute/solo, pitch, tempo, loops
- `lib/mixer_screen.dart`: UI
