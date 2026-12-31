#include <QApplication>
#include <QTemporaryDir>
#include <QDir>
#include <QtTest>

#include "core/session_store.h"
#include "ui/overlay_window.h"
#include "ui/pin_window.h"
#include "ui/toolbar_widget.h"
#include "ui/tray_icon.h"

using namespace sticky;

QString scratchFile(const QString& name) {
  return QDir(QDir::tempPath()).absoluteFilePath(name);
}


namespace {

platform::DisplayCapture makeCapture(int width, int height) {
  platform::DisplayCapture capture;
  capture.geometry = QRect(0, 0, width, height);
  capture.dpr = 1.0;
  capture.image = QImage(width, height, QImage::Format_ARGB32_Premultiplied);
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      capture.image.setPixelColor(x, y,
                                  QColor((x * 3) % 256, (y * 5) % 256,
                                         ((x + y) * 2) % 256));
    }
  }
  return capture;
}

bool isAnnotationRed(const QColor& color) {
  return color.red() > 180 && color.green() < 110 && color.blue() < 110;
}

QImage renderToolOnCapture(int tool, const QImage& base, qreal dpr = 1.0,
                           const QPoint& start = QPoint(150, 150),
                           const QPoint& move = QPoint(250, 200),
                           const QPoint& end = QPoint(400, 350)) {
  platform::DisplayCapture capture;
  capture.geometry = QRect(0, 0, 900, 600);
  capture.dpr = dpr;
  capture.image = base;

  QImage committed;
  ui::OverlayWindow overlay(
      capture, core::Settings{},
      [&](const QImage& image, const QPoint&) { committed = image; },
      [] {});

  overlay.show();
  QTest::qWait(10);

  QTest::mousePress(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(100, 100));
  QTest::mouseMove(&overlay, QPoint(500, 400));
  QTest::mouseRelease(&overlay, Qt::LeftButton, Qt::NoModifier,
                      QPoint(500, 400));
  QTest::qWait(10);

  auto* toolbar = overlay.findChild<ui::ToolbarWidget*>();
  if (!toolbar) return {};
  // 左侧 10px 拖动手柄 + 3px 间距 → 第一个工具按钮中心 x = 31.5
  QTest::mouseClick(toolbar, Qt::LeftButton, Qt::NoModifier,
                    QPoint(qRound(31.5 + 29.0 * tool), 19));
  QTest::qWait(5);

  QTest::mousePress(&overlay, Qt::LeftButton, Qt::NoModifier, start);
  QTest::mouseMove(&overlay, move);
  QTest::mouseRelease(&overlay, Qt::LeftButton, Qt::NoModifier, end);
  QTest::qWait(10);

  QTest::keyClick(&overlay, Qt::Key_Return);
  QTest::qWait(10);
  return committed;
}

QImage renderShapeTool(int tool) {
  QImage base(900, 600, QImage::Format_ARGB32_Premultiplied);
  base.fill(Qt::black);
  return renderToolOnCapture(tool, base);
}

}  // namespace

class UiRenderTest : public QObject {
  Q_OBJECT

 private slots:
  void overlaySelectionShowsToolbarAndCommits();
  void trayIconRendersMark();
  void pinWindowRendersAtLogicalSize();
  void toolbarUsesLandingPageLayout();
  void toolbarHitTargetsFollowLandingPageLayout();
  void bottomRightSelectionKeepsToolbarOutside();
  void fullscreenSelectionAllowsToolbarDragAndAutoHide();
  void rectEndsAtReleasePoint();
  void ellipseEndsAtReleasePoint();
  void arrowEndsAtReleasePoint();
  void penFollowsEveryPoint();
  void highlighterFollowsEveryPoint();
  void mosaicPixelatesAlongStroke();
  void penKeepsLogicalThicknessOnRetina();
  void mosaicKeepsLogicalBlockSizeOnRetina();
  void previewStaysInsideSelection();
  void mosaicPreviewsPixelsWhileDragging();
  void mosaicPreviewMatchesCommitWithExistingAnnotations();
  void movingSelectionInvalidatesCache();
  void colorPinUsesDensityOnce();
};

