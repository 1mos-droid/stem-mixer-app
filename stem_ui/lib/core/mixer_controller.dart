import 'dart:async';
import 'dart:io';
import 'dart:math' as math;

import 'package:flutter/material.dart';
import 'package:just_audio/just_audio.dart';
import 'package:path/path.dart' as p;
import 'package:path_provider/path_provider.dart';

import 'cloud_api.dart';
import 'music.dart';

class MixerTrack {
  final String name;
  final Color color;
  final IconData icon;
  final AudioPlayer player = AudioPlayer();
  double volume = 0.8;
  bool isMuted;
  bool isSoloed = false;
  bool isLoaded = false;
  String? localPath;

  MixerTrack(this.name, this.color, this.icon, {this.isMuted = false});

  bool get isMetronome => name == 'Metronome';
}

class SongSection {
  final String label;
  final Duration start;
  final Duration end;
  SongSection(this.label, this.start, this.end);
}

class ChordEvent {
  final Duration time;
  final String name; // e.g. "G Major", "E Minor", "N/A"
  ChordEvent(this.time, this.name);
}

/// Where we are in turning a file into a mix.
enum Stage { idle, uploading, separating, downloading, ready, failed }

/// Owns the players and all mixer state. The UI only reads from it and calls
/// its methods, so there is a single place that decides what each player does.
class MixerController extends ChangeNotifier {
  final CloudEngine _cloud = CloudEngine();

  final List<MixerTrack> tracks = [
    MixerTrack('Vocals', const Color(0xFFFF6FA5), Icons.mic_rounded),
    MixerTrack('Drums', const Color(0xFFFFA94D), Icons.album_rounded),
    MixerTrack('Bass', const Color(0xFFB57BFF), Icons.graphic_eq_rounded),
    MixerTrack('Piano', const Color(0xFF7BE495), Icons.piano_rounded),
    MixerTrack('Guitar', const Color(0xFFFFE066), Icons.music_note_rounded),
    MixerTrack('Other', const Color(0xFF6EC8FF), Icons.blur_on_rounded),
    MixerTrack('Metronome', const Color(0xFFD4FF5A), Icons.timer_rounded, isMuted: true),
  ];

  Stage stage = Stage.idle;
  double? downloadProgress; // 0..1 while downloading
  String? error;
  String? songName;
  String? _lastPath;
  bool isPlaying = false;

  int? rootIndex;
  bool isMinor = false;
  List<ChordEvent> chords = const [];
  List<SongSection> sections = const [];
  SongSection? loopSection;

  double semitones = 0;
  double speed = 1.0;
  bool pitchSupported = true;

  String? _taskId;
  int _run = 0; // bumped on every new job or cancel; stale jobs stop themselves
  StreamSubscription<Duration>? _positionSub;
  StreamSubscription<ProcessingState>? _stateSub;
  Timer? _driftTimer;
  bool _disposed = false;

  bool get isProcessing =>
      stage == Stage.uploading || stage == Stage.separating || stage == Stage.downloading;
  bool get isLoaded => stage == Stage.ready;
  bool get canRetry => _lastPath != null;

  List<MixerTrack> get loadedTracks => tracks.where((t) => t.isLoaded).toList();
  List<MixerTrack> get stems => loadedTracks.where((t) => !t.isMetronome).toList();
  AudioPlayer? get master => loadedTracks.isEmpty ? null : loadedTracks.first.player;
  MixerTrack get metronome => tracks.last;

  Stream<Duration> get positionStream => master?.positionStream ?? const Stream.empty();
  Duration get duration => master?.duration ?? Duration.zero;

  /// Key as heard, i.e. after transposing.
  String get keyLabel =>
      rootIndex == null ? '' : '${noteName(rootIndex! + semitones.round())} ${isMinor ? 'minor' : 'major'}';

  /// Index of the chord sounding at [position], or -1.
  int chordIndexAt(Duration position) {
    var lo = 0, hi = chords.length - 1, found = -1;
    while (lo <= hi) {
      final mid = (lo + hi) >> 1;
      if (chords[mid].time <= position) {
        found = mid;
        lo = mid + 1;
      } else {
        hi = mid - 1;
      }
    }
    return found;
  }

  /// Chord symbol at [index], transposed with the pitch control ("" if none).
  String chordSymbol(int index) => index < 0 || index >= chords.length
      ? ''
      : transposeChord(chords[index].name, semitones.round());

  void _set(VoidCallback change) {
    change();
    if (!_disposed) notifyListeners();
  }

