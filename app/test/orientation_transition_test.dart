import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:litch_mobile/src/services/device_landscape_side.dart';
import 'package:litch_mobile/src/widgets/orientation_workspace.dart';

void main() {
  for (final platform in <TargetPlatform>[
    TargetPlatform.android,
    TargetPlatform.iOS,
  ]) {
    testWidgets('$platform keeps live layout coherent through delayed turns', (
      tester,
    ) async {
      tester.view.devicePixelRatio = 1;
      tester.view.physicalSize = const Size(390, 844);
      addTearDown(tester.view.reset);

      var side = DeviceLandscapeSide.right;
      final pendingReads = <Completer<DeviceLandscapeSide?>>[];
      final observations = <_FrameObservation>[];
      _FrameObservation? latest;

      await tester.pumpWidget(
        MaterialApp(
          theme: ThemeData(platform: platform),
          home: OrientationWorkspace(
            sideReader: () {
              final read = Completer<DeviceLandscapeSide?>();
              pendingReads.add(read);
              if (pendingReads.length == 1) read.complete(side);
              return read.future;
            },
            child: Builder(
              builder: (context) {
                final mediaSize = MediaQuery.sizeOf(context);
                return LayoutBuilder(
                  builder: (context, constraints) {
                    final isPortrait = mediaSize.height > mediaSize.width;
                    final childSize = isPortrait
                        ? Size(
                            constraints.maxWidth.clamp(0, 320),
                            constraints.maxHeight.clamp(0, 620),
                          )
                        : Size(
                            constraints.maxWidth.clamp(0, 620),
                            constraints.maxHeight.clamp(0, 320),
                          );
                    final observation = _FrameObservation(
                      mediaSize: mediaSize,
                      constraints: constraints.biggest,
                      childSize: childSize,
                      childIsPortrait: isPortrait,
                    );
                    observations.add(observation);
                    latest = observation;
                    return Center(
                      child: SizedBox.fromSize(
                        key: const ValueKey('responsive-child'),
                        size: childSize,
                        child: const ColoredBox(color: Colors.blue),
                      ),
                    );
                  },
                );
              },
            ),
          ),
        ),
      );
      await tester.pump();

      Future<void> rotate(Size size, DeviceLandscapeSide? next) async {
        observations.clear();
        tester.view.physicalSize = size;
        tester.binding.handleMetricsChanged();
        await tester.pump();
        if (next != null) {
          for (final read in pendingReads.where((read) => !read.isCompleted)) {
            read.complete(next);
          }
          await tester.pump();
        }
        var elapsed = 0;
        for (final at in <int>[16, 50, 99, 101, 150]) {
          await tester.pump(Duration(milliseconds: at - elapsed));
          elapsed = at;
          final frame = observations.isEmpty ? latest! : observations.last;
          final actualViewport = tester.view.physicalSize;
          expect(
            frame.constraints,
            actualViewport,
            reason: '$platform frame at +$at ms must use live constraints',
          );
          expect(
            frame.childIsPortrait,
            size.height > size.width,
            reason: '$platform frame at +$at ms must match live geometry',
          );
          expect(
            frame.childSize.width,
            lessThanOrEqualTo(actualViewport.width),
          );
          expect(
            frame.childSize.height,
            lessThanOrEqualTo(actualViewport.height),
          );
          expect(frame.mediaSize, size);
          expect(
            find.byKey(const ValueKey('responsive-child')),
            findsOneWidget,
          );
          final paintedChild = tester.getRect(
            find.byKey(const ValueKey('responsive-child')),
          );
          if (platform == TargetPlatform.android) {
            expect(paintedChild.size, frame.childSize);
          }
          expect(paintedChild.left, greaterThanOrEqualTo(0));
          expect(paintedChild.top, greaterThanOrEqualTo(0));
          expect(paintedChild.right, lessThanOrEqualTo(actualViewport.width));
          expect(paintedChild.bottom, lessThanOrEqualTo(actualViewport.height));
        }
        pendingReads.clear();
        side = next ?? side;
        await tester.pumpAndSettle();
      }

      await rotate(const Size(844, 390), DeviceLandscapeSide.left);
      await rotate(const Size(390, 844), null);
      await rotate(const Size(844, 390), DeviceLandscapeSide.right);
      // Side crossings through a transient portrait and a rapid cancellation.
      await rotate(const Size(390, 844), null);
      await rotate(const Size(844, 390), DeviceLandscapeSide.left);
      await tester.pump(const Duration(milliseconds: 50));
      await rotate(const Size(844, 390), DeviceLandscapeSide.right);

      expect(tester.takeException(), isNull);
    });
  }

  testWidgets('iOS portrait arrival eases from either landscape side', (
    tester,
  ) async {
    tester.view.devicePixelRatio = 1;
    tester.view.physicalSize = const Size(844, 390);
    addTearDown(tester.view.reset);

    DeviceLandscapeSide? side = DeviceLandscapeSide.left;
    var taps = 0;
    Size? liveMediaSize;
    Size? liveConstraints;
    const layoutKey = ValueKey('portrait-arrival-layout');
    const targetKey = ValueKey('portrait-arrival-target');
    const themeBackground = Color(0xFF123456);

    await tester.pumpWidget(
      MaterialApp(
        theme: ThemeData(
          platform: TargetPlatform.iOS,
          scaffoldBackgroundColor: themeBackground,
        ),
        home: OrientationWorkspace(
          sideReader: () async => side,
          child: LayoutBuilder(
            builder: (context, constraints) {
              liveMediaSize = MediaQuery.sizeOf(context);
              liveConstraints = constraints.biggest;
              return SizedBox.expand(
                key: layoutKey,
                child: Center(
                  child: GestureDetector(
                    key: targetKey,
                    onTap: () => taps++,
                    child: const SizedBox(
                      width: 120,
                      height: 48,
                      child: ColoredBox(color: Colors.blue),
                    ),
                  ),
                ),
              );
            },
          ),
        ),
      ),
    );
    await tester.pump();
    await tester.pumpAndSettle();
    final targetElement = tester.element(find.byKey(targetKey));

    Future<void> turnToPortrait(DeviceLandscapeSide landscapeSide) async {
      side = landscapeSide;
      tester.view.physicalSize = const Size(390, 844);
      tester.binding.handleMetricsChanged();
      await tester.pump();

      expect(liveMediaSize, const Size(390, 844));
      expect(liveConstraints, const Size(390, 844));
      expect(
        identical(tester.element(find.byKey(targetKey)), targetElement),
        isTrue,
      );
      final firstFrame = tester.getRect(find.byKey(layoutKey));
      expect(firstFrame.width, lessThan(390));
      expect(firstFrame.height, lessThan(844));
      expect(find.byKey(targetKey), findsOneWidget);
      final backdrop = tester.widget<ColoredBox>(
        find.ancestor(
          of: find.byKey(layoutKey),
          matching: find.byType(ColoredBox),
        ),
      );
      expect(backdrop.color, themeBackground);
      expect(backdrop.color.a, 1);

      await tester.pump(const Duration(milliseconds: 60));
      final middleFrame = tester.getRect(find.byKey(layoutKey));
      expect(middleFrame.width, greaterThan(firstFrame.width));
      expect(middleFrame.height, greaterThan(firstFrame.height));
      expect(middleFrame.width, lessThan(390));
      final tapsBeforeAnimationCheck = taps;
      await tester.tap(find.byKey(targetKey));
      await tester.pump();
      expect(taps, tapsBeforeAnimationCheck + 1);

      await tester.pump(const Duration(milliseconds: 220));
      expect(tester.getRect(find.byKey(layoutKey)).size, const Size(390, 844));
      expect(liveMediaSize, const Size(390, 844));
      expect(
        identical(tester.element(find.byKey(targetKey)), targetElement),
        isTrue,
      );
      expect(tester.takeException(), isNull);
    }

    await turnToPortrait(DeviceLandscapeSide.left);
    side = DeviceLandscapeSide.right;
    tester.view.physicalSize = const Size(844, 390);
    tester.binding.handleMetricsChanged();
    await tester.pumpAndSettle();
    expect(liveMediaSize, const Size(844, 390));
    expect(
      identical(tester.element(find.byKey(targetKey)), targetElement),
      isTrue,
    );

    await turnToPortrait(DeviceLandscapeSide.right);
    expect(taps, 2);
    final settledLayout = tester.getRect(find.byKey(layoutKey));
    await tester.pumpAndSettle();
    expect(tester.getRect(find.byKey(layoutKey)), settledLayout);
    expect(tester.hasRunningAnimations, isFalse);
  });

  testWidgets(
    'iOS portrait arrival cancels cleanly and honors reduced motion',
    (tester) async {
      tester.view.devicePixelRatio = 1;
      tester.view.physicalSize = const Size(844, 390);
      addTearDown(tester.view.reset);

      final reduceMotion = ValueNotifier(false);
      addTearDown(reduceMotion.dispose);
      var side = DeviceLandscapeSide.right;
      Size? liveMediaSize;
      Size? liveConstraints;
      const layoutKey = ValueKey('reversing-portrait-layout');

      await tester.pumpWidget(
        MaterialApp(
          theme: ThemeData(platform: TargetPlatform.iOS),
          home: ValueListenableBuilder<bool>(
            valueListenable: reduceMotion,
            builder: (context, reduced, child) => MediaQuery(
              data: MediaQuery.of(context).copyWith(disableAnimations: reduced),
              child: child!,
            ),
            child: OrientationWorkspace(
              sideReader: () async => side,
              child: LayoutBuilder(
                builder: (context, constraints) {
                  liveMediaSize = MediaQuery.sizeOf(context);
                  liveConstraints = constraints.biggest;
                  return SizedBox.expand(key: layoutKey);
                },
              ),
            ),
          ),
        ),
      );
      await tester.pump();
      await tester.pumpAndSettle();

      tester.view.physicalSize = const Size(390, 844);
      tester.binding.handleMetricsChanged();
      await tester.pump();
      final arrivalStart = tester.getRect(find.byKey(layoutKey));
      expect(arrivalStart.width, lessThan(390));
      await tester.pump(const Duration(milliseconds: 60));
      expect(
        tester.getRect(find.byKey(layoutKey)).width,
        greaterThan(arrivalStart.width),
      );

      tester.view.physicalSize = const Size(844, 390);
      tester.binding.handleMetricsChanged();
      await tester.pump();
      expect(tester.getRect(find.byKey(layoutKey)).size, const Size(844, 390));
      expect(liveMediaSize, const Size(844, 390));
      expect(liveConstraints, const Size(844, 390));
      await tester.pump(const Duration(milliseconds: 280));
      expect(tester.getRect(find.byKey(layoutKey)).size, const Size(844, 390));

      reduceMotion.value = true;
      await tester.pump();
      tester.view.physicalSize = const Size(390, 844);
      tester.binding.handleMetricsChanged();
      await tester.pump();
      expect(tester.getRect(find.byKey(layoutKey)).size, const Size(390, 844));
      expect(liveMediaSize, const Size(390, 844));
      expect(liveConstraints, const Size(390, 844));
      await tester.pump(const Duration(milliseconds: 220));
      expect(tester.getRect(find.byKey(layoutKey)).size, const Size(390, 844));
      expect(tester.hasRunningAnimations, isFalse);
      expect(tester.takeException(), isNull);
    },
  );
}

class _FrameObservation {
  const _FrameObservation({
    required this.mediaSize,
    required this.constraints,
    required this.childSize,
    required this.childIsPortrait,
  });

  final Size mediaSize;
  final Size constraints;
  final Size childSize;
  final bool childIsPortrait;
}