void UiRenderTest::overlaySelectionShowsToolbarAndCommits() {
  core::Settings settings;
  QImage committed;
  QPoint committedAt;
  bool closed = false;

  ui::OverlayWindow overlay(
      makeCapture(900, 600), settings,
      [&](const QImage& image, const QPoint& position) {
        committed = image;
        committedAt = position;
      },
      [&] { closed = true; });

  overlay.show();
  QTest::qWait(30);

  QTest::mousePress(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(100, 100));
  QTest::mouseMove(&overlay, QPoint(300, 250));
  QTest::mouseMove(&overlay, QPoint(500, 400));
  QTest::mouseRelease(&overlay, Qt::LeftButton, Qt::NoModifier,
                      QPoint(500, 400));
  QTest::qWait(30);

  auto* toolbar = overlay.findChild<ui::ToolbarWidget*>();
  QVERIFY(toolbar != nullptr);
  QVERIFY(toolbar->isVisible());

  const QPixmap shot = overlay.grab();
  QVERIFY(!shot.isNull());
  QVERIFY(shot.save(scratchFile(QStringLiteral("stickysnap-overlay.png"))));

  QTest::keyClick(&overlay, Qt::Key_Return);
  QTest::qWait(10);

  QVERIFY(closed);
  QCOMPARE(committed.size(), QSize(400, 300));
  QCOMPARE(committedAt, QPoint(100, 100));
}

void UiRenderTest::toolbarUsesLandingPageLayout() {
  ui::ToolbarWidget toolbar(ui::ToolbarWidget::Overlay);
  // 左侧拖动手柄 (10 + 3) + 6 工具 + 撤销 + 5 动作 → 393。
  QCOMPARE(toolbar.size(), QSize(393, 79));
  // 默认标注色为红色（索引 0）。
  QCOMPARE(toolbar.colorIndex(), 0);

  const QPixmap shot = toolbar.grab();
  QVERIFY(!shot.isNull());
  QVERIFY(shot.save(scratchFile(QStringLiteral("stickysnap-toolbar.png"))));
}

void UiRenderTest::toolbarHitTargetsFollowLandingPageLayout() {
  ui::ToolbarWidget toolbar(ui::ToolbarWidget::Overlay);
  toolbar.show();
  QTest::qWait(10);

  QSignalSpy toolSpy(&toolbar, &ui::ToolbarWidget::toolChanged);
  QSignalSpy colorSpy(&toolbar, &ui::ToolbarWidget::colorChanged);
  QSignalSpy widthSpy(&toolbar, &ui::ToolbarWidget::widthChanged);

  QCOMPARE(toolbar.colorIndex(), 0);

  QTest::mouseClick(&toolbar, Qt::LeftButton, Qt::NoModifier, QPoint(31, 19));
  QCOMPARE(toolbar.activeTool(), 0);
  QCOMPARE(toolSpy.count(), 1);

  // 点击第 2 个颜色（索引 1）验证切色。
  QTest::mouseClick(&toolbar, Qt::LeftButton, Qt::NoModifier, QPoint(36, 61));
  QCOMPARE(toolbar.colorIndex(), 1);
  QCOMPARE(colorSpy.count(), 1);

  QTest::mouseClick(&toolbar, Qt::LeftButton, Qt::NoModifier, QPoint(219, 61));
  QCOMPARE(toolbar.widthIndex(), 0);
  QCOMPARE(widthSpy.count(), 1);

  toolbar.close();
}

