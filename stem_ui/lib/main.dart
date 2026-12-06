import 'package:flutter/material.dart';

import 'mixer_screen.dart';

void main() => runApp(const StemApp());

class StemApp extends StatelessWidget {
  const StemApp({super.key});

  @override
  Widget build(BuildContext context) {
    return MaterialApp(
      title: 'Stem Studio',
      debugShowCheckedModeBanner: false,
      theme: ThemeData(
        colorScheme: ColorScheme.fromSeed(seedColor: const Color(0xFF00E5FF), brightness: Brightness.dark),
        useMaterial3: true,
      ),
      home: const MixerScreen(),
    );
  }
}
