#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QMovie>
#include <QProcess>
#include <QScreen>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include "core/session_store.h"
#include "platform/platform.h"
#include "ui/pin_manager.h"

using namespace sticky;

class PinManagerTest : public QObject {
  Q_OBJECT

 private slots:
  void init();
  void cleanup();
  void unusedManagerDoesNotOverwriteSession();
  void shutdownFinishesPendingWritesAndRestores();
  void applicationExitPreservesSession_data();
  void applicationExitPreservesSession();
  void closeAllPersistsEmptySession();
  void automaticSaveDoesNotWaitForEncoding();
  void filenamesAreUnique();
  void failedCreationDoesNotEnterIndex();
  void failedIndexCommitPreservesFile();
  void unchangedRestorePreservesUnreadableIndex();
  void cleanupProtectsReferencedAndExternalFiles();
  void invalidAnimationIsRejected();
  void cleanupRefusesCorruptIndex();
  void workerFailureDoesNotEnterIndex();
  void animatedPinsPauseAndExportCurrentFrame();
  void positionsRemainOnARealScreen();

 private:
  std::unique_ptr<QTemporaryDir> directory_;
  QByteArray oldProfile_;
};

void PinManagerTest::init() {
  oldProfile_ = qgetenv("STICKYSNAP_TEST_DATA_DIR");
  directory_ = std::make_unique<QTemporaryDir>();
  QVERIFY(directory_->isValid());
  qputenv("STICKYSNAP_TEST_DATA_DIR", directory_->path().toUtf8());
}

void PinManagerTest::cleanup() {
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  if (oldProfile_.isNull()) qunsetenv("STICKYSNAP_TEST_DATA_DIR");
  else qputenv("STICKYSNAP_TEST_DATA_DIR", oldProfile_);
  directory_.reset();
}

void PinManagerTest::unusedManagerDoesNotOverwriteSession() {
  core::PinSession state;
  state.imagePath = directory_->filePath("existing.png");
  core::SessionStore store(platform::sessionIndexPath());
  QVERIFY(store.save({state}));
  { ui::PinManager unused; }
  QCOMPARE(store.load().size(), 1);
  QCOMPARE(store.load().first().imagePath, state.imagePath);
}

void PinManagerTest::shutdownFinishesPendingWritesAndRestores() {
  QImage image(800, 600, QImage::Format_ARGB32);
  image.fill(Qt::red);
  QString path;
  QPoint position;
  {
    ui::PinManager manager;
    auto* pin = manager.createPin(image, QPoint(70, 90));
    QVERIFY(pin);
    pin->setGroupId(QStringLiteral("test"));
    position = pin->pos();
    path = pin->session().imagePath;
    manager.shutdown();
    manager.shutdown();
    QVERIFY(manager.pins().isEmpty());
  }
  QVERIFY(QFile::exists(path));
  const auto saved = core::SessionStore(platform::sessionIndexPath()).load();
  QCOMPARE(saved.size(), 1);
  QCOMPARE(saved.first().groupId, QStringLiteral("test"));
  ui::PinManager restored;
  restored.restore();
  QCOMPARE(restored.pins().size(), 1);
  QCOMPARE(restored.pins().first()->exportImage().pixelColor(100, 100), QColor(Qt::red));
  QCOMPARE(restored.pins().first()->pos(), position);
}

void PinManagerTest::applicationExitPreservesSession_data() {
  QTest::addColumn<QString>("mode");
  QTest::newRow("quit-event") << QStringLiteral("quit");
  QTest::newRow("direct-exit") << QStringLiteral("exit");
}

void PinManagerTest::applicationExitPreservesSession() {
  QFETCH(QString, mode);
  QProcess process;
  process.start(QCoreApplication::applicationFilePath(),
                {QStringLiteral("--test-quit"), directory_->path(), mode});
  QVERIFY(process.waitForStarted());
  QVERIFY2(process.waitForFinished(15000), process.readAllStandardError().constData());
  QCOMPARE(process.exitStatus(), QProcess::NormalExit);
  QCOMPARE(process.exitCode(), 0);
  const auto saved = core::SessionStore(platform::sessionIndexPath()).load();
  QCOMPARE(saved.size(), 1);
  QCOMPARE(saved.first().groupId, QStringLiteral("exit-test"));
  QVERIFY(QFile::exists(saved.first().imagePath));
  ui::PinManager restored;
  restored.restore();
  QCOMPARE(restored.pins().size(), 1);
  QCOMPARE(restored.pins().first()->pos(), saved.first().position);
  QCOMPARE(restored.pins().first()->exportImage().pixelColor(100, 100), QColor(Qt::red));
}

void PinManagerTest::closeAllPersistsEmptySession() {
  ui::PinManager manager;
  QVERIFY(manager.createColorPin(Qt::blue, QPoint(30, 40)));
  manager.saveNow();
  QCOMPARE(core::SessionStore(platform::sessionIndexPath()).load().size(), 1);
  manager.closeAll();
  QVERIFY(manager.pins().isEmpty());
  QVERIFY(core::SessionStore(platform::sessionIndexPath()).load().isEmpty());
  manager.shutdown();
  QVERIFY(core::SessionStore(platform::sessionIndexPath()).load().isEmpty());
}

