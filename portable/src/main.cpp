#include <QApplication>
#include <QCoreApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QImageReader>
#include <QIcon>
#include <QTimer>

#include "platform/platform.h"
#include "ui/app_controller.h"

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  QApplication::setApplicationName(QStringLiteral("StickySnap"));
  QApplication::setApplicationDisplayName(QStringLiteral("StickySnap"));
  QApplication::setOrganizationName(QStringLiteral("CarlOpenLab"));
  QApplication::setOrganizationDomain(QStringLiteral("carlopenlab.github.io"));
  QApplication::setQuitOnLastWindowClosed(false);
  QApplication::setWindowIcon(QIcon(QStringLiteral(":/icons/app-icon.png")));

  QCommandLineParser parser;
  parser.addHelpOption();
  parser.addOption({QStringLiteral("test-data-dir"),
                    QStringLiteral("Use an isolated test profile without login-item changes."),
                    QStringLiteral("directory")});
  parser.addOption({QStringLiteral("capture"), QStringLiteral("Start a capture.")});
  parser.addOption({QStringLiteral("pin-clipboard"), QStringLiteral("Pin the clipboard.")});
  parser.addOption({QStringLiteral("check-runtime"), QStringLiteral("Check GUI and image plugins, then exit.")});
  parser.process(app);
  if (parser.isSet(QStringLiteral("test-data-dir"))) {
    const QString directory = parser.value(QStringLiteral("test-data-dir"));
    if (!QDir::isAbsolutePath(directory) || !QDir().mkpath(directory)) return 2;
    qputenv("STICKYSNAP_TEST_DATA_DIR", directory.toUtf8());
  }
  if (parser.isSet(QStringLiteral("check-runtime"))) {
    const auto formats = QImageReader::supportedImageFormats();
    return formats.contains("png") && formats.contains("jpeg") && formats.contains("gif") ? 0 : 2;
  }

  sticky::platform::configureApplication();

  sticky::ui::AppController controller;
  if (!controller.start()) return 0;

  // Developer hooks used by the local smoke test.
  const QStringList arguments = QCoreApplication::arguments();
  if (arguments.contains(QStringLiteral("--capture"))) {
    QTimer::singleShot(300, &controller,
                       &sticky::ui::AppController::startCapture);
  } else if (arguments.contains(QStringLiteral("--pin-clipboard"))) {
    QTimer::singleShot(300, &controller,
                       &sticky::ui::AppController::pinClipboard);
  }

  return app.exec();
}
