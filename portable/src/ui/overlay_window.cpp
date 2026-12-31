#include "ui/overlay_window.h"

#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QFontMetrics>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>

#include <algorithm>

#include "core/annotation_style.h"
#include "ui/toolbar_widget.h"

namespace sticky::ui {
namespace {

constexpr int kMagnifierSamples = 9;
constexpr int kMagnifierScale = 12;
constexpr int kMagnifierSize = kMagnifierSamples * kMagnifierScale;

QColor hoverAccent() { return QColor(0x38, 0xE1, 0xCF); }
// The selection frame uses the brand blue (same accent as the toolbar).
QColor selectionAccent() { return QColor(0x2F, 0x6F, 0xED); }

Qt::CursorShape cursorForHandle(core::Handle handle) {
  switch (handle) {
    case core::Handle::NW:
    case core::Handle::SE:
      return Qt::SizeFDiagCursor;
    case core::Handle::NE:
    case core::Handle::SW:
      return Qt::SizeBDiagCursor;
    case core::Handle::N:
    case core::Handle::S:
      return Qt::SizeVerCursor;
    case core::Handle::E:
    case core::Handle::W:
      return Qt::SizeHorCursor;
    case core::Handle::Move:
      return Qt::SizeAllCursor;
    case core::Handle::None:
      break;
  }
  return Qt::CrossCursor;
}

// Box drawLabel() paints for a label; the dirty-rect tracking has to predict
// exactly the same geometry.
QRect labelBox(const QFont& base, const QPoint& topLeft, const QString& text,
               int pointSize) {
  QFont font = base;
  font.setPointSize(pointSize);
  font.setBold(true);
  const QFontMetrics metrics(font);
  return QRect(topLeft, QSize(metrics.horizontalAdvance(text) + 14,
                              metrics.height() + 8));
}

}  // namespace

OverlayWindow::OverlayWindow(platform::DisplayCapture capture,
                             const core::Settings& settings,
                             CommitFn onCommit, ClosedFn onClosed,
                             FeedbackFn feedback, QWidget* parent)
    : QWidget(parent),
      capture_(std::move(capture)),
      settings_(settings),
      onCommit_(std::move(onCommit)),
      onClosed_(std::move(onClosed)),
      feedback_(std::move(feedback)) {
  setWindowFlags(Qt::Window | Qt::FramelessWindowHint |
                 Qt::WindowStaysOnTopHint | Qt::NoDropShadowWindowHint);
  setAttribute(Qt::WA_DeleteOnClose, false);
  setMouseTracking(true);
  setFocusPolicy(Qt::StrongFocus);
  setCursor(Qt::CrossCursor);
  setGeometry(capture_.geometry);

  toolbar_ = new ToolbarWidget(ToolbarWidget::Overlay, this);
  toolbar_->setAccent(settings_.accent);
  toolbar_->hide();
  hoverTimer_.setSingleShot(true);
  connect(&hoverTimer_, &QTimer::timeout, this, [this] {
    if (isVisible() && cursorValid_ && !selection_.hasSelection() && !pressing_)
      updateHover(cursor_);
  });

  connect(toolbar_, &ToolbarWidget::toolChanged, this, [this](int tool) {
    if (tool < 0) {
      drawing_ = false;
      preview_ = {};
      mosaicPreviewCache_ = QImage();
      mosaicPreviewDirty_ = true;
    }
    scheduleContentRepaint();
  });
  connect(toolbar_, &ToolbarWidget::colorChanged, this,
          [this](int) { scheduleContentRepaint(); });
  connect(toolbar_, &ToolbarWidget::widthChanged, this,
          [this](int) { scheduleContentRepaint(); });
  connect(toolbar_, &ToolbarWidget::actionTriggered, this, [this](int action) {
    switch (action) {
      case ToolbarWidget::kUndo:
        undoLastShape();
        break;
      case ToolbarWidget::kPin:
        commitSelection();
        break;
      case ToolbarWidget::kCopy:
        copySelection();
        break;
      case ToolbarWidget::kOcr:
        ocrSelection();
        break;
      case ToolbarWidget::kSave:
        saveSelection();
        break;
      case ToolbarWidget::kCancel:
        finishSession();
        break;
    }
  });
}

OverlayWindow::~OverlayWindow() {
  if (qEnvironmentVariableIsSet("STICKY_DEBUG_REPAINT")) {
    qDebug("overlay paintEvent: %lld paints, %lld us total, %lld us each",
           static_cast<long long>(paintCount_),
           static_cast<long long>(paintNanos_ / 1000),
           static_cast<long long>(paintCount_ ? paintNanos_ / 1000 / paintCount_ : 0));
  }
}

void OverlayWindow::showEvent(QShowEvent* event) {
  QWidget::showEvent(event);
  if (nativeConfigured_) return;
  nativeConfigured_ = true;
  platform::configureOverlayWindow(this);
  activateWindow();
  setFocus(Qt::ActiveWindowFocusReason);
}

void OverlayWindow::closeEvent(QCloseEvent* event) {
  if (!closedNotified_) {
    closedNotified_ = true;
    if (onClosed_) onClosed_();
  }
  QWidget::closeEvent(event);
}

QRect OverlayWindow::selectionImageRect() const {
  const QRect selection = selection_.rect();
  if (selection.isEmpty()) return {};
  const qreal dpr = capture_.dpr > 0 ? capture_.dpr : 1.0;
  const QRect imageRect(qRound(selection.x() * dpr),
                        qRound(selection.y() * dpr),
                        qRound(selection.width() * dpr),
                        qRound(selection.height() * dpr));
  return imageRect.intersected(capture_.image.rect());
}

QPoint OverlayWindow::toImagePoint(const QPoint& widgetPoint) const {
  const qreal dpr = capture_.dpr > 0 ? capture_.dpr : 1.0;
  QPoint point(qRound(widgetPoint.x() * dpr), qRound(widgetPoint.y() * dpr));
  point.setX(std::clamp(point.x(), 0, capture_.image.width() - 1));
  point.setY(std::clamp(point.y(), 0, capture_.image.height() - 1));
  return point;
}

// The mouse is grabbed while dragging, so positions can land outside the
// window. A selection has to stay inside it: the crop, the preview clip and
// the adjust bounds all assume that, and a frame hanging off-screen is not
// what the size label promises either.
QPoint OverlayWindow::clampToWidget(const QPoint& widgetPoint) const {
  return QPoint(std::clamp(widgetPoint.x(), 0, std::max(0, width() - 1)),
                std::clamp(widgetPoint.y(), 0, std::max(0, height() - 1)));
}

core::Shape OverlayWindow::makeShape(core::ShapeType type,
                                     const QPoint& imagePoint) const {
  core::Shape shape;
  shape.type = type;
  shape.color = core::paletteColor(toolbar_->colorIndex());
  shape.width = core::kLineWidths[std::clamp(toolbar_->widthIndex(), 0, 2)];
  shape.scale = capture_.dpr > 0 ? capture_.dpr : 1.0;
  shape.points = {imagePoint};
  return shape;
}

void OverlayWindow::ensureDimmedBackground() {
  if (!dimmed_.isNull()) return;
  dimmed_ = capture_.image;
  QPainter painter(&dimmed_);  // detaches: dimmed_ is ours from here on
  const int dimAlpha = std::clamp(settings_.dimPercent, 10, 90) * 255 / 100;
  painter.fillRect(dimmed_.rect(), QColor(0, 0, 0, dimAlpha));
}

QRect OverlayWindow::currentRegion(Region region) const {
  const bool validSelection =
      selection_.hasSelection() && selection_.isValid();
  switch (region) {
    case Region::Selection:
      // Frame (2px pen) plus the 4px handle dots on every side.
      return validSelection ? selection_.rect().adjusted(-8, -8, 8, 8)
                            : QRect();
    case Region::Label:
      return validSelection ? selectionLabelRect() : QRect();
    case Region::Hover:
      return validSelection ? QRect() : hoverRect_.adjusted(-3, -3, 3, 3);
    case Region::Magnifier: {
      const bool overToolbar =
          toolbar_->isVisible() && toolbar_->geometry().contains(cursor_);
      return cursorValid_ && !overToolbar ? magnifierRegion() : QRect();
    }
    case Region::Hint:
      return !selection_.hasSelection() && !pressing_ ? hintBox() : QRect();
  }
  return {};
}

QRect OverlayWindow::previewRegion() const {
  if (!drawing_ || preview_.points.isEmpty()) return {};
  const QRect sel = selection_.rect();
  const qreal dpr = capture_.dpr > 0 ? capture_.dpr : 1.0;
  const QRect source = selectionImageRect();
  QRect imageRect;
  if (preview_.type == core::ShapeType::Mosaic && !source.isEmpty()) {
    // Exactly what the preview cache draws.
    imageRect = core::mosaicRegion(preview_, source.size());
  } else {
    // Conservative reach: the widest brush plus the arrow head.
    const qreal scale = preview_.scale > 0.0 ? preview_.scale : 1.0;
    const int reach = qCeil((8.0 + preview_.width * 4.0) * scale) + 3;
    QRect bounds;
    for (const QPoint& point : preview_.points) {
      bounds = bounds.united(QRect(point, QSize(1, 1)));
    }
    imageRect = bounds.adjusted(-reach, -reach, reach, reach)
                    .intersected(QRect(QPoint(0, 0), source.size()));
  }
  if (imageRect.isEmpty()) return {};
  // Selection-relative image pixels to widget pixels, rounded outwards.
  const QRect widget(
      QPoint(sel.left() + qFloor(imageRect.left() / dpr),
             sel.top() + qFloor(imageRect.top() / dpr)),
      QPoint(sel.left() + qCeil(imageRect.right() / dpr),
             sel.top() + qCeil(imageRect.bottom() / dpr)));
  return widget.intersected(sel.adjusted(-1, -1, 1, 1));
}

// Repaints what changed since the previous call: every overlay element whose
// rectangle appeared, moved or disappeared, plus whatever the caller says
// changed content inside a rectangle that is staying put. The frozen screen
// is a full-window blit, so repainting it on every mouse move is what makes
// a 4K overlay sluggish.
//
// Each element is diffed on its own: the magnifier sits inside the hover
// frame, and a diff of the two unions would call that "nothing changed".
void OverlayWindow::scheduleRepaint(const QRegion& contentChanged) {
  QRegion dirty = contentChanged;
  for (Region region : {Region::Selection, Region::Label, Region::Hover,
                        Region::Magnifier, Region::Hint}) {
    const QRect now = currentRegion(region);
    const QRect before = painted_[static_cast<int>(region)];
    if (now == before) continue;
    dirty += QRegion(now) + QRegion(before) - (QRegion(now) & QRegion(before));
    painted_[static_cast<int>(region)] = now;
  }
  if (!dirty.isEmpty()) update(dirty);
}

void OverlayWindow::scheduleContentRepaint() {
  QRegion changed = lastPreviewRegion_;
  for (Region region : {Region::Selection, Region::Label, Region::Hover,
                        Region::Magnifier, Region::Hint}) {
    changed += currentRegion(region);
  }
  lastPreviewRegion_ = QRect();
  scheduleRepaint(changed);
}

void OverlayWindow::paintEvent(QPaintEvent*) {
  QElapsedTimer paintTimer;
  if (qEnvironmentVariableIsSet("STICKY_DEBUG_REPAINT")) paintTimer.start();
  QPainter painter(this);
  painter.setRenderHint(QPainter::Antialiasing, false);
  painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
  const qreal dpr = capture_.dpr > 0 ? capture_.dpr : 1.0;

  // The frozen screen with the dim baked in: one 1:1 blit per paint instead
  // of a blit plus a full-screen alpha blend. The target is expressed as
  // image pixels / dpr so it lands on exactly the capture's device pixels.
  ensureDimmedBackground();
  painter.drawImage(QRectF(QPointF(0, 0), QSizeF(capture_.image.size()) / dpr),
                    dimmed_);

  const QRect sel = selection_.rect();
  const bool drawingMosaic =
      drawing_ && preview_.type == core::ShapeType::Mosaic;
  if (selection_.hasSelection() && selection_.isValid()) {
    const QRect source = selectionImageRect();
    // Same trick for the selection: source pixels map 1:1 onto the screen
    // whatever the display scale is, so text stays as sharp as captured.
    const QRectF target(QPointF(source.topLeft()) / dpr,
                        QSizeF(source.size()) / dpr);
    if (annotations_.empty()) {
      if (!source.isEmpty()) {
        painter.drawImage(target, capture_.image, QRectF(source));
      }
    } else {
      if (cacheDirty_) {
        // paintEvent is non-const; the cache is rebuilt here to keep the
        // committed strokes pixel-accurate (mosaic especially).
        ensureAnnotationCache();
      }
      if (!annotatedCache_.isNull()) {
        painter.drawImage(target, annotatedCache_);
      }
    }

    if (drawingMosaic) {
      // Show the real mosaic while dragging instead of brush outlines. Only
      // the block-aligned region the stroke can touch is rebuilt; the model
      // keeps the committed shapes so the layer order matches the result.
      if (mosaicPreviewDirty_ || mosaicPreviewCache_.isNull()) {
        mosaicPreviewCache_ = QImage();
        mosaicPreviewDirty_ = false;
        const QRect region =
            source.isEmpty() ? QRect()
                             : core::mosaicRegion(preview_, source.size());
        if (!region.isEmpty()) {
          core::AnnotationModel live;
          for (core::Shape shape : annotations_.shapes()) {
            for (QPoint& point : shape.points) point -= region.topLeft();
            live.addShape(std::move(shape));
          }
          core::Shape local = preview_;
          for (QPoint& point : local.points) point -= region.topLeft();
          live.addShape(std::move(local));
          mosaicPreviewCache_ = live.flatten(capture_.image.copy(
              QRect(source.topLeft() + region.topLeft(), region.size())));
          mosaicPreviewOrigin_ = region.topLeft();
        }
      }
      if (!mosaicPreviewCache_.isNull()) {
        painter.drawImage(
            QRectF(QPointF(source.topLeft() + mosaicPreviewOrigin_) / dpr,
                   QSizeF(mosaicPreviewCache_.size()) / dpr),
            mosaicPreviewCache_);
      }
    } else {
      drawPreview(painter);
    }

    painter.setPen(QPen(selectionAccent(), 2));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(sel.adjusted(0, 0, -1, -1));
    drawSelectionHandles(painter, sel);
    drawSelectionLabel(painter);
  } else {
    drawHover(painter);
  }

  const bool overToolbar =
      toolbar_->isVisible() &&
      toolbar_->hitsPanel(QPointF(cursor_ - toolbar_->pos()));
  const bool annotating =
      selection_.hasSelection() &&
      (toolbar_->activeTool() >= 0 || drawing_);
  if (cursorValid_ && !overToolbar && !annotating) drawMagnifier(painter);
  if (!selection_.hasSelection() && !pressing_) drawHint(painter);
  if (paintTimer.isValid()) {
    paintNanos_ += paintTimer.nsecsElapsed();
    ++paintCount_;
  }
}

// Eight grip dots on the selection border (corners + edge midpoints),
// matching the Windows reference implementation.
void OverlayWindow::drawSelectionHandles(QPainter& painter, const QRect& sel) {
  const int cx = (sel.left() + sel.right()) / 2;
  const int cy = (sel.top() + sel.bottom()) / 2;
  const QPoint pts[8] = {
      sel.topLeft(),  QPoint(cx, sel.top()),    sel.topRight(),
      QPoint(sel.left(), cy), QPoint(sel.right(), cy),
      sel.bottomLeft(), QPoint(cx, sel.bottom()), sel.bottomRight(),
  };
  painter.save();
  painter.setRenderHint(QPainter::Antialiasing, true);
  painter.setPen(QPen(selectionAccent(), 1));
  painter.setBrush(selectionAccent());
  for (const QPoint& pt : pts) painter.drawEllipse(pt, 4, 4);
  painter.restore();
}

void OverlayWindow::drawHover(QPainter& painter) {
  if (hoverRect_.isEmpty()) return;
  painter.setPen(QPen(hoverAccent(), 2));
  painter.setBrush(Qt::NoBrush);
  painter.drawRect(hoverRect_.adjusted(0, 0, -1, -1));
}

void OverlayWindow::drawPreview(QPainter& painter) {
  if (!drawing_ || preview_.points.isEmpty()) return;
  const qreal dpr = capture_.dpr > 0 ? capture_.dpr : 1.0;

  painter.save();
  painter.setRenderHint(QPainter::Antialiasing, true);
  painter.setClipRect(selection_.rect());
  painter.translate(selection_.rect().topLeft());
  painter.scale(1.0 / dpr, 1.0 / dpr);

  core::paintShape(painter, preview_);

  painter.restore();
}

QRect OverlayWindow::magnifierBox(QPoint* labelTopLeft) const {
  int x = cursor_.x() + 16;
  int y = cursor_.y() + 16;
  if (x + kMagnifierSize > width()) x = cursor_.x() - 16 - kMagnifierSize;
  if (y + kMagnifierSize > height()) y = cursor_.y() - 16 - kMagnifierSize;
  x = std::clamp(x, 0, std::max(0, width() - kMagnifierSize));
  y = std::clamp(y, 0, std::max(0, height() - kMagnifierSize));
  if (labelTopLeft) {
    const QPoint below(x, y + kMagnifierSize + 6);
    *labelTopLeft = below.y() < height() - 24 ? below : QPoint(x, y - 24);
  }
  return QRect(x, y, kMagnifierSize, kMagnifierSize);
}

QString OverlayWindow::magnifierHex() const {
  const QColor color = capture_.image.pixelColor(toImagePoint(cursor_));
  return QStringLiteral("#%1")
      .arg(QString::number(color.rgb() & 0xFFFFFF, 16)
               .toUpper()
               .rightJustified(6, QLatin1Char('0')));
}

QRect OverlayWindow::magnifierRegion() const {
  if (capture_.image.isNull()) return {};
  QPoint labelTopLeft;
  const QRect box = magnifierBox(&labelTopLeft);
  return box.united(labelBox(font(), labelTopLeft, magnifierHex(), 10))
      .adjusted(-2, -2, 2, 2);
}

void OverlayWindow::drawMagnifier(QPainter& painter) {
  const QPoint imagePoint = toImagePoint(cursor_);
  if (!capture_.image.rect().contains(imagePoint)) return;

  QImage patch(kMagnifierSamples, kMagnifierSamples,
               QImage::Format_ARGB32_Premultiplied);
  for (int y = 0; y < kMagnifierSamples; ++y) {
    for (int x = 0; x < kMagnifierSamples; ++x) {
      QPoint sample(imagePoint.x() + x - kMagnifierSamples / 2,
                    imagePoint.y() + y - kMagnifierSamples / 2);
      sample.setX(std::clamp(sample.x(), 0, capture_.image.width() - 1));
      sample.setY(std::clamp(sample.y(), 0, capture_.image.height() - 1));
      patch.setPixelColor(x, y, capture_.image.pixelColor(sample));
    }
  }
  const QImage enlarged = patch.scaled(kMagnifierSize, kMagnifierSize,
                                       Qt::IgnoreAspectRatio,
                                       Qt::FastTransformation);

  QPoint labelTopLeft;
  const QRect box = magnifierBox(&labelTopLeft);
  const int x = box.x();
  const int y = box.y();

  painter.drawImage(x, y, enlarged);
  painter.setPen(QPen(Qt::white, 1));
  painter.setBrush(Qt::NoBrush);
  painter.drawRect(x, y, kMagnifierSize - 1, kMagnifierSize - 1);

  const int midX = x + kMagnifierSize / 2;
  const int midY = y + kMagnifierSize / 2;
  painter.setPen(QPen(QColor(0, 0, 0, 180), 2));
  painter.drawLine(midX, y, midX, y + kMagnifierSize);
  painter.drawLine(x, midY, x + kMagnifierSize, midY);
  painter.setPen(QPen(Qt::white, 1));
  painter.drawLine(midX, y, midX, y + kMagnifierSize);
  painter.drawLine(x, midY, x + kMagnifierSize, midY);

  drawLabel(painter, labelTopLeft, magnifierHex(), QColor(0, 0, 0, 200),
            Qt::white, 10);
}

QRect OverlayWindow::selectionLabelRect(QString* text) const {
  const QRect sel = selection_.rect();
  const qreal dpr = capture_.dpr > 0 ? capture_.dpr : 1.0;
  const QString label = QStringLiteral("%1 × %2")
                            .arg(qRound(sel.width() * dpr))
                            .arg(qRound(sel.height() * dpr));
  const QSize box = labelBox(font(), QPoint(), label, 11).size();
  QPoint topLeft(sel.left(), sel.top() - box.height() - 4);
  // Inside the selection when there is no room above, or when the label would
  // cover the floating toolbar.
  if (topLeft.y() < 4 ||
      (toolbar_->isVisible() &&
       toolbar_->geometry().intersects(QRect(topLeft, box)))) {
    topLeft = QPoint(sel.left() + 6, sel.top() + 6);
  }
  if (text) *text = label;
  return QRect(topLeft, box);
}

void OverlayWindow::drawSelectionLabel(QPainter& painter) {
  QString text;
  const QRect box = selectionLabelRect(&text);
  drawLabel(painter, box.topLeft(), text, QColor(0, 0, 0, 190), Qt::white, 11);
}

QRect OverlayWindow::hintBox() const {
  const QString text = tr("拖拽选择区域 · 单击选择窗口 · Esc 取消");
  QFont font = this->font();
  font.setPointSize(12);
  font.setBold(true);
  const QFontMetrics metrics(font);
  const int width = metrics.horizontalAdvance(text) + 24;
  const int height = metrics.height() + 12;
  return QRect(QPoint((this->width() - width) / 2, 24), QSize(width, height));
}

void OverlayWindow::drawHint(QPainter& painter) {
  const QRect box = hintBox();
  QFont font = painter.font();
  font.setPointSize(12);
  font.setBold(true);

  painter.setPen(Qt::NoPen);
  painter.setBrush(QColor(0, 0, 0, 170));
  painter.drawRoundedRect(box, 8, 8);
  painter.setFont(font);
  painter.setPen(Qt::white);
  painter.drawText(box, Qt::AlignCenter, tr("拖拽选择区域 · 单击选择窗口 · Esc 取消"));
}

void OverlayWindow::drawLabel(QPainter& painter, const QPoint& topLeft,
                              const QString& text, const QColor& background,
                              const QColor& textColor, int pointSize) const {
  const QRect box = labelBox(font(), topLeft, text, pointSize);

  painter.save();
  painter.setPen(Qt::NoPen);
  painter.setBrush(background);
  painter.drawRoundedRect(box, 6, 6);
  QFont labelFont = font();
  labelFont.setPointSize(pointSize);
  labelFont.setBold(true);
  painter.setFont(labelFont);
  painter.setPen(textColor);
  painter.drawText(box, Qt::AlignCenter, text);
  painter.restore();
}

void OverlayWindow::ensureAnnotationCache() {
  if (!cacheDirty_) return;
  cacheDirty_ = false;
  annotatedCache_ = QImage();
  if (!selection_.isValid()) return;

  const QRect source = selectionImageRect();
  if (source.isEmpty()) return;

  const QImage crop = capture_.image.copy(source);
  annotatedCache_ = annotations_.flatten(crop);
  annotatedCache_.setDevicePixelRatio(capture_.dpr > 0 ? capture_.dpr : 1.0);
}

void OverlayWindow::mousePressEvent(QMouseEvent* event) {
  if (event->button() != Qt::LeftButton) {
    QWidget::mousePressEvent(event);
    return;
  }

  setFocus(Qt::MouseFocusReason);
  cursor_ = event->pos();
  cursorValid_ = true;
  pressPos_ = event->pos();
  moved_ = false;

  if (selection_.hasSelection() && selection_.isValid()) {
    const bool inside = selection_.rect().contains(event->pos());
    if (inside && toolbar_->activeTool() >= 0) {
      drawing_ = true;
      if (toolbar_->isVisible()) {
        toolbarHiddenForDrawing_ = true;
        toolbar_->hide();
      }
      const QPoint imagePoint =
          toImagePoint(event->pos()) - selectionImageRect().topLeft();
      preview_ = makeShape(
          static_cast<core::ShapeType>(toolbar_->activeTool()), imagePoint);
      mosaicPreviewCache_ = QImage();
      mosaicPreviewDirty_ = true;
      lastPreviewRegion_ = previewRegion();
      scheduleRepaint(lastPreviewRegion_);
      event->accept();
      return;
    }
    if (toolbar_->activeTool() < 0) {
      // Border/handles resize, inside moves, only when no tool is armed.
      const core::Handle hit = selection_.handleAt(event->pos());
      if (hit != core::Handle::None) {
        if (hit == core::Handle::Move) {
          selection_.beginMove(event->pos());
        } else {
          selection_.beginResize(hit, event->pos());
        }
        hideToolbar();
        setCursor(cursorForHandle(hit));
        scheduleRepaint();
        event->accept();
        return;
      }
      if (inside) {
        // Without an active tool, a click inside the selection keeps it intact.
        scheduleRepaint();
        event->accept();
        return;
      }
    }
    // Pressed outside: suspend; only a real drag restarts the selection.
    pendingRepick_ = true;
    event->accept();
    return;
  }

  annotations_.clear();
  cacheDirty_ = true;
  annotatedCache_ = QImage();
  drawing_ = false;
  hideToolbar();
  selection_.begin(event->pos());
  pressing_ = true;
  hoverRect_ = {};
  scheduleRepaint();
  event->accept();
}

void OverlayWindow::mouseMoveEvent(QMouseEvent* event) {
  cursor_ = event->pos();
  cursorValid_ = true;
  scheduleRepaint(currentRegion(Region::Magnifier));

  if (drawing_) {
    const QPoint imagePoint =
        toImagePoint(event->pos()) - selectionImageRect().topLeft();
    const bool twoPointShape =
        preview_.type == core::ShapeType::Rect ||
        preview_.type == core::ShapeType::Ellipse ||
        preview_.type == core::ShapeType::Arrow;
    if (twoPointShape) {
      if (preview_.points.size() < 2) {
        preview_.points.push_back(imagePoint);
      } else {
        preview_.points[1] = imagePoint;
      }
    } else if (preview_.points.isEmpty() ||
               preview_.points.last() != imagePoint) {
      preview_.points.push_back(imagePoint);
    }
    if (preview_.type == core::ShapeType::Mosaic) {
      mosaicPreviewDirty_ = true;
    }
    const QRect preview = previewRegion();
    scheduleRepaint(QRegion(lastPreviewRegion_).united(preview));
    lastPreviewRegion_ = preview;
    event->accept();
    return;
  }

  if (selection_.isAdjusting()) {
    const QRect before = selection_.rect();
    selection_.dragTo(event->pos(), rect());
    cacheDirty_ = true;
    annotatedCache_ = QImage();
    scheduleRepaint(QRegion(before).united(selection_.rect()));
    event->accept();
    return;
  }

  if (pendingRepick_) {
    // A real drag restarts the selection; a click in place keeps it.
    if ((event->pos() - pressPos_).manhattanLength() > 6) {
      pendingRepick_ = false;
      annotations_.clear();
      cacheDirty_ = true;
      annotatedCache_ = QImage();
      drawing_ = false;
      hideToolbar();
      selection_.begin(pressPos_);
      pressing_ = true;
      moved_ = true;  // a confirmed drag must not fall back to click-to-snap
      hoverRect_ = {};
      selection_.update(clampToWidget(event->pos()));
      setCursor(Qt::CrossCursor);
    }
    scheduleRepaint();
    event->accept();
    return;
  }

  if (pressing_) {
    selection_.update(clampToWidget(event->pos()));
    if ((event->pos() - pressPos_).manhattanLength() > 2) moved_ = true;
    scheduleRepaint();
    event->accept();
    return;
  }

  if (selection_.hasSelection() && toolbar_->activeTool() < 0) {
    setCursor(cursorForHandle(selection_.handleAt(event->pos())));
  } else if (!selection_.hasSelection()) {
    updateHover(event->pos());
    setCursor(Qt::CrossCursor);
  }
  scheduleRepaint();
  event->accept();
}

void OverlayWindow::mouseReleaseEvent(QMouseEvent* event) {
  if (event->button() != Qt::LeftButton) {
    QWidget::mouseReleaseEvent(event);
    return;
  }

  if (drawing_) {
    mouseMoveEvent(event);
    drawing_ = false;
    if (preview_.points.size() >= 1) {
      annotations_.addShape(preview_);
      cacheDirty_ = true;
    }
    preview_ = {};
    mosaicPreviewCache_ = QImage();
    mosaicPreviewDirty_ = true;
    if (toolbarHiddenForDrawing_) {
      toolbarHiddenForDrawing_ = false;
      toolbar_->show();
      toolbar_->raise();
      // The toolbar is translucent: the frozen screen under it has to be redrawn.
      scheduleRepaint(toolbar_->geometry());
    }
    scheduleContentRepaint();
    event->accept();
    return;
  }

  if (selection_.isAdjusting()) {
    mouseMoveEvent(event);
    selection_.endAdjust();
    setCursor(cursorForHandle(selection_.handleAt(event->pos())));
    if (selection_.isValid()) showToolbar();
    scheduleRepaint();
    event->accept();
    return;
  }

  if (pendingRepick_) {
    pendingRepick_ = false;  // released in place: keep the old selection
    scheduleRepaint();
    event->accept();
    return;
  }

  if (!pressing_) {
    QWidget::mouseReleaseEvent(event);
    return;
  }

  selection_.update(clampToWidget(event->pos()));
  pressing_ = false;
  selection_.finish();

  if (!selection_.isValid()) {
    if (!moved_) {
      hoverCached_ = false;
      hoverQueried_.invalidate();
      updateHover(event->pos());
      if (!hoverRect_.isNull()) {
        selection_.setRect(hoverRect_);
      } else {
        selection_.reset();
      }
    } else {
      selection_.reset();
    }
  }

  if (selection_.isValid()) {
    annotations_.clear();
    cacheDirty_ = true;
    annotatedCache_ = QImage();
    showToolbar();
  } else {
    hideToolbar();
  }
  scheduleRepaint();
  event->accept();
}

void OverlayWindow::mouseDoubleClickEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && selection_.isValid() &&
      toolbar_->activeTool() < 0 &&
      selection_.handleAt(event->pos()) == core::Handle::Move) {
    commitSelection();
    event->accept();
    return;
  }
  QWidget::mouseDoubleClickEvent(event);
}