void PinManagerTest::automaticSaveDoesNotWaitForEncoding() {
  ui::PinManager manager;
  QImage image(3840, 2160, QImage::Format_RGB32);
  quint32 value = 1;
  for (int y = 0; y < image.height(); ++y) {
    auto* row = reinterpret_cast<QRgb*>(image.scanLine(y));
    for (int x = 0; x < image.width(); ++x) {
      value = value * 1664525u + 1013904223u;
      row[x] = 0xff000000u | (value & 0xffffffu);
    }
  }
  for (int i = 0; i < 4; ++i) QVERIFY(manager.createPin(image, QPoint(40, 40)));
  QElapsedTimer elapsed;
  elapsed.start();
  manager.saveNow();
  QVERIFY2(elapsed.elapsed() < 200, "ordinary saving must not wait for PNG workers");
  QTRY_COMPARE_WITH_TIMEOUT(core::SessionStore(platform::sessionIndexPath()).load().size(), 4, 15000);
}

void PinManagerTest::filenamesAreUnique() {
  ui::PinManager manager;
  QSet<QString> paths;
  QImage image(16, 16, QImage::Format_RGB32);
  image.fill(Qt::green);
  for (int i = 0; i < 20; ++i) {
    auto* pin = manager.createPin(image, QPoint(40, 40));
    QVERIFY(pin);
    paths.insert(pin->session().imagePath);
  }
  QCOMPARE(paths.size(), 20);
}

void PinManagerTest::failedCreationDoesNotEnterIndex() {
  const QString pins = platform::pinImageDirectory();
  QVERIFY(QDir(pins).removeRecursively());
  QFile obstruction(pins);
  QVERIFY(obstruction.open(QIODevice::WriteOnly));
  obstruction.close();
  ui::PinManager manager;
  QSignalSpy failures(&manager, &ui::PinManager::persistFailed);
  QVERIFY(!manager.createColorPin(Qt::blue, QPoint(40, 40)));
  QCOMPARE(failures.size(), 1);
  manager.shutdown();
  QVERIFY(!QFile::exists(platform::sessionIndexPath()));
}

void PinManagerTest::failedIndexCommitPreservesFile() {
  const QString index = platform::sessionIndexPath();
  QVERIFY(QDir().mkpath(index));
  // Declared before the manager: ~PinManager retries the commit and notifies,
  // so the sink's capture has to outlive it.
  QString message;
  ui::PinManager manager;
  QVERIFY(manager.createColorPin(Qt::red, QPoint(40, 40)));
  manager.setNotifySink([&message](const QString& text) { message = text; });
  manager.saveNow();
  QVERIFY(!message.isEmpty());
  QVERIFY(QFileInfo(index).isDir());
}

void PinManagerTest::unchangedRestorePreservesUnreadableIndex() {
  const QString index = platform::sessionIndexPath();
  const QByteArray original("invalid session contents\n");
  QFile file(index);
  QVERIFY(file.open(QIODevice::WriteOnly));
  QCOMPARE(file.write(original), original.size());
  file.close();
  { ui::PinManager manager; manager.restore(); }
  QVERIFY(file.open(QIODevice::ReadOnly));
  QCOMPARE(file.readAll(), original);
}

void PinManagerTest::cleanupProtectsReferencedAndExternalFiles() {
  ui::PinManager manager;
  auto* live = manager.createColorPin(Qt::red, QPoint(40, 40));
  QVERIFY(live);
  manager.saveNow();
  const QString unused = QDir(platform::pinImageDirectory()).filePath(
      "00000000-0000-0000-0000-000000000000.png");
  const QString foreign = QDir(platform::pinImageDirectory()).filePath("my-photo.png");
  const QString external = directory_->filePath("00000000-0000-0000-0000-000000000001.png");
  for (const QString& path : {unused, foreign, external}) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("test");
  }
  QCOMPARE(manager.unusedImagePaths(), QStringList{unused});
  QCOMPARE(manager.cleanupImages({unused, foreign, external, live->session().imagePath}), 1);
  QVERIFY(QFile::exists(foreign));
  QVERIFY(QFile::exists(external));
  QVERIFY(QFile::exists(live->session().imagePath));
  const QString link = QDir(platform::pinImageDirectory()).filePath(
      "00000000-0000-0000-0000-000000000002.png");
#ifdef Q_OS_WIN
  const bool linked = CreateSymbolicLinkW(reinterpret_cast<LPCWSTR>(link.utf16()),
      reinterpret_cast<LPCWSTR>(external.utf16()), SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE);
#else
  const bool linked = QFile::link(external, link);
#endif
  if (linked) {
    QVERIFY(!manager.unusedImagePaths().contains(link));
    QCOMPARE(manager.cleanupImages({link}), 0);
  }
}

