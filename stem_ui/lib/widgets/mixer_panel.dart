import 'package:flutter/material.dart';

import '../core/mixer_controller.dart';
import '../theme.dart';

class MixerPanel extends StatelessWidget {
  final MixerController controller;
  const MixerPanel({super.key, required this.controller});

  @override
  Widget build(BuildContext context) {
    final c = controller;
    return Card(
      child: Padding(
        padding: const EdgeInsets.fromLTRB(16, 6, 8, 8),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: [
            Row(children: [
              Text('MIXER', style: Theme.of(context).textTheme.labelSmall),
              const Spacer(),
              TextButton.icon(
                onPressed: c.resetMix,
                icon: const Icon(Icons.restart_alt_rounded, size: 18),
                label: const Text('Reset'),
              ),
            ]),
            for (final t in c.stems) ChannelRow(controller: c, track: t),
            Padding(
              padding: const EdgeInsets.only(top: 4, right: 8),
              child: Text('Long-press S to hear only that stem', style: Theme.of(context).textTheme.labelSmall),
            ),
          ],
        ),
      ),
    );
  }
}

class ChannelRow extends StatelessWidget {
  final MixerController controller;
  final MixerTrack track;
  const ChannelRow({super.key, required this.controller, required this.track});

  @override
  Widget build(BuildContext context) {
    final c = controller;
    final t = track;
    final audible = c.isAudible(t);
    final color = audible ? t.color : t.color.withValues(alpha: 0.35);

    return SizedBox(
      height: 52,
      child: Row(children: [
        Container(
          width: 4,
          height: 28,
          decoration: BoxDecoration(color: color, borderRadius: BorderRadius.circular(2)),
        ),
        const SizedBox(width: 10),
        Icon(t.icon, size: 18, color: color),
        const SizedBox(width: 8),
        SizedBox(
          width: 58,
          child: Text(
            t.name,
            style: TextStyle(fontWeight: FontWeight.w600, color: audible ? null : AppColors.muted),
          ),
        ),
        Expanded(
          child: SliderTheme(
            data: SliderTheme.of(context).copyWith(
              activeTrackColor: color,
              thumbColor: audible ? t.color : AppColors.muted,
            ),
            child: Slider(
              value: t.volume,
              onChanged: (v) => c.setVolume(t, v),
              semanticFormatterCallback: (v) => '${t.name} volume ${(v * 100).round()} percent',
            ),
          ),
        ),
        SizedBox(
          width: 34,
          child: Text(
            '${(t.volume * 100).round()}',
            textAlign: TextAlign.right,
            style: const TextStyle(fontSize: 12, color: AppColors.muted, fontFeatures: [FontFeature.tabularFigures()]),
          ),
        ),
        const SizedBox(width: 6),
        ToggleChip(
          label: 'M',
          tooltip: t.isMuted ? 'Unmute ${t.name}' : 'Mute ${t.name}',
          active: t.isMuted,
          color: AppColors.danger,
          onTap: () => c.toggleMute(t),
        ),
        ToggleChip(
          label: 'S',
          tooltip: t.isSoloed ? 'Unsolo ${t.name}' : 'Solo ${t.name}',
          active: t.isSoloed,
          color: AppColors.solo,
          onTap: () => c.toggleSolo(t),
          onLongPress: () => c.soloOnly(t),
        ),
      ]),
    );
  }
}

/// Compact square toggle with a 44px touch target.
class ToggleChip extends StatelessWidget {
  final String label;
  final String tooltip;
  final bool active;
  final Color color;
  final VoidCallback onTap;
  final VoidCallback? onLongPress;

  const ToggleChip({
    super.key,
    required this.label,
    required this.tooltip,
    required this.active,
    required this.color,
    required this.onTap,
    this.onLongPress,
  });