  // ------------------------------------------------------------ processing

  Future<void> processFile(String inputPath) async {
    final run = ++_run;
    bool stale() => run != _run || _disposed;

    await _unload();
    _lastPath = inputPath;
    _set(() {
      stage = Stage.uploading;
      error = null;
      downloadProgress = null;
      songName = p.basenameWithoutExtension(inputPath);
    });

    try {
      final serverPath = await _cloud.upload(inputPath);
      if (stale()) return;

      _set(() => stage = Stage.separating);
      final result = await _cloud.separate(serverPath);
      _taskId = result.taskId;
      if (stale()) return;

      var key = result.key;
      var chordList = result.chords;
      var structure = result.structure;
      if (key == null && chordList.isEmpty) {
        final legacy = await _cloud.legacyAnalysis(serverPath);
        if (stale()) return;
        key = legacy.key;
        chordList = legacy.chords;
        structure = legacy.structure;
      }
      _applyAnalysis(key, chordList, structure);

      _set(() {
        stage = Stage.downloading;
        downloadProgress = 0;
      });
      await _loadStems(result.stems, stale);
      if (stale()) return;
      _cloud.cleanup(result.taskId); // files are local now; free the server
      _taskId = null;

      _set(() => stage = Stage.ready);
    } catch (e) {
      if (stale()) return;
      debugPrint('MixerController: $e');
      await _unload();
      _set(() {
        stage = Stage.failed;
        error = e is SocketException || e is TimeoutException
            ? 'Could not reach the server. Check your connection and try again.'
            : e.toString();
      });
    }
  }

  Future<void> retry() async {
    if (_lastPath != null) await processFile(_lastPath!);
  }

  /// Stops waiting for the current job. The server may still finish it, but
  /// its result is ignored and its files are cleaned up.
  Future<void> cancel() async {
    _run++;
    await _unload();
    _set(() {
      stage = Stage.idle;
      songName = null;
    });
  }

  void _applyAnalysis(Map<String, dynamic>? key, List<dynamic> chordList, List<dynamic> structure) {
    rootIndex = key?['root_index'] as int?;
    isMinor = (key?['key_name'] as String? ?? '').toLowerCase().contains('minor');
    chords = [
      for (final c in chordList)
        ChordEvent(Duration(milliseconds: ((c['time'] as num) * 1000).round()), c['chord'].toString()),
    ];
    sections = [
      for (final s in structure)
        SongSection(
          s['label'].toString(),
          Duration(milliseconds: ((s['start_time'] as num) * 1000).round()),
          Duration(milliseconds: ((s['end_time'] as num) * 1000).round()),
        ),
    ];
  }

  /// Stems are downloaded first and played from disk. Seven simultaneous
  /// network streams kept stalling and drifting apart; local files don't.
  Future<void> _loadStems(Map<String, String> urls, bool Function() stale) async {
    final dir = Directory(p.join((await getTemporaryDirectory()).path, 'stems'));
    if (dir.existsSync()) dir.deleteSync(recursive: true);
    dir.createSync(recursive: true);

    final wanted = tracks.where((t) => urls[t.name.toLowerCase()] != null).toList();
    var done = 0;

    await Future.wait(wanted.map((t) async {
      final url = urls[t.name.toLowerCase()]!;
      if (url.endsWith('.m3u8')) {
        await t.player.setUrl(url); // legacy HLS backend: stream it
      } else {
        t.localPath = await _cloud.download(url, dir, t.name.toLowerCase());
        if (stale()) return;
        await t.player.setFilePath(t.localPath!);
      }
      t.isLoaded = true;
      if (!stale()) _set(() => downloadProgress = ++done / wanted.length);
    }));
    if (stale()) return;

    if (loadedTracks.isEmpty) throw CloudException('No playable stems were returned');

    for (final t in loadedTracks) {
      await t.player.setLoopMode(LoopMode.off);
      await t.player.setSpeed(speed);
    }
    _applyVolumes();
    await _applyPitch();

    _positionSub = master!.positionStream.listen(_onPosition);
    _stateSub = master!.processingStateStream.listen((s) {
      if (s == ProcessingState.completed) {
        pause();
        seek(loopSection?.start ?? Duration.zero);
      }
    });
  }

  Future<void> _unload() async {
    _driftTimer?.cancel();
    await _positionSub?.cancel();
    await _stateSub?.cancel();
    _positionSub = null;
    _stateSub = null;
    for (final t in tracks) {
      t.isLoaded = false;
      t.localPath = null;
      await t.player.stop();
    }
    if (_taskId != null) _cloud.cleanup(_taskId!);
    _taskId = null;
    isPlaying = false;
    loopSection = null;
    sections = const [];
    chords = const [];
    rootIndex = null;
  }

