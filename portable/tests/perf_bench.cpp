// Throwaway benchmark harness (not part of the product build).
#include <QApplication>
#include <QElapsedTimer>
#include <QImage>
#include <QImageWriter>
#include <QPainter>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QtTest>

#include <cstdio>

#include "core/annotation_model.h"
#include "platform/platform.h"
#include "ui/overlay_window.h"
#include "ui/toolbar_widget.h"

using namespace sticky;

namespace {

QImage noiseImage(int width, int height) {
  QImage image(width, height, QImage::Format_RGB32);
  QRandomGenerator rng(1234);
  for (int y = 0; y < height; ++y) {
    QRgb* line = reinterpret_cast<QRgb*>(image.scanLine(y));
    const int band = y / 90;
    for (int x = 0; x < width; ++x) {
      const int panel = (x / 640 + band) % 3;
      if (panel == 0) {
        line[x] = qRgb(0xF3, 0xF4, 0xF6);  // flat background
      } else if (panel == 1) {
        line[x] = qRgb((x / 6) & 0xFF, (y / 4) & 0xFF, 0x80);  // gradient
      } else {
        line[x] = qRgb(0x20 + rng.bounded(8), 0x20 + rng.bounded(8),
                       0x28 + rng.bounded(8));  // noisy photo-like area
      }
    }
  }
  // Text-like 1px strokes.
  QPainter painter(&image);
  painter.setPen(QColor(0x16, 0x1A, 0x22));
  for (int i = 0; i < 4000; ++i) {
    const int x = rng.bounded(width - 200);
    const int y = rng.bounded(height - 4);
    painter.drawLine(x, y, x + rng.bounded(120), y);
  }
  return image;
}

void pump(QWidget* widget) {
  QCoreApplication::sendPostedEvents(widget, QEvent::UpdateRequest);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::UpdateRequest);
  QCoreApplication::processEvents();
}

class PaintCounter : public QObject {
 public:
  int paints = 0;
  int moves = 0;
  qint64 dirtyPixels = 0;
  bool eventFilter(QObject* watched, QEvent* event) override {
    if (event->type() == QEvent::Paint) {
      ++paints;
      dirtyPixels += static_cast<QPaintEvent*>(event)->region().boundingRect().width() *
                     static_cast<QPaintEvent*>(event)->region().boundingRect().height();
    } else if (event->type() == QEvent::MouseMove) {
      ++moves;
    }
    return QObject::eventFilter(watched, event);
  }
};

void report(const char* name, qint64 ns, int iterations) {
  std::printf("%-34s %10.3f ms total  %9.4f ms/iter\n", name,
              ns / 1e6, ns / 1e6 / iterations);
  std::fflush(stdout);
}

qint64 overlayHoverMoves(const QImage& screen) {
  platform::DisplayCapture capture;
  capture.geometry = QRect(0, 0, screen.width() / 2, screen.height() / 2);
  capture.dpr = 2.0;
  capture.image = screen;

  ui::OverlayWindow overlay(capture, core::Settings{},
                            [](const QImage&, const QPoint&) {}, [] {});
  PaintCounter counter;
  overlay.installEventFilter(&counter);
  overlay.show();
  pump(&overlay);

  QElapsedTimer timer;
  timer.start();
  const int moves = 200;
  for (int i = 0; i < moves; ++i) {
    QTest::mouseMove(&overlay, QPoint(40 + (i * 7) % 900, 30 + (i * 11) % 600));
    pump(&overlay);
  }
  const qint64 ns = timer.nsecsElapsed();
  std::printf("  hover: moves=%d paints=%d dirtyPixels=%lld\n", counter.moves,
              counter.paints, static_cast<long long>(counter.dirtyPixels));
  overlay.close();
  return ns;
}

qint64 overlayMosaicDrag(const QImage& screen) {
  platform::DisplayCapture capture;
  capture.geometry = QRect(0, 0, screen.width() / 2, screen.height() / 2);
  capture.dpr = 2.0;
  capture.image = screen;

  ui::OverlayWindow overlay(capture, core::Settings{},
                            [](const QImage&, const QPoint&) {}, [] {});
  PaintCounter counter;
  overlay.installEventFilter(&counter);
  overlay.show();
  pump(&overlay);

  QTest::mousePress(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(1, 1));
  QTest::mouseMove(&overlay, QPoint(1000, 800));
  QTest::mouseRelease(&overlay, Qt::LeftButton, Qt::NoModifier,
                      QPoint(1919, 1079));
  pump(&overlay);

  auto* toolbar = overlay.findChild<ui::ToolbarWidget*>();
  if (!toolbar) return -1;
  QTest::mouseClick(toolbar, Qt::LeftButton, Qt::NoModifier,
                    QPoint(qRound(18.5 + 29.0 * 5), 19));
  pump(&overlay);
  std::printf("  mosaic: toolbar visible=%d tool=%d\n",
              toolbar->isVisible() ? 1 : 0, toolbar->activeTool());

  QTest::mousePress(&overlay, Qt::LeftButton, Qt::NoModifier, QPoint(200, 200));
  counter.paints = 0;
  counter.dirtyPixels = 0;
  QElapsedTimer timer;
  timer.start();
  const int moves = 100;
  for (int i = 1; i <= moves; ++i) {
    QTest::mouseMove(&overlay, QPoint(200 + i * 4, 200 + (i * 3) % 160));
    pump(&overlay);
  }
  const qint64 ns = timer.nsecsElapsed();
  std::printf("  mosaic: paints=%d dirtyPixels=%lld\n", counter.paints,
              static_cast<long long>(counter.dirtyPixels));
  QTest::mouseRelease(&overlay, Qt::LeftButton, Qt::NoModifier,
                      QPoint(600, 300));
  overlay.close();
  return ns;
}