void OverlayWindow::keyPressEvent(QKeyEvent* event) {
  const bool command = event->modifiers().testFlag(Qt::ControlModifier) ||
                       event->modifiers().testFlag(Qt::MetaModifier);

  switch (event->key()) {
    case Qt::Key_Return:
    case Qt::Key_Enter:
      commitSelection();
      event->accept();
      return;
    case Qt::Key_Escape:
      finishSession();
      event->accept();
      return;
    case Qt::Key_C:
      if (command) {
        copySelection();
        event->accept();
        return;
      }
      break;
    case Qt::Key_Z:
      if (command) {
        undoLastShape();
        event->accept();
        return;
      }
      break;
    default:
      break;
  }
  QWidget::keyPressEvent(event);
}

void OverlayWindow::updateHover(const QPoint& widgetPoint) {
  if (hoverCached_ && hoverPoint_ == widgetPoint) return;
  if (hoverQueried_.isValid() && hoverQueried_.elapsed() < 50) {
    if (!hoverTimer_.isActive()) hoverTimer_.start(50 - int(hoverQueried_.elapsed()));
    if (!hoverRect_.contains(widgetPoint)) { hoverRect_ = {}; scheduleRepaint(); }
    return;
  }
  hoverTimer_.stop();
  hoverPoint_ = widgetPoint;
  hoverCached_ = true;
  const QRect window = platform::windowAt(mapToGlobal(widgetPoint));
  QRect hover = window;
  if (settings_.elementSnap) {
    // 元素矩形比所在窗口更小（或窗口检测为空）时优先吸附元素。
    const QRect element = platform::uiElementAt(mapToGlobal(widgetPoint));
    if (!element.isNull() &&
        (window.isNull() || (window.contains(element) && element != window))) {
      hover = element;
    }
  }
  hoverQueried_.start();
  const QRect local = hover.translated(-capture_.geometry.topLeft())
                          .intersected(rect());
  if (local != hoverRect_) {
    hoverRect_ = local;
    scheduleRepaint();
  }
}

