import 'package:flutter/material.dart';

import '../core/mixer_controller.dart';
import '../core/music.dart';
import '../theme.dart';

/// Key, chords, position and song sections. Only this card rebuilds on every
/// position tick; the rest of the screen rebuilds on controller changes.
class NowPlaying extends StatelessWidget {
  final MixerController controller;
  const NowPlaying({super.key, required this.controller});

  @override
  Widget build(BuildContext context) {
    final c = controller;
    return Card(
      child: Padding(
        padding: const EdgeInsets.fromLTRB(16, 14, 16, 12),
        child: StreamBuilder<Duration>(
          stream: c.positionStream,
          builder: (context, snap) {
            final pos = snap.data ?? Duration.zero;
            return Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                _Header(controller: c),
                const SizedBox(height: 8),
                _ChordLane(controller: c, position: pos),
                const SizedBox(height: 8),
                _SeekBar(controller: c, position: pos),
                if (c.sections.length > 1) ...[
                  const SizedBox(height: 6),
                  _SectionBar(controller: c, position: pos),
                ],
              ],
            );
          },
        ),
      ),
    );
  }
}

class _Header extends StatelessWidget {
  final MixerController controller;
  const _Header({required this.controller});

  @override
  Widget build(BuildContext context) {
    final c = controller;
    final st = c.semitones.round();
    return Row(
      children: [
        Text('NOW PLAYING', style: Theme.of(context).textTheme.labelSmall),
        const SizedBox(width: 12),
        Expanded(
          child: Align(
            alignment: Alignment.centerRight,
            child: c.keyLabel.isEmpty
                ? null
                : _Pill(
                    icon: Icons.key_rounded,
                    label: 'Key ${c.keyLabel}${st == 0 ? '' : ' (${st > 0 ? '+' : ''}$st)'}',
                  ),
          ),
        ),
      ],
    );
  }
}

class _Pill extends StatelessWidget {
  final IconData icon;
  final String label;
  const _Pill({required this.icon, required this.label});

  @override
  Widget build(BuildContext context) {
    return Container(
      padding: const EdgeInsets.symmetric(horizontal: 10, vertical: 4),
      decoration: BoxDecoration(
        color: AppColors.accent.withValues(alpha: 0.12),
        borderRadius: BorderRadius.circular(20),
      ),
      child: Row(mainAxisSize: MainAxisSize.min, children: [
        Icon(icon, size: 14, color: AppColors.accent),
        const SizedBox(width: 6),
        Flexible(
          child: Text(
            label,
            maxLines: 1,
            overflow: TextOverflow.ellipsis,
            style: const TextStyle(color: AppColors.accent, fontSize: 12, fontWeight: FontWeight.w600),
          ),
        ),
      ]),
    );
  }
}

class _ChordLane extends StatelessWidget {
  final MixerController controller;
  final Duration position;
  const _ChordLane({required this.controller, required this.position});

  @override
  Widget build(BuildContext context) {
    final c = controller;
    if (c.chords.isEmpty) {
      return const SizedBox(
        height: 72,
        child: Center(child: Text('No chord data for this song', style: TextStyle(color: AppColors.muted))),
      );
    }

    // Skip "no chord" entries when looking for the neighbours.
    int step(int from, int dir) {
      var i = from + dir;
      while (i >= 0 && i < c.chords.length && c.chordSymbol(i).isEmpty) {
        i += dir;
      }
      return i;
    }

    final i = c.chordIndexAt(position);
    final prev = step(i, -1), next = step(i, 1);
    final current = c.chordSymbol(i);
    final untilNext = next < c.chords.length ? c.chords[next].time - position : null;

    return SizedBox(
      height: 72,
      child: Row(
        crossAxisAlignment: CrossAxisAlignment.center,
        children: [
          Expanded(child: _side(c.chordSymbol(prev), TextAlign.left)),
          AnimatedSwitcher(
            duration: const Duration(milliseconds: 150),
            child: Text(
              current.isEmpty ? '–' : current,
              key: ValueKey('$i$current'),
              style: const TextStyle(fontSize: 48, fontWeight: FontWeight.w700, height: 1),
            ),
          ),
          Expanded(
            child: Column(
              mainAxisAlignment: MainAxisAlignment.center,
              crossAxisAlignment: CrossAxisAlignment.end,
              children: [
                _side(c.chordSymbol(next), TextAlign.right),
                if (untilNext != null && untilNext.inMilliseconds < 4000)
                  _Countdown(fraction: 1 - untilNext.inMilliseconds / 4000),
              ],
            ),
          ),
        ],
      ),
    );
  }

