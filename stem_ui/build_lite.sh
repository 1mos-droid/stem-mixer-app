#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"
flutter pub get
flutter build apk --split-per-abi --target-platform android-arm64 "$@"
printf 'Built APK: %s\n' "$PWD/build/app/outputs/flutter-apk/app-arm64-v8a-release.apk"
