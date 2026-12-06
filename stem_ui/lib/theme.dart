import 'package:flutter/material.dart';

class AppColors {
  static const background = Color(0xFF0E1016);
  static const surface = Color(0xFF171A22);
  static const surfaceHigh = Color(0xFF20242F);
  static const outline = Color(0xFF2C313D);
  static const accent = Color(0xFF3EE6D3);
  static const muted = Color(0xFF8B92A3);
  static const danger = Color(0xFFFF6B6B);
  static const solo = Color(0xFFFFC94D);
}

ThemeData buildTheme() {
  final scheme = ColorScheme.fromSeed(
    seedColor: AppColors.accent,
    brightness: Brightness.dark,
  ).copyWith(
    primary: AppColors.accent,
    onPrimary: const Color(0xFF00201C),
    surface: AppColors.surface,
    surfaceContainerHighest: AppColors.surfaceHigh,
    outline: AppColors.outline,
    error: AppColors.danger,
  );

  return ThemeData(
    useMaterial3: true,
    colorScheme: scheme,
    scaffoldBackgroundColor: AppColors.background,
    appBarTheme: const AppBarTheme(
      backgroundColor: AppColors.background,
      surfaceTintColor: Colors.transparent,
      centerTitle: false,
    ),
    cardTheme: const CardThemeData(
      color: AppColors.surface,
      elevation: 0,
      margin: EdgeInsets.zero,
      shape: RoundedRectangleBorder(
        borderRadius: BorderRadius.all(Radius.circular(16)),
        side: BorderSide(color: AppColors.outline),
      ),
    ),
    sliderTheme: const SliderThemeData(
      trackHeight: 4,
      inactiveTrackColor: AppColors.outline,
      overlayShape: RoundSliderOverlayShape(overlayRadius: 18),
      thumbShape: RoundSliderThumbShape(enabledThumbRadius: 8),
      showValueIndicator: ShowValueIndicator.never,
    ),
    snackBarTheme: const SnackBarThemeData(behavior: SnackBarBehavior.floating),
    textTheme: const TextTheme(
      labelSmall: TextStyle(color: AppColors.muted, letterSpacing: 0.8, fontWeight: FontWeight.w600),
    ),
  );
}