qint64 mosaicFlatten(const QImage& base) {
  core::AnnotationModel model;
  core::Shape shape;
  shape.type = core::ShapeType::Mosaic;
  shape.width = 4;
  shape.scale = 2.0;
  shape.points = {QPoint(400, 400), QPoint(520, 470)};
  model.addShape(shape);

  QElapsedTimer timer;
  timer.start();
  const int iterations = 20;
  for (int i = 0; i < iterations; ++i) {
    const QImage out = model.flatten(base);
    if (out.isNull()) return -1;
  }
  return timer.nsecsElapsed();
}

void pngSave(const QImage& image, const QString& dir) {
  struct Row {
    const char* label;
    int quality;
  };
  const Row rows[] = {{"default", -1}, {"L0", 0},  {"L1", 11}, {"L2", 21},
                      {"L3", 31},     {"L4", 41}, {"L6", 61}, {"L9", 91}};
  for (const Row& row : rows) {
    const QString path = dir + QStringLiteral("/bench-%1.png")
                                   .arg(QLatin1String(row.label));
    QElapsedTimer timer;
    timer.start();
    bool ok = false;
    if (row.quality < 0) {
      ok = image.save(path, "PNG");
    } else {
      QImageWriter writer(path, "PNG");
      writer.setCompression(row.quality);
      ok = writer.write(image);
    }
    const qint64 ns = timer.nsecsElapsed();
    QElapsedTimer decode;
    decode.start();
    const QImage back(path);
    const qint64 decodeNs = decode.nsecsElapsed();
    std::printf("png save %-8s %10.1f ms  %8.2f MiB  decode %7.1f ms  ok=%d\n",
                row.label, ns / 1e6, QFileInfo(path).size() / 1048576.0,
                decodeNs / 1e6, ok ? 1 : 0);
    std::fflush(stdout);
  }
}

int captureBench() {
  QElapsedTimer timer;
  int iterations = 0;
  qint64 ns = 0;
  qsizetype pixels = 0;
  for (; iterations < 20; ++iterations) {
    timer.restart();
    QString error;
    const auto captures = platform::captureDisplays(&error);
    ns += timer.nsecsElapsed();
    if (captures.isEmpty()) {
      std::printf("capture failed: %s\n", qPrintable(error));
      return 1;
    }
    pixels = 0;
    for (const auto& capture : captures) pixels += capture.image.sizeInBytes();
    if (iterations == 0) {
      for (const auto& capture : captures) {
        std::printf("display %s logical=%dx%d dpr=%g image=%dx%d\n",
                    qPrintable(capture.screen ? capture.screen->name()
                                              : QStringLiteral("?")),
                    capture.geometry.width(), capture.geometry.height(),
                    capture.dpr, capture.image.width(),
                    capture.image.height());
      }
    }
  }
  std::printf("capture %lld bytes  ", static_cast<long long>(pixels));
  report("captureDisplays", ns, iterations);

  QString error;
  const auto captures = platform::captureDisplays(&error);
  if (!captures.isEmpty()) {
    captures.first().image.save(QStringLiteral("bench-capture.png"), "PNG");
    std::printf("saved bench-capture.png %dx%d\n",
                captures.first().image.width(),
                captures.first().image.height());
  }
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  const bool capture = qEnvironmentVariableIsSet("STICKY_BENCH_CAPTURE");
  QApplication app(argc, argv);

  if (capture) return captureBench();

  std::printf("devicePixelRatio=%g\n", QApplication::primaryScreen()
                                            ? QApplication::primaryScreen()
                                                  ->devicePixelRatio()
                                            : 0.0);
  QImage screen;
  if (QFileInfo::exists(QStringLiteral("bench-capture.png"))) {
    screen.load(QStringLiteral("bench-capture.png"));
    std::printf("using real capture %dx%d\n", screen.width(),
                screen.height());
  }
  if (screen.isNull()) screen = noiseImage(3840, 2160);
  screen = screen.convertToFormat(QImage::Format_RGB32);
  report("overlay hover repaint (200 moves)", overlayHoverMoves(screen), 200);
  report("overlay mosaic drag (100 moves)", overlayMosaicDrag(screen), 100);
  report("mosaic flatten 4K (20x)", mosaicFlatten(screen), 20);

  QTemporaryDir dir;
  pngSave(screen, dir.path());
  return 0;
}
