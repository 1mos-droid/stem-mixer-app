import 'package:file_picker/file_picker.dart';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:share_plus/share_plus.dart';

import 'core/mixer_controller.dart';
import 'theme.dart';
import 'widgets/mixer_panel.dart';
import 'widgets/now_playing.dart';
import 'widgets/start_view.dart';
import 'widgets/transport_bar.dart';

class MixerScreen extends StatefulWidget {
  /// Injectable for tests and previews; the screen creates its own otherwise.
  final MixerController? controller;
  const MixerScreen({super.key, this.controller});

  @override
  State<MixerScreen> createState() => _MixerScreenState();
}

class _MixerScreenState extends State<MixerScreen> with WidgetsBindingObserver {
  late final MixerController _c = widget.controller ?? MixerController();

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addObserver(this);
  }

  @override
  void didChangeAppLifecycleState(AppLifecycleState state) {
    if (state == AppLifecycleState.paused) _c.pause();
  }

  @override
  void dispose() {
    WidgetsBinding.instance.removeObserver(this);
    if (widget.controller == null) _c.dispose();
    super.dispose();
  }

  Future<void> _import() async {
    final picked = await FilePicker.pickFiles(type: FileType.audio);
    final path = picked?.files.single.path;
    if (path != null) await _c.processFile(path);
  }

  Future<void> _share(BuildContext buttonContext) async {
    final files = _c.stems.where((t) => t.localPath != null).map((t) => XFile(t.localPath!)).toList();
    if (files.isEmpty) return;
    final box = buttonContext.findRenderObject() as RenderBox?;
    await SharePlus.instance.share(ShareParams(
      files: files,
      text: 'Stems of ${_c.songName ?? 'my song'}',
      // Needed on iPad, where the share sheet is a popover.
      sharePositionOrigin: box == null ? null : box.localToGlobal(Offset.zero) & box.size,
    ));
  }

  @override
  Widget build(BuildContext context) {
    return ListenableBuilder(
      listenable: _c,
      builder: (context, _) {
        final loaded = _c.isLoaded;
        return CallbackShortcuts(
          bindings: {
            if (loaded) ...{
              const SingleActivator(LogicalKeyboardKey.space): _c.togglePlayback,
              const SingleActivator(LogicalKeyboardKey.arrowLeft): () => _c.skip(const Duration(seconds: -5)),
              const SingleActivator(LogicalKeyboardKey.arrowRight): () => _c.skip(const Duration(seconds: 5)),
            },
          },
          child: Focus(
            autofocus: true,
            child: Scaffold(
              appBar: AppBar(
                title: Column(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: [
                    const Text('Stem Studio', style: TextStyle(fontSize: 18, fontWeight: FontWeight.w700)),
                    if (loaded && _c.songName != null)
                      Text(
                        _c.songName!,
                        style: const TextStyle(fontSize: 12, color: AppColors.muted),
                        overflow: TextOverflow.ellipsis,
                      ),
                  ],
                ),
                actions: [
                  if (loaded) ...[
                    Builder(
                      builder: (ctx) => IconButton(
                        tooltip: 'Share stems',
                        onPressed: () => _share(ctx),
                        icon: const Icon(Icons.ios_share_rounded),
                      ),
                    ),
                    IconButton(
                      tooltip: 'Open another song',
                      onPressed: _import,
                      icon: const Icon(Icons.library_music_rounded),
                    ),
                  ],
                ],
              ),
              body: loaded ? _MixerBody(controller: _c) : StartView(controller: _c, onImport: _import),
              bottomNavigationBar: loaded ? TransportBar(controller: _c) : null,
            ),
          ),
        );
      },
    );
  }
}

/// One column on phones; two columns (song on the left, mixer on the right)
/// on tablets and desktops.
class _MixerBody extends StatelessWidget {
  final MixerController controller;
  const _MixerBody({required this.controller});

  @override
  Widget build(BuildContext context) {
    final c = controller;
    const gap = SizedBox(height: 12);
    return LayoutBuilder(builder: (context, box) {
      if (box.maxWidth >= 840) {
        return Center(
          child: ConstrainedBox(
            constraints: const BoxConstraints(maxWidth: 1200),
            child: Padding(
              padding: const EdgeInsets.all(16),
              child: Row(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  Expanded(
                    child: ListView(children: [NowPlaying(controller: c), gap, AdjustPanel(controller: c)]),
                  ),
                  const SizedBox(width: 16),
                  Expanded(child: ListView(children: [MixerPanel(controller: c)])),
                ],
              ),
            ),
          ),
        );
      }
      return ListView(
        padding: const EdgeInsets.fromLTRB(12, 4, 12, 16),
        children: [
          NowPlaying(controller: c),
          gap,
          AdjustPanel(controller: c),
          gap,
          MixerPanel(controller: c),
        ],
      );
    });
  }
}
