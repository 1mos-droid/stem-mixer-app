import 'package:flutter_test/flutter_test.dart';
import 'package:stem_ui/core/music.dart';

void main() {
  test('chords are shortened and transposed', () {
    expect(transposeChord('G Major', 0), 'G');
    expect(transposeChord('E Minor', 0), 'Em');
    expect(transposeChord('E Minor', 2), 'F#m');
    expect(transposeChord('C# Major', -1), 'C');
    expect(transposeChord('A# Minor', 12), 'Bbm');
    expect(transposeChord('C Major', -1), 'B');
  });

  test('no-chord markers produce an empty symbol', () {
    expect(transposeChord('N/A', 3), '');
    expect(transposeChord('', 0), '');
  });

  test('note names wrap in both directions', () {
    expect(noteName(0), 'C');
    expect(noteName(13), 'C#');
    expect(noteName(-1), 'B');
  });

  test('durations format as m:ss', () {
    expect(formatDuration(const Duration(seconds: 5)), '0:05');
    expect(formatDuration(const Duration(minutes: 3, seconds: 41)), '3:41');
  });
}
