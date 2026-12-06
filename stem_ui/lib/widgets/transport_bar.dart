import 'package:flutter/material.dart';

import '../core/mixer_controller.dart';
import '../theme.dart';

class TransportBar extends StatelessWidget {
  final MixerController controller;
  const TransportBar({super.key, required this.controller});

  @override
  Widget build(BuildContext context) {
    final c = controller;
    final metro = c.metronome;
    final clickOn = metro.isLoaded && !metro.isMuted;

    return Material(
      color: AppColors.surface,
      child: SafeArea(
        top: false,
        child: Container(
          decoration: const BoxDecoration(border: Border(top: BorderSide(color: AppColors.outline))),
          padding: const EdgeInsets.symmetric(vertical: 10, horizontal: 12),
          child: Row(
            mainAxisAlignment: MainAxisAlignment.spaceEvenly,
            children: [
              _LabeledIcon(
                icon: Icons.timer_rounded,
                label: 'Click',
                tooltip: clickOn ? 'Turn metronome off' : 'Turn metronome on',
                active: clickOn,
                onTap: metro.isLoaded ? () => c.toggleMute(metro) : null,
              ),
              IconButton(
                tooltip: 'Back 10 seconds',
                iconSize: 30,
                onPressed: () => c.skip(const Duration(seconds: -10)),
                icon: const Icon(Icons.replay_10_rounded),
              ),
              Tooltip(
                message: c.isPlaying ? 'Pause (Space)' : 'Play (Space)',
                child: SizedBox(
                  width: 64,
                  height: 64,
                  child: FilledButton(
                    onPressed: c.togglePlayback,
                    style: FilledButton.styleFrom(shape: const CircleBorder(), padding: EdgeInsets.zero),
                    child: Icon(c.isPlaying ? Icons.pause_rounded : Icons.play_arrow_rounded, size: 36),
                  ),
                ),
              ),
              IconButton(
                tooltip: 'Forward 10 seconds',
                iconSize: 30,
                onPressed: () => c.skip(const Duration(seconds: 10)),
                icon: const Icon(Icons.forward_10_rounded),
              ),
              _LabeledIcon(
                icon: Icons.repeat_rounded,
                label: 'Loop',
                tooltip: c.loopSection == null ? 'Pick a section above to loop' : 'Stop looping',
                active: c.loopSection != null,
                onTap: c.loopSection == null ? null : () => c.toggleLoop(null),
              ),
            ],
          ),
        ),
      ),
    );
  }
}

class _LabeledIcon extends StatelessWidget {
  final IconData icon;
  final String label;
  final String tooltip;
  final bool active;
  final VoidCallback? onTap;

  const _LabeledIcon({
    required this.icon,
    required this.label,
    required this.tooltip,
    required this.active,
    required this.onTap,
  });

  @override
  Widget build(BuildContext context) {
    final color = active ? AppColors.accent : AppColors.muted;
    return Tooltip(
      message: tooltip,
      child: Semantics(
        button: true,
        toggled: active,
        enabled: onTap != null,
        label: tooltip,
        excludeSemantics: true,
        child: InkWell(
          onTap: onTap,
          borderRadius: BorderRadius.circular(12),
          child: Padding(
            padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 6),
            child: Column(mainAxisSize: MainAxisSize.min, children: [
              Icon(icon, color: color),
              const SizedBox(height: 2),
              Text(label, style: TextStyle(fontSize: 11, color: color, fontWeight: FontWeight.w600)),
            ]),
          ),
        ),
      ),
    );
  }
}
