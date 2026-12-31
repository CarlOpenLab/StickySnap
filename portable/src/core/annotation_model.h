#pragma once

#include <QColor>
#include <QImage>
#include <QJsonDocument>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QVector>

class QPainter;

namespace sticky::core {

enum class ShapeType {
  Rect,
  Ellipse,
  Arrow,
  Pen,
  Marker,
  Mosaic,
};

// One annotation stroke in image pixel coordinates.
struct Shape {
  ShapeType type = ShapeType::Rect;
  QColor color = Qt::red;
  int width = 2;  // Logical stroke width in points.
  QVector<QPoint> points;
  // Image pixels per logical point (screen DPR). Keeps stroke widths, arrow
  // heads and mosaic blocks the same visual size on Retina displays.
  qreal scale = 1.0;
};

// Ordered annotations over a captured image. Rendering groups mosaic first,
// then highlighter, then solid strokes, matching the M0 tool's layer order.
class AnnotationModel {
 public:
  void addShape(Shape shape);
  bool undo();
  void clear();

  const QVector<Shape>& shapes() const { return shapes_; }
  bool empty() const { return shapes_.isEmpty(); }

  // Returns a copy of base with every annotation composited on top.
  QImage flatten(const QImage& base) const;

 private:
  QVector<Shape> shapes_;
};

// Draws one stroke with the same style flatten() uses (used for live preview).
void paintShape(QPainter& painter, const Shape& shape);

// Block-aligned image-pixel rectangle a mosaic stroke can touch (empty when
// the stroke cannot paint anything). flatten() only pixelates this rectangle,
// and a live preview only has to rebuild this part of the selection.
QRect mosaicRegion(const Shape& shape, const QSize& imageSize);

// 贴图标注的侧车持久化：shape 列表 ↔ JSON（贴图原图与标注分层存储，
// 这样才能支持二次编辑）。解析失败返回 false 且不改动 model。
QJsonDocument annotationToJson(const AnnotationModel& model);
bool annotationFromJson(const QJsonDocument& document, AnnotationModel* model);

}  // namespace sticky::core
