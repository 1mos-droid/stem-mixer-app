import 'dart:convert';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:http/http.dart' as http;
import 'package:http/testing.dart';
import 'package:stem_ui/core/cloud_api.dart';

const id = '0123456789abcdef0123456789abcdef';
const names = ['vocals', 'drums', 'bass', 'piano', 'guitar', 'other'];

void main() {
  final base = Uri.parse('https://example.test');
  late Directory temp;
  late File input;
  setUp(() async {
    temp = await Directory.systemTemp.createTemp();
    input = await File('${temp.path}/test.wav').writeAsString('fake audio');
  });
  tearDown(() async => temp.delete(recursive: true));

  test(
    'does not send audio to a server without the managed upload API',
    () async {
      final methods = <String>[];
      final client = MockClient((request) async {
        methods.add(request.method);
        return http.Response('<html>legacy server</html>', 200);
      });
      final cloud = CloudEngine(client: client, base: base);
      addTearDown(cloud.close);
      await expectLater(
        cloud.separate(input.path),
        throwsA(isA<CloudException>()),
      );
      expect(methods, ['GET']);
    },
  );

  test(
    'sends the exact audio bytes and resolves only the expected results',
    () async {
      final client = MockClient((request) async {
        if (request.url.path == '/health') {
          return http.Response(
            '{"service":"Stem Studio","api_version":1}',
            200,
          );
        }
        expect(request.url.path, '/api/v1/separations');
        expect(request.body, 'fake audio');
        expect(request.headers['content-type'], 'application/octet-stream');
        return http.Response(
          jsonEncode({
            'task_id': id,
            'streams': {for (final n in names) n: '/stream/$id/$n.mp3'},
          }),
          200,
        );
      });
      final cloud = CloudEngine(client: client, base: base);
      addTearDown(cloud.close);
      final results = await cloud.separate(input.path);
      expect(results.stems.length, 6);
      expect(results.stems['bass'], base.resolve('/stream/$id/bass.mp3'));
    },
  );

  test('rejects incomplete results and requests cleanup', () async {
    final calls = <String>[];
    final client = MockClient((request) async {
      calls.add('${request.method} ${request.url.path}');
      if (request.method == 'GET') {
        return http.Response('{"service":"Stem Studio","api_version":1}', 200);
      }
      if (request.method == 'DELETE') return http.Response('{}', 200);
      return http.Response(
        jsonEncode({
          'task_id': id,
          'streams': {'bass': 'https://not-this-server.test/bass.mp3'},
        }),
        200,
      );
    });
    final cloud = CloudEngine(client: client, base: base);
    addTearDown(cloud.close);
    await expectLater(
      cloud.separate(input.path),
      throwsA(isA<CloudException>()),
    );
    expect(calls, [
      'GET /health',
      'POST /api/v1/separations',
      'DELETE /cleanup/$id',
    ]);
  });
}