void UiRenderTest::bottomRightSelectionKeepsToolbarOutside() {
  ui::OverlayWindow overlay(
      makeCapture(900, 600), core::Settings{}, [](const QImage&, const QPoint&) {},
      [] {});
  overlay.show();
  QTest::qWait(10);

  // 1) 右下角选区：工具栏应放在选区上方，完全不遮挡选区。
  const QRect bottomRightSel(550, 440, 340, 150);
  QTest::mousePress(&overlay, Qt::LeftButton, Qt::NoModifier,
                    bottomRightSel.topLeft());
  QTest::mouseMove(&overlay, bottomRightSel.bottomRight());
  QTest::mouseRelease(&overlay, Qt::LeftButton, Qt::NoModifier,
                      bottomRightSel.bottomRight());
  QTest::qWait(10);

  auto* toolbar = overlay.findChild<ui::ToolbarWidget*>();
  QVERIFY(toolbar != nullptr);
  QVERIFY(toolbar->isVisible());
  QVERIFY2(!toolbar->geometry().intersects(bottomRightSel),
           "toolbar must not overlap a bottom-right selection");
  QVERIFY2(toolbar->geometry().bottom() < bottomRightSel.top(),
           "toolbar should sit above a bottom-right selection");

  const QPixmap shot = overlay.grab();
  QVERIFY(!shot.isNull());
  QVERIFY(shot.save(
      scratchFile(QStringLiteral("stickysnap-overlay-bottom-right.png"))));

  // 2) 右侧通高选区（上下都没空位）：工具栏应放在选区左侧，不遮挡选区。
  {
    ui::OverlayWindow tallOverlay(
        makeCapture(900, 600), core::Settings{},
        [](const QImage&, const QPoint&) {}, [] {});
    tallOverlay.show();
    QTest::qWait(10);

    const QRect tallRightSel(560, 10, 330, 580);
    QTest::mousePress(&tallOverlay, Qt::LeftButton, Qt::NoModifier,
                      tallRightSel.topLeft());
    QTest::mouseMove(&tallOverlay, tallRightSel.bottomRight());
    QTest::mouseRelease(&tallOverlay, Qt::LeftButton, Qt::NoModifier,
                        tallRightSel.bottomRight());
    QTest::qWait(10);

    auto* tallToolbar = tallOverlay.findChild<ui::ToolbarWidget*>();
    QVERIFY(tallToolbar != nullptr);
    QVERIFY(tallToolbar->isVisible());
    QVERIFY2(!tallToolbar->geometry().intersects(tallRightSel),
             "toolbar must not overlap a full-height right-edge selection");
    QVERIFY2(tallToolbar->geometry().right() < tallRightSel.left(),
             "toolbar should sit to the left of a full-height right-edge selection");
  }
}

void UiRenderTest::fullscreenSelectionAllowsToolbarDragAndAutoHide() {
  ui::OverlayWindow overlay(
      makeCapture(900, 600), core::Settings{}, [](const QImage&, const QPoint&) {},
      [] {});
  overlay.show();
  QTest::qWait(10);

  // 全屏选区（避开 QtTest 将 QPoint(0,0) 视作居中的特例）：四周都放不下，
  // 工具栏在右下角内侧，但支持拖动挪开且绘制时自动隐藏。
  QTest::mousePress(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(1, 1));
  QTest::mouseMove(&overlay, QPoint(899, 599));
  QTest::mouseRelease(&overlay, Qt::LeftButton, Qt::NoModifier,
                      QPoint(899, 599));
  QTest::qWait(10);

  auto* toolbar = overlay.findChild<ui::ToolbarWidget*>();
  QVERIFY(toolbar != nullptr);
  QVERIFY(toolbar->isVisible());

  // 拖动左侧手柄将工具栏从右下角挪开，便于标注右下角内容。
  const QPoint beforeDrag = toolbar->pos();
  QTest::mousePress(toolbar, Qt::LeftButton, Qt::NoModifier, QPoint(10, 19));
  QTest::mouseMove(toolbar, QPoint(-200, -150));
  QTest::mouseRelease(toolbar, Qt::LeftButton, Qt::NoModifier,
                      QPoint(-200, -150));
  QTest::qWait(10);
  QVERIFY2(toolbar->pos() != beforeDrag,
           "dragging the toolbar grip should move the toolbar out of the way");

  // 选中矩形工具后开始绘制，工具栏在拖动期间自动隐藏，松手后恢复显示。
  QTest::mouseClick(toolbar, Qt::LeftButton, Qt::NoModifier, QPoint(31, 19));
  QCOMPARE(toolbar->activeTool(), 0);

  QTest::mousePress(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(100, 100));
  QVERIFY(!toolbar->isVisible());
  QTest::mouseMove(&overlay, QPoint(300, 250));
  QTest::mouseRelease(&overlay, Qt::LeftButton, Qt::NoModifier,
                      QPoint(300, 250));
  QVERIFY(toolbar->isVisible());
}

void UiRenderTest::rectEndsAtReleasePoint() {
  const QImage committed = renderShapeTool(0);
  QVERIFY(!committed.isNull());
  QCOMPARE(committed.size(), QSize(400, 300));
  QVERIFY(committed.save(scratchFile(QStringLiteral("stickysnap-rect.png"))));
  QVERIFY2(isAnnotationRed(committed.pixelColor(300, 150)),
           "rect right edge should be at the release point in default red");
}