  Widget _side(String chord, TextAlign align) => Text(
        chord,
        textAlign: align,
        style: const TextStyle(fontSize: 22, color: AppColors.muted, fontWeight: FontWeight.w600),
      );
}

/// A small bar that fills up as the next chord approaches.
class _Countdown extends StatelessWidget {
  final double fraction;
  const _Countdown({required this.fraction});

  @override
  Widget build(BuildContext context) {
    return Padding(
      padding: const EdgeInsets.only(top: 6),
      child: SizedBox(
        width: 36,
        child: LinearProgressIndicator(
          value: fraction.clamp(0, 1),
          minHeight: 3,
          borderRadius: BorderRadius.circular(2),
          backgroundColor: AppColors.outline,
        ),
      ),
    );
  }
}

class _SeekBar extends StatelessWidget {
  final MixerController controller;
  final Duration position;
  const _SeekBar({required this.controller, required this.position});

  @override
  Widget build(BuildContext context) {
    final dur = controller.duration;
    final max = dur.inMilliseconds.toDouble().clamp(1.0, double.infinity);
    const small = TextStyle(fontSize: 12, color: AppColors.muted, fontFeatures: [FontFeature.tabularFigures()]);
    return Column(children: [
      SliderTheme(
        data: SliderTheme.of(context).copyWith(
          overlayShape: SliderComponentShape.noOverlay,
          thumbShape: const RoundSliderThumbShape(enabledThumbRadius: 7),
        ),
        child: Slider(
          value: position.inMilliseconds.toDouble().clamp(0, max),
          max: max,
          onChanged: (v) => controller.seek(Duration(milliseconds: v.round())),
          semanticFormatterCallback: (v) => formatDuration(Duration(milliseconds: v.round())),
        ),
      ),
      const SizedBox(height: 6),
      Row(children: [
        Text(formatDuration(position), style: small),
        const Spacer(),
        Text(formatDuration(dur), style: small),
      ]),
    ]);
  }
}

class _SectionBar extends StatelessWidget {
  final MixerController controller;
  final Duration position;
  const _SectionBar({required this.controller, required this.position});

  @override
  Widget build(BuildContext context) {
    final c = controller;
    return Column(
      crossAxisAlignment: CrossAxisAlignment.start,
      children: [
        SizedBox(
          height: 32,
          child: Row(children: [
            for (var i = 0; i < c.sections.length; i++)
              Expanded(
                flex: (c.sections[i].end - c.sections[i].start).inMilliseconds.clamp(1, 1 << 30),
                child: _segment(c, i),
              ),
          ]),
        ),
        const SizedBox(height: 4),
        Text(
          c.loopSection == null ? 'Tap a section to loop it' : 'Looping ${c.loopSection!.label} · tap again to stop',
          style: Theme.of(context).textTheme.labelSmall,
        ),
      ],
    );
  }

  Widget _segment(MixerController c, int i) {
    final s = c.sections[i];
    final looping = c.loopSection == s;
    final playing = position >= s.start && position < s.end;
    return Semantics(
      button: true,
      label: '${s.label}, ${formatDuration(s.start)} to ${formatDuration(s.end)}',
      selected: looping,
      child: GestureDetector(
        onTap: () => c.toggleLoop(s),
        child: Container(
          margin: const EdgeInsets.symmetric(horizontal: 1.5),
          alignment: Alignment.center,
          decoration: BoxDecoration(
            color: looping
                ? AppColors.accent.withValues(alpha: 0.35)
                : (playing ? AppColors.surfaceHigh : AppColors.background),
            borderRadius: BorderRadius.circular(6),
            border: Border.all(color: looping ? AppColors.accent : AppColors.outline),
          ),
          child: Text(
            '${i + 1}',
            style: TextStyle(
              fontSize: 12,
              fontWeight: FontWeight.w600,
              color: looping || playing ? Colors.white : AppColors.muted,
            ),
          ),
        ),
      ),
    );
  }
}
