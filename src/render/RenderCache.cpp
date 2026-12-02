#include "render/RenderCache.h"
#include "render/PencilAssets.h"

#include <QElapsedTimer>
#include <QImage>
#include <QPainter>
#include <QScopedValueRollback>
#include <QtMath>

namespace {
constexpr qint64 budget = 64 * 1024 * 1024;

void useDevicePixels(QPainter &p)
{
    p.resetTransform();
    p.setWorldTransform(p.deviceTransform().inverted());
}

qreal alignPixel(qreal coordinate)
{
    const qreal nearest = qRound64(coordinate);
    return qAbs(coordinate - nearest) < 1e-8 ? nearest : coordinate;
}
}

bool RasterSpec::operator==(const RasterSpec &other) const
{
    return pixels == other.pixels && dpr == other.dpr && sx == other.sx && sy == other.sy
        && phase.x() == other.phase.x() && phase.y() == other.phase.y();
}

bool LayerKey::operator==(const LayerKey &other) const
{
    return layer == other.layer && generation == other.generation && sheet == other.sheet
        && size.width() == other.size.width() && size.height() == other.size.height()
        && phase == other.phase && variant == other.variant;
}

bool RenderCache::Key::operator==(const Key &other) const
{
    return raster == other.raster && asset == other.asset && opaque == other.opaque;
}

QPixmap RenderCache::raster(const Key &key, const std::function<void(QPainter &)> &draw)
{
    if (const auto hit = m_index.constFind(key); hit != m_index.cend()) {
        ++m_stats.hits;
        const auto entry = hit.value();
        m_entries.splice(m_entries.begin(), m_entries, entry);
        return entry->pixmap;
    }
    const auto &spec = key.raster;
    const qint64 bytes = qint64(spec.pixels.width()) * spec.pixels.height() * sizeof(QRgb);
    if (spec.pixels.isEmpty() || bytes + m_buildingBytes > budget)
        return {};
    QElapsedTimer elapsed;
    elapsed.start();
    while (m_stats.bytes + m_buildingBytes + bytes > budget) {
        const auto &old = m_entries.back();
        m_stats.bytes -= qint64(old.pixmap.width()) * old.pixmap.height() * sizeof(QRgb);
        m_index.remove(old.key);
        m_entries.pop_back();
    }
    const QScopedValueRollback<qint64> reserve(m_buildingBytes, m_buildingBytes + bytes);
    m_stats.peakBytes = qMax(m_stats.peakBytes, m_stats.bytes + m_buildingBytes);
    QImage image(spec.pixels, key.opaque ? QImage::Format_RGB32 : QImage::Format_ARGB32_Premultiplied);
    if (image.isNull())
        return {};
    if (!key.opaque)
        image.fill(Qt::transparent);
    {
        QPainter painter(&image);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setWorldTransform(QTransform(spec.sx, 0, 0, spec.sy, spec.phase.x(), spec.phase.y()));
        draw(painter);
    }
    QPixmap pixmap = QPixmap::fromImage(std::move(image), Qt::NoFormatConversion);
    if (pixmap.isNull())
        return {};
    ++m_stats.misses;
    const auto duration = elapsed.nsecsElapsed();
    m_stats.missNanos += duration;
    m_stats.layerMissNanos[int(key.asset.layer)] += duration;
    ++m_stats.layerMisses[int(key.asset.layer)];
    m_entries.push_front({key, pixmap});
    m_index.insert(key, m_entries.begin());
    m_stats.bytes += bytes;
    return pixmap;
}

