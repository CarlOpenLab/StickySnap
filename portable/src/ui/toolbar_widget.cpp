#include "ui/toolbar_widget.h"

#include <QGuiApplication>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScreen>
#include <QStringList>
#include <QToolTip>

#include <algorithm>

#include "core/annotation_style.h"

namespace sticky::ui {
namespace {

constexpr qreal kColorPanelWidth = 290.0;
constexpr qreal kRowHeight = 37.0;
constexpr qreal kRowGap = 5.0;
constexpr qreal kRowTwoTop = kRowHeight + kRowGap;
constexpr qreal kToolbarHeight = kRowTwoTop + kRowHeight;

constexpr qreal kBorder = 1.0;
constexpr qreal kPadding = 4.5;
constexpr qreal kDragGripWidth = 10.0;
constexpr qreal kButton = 26.0;
constexpr qreal kIconSize = 16.0;
constexpr qreal kGap = 3.0;
constexpr qreal kColorButton = 18.0;
constexpr qreal kWidthButton = 24.0;
constexpr qreal kColorDot = 13.0;
constexpr qreal kSeparatorWidth = 1.0;
constexpr qreal kSeparatorMargin = 4.0;
constexpr qreal kSeparatorInset = 3.0;
constexpr qreal kPanelRadius = 10.0;
constexpr qreal kButtonRadius = 6.5;

const QColor kPanelColor(0x16, 0x1A, 0x22, 246);
const QColor kPanelBorder(255, 255, 255, 36);
const QColor kSeparatorColor(255, 255, 255, 34);
const QColor kGripDotColor(255, 255, 255, 86);
const QColor kIconColor(0xD4, 0xDA, 0xE5);
const QColor kDotColor(0xE8, 0xEA, 0xED);
const QColor kHoverColor(255, 255, 255, 26);

}  // namespace

ToolbarWidget::ToolbarWidget(Mode mode, QWidget* parent)
    : QWidget(parent), mode_(mode) {
  setAttribute(Qt::WA_TranslucentBackground);
  setAttribute(Qt::WA_NoSystemBackground);
  setMouseTracking(true);
  setFocusPolicy(Qt::NoFocus);

  // relayout() 依模式计算行宽并 setFixedSize。
  relayout();
}

void ToolbarWidget::relayout() {
  buttons_.clear();
  separators_.clear();

  auto add = [this](const QRectF& rect, Kind kind, int id,
                    const QString& tooltip) {
    buttons_.push_back(Button{rect, kind, id, tooltip});
  };

  const qreal contentLeft = kBorder + kPadding;
  const qreal contentTop = kBorder + kPadding;
  const qreal separatorTop = contentTop + kSeparatorInset;
  const qreal separatorHeight = kButton - 2 * kSeparatorInset;
  const auto addSeparator = [this, separatorHeight](qreal x, qreal top) {
    separators_.push_back(QRectF(x + kSeparatorMargin, top, kSeparatorWidth,
                                 separatorHeight));
  };

  // 左侧 6 点拖动手柄：全屏或角落截图时可自由拖开工具栏。
  qreal x = contentLeft;
  dragGripRect_ = QRectF(x, contentTop, kDragGripWidth, kButton);
  x += kDragGripWidth + kGap;

  const QStringList toolNames = {
      tr("矩形"), tr("椭圆"), tr("箭头"), tr("画笔"), tr("荧光笔"), tr("马赛克")};
  for (int i = 0; i < 6; ++i) {
    add(QRectF(x, contentTop, kButton, kButton), Kind::Tool, i,
        toolNames.value(i));
    x += kButton;
    if (i < 5) x += kGap;
  }

  x += kGap;
  addSeparator(x, separatorTop);
  x += kSeparatorMargin * 2 + kSeparatorWidth + kGap;

  add(QRectF(x, contentTop, kButton, kButton), Kind::Action, kUndo,
      tr("撤销"));
  x += kButton;

  x += kGap;
  addSeparator(x, separatorTop);
  x += kSeparatorMargin * 2 + kSeparatorWidth + kGap;

  if (mode_ == Mode::Pin) {
    // 贴图标注模式：撤销 + 完成两个动作即可。
    add(QRectF(x, contentTop, kButton, kButton), Kind::Action, kDone,
        tr("完成标注"));
    x += kButton;
  } else {
    const int actionIds[] = {kPin, kCopy, kOcr, kSave, kCancel};
    const QStringList actionNames = {tr("贴图"), tr("复制"), tr("OCR 文字"),
                                     tr("保存"), tr("取消")};
    for (int i = 0; i < 5; ++i) {
      add(QRectF(x, contentTop, kButton, kButton), Kind::Action, actionIds[i],
          actionNames.value(i));
      x += kButton;
      if (i < 4) x += kGap;
    }
  }

  rowOneWidth_ = x + kBorder + kPadding;
  setFixedSize(static_cast<int>(std::max(rowOneWidth_, kColorPanelWidth)),
               static_cast<int>(kToolbarHeight));

  const qreal rowTwoContentTop = kRowTwoTop + kBorder + kPadding;
  const qreal rowTwoSeparatorTop = rowTwoContentTop + kSeparatorInset;
  x = contentLeft;
  for (int i = 0; i < 9; ++i) {
    add(QRectF(x, rowTwoContentTop, kColorButton, kButton), Kind::Color, i,
        tr("颜色 %1").arg(i + 1));
    x += kColorButton;
    if (i < 8) x += kGap;
  }

  x += kGap;
  addSeparator(x, rowTwoSeparatorTop);
  x += kSeparatorMargin * 2 + kSeparatorWidth + kGap;

  for (int i = 0; i < 3; ++i) {
    add(QRectF(x, rowTwoContentTop, kWidthButton, kButton), Kind::Width, i,
        tr("粗细 %1").arg(i + 1));
    x += kWidthButton;
    if (i < 2) x += kGap;
  }
}

QRectF ToolbarWidget::rowOnePanelRect() const {
  return QRectF(0.5, 0.5, rowOneWidth_ - 1.0, kRowHeight - 1.0);
}

QRectF ToolbarWidget::rowTwoPanelRect() const {
  return QRectF(0.5, kRowTwoTop + 0.5, kColorPanelWidth - 1.0,
                kRowHeight - 1.0);
}

bool ToolbarWidget::hitsPanel(const QPointF& position) const {
  return rowOnePanelRect().contains(position) ||
         rowTwoPanelRect().contains(position);
}

int ToolbarWidget::hitTest(const QPointF& position) const {
  for (qsizetype i = 0; i < buttons_.size(); ++i) {
    if (buttons_.at(i).rect.contains(position)) return static_cast<int>(i);
  }
  return -1;
}

void ToolbarWidget::deactivateTool() {
  if (activeTool_ == -1) return;
  activeTool_ = -1;
  update();
  emit toolChanged(-1);
}

void ToolbarWidget::setAccent(const QColor& accent) {
  accent_ = accent;
  update();
}

void ToolbarWidget::mousePressEvent(QMouseEvent* event) {
  if (event->button() != Qt::LeftButton) {
    QWidget::mousePressEvent(event);
    return;
  }

  const int index = hitTest(event->position());
  if (index < 0) {
    if (hitsPanel(event->position())) {
      dragging_ = true;
      dragStartGlobal_ = event->globalPosition().toPoint();
      dragStartPos_ = pos();
      setCursor(Qt::ClosedHandCursor);
      event->accept();
      return;
    }
    // 点击两行面板外的透明空隙时透传给底层画布。
    event->ignore();
    return;
  }

  const Button& button = buttons_.at(index);
  switch (button.kind) {
    case Kind::Tool:
      activeTool_ = activeTool_ == button.id ? -1 : button.id;
      emit toolChanged(activeTool_);
      break;
    case Kind::Color:
      colorIndex_ = button.id;
      emit colorChanged(colorIndex_);
      break;
    case Kind::Width:
      widthIndex_ = button.id;
      emit widthChanged(widthIndex_);
      break;
    case Kind::Action:
      emit actionTriggered(button.id);
      break;
  }
  update();
  event->accept();
}

void ToolbarWidget::mouseMoveEvent(QMouseEvent* event) {
  if (dragging_) {
    const QPoint delta = event->globalPosition().toPoint() - dragStartGlobal_;
    QPoint next = dragStartPos_ + delta;
    constexpr int kMargin = 4;
    if (!isWindow() && parentWidget()) {
      const QRect bounds = parentWidget()->rect();
      const int maxX = std::max(kMargin, bounds.width() - width() - kMargin);
      const int maxY = std::max(kMargin, bounds.height() - height() - kMargin);
      next.setX(std::clamp(next.x(), kMargin, maxX));
      next.setY(std::clamp(next.y(), kMargin, maxY));
    } else if (QScreen* screen =
                   QGuiApplication::screenAt(event->globalPosition().toPoint())) {
      const QRect bounds = screen->availableGeometry();
      const int minX = bounds.left() + kMargin;
      const int maxX = std::max(minX, bounds.right() - width() - kMargin);
      const int minY = bounds.top() + kMargin;
      const int maxY = std::max(minY, bounds.bottom() - height() - kMargin);
      next.setX(std::clamp(next.x(), minX, maxX));
      next.setY(std::clamp(next.y(), minY, maxY));
    }
    move(next);
    event->accept();
    return;
  }

  const int index = hitTest(event->position());
  if (index != hoveredButton_) {
    hoveredButton_ = index;
    update();
  }
  if (index >= 0) {
    setCursor(Qt::PointingHandCursor);
    QToolTip::showText(event->globalPosition().toPoint(),
                       buttons_.at(index).tooltip, this);
  } else if (hitsPanel(event->position())) {
    setCursor(Qt::OpenHandCursor);
    if (dragGripRect_.contains(event->position())) {
      QToolTip::showText(event->globalPosition().toPoint(),
                         tr("拖动移动工具栏"), this);
    } else {
      QToolTip::hideText();
    }
  } else {
    unsetCursor();
    QToolTip::hideText();
  }
  QWidget::mouseMoveEvent(event);
}

void ToolbarWidget::mouseReleaseEvent(QMouseEvent* event) {
  if (dragging_ && event->button() == Qt::LeftButton) {
    dragging_ = false;
    setCursor(hitsPanel(event->position()) ? Qt::OpenHandCursor
                                           : Qt::ArrowCursor);
    event->accept();
    return;
  }
  QWidget::mouseReleaseEvent(event);
}

void ToolbarWidget::leaveEvent(QEvent* event) {
  hoveredButton_ = -1;
  if (!dragging_) unsetCursor();
  QToolTip::hideText();
  update();
  QWidget::leaveEvent(event);
}

void ToolbarWidget::paintDragGrip(QPainter& painter) const {
  painter.save();
  painter.setPen(Qt::NoPen);
  painter.setBrush(kGripDotColor);
  const qreal cx = dragGripRect_.center().x();
  const qreal cy = dragGripRect_.center().y();
  constexpr qreal dx = 2.0;
  constexpr qreal dy = 3.8;
  constexpr qreal r = 1.05;
  for (int row = -1; row <= 1; ++row) {
    painter.drawEllipse(QPointF(cx - dx, cy + row * dy), r, r);
    painter.drawEllipse(QPointF(cx + dx, cy + row * dy), r, r);
  }
  painter.restore();
}

void ToolbarWidget::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  painter.setRenderHint(QPainter::Antialiasing, true);

