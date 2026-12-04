#pragma once

#include "core/Types.h"

#include <QList>
#include <QString>
#include <optional>

struct PaperSize {
    QSize initial;
    QSize minimum;
    QSize maximum;
    Qt::Edges resizeEdges;
    Qt::Edges seamEdges;

    bool enabled() const { return !initial.isEmpty(); }
};

struct Spike {
    QRectF rect;
    bool ceiling;
};

struct Button {
    QString id;
    QRectF rect;
};

struct Gate {
    QString buttonId;
    QRectF rect;
};

struct LaserEmitter {
    QPointF pos;
    QPointF dir;
    bool lethal = true;

    QRectF nozzle() const { return QRectF(pos - QPointF(5, 5), QSizeF(10, 10)); }
};

struct LaserReceiver {
    QString id;
    QRectF rect;
};

struct PageGeometry {
    QList<QRectF> platforms;
    QList<Spike> spikes;
    QList<QPointF> crates;
    QList<Button> buttons;
    QList<Gate> gates;
    std::optional<QPointF> flag;
    QList<LaserEmitter> lasers;
    QList<LaserReceiver> receivers;
};

struct LevelData {
    int number = 0;
    QString title;
    QString note;
    std::array<PaperSize, sheets.size()> papers;
    std::array<PageGeometry, playableSheets.size()> pages;
    QPointF spawn;

    const PaperSize &paper(Sheet sheet) const { return papers[sheetIndex(sheet)]; }
    const PageGeometry &page(Sheet sheet) const { return pages[sheetIndex(sheet)]; }
};
