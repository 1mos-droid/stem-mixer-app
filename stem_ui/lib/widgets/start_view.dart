import 'dart:async';

import 'package:flutter/material.dart';

import '../core/mixer_controller.dart';
import '../core/music.dart';
import '../theme.dart';

/// Everything shown before a song is ready: the welcome screen, progress while
/// the server works, and errors.
class StartView extends StatelessWidget {
  final MixerController controller;
  final VoidCallback onImport;

  const StartView({super.key, required this.controller, required this.onImport});

  @override
  Widget build(BuildContext context) {
    final Widget child;
    if (controller.isProcessing) {
      child = _Progress(controller: controller);
    } else if (controller.stage == Stage.failed) {
      child = _Failed(controller: controller, onImport: onImport);
    } else {
      child = _Welcome(onImport: onImport);
    }
    return Center(
      child: SingleChildScrollView(
        padding: const EdgeInsets.all(24),
        child: ConstrainedBox(constraints: const BoxConstraints(maxWidth: 420), child: child),
      ),
    );
  }
}

class _Welcome extends StatelessWidget {
  final VoidCallback onImport;
  const _Welcome({required this.onImport});

  @override
  Widget build(BuildContext context) {
    final text = Theme.of(context).textTheme;
    return Column(
      mainAxisSize: MainAxisSize.min,
      children: [
        Container(
          width: 96,
          height: 96,
          decoration: BoxDecoration(
            color: AppColors.accent.withValues(alpha: 0.12),
            shape: BoxShape.circle,
          ),
          child: const Icon(Icons.multitrack_audio_rounded, size: 48, color: AppColors.accent),
        ),
        const SizedBox(height: 24),
        Text('Split any song into stems', style: text.headlineSmall, textAlign: TextAlign.center),
        const SizedBox(height: 8),
        Text(
          'Vocals, drums, bass, piano, guitar and the rest, each on its own fader. '
          'You also get the key, live chords, song sections and a click track.',
          style: text.bodyMedium?.copyWith(color: AppColors.muted),
          textAlign: TextAlign.center,
        ),
        const SizedBox(height: 32),
        FilledButton.icon(
          onPressed: onImport,
          style: FilledButton.styleFrom(minimumSize: const Size(220, 52)),
          icon: const Icon(Icons.library_music_rounded),
          label: const Text('Choose a song'),
        ),
        const SizedBox(height: 12),
        Text('MP3, WAV, M4A, FLAC…', style: text.labelSmall),
      ],
    );
  }
}

class _Progress extends StatefulWidget {
  final MixerController controller;
  const _Progress({required this.controller});

  @override
  State<_Progress> createState() => _ProgressState();
}

class _ProgressState extends State<_Progress> {
  final Stopwatch _watch = Stopwatch()..start();
  late final Timer _tick;

  @override
  void initState() {
    super.initState();
    _tick = Timer.periodic(const Duration(seconds: 1), (_) => setState(() {}));
  }

  @override
  void dispose() {
    _tick.cancel();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final c = widget.controller;
    final text = Theme.of(context).textTheme;
    final steps = [
      (Stage.uploading, 'Uploading', null),
      (Stage.separating, 'Separating & analyzing', 'Usually 1–5 minutes'),
      (Stage.downloading, 'Downloading stems', null),
    ];
    final current = steps.indexWhere((s) => s.$1 == c.stage);

    return Card(
      child: Padding(
        padding: const EdgeInsets.all(20),
        child: Column(
          mainAxisSize: MainAxisSize.min,
          crossAxisAlignment: CrossAxisAlignment.start,
          children: [
            Text(c.songName ?? 'Your song', style: text.titleMedium, maxLines: 1, overflow: TextOverflow.ellipsis),
            Text('${formatDuration(_watch.elapsed)} elapsed', style: text.labelSmall),
            const SizedBox(height: 20),
            for (var i = 0; i < steps.length; i++)
              _Step(
                label: steps[i].$2,
                hint: steps[i].$3,
                state: i < current ? _StepState.done : (i == current ? _StepState.active : _StepState.pending),
                progress: steps[i].$1 == Stage.downloading ? c.downloadProgress : null,
              ),
            const SizedBox(height: 8),
            Align(
              alignment: Alignment.centerRight,
              child: TextButton(onPressed: c.cancel, child: const Text('Cancel')),
            ),
          ],
        ),
      ),
    );
  }
}

enum _StepState { pending, active, done }

class _Step extends StatelessWidget {
  final String label;
  final String? hint;
  final _StepState state;
  final double? progress;

  const _Step({required this.label, required this.state, this.hint, this.progress});

  @override
  Widget build(BuildContext context) {
    final text = Theme.of(context).textTheme;
    final Widget icon = switch (state) {
      _StepState.done => const Icon(Icons.check_circle_rounded, color: AppColors.accent, size: 22),
      _StepState.active => const SizedBox(
          width: 22,
          height: 22,
          child: Padding(padding: EdgeInsets.all(2), child: CircularProgressIndicator(strokeWidth: 2.5)),
        ),
      _StepState.pending => const Icon(Icons.circle_outlined, color: AppColors.outline, size: 22),
    };
    return Padding(
      padding: const EdgeInsets.only(bottom: 14),
      child: Row(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          icon,
          const SizedBox(width: 14),
          Expanded(
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Text(
                  label,
                  style: text.bodyLarge?.copyWith(
                    color: state == _StepState.pending ? AppColors.muted : null,
                    fontWeight: state == _StepState.active ? FontWeight.w600 : null,
                  ),
                ),
                if (state == _StepState.active && hint != null) Text(hint!, style: text.labelSmall),
                if (state == _StepState.active && progress != null)
                  Padding(
                    padding: const EdgeInsets.only(top: 8),
                    child: LinearProgressIndicator(value: progress, borderRadius: BorderRadius.circular(4)),
                  ),
              ],
            ),
          ),
        ],
      ),
    );
  }
}

class _Failed extends StatelessWidget {
  final MixerController controller;
  final VoidCallback onImport;
  const _Failed({required this.controller, required this.onImport});

  @override
  Widget build(BuildContext context) {
    final text = Theme.of(context).textTheme;
    return Card(
      child: Padding(
        padding: const EdgeInsets.all(20),
        child: Column(
          mainAxisSize: MainAxisSize.min,
          crossAxisAlignment: CrossAxisAlignment.start,
          children: [
            const Row(children: [
              Icon(Icons.error_outline_rounded, color: AppColors.danger),
              SizedBox(width: 10),
              Text("Couldn't process that song", style: TextStyle(fontSize: 16, fontWeight: FontWeight.w600)),
            ]),
            const SizedBox(height: 12),
            Text(controller.error ?? 'Unknown error', style: text.bodyMedium?.copyWith(color: AppColors.muted)),
            const SizedBox(height: 20),
            Align(
              alignment: Alignment.centerRight,
              child: Wrap(
              spacing: 12,
              runSpacing: 8,
              children: [
                OutlinedButton(onPressed: onImport, child: const Text('Choose another')),
                if (controller.canRetry)
                  FilledButton.icon(
                    onPressed: controller.retry,
                    icon: const Icon(Icons.refresh_rounded),
                    label: const Text('Try again'),
                  ),
              ],
              ),
            ),
          ],
        ),
      ),
    );
  }
}
