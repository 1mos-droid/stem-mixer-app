import 'package:flutter/material.dart';

import 'mixer_screen.dart';
import 'theme.dart';

void main() => runApp(const StemApp());

class StemApp extends StatelessWidget {
  const StemApp({super.key});

  @override
  Widget build(BuildContext context) {
    return MaterialApp(
      title: 'Stem Studio',
      debugShowCheckedModeBanner: false,
      theme: buildTheme(),
      home: const MixerScreen(),
    );
  }
}
