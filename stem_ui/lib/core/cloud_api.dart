import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:flutter/foundation.dart';
import 'package:http/http.dart' as http;
import 'package:path/path.dart' as p;

/// Everything the backend returns for one song.
class SeparationResult {
  final String taskId;

  /// Stem name (lower case, e.g. `vocals`, `metronome`) -> absolute URL.
  final Map<String, String> stems;
  final Map<String, dynamic>? key;
  final List<dynamic> chords;
  final List<dynamic> structure;

  SeparationResult({
    required this.taskId,
    required this.stems,
    this.key,
    this.chords = const [],
    this.structure = const [],
  });
}

class CloudException implements Exception {
  final String message;
  CloudException(this.message);
  @override
  String toString() => message;
}

/// Thin client for the Gradio backend in `cloud_backend/app.py`.
class CloudEngine {
  /// Set with `--dart-define=BACKEND_URL=http://host:7860` to skip discovery.
  static const String configuredUrl = String.fromEnvironment('BACKEND_URL');
  static const String fallbackUrl = 'https://1mos-droid-stem-engine-api.hf.space';
  static const List<String> localUrls = [
    'http://10.0.2.2:7860', // Android emulator -> host machine
    'http://127.0.0.1:7860', // desktop / iOS simulator
    'http://192.168.100.9:7860', // LAN dev box
  ];

  final http.Client _client = http.Client();
  String? _baseUrl;

  String get baseUrl => _baseUrl ?? fallbackUrl;

  /// Picks a backend once per app run. Local servers are probed in parallel,
  /// so discovery costs at most ~1.5 s instead of several sequential timeouts.
  Future<String> _resolveBaseUrl() async {
    if (_baseUrl != null) return _baseUrl!;
    if (configuredUrl.isNotEmpty) return _baseUrl = configuredUrl;

    final probes = localUrls.map((url) async {
      try {
        final r = await _client.get(Uri.parse(url)).timeout(const Duration(milliseconds: 1500));
        return r.statusCode == 200 ? url : null;
      } catch (_) {
        return null;
      }
    });
    final found = (await Future.wait(probes)).whereType<String>();
    _baseUrl = found.isNotEmpty ? found.first : fallbackUrl;
    debugPrint('CloudEngine: using $_baseUrl');
    return _baseUrl!;
  }

  /// Turns whatever the server returned into a URL on the server we talk to.
  /// Older backends returned absolute URLs with a hard-coded LAN IP; those are
  /// re-based onto the current server so they work anywhere.
  String _absolute(String url) {
    final i = url.indexOf('/stream/');
    if (i >= 0) return '$baseUrl${url.substring(i)}';
    if (url.startsWith('http')) return url;
    return '$baseUrl${url.startsWith('/') ? '' : '/'}$url';
  }

  Future<String> upload(String filePath) async {
    final base = await _resolveBaseUrl();
    final req = http.MultipartRequest('POST', Uri.parse('$base/gradio_api/upload'))
      ..files.add(await http.MultipartFile.fromPath('files', filePath));
    final res = await http.Response.fromStream(await _client.send(req))
        .timeout(const Duration(minutes: 5));
    if (res.statusCode != 200) {
      throw CloudException('Upload failed (HTTP ${res.statusCode})');
    }
    return (jsonDecode(res.body) as List).first as String;
  }

