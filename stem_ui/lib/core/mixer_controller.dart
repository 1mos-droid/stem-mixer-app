import 'dart:async';
import 'dart:io';
import 'dart:math' as math;

import 'package:flutter/material.dart';
import 'package:just_audio/just_audio.dart';
import 'package:path/path.dart' as p;
import 'package:path_provider/path_provider.dart';

import 'cloud_api.dart';

class MixerTrack {
  final String name;
  final Color color;
  final AudioPlayer player = AudioPlayer();
  double volume = 0.8;
  bool isMuted;
  bool isSoloed = false;
  bool isLoaded = false;
  String? localPath;

  MixerTrack(this.name, this.color, {this.isMuted = false});

  bool get isMetronome => name == 'Metronome';
}

class SongSection {
  final String label;
  final Duration start;
  final Duration end;
  SongSection(this.label, this.start, this.end);
}

/// Owns the players and all mixer state. The UI only reads from it and calls
/// its methods, so there is a single place that decides what each player does.
class MixerController extends ChangeNotifier {
  static const List<String> noteNames = ['C', 'C#', 'D', 'D#', 'E', 'F', 'F#', 'G', 'G#', 'A', 'A#', 'B'];

  final CloudEngine _cloud = CloudEngine();

  final List<MixerTrack> tracks = [
    MixerTrack('Vocals', Colors.pinkAccent),
    MixerTrack('Drums', Colors.orangeAccent),
    MixerTrack('Bass', Colors.purpleAccent),
    MixerTrack('Piano', Colors.lightGreenAccent),
    MixerTrack('Guitar', Colors.yellowAccent),
    MixerTrack('Other', Colors.lightBlueAccent),
    MixerTrack('Metronome', Colors.limeAccent, isMuted: true),
  ];

  bool isProcessing = false;
  bool isLoaded = false;
  bool isPlaying = false;
  String status = 'Import a song to separate it into stems';
  String? error;

  int? rootIndex;
  String scaleType = '';
  List<dynamic> chords = const [];
  List<SongSection> sections = const [];
  SongSection? loopSection;

  double semitones = 0;
  double speed = 1.0;
  bool pitchSupported = true;

  String? _taskId;
  StreamSubscription<Duration>? _positionSub;
  StreamSubscription<ProcessingState>? _stateSub;
  Timer? _driftTimer;
  bool _disposed = false;

  List<MixerTrack> get loadedTracks => tracks.where((t) => t.isLoaded).toList();
  AudioPlayer? get master => loadedTracks.isEmpty ? null : loadedTracks.first.player;
  MixerTrack get metronome => tracks.last;

  String get keyLabel {
    if (rootIndex == null) return '';
    final i = ((rootIndex! + semitones.round()) % 12 + 12) % 12;
    return '${noteNames[i]} $scaleType'.trim();
  }

  String chordAt(Duration position) {
    final sec = position.inMilliseconds / 1000.0;
    String current = '';
    for (final c in chords) {
      if ((c['time'] as num) <= sec) {
        current = c['chord'] as String;
      } else {
        break;
      }
    }
    return current == 'N/A' ? '' : current;
  }

  void _set(VoidCallback change) {
    change();
    if (!_disposed) notifyListeners();
  }

  // ------------------------------------------------------------ processing

  Future<void> processFile(String inputPath) async {
    if (isProcessing) return;
    await _unload();
    _set(() {
      isProcessing = true;
      error = null;
      status = 'Uploading…';
    });

    try {
      final serverPath = await _cloud.upload(inputPath);

      _set(() => status = 'Separating stems… (this can take a few minutes)');
      final result = await _cloud.separate(serverPath);
      _taskId = result.taskId;

      var key = result.key;
      var chordList = result.chords;
      var structure = result.structure;
      if (key == null && chordList.isEmpty) {
        _set(() => status = 'Analyzing key and chords…');
        final legacy = await _cloud.legacyAnalysis(serverPath);
        key = legacy.key;
        chordList = legacy.chords;
        structure = legacy.structure;
      }
      _applyAnalysis(key, chordList, structure);

      await _loadStems(result.stems);
      _cloud.cleanup(result.taskId); // files are local now; free the server
      _taskId = null;

      _set(() {
        isLoaded = true;
        status = 'Ready';
      });
    } catch (e) {
      debugPrint('MixerController: $e');
      await _unload();
      _set(() {
        error = e is SocketException ? 'Network error: could not reach the server.' : e.toString();
        status = 'Something went wrong. Try again.';
      });
    } finally {
      _set(() => isProcessing = false);
    }
  }

  void _applyAnalysis(Map<String, dynamic>? key, List<dynamic> chordList, List<dynamic> structure) {
    rootIndex = key?['root_index'] as int?;
    final name = key?['key_name'] as String? ?? '';
    scaleType = name.contains(' ') ? name.substring(name.indexOf(' ') + 1) : '';
    chords = chordList;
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
  Future<void> _loadStems(Map<String, String> urls) async {
    final dir = Directory(p.join((await getTemporaryDirectory()).path, 'stems'));
    if (dir.existsSync()) dir.deleteSync(recursive: true);
    dir.createSync(recursive: true);

    final wanted = tracks.where((t) => urls[t.name.toLowerCase()] != null).toList();
    var done = 0;
    _set(() => status = 'Downloading stems… 0/${wanted.length}');

    await Future.wait(wanted.map((t) async {
      final url = urls[t.name.toLowerCase()]!;
      if (url.endsWith('.m3u8')) {
        await t.player.setUrl(url); // legacy HLS backend: stream it
      } else {
        t.localPath = await _cloud.download(url, dir, t.name.toLowerCase());
        await t.player.setFilePath(t.localPath!);
      }
      t.isLoaded = true;
      _set(() => status = 'Downloading stems… ${++done}/${wanted.length}');
    }));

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
    isLoaded = false;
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

  /// Players can slowly slide apart; pull any stragglers back to the master.
  void _correctDrift() {
    final m = master;
    if (m == null || !isPlaying) return;
    final ref = m.position;
    for (final t in loadedTracks.skip(1)) {
      if ((t.player.position - ref).inMilliseconds.abs() > 100) t.player.seek(ref);
    }
  }

  void setLoop(SongSection? section) {
    _set(() => loopSection = section);
    if (section != null) seek(section.start);
  }

  // ------------------------------------------------------------------ mixing

  void _applyVolumes() {
    final anySolo = tracks.any((t) => t.isSoloed && !t.isMetronome);
    for (final t in tracks) {
      final silencedBySolo = anySolo && !t.isSoloed && !t.isMetronome;
      t.player.setVolume(t.isMuted || silencedBySolo ? 0 : t.volume);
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

  void setSpeed(double v) {
    _set(() => speed = v);
    for (final t in loadedTracks) {
      t.player.setSpeed(v);
    }
  }

  void setSemitones(double v) {
    _set(() => semitones = v);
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