void OverlayWindow::showToolbar() {
  if (!selection_.isValid()) return;
  const QRect sel = selection_.rect();
  const int toolbarWidth = toolbar_->width();
  const int toolbarHeight = toolbar_->height();
  constexpr int kGap = 8;
  constexpr int kMargin = 8;

  const int maxX = std::max(kMargin, width() - toolbarWidth - kMargin);
  const int maxY = std::max(kMargin, height() - toolbarHeight - kMargin);
  const int alignRightX =
      std::clamp(sel.right() - toolbarWidth + 1, kMargin, maxX);
  const int alignBottomY =
      std::clamp(sel.bottom() - toolbarHeight + 1, kMargin, maxY);

  int x = alignRightX;
  int y = alignBottomY;

  if (sel.bottom() + kGap + toolbarHeight <= height() - kMargin) {
    // 首选：选区正下方（右对齐），不遮挡选区。
    x = alignRightX;
    y = sel.bottom() + kGap;
  } else if (sel.top() - kGap - toolbarHeight >= kMargin) {
    // 次选：选区正上方（右下角贴边截图时避免遮挡选区）。
    x = alignRightX;
    y = sel.top() - kGap - toolbarHeight;
  } else if (sel.left() - kGap - toolbarWidth >= kMargin) {
    // 第三：选区左侧（贴右边且几乎顶天立地时）。
    x = sel.left() - kGap - toolbarWidth;
    y = alignBottomY;
  } else if (sel.right() + kGap + toolbarWidth <= width() - kMargin) {
    // 第四：选区右侧（贴左边且几乎顶天立地时）。
    x = sel.right() + kGap;
    y = alignBottomY;
  } else {
    // 兜底（全屏/近全屏选区）：贴右下角内侧，可拖动工具栏且绘制时自动隐藏。
    x = std::clamp(sel.right() - toolbarWidth - kMargin, kMargin, maxX);
    y = std::clamp(sel.bottom() - toolbarHeight - kMargin, kMargin, maxY);
  }

  toolbarHiddenForDrawing_ = false;
  toolbar_->move(x, y);
  toolbar_->show();
  toolbar_->raise();
  // The toolbar is translucent: the frozen screen under it has to be redrawn.
  scheduleRepaint(toolbar_->geometry());
}

