#pragma once

#include "core/LevelData.h"

#include <QSet>

QList<OpenSeam> findSeams(const LevelData &level, const LevelLayout &layout, qreal maximumGap = seamGap);
QList<EdgePort> worldEdgePorts(const LevelData &level, const LevelLayout &layout, Sheet sheet, Qt::Edge edge);
QRectF resizeCrop(const QRectF &crop, const PaperSize &paper, Qt::Edges edges, QPointF delta);

enum class ResetReason { None, Spikes, Crush, BrokenSeam, ClosingGate, Laser };
enum class InkAction { None, Captured, Stamped, Misaligned, BlockedByBody };
enum class VersoAction { None, Flipped, NotAligned, BlockedByBody };

struct LaserSegment {
    Sheet sheet;
    QPointF start;
    QPointF end;
    bool lethal;
    bool hitReceiver;
};

struct InkState {
    bool hasCarry = false;
    QRectF carryLocalRect;
    QList<QRectF> carryPieces;
    bool stamped = false;
    Sheet stampedSheet = Sheet::West;
    QRectF stampedLocalRect;
    QList<QRectF> stampedPieces;
    qreal captureFeedback = 0;
    qreal stampFeedback = 0;
    qreal rejectFeedback = 0;
    InkAction lastAction = InkAction::None;
};

struct VersoState {
    bool flipped = false;
    qreal flipFeedback = 0;
    qreal rejectFeedback = 0;
    VersoAction lastAction = VersoAction::None;
};

struct LinkageState {
    bool toggled = false;
    qreal toggleFeedback = 0;
};

struct BodyState {
    QRectF body;
    Sheet owner;
    qreal velocityY = 0;
    qreal motionX = 0;
    int gravityDir = 1;
    bool onGround = false;
};

struct StepEvents {
    ResetReason reset = ResetReason::None;
    bool jumped = false;
    bool landed = false;
    bool seamRecovered = false;
    bool transferred = false;
    bool buttonChanged = false;
    bool completed = false;
    InkAction inkAction = InkAction::None;
    VersoAction versoAction = VersoAction::None;
    bool linkageToggled = false;
};

class WorldSimulation {
public:
    void start(const LevelData &level, const LevelLayout &layout);
    StepEvents step(const LevelLayout &layout, MoveInput input = {});

    const BodyState &player() const { return m_bodies.front(); }
    qsizetype crateCount() const { return m_bodies.size() - 1; }
    const BodyState &crate(qsizetype index) const { return m_bodies.at(index + 1); }
    const LevelData &level() const { return m_level; }
    const LevelLayout &layout() const { return m_layout; }
    const PaperState &paper(Sheet sheet) const { return m_layout[sheetIndex(sheet)]; }
    QRectF window(Sheet sheet) const { return paper(sheet).worldRect(); }
    const QList<OpenSeam> &seams() const { return m_seams; }
    const QList<LaserSegment> &laserSegments() const { return m_laserSegments; }
    bool occupies(const BodyState &body, Sheet sheet) const;
    bool pressed(const QString &id) const { return m_pressed.contains(id); }
    bool completed() const { return m_completed; }
    int facing() const { return m_facing; }
    qreal landing() const { return m_landing; }
    qreal time() const { return m_ticks * stepSeconds; }
    const InkState &ink() const { return m_ink; }
    QRectF inkTemplateWorldRect() const;
    QRectF inkTargetWorldRect() const;
    QRectF inkCarryWorldRect() const;
    QList<QRectF> inkPreviewCaptureWorldRects() const;
    QList<QRectF> inkCarryWorldRects() const;
    QList<QRectF> inkStampedWorldRects() const;
    std::optional<Sheet> inkFreeTargetSheet() const;
    bool inkCanCapture() const;
    bool inkTargetAligned() const;
    bool inkTargetBlocked() const;
    bool clearCarriedInk();
    const VersoState &verso() const { return m_verso; }
    bool versoLeafAligned() const;
    bool versoLeafOccupied() const;
    bool versoCanFlip() const;
    QRectF versoClipWorldRect() const;
    const LinkageState &linkage() const { return m_linkage; }
    bool linkagePlayerNear() const;
    QPointF linkageLeverWorldPos() const;

private:
    void settleInkRelease(StepEvents &events);
    void mirrorVersoLeaf();
    void settleVersoFlip(StepEvents &events);
    QRectF axisBounds(const BodyState &body, bool horizontal) const;
    bool sharesSheet(const BodyState &a, const BodyState &b) const;
    QList<QRectF> obstacles(const BodyState &body, bool hazards = false) const;
    bool canOccupy(qsizetype index, const QRectF &candidate) const;
    bool recoverSeam(qsizetype index, const OpenSeam &broken);
    bool carryEdge(qsizetype index, bool horizontal);
    qreal moveAxis(qsizetype index, qreal distance, bool horizontal, int pushes = 0);
    void transfer(BodyState &body, StepEvents &events);
    QSet<QString> traceLasers(const QSet<QString> &openGates);
    bool updateButtons(StepEvents &events);
    ResetReason sweepWindows(const LevelLayout &target, StepEvents &events);
    ResetReason testHazards(bool checkLasers = true) const;
    StepEvents reset(StepEvents events, ResetReason reason);

    LevelData m_level;
    LevelLayout m_initial;
    LevelLayout m_layout;
    QList<OpenSeam> m_seams;
    QList<BodyState> m_bodies;
    QList<LaserSegment> m_laserSegments;
    QSet<QString> m_pressed;
    bool m_completed = false;
    int m_facing = 1;
    qreal m_landing = 0;
    qint64 m_ticks = 0;
    InkState m_ink;
    VersoState m_verso;
    LinkageState m_linkage;
};