  /// Calls a Gradio endpoint that takes one audio file and returns its outputs.
  Future<List<dynamic>> _call(String api, String serverPath,
      {Duration timeout = const Duration(minutes: 20)}) async {
    final base = await _resolveBaseUrl();
    final callUrl = '$base/gradio_api/call/$api';
    final start = await _client.post(
      Uri.parse(callUrl),
      headers: {'Content-Type': 'application/json'},
      body: jsonEncode({
        'data': [
          {'path': serverPath, 'meta': {'_type': 'gradio.FileData'}}
        ]
      }),
    );
    if (start.statusCode != 200) {
      throw CloudException('$api: request failed (HTTP ${start.statusCode})');
    }
    final eventId = jsonDecode(start.body)['event_id'];

    final res = await _client.send(http.Request('GET', Uri.parse('$callUrl/$eventId')));
    if (res.statusCode != 200) {
      throw CloudException('$api: stream failed (HTTP ${res.statusCode})');
    }

    String event = '';
    final lines = res.stream.transform(utf8.decoder).transform(const LineSplitter());
    await for (final line in lines.timeout(timeout)) {
      if (line.startsWith('event:')) {
        event = line.substring(6).trim();
      } else if (line.startsWith('data:')) {
        final payload = line.substring(5).trim();
        if (event == 'error') {
          throw CloudException('$api: server error ${payload == 'null' ? '' : payload}'.trim());
        }
        if (event == 'complete') {
          final data = jsonDecode(payload);
          if (data is List) return data;
          throw CloudException('$api: unexpected response');
        }
      }
    }
    throw CloudException('$api: connection closed before a result arrived');
  }

  Future<SeparationResult> separate(String serverPath) async {
    final out = await _call('separate_audio', serverPath);
    final data = out.isNotEmpty && out.first is Map ? Map<String, dynamic>.from(out.first) : null;
    if (data == null) throw CloudException('Separation returned no data');
    if (data['error'] != null) throw CloudException(data['error'].toString());

    final raw = (data['streams'] ?? data['stems'] ?? {}) as Map;
    final stems = <String, String>{
      for (final e in raw.entries)
        if (e.value is String) e.key.toString().toLowerCase(): _absolute(e.value as String),
    };
    if (stems.isEmpty) throw CloudException('Separation returned no stems');

    return SeparationResult(
      taskId: data['task_id']?.toString() ?? '',
      stems: stems,
      key: data['key'] is Map ? Map<String, dynamic>.from(data['key']) : null,
      chords: data['chords'] is List ? data['chords'] : const [],
      structure: data['structure'] is List ? data['structure'] : const [],
    );
  }

  /// Analysis for backends that predate the combined `separate_audio` result.
  Future<({Map<String, dynamic>? key, List<dynamic> chords, List<dynamic> structure})>
      legacyAnalysis(String serverPath) async {
    Future<List<dynamic>> safe(String api) =>
        _call(api, serverPath, timeout: const Duration(minutes: 5)).catchError((_) => <dynamic>[]);
    final r = await Future.wait([
      safe('detect_key'),
      safe('extract_chords'),
      safe('analyze_advanced_metrics'),
    ]);
    final key = r[0].isNotEmpty && r[0].first is Map ? Map<String, dynamic>.from(r[0].first) : null;
    final chords = r[1].isNotEmpty && r[1].first is List ? r[1].first as List : const [];
    final metrics = r[2].isNotEmpty && r[2].first is Map ? r[2].first as Map : const {};
    return (
      key: key?['key_name'] != null ? key : null,
      chords: chords,
      structure: metrics['structure'] is List ? metrics['structure'] as List : const [],
    );
  }

  /// Downloads a stem to [dir] and returns the local path.
  Future<String> download(String url, Directory dir, String name) async {
    final uri = Uri.parse(url);
    var ext = p.extension(uri.path);
    if (ext.isEmpty) ext = '.mp3';
    final file = File(p.join(dir.path, '$name$ext'));
    final res = await _client.send(http.Request('GET', uri));
    if (res.statusCode != 200) {
      throw CloudException('Download of $name failed (HTTP ${res.statusCode})');
    }
    final sink = file.openWrite();
    try {
      await res.stream.pipe(sink).timeout(const Duration(minutes: 5));
    } catch (_) {
      await sink.close();
      rethrow;
    }
    return file.path;
  }

  /// Best-effort removal of the server-side files for [taskId].
  void cleanup(String taskId) {
    if (taskId.isEmpty) return;
    _client.delete(Uri.parse('$baseUrl/cleanup/$taskId')).ignore();
  }

  void close() => _client.close();
}