  // -------------------------------------------------------------- transport

  void _onPosition(Duration pos) {
    final loop = loopSection;
    if (isPlaying && loop != null && pos >= loop.end) seek(loop.start);
  }

  Future<void> play() async {
    if (!isLoaded || isPlaying) return;
    await seek(master!.position);
    _set(() => isPlaying = true);
    for (final t in loadedTracks) {
      t.player.play(); // returns when playback stops, so don't await
    }
    _driftTimer = Timer.periodic(const Duration(seconds: 2), (_) => _correctDrift());
  }

  Future<void> pause() async {
    _driftTimer?.cancel();
    _set(() => isPlaying = false);
    await Future.wait(loadedTracks.map((t) => t.player.pause()));
  }

  Future<void> togglePlayback() => isPlaying ? pause() : play();

  Future<void> seek(Duration position) async {
    await Future.wait(loadedTracks.map((t) => t.player.seek(position)));
  }

  /// Jumps by [delta], staying inside the song (or the loop, if one is set).
  Future<void> skip(Duration delta) async {
    final m = master;
    if (m == null) return;
    final lo = loopSection?.start ?? Duration.zero;
    final hi = loopSection?.end ?? duration;
    var target = m.position + delta;
    if (target < lo) target = lo;
    if (target > hi) target = hi;
    await seek(target);
  }

  /// Players can slowly slide apart; pull any stragglers back to the master.
  void _correctDrift() {
    final m = master;
    if (m == null || !isPlaying) return;
    final ref = m.position;
    for (final t in loadedTracks.skip(1)) {
      if ((t.player.position - ref).inMilliseconds.abs() > 100) t.player.seek(ref);
    }
  }

  /// Loops [section]; passing the section that is already looping clears it.
  void toggleLoop(SongSection? section) {
    final next = section == loopSection ? null : section;
    _set(() => loopSection = next);
    if (next != null) seek(next.start);
  }

  // ------------------------------------------------------------------ mixing

  bool isAudible(MixerTrack t) {
    if (t.isMuted) return false;
    if (t.isMetronome) return true;
    final anySolo = tracks.any((x) => x.isSoloed && !x.isMetronome);
    return !anySolo || t.isSoloed;
  }

  void _applyVolumes() {
    for (final t in tracks) {
      t.player.setVolume(isAudible(t) ? t.volume : 0);
    }
  }

  void setVolume(MixerTrack t, double v) => _set(() {
        t.volume = v;
        _applyVolumes();
      });

  void toggleMute(MixerTrack t) => _set(() {
        t.isMuted = !t.isMuted;
        _applyVolumes();
      });

  void toggleSolo(MixerTrack t) => _set(() {
        t.isSoloed = !t.isSoloed;
        _applyVolumes();
      });

  /// Solo only [t] (or un-solo everything if it already is the only solo).
  void soloOnly(MixerTrack t) => _set(() {
        final already = t.isSoloed && tracks.where((x) => x.isSoloed).length == 1;
        for (final x in tracks) {
          x.isSoloed = !already && x == t;
        }
        _applyVolumes();
      });

  void resetMix() => _set(() {
        for (final t in tracks) {
          t.volume = 0.8;
          t.isSoloed = false;
          t.isMuted = t.isMetronome;
        }
        _applyVolumes();
      });

  void setSpeed(double v) {
    v = (v * 100).round() / 100;
    _set(() => speed = v.clamp(0.5, 1.5));
    for (final t in loadedTracks) {
      t.player.setSpeed(speed);
    }
  }

  void setSemitones(double v) {
    _set(() => semitones = v.roundToDouble().clamp(-12, 12));
    _applyPitch();
  }

  Future<void> _applyPitch() async {
    if (!pitchSupported) return;
    final factor = math.pow(2.0, semitones / 12.0).toDouble();
    try {
      await Future.wait(loadedTracks.map((t) => t.player.setPitch(factor)));
    } catch (_) {
      _set(() => pitchSupported = false); // not available on this platform
    }
  }

  @override
  void dispose() {
    _disposed = true;
    _driftTimer?.cancel();
    _positionSub?.cancel();
    _stateSub?.cancel();
    if (_taskId != null) _cloud.cleanup(_taskId!);
    for (final t in tracks) {
      t.player.dispose();
    }
    _cloud.close();
    super.dispose();
  }
}