void OverlayWindow::hideToolbar() {
  if (!toolbar_) return;
  const QRect covered = toolbar_->geometry();
  toolbarHiddenForDrawing_ = false;
  toolbar_->deactivateTool();
  toolbar_->hide();
  scheduleRepaint(covered);
}

void OverlayWindow::undoLastShape() {
  if (!annotations_.undo()) return;
  cacheDirty_ = true;
  scheduleContentRepaint();
}

void OverlayWindow::commitSelection() {
  if (committed_ || !selection_.isValid()) return;
  const QRect source = selectionImageRect();
  if (source.isEmpty()) return;

  QImage result = annotations_.flatten(capture_.image.copy(source));
  result.setDevicePixelRatio(capture_.dpr > 0 ? capture_.dpr : 1.0);
  const QPoint globalPosition =
      capture_.geometry.topLeft() + selection_.rect().topLeft();

  committed_ = true;
  if (onCommit_) onCommit_(result, globalPosition);
  finishSession();
}

void OverlayWindow::copySelection() {
  if (committed_ || !selection_.isValid()) return;
  const QRect source = selectionImageRect();
  if (source.isEmpty()) return;

  QImage result = annotations_.flatten(capture_.image.copy(source));
  result.setDevicePixelRatio(capture_.dpr > 0 ? capture_.dpr : 1.0);
  QApplication::clipboard()->setImage(result);
  finishSession();
}

