#include "render/PencilAssets.h"

#include <QLinearGradient>
#include <QPainterPath>
#include <QRadialGradient>
#include <QtMath>
#include <cmath>

namespace {
quint32 hash(quint32 value)
{
    value ^= value >> 16;
    value *= 0x7feb352d;
    value ^= value >> 15;
    value *= 0x846ca68b;
    return value ^ (value >> 16);
}

qreal grain(quint32 value)
{
    return (hash(value) & 0xffff) / 65535.0;
}

QImage paperTile(const QColor &base)
{
    constexpr int size = 384;
    QImage tile(size, size, QImage::Format_RGB32);
    for (int y = 0; y < size; ++y) {
        auto *line = reinterpret_cast<QRgb *>(tile.scanLine(y));
        for (int x = 0; x < size; ++x) {
            const qreal shift = (grain(y * size + x + 95) - 0.5) * 12
                + (grain(y * size + ((x + 1) % size) + 95)
                   + grain(((y + 1) % size) * size + x + 95) - 1) * 2;
            const int value = qRound(shift);
            line[x] = qRgb(qBound(0, base.red() + value, 255),
                           qBound(0, base.green() + value, 255),
                           qBound(0, base.blue() + value, 255));
        }
    }

    QPainter p(&tile);
    p.setRenderHint(QPainter::Antialiasing);
    for (quint32 i = 0; i < 5600; ++i) {
        const qreal x = grain(i * 7) * size;
        const qreal y = grain(i * 7 + 1) * size;
        p.setPen(QPen(i % 3 ? QColor(255, 255, 255, 58) : QColor(94, 77, 57, 30), 0.55));
        p.drawLine(QPointF(x, y), QPointF(x + grain(i * 7 + 2) * 4 - 2,
                                         y + grain(i * 7 + 3) * 4 - 2));
    }
    return tile;
}

QPointF unit(const QPointF &p)
{
    const qreal length = std::hypot(p.x(), p.y());
    return length > 0 ? p / length : QPointF();
}

QColor withAlpha(QColor color, int alpha)
{
    color.setAlpha(qMin(color.alpha(), alpha));
    return color;
}
}