  const auto paintPanel = [&painter](const QRectF& panel) {
    painter.setPen(QPen(kPanelBorder, 1.0));
    painter.setBrush(kPanelColor);
    painter.drawRoundedRect(panel, kPanelRadius, kPanelRadius);
  };
  paintPanel(rowOnePanelRect());
  paintPanel(rowTwoPanelRect());

  paintDragGrip(painter);

  painter.setPen(Qt::NoPen);
  painter.setBrush(kSeparatorColor);
  for (const QRectF& separator : separators_) {
    painter.drawRect(separator);
  }

  for (qsizetype i = 0; i < buttons_.size(); ++i) {
    paintButton(painter, buttons_.at(i), static_cast<int>(i) == hoveredButton_);
  }
}

void ToolbarWidget::paintButton(QPainter& painter, const Button& button,
                                bool hovered) const {
  const bool selected =
      (button.kind == Kind::Tool && button.id == activeTool_) ||
      (button.kind == Kind::Color && button.id == colorIndex_) ||
      (button.kind == Kind::Width && button.id == widthIndex_);
  const QPointF center = button.rect.center();

  if (button.kind == Kind::Color) {
    const qreal radius = kColorDot / 2.0;
    if (selected) {
      painter.setPen(QPen(Qt::white, 2));
      painter.setBrush(Qt::NoBrush);
      painter.drawEllipse(center, radius + 2.5, radius + 2.5);
    }
    const QColor color = core::paletteColor(button.id);
    painter.setPen(color.lightness() > 200 ? QColor(0, 0, 0, 80) : Qt::NoPen);
    painter.setBrush(color);
    painter.drawEllipse(center, radius, radius);
    return;
  }

  if (button.kind == Kind::Width) {
    // 粗细档位：常态白点，选中 = 品牌蓝点，悬停 = 45% 白圈预览
    const qreal radius = core::kDotDiameters[button.id] / 2.0;
    if (hovered && !selected) {
      painter.setPen(QPen(QColor(255, 255, 255, 115), 2));
      painter.setBrush(Qt::NoBrush);
      painter.drawEllipse(center, radius + 3.5, radius + 3.5);
    }
    painter.setPen(Qt::NoPen);
    painter.setBrush(selected ? accent_ : kDotColor);
    painter.drawEllipse(center, radius, radius);
    return;
  }

  if (selected || hovered) {
    painter.setPen(Qt::NoPen);
    painter.setBrush(selected ? accent_ : kHoverColor);
    painter.drawRoundedRect(button.rect, kButtonRadius, kButtonRadius);
  }

  const QColor iconColor = (selected || hovered) ? QColor(Qt::white)
                                                 : kIconColor;
  const QRectF iconRect(center.x() - kIconSize / 2.0,
                        center.y() - kIconSize / 2.0, kIconSize, kIconSize);
  paintIcon(painter, iconRect, iconFor(button.kind, button.id), iconColor);
}