void UiRenderTest::ellipseEndsAtReleasePoint() {
  const QImage committed = renderShapeTool(1);
  QVERIFY(!committed.isNull());
  QCOMPARE(committed.size(), QSize(400, 300));
  QVERIFY(committed.save(scratchFile(QStringLiteral("stickysnap-ellipse.png"))));
  QVERIFY2(isAnnotationRed(committed.pixelColor(300, 150)),
           "ellipse right edge should be at the release point in default red");
}

void UiRenderTest::arrowEndsAtReleasePoint() {
  const QImage committed = renderShapeTool(2);
  QVERIFY(!committed.isNull());
  QCOMPARE(committed.size(), QSize(400, 300));
  QVERIFY(committed.save(scratchFile(QStringLiteral("stickysnap-arrow.png"))));
  QVERIFY2(isAnnotationRed(committed.pixelColor(175, 150)),
           "arrow shaft should reach the release point in default red");
}

void UiRenderTest::penFollowsEveryPoint() {
  const QImage committed = renderShapeTool(3);
  QVERIFY(!committed.isNull());
  QCOMPARE(committed.size(), QSize(400, 300));
  QVERIFY(committed.save(scratchFile(QStringLiteral("stickysnap-pen.png"))));
  QVERIFY2(isAnnotationRed(committed.pixelColor(150, 100)),
           "pen should pass through every drag point in default red");
  QVERIFY2(isAnnotationRed(committed.pixelColor(225, 175)),
           "pen should reach the release point in default red");
}

void UiRenderTest::highlighterFollowsEveryPoint() {
  const QImage committed = renderShapeTool(4);
  QVERIFY(!committed.isNull());
  QCOMPARE(committed.size(), QSize(400, 300));
  QVERIFY(committed.save(scratchFile(QStringLiteral("stickysnap-highlighter.png"))));
  const QColor color = committed.pixelColor(150, 100);
  QVERIFY2(color.red() > 60 && color.blue() < 50,
           "highlighter should pass through every drag point in default red");
  const QColor end = committed.pixelColor(225, 175);
  QVERIFY2(end.red() > 60 && end.blue() < 50,
           "highlighter should reach the release point in default red");
}

void UiRenderTest::mosaicPixelatesAlongStroke() {
  const platform::DisplayCapture capture = makeCapture(900, 600);
  const QImage committed = renderToolOnCapture(5, capture.image);
  QVERIFY(!committed.isNull());
  QCOMPARE(committed.size(), QSize(400, 300));
  QVERIFY(committed.save(scratchFile(QStringLiteral("stickysnap-mosaic.png"))));

  const QColor blockA = committed.pixelColor(151, 101);
  const QColor blockB = committed.pixelColor(152, 102);
  QCOMPARE(blockA, blockB);

  const QColor untouched = committed.pixelColor(10, 280);
  QCOMPARE(untouched, capture.image.pixelColor(110, 380));
}

void UiRenderTest::penKeepsLogicalThicknessOnRetina() {
  QImage base(1800, 1200, QImage::Format_ARGB32_Premultiplied);
  base.fill(Qt::black);
  const QImage committed =
      renderToolOnCapture(3, base, 2.0, QPoint(150, 200), QPoint(450, 200),
                          QPoint(450, 200));
  QVERIFY(!committed.isNull());
  QCOMPARE(committed.size(), QSize(800, 600));
  QVERIFY(committed.save(scratchFile(QStringLiteral("stickysnap-pen-retina.png"))));

  int thickness = 0;
  for (int y = 150; y < 250; ++y) {
    if (isAnnotationRed(committed.pixelColor(400, y))) ++thickness;
  }
  QVERIFY2(thickness >= 7 && thickness <= 9,
           qPrintable(QStringLiteral("4 logical px at 2x should be ~8 image px, "
                                     "got %1")
                          .arg(thickness)));
}

