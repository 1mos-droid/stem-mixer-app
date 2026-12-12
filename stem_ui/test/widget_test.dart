import 'package:flutter_test/flutter_test.dart';
import 'package:stem_ui/main.dart';

void main() {
  testWidgets('App starts on the import screen', (tester) async {
    await tester.pumpWidget(const StemApp());
    expect(find.text('Stem Studio'), findsOneWidget);
    expect(find.text('Import song'), findsOneWidget);
  });
  testWidgets('Explains server processing before opening the file picker', (
    tester,
  ) async {
    await tester.pumpWidget(const StemApp());
    await tester.tap(find.text('Import song'));
    await tester.pumpAndSettle();
    expect(find.text('Send audio for separation?'), findsOneWidget);
    expect(find.textContaining('removes the original'), findsOneWidget);
    await tester.tap(find.text('Cancel'));
    await tester.pumpAndSettle();
    expect(find.text('Import song'), findsOneWidget);
    expect(find.text('Choose audio'), findsNothing);
  });
}
