#pragma once

#include "core/Types.h"

#include <QBrush>
#include <QImage>
#include <QPainter>

namespace Pencil {
inline const QColor graphite("#29241F");
inline const QColor red("#D94B43");
inline const QColor mint("#2F9E8F");
inline const QColor amber("#E8A838");

const QBrush &paper(Sheet sheet);
int boilFrame(qreal time);
void stroke(QPainter &painter, const QPolygonF &points, qreal time, quint32 seed,
            const QColor &color = graphite, bool extensions = true);
void platform(QPainter &painter, const QRectF &rect, qreal time, quint32 seed,
              const QColor &color = graphite);
void platformSurface(QPainter &painter, const QRectF &rect, quint32 seed, const QColor &color,
                     bool cropIndependent);
void platformOutline(QPainter &painter, const QRectF &rect, qreal time, quint32 seed, const QColor &color);
void crate(QPainter &painter, const QRectF &box, qreal time, bool onGround = true, int gravityDir = 1);
void button(QPainter &painter, const QRectF &rect, qreal time, qreal depth, bool ceiling = false);
void gate(QPainter &painter, const QRectF &rect, qreal time, qreal openProgress, quint32 seed);
void spikes(QPainter &painter, const QRectF &rect, qreal time, bool ceiling);
void flag(QPainter &painter, const QPointF &base, qreal time);
void flagPole(QPainter &painter, const QPointF &base, qreal time);
void flagCloth(QPainter &painter, const QPointF &base, qreal time);
void tape(QPainter &painter, const QRectF &rect, qreal angleDeg, quint32 seed);
}
