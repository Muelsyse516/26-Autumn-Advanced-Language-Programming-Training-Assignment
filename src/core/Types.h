#pragma once

#include <QPointF>
#include <QRectF>
#include <array>

enum class Sheet { West, East, North, Hub, Lens, Trace };
inline constexpr std::array sheets{Sheet::West, Sheet::East, Sheet::North, Sheet::Hub, Sheet::Lens, Sheet::Trace};
inline constexpr std::array playableSheets{Sheet::West, Sheet::East, Sheet::North, Sheet::Hub};
constexpr int sheetIndex(Sheet sheet) { return static_cast<int>(sheet); }
constexpr bool isLens(Sheet sheet) { return sheet == Sheet::Lens; }
constexpr bool isTrace(Sheet sheet) { return sheet == Sheet::Trace; }
constexpr bool isOverlay(Sheet sheet) { return sheet == Sheet::Lens || sheet == Sheet::Trace; }

constexpr qreal stepSeconds = 1.0 / 60.0;
constexpr qreal playerSize = 28;
constexpr qreal crateSize = 32;
constexpr qreal runSpeed = 220;
constexpr qreal pushSpeed = 135;
constexpr qreal gravity = 1380;
constexpr qreal jumpSpeed = 515;
constexpr int resizeHotspot = 10;
constexpr int nativeStageCount = 6;
constexpr int stageCount = nativeStageCount + 2;
constexpr qreal seamGap = 2;
constexpr qreal magnetRange = 10;
constexpr qreal seamOverlap = 48;

struct PaperState {
    QPointF worldOrigin;
    QRectF cropRect;

    QRectF worldRect() const { return cropRect.translated(worldOrigin); }
};

using LevelLayout = std::array<PaperState, sheets.size()>;

struct OpenSeam {
    Sheet first = Sheet::West;
    Sheet second = Sheet::East;
    bool vertical = false;
    qreal axis = 0;
    qreal start = 0;
    qreal end = 0;

    bool fits(const QRectF &body) const
    {
        return vertical ? body.left() >= start - 0.5 && body.right() <= end + 0.5
                        : body.top() >= start - 0.5 && body.bottom() <= end + 0.5;
    }
    bool straddles(const QRectF &body) const
    {
        return vertical ? body.top() < axis && body.bottom() > axis
                        : body.left() < axis && body.right() > axis;
    }
    bool involves(Sheet sheet) const { return sheet == first || sheet == second; }
    Sheet other(Sheet sheet) const { return sheet == first ? second : first; }
    bool sameConnection(const OpenSeam &other) const
    {
        return first == other.first && second == other.second && vertical == other.vertical
            && qMin(end, other.end) > qMax(start, other.start);
    }
};

struct MoveInput {
    int horizontal = 0;
    bool jump = false;
    bool lensReleased = false;
    bool versoFlip = false;
    bool interact = false;
};

inline QRectF visibleSpike(const QRectF &spikeWorld, const QRectF &windowWorldRect)
{
    const QRectF clipped = spikeWorld.intersected(windowWorldRect);
    return clipped.width() >= 4.0 && clipped.height() >= 4.0 ? clipped : QRectF();
}