void UiRenderTest::mosaicKeepsLogicalBlockSizeOnRetina() {
  QImage base(1800, 1200, QImage::Format_ARGB32_Premultiplied);
  for (int y = 0; y < base.height(); ++y) {
    for (int x = 0; x < base.width(); ++x) {
      base.setPixelColor(x, y, QColor((x * 10) % 256, (y * 10) % 256, 64));
    }
  }

  const QImage committed =
      renderToolOnCapture(5, base, 2.0, QPoint(150, 300), QPoint(450, 300),
                          QPoint(450, 300));
  QVERIFY(!committed.isNull());
  QCOMPARE(committed.size(), QSize(800, 600));
  QVERIFY(committed.save(scratchFile(QStringLiteral("stickysnap-mosaic-retina.png"))));

  const QColor blockA = committed.pixelColor(105, 400);
  const QColor blockB = committed.pixelColor(115, 400);
  QCOMPARE(blockA, blockB);
}

void UiRenderTest::previewStaysInsideSelection() {
  platform::DisplayCapture capture;
  capture.geometry = QRect(0, 0, 900, 600);
  capture.dpr = 1.0;
  capture.image = QImage(900, 600, QImage::Format_ARGB32_Premultiplied);
  capture.image.fill(Qt::black);

  ui::OverlayWindow overlay(
      capture, core::Settings{}, [](const QImage&, const QPoint&) {}, [] {});
  overlay.show();
  QTest::qWait(10);

  QTest::mousePress(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(100, 100));
  QTest::mouseMove(&overlay, QPoint(500, 400));
  QTest::mouseRelease(&overlay, Qt::LeftButton, Qt::NoModifier,
                      QPoint(500, 400));
  QTest::qWait(10);

  auto* toolbar = overlay.findChild<ui::ToolbarWidget*>();
  QVERIFY(toolbar != nullptr);
  QTest::mouseClick(toolbar, Qt::LeftButton, Qt::NoModifier, QPoint(119, 19));
  QTest::qWait(5);

  QTest::mousePress(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(400, 350));
  QTest::mouseMove(&overlay, QPoint(700, 200));
  QTest::qWait(5);

  const QPixmap shot = overlay.grab();
  QVERIFY(!shot.isNull());
  QVERIFY(shot.save(scratchFile(QStringLiteral("stickysnap-preview-clip.png"))));
  QVERIFY2(!isAnnotationRed(shot.toImage().pixelColor(600, 250)),
           "live annotation preview must stay inside the selection");

  QTest::mouseRelease(&overlay, Qt::LeftButton, Qt::NoModifier,
                      QPoint(700, 200));
}

void UiRenderTest::mosaicPreviewsPixelsWhileDragging() {
  ui::OverlayWindow overlay(
      makeCapture(900, 600), core::Settings{}, [](const QImage&, const QPoint&) {},
      [] {});
  overlay.show();
  QTest::qWait(10);

  QTest::mousePress(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(100, 100));
  QTest::mouseMove(&overlay, QPoint(500, 400));
  QTest::mouseRelease(&overlay, Qt::LeftButton, Qt::NoModifier,
                      QPoint(500, 400));
  QTest::qWait(10);

  auto* toolbar = overlay.findChild<ui::ToolbarWidget*>();
  QVERIFY(toolbar != nullptr);
  QTest::mouseClick(toolbar, Qt::LeftButton, Qt::NoModifier, QPoint(177, 19));
  QTest::qWait(5);

  QTest::mousePress(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(200, 200));
  QTest::mouseMove(&overlay, QPoint(350, 300));
  QTest::qWait(5);

  const QPixmap shot = overlay.grab();
  QVERIFY(!shot.isNull());
  QVERIFY(shot.save(scratchFile(QStringLiteral("stickysnap-mosaic-preview.png"))));
  const QImage frame = shot.toImage();
  QCOMPARE(frame.pixelColor(250, 250), frame.pixelColor(255, 255));

  QTest::mouseRelease(&overlay, Qt::LeftButton, Qt::NoModifier,
                      QPoint(350, 300));
}

void UiRenderTest::trayIconRendersMark() {
  const QIcon icon = ui::makeTrayIcon();
  QVERIFY(!icon.isNull());

  const QPixmap pixmap = icon.pixmap(44, 44);
  QVERIFY(!pixmap.isNull());
  QVERIFY(pixmap.save(scratchFile(QStringLiteral("stickysnap-tray-icon.png"))));

  const QImage image = pixmap.toImage();
  int opaque = 0;
  for (int y = 0; y < image.height(); ++y) {
    for (int x = 0; x < image.width(); ++x) {
      if (image.pixelColor(x, y).alpha() > 0) ++opaque;
    }
  }
  QVERIFY(opaque > 100);
}