void RenderCache::paint(QPainter &target, const QRectF &bounds, const LayerKey &key,
                        const std::function<void(QPainter &)> &draw, bool prime)
{
    const QTransform device = target.deviceTransform();
    if (device.type() > QTransform::TxScale || device.m11() <= 0 || device.m22() <= 0
        || target.opacity() != 1 || target.compositionMode() != QPainter::CompositionMode_SourceOver) {
        draw(target);
        return;
    }
    const QRectF deviceBounds = device.mapRect(bounds);
    const QRectF mapped(QPointF(alignPixel(deviceBounds.left()), alignPixel(deviceBounds.top())),
                        QPointF(alignPixel(deviceBounds.right()), alignPixel(deviceBounds.bottom())));
    QRect pixels = mapped.toAlignedRect();
    if (!prime && target.device()->devType() == QInternal::Image)
        pixels &= QRect(0, 0, target.device()->width(), target.device()->height());
    const RasterSpec spec{pixels.size(), target.device()->devicePixelRatioF(), device.m11(), device.m22(),
                          QPointF(device.dx() - pixels.x(), device.dy() - pixels.y())};
    const auto pixmap = raster({spec, key, mapped == QRectF(pixels)}, draw);
    if (!prime) {
        if (pixmap.isNull()) {
            draw(target);
            return;
        }
        target.save();
        useDevicePixels(target);
        target.drawPixmap(pixels.topLeft(), pixmap);
        target.restore();
    }
}

void RenderCache::sprite(QPainter &target, const QPointF &anchor, const QRectF &bounds, const LayerKey &key,
                          qreal scale, const std::function<void(QPainter &)> &draw, bool opaque)
{
    const qreal dpr = target.device()->devicePixelRatioF();
    const QTransform device = target.deviceTransform();
    const qreal sx = scale > 0 ? scale * dpr : device.m11();
    const qreal sy = scale > 0 ? scale * dpr : device.m22();
    target.save();
    if (device.type() > QTransform::TxScale || sx <= 0 || sy <= 0) {
        target.translate(anchor);
        draw(target);
    } else {
        const QRect pixels = QTransform::fromScale(sx, sy).mapRect(bounds).toAlignedRect();
        const RasterSpec spec{pixels.size(), dpr, sx, sy, -QPointF(pixels.topLeft())};
        const auto pixmap = raster({spec, key, opaque}, draw);
        if (pixmap.isNull()) {
            target.translate(anchor);
            draw(target);
        } else {
            const QPoint position = device.map(anchor).toPoint() + pixels.topLeft();
            useDevicePixels(target);
            target.drawPixmap(position, pixmap);
        }
    }
    target.restore();
}

void RenderCache::grain(QPainter &target, Sheet sheet, const QRectF &visible, const QPointF &pageOrigin, qreal scale)
{
    constexpr int side = 384;
    const auto device = target.deviceTransform();
    const qreal dpr = target.device()->devicePixelRatioF();
    const qreal sx = scale > 0 ? scale * dpr : device.m11();
    const qreal sy = scale > 0 ? scale * dpr : device.m22();
    if (device.type() > QTransform::TxScale || sx <= 0 || sy <= 0) {
        target.fillRect(visible, Pencil::paper(sheet));
        return;
    }
    const QSize size(qMax(1, qRound(side * sx)), qMax(1, qRound(side * sy)));
    const RasterSpec spec{size, dpr, size.width() / qreal(side), size.height() / qreal(side), {}};
    const auto pixmap = raster({spec, {RenderLayer::Grain, 0, sheet, {}, 0, 0}, true}, [&](QPainter &p) {
        p.fillRect(QRectF(0, 0, side, side), Pencil::paper(sheet));
        p.setPen(QPen(QColor(112, 95, 75, 16), 0.6));
        for (int i = 0; i <= side; i += 24) {
            p.drawLine(QPointF(i, 0), QPointF(i, side));
            p.drawLine(QPointF(0, i), QPointF(side, i));
        }
    });
    if (pixmap.isNull()) {
        target.fillRect(visible, Pencil::paper(sheet));
        return;
    }
    const QRect pixels = device.mapRect(visible).toAlignedRect();
    const QPoint delta = pixels.topLeft() - device.map(pageOrigin).toPoint();
    const auto wrap = [](int offset, int period) { return (offset % period + period) % period; };
    target.save();
    useDevicePixels(target);
    target.drawTiledPixmap(pixels, pixmap, QPoint(wrap(delta.x(), size.width()), wrap(delta.y(), size.height())));
    target.restore();
}
