#pragma once

#include "core/Types.h"

#include <QList>
#include <QString>
#include <optional>

enum class PortProfile { Single = 1, Double, Triple, Arch, Dovetail };

struct EdgePort {
    Qt::Edge edge = Qt::LeftEdge;
    qreal start = 0;
    qreal end = 0;
    PortProfile profile = PortProfile::Single;
};

struct PaperSize {
    QSize initial;
    QSize minimum;
    QSize maximum;
    Qt::Edges resizeEdges;
    Qt::Edges seamEdges;
    bool fixed = false;
    QList<EdgePort> ports;

    bool enabled() const { return !initial.isEmpty(); }
};

struct Spike {
    QRectF rect;
    bool ceiling;
};

struct Button {
    QString id;
    QRectF rect;
    bool crateOnly = false;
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

enum class GoalStyle { Flag, BridgeCorner, CreaseCorner };

struct InkPuzzleSpec {
    Sheet sourceSheet = Sheet::West;
    QRectF templateRect;
    Sheet targetSheet = Sheet::West;
    QRectF targetRect;
    qreal alignTolerance = 18.0;
    QRectF alternateTarget;
    Sheet traceSheet = Sheet::Lens;
    bool cropTemplate = false;
    qreal minTemplateWidth = 0.0;
    bool alignRight = false;
    qreal shortGuideWidth = 0.0;
    bool freeStamp = false;

    bool canReprint() const { return !alternateTarget.isEmpty() || cropTemplate || freeStamp; }
};

struct VersoSpec {
    Sheet leafSheet = Sheet::East;
    Sheet creaseSheet = Sheet::Hub;
    Qt::Edge creaseEdge = Qt::LeftEdge;
    qreal alignTolerance = 18.0;
    qreal minOverlap = seamOverlap;
};

struct LinkageSpec {
    Sheet sheet = Sheet::Hub;
    QPointF leverAnchor;
    QRectF interactZone;
    QString sourceButtonId;
    QString highGateId;
    QString lowGateId;
};

struct LevelData {
    int number = 0;
    QString title;
    QString note;
    std::array<PaperSize, sheets.size()> papers;
    std::array<PageGeometry, playableSheets.size()> pages;
    QPointF spawn;
    bool lensAntiGravity = true;
    bool horizontalPaperTravel = false;
    QString westLiftLatch;
    GoalStyle goalStyle = GoalStyle::Flag;
    std::optional<InkPuzzleSpec> inkPuzzle;
    std::optional<VersoSpec> verso;
    std::optional<LinkageSpec> linkage;
    bool isTutorial = false;

    const PaperSize &paper(Sheet sheet) const { return papers[sheetIndex(sheet)]; }
    const PageGeometry &page(Sheet sheet) const { return pages[sheetIndex(sheet)]; }
};