  @override
  Widget build(BuildContext context) {
    return Tooltip(
      message: tooltip,
      child: Semantics(
        button: true,
        toggled: active,
        label: tooltip,
        excludeSemantics: true,
        child: InkResponse(
          onTap: onTap,
          onLongPress: onLongPress,
          radius: 22,
          child: SizedBox(
            width: 44,
            height: 44,
            child: Center(
              child: AnimatedContainer(
                duration: const Duration(milliseconds: 120),
                width: 30,
                height: 30,
                alignment: Alignment.center,
                decoration: BoxDecoration(
                  color: active ? color : Colors.transparent,
                  borderRadius: BorderRadius.circular(8),
                  border: Border.all(color: active ? color : AppColors.outline),
                ),
                child: Text(
                  label,
                  style: TextStyle(
                    fontWeight: FontWeight.w700,
                    fontSize: 13,
                    color: active ? AppColors.background : AppColors.muted,
                  ),
                ),
              ),
            ),
          ),
        ),
      ),
    );
  }
}

/// Transpose and tempo as +/- steppers: precise, and easy to hit on a phone.
class AdjustPanel extends StatelessWidget {
  final MixerController controller;
  const AdjustPanel({super.key, required this.controller});

  @override
  Widget build(BuildContext context) {
    final c = controller;
    final st = c.semitones.round();
    return Row(children: [
      Expanded(
        child: _Stepper(
          label: 'TRANSPOSE',
          value: c.pitchSupported ? '${st > 0 ? '+' : ''}$st' : '—',
          unit: c.pitchSupported ? 'semitones' : 'not on this device',
          isDefault: st == 0,
          onMinus: c.pitchSupported && st > -12 ? () => c.setSemitones(c.semitones - 1) : null,
          onPlus: c.pitchSupported && st < 12 ? () => c.setSemitones(c.semitones + 1) : null,
          onReset: () => c.setSemitones(0),
        ),
      ),
      const SizedBox(width: 12),
      Expanded(
        child: _Stepper(
          label: 'TEMPO',
          value: '${(c.speed * 100).round()}%',
          unit: 'speed',
          isDefault: c.speed == 1.0,
          onMinus: c.speed > 0.5 ? () => c.setSpeed(c.speed - 0.05) : null,
          onPlus: c.speed < 1.5 ? () => c.setSpeed(c.speed + 0.05) : null,
          onReset: () => c.setSpeed(1.0),
        ),
      ),
    ]);
  }
}

class _Stepper extends StatelessWidget {
  final String label;
  final String value;
  final String unit;
  final bool isDefault;
  final VoidCallback? onMinus;
  final VoidCallback? onPlus;
  final VoidCallback onReset;

  const _Stepper({
    required this.label,
    required this.value,
    required this.unit,
    required this.isDefault,
    required this.onMinus,
    required this.onPlus,
    required this.onReset,
  });

  @override
  Widget build(BuildContext context) {
    final text = Theme.of(context).textTheme;
    return Card(
      child: Padding(
        padding: const EdgeInsets.fromLTRB(12, 10, 4, 6),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: [
            Row(children: [
              Text(label, style: text.labelSmall),
              const Spacer(),
              // Keep the row height stable whether or not reset is shown.
              SizedBox(
                height: 24,
                child: isDefault
                    ? null
                    : InkWell(
                        onTap: onReset,
                        borderRadius: BorderRadius.circular(12),
                        child: const Padding(
                          padding: EdgeInsets.symmetric(horizontal: 8),
                          child: Center(
                            child: Text('Reset', style: TextStyle(fontSize: 12, color: AppColors.accent)),
                          ),
                        ),
                      ),
              ),
            ]),
            Row(children: [
              IconButton(
                onPressed: onMinus,
                tooltip: 'Decrease ${label.toLowerCase()}',
                icon: const Icon(Icons.remove_rounded),
              ),
              Expanded(
                child: Column(children: [
                  Text(value, style: const TextStyle(fontSize: 22, fontWeight: FontWeight.w700)),
                  Text(unit, style: text.labelSmall, maxLines: 1, overflow: TextOverflow.ellipsis),
                ]),
              ),
              IconButton(
                onPressed: onPlus,
                tooltip: 'Increase ${label.toLowerCase()}',
                icon: const Icon(Icons.add_rounded),
              ),
            ]),
          ],
        ),
      ),
    );
  }
}
