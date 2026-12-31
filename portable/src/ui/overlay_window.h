#pragma once

#include <QImage>
#include <QElapsedTimer>
#include <QTimer>
#include <QPoint>
#include <QRect>
#include <QRegion>
#include <QSize>
#include <QWidget>

#include <functional>

#include "core/annotation_model.h"
#include "core/selection_model.h"
#include "core/settings.h"
#include "platform/platform.h"

class QCloseEvent;
class QKeyEvent;
class QMouseEvent;
class QPaintEvent;
class QShowEvent;

namespace sticky::ui {

class ToolbarWidget;

// One frozen display with the selection, magnifier, and annotation toolbar.
// The session creates one overlay per display and closes them together.
class OverlayWindow : public QWidget {
  Q_OBJECT

 public:
  using CommitFn = std::function<void(const QImage&, const QPoint&)>;
  using ClosedFn = std::function<void()>;
  using FeedbackFn = std::function<void(const QString&)>;

  OverlayWindow(platform::DisplayCapture capture, const core::Settings& settings,
                CommitFn onCommit, ClosedFn onClosed,
                FeedbackFn feedback = FeedbackFn(),
                QWidget* parent = nullptr);
  ~OverlayWindow() override;

 protected:
  void paintEvent(QPaintEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;
  void mouseDoubleClickEvent(QMouseEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;
  void showEvent(QShowEvent* event) override;
  void closeEvent(QCloseEvent* event) override;

 private:
  QRect selectionImageRect() const;
  QPoint toImagePoint(const QPoint& widgetPoint) const;
  QPoint clampToWidget(const QPoint& widgetPoint) const;
  core::Shape makeShape(core::ShapeType type, const QPoint& imagePoint) const;

  void ensureAnnotationCache();
  void ensureDimmedBackground();
  // Repaints only what changed since the previous call. The frozen screen is
  // a full-window blit, so repainting it on every mouse move is what makes a
  // 4K overlay feel sluggish; the magnifier, hover frame and selection are
  // small regions on top of it.
  void scheduleRepaint(const QRegion& contentChanged = QRegion());
  void scheduleContentRepaint();
  enum class Region { Selection, Label, Hover, Magnifier, Hint };
  QRect currentRegion(Region region) const;
  QRect previewRegion() const;
  QRect selectionLabelRect(QString* text = nullptr) const;
  QRect magnifierBox(QPoint* labelTopLeft) const;
  QRect magnifierRegion() const;
  QRect hintBox() const;
  QString magnifierHex() const;
  void showToolbar();
  void hideToolbar();
  void updateHover(const QPoint& widgetPoint);

  void commitSelection();
  void copySelection();
  void ocrSelection();
  void saveSelection();
  void undoLastShape();
  void finishSession();

  void drawMagnifier(QPainter& painter);
  void drawHint(QPainter& painter);
  void drawSelectionLabel(QPainter& painter);
  void drawSelectionHandles(QPainter& painter, const QRect& sel);
  void drawPreview(QPainter& painter);
  void drawHover(QPainter& painter);
  void drawLabel(QPainter& painter, const QPoint& topLeft, const QString& text,
                 const QColor& background, const QColor& textColor,
                 int pointSize = 11) const;

  platform::DisplayCapture capture_;
  core::Settings settings_;
  core::SelectionModel selection_;
  core::AnnotationModel annotations_;
  QImage dimmed_;  // capture with the dim baked in, native pixels
  QImage annotatedCache_;
  bool cacheDirty_ = true;
  qint64 paintNanos_ = 0;
  qint64 paintCount_ = 0;
  QRect painted_[5];  // per Region, as handed to the last scheduleRepaint()
  QPoint cursor_;
  bool cursorValid_ = false;
  QRect hoverRect_;
  QElapsedTimer hoverQueried_;
  QTimer hoverTimer_;
  QPoint hoverPoint_;
  bool hoverCached_ = false;
  QPoint pressPos_;
  bool pressing_ = false;
  bool moved_ = false;
  bool pendingRepick_ = false;  // pressed outside the selection; a drag past
                                // the threshold restarts the selection
  bool drawing_ = false;
  bool toolbarHiddenForDrawing_ = false;
  core::Shape preview_;
  QImage mosaicPreviewCache_;
  QPoint mosaicPreviewOrigin_;  // image pixels, relative to the selection
  bool mosaicPreviewDirty_ = true;
  QRect lastPreviewRegion_;  // widget rect the live stroke covered last time

  ToolbarWidget* toolbar_ = nullptr;
  CommitFn onCommit_;
  ClosedFn onClosed_;
  FeedbackFn feedback_;
  bool committed_ = false;
  bool closedNotified_ = false;
  bool nativeConfigured_ = false;
};

}  // namespace sticky::ui