void UiRenderTest::pinWindowRendersAtLogicalSize() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());

  QImage image(200, 100, QImage::Format_ARGB32_Premultiplied);
  image.fill(QColor(0x2F, 0x6F, 0xED));

  core::PinSession state;
  state.imagePath = dir.filePath(QStringLiteral("pin.png"));
  state.position = QPoint(50, 60);
  state.zoom = 1.0;
  state.alpha = 255;
  state.dpr = 1.0;

  ui::PinWindow pin(image, state.imagePath, state);
  pin.show();
  QTest::qWait(30);

  QCOMPARE(pin.size(), QSize(200, 100));
  const QPixmap shot = pin.grab();
  QVERIFY(!shot.isNull());
  QVERIFY(shot.save(scratchFile(QStringLiteral("stickysnap-pin.png"))));
  pin.close();
}

void UiRenderTest::mosaicPreviewMatchesCommitWithExistingAnnotations() {
  QImage committed;
  ui::OverlayWindow overlay(makeCapture(900, 600), core::Settings{},
      [&](const QImage& image, const QPoint&) { committed = image; }, [] {});
  overlay.show();
  QTest::qWait(10);
  QTest::mousePress(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(100, 100));
  QTest::mouseRelease(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(500, 400));
  auto* toolbar = overlay.findChild<ui::ToolbarWidget*>();
  QVERIFY(toolbar);
  QTest::mouseClick(toolbar, Qt::LeftButton, Qt::NoModifier, QPoint(106, 19));
  QTest::mousePress(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(180, 190));
  QTest::mouseRelease(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(380, 290));
  QTest::mouseClick(toolbar, Qt::LeftButton, Qt::NoModifier, QPoint(164, 19));
  QTest::mousePress(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(210, 210));
  QTest::mouseMove(&overlay, QPoint(330, 260));
  const QImage preview = overlay.grab().toImage();
  QTest::mouseRelease(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(330, 260));
  QTest::keyClick(&overlay, Qt::Key_Return);
  QVERIFY(!committed.isNull());
  QCOMPARE(preview.copy(QRect(220, 215, 60, 30)).convertToFormat(QImage::Format_ARGB32),
           committed.copy(QRect(120, 115, 60, 30)).convertToFormat(QImage::Format_ARGB32));
}

void UiRenderTest::movingSelectionInvalidatesCache() {
  const auto capture = makeCapture(900, 600);
  ui::OverlayWindow overlay(capture, core::Settings{}, [](const QImage&, const QPoint&) {}, [] {});
  overlay.show();
  QTest::qWait(10);
  QTest::mousePress(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(100, 100));
  QTest::mouseRelease(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(500, 400));
  auto* toolbar = overlay.findChild<ui::ToolbarWidget*>();
  QVERIFY(toolbar);
  QTest::mouseClick(toolbar, Qt::LeftButton, Qt::NoModifier, QPoint(106, 19));
  QTest::mousePress(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(180, 190));
  QTest::mouseRelease(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(380, 290));
  overlay.grab();
  QTest::mouseClick(toolbar, Qt::LeftButton, Qt::NoModifier, QPoint(106, 19));
  QTest::mousePress(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(300, 300));
  QTest::mouseRelease(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(350, 330));
  const QImage frame = overlay.grab().toImage();
  QCOMPARE(frame.pixelColor(170, 350), capture.image.pixelColor(170, 350));
  QVERIFY(isAnnotationBlue(frame.pixelColor(280, 245)));
}

void UiRenderTest::colorPinUsesDensityOnce() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  QFile file(dir.filePath("color.json"));
  QVERIFY(file.open(QIODevice::WriteOnly));
  file.write("{\"color\":\"#ff0000\",\"size\":96}");
  file.close();
  core::PinSession state;
  state.kind = core::PinKind::Color;
  state.dpr = 2.0;
  ui::PinWindow pin(QImage(), file.fileName(), state);
  QCOMPARE(pin.size(), QSize(96, 96));
  const QImage image = pin.exportImage();
  QCOMPARE(image.size(), QSize(192, 192));
  QCOMPARE(image.pixelColor(180, 96), QColor(Qt::red));
  QCOMPARE(image.pixelColor(1, 96).alpha(), 0);
}

QTEST_MAIN(UiRenderTest)
#include "ui_render_test.moc"
