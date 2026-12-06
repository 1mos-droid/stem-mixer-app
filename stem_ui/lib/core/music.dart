// Plain ASCII # and b: every font has them (♯/♭ render as boxes in many).
const List<String> _notes = ['C', 'C#', 'D', 'Eb', 'E', 'F', 'F#', 'G', 'Ab', 'A', 'Bb', 'B'];
const Map<String, int> _noteIndex = {
  'C': 0, 'C#': 1, 'Db': 1, 'D': 2, 'D#': 3, 'Eb': 3, 'E': 4, 'F': 5, 'F#': 6,
  'Gb': 6, 'G': 7, 'G#': 8, 'Ab': 8, 'A': 9, 'A#': 10, 'Bb': 10, 'B': 11,
};

String noteName(int index) => _notes[(index % 12 + 12) % 12];

/// "E Minor" shifted by +2 -> "F#m". Returns "" for no chord ("N/A").
String transposeChord(String chord, int semitones) {
  final parts = chord.trim().split(RegExp(r'\s+'));
  final root = _noteIndex[parts.first];
  if (root == null) return '';
  final minor = parts.length > 1 && parts[1].toLowerCase().startsWith('min');
  return '${noteName(root + semitones)}${minor ? 'm' : ''}';
}

String formatDuration(Duration d) =>
    '${d.inMinutes}:${(d.inSeconds % 60).toString().padLeft(2, '0')}';
