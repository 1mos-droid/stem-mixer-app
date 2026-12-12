import 'package:file_picker/file_picker.dart';
import 'package:flutter/material.dart';
import 'package:share_plus/share_plus.dart';

import 'core/cloud_api.dart';
import 'core/mixer_controller.dart';

const _accent = Color(0xFF00E5FF);

class MixerScreen extends StatefulWidget {
  const MixerScreen({super.key});

  @override
  State<MixerScreen> createState() => _MixerScreenState();
}

class _MixerScreenState extends State<MixerScreen> with WidgetsBindingObserver {
  final MixerController _c = MixerController();

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
    _c.addListener(_showErrors);
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    if (state == AppLifecycleState.paused) _c.pause();
  }

  String? _lastError;
  void _showErrors() {
    if (_c.error != null && _c.error != _lastError && mounted) {
      ScaffoldMessenger.of(context).showSnackBar(
        SnackBar(content: Text(_c.error!), backgroundColor: Colors.red.shade700),
      );
    }
    _lastError = _c.error;
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    _c.dispose();
    super.dispose();
  }

  Future<void> _import() async {
    final confirmed = await showDialog<bool>(
      context: context,
      builder: (dialog) => AlertDialog(
        title: const Text('Send audio for separation?'),
        content: Text(
          'The song you choose will be sent to ${CloudEngine.processingHost}. '
          'The processing server removes the original after the job finishes or fails. '
          'Your downloaded stems stay on this device unless you share them.',
        ),
        actions: [
          TextButton(onPressed: () => Navigator.pop(dialog, false), child: const Text('Cancel')),
          FilledButton(onPressed: () => Navigator.pop(dialog, true), child: const Text('Choose audio')),
        ],
      ),
    );
    if (confirmed != true || !mounted) return;
    final picked = await FilePicker.pickFiles(type: FileType.audio);
    final path = picked?.files.single.path;
    if (path != null && mounted) await _c.processFile(path);
  }

  Future<void> _export() async {
    final files = _c.loadedTracks
        .where((t) => t.localPath != null && !t.isMetronome)
        .map((t) => XFile(t.localPath!))
        .toList();
    if (files.isEmpty) return;
    await SharePlus.instance.share(ShareParams(files: files, text: 'Stems from Stem Studio'));
  }

  @override
  Widget build(BuildContext context) {
    return ListenableBuilder(
      listenable: _c,
      builder: (context, _) => Scaffold(
        appBar: AppBar(
          title: const Text('Stem Studio'),
          actions: [
            if (_c.isLoaded) ...[
              IconButton(tooltip: 'Share stems', onPressed: _export, icon: const Icon(Icons.ios_share)),
              IconButton(
                tooltip: 'Import another song',
                onPressed: _c.isProcessing ? null : _import,
                icon: const Icon(Icons.library_music_outlined),
              ),
            ],
          ],
        ),
        body: _c.isLoaded ? _mixer() : _start(),
        bottomNavigationBar: _c.isLoaded ? _transport() : null,
      ),
    );
  }

  // ------------------------------------------------------------ empty state

  Widget _start() {
    return Center(
      child: Padding(
        padding: const EdgeInsets.all(32),
        child: Column(
          mainAxisSize: MainAxisSize.min,
          children: [
            const Icon(Icons.multitrack_audio, size: 72, color: _accent),
            const SizedBox(height: 24),
            Text(_c.status, textAlign: TextAlign.center, style: const TextStyle(color: Colors.white70)),
            const SizedBox(height: 32),
            if (_c.isProcessing)
              const CircularProgressIndicator()
            else
              FilledButton.icon(
                onPressed: _import,
                icon: const Icon(Icons.upload_file),
                label: const Text('Import song'),
              ),
          ],
        ),
      ),
    );
  }

  // ------------------------------------------------------------------ mixer

  Widget _mixer() {
    final master = _c.master!;
    return ListView(
      padding: const EdgeInsets.symmetric(vertical: 12),
      children: [
        StreamBuilder<Duration>(
          stream: master.positionStream,
          builder: (context, snap) {
            final pos = snap.data ?? Duration.zero;
            final dur = master.duration ?? Duration.zero;
            return Column(children: [
              if (_c.keyLabel.isNotEmpty)
                Text('Key: ${_c.keyLabel}', style: const TextStyle(color: _accent, letterSpacing: 1)),
              Text(
                _c.chordAt(pos).isEmpty ? '—' : _c.chordAt(pos),
                style: const TextStyle(fontSize: 40, fontWeight: FontWeight.bold),
              ),
              Padding(
                padding: const EdgeInsets.symmetric(horizontal: 8),
                child: Row(children: [
                  Text(_fmt(pos), style: const TextStyle(fontSize: 12)),
                  Expanded(
                    child: Slider(
                      value: pos.inMilliseconds.clamp(0, dur.inMilliseconds).toDouble(),
                      max: dur.inMilliseconds.toDouble().clamp(1, double.infinity),
                      onChanged: (v) => _c.seek(Duration(milliseconds: v.round())),
                    ),
                  ),
                  Text(_fmt(dur), style: const TextStyle(fontSize: 12)),
                ]),
              ),
            ]);
          },
        ),
        if (_c.sections.isNotEmpty) _sections(),
        _labeledSlider(
          label: 'Transpose',
          value: _c.semitones,
          min: -12,
          max: 12,
          divisions: 24,
          display: _c.pitchSupported
              ? '${_c.semitones >= 0 ? '+' : ''}${_c.semitones.round()} st'
              : 'not supported here',
          onChanged: _c.pitchSupported ? _c.setSemitones : null,
        ),
        _labeledSlider(
          label: 'Tempo',
          value: _c.speed,
          min: 0.5,
          max: 1.5,
          divisions: 20,
          display: '${_c.speed.toStringAsFixed(2)}×',
          onChanged: _c.setSpeed,
        ),
        const SizedBox(height: 8),
        const Padding(
          padding: EdgeInsets.fromLTRB(16, 2, 16, 4),
          child: Text('Stems · swipe to see all tracks', style: TextStyle(color: Colors.white70)),
        ),
        SizedBox(
          height: 310,
          child: ListView(
            scrollDirection: Axis.horizontal,
            padding: const EdgeInsets.symmetric(horizontal: 8),
            children: [for (final t in _c.loadedTracks.where((t) => !t.isMetronome)) _channel(t)],
          ),
        ),
      ],
    );
  }

  Widget _sections() {
    return SizedBox(
      height: 48,
      child: ListView(
        scrollDirection: Axis.horizontal,
        padding: const EdgeInsets.symmetric(horizontal: 12),
        children: [
          Padding(
            padding: const EdgeInsets.only(right: 8),
            child: ChoiceChip(
              label: const Text('Full song'),
              selected: _c.loopSection == null,
              onSelected: (_) => _c.setLoop(null),
            ),
          ),
          for (final s in _c.sections)
            Padding(
              padding: const EdgeInsets.only(right: 8),
              child: ChoiceChip(
                label: Text(s.label),
                selected: _c.loopSection == s,
                onSelected: (_) => _c.setLoop(s),
              ),
            ),
        ],
      ),
    );
  }

  Widget _labeledSlider({
    required String label,
    required double value,
    required double min,
    required double max,
    required int divisions,
    required String display,
    required ValueChanged<double>? onChanged,
  }) {
    return Padding(
      padding: const EdgeInsets.fromLTRB(20, 8, 20, 0),
      child: Row(children: [
        SizedBox(width: 80, child: Text(label, style: const TextStyle(color: Colors.white70))),
        Expanded(
          child: Slider(value: value, min: min, max: max, divisions: divisions, onChanged: onChanged),
        ),
        SizedBox(width: 72, child: Text(display, textAlign: TextAlign.end, style: const TextStyle(fontSize: 12))),
      ]),
    );
  }

  Widget _channel(MixerTrack t) {
    return Card(
      margin: const EdgeInsets.symmetric(horizontal: 4),
      child: SizedBox(
        width: 76,
        child: Column(children: [
          const SizedBox(height: 10),
          Text(t.name, style: TextStyle(color: t.color, fontWeight: FontWeight.bold, fontSize: 12)),
          Expanded(
            child: RotatedBox(
              quarterTurns: 3,
              child: SliderTheme(
                data: SliderTheme.of(context).copyWith(activeTrackColor: t.color, thumbColor: t.color),
                child: Slider(value: t.volume, onChanged: (v) => _c.setVolume(t, v)),
              ),
            ),
          ),
          _toggle('Mute', t.name, t.isMuted, Colors.redAccent, () => _c.toggleMute(t)),
          _toggle('Solo', t.name, t.isSoloed, Colors.amberAccent, () => _c.toggleSolo(t)),
          const SizedBox(height: 8),
        ]),
      ),
    );
  }

  Widget _toggle(String label, String stem, bool on, Color color, VoidCallback onTap) {
    return Padding(
      padding: const EdgeInsets.only(top: 4),
      child: SizedBox(
        width: 62,
        height: 44,
        child: OutlinedButton(
          onPressed: onTap,
          style: OutlinedButton.styleFrom(
            padding: EdgeInsets.zero,
            backgroundColor: on ? color.withValues(alpha: 0.25) : null,
            foregroundColor: on ? color : Colors.white54,
            side: BorderSide(color: on ? color : Colors.white24),
          ),
          child: Semantics(
            label: '$label $stem',
            selected: on,
            excludeSemantics: true,
            child: Text(label),
          ),
        ),
      ),
    );
  }

  // --------------------------------------------------------------- transport

  Widget _transport() {
    final metro = _c.metronome;
    return SafeArea(
      child: Padding(
        padding: const EdgeInsets.symmetric(vertical: 8),
        child: Row(
          mainAxisAlignment: MainAxisAlignment.center,
          children: [
            IconButton(
              tooltip: 'Back to start',
              onPressed: () => _c.seek(_c.loopSection?.start ?? Duration.zero),
              icon: const Icon(Icons.skip_previous),
            ),
            const SizedBox(width: 16),
            IconButton.filled(
              iconSize: 40,
              onPressed: _c.togglePlayback,
              icon: Icon(_c.isPlaying ? Icons.pause : Icons.play_arrow),
            ),
            const SizedBox(width: 16),
            IconButton(
              tooltip: 'Metronome',
              onPressed: metro.isLoaded ? () => _c.toggleMute(metro) : null,
              icon: Icon(Icons.timer, color: metro.isMuted ? null : Colors.limeAccent),
            ),
          ],
        ),
      ),
    );
  }

  static String _fmt(Duration d) =>
      '${d.inMinutes}:${(d.inSeconds % 60).toString().padLeft(2, '0')}';
}
