# stem_ui

Flutter front end for Stem Studio. All separation runs on the backend in `../cloud_backend`.

```bash
flutter pub get
flutter run                                              # auto-discovers a backend
flutter run --dart-define=BACKEND_URL=http://host:7860   # or pin one
```

- `lib/core/cloud_api.dart`: upload, the single `separate_audio` call, stem downloads
- `lib/core/mixer_controller.dart`: players, sync, mute/solo, pitch, tempo, loops, processing stages
- `lib/core/music.dart`: chord/key naming and transposition
- `lib/theme.dart`: colors and Material theme
- `lib/mixer_screen.dart`: app bar, phone/tablet layout, keyboard shortcuts
- `lib/widgets/`: start screen (welcome, progress, errors), now-playing card, mixer, transport bar

Keyboard (desktop/tablet): Space plays/pauses, ←/→ skip 5 seconds.

```bash
flutter test
```
