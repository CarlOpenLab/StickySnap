#include "ui/tray_icon.h"

#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPixmap>

namespace sticky::ui {

QIcon makeTrayIcon() {
#ifdef Q_OS_MACOS
  // macOS menu bar template icon: 22x22 pt (@2x = 44x44 px), optical bounds
  // kept within ~18x18 pt with crisp 1.65 pt strokes so it matches native
  // macOS status items instead of looking chunky.
  QPixmap pixmap(44, 44);
  pixmap.fill(Qt::transparent);
  pixmap.setDevicePixelRatio(2.0);

  QPainter painter(&pixmap);
  painter.setRenderHint(QPainter::Antialiasing, true);

  // Slightly tilted snapshot frame matching the StickySnap brand mark.
  painter.save();
  painter.translate(9.4, 13.6);
  painter.rotate(-9.0);

  painter.setPen(QPen(Qt::black, 1.65, Qt::SolidLine, Qt::RoundCap,
                      Qt::RoundJoin));
  painter.setBrush(Qt::NoBrush);
  painter.drawRoundedRect(QRectF(-6.4, -4.6, 12.8, 9.2), 2.1, 2.1);

  // Mountain silhouette inside the frame.
  QPainterPath mountain;
  mountain.moveTo(-4.4, 2.9);
  mountain.lineTo(-1.3, -0.4);
  mountain.lineTo(1.0, 1.8);
  mountain.lineTo(2.7, 0.3);
  mountain.lineTo(4.5, 2.9);
  mountain.closeSubpath();
  painter.setPen(Qt::NoPen);
  painter.setBrush(Qt::black);
  painter.drawPath(mountain);

  // Sun dot at top right inside the frame.
  painter.drawEllipse(QPointF(2.5, -1.8), 1.0, 1.0);
  painter.restore();

  // Two crisp snap-sparkle strokes radiating from the top-right with clear separation.
  painter.setPen(QPen(Qt::black, 1.6, Qt::SolidLine, Qt::RoundCap));
  painter.drawLine(QPointF(15.2, 2.5), QPointF(14.7, 5.1));
  painter.drawLine(QPointF(19.6, 4.9), QPointF(17.5, 6.6));

  QIcon icon(pixmap);
  icon.setIsMask(true);
  return icon;
#else
  return QIcon(QStringLiteral(":/icons/app-icon.png"));
#endif
}

}  // namespace sticky::ui