void OverlayWindow::ocrSelection() {
  if (committed_ || !selection_.isValid()) return;
  const QRect source = selectionImageRect();
  if (source.isEmpty()) return;

  QImage result = annotations_.flatten(capture_.image.copy(source));
  committed_ = true;  // OCR 期间冻结会话，避免重复触发
  QPointer<OverlayWindow> guard(this);
  platform::ocrText(result, [guard, this](const QString& text,
                                          const QString& error) {
    if (!guard) return;  // 会话在等待 OCR 结果期间被关闭
    if (error.isEmpty() && !text.isEmpty()) {
      QApplication::clipboard()->setText(text);
      finishSession();
      if (feedback_) {
        feedback_(QObject::tr("已复制识别的文字（%1 个字符）。").arg(text.size()));
      }
      return;
    }
    committed_ = false;  // 允许重试
    if (feedback_) {
      feedback_(error.isEmpty() ? QObject::tr("没有识别到文字。") : error);
    }
  });
}

void OverlayWindow::saveSelection() {
  if (committed_ || !selection_.isValid()) return;
  const QRect source = selectionImageRect();
  if (source.isEmpty()) return;

  const QString suggested =
      QStringLiteral("StickySnap-%1.png")
          .arg(QDateTime::currentDateTime().toString(
              QStringLiteral("yyyyMMdd-HHmmss")));
  const QString path = QFileDialog::getSaveFileName(
      this, tr("保存截图"), suggested,
      tr("PNG 图片 (*.png);;JPEG 图片 (*.jpg)"));
  if (path.isEmpty()) return;

  QImage result = annotations_.flatten(capture_.image.copy(source));
  QString target = path;
  if (QFileInfo(target).suffix().isEmpty()) target += QStringLiteral(".png");
  if (!result.save(target)) {
    qWarning("StickySnap: failed to save capture to %s", qPrintable(target));
    return;
  }
  finishSession();
}

void OverlayWindow::finishSession() {
  if (closedNotified_) return;
  closedNotified_ = true;
  if (onClosed_) onClosed_();
}

}  // namespace sticky::ui
