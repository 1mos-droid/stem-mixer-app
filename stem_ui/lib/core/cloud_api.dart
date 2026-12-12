import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:http/http.dart' as http;
import 'package:path/path.dart' as p;

class SeparationResult {
  final String taskId;
  final Map<String, Uri> stems;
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

class CloudEngine {
  static const configuredUrl = String.fromEnvironment('BACKEND_URL');
  static const defaultUrl = 'https://1mos-droid-stem-engine-api.hf.space';
  static const _uploadLimit = 80 * 1024 * 1024;
  static const _stemNames = [
    'vocals',
    'drums',
    'bass',
    'piano',
    'guitar',
    'other',
    'metronome',
  ];
  static final _idPattern = RegExp(r'^[a-f0-9]{32}$');

  final http.Client _client;
  final Uri _base;

  CloudEngine({http.Client? client, Uri? base})
    : _client = client ?? http.Client(),
      _base =
          base ?? Uri.parse(configuredUrl.isEmpty ? defaultUrl : configuredUrl);

  static String get processingHost =>
      Uri.parse(configuredUrl.isEmpty ? defaultUrl : configuredUrl).authority;

  Uri _url(String path) => _base.resolve(path);

  Future<void> checkReady() async {
    // Refuse to upload to an older server that lacks the managed-upload API.
    final request = http.Request('GET', _url('/health'))
      ..followRedirects = false;
    final response = await _client
        .send(request)
        .then(http.Response.fromStream)
        .timeout(const Duration(seconds: 15));
    if (response.statusCode == 200) {
      try {
        final data = jsonDecode(response.body);
        if (data is Map &&
            data['service'] == 'Stem Studio' &&
            data['api_version'] == 1) {
          return;
        }
      } on FormatException {
        // Not the processing API, even if it served an HTML page successfully.
      }
    }
    throw CloudException(
      'This server does not support automatic upload cleanup yet. Update the Stem Studio server or try again later.',
    );
  }

  Future<SeparationResult> separate(String filePath) async {
    await checkReady();
    final file = File(filePath);
    final length = await file.length();
    if (length == 0 || length > _uploadLimit) {
      throw CloudException('Choose a non-empty audio file under 80 MB.');
    }
    final req = http.StreamedRequest('POST', _url('/api/v1/separations'))
      ..followRedirects = false
      ..headers['Content-Type'] = 'application/octet-stream'
      ..contentLength = length;
    final transfer = () async {
      try {
        await req.sink.addStream(file.openRead());
      } finally {
        await req.sink.close();
      }
    }();
    final responses = await Future.wait<Object?>([
      _client.send(req).then(http.Response.fromStream),
      transfer,
    ]).timeout(const Duration(minutes: 18));
    final res = responses.first as http.Response;
    Object? decoded;
    try {
      decoded = jsonDecode(res.body);
    } on FormatException {
      throw CloudException(
        'The server returned an unreadable response (HTTP ${res.statusCode}).',
      );
    }
    if (res.statusCode != 200 || decoded is! Map) {
      final detail = decoded is Map ? decoded['detail'] : null;
      throw CloudException(
        detail is String
            ? detail
            : 'Separation failed (HTTP ${res.statusCode}).',
      );
    }
    final taskId = decoded['task_id'];
    final raw = decoded['streams'];
    if (taskId is! String || !_idPattern.hasMatch(taskId) || raw is! Map) {
      throw CloudException('The server returned an invalid result.');
    }
    try {
      final stems = <String, Uri>{};
      for (final name in _stemNames) {
        final expected = '/stream/$taskId/$name.mp3';
        if (raw[name] == expected) stems[name] = _url(expected);
      }
      if (_stemNames.take(6).any((name) => !stems.containsKey(name))) {
        throw CloudException('The server did not return all six stems.');
      }
      return SeparationResult(
        taskId: taskId,
        stems: stems,
        key: decoded['key'] is Map
            ? Map<String, dynamic>.from(decoded['key'])
            : null,
        chords: decoded['chords'] is List ? decoded['chords'] : const [],
        structure: decoded['structure'] is List
            ? decoded['structure']
            : const [],
      );
    } catch (_) {
      await cleanup(taskId);
      rethrow;
    }
  }

  Future<String> download(Uri url, Directory dir, String name) async {
    final file = File(p.join(dir.path, '$name.mp3'));
    final partial = File('${file.path}.part');
    final req = http.Request('GET', url)..followRedirects = false;
    final res = await _client.send(req).timeout(const Duration(seconds: 30));
    if (res.statusCode != 200) {
      throw CloudException(
        'Download of $name failed (HTTP ${res.statusCode}).',
      );
    }
    try {
      await res.stream
          .timeout(const Duration(seconds: 30))
          .pipe(partial.openWrite());
      if (await partial.length() == 0) {
        throw CloudException('The server returned an empty $name stem.');
      }
      await partial.rename(file.path);
      return file.path;
    } catch (_) {
      if (await partial.exists()) await partial.delete();
      rethrow;
    }
  }

  Future<void> cleanup(String taskId) async {
    if (!_idPattern.hasMatch(taskId)) return;
    try {
      final req = http.Request('DELETE', _url('/cleanup/$taskId'))
        ..followRedirects = false;
      await _client
          .send(req)
          .then(http.Response.fromStream)
          .timeout(const Duration(seconds: 10));
    } catch (_) {
      // A periodic server sweeper removes any leftovers.
    }
  }

  void close() => _client.close();
}
