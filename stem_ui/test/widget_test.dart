import 'package:flutter_test/flutter_test.dart';
import 'package:stem_ui/main.dart';

void main() {
  testWidgets('App starts on the import screen', (tester) async {
    await tester.pumpWidget(const StemApp());
    expect(find.text('Stem Studio'), findsOneWidget);
    expect(find.text('Import song'), findsOneWidget);
  });
}
