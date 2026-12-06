import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:stem_ui/core/mixer_controller.dart';
import 'package:stem_ui/main.dart';
import 'package:stem_ui/mixer_screen.dart';
import 'package:stem_ui/theme.dart';

/// A controller with a song "loaded" but no audio behind it.
class FakeController extends MixerController {
  FakeController() {
    stage = Stage.ready;
    songName = 'Test Song';
    for (final t in tracks) {
      t.isLoaded = true;
    }
    rootIndex = 7;
    chords = [
      ChordEvent(Duration.zero, 'G Major'),
      ChordEvent(const Duration(seconds: 4), 'E Minor'),
      ChordEvent(const Duration(seconds: 8), 'C Major'),
    ];
    sections = [
      SongSection('Section 1', Duration.zero, const Duration(seconds: 30)),
      SongSection('Section 2', const Duration(seconds: 30), const Duration(seconds: 60)),
    ];
  }

  @override
  Stream<Duration> get positionStream => Stream.value(const Duration(seconds: 5));
  @override
  Duration get duration => const Duration(minutes: 1);
}

void main() {
  testWidgets('starts on the welcome screen', (tester) async {
    await tester.pumpWidget(const StemApp());
    expect(find.text('Stem Studio'), findsOneWidget);
    expect(find.text('Choose a song'), findsOneWidget);
  });

  testWidgets('shows key, chords, sections and every stem when loaded', (tester) async {
    tester.view.physicalSize = const Size(1080, 2400);
    tester.view.devicePixelRatio = 3;
    addTearDown(tester.view.reset);

    final c = FakeController();
    await tester.pumpWidget(MaterialApp(theme: buildTheme(), home: MixerScreen(controller: c)));
    await tester.pump();
    await tester.pump(const Duration(seconds: 1)); // let the chord change finish animating

    expect(find.text('Test Song'), findsOneWidget);
    expect(find.text('Key G major'), findsOneWidget);
    expect(find.text('Em'), findsOneWidget); // current chord at 0:05
    expect(find.text('G'), findsOneWidget); // previous
    expect(find.text('C'), findsOneWidget); // next
    for (final name in ['Vocals', 'Drums', 'Bass', 'Piano', 'Guitar', 'Other']) {
      expect(find.text(name), findsOneWidget);
    }
    expect(find.text('Metronome'), findsNothing); // lives in the transport bar
    expect(find.text('1'), findsOneWidget);
    expect(find.text('2'), findsOneWidget);
  });

  test('solo silences the other stems but never the metronome', () {
    final c = FakeController();
    final vocals = c.tracks.first, drums = c.tracks[1];
    c.metronome.isMuted = false;
    c.toggleSolo(vocals);
    expect(c.isAudible(vocals), isTrue);
    expect(c.isAudible(drums), isFalse);
    expect(c.isAudible(c.metronome), isTrue);

    c.soloOnly(drums);
    expect(c.isAudible(vocals), isFalse);
    expect(c.isAudible(drums), isTrue);
    c.soloOnly(drums); // toggles back off
    expect(c.isAudible(vocals), isTrue);
  });

  test('transposing shifts the key and the chord names', () {
    final c = FakeController();
    c.pitchSupported = false; // no audio in tests
    c.semitones = 2;
    expect(c.keyLabel, 'A major');
    expect(c.chordSymbol(c.chordIndexAt(const Duration(seconds: 5))), 'F#m');
    expect(c.chordIndexAt(const Duration(milliseconds: -1)), -1);
  });
}