void PinManagerTest::cleanupRefusesCorruptIndex() {
  const QString unused = QDir(platform::pinImageDirectory()).filePath(
      "00000000-0000-0000-0000-000000000000.png");
  QFile image(unused);
  QVERIFY(image.open(QIODevice::WriteOnly));
  image.write("test");
  image.close();
  QFile index(platform::sessionIndexPath());
  QVERIFY(index.open(QIODevice::WriteOnly));
  index.write("broken index\n");
  index.close();
  ui::PinManager manager;
  QVERIFY(manager.unusedImagePaths().isEmpty());
  QCOMPARE(manager.cleanupImages({unused}), 0);
  QVERIFY(QFile::exists(unused));
}

void PinManagerTest::workerFailureDoesNotEnterIndex() {
  ui::PinManager manager;
  QSignalSpy failures(&manager, &ui::PinManager::persistFailed);
  QImage image(3840, 2160, QImage::Format_RGB32);
  quint32 value = 7;
  for (int y = 0; y < image.height(); ++y) {
    auto* row = reinterpret_cast<QRgb*>(image.scanLine(y));
    for (int x = 0; x < image.width(); ++x) {
      value = value * 1664525u + 1013904223u;
      row[x] = 0xff000000u | (value & 0xffffffu);
    }
  }
  QVERIFY(manager.createPin(image, QPoint(40, 40)));
  QVERIFY(manager.createPin(image, QPoint(40, 40)));
  QImage small(16, 16, QImage::Format_RGB32);
  small.fill(Qt::red);
  auto* pending = manager.createPin(small, QPoint(40, 40));
  QVERIFY(pending);
  const QString failed = pending->session().imagePath;
  QVERIFY(QDir().mkpath(failed));
  manager.shutdown();
  QCOMPARE(failures.size(), 1);
  const auto saved = core::SessionStore(platform::sessionIndexPath()).load();
  QCOMPARE(saved.size(), 2);
  for (const auto& pin : saved) QVERIFY(pin.imagePath != failed);
}

void PinManagerTest::invalidAnimationIsRejected() {
  ui::PinManager manager;
  QVERIFY(!manager.createAnimatedPin("not a gif", "gif", QPoint(40, 40)));
  QVERIFY(manager.pins().isEmpty());
}

void PinManagerTest::animatedPinsPauseAndExportCurrentFrame() {
  const QByteArray gif = QByteArray::fromHex(
      "47494638396101000100800000ff00000000ff"
      "21ff0b4e45545343415045322e300301000000"
      "21f90400140000002c0000000001000100000202440100"
      "21f90400140000002c00000000010001000002024c01003b");
  ui::PinManager manager;
  auto* pin = manager.createAnimatedPin(gif, "gif", QPoint(40, 40));
  QVERIFY(pin);
  auto* movie = pin->findChild<QMovie*>();
  QVERIFY(movie);
  QTRY_COMPARE_WITH_TIMEOUT(movie->currentFrameNumber(), 1, 2000);
  QCOMPARE(pin->exportImage().pixelColor(0, 0), movie->currentImage().pixelColor(0, 0));
  QCOMPARE(pin->exportImage().pixelColor(0, 0), QColor(Qt::blue));
  manager.hideAllPins();
  QCOMPARE(movie->state(), QMovie::Paused);
  const int frame = movie->currentFrameNumber();
  QTest::qWait(250);
  QCOMPARE(movie->currentFrameNumber(), frame);
  manager.showAllPins();
  QCOMPARE(movie->state(), QMovie::Running);
  QTRY_VERIFY_WITH_TIMEOUT(movie->currentFrameNumber() != frame, 2000);
}

void PinManagerTest::positionsRemainOnARealScreen() {
  ui::PinManager manager;
  auto* pin = manager.createColorPin(Qt::blue, QPoint(90000, -90000));
  QVERIFY(pin);
  bool visible = false;
  for (QScreen* screen : QGuiApplication::screens()) {
    const QRect intersection = pin->geometry().intersected(screen->availableGeometry());
    if (intersection.width() >= 40 && intersection.height() >= 40) visible = true;
  }
  QVERIFY(visible);
}

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  QApplication::setQuitOnLastWindowClosed(false);
  const QStringList arguments = QCoreApplication::arguments();
  if (arguments.size() == 4 && arguments.at(1) == QLatin1String("--test-quit")) {
    qputenv("STICKYSNAP_TEST_DATA_DIR", arguments.at(2).toUtf8());
    ui::PinManager manager;
    QImage image(1920, 1080, QImage::Format_RGB32);
    image.fill(Qt::red);
    auto* pin = manager.createPin(image, QPoint(40, 40));
    if (!pin) return 2;
    pin->setGroupId(QStringLiteral("exit-test"));
    QTimer::singleShot(0, &app, [&] {
      pin->move(70, 90);
      if (arguments.at(3) == QLatin1String("exit")) QCoreApplication::exit();
      else QCoreApplication::quit();
    });
    return app.exec();
  }
  PinManagerTest test;
  return QTest::qExec(&test, argc, argv);
}
#include "pin_manager_test.moc"