ToolbarWidget::Icon ToolbarWidget::iconFor(Kind kind, int id) {
  if (kind == Kind::Tool) {
    switch (id) {
      case 0:
        return Icon::Rect;
      case 1:
        return Icon::Ellipse;
      case 2:
        return Icon::Arrow;
      case 3:
        return Icon::Pen;
      case 4:
        return Icon::Highlighter;
      case 5:
        return Icon::Mosaic;
      default:
        return Icon::Rect;
    }
  }

  switch (id) {
    case kUndo:
      return Icon::Undo;
    case kPin:
      return Icon::Pin;
    case kCopy:
      return Icon::Copy;
    case kOcr:
      return Icon::Text;
    case kSave:
      return Icon::Save;
    case kCancel:
      return Icon::Cancel;
    case kDone:
      return Icon::Check;
    default:
      return Icon::Rect;
  }
}

void ToolbarWidget::paintIcon(QPainter& painter, const QRectF& rect, Icon icon,
                              const QColor& color) const {
  painter.save();
  painter.translate(rect.topLeft());
  painter.scale(rect.width() / 24.0, rect.height() / 24.0);
  painter.setPen(
      QPen(color, 1.85, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
  painter.setBrush(Qt::NoBrush);

  switch (icon) {
    case Icon::Rect:
      painter.drawRoundedRect(QRectF(3.5, 5.5, 17.0, 13.0), 2.0, 2.0);
      break;

    case Icon::Ellipse:
      painter.drawEllipse(QPointF(12.0, 12.0), 8.5, 6.2);
      break;

    case Icon::Arrow: {
      painter.drawLine(QPointF(5.5, 18.5), QPointF(18.5, 5.5));
      QPainterPath head;
      head.moveTo(11.5, 5.5);
      head.lineTo(18.5, 5.5);
      head.lineTo(18.5, 12.5);
      painter.drawPath(head);
      break;
    }

    case Icon::Pen: {
      QPainterPath path;
      path.moveTo(3.5, 20.5);
      path.lineTo(5.0, 15.2);
      path.lineTo(15.6, 4.6);
      path.quadTo(17.4, 2.8, 19.2, 4.6);
      path.lineTo(19.4, 4.8);
      path.quadTo(21.2, 6.6, 19.4, 8.4);
      path.lineTo(8.8, 19.0);
      path.closeSubpath();
      painter.drawPath(path);
      painter.drawLine(QPointF(13.8, 6.4), QPointF(17.6, 10.2));
      break;
    }

    case Icon::Highlighter: {
      // 底部荧光笔迹提示线（半透明宽笔）+ 斜切宽头马克笔机身
      QColor glow = color;
      glow.setAlpha(115);
      painter.save();
      painter.setPen(
          QPen(glow, 3.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
      painter.drawLine(QPointF(3.8, 20.0), QPointF(12.2, 20.0));
      painter.restore();

      QPainterPath body;
      body.moveTo(7.4, 14.8);
      body.lineTo(14.8, 4.4);
      body.lineTo(19.6, 7.8);
      body.lineTo(12.2, 18.2);
      body.lineTo(6.4, 19.2);
      body.closeSubpath();
      painter.drawPath(body);
      painter.drawLine(QPointF(12.4, 7.8), QPointF(17.2, 11.2));
      break;
    }

    case Icon::Mosaic: {
      // 3×3 棋盘格马赛克（实心与半透明交替，小尺寸下辨识度远高于空心四宫格）
      painter.setPen(Qt::NoPen);
      QColor faint = color;
      faint.setAlpha(85);
      constexpr qreal kCoords[3] = {4.0, 9.6, 15.2};
      constexpr qreal kCell = 4.6;
      for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) {
          painter.setBrush(((row + col) % 2 == 0) ? color : faint);
          painter.drawRoundedRect(
              QRectF(kCoords[col], kCoords[row], kCell, kCell), 1.0, 1.0);
        }
      }
      break;
    }

    case Icon::Undo: {
      QPainterPath arrow;
      arrow.moveTo(8.5, 4.5);
      arrow.lineTo(4.0, 9.0);
      arrow.lineTo(8.5, 13.5);
      painter.drawPath(arrow);

      QPainterPath arc;
      arc.moveTo(4.5, 9.0);
      arc.lineTo(14.5, 9.0);
      arc.arcTo(QRectF(9.5, 9.0, 10.0, 10.0), 90, -180);
      arc.lineTo(10.5, 19.0);
      painter.drawPath(arc);
      break;
    }

    case Icon::Pin: {
      // 45° 倾斜图钉（居中对称），现代清晰
      QPainterPath head;
      head.moveTo(12.8, 5.8);
      head.lineTo(18.2, 11.2);
      head.lineTo(14.1, 13.4);
      head.lineTo(13.9, 17.4);
      head.lineTo(6.6, 10.1);
      head.lineTo(10.6, 9.9);
      head.closeSubpath();
      painter.drawPath(head);
      painter.drawLine(QPointF(10.2, 13.8), QPointF(5.2, 18.8));
      break;
    }

    case Icon::Copy: {
      painter.drawRoundedRect(QRectF(8.5, 8.5, 11.5, 11.5), 2.2, 2.2);
      QPainterPath back;
      back.moveTo(5.5, 15.5);
      back.lineTo(5.5, 6.2);
      back.quadTo(5.5, 4.0, 7.7, 4.0);
      back.lineTo(15.5, 4.0);
      painter.drawPath(back);
      break;
    }

    case Icon::Text: {
      // OCR：四角取景框 + 文字行（Lucide scan-text 风格）
      QPainterPath corners;
      corners.moveTo(3.5, 7.5);
      corners.lineTo(3.5, 5.5);
      corners.quadTo(3.5, 3.5, 5.5, 3.5);
      corners.lineTo(7.5, 3.5);

      corners.moveTo(16.5, 3.5);
      corners.lineTo(18.5, 3.5);
      corners.quadTo(20.5, 3.5, 20.5, 5.5);
      corners.lineTo(20.5, 7.5);

      corners.moveTo(20.5, 16.5);
      corners.lineTo(20.5, 18.5);
      corners.quadTo(20.5, 20.5, 18.5, 20.5);
      corners.lineTo(16.5, 20.5);

      corners.moveTo(7.5, 20.5);
      corners.lineTo(5.5, 20.5);
      corners.quadTo(3.5, 20.5, 3.5, 18.5);
      corners.lineTo(3.5, 16.5);
      painter.drawPath(corners);

      painter.drawLine(QPointF(7.5, 8.8), QPointF(16.5, 8.8));
      painter.drawLine(QPointF(7.5, 12.0), QPointF(16.5, 12.0));
      painter.drawLine(QPointF(7.5, 15.2), QPointF(13.0, 15.2));
      break;
    }

    case Icon::Save: {
      QPainterPath outline;
      outline.moveTo(6.2, 4.2);
      outline.lineTo(15.6, 4.2);
      outline.lineTo(19.8, 8.4);
      outline.lineTo(19.8, 17.8);
      outline.quadTo(19.8, 19.8, 17.8, 19.8);
      outline.lineTo(6.2, 19.8);
      outline.quadTo(4.2, 19.8, 4.2, 17.8);
      outline.lineTo(4.2, 6.2);
      outline.quadTo(4.2, 4.2, 6.2, 4.2);
      painter.drawPath(outline);

      QPainterPath shutter;
      shutter.moveTo(8.2, 4.2);
      shutter.lineTo(8.2, 8.5);
      shutter.lineTo(14.5, 8.5);
      shutter.lineTo(14.5, 4.2);
      painter.drawPath(shutter);

      QPainterPath label;
      label.moveTo(7.5, 19.8);
      label.lineTo(7.5, 13.6);
      label.lineTo(16.5, 13.6);
      label.lineTo(16.5, 19.8);
      painter.drawPath(label);
      break;
    }

    case Icon::Cancel:
      painter.drawLine(QPointF(6.5, 6.5), QPointF(17.5, 17.5));
      painter.drawLine(QPointF(17.5, 6.5), QPointF(6.5, 17.5));
      break;

    case Icon::Check:
      painter.drawLine(QPointF(5.0, 12.5), QPointF(9.5, 17.0));
      painter.drawLine(QPointF(9.5, 17.0), QPointF(19.0, 7.5));
      break;
  }

  painter.restore();
}

}  // namespace sticky::ui