namespace Pencil {
template<Sheet sheet>
const QBrush &tonePaper()
{
    static const std::array colors{QColor("#F6EFE0"), QColor("#EDF4EC"), QColor("#F5EDE4"), QColor("#E8F2EF")};
    static const QBrush tone(paperTile(colors[sheetIndex(sheet)]));
    return tone;
}

const QBrush &paper(Sheet sheet)
{
    switch (sheet) {
    case Sheet::East: return tonePaper<Sheet::East>();
    case Sheet::North: return tonePaper<Sheet::North>();
    case Sheet::Hub: return tonePaper<Sheet::Hub>();
    case Sheet::West:
    case Sheet::Lens:
    case Sheet::Trace: return tonePaper<Sheet::West>();
    }
    return tonePaper<Sheet::West>();
}

int boilFrame(qreal time)
{
    return static_cast<quint32>(qFloor(time * 6)) & 3u;
}

void stroke(QPainter &p, const QPolygonF &points, qreal time, quint32 seed,
            const QColor &color, bool extensions)
{
    if (points.size() < 2)
        return;
    const auto frame = quint32(boilFrame(time));
    p.setBrush(Qt::NoBrush);
    for (qsizetype i = 1; i < points.size(); ++i) {
        const QPointF a = points.at(i - 1);
        const QPointF b = points.at(i);
        const QPointF along = unit(b - a);
        const QPointF normal(-along.y(), along.x());
        const qreal length = QLineF(a, b).length();
        const int count = qMax(1, qRound(length / (22 + grain(seed + i) * 6)));
        const quint32 edgeSeed = seed + i * 757;
        QPolygonF mainLine;
        for (int j = 0; j <= count; ++j) {
            const quint32 pointSeed = edgeSeed + j * 19;
            const qreal bend = (grain(pointSeed) - 0.5) * 2.1
                + (grain(pointSeed + frame * 1201 + 9) - 0.5) * 0.72;
            mainLine << a + (b - a) * (qreal(j) / count) + normal * bend;
        }

        if (extensions) {
            QPolygonF draft = mainLine;
            draft.prepend(mainLine.first() - along * (5 + 4 * grain(edgeSeed + 2)));
            draft.append(mainLine.last() + along * (5 + 4 * grain(edgeSeed + 3)));
            draft.translate(normal * 0.7);
            p.setPen(QPen(withAlpha(color, 108), 0.65, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawPolyline(draft);
        }
        p.setPen(QPen(color, 1.45, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPolyline(mainLine);
        for (int j = 1; j < mainLine.size(); ++j) {
            const quint32 mark = edgeSeed + j * 71;
            if (grain(mark + 8) < 0.19)
                continue;
            const QPointF start = mainLine.at(j - 1);
            const QPointF span = mainLine.at(j) - start;
            const QPointF offset = normal * (0.8 + grain(mark) * 1.55);
            p.setPen(QPen(withAlpha(color, 46 + qRound(87 * grain(mark + 1))), 0.52 + 0.5 * grain(mark + 2),
                          Qt::SolidLine, Qt::RoundCap));
            p.drawLine(start + offset + span * (grain(mark + 3) * 0.32),
                       start + offset + span * (0.49 + grain(mark + 4) * 0.46));
        }
    }
}

void platform(QPainter &p, const QRectF &rect, qreal time, quint32 seed, const QColor &color)
{
    platformSurface(p, rect, seed, color, false);
    platformOutline(p, rect, time, seed, color);
}

void platformSurface(QPainter &p, const QRectF &rect, quint32 seed, const QColor &color, bool cropIndependent)
{
    if (rect.isEmpty())
        return;

    // Soft cast shadow beneath elevated ledges for paper depth.
    if (rect.height() >= 10.0) {
        QLinearGradient under(rect.left(), rect.bottom(), rect.left(), rect.bottom() + 6.0);
        under.setColorAt(0.0, QColor(58, 46, 35, 34));
        under.setColorAt(1.0, QColor(58, 46, 35, 0));
        p.fillRect(QRectF(rect.left() + 2.0, rect.bottom(), qMax(0.0, rect.width() - 2.0), 6.0), under);
    }

    p.save();
    p.setClipRect(rect, Qt::IntersectClip);
    // Warm paper-board tonal gradient inside the platform.
    QLinearGradient fill(rect.topLeft(), rect.bottomLeft());
    fill.setColorAt(0.0, withAlpha(color, 14));
    fill.setColorAt(0.35, withAlpha(color, 26));
    fill.setColorAt(1.0, withAlpha(color, 44));
    p.fillRect(rect, fill);

    // Subtle light bevel along the walkable top edge.
    if (rect.height() >= 8.0)
        p.fillRect(QRectF(rect.left(), rect.top(), rect.width(), 3.2), QColor(255, 253, 246, 95));

    const QRectF visible = cropIndependent ? rect : rect.intersected(p.clipBoundingRect());
    const qreal height = visible.height();
    qreal x = visible.left() - height * 1.2;
    for (quint32 mark = seed; x < visible.right() + 3; mark += 7) {
        const qreal angle = qDegreesToRadians(42 + grain(mark) * 6);
        p.setPen(QPen(withAlpha(color, 42 + qRound(grain(mark + 1) * 95)),
                      0.48 + grain(mark + 2) * 0.55, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(x, visible.bottom() + 1),
                   QPointF(x + (height + 2) / qTan(angle), visible.top() - 1));
        x += 2.25 + grain(mark + 3) * 5.2;
    }
    // Fine secondary cross-hatch near bottom edge for architectural weight.
    if (rect.height() >= 18.0) {
        const qreal bandTop = rect.bottom() - qMin(10.0, rect.height() * 0.35);
        p.setPen(QPen(withAlpha(color, 52), 0.55, Qt::SolidLine, Qt::RoundCap));
        for (qreal cx = visible.left(); cx < visible.right(); cx += 6.5)
            p.drawLine(QPointF(cx, bandTop), QPointF(cx - 5.0, rect.bottom() + 1));
    }
    if (visible.top() <= rect.top() + 0.1) {
        quint32 mark = seed + 371;
        for (qreal edgeX = visible.left() - 10; edgeX < visible.right(); mark += 5) {
            p.setPen(QPen(withAlpha(color, 95 + qRound(grain(mark) * 90)),
                          0.58 + grain(mark + 1) * 0.55, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(edgeX, rect.top() - 1),
                       QPointF(edgeX + 4 + 5 * grain(mark + 2), rect.top() + 3 + 5 * grain(mark + 3)));
            edgeX += 2 + 4 * grain(mark + 4);
        }
    }
    p.restore();
}

void platformOutline(QPainter &p, const QRectF &rect, qreal time, quint32 seed, const QColor &color)
{
    if (rect.isEmpty())
        return;
    stroke(p, {rect.topLeft(), rect.topRight(), rect.bottomRight(),
               rect.bottomLeft(), rect.topLeft()}, time, seed, color);
}

void crate(QPainter &p, const QRectF &box, qreal time, bool onGround, int gravityDir)
{
    // Contact shadow on floor or ceiling.
    p.setPen(Qt::NoPen);
    const qreal shadowY = gravityDir > 0 ? box.bottom() : box.top();
    QRadialGradient contact(QPointF(box.center().x(), shadowY), box.width() * 0.62);
    contact.setColorAt(0.0, QColor(64, 48, 32, onGround ? 78 : 26));
    contact.setColorAt(1.0, QColor(64, 48, 32, 0));
    p.setBrush(contact);
    p.drawEllipse(QRectF(box.left() - 3, shadowY - 3.5, box.width() + 6, 7));

    // Warm kraft wood body gradient.
    QLinearGradient wood(box.topLeft(), box.bottomRight());
    wood.setColorAt(0.0, QColor("#EDD2A3"));
    wood.setColorAt(0.55, QColor("#DFBE8B"));
    wood.setColorAt(1.0, QColor("#C9A069"));
    p.fillRect(box, wood);

    p.save();
    p.setClipRect(box, Qt::IntersectClip);
    // Horizontal plank joints & wood grain lines.
    p.setPen(QPen(QColor(118, 84, 57, 92), 0.72, Qt::SolidLine, Qt::RoundCap));
    for (int i = 1; i <= 3; ++i) {
        const qreal y = box.top() + box.height() * (i / 4.0);
        p.drawLine(QPointF(box.left() + 2, y), QPointF(box.right() - 2, y + (i % 2 ? 0.5 : -0.5)));
    }
    p.setPen(QPen(QColor(255, 249, 232, 115), 1.4));
    p.drawLine(QPointF(box.left() + 2, box.top() + 2), QPointF(box.right() - 2, box.top() + 2));
    p.restore();

    // Recessed frame + cross braces.
    const QColor frameInk("#6D4C32");
    const QRectF inner = box.adjusted(4.5, 4.5, -4.5, -4.5);
    p.setPen(QPen(QColor(109, 76, 50, 128), 0.9));
    p.setBrush(QColor(248, 229, 194, 52));
    p.drawRect(inner);
    stroke(p, {inner.topLeft(), inner.bottomRight()}, time, 451, frameInk, false);
    stroke(p, {inner.bottomLeft(), inner.topRight()}, time, 476, frameInk, false);
    stroke(p, {box.topLeft(), box.topRight(), box.bottomRight(), box.bottomLeft(), box.topLeft()},
           time, 394, frameInk, false);

    // Four hand-drawn corner pinheads.
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(92, 64, 42, 190));
    for (const QPointF &pt : {box.topLeft() + QPointF(3.2, 3.2), box.topRight() + QPointF(-3.2, 3.2),
                              box.bottomLeft() + QPointF(3.2, -3.2), box.bottomRight() + QPointF(-3.2, -3.2)})
        p.drawEllipse(pt, 1.35, 1.35);
}

void button(QPainter &p, const QRectF &rect, qreal time, qreal depth, bool ceiling)
{
    const qreal clamped = qBound(0.0, depth, 1.0);
    const bool pressed = clamped > 0.45;
    const QColor capColor = pressed ? mint : amber.darker(122);
    const QColor ink = pressed ? mint.darker(150) : QColor("#6E4E2E");

    // Soft glowing aura when pressed.
    if (clamped > 0.05) {
        QRadialGradient glow(rect.center(), rect.width() * 0.78);
        glow.setColorAt(0.0, QColor(47, 158, 143, qRound(92 * clamped)));
        glow.setColorAt(1.0, QColor(47, 158, 143, 0));
        p.setPen(Qt::NoPen);
        p.setBrush(glow);
        p.drawEllipse(rect.center(), rect.width() * 0.78, rect.height() * 2.2);
    }

    // Recessed base plate anchored to surface.
    const QRectF base = ceiling
        ? QRectF(rect.left() - 2, rect.top(), rect.width() + 4, 3.5)
        : QRectF(rect.left() - 2, rect.bottom() - 3.5, rect.width() + 4, 3.5);
    p.fillRect(base, QColor(68, 56, 44, 185));

    // Movable springy button cap.
    const qreal travel = clamped * qMin(4.2, rect.height() * 0.48);
    const QRectF cap = ceiling
        ? QRectF(rect.left() + 1, rect.top() + 2, rect.width() - 2, qMax(3.5, rect.height() - 2 - travel))
        : QRectF(rect.left() + 1, rect.top() + travel, rect.width() - 2, qMax(3.5, rect.height() - 2 - travel));

    QLinearGradient capGrad(cap.topLeft(), cap.bottomLeft());
    capGrad.setColorAt(0.0, capColor.lighter(124));
    capGrad.setColorAt(1.0, capColor);
    p.fillRect(cap, capGrad);
    p.setPen(QPen(QColor(255, 253, 245, 130), 1.0));
    p.drawLine(QPointF(cap.left() + 2, cap.top() + 1.2), QPointF(cap.right() - 2, cap.top() + 1.2));
    stroke(p, {cap.topLeft(), cap.topRight(), cap.bottomRight(), cap.bottomLeft(), cap.topLeft()},
           time, 335, ink, false);
}

void gate(QPainter &p, const QRectF &rect, qreal time, qreal openProgress, quint32 seed)
{
    const qreal open = qBound(0.0, openProgress, 1.0);
    // Faint dashed ghost track showing the gate slot when opened/retracting.
    if (open > 0.02) {
        p.setPen(QPen(QColor(47, 158, 143, qRound(70 + 60 * open)), 1.05, Qt::DashLine));
        p.setBrush(QColor(246, 252, 249, qRound(76 * open)));
        p.drawRect(rect);
    }
    if (open >= 0.99)
        return;

    const bool horizontal = rect.width() > rect.height();
    QRectF solid = rect;
    if (horizontal)
        solid.setWidth(qMax(0.0, rect.width() * (1.0 - open)));
    else
        solid.setHeight(qMax(0.0, rect.height() * (1.0 - open)));
    if (solid.width() < 2.0 || solid.height() < 2.0)
        return;

    const QColor iron("#5B4339");
    QLinearGradient body(solid.topLeft(), solid.bottomRight());
    body.setColorAt(0.0, QColor(126, 93, 76, 175));
    body.setColorAt(1.0, QColor(92, 65, 53, 210));
    p.save();
    p.setClipRect(solid, Qt::IntersectClip);
    p.fillRect(solid, body);

    // Parallel metallic shutter bars / ribs.
    p.setPen(QPen(QColor(250, 242, 228, 72), 0.9));
    if (horizontal) {
        for (qreal x = solid.left() + 6; x < solid.right() - 3; x += 9)
            p.drawLine(QPointF(x, solid.top() + 2), QPointF(x, solid.bottom() - 2));
    } else {
        for (qreal y = solid.top() + 6; y < solid.bottom() - 3; y += 9)
            p.drawLine(QPointF(solid.left() + 2, y), QPointF(solid.right() - 2, y));
    }
    // Cross-hatch shading.
    p.setPen(QPen(QColor(56, 40, 34, 88), 0.6));
    const qreal span = qMax(solid.width(), solid.height());
    for (qreal d = -span; d < qMin(span * 2, solid.width() + 2); d += 7.5)
        p.drawLine(QPointF(solid.left() + d, solid.bottom()), QPointF(solid.left() + d + solid.height(), solid.top()));
    p.restore();

    stroke(p, {solid.topLeft(), solid.topRight(), solid.bottomRight(), solid.bottomLeft(), solid.topLeft()},
           time, seed, iron, false);

    // Subtle rivets at corners.
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(246, 236, 220, 175));
    if (solid.width() >= 10 && solid.height() >= 10) {
        p.drawEllipse(solid.topLeft() + QPointF(3.5, 3.5), 1.2, 1.2);
        p.drawEllipse(solid.bottomRight() + QPointF(-3.5, -3.5), 1.2, 1.2);
    }
}

void spikes(QPainter &painter, const QRectF &rect, qreal time, bool ceiling)
{
    painter.save();
    painter.setClipRect(rect, Qt::IntersectClip);
    if (ceiling) {
        painter.translate(0, rect.top() + rect.bottom());
        painter.scale(1, -1);
    }
    const int teeth = qMax(1, qRound(rect.width() / 16.5));
    const qreal width = rect.width() / teeth;

    // Subtle crimson danger base wash.
    QLinearGradient danger(rect.left(), rect.bottom(), rect.left(), rect.top());
    danger.setColorAt(0.0, QColor(217, 75, 67, 56));
    danger.setColorAt(1.0, QColor(217, 75, 67, 0));
    painter.fillRect(QRectF(rect.left(), rect.bottom() - 6, rect.width(), 6), danger);

    for (int i = 0; i < teeth; ++i) {
        const qreal x = rect.left() + i * width;
        const QPointF left(x, rect.bottom());
        const QPointF tip(x + width * (0.40 + grain(i + 18) * 0.2), rect.top() + grain(i + 86) * 2.4);
        const QPointF right(x + width, rect.bottom());
        painter.setPen(Qt::NoPen);
        QLinearGradient toothGrad(tip, QPointF(x + width * 0.5, rect.bottom()));
        toothGrad.setColorAt(0.0, QColor(217, 75, 67, 112));
        toothGrad.setColorAt(1.0, QColor(217, 75, 67, 36));
        painter.setBrush(toothGrad);
        painter.drawPolygon(QPolygonF{left, tip, right});
        // Shaded right facet for 3D crispness.
        painter.setBrush(QColor(156, 44, 38, 42));
        painter.drawPolygon(QPolygonF{QPointF(x + width * 0.52, rect.bottom()), tip, right});
        stroke(painter, {left, tip, right}, time, 898 + i * 27, red, false);
        painter.setPen(QPen(QColor(168, 46, 40, 145), 0.78));
        painter.drawLine(QPointF(x + width * 0.24, rect.bottom() - 2.5), tip + QPointF(0.8, 5.2));
    }
    painter.restore();
}

void flag(QPainter &painter, const QPointF &base, qreal time)
{
    flagPole(painter, base, time);
    flagCloth(painter, base, time);
}

void flagPole(QPainter &painter, const QPointF &base, qreal time)
{
    // Tiny sketched base mound shadow.
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(72, 56, 42, 65));
    painter.drawEllipse(QRectF(base.x() - 7, base.y() - 2.5, 14, 5));

    const QPointF top = base + QPointF(0, -30);
    stroke(painter, {base, top}, time, 414);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor("#5C4634"));
    painter.drawEllipse(top, 2.2, 2.2);
}

void flagCloth(QPainter &painter, const QPointF &base, qreal time)
{
    const QPointF top = base + QPointF(0, -30);
    // Gently fluttering cloth banner driven by sin wave.
    const qreal w1 = qSin(time * 6.2) * 1.6;
    const qreal w2 = qSin(time * 6.2 - 1.3) * 2.4;
    const QPolygonF banner{
        top + QPointF(0, 1),
        top + QPointF(11, 2.2 + w1),
        top + QPointF(22, 3.2 + w2),
        top + QPointF(17.5, 8.2 + w2 * 0.8),
        top + QPointF(22, 13.2 + w2),
        top + QPointF(11, 11.8 + w1),
        top + QPointF(0, 10.5),
        top + QPointF(0, 1)
    };
    painter.setPen(Qt::NoPen);
    QLinearGradient cloth(top, top + QPointF(22, 12));
    cloth.setColorAt(0.0, QColor(217, 75, 67, 135));
    cloth.setColorAt(1.0, QColor(217, 75, 67, 78));
    painter.setBrush(cloth);
    painter.drawPolygon(banner);
    stroke(painter, banner, time, 310, red, false);
    painter.setPen(QPen(QColor(176, 48, 42, 165), 0.72));
    for (int i = 5; i < 18; i += 4)
        painter.drawLine(top + QPointF(i, 4.2 + w1 * 0.5), top + QPointF(i - 2, 8.6 + w1 * 0.5));
}

void tape(QPainter &p, const QRectF &rect, qreal angleDeg, quint32 seed)
{
    p.save();
    p.translate(rect.center());
    p.rotate(angleDeg);
    const QRectF local(-rect.width() / 2, -rect.height() / 2, rect.width(), rect.height());
    p.setPen(QPen(QColor(168, 146, 114, 95), 0.7));
    p.setBrush(QColor(246, 236, 206, 142));
    p.drawRect(local);
    p.setPen(QPen(QColor(255, 253, 245, 95), 0.6));
    for (qreal x = local.left() + 3; x < local.right() - 2; x += 5.5) {
        const qreal j = (grain(seed + quint32(x * 13)) - 0.5) * 1.4;
        p.drawLine(QPointF(x, local.top() + 1), QPointF(x + j, local.bottom() - 1));
    }
    p.restore();
}
}
