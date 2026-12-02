#pragma once

#include "core/Types.h"

#include <QHash>
#include <QPixmap>
#include <QTransform>
#include <functional>
#include <list>

class QPainter;

struct RasterSpec {
    QSize pixels;
    qreal dpr = 1;
    qreal sx = 1;
    qreal sy = 1;
    QPointF phase;

    bool operator==(const RasterSpec &other) const;
};

enum class RenderLayer { Grain, Terrain, Outline, Spike, Crate, Button, Gate, Flag, Hud, Title, Mat, Lens, Count };

struct LayerKey {
    RenderLayer layer;
    quint64 generation = 0;
    Sheet sheet = Sheet::West;
    QSizeF size;
    int phase = 0;
    int variant = 0;

    bool operator==(const LayerKey &other) const;
};

class RenderCache {
public:
    RenderCache() = default;

    struct Stats {
        quint64 hits = 0;
        quint64 misses = 0;
        qint64 bytes = 0;
        qint64 peakBytes = 0;
        qint64 missNanos = 0;
        std::array<qint64, int(RenderLayer::Count)> layerMissNanos{};
        std::array<quint64, int(RenderLayer::Count)> layerMisses{};
        std::array<qint64, 4> paperWorkNanos{};
    };

    void paint(QPainter &target, const QRectF &bounds, const LayerKey &key,
               const std::function<void(QPainter &)> &draw, bool prime = false);
    // Transform the anchor once, then transfer physical pixels at 1:1.
    void sprite(QPainter &target, const QPointF &anchor, const QRectF &bounds, const LayerKey &key,
                qreal scale, const std::function<void(QPainter &)> &draw, bool opaque = false);
    void grain(QPainter &target, Sheet sheet, const QRectF &visible, const QPointF &pageOrigin, qreal scale);
    const Stats &stats() const { return m_stats; }
    bool profile = false;
    void notePaperWork(int part, qint64 elapsed) { m_stats.paperWorkNanos[part] += elapsed; }

private:
    Q_DISABLE_COPY_MOVE(RenderCache)

    struct Key {
        RasterSpec raster;
        LayerKey asset;
        bool opaque;
        bool operator==(const Key &other) const;
        friend size_t qHash(const Key &key, size_t seed) noexcept
        {
            const auto &r = key.raster;
            const auto &a = key.asset;
            return qHashMulti(seed, int(a.layer), a.generation, int(a.sheet), a.size.width(), a.size.height(),
                              a.phase, a.variant, r.pixels.width(), r.pixels.height(), r.dpr, r.sx, r.sy,
                              r.phase.x(), r.phase.y(), key.opaque);
        }
    };

    struct Entry {
        Key key;
        QPixmap pixmap;
    };

    QPixmap raster(const Key &key, const std::function<void(QPainter &)> &draw);
    std::list<Entry> m_entries;
    QHash<Key, std::list<Entry>::iterator> m_index;
    Stats m_stats;
    qint64 m_buildingBytes = 0;
};
