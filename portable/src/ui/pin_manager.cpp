#include "ui/pin_manager.h"

#include <QBuffer>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImageReader>
#include <QImageWriter>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScreen>
#include <QUuid>

#include <algorithm>
#include <limits>

#include "core/constants.h"
#include "core/session_store.h"
#include "platform/platform.h"

namespace sticky::ui {
namespace {

constexpr qsizetype kMaxPins = 200;
constexpr int kSaveDelayMs = 800;

bool supportedImageSize(const QSize& size) {
  return !size.isEmpty() &&
         static_cast<qint64>(size.width()) * size.height() <= core::kMaxImagePixels;
}

}  // namespace

PinManager::PinManager(QObject* parent) : QObject(parent) {
  saveTimer_.setSingleShot(true);
  connect(&saveTimer_, &QTimer::timeout, this, &PinManager::saveNow);
  writerPool_.setMaxThreadCount(2);
  qGuiApp->installEventFilter(this);
  connect(qGuiApp, &QCoreApplication::aboutToQuit, this, &PinManager::shutdown);
  for (QScreen* screen : QGuiApplication::screens()) watchScreen(screen);
  connect(qGuiApp, &QGuiApplication::screenAdded, this, [this](QScreen* screen) {
    watchScreen(screen);
    repositionPins();
  });
  connect(qGuiApp, &QGuiApplication::screenRemoved, this,
          [this](QScreen*) { repositionPins(); });
}

PinManager::~PinManager() { shutdown(); }

bool PinManager::eventFilter(QObject* watched, QEvent* event) {
  // QApplication closes windows before aboutToQuit, which would erase the session.
  if (watched == qGuiApp && event->type() == QEvent::Quit) shutdown();
  return QObject::eventFilter(watched, event);
}

bool PinManager::atCapacity() {
  if (shuttingDown_) return true;
  if (pins_.size() < kMaxPins) return false;
  emit limitReached();
  return true;
}

PinWindow* PinManager::createPin(const QImage& image, const QPoint& position) {
  if (image.isNull() || atCapacity()) return nullptr;
  collectWrites();
  if (!supportedImageSize(image.size()) ||
      image.sizeInBytes() > core::kMaxPendingImageBytes - pendingBytes_) {
    if (notifySink_) notifySink_(tr("图片过大或保存队列已满，请稍后再试。"));
    return nullptr;
  }
  const QString path = newImagePath(QStringLiteral("png"));
  if (path.isEmpty()) {
    emit persistFailed();
    return nullptr;
  }
  core::PinSession state;
  state.imagePath = path;
  state.position = clampPosition(position);
  state.dpr = image.devicePixelRatio() > 0 ? image.devicePixelRatio() : 1.0;
  auto* pin = new PinWindow(image, path, state);
  persistImage(image, path);
  addPinWindow(pin);
  markDirty();
  return pin;
}

void PinManager::persistImage(const QImage& image, const QString& path) {
  auto result = std::make_shared<PendingWrite>();
  result->bytes = image.sizeInBytes();
  pendingBytes_ += result->bytes;
  pendingWrites_.insert(path, result);
  writerPool_.start([this, image, path, result] {
    QSaveFile file(path);
    bool ok = file.open(QIODevice::WriteOnly);
    if (ok) {
      QImageWriter writer(&file, "png");
      writer.setCompression(11);
      ok = writer.write(image);
      if (ok) ok = file.commit();
      else file.cancelWriting();
    }
    result->status.store(ok ? 1 : -1);
    QMetaObject::invokeMethod(this, [this] {
      if (shuttingDown_) return;
      collectWrites();
      if (saveRequested_) saveNow();
    }, Qt::QueuedConnection);
  });
}

void PinManager::collectWrites() {
  for (auto it = pendingWrites_.begin(); it != pendingWrites_.end();) {
    const int status = it.value()->status.load();
    if (!status) { ++it; continue; }
    pendingBytes_ -= it.value()->bytes;
    if (status < 0) {
      failedImages_.insert(it.key());
      emit persistFailed();
    }
    it = pendingWrites_.erase(it);
  }
}

qreal PinManager::screenDpr(const QPoint& position) const {
  QScreen* screen = QGuiApplication::screenAt(position);
  if (!screen) screen = QGuiApplication::primaryScreen();
  const qreal dpr = screen ? screen->devicePixelRatio() : 1.0;
  return dpr > 0.0 ? dpr : 1.0;
}

PinWindow* PinManager::createAnimatedPin(const QByteArray& bytes,
                                         const QString& suffix,
                                         const QPoint& position) {
  if (bytes.isEmpty() || atCapacity()) return nullptr;
  if (bytes.size() > core::kMaxImageFileBytes) {
    if (notifySink_) notifySink_(tr("动图文件过大。"));
    return nullptr;
  }
  QBuffer buffer;
  buffer.setData(bytes);
  buffer.open(QIODevice::ReadOnly);
  QImageReader reader(&buffer);
  if (!reader.canRead() || !supportedImageSize(reader.size())) return nullptr;
  const QString format = suffix.toLower();
  if (format != QLatin1String("gif") && format != QLatin1String("apng") &&
      format != QLatin1String("webp")) return nullptr;
  const QString path = newImagePath(format);
  if (path.isEmpty() || !writeBytes(path, bytes)) {
    emit persistFailed();
    return nullptr;
  }
  core::PinSession state;
  state.imagePath = path;
  state.position = clampPosition(position);
  state.dpr = screenDpr(position);
  state.kind = core::PinKind::Animated;
  auto* pin = new PinWindow(QImage(), path, state);
  if (pin->exportImage().isNull()) {
    delete pin;
    QFile::remove(path);
    return nullptr;
  }
  addPinWindow(pin);
  markDirty();
  return pin;
}

PinWindow* PinManager::createTextPin(const QString& text, const QPoint& position) {
  if (text.trimmed().isEmpty() || atCapacity()) return nullptr;
  if (text.size() > core::kMaxTextChars) {
    if (notifySink_) notifySink_(tr("文本过长，最多支持 %1 个字符。").arg(core::kMaxTextChars));
    return nullptr;
  }
  const QString path = newImagePath(QStringLiteral("text.json"));
  QJsonObject sidecar;
  sidecar.insert(QLatin1String("text"), text);
  sidecar.insert(QLatin1String("fontSize"), 24);
  if (path.isEmpty() || !writeJson(path, sidecar)) {
    emit persistFailed();
    return nullptr;
  }
  core::PinSession state;
  state.imagePath = path;
  state.position = clampPosition(position);
  state.dpr = screenDpr(position);
  state.kind = core::PinKind::Text;
  auto* pin = new PinWindow(QImage(), path, state);
  if (pin->exportImage().isNull()) {
    delete pin;
    QFile::remove(path);
    if (notifySink_) notifySink_(tr("贴图内容无法渲染。"));
    return nullptr;
  }
  addPinWindow(pin);
  markDirty();
  return pin;
}

PinWindow* PinManager::createColorPin(const QColor& color, const QPoint& position) {
  if (!color.isValid() || atCapacity()) return nullptr;
  const QString path = newImagePath(QStringLiteral("color.json"));
  QJsonObject sidecar;
  sidecar.insert(QLatin1String("color"), color.name(QColor::HexRgb));
  sidecar.insert(QLatin1String("size"), 96);
  if (path.isEmpty() || !writeJson(path, sidecar)) {
    emit persistFailed();
    return nullptr;
  }
  core::PinSession state;
  state.imagePath = path;
  state.position = clampPosition(position);
  state.dpr = screenDpr(position);
  state.kind = core::PinKind::Color;
  auto* pin = new PinWindow(QImage(), path, state);
  if (pin->exportImage().isNull()) {
    delete pin;
    QFile::remove(path);
    if (notifySink_) notifySink_(tr("贴图内容无法渲染。"));
    return nullptr;
  }
  addPinWindow(pin);
  markDirty();
  return pin;
}

bool PinManager::writeBytes(const QString& path, const QByteArray& bytes) {
  QSaveFile file(path);
  if (!file.open(QIODevice::WriteOnly)) return false;
  if (file.write(bytes) != bytes.size()) { file.cancelWriting(); return false; }
  return file.commit();
}

bool PinManager::writeJson(const QString& path, const QJsonObject& object) {
  return writeBytes(path, QJsonDocument(object).toJson(QJsonDocument::Compact));
}

void PinManager::setNotifySink(std::function<void(const QString&)> sink) {
  notifySink_ = std::move(sink);
  for (PinWindow* pin : pins_) pin->setNotify(notifySink_);
}

void PinManager::addPinWindow(PinWindow* pin) {
  sessionActive_ = true;
  pins_.push_back(pin);
  pin->move(clampPosition(pin->pos(), pin->size()));
  pin->setGroupSource([this] { return groups(); });
  pin->setNotify(notifySink_);
  connect(pin, &PinWindow::changed, this, &PinManager::markDirty);
  connect(pin, &PinWindow::groupChanged, this, &PinManager::markDirty);
  connect(pin, &PinWindow::soloRequested, this,
          [this](PinWindow* solo) { setSolo(solo); });
  connect(pin, &PinWindow::closed, this, [this](PinWindow* closed) {
    pins_.removeAll(closed);
    closed->deleteLater();
    markDirty();
    emit pinsChanged();
  });
  pin->show();
  if (overlayActive_) pin->setOverlayMode(true);
  emit pinsChanged();
}

void PinManager::restore() {
  if (sessionActive_ || shuttingDown_) return;
  sessionActive_ = true;
  core::SessionStore store(platform::sessionIndexPath());
  QString error;
  const auto sessions = store.load(&error);
  if (!error.isEmpty() && sessions.isEmpty()) return;
  for (const auto& session : sessions) {
    if (pins_.size() >= kMaxPins) break;
    const QFileInfo source(session.imagePath);
    if (!source.isFile() || source.size() > core::kMaxImageFileBytes) continue;
    core::PinSession state = session;
    state.position = clampPosition(session.position);
    QImage image;
    if (session.kind == core::PinKind::Image) {
      QImageReader reader(session.imagePath);
      if (!supportedImageSize(reader.size())) continue;
      image = reader.read();
      if (image.isNull()) continue;
      image.setDevicePixelRatio(session.dpr);
    }
    auto* pin = new PinWindow(image, session.imagePath, state);
    if (pin->exportImage().isNull()) { delete pin; continue; }
    if (session.kind == core::PinKind::Image) pin->loadAnnotations();
    addPinWindow(pin);
  }
}

QStringList PinManager::groups() const {
  QStringList names;
  for (PinWindow* pin : pins_) {
    const QString group = pin->groupId();
    if (!group.isEmpty() && !names.contains(group)) names.append(group);
  }
  return names;
}

void PinManager::setGroupVisible(const QString& group, bool visible) {
  for (PinWindow* pin : pins_)
    if (pin->groupId() == group) pin->setVisible(visible);
}

void PinManager::closeGroup(const QString& group) {
  const auto copy = pins_;
  for (PinWindow* pin : copy) if (pin->groupId() == group) pin->close();
}

void PinManager::setSolo(PinWindow* soloPin) {
  for (PinWindow* pin : pins_) pin->setVisible(pin == soloPin);
  if (soloPin) soloPin->raise();
}

void PinManager::showAllPins() {
  for (PinWindow* pin : pins_) pin->setVisible(true);
}

void PinManager::hideAllPins() {
  for (PinWindow* pin : pins_) pin->setVisible(false);
}

void PinManager::closePin(PinWindow* pin) {
  if (pin) pin->close();
}

void PinManager::closeAll() {
  if (shuttingDown_) return;
  const auto copy = pins_;
  for (PinWindow* pin : copy) pin->close();
  markDirty();
  saveNow();
}

void PinManager::setOverlayActive(bool active) {
  overlayActive_ = active;
  for (PinWindow* pin : pins_) pin->setOverlayMode(active);
}

void PinManager::markDirty() {
  if (shuttingDown_) return;
  sessionActive_ = true;
  dirty_ = true;
  saveTimer_.start(kSaveDelayMs);
}

void PinManager::writeIndex() {
  QVector<core::PinSession> sessions;
  for (PinWindow* pin : pins_) {
    const auto state = pin->session();
    if (!failedImages_.contains(state.imagePath)) sessions.push_back(state);
  }
  QString error;
  if (!core::SessionStore(platform::sessionIndexPath()).save(sessions, &error)) {
    qWarning("StickySnap: failed to save session: %s", qPrintable(error));
    if (notifySink_) notifySink_(tr("贴图位置保存失败：%1").arg(error));
    return;
  }
  dirty_ = false;
  saveRequested_ = false;
}

void PinManager::saveNow() {
  saveTimer_.stop();
  if (!sessionActive_ || shuttingDown_) return;
  collectWrites();
  if (!dirty_) return;
  if (!pendingWrites_.isEmpty()) { saveRequested_ = true; return; }
  writeIndex();
}

void PinManager::shutdown() {
  if (shuttingDown_) return;
  shuttingDown_ = true;
  saveTimer_.stop();
  // Only shutdown waits; workers publish results without needing the GUI loop.
  writerPool_.waitForDone();
  collectWrites();
  if (sessionActive_ && dirty_) writeIndex();
  const auto copy = pins_;
  pins_.clear();
  for (PinWindow* pin : copy) {
    disconnect(pin, nullptr, this, nullptr);
    pin->close();
    delete pin;
  }
}

void PinManager::watchScreen(QScreen* screen) {
  connect(screen, &QScreen::geometryChanged, this,
          [this](const QRect&) { repositionPins(); });
  connect(screen, &QScreen::availableGeometryChanged, this,
          [this](const QRect&) { repositionPins(); });
}

void PinManager::repositionPins() {
  for (PinWindow* pin : pins_) {
    const QPoint position = clampPosition(pin->pos(), pin->size());
    if (position == pin->pos()) continue;
    pin->move(position);
    markDirty();
  }
}

QPoint PinManager::clampPosition(const QPoint& position, const QSize& size) const {
  QPoint best = position;
  qint64 distance = std::numeric_limits<qint64>::max();
  const int visibleWidth = std::min(40, std::max(1, size.width()));
  const int visibleHeight = std::min(40, std::max(1, size.height()));
  for (QScreen* screen : QGuiApplication::screens()) {
    const QRect area = screen->availableGeometry();
    if (area.isEmpty()) continue;
    const int left = area.left() - std::max(0, size.width() - visibleWidth);
    const int top = area.top() - std::max(0, size.height() - visibleHeight);
    const QPoint candidate(
        std::clamp(position.x(), left, std::max(left, area.right() - visibleWidth + 1)),
        std::clamp(position.y(), top, std::max(top, area.bottom() - visibleHeight + 1)));
    const qint64 dx = static_cast<qint64>(candidate.x()) - position.x();
    const qint64 dy = static_cast<qint64>(candidate.y()) - position.y();
    const qint64 current = qAbs(dx) + qAbs(dy);
    if (current < distance) { distance = current; best = candidate; }
  }
  return best;
}

QString PinManager::newImagePath(const QString& suffix) const {
  const QString directory = platform::pinImageDirectory();
  if (directory.isEmpty() || !QFileInfo(directory).isDir()) return {};
  return QDir(directory).filePath(
      QUuid::createUuid().toString(QUuid::WithoutBraces) + QLatin1Char('.') + suffix);
}

QStringList PinManager::unusedImagePaths() const {
  QSet<QString> referenced;
  const auto protect = [&referenced](const QString& path) {
    referenced.insert(QFileInfo(path).absoluteFilePath());
    referenced.insert(QFileInfo(path + QStringLiteral(".annotations.json")).absoluteFilePath());
  };
  for (PinWindow* pin : pins_) protect(pin->session().imagePath);
  for (auto it = pendingWrites_.cbegin(); it != pendingWrites_.cend(); ++it) protect(it.key());
  QString error;
  const auto saved = core::SessionStore(platform::sessionIndexPath()).load(&error);
  if (!error.isEmpty() && QFileInfo::exists(platform::sessionIndexPath())) return {};
  for (const auto& pin : saved) protect(pin.imagePath);
  static const QRegularExpression owned(
      QStringLiteral("^(?:[0-9]{8}-[0-9]{6}-[0-9]{3}-[0-9]+|[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12})\\.(?:png|gif|apng|webp|text\\.json|color\\.json)(?:\\.annotations\\.json)?$"));
  QStringList unused;
  const QDir directory(platform::pinImageDirectory());
  if (QFileInfo(directory.absolutePath()).isSymLink()) return {};
  for (const QFileInfo& file : directory.entryInfoList(QDir::Files | QDir::NoSymLinks)) {
    if (owned.match(file.fileName()).hasMatch() &&
        !referenced.contains(file.absoluteFilePath())) unused.append(file.absoluteFilePath());
  }
  return unused;
}

int PinManager::cleanupImages(const QStringList& paths) {
  const QStringList unused = unusedImagePaths();
  int removed = 0;
  for (const QString& path : paths) {
    if (unused.contains(path) && !QFileInfo(path).isSymLink() && QFile::remove(path)) ++removed;
  }
  return removed;
}

}  // namespace sticky::ui
