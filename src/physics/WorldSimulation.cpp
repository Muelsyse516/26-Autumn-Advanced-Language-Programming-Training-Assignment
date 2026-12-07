#include "physics/WorldSimulation.h"

#include <QtMath>
#include <algorithm>

namespace {
constexpr qreal tolerance = 0.000001;

bool overlap(qreal a, qreal b, qreal c, qreal d)
{
    return qMin(b, d) - qMax(a, c) > tolerance;
}

bool intersects(const QRectF &a, const QRectF &b)
{
    return overlap(a.left(), a.right(), b.left(), b.right())
        && overlap(a.top(), a.bottom(), b.top(), b.bottom());
}

qreal axisLimit(const QRectF &body, const QRectF &obstacle, qreal movement, bool horizontal)
{
    const bool across = horizontal
        ? overlap(body.top(), body.bottom(), obstacle.top(), obstacle.bottom())
        : overlap(body.left(), body.right(), obstacle.left(), obstacle.right());
    if (!across)
        return movement;
    const qreal near = horizontal ? body.left() : body.top();
    const qreal far = horizontal ? body.right() : body.bottom();
    const qreal start = horizontal ? obstacle.left() : obstacle.top();
    const qreal end = horizontal ? obstacle.right() : obstacle.bottom();
    if (movement > 0 && far <= start + tolerance)
        return qMin(movement, qMax(0.0, start - far));
    if (movement < 0 && near >= end - tolerance)
        return qMax(movement, qMin(0.0, end - near));
    return movement;
}

bool inside(const QRectF &bounds, const QRectF &body)
{
    return bounds.adjusted(-tolerance, -tolerance, tolerance, tolerance).contains(body);
}

QRectF interpolate(const QRectF &start, const QRectF &end, qreal amount)
{
    return QRectF(start.topLeft() + (end.topLeft() - start.topLeft()) * amount,
                  start.bottomRight() + (end.bottomRight() - start.bottomRight()) * amount);
}

}

QList<EdgePort> worldEdgePorts(const LevelData &level, const LevelLayout &layout, Sheet sheet, Qt::Edge edge)
{
    const auto &paper = level.paper(sheet);
    const auto &state = layout[sheetIndex(sheet)];
    const QRectF rect = state.worldRect();
    if (!paper.enabled() || rect.isEmpty() || !paper.seamEdges.testFlag(edge))
        return {};
    const bool verticalEdge = (edge == Qt::LeftEdge || edge == Qt::RightEdge);
    const qreal clipMin = verticalEdge ? rect.top() : rect.left();
    const qreal clipMax = verticalEdge ? rect.bottom() : rect.right();
    if (paper.ports.isEmpty())
        return {{edge, clipMin, clipMax}};
    const qreal origin = verticalEdge ? state.worldOrigin.y() : state.worldOrigin.x();
    QList<EdgePort> intervals;
    for (const auto &port : paper.ports) {
        if (port.edge != edge)
            continue;
        const qreal lo = qMax(clipMin, origin + port.start);
        const qreal hi = qMin(clipMax, origin + port.end);
        if (hi > lo)
            intervals.append({edge, lo, hi, port.profile});
    }
    return intervals;
}

QList<OpenSeam> findSeams(const LevelData &level, const LevelLayout &layout, qreal maximumGap)
{
    QList<OpenSeam> result;
    for (Sheet first : playableSheets) {
        const auto a = layout[sheetIndex(first)].worldRect();
        if (!level.paper(first).enabled() || a.isEmpty())
            continue;
        for (Sheet second : playableSheets) {
            const auto b = layout[sheetIndex(second)].worldRect();
            if (second == first || !level.paper(second).enabled() || b.isEmpty())
                continue;
            const bool ported = !level.paper(first).ports.isEmpty() || !level.paper(second).ports.isEmpty();
            const qreal minOverlap = ported ? (playerSize + 4.0) : seamOverlap;
            if (qAbs(b.left() - a.right()) <= maximumGap) {
                const auto aIntervals = worldEdgePorts(level, layout, first, Qt::RightEdge);
                const auto bIntervals = worldEdgePorts(level, layout, second, Qt::LeftEdge);
                for (const auto &aPort : aIntervals) {
                    for (const auto &bPort : bIntervals) {
                        const qreal top = qMax(aPort.start, bPort.start);
                        const qreal bottom = qMin(aPort.end, bPort.end);
                        if (aPort.profile == bPort.profile && bottom - top >= minOverlap)
                            result.append({first, second, false, (a.right() + b.left()) / 2, top, bottom});
                    }
                }
            }
            if (qAbs(b.top() - a.bottom()) <= maximumGap) {
                const auto aIntervals = worldEdgePorts(level, layout, first, Qt::BottomEdge);
                const auto bIntervals = worldEdgePorts(level, layout, second, Qt::TopEdge);
                for (const auto &aPort : aIntervals) {
                    for (const auto &bPort : bIntervals) {
                        const qreal left = qMax(aPort.start, bPort.start);
                        const qreal right = qMin(aPort.end, bPort.end);
                        if (aPort.profile == bPort.profile && right - left >= minOverlap)
                            result.append({first, second, true, (a.bottom() + b.top()) / 2, left, right});
                    }
                }
            }
        }
    }
    return result;
}

QRectF resizeCrop(const QRectF &crop, const PaperSize &paper, Qt::Edges edges, QPointF delta)
{
    QRectF result = crop;
    const qreal minW = paper.minimum.width();
    const qreal minH = paper.minimum.height();
    const qreal maxW = paper.maximum.width();
    const qreal maxH = paper.maximum.height();
    edges &= paper.resizeEdges;
    if (edges.testFlag(Qt::LeftEdge))
        result.setLeft(qBound(qMax(0.0, crop.right() - maxW), crop.left() + delta.x(), crop.right() - minW));
    if (edges.testFlag(Qt::RightEdge))
        result.setRight(qBound(crop.left() + minW, crop.right() + delta.x(), maxW));
    if (edges.testFlag(Qt::TopEdge))
        result.setTop(qBound(qMax(0.0, crop.bottom() - maxH), crop.top() + delta.y(), crop.bottom() - minH));
    if (edges.testFlag(Qt::BottomEdge))
        result.setBottom(qBound(crop.top() + minH, crop.bottom() + delta.y(), maxH));
    return result;
}

void WorldSimulation::start(const LevelData &level, const LevelLayout &layout)
{
    m_level = level;
    m_initial = layout;
    m_layout = layout;
    m_seams = findSeams(level, layout);
    m_bodies = {{QRectF(paper(Sheet::West).worldOrigin + level.spawn, QSizeF(playerSize, playerSize)), Sheet::West}};
    for (Sheet sheet : playableSheets) {
        for (const QPointF &spawn : level.page(sheet).crates)
            m_bodies.append({QRectF(paper(sheet).worldOrigin + spawn, QSizeF(crateSize, crateSize)), sheet});
    }
    m_pressed.clear();
    m_completed = false;
    m_facing = 1;
    m_landing = 0;
    m_ticks = 0;
    m_ink = {};
    m_verso = {};
    m_linkage = {};
    StepEvents events;
    updateButtons(events);
}

QList<QRectF> WorldSimulation::inkPreviewCaptureWorldRects() const
{
    if (!m_level.inkPuzzle)
        return {};
    const auto &spec = *m_level.inkPuzzle;
    const QRectF trace = window(spec.traceSheet);
    if (trace.isEmpty())
        return {};
    if (!spec.freeStamp) {
        const QRectF tmpl = inkTemplateWorldRect();
        return tmpl.isEmpty() ? QList<QRectF>{} : QList<QRectF>{tmpl};
    }
    const QRectF frame = trace.adjusted(4.0, 4.0, -4.0, -4.0);
    if (frame.isEmpty())
        return {};
    QList<QRectF> pieces;
    for (Sheet sheet : playableSheets) {
        const QRectF win = window(sheet);
        if (win.isEmpty())
            continue;
        const QPointF origin = paper(sheet).worldOrigin;
        for (const QRectF &plat : m_level.page(sheet).platforms) {
            const QRectF clipped = plat.translated(origin).intersected(win).intersected(frame);
            if (clipped.width() >= 6.0 && clipped.height() >= 6.0)
                pieces.append(clipped);
        }
    }
    return pieces;
}

QList<QRectF> WorldSimulation::inkCarryWorldRects() const
{
    if (!m_level.inkPuzzle || !m_ink.hasCarry)
        return {};
    const QRectF trace = window(m_level.inkPuzzle->traceSheet);
    if (trace.isEmpty())
        return {};
    QList<QRectF> result;
    if (!m_ink.carryPieces.isEmpty()) {
        result.reserve(m_ink.carryPieces.size());
        for (const QRectF &r : m_ink.carryPieces)
            result.append(r.translated(trace.topLeft()));
    } else if (!m_ink.carryLocalRect.isEmpty()) {
        result.append(m_ink.carryLocalRect.translated(trace.topLeft()));
    }
    if (m_level.inkPuzzle->freeStamp && !result.isEmpty()) {
        // Smart 2D slot-snap: gentle <=12px horizontal clearance nudge + <=10px vertical flush-snap
        // to nearby platform tops/spikes so bridges seat cleanly into pits with zero pixel-hunting or jitter.
        for (Sheet sheet : playableSheets) {
            const QRectF win = window(sheet);
            if (win.isEmpty())
                continue;
            QRectF carryBounds;
            for (const QRectF &r : result)
                carryBounds = carryBounds.united(r);
            if (!win.intersects(carryBounds))
                continue;
            const QPointF origin = paper(sheet).worldOrigin;
            const auto &page = m_level.page(sheet);
            const auto isClear = [&](qreal dx, qreal dy) {
                for (const QRectF &cand : result) {
                    const QRectF shifted = cand.translated(dx, dy);
                    if (!inside(win, shifted))
                        return false;
                    for (const QRectF &plat : page.platforms) {
                        if (intersects(shifted, plat.translated(origin).intersected(win)))
                            return false;
                    }
                    for (const Spike &sp : page.spikes) {
                        if (intersects(shifted, visibleSpike(sp.rect.translated(origin), win)))
                            return false;
                    }
                    for (const Gate &g : page.gates) {
                        if (intersects(shifted, g.rect.translated(origin).intersected(win)))
                            return false;
                    }
                    for (const Button &b : page.buttons) {
                        if (intersects(shifted, b.rect.translated(origin).intersected(win)))
                            return false;
                    }
                    for (const LaserEmitter &em : page.lasers) {
                        if (intersects(shifted, visibleSpike(em.nozzle().translated(origin), win)))
                            return false;
                    }
                    for (const LaserReceiver &rec : page.receivers) {
                        if (intersects(shifted, visibleSpike(rec.rect.translated(origin), win)))
                            return false;
                    }
                    if (page.flag) {
                        const QRectF marker((*page.flag + origin) - QPointF(6, 28), QSizeF(16, 28));
                        if (intersects(shifted, marker))
                            return false;
                    }
                }
                return true;
            };

            QList<qreal> dxCands{0.0};
            QList<qreal> dyCands{0.0};
            QList<qreal> flushDyCands;
            const auto addUnique = [](QList<qreal> &list, qreal v, qreal limit) {
                if (qAbs(v) > limit)
                    return;
                for (qreal existing : list) {
                    if (qAbs(existing - v) < 0.25)
                        return;
                }
                list.append(v);
            };
            for (const QRectF &piece : result) {
                for (const QRectF &plat : page.platforms) {
                    const QRectF pw = plat.translated(origin).intersected(win);
                    if (pw.isEmpty())
                        continue;
                    if (piece.width() >= piece.height()) {
                        const qreal flushDy = pw.top() - piece.top();
                        if (qAbs(flushDy) <= 10.0) {
                            addUnique(dyCands, flushDy, 10.0);
                            addUnique(flushDyCands, flushDy, 10.0);
                        }
                    }
                    if (overlap(piece.top() - 10.0, piece.bottom() + 10.0, pw.top(), pw.bottom())) {
                        addUnique(dxCands, (pw.right() + 0.5) - piece.left(), 12.0);
                        addUnique(dxCands, (pw.left() - 0.5) - piece.right(), 12.0);
                    }
                    if (overlap(piece.left() - 12.0, piece.right() + 12.0, pw.left(), pw.right())) {
                        addUnique(dyCands, (pw.bottom() + 0.5) - piece.top(), 10.0);
                        addUnique(dyCands, (pw.top() - 0.5) - piece.bottom(), 10.0);
                    }
                }
                for (const Spike &sp : page.spikes) {
                    const QRectF sw = visibleSpike(sp.rect.translated(origin), win);
                    if (sw.isEmpty())
                        continue;
                    if (overlap(piece.left() - 12.0, piece.right() + 12.0, sw.left(), sw.right())) {
                        addUnique(dyCands, (sw.top() - 0.5) - piece.bottom(), 10.0);
                        addUnique(dyCands, (sw.bottom() + 0.5) - piece.top(), 10.0);
                    }
                    if (overlap(piece.top() - 10.0, piece.bottom() + 10.0, sw.top(), sw.bottom())) {
                        addUnique(dxCands, (sw.right() + 0.5) - piece.left(), 12.0);
                        addUnique(dxCands, (sw.left() - 0.5) - piece.right(), 12.0);
                    }
                }
            }

            bool found = false;
            bool bestIsFlush = false;
            qreal bestDx = 0.0;
            qreal bestDy = 0.0;
            qreal bestScore = 1e9;
            for (qreal dx : dxCands) {
                for (qreal dy : dyCands) {
                    if (!isClear(dx, dy))
                        continue;
                    bool isFlush = false;
                    for (qreal fdy : flushDyCands) {
                        if (qAbs(dy - fdy) < 0.25) {
                            isFlush = true;
                            break;
                        }
                    }
                    const qreal score = qAbs(dx) + qAbs(dy);
                    if (!found || (isFlush && !bestIsFlush)
                        || (isFlush == bestIsFlush && score < bestScore - 0.01)) {
                        found = true;
                        bestIsFlush = isFlush;
                        bestDx = dx;
                        bestDy = dy;
                        bestScore = score;
                    }
                }
            }
            if (found) {
                if (qAbs(bestDx) > tolerance || qAbs(bestDy) > tolerance) {
                    for (QRectF &r : result)
                        r.translate(bestDx, bestDy);
                }
                break;
            }
        }
    }
    return result;
}

QList<QRectF> WorldSimulation::inkStampedWorldRects() const
{
    if (!m_level.inkPuzzle || !m_ink.stamped)
        return {};
    const Sheet sheet = m_level.inkPuzzle->freeStamp ? m_ink.stampedSheet : m_level.inkPuzzle->targetSheet;
    const QPointF origin = paper(sheet).worldOrigin;
    if (!m_ink.stampedPieces.isEmpty()) {
        QList<QRectF> result;
        result.reserve(m_ink.stampedPieces.size());
        for (const QRectF &r : m_ink.stampedPieces)
            result.append(r.translated(origin));
        return result;
    }
    return m_ink.stampedLocalRect.isEmpty() ? QList<QRectF>{} : QList<QRectF>{m_ink.stampedLocalRect.translated(origin)};
}

std::optional<Sheet> WorldSimulation::inkFreeTargetSheet() const
{
    if (!m_level.inkPuzzle || !m_level.inkPuzzle->freeStamp || !m_ink.hasCarry)
        return std::nullopt;
    const auto carry = inkCarryWorldRects();
    if (carry.isEmpty())
        return std::nullopt;
    for (Sheet sheet : playableSheets) {
        const QRectF win = window(sheet);
        if (win.isEmpty())
            continue;
        bool allInside = true;
        for (const QRectF &r : carry) {
            if (!inside(win, r)) {
                allInside = false;
                break;
            }
        }
        if (allInside)
            return sheet;
    }
    return std::nullopt;
}

QRectF WorldSimulation::inkTemplateWorldRect() const
{
    if (!m_level.inkPuzzle)
        return {};
    const auto &spec = *m_level.inkPuzzle;
    if (spec.freeStamp) {
        QRectF bounds;
        for (const QRectF &r : inkPreviewCaptureWorldRects())
            bounds = bounds.united(r);
        return bounds;
    }
    const QRectF raw = spec.templateRect.translated(paper(spec.sourceSheet).worldOrigin);
    if (!spec.cropTemplate)
        return raw;
    return raw.intersected(window(spec.sourceSheet));
}

QRectF WorldSimulation::inkTargetWorldRect() const
{
    if (!m_level.inkPuzzle)
        return {};
    const auto &spec = *m_level.inkPuzzle;
    if (spec.freeStamp) {
        if (m_ink.hasCarry)
            return inkCarryWorldRect();
        if (m_ink.stamped)
            return m_ink.stampedLocalRect.translated(paper(m_ink.stampedSheet).worldOrigin);
        return {};
    }
    const auto origin = paper(spec.targetSheet).worldOrigin;
    if (spec.cropTemplate) {
        if (m_ink.hasCarry) {
            const qreal width = qBound(1.0, m_ink.carryLocalRect.width(), spec.targetRect.width());
            const qreal left = spec.alignRight ? (spec.targetRect.right() - width) : spec.targetRect.left();
            return QRectF(left, spec.targetRect.top(), width, spec.targetRect.height()).translated(origin);
        }
        if (m_ink.stamped)
            return m_ink.stampedLocalRect.translated(origin);
        return spec.targetRect.translated(origin);
    }
    if (!spec.alternateTarget.isEmpty()) {
        if (m_ink.hasCarry) {
            const auto center = inkCarryWorldRect().center();
            if ((center - spec.alternateTarget.center() - origin).manhattanLength()
                < (center - spec.targetRect.center() - origin).manhattanLength())
                return spec.alternateTarget.translated(origin);
        } else if (m_ink.stamped) {
            return m_ink.stampedLocalRect.translated(origin);
        }
    }
    return spec.targetRect.translated(origin);
}

QRectF WorldSimulation::inkCarryWorldRect() const
{
    if (!m_level.inkPuzzle || !m_ink.hasCarry)
        return {};
    if (m_level.inkPuzzle->freeStamp) {
        QRectF bounds;
        for (const QRectF &r : inkCarryWorldRects())
            bounds = bounds.united(r);
        return bounds;
    }
    const QRectF lens = window(m_level.inkPuzzle->traceSheet);
    return lens.isEmpty() ? QRectF() : m_ink.carryLocalRect.translated(lens.topLeft());
}

bool WorldSimulation::inkCanCapture() const
{
    if (!m_level.inkPuzzle)
        return false;
    const auto &spec = *m_level.inkPuzzle;
    if (m_ink.stamped && !spec.canReprint())
        return false;
    const QRectF lens = window(spec.traceSheet);
    if (lens.isEmpty())
        return false;
    if (spec.freeStamp) {
        const auto pieces = inkPreviewCaptureWorldRects();
        qreal area = 0.0;
        for (const QRectF &r : pieces)
            area += r.width() * r.height();
        return !pieces.isEmpty() && area >= 200.0;
    }
    const QRectF tmpl = inkTemplateWorldRect();
    if (tmpl.isEmpty())
        return false;
    if (spec.cropTemplate) {
        if (tmpl.width() + 0.5 < spec.minTemplateWidth || tmpl.height() + 0.5 < spec.templateRect.height())
            return false;
    } else if (!inside(window(spec.sourceSheet), tmpl)) {
        return false;
    }
    return lens.adjusted(-1.0, -1.0, 1.0, 1.0).contains(tmpl);
}

bool WorldSimulation::inkTargetAligned() const
{
    if (!m_level.inkPuzzle || !m_ink.hasCarry)
        return false;
    const auto &spec = *m_level.inkPuzzle;
    if (spec.freeStamp) {
        const auto sheet = inkFreeTargetSheet();
        if (!sheet)
            return false;
        const QRectF win = window(*sheet);
        const QPointF origin = paper(*sheet).worldOrigin;
        const auto &page = m_level.page(*sheet);
        const auto pieces = inkCarryWorldRects();
        for (const QRectF &piece : pieces) {
            for (const QRectF &plat : page.platforms) {
                if (intersects(piece, plat.translated(origin).intersected(win)))
                    return false;
            }
            for (const Spike &sp : page.spikes) {
                if (intersects(piece, visibleSpike(sp.rect.translated(origin), win)))
                    return false;
            }
            for (const Gate &gate : page.gates) {
                if (intersects(piece, gate.rect.translated(origin).intersected(win)))
                    return false;
            }
            for (const Button &btn : page.buttons) {
                if (intersects(piece, btn.rect.translated(origin).intersected(win)))
                    return false;
            }
            for (const LaserEmitter &em : page.lasers) {
                if (intersects(piece, em.nozzle().translated(origin).intersected(win)))
                    return false;
            }
            for (const LaserReceiver &rec : page.receivers) {
                if (intersects(piece, rec.rect.translated(origin).intersected(win)))
                    return false;
            }
            if (page.flag) {
                const QRectF flagBox(*page.flag + origin - QPointF(10, 28), QSizeF(20, 28));
                if (intersects(piece, flagBox.intersected(win)))
                    return false;
            }
        }
        return true;
    }
    const QRectF carry = inkCarryWorldRect();
    if (carry.isEmpty())
        return false;
    const QRectF target = inkTargetWorldRect();
    if (!inside(window(spec.targetSheet), target))
        return false;
    const QPointF delta = carry.topLeft() - target.topLeft();
    return qAbs(delta.x()) <= spec.alignTolerance && qAbs(delta.y()) <= spec.alignTolerance;
}

bool WorldSimulation::inkTargetBlocked() const
{
    if (!m_level.inkPuzzle)
        return false;
    const auto &spec = *m_level.inkPuzzle;
    if (m_ink.stamped && !spec.canReprint())
        return false;
    if (spec.freeStamp) {
        const auto sheet = inkFreeTargetSheet();
        if (!sheet)
            return false;
        const auto pieces = inkCarryWorldRects();
        const QRectF win = window(*sheet);
        for (const auto &body : m_bodies) {
            if (occupies(body, *sheet)) {
                for (const QRectF &piece : pieces) {
                    if (intersects(body.body, piece.intersected(win)))
                        return true;
                }
            }
            if (m_ink.stamped && occupies(body, m_ink.stampedSheet)) {
                const QPointF oldOrigin = paper(m_ink.stampedSheet).worldOrigin;
                for (const QRectF &localOld : m_ink.stampedPieces) {
                    const QRectF old = localOld.translated(oldOrigin);
                    const bool overlapsX = body.body.right() > old.left() && body.body.left() < old.right();
                    if (overlapsX && (intersects(body.body, old)
                                      || qAbs(body.body.bottom() - old.top()) < 0.5
                                      || qAbs(body.body.top() - old.bottom()) < 0.5))
                        return true;
                }
            }
        }
        return false;
    }
    const QRectF target = inkTargetWorldRect().intersected(window(spec.targetSheet));
    if (target.isEmpty())
        return false;
    for (const auto &body : m_bodies) {
        if (!occupies(body, spec.targetSheet))
            continue;
        if (intersects(body.body, target))
            return true;
        if (m_ink.stamped) {
            const auto old = m_ink.stampedLocalRect.translated(paper(spec.targetSheet).worldOrigin);
            const bool overlaps = body.body.right() > old.left() && body.body.left() < old.right();
            if (overlaps && (intersects(body.body, old)
                             || qAbs(body.body.bottom() - old.top()) < 0.5
                             || qAbs(body.body.top() - old.bottom()) < 0.5))
                return true;
        }
    }
    return false;
}

void WorldSimulation::settleInkRelease(StepEvents &events)
{
    if (!m_level.inkPuzzle)
        return;
    const auto &spec = *m_level.inkPuzzle;
    if (m_ink.stamped && !spec.canReprint())
        return;
    const QRectF lens = window(spec.traceSheet);
    if (lens.isEmpty())
        return;
    if (m_ink.hasCarry && inkTargetAligned()) {
        if (inkTargetBlocked()) {
            m_ink.rejectFeedback = 1.0;
            m_ink.lastAction = InkAction::BlockedByBody;
            events.inkAction = InkAction::BlockedByBody;
            return;
        }
        if (spec.freeStamp) {
            const Sheet destSheet = *inkFreeTargetSheet();
            const QPointF origin = paper(destSheet).worldOrigin;
            m_ink.stamped = true;
            m_ink.stampedSheet = destSheet;
            m_ink.stampedPieces.clear();
            QRectF bounds;
            for (const QRectF &worldRect : inkCarryWorldRects()) {
                const QRectF local = worldRect.translated(-origin);
                m_ink.stampedPieces.append(local);
                bounds = bounds.united(local);
            }
            m_ink.stampedLocalRect = bounds;
            m_ink.hasCarry = false;
            m_ink.carryLocalRect = QRectF();
            m_ink.carryPieces.clear();
            m_ink.stampFeedback = 1.0;
            m_ink.rejectFeedback = 0.0;
            m_ink.lastAction = InkAction::Stamped;
            events.inkAction = InkAction::Stamped;
            updateButtons(events);
            return;
        }
        m_ink.stamped = true;
        m_ink.stampedSheet = spec.targetSheet;
        m_ink.stampedLocalRect = inkTargetWorldRect().translated(-paper(spec.targetSheet).worldOrigin);
        m_ink.stampedPieces = {m_ink.stampedLocalRect};
        m_ink.hasCarry = false;
        m_ink.carryLocalRect = QRectF();
        m_ink.carryPieces.clear();
        m_ink.stampFeedback = 1.0;
        m_ink.rejectFeedback = 0.0;
        m_ink.lastAction = InkAction::Stamped;
        events.inkAction = InkAction::Stamped;
        return;
    }
    if (m_ink.hasCarry && spec.freeStamp) {
        // In free-stamp mode, never accidentally overwrite carried ink with side-ledge terrain while trying to stamp!
        // Players can either stamp into an open spot (which empties the frame) or right-click Trace to discard.
        m_ink.rejectFeedback = 0.7;
        m_ink.lastAction = InkAction::Misaligned;
        events.inkAction = InkAction::Misaligned;
        return;
    }
    if (inkCanCapture()) {
        m_ink.hasCarry = true;
        m_ink.carryPieces.clear();
        QRectF bounds;
        for (const QRectF &worldRect : inkPreviewCaptureWorldRects()) {
            const QRectF local = worldRect.translated(-lens.topLeft());
            m_ink.carryPieces.append(local);
            bounds = bounds.united(local);
        }
        m_ink.carryLocalRect = bounds;
        m_ink.captureFeedback = 1.0;
        m_ink.rejectFeedback = 0.0;
        m_ink.lastAction = InkAction::Captured;
        events.inkAction = InkAction::Captured;
        return;
    }
    if (m_ink.hasCarry) {
        m_ink.rejectFeedback = 0.7;
        m_ink.lastAction = InkAction::Misaligned;
        events.inkAction = InkAction::Misaligned;
    }
}

bool WorldSimulation::clearCarriedInk()
{
    if (!m_level.inkPuzzle || !m_ink.hasCarry)
        return false;
    m_ink.hasCarry = false;
    m_ink.carryLocalRect = {};
    m_ink.carryPieces.clear();
    m_ink.rejectFeedback = 0.0;
    m_ink.lastAction = InkAction::None;
    return true;
}

bool WorldSimulation::versoLeafAligned() const
{
    if (!m_level.verso)
        return false;
    const auto &spec = *m_level.verso;
    const QRectF leaf = window(spec.leafSheet);
    const QRectF crease = window(spec.creaseSheet);
    if (leaf.isEmpty() || crease.isEmpty())
        return false;
    const qreal top = qMax(leaf.top(), crease.top());
    const qreal bottom = qMin(leaf.bottom(), crease.bottom());
    if (bottom - top < spec.minOverlap)
        return false;
    const qreal gap = spec.creaseEdge == Qt::LeftEdge
        ? qAbs(crease.left() - leaf.right())
        : qAbs(leaf.left() - crease.right());
    return gap <= spec.alignTolerance;
}

bool WorldSimulation::versoLeafOccupied() const
{
    if (!m_level.verso)
        return false;
    const Sheet leaf = m_level.verso->leafSheet;
    return std::any_of(m_bodies.cbegin(), m_bodies.cend(), [&](const BodyState &body) {
        return body.owner == leaf || occupies(body, leaf);
    });
}

bool WorldSimulation::versoCanFlip() const
{
    return m_level.verso && versoLeafAligned() && !versoLeafOccupied();
}

QRectF WorldSimulation::versoClipWorldRect() const
{
    if (!m_level.verso)
        return {};
    const auto &spec = *m_level.verso;
    const QRectF crease = window(spec.creaseSheet);
    if (crease.isEmpty())
        return {};
    const qreal edgeX = spec.creaseEdge == Qt::LeftEdge ? crease.left() : crease.right();
    const bool portedCrease = m_level.paper(spec.creaseSheet).seamEdges.testFlag(spec.creaseEdge)
        && !m_level.paper(spec.creaseSheet).ports.isEmpty();
    qreal centerY = portedCrease ? (crease.top() + 92.0) : crease.center().y();
    if (versoLeafAligned()) {
        const QRectF leaf = window(spec.leafSheet);
        const qreal top = qMax(leaf.top(), crease.top());
        const qreal bottom = qMin(leaf.bottom(), crease.bottom());
        centerY = portedCrease
            ? qBound(top + 22.0, crease.top() + 92.0, bottom - 22.0)
            : (top + bottom) * 0.5;
    }
    return QRectF(edgeX - 24.0, centerY - 22.0, 48.0, 44.0);
}

bool WorldSimulation::linkagePlayerNear() const
{
    if (!m_level.linkage || m_bodies.isEmpty())
        return false;
    const auto &spec = *m_level.linkage;
    const auto &player = m_bodies.front();
    if (!occupies(player, spec.sheet))
        return false;
    const QRectF zone = spec.interactZone.translated(paper(spec.sheet).worldOrigin).intersected(window(spec.sheet));
    return !zone.isEmpty() && intersects(player.body, zone);
}

QPointF WorldSimulation::linkageLeverWorldPos() const
{
    if (!m_level.linkage)
        return {};
    const auto &spec = *m_level.linkage;
    return spec.leverAnchor + paper(spec.sheet).worldOrigin;
}

void WorldSimulation::mirrorVersoLeaf()
{
    if (!m_level.verso)
        return;
    const Sheet leaf = m_level.verso->leafSheet;
    const int idx = sheetIndex(leaf);
    const qreal width = m_level.papers[idx].maximum.width();
    auto &page = m_level.pages[idx];
    const auto mirrorRect = [&](QRectF &r) { r.moveLeft(width - r.right()); };
    for (auto &plat : page.platforms)
        mirrorRect(plat);
    for (auto &spike : page.spikes)
        mirrorRect(spike.rect);
    for (auto &button : page.buttons)
        mirrorRect(button.rect);
    for (auto &gate : page.gates)
        mirrorRect(gate.rect);
    if (page.flag)
        page.flag->setX(width - page.flag->x());

    const auto oldEdges = m_level.papers[idx].seamEdges;
    Qt::Edges mirrored = oldEdges & (Qt::TopEdge | Qt::BottomEdge);
    if (oldEdges.testFlag(Qt::LeftEdge))
        mirrored |= Qt::RightEdge;
    if (oldEdges.testFlag(Qt::RightEdge))
        mirrored |= Qt::LeftEdge;
    m_level.papers[idx].seamEdges = mirrored;

    for (auto &port : m_level.papers[idx].ports) {
        if (port.edge == Qt::LeftEdge) {
            port.edge = Qt::RightEdge;
        } else if (port.edge == Qt::RightEdge) {
            port.edge = Qt::LeftEdge;
        } else {
            const qreal oldStart = port.start;
            const qreal oldEnd = port.end;
            port.start = width - oldEnd;
            port.end = width - oldStart;
        }
    }
}

void WorldSimulation::settleVersoFlip(StepEvents &events)
{
    if (!m_level.verso)
        return;
    if (!versoLeafAligned()) {
        m_verso.rejectFeedback = 0.8;
        m_verso.lastAction = VersoAction::NotAligned;
        events.versoAction = VersoAction::NotAligned;
        return;
    }
    if (versoLeafOccupied()) {
        m_verso.rejectFeedback = 1.0;
        m_verso.lastAction = VersoAction::BlockedByBody;
        events.versoAction = VersoAction::BlockedByBody;
        return;
    }
    mirrorVersoLeaf();
    m_verso.flipped = !m_verso.flipped;
    m_verso.flipFeedback = 1.0;
    m_verso.rejectFeedback = 0.0;
    m_verso.lastAction = VersoAction::Flipped;
    m_seams = findSeams(m_level, m_layout);
    events.versoAction = VersoAction::Flipped;
}

QRectF WorldSimulation::axisBounds(const BodyState &body, bool horizontal) const
{
    QRectF result = window(body.owner);
    for (const auto &seam : m_seams) {
        if (!seam.involves(body.owner) || !seam.fits(body.body) || seam.vertical == horizontal)
            continue;
        const QRectF neighbor = window(seam.other(body.owner));
        if (horizontal) {
            if (body.owner == seam.first)
                result.setRight(qMax(result.right(), neighbor.right()));
            else
                result.setLeft(qMin(result.left(), neighbor.left()));
        } else {
            if (body.owner == seam.first)
                result.setBottom(qMax(result.bottom(), neighbor.bottom()));
            else
                result.setTop(qMin(result.top(), neighbor.top()));
        }
    }
    for (const auto &seam : m_seams) {
        if (!seam.involves(body.owner) || seam.vertical != horizontal
            || !seam.fits(body.body) || !seam.straddles(body.body))
            continue;
        if (horizontal) {
            result.setLeft(qMax(result.left(), seam.start));
            result.setRight(qMin(result.right(), seam.end));
        } else {
            result.setTop(qMax(result.top(), seam.start));
            result.setBottom(qMin(result.bottom(), seam.end));
        }
    }
    return result;
}

bool WorldSimulation::occupies(const BodyState &body, Sheet sheet) const
{
    return body.owner == sheet || std::any_of(m_seams.cbegin(), m_seams.cend(), [&](const OpenSeam &seam) {
        return seam.involves(body.owner) && seam.other(body.owner) == sheet
            && seam.fits(body.body) && seam.straddles(body.body);
    });
}

bool WorldSimulation::sharesSheet(const BodyState &a, const BodyState &b) const
{
    for (Sheet sheet : playableSheets) {
        if (occupies(a, sheet) && occupies(b, sheet))
            return true;
    }
    return false;
}

QList<QRectF> WorldSimulation::obstacles(const BodyState &body, bool hazards) const
{
    QList<QRectF> result;
    for (const Sheet sheet : playableSheets) {
        const bool connected = std::any_of(m_seams.cbegin(), m_seams.cend(), [&](const OpenSeam &seam) {
            return seam.involves(body.owner) && seam.other(body.owner) == sheet && seam.fits(body.body);
        });
        if (hazards ? !occupies(body, sheet) : sheet != body.owner && !connected)
            continue;
        const QPointF origin = paper(sheet).worldOrigin;
        const QRectF crop = window(sheet);
        const auto &page = m_level.page(sheet);
        const auto append = [&](const QRectF &rect) {
            const QRectF clipped = rect.translated(origin).intersected(crop);
            if (!clipped.isEmpty())
                result.append(clipped);
        };
        if (hazards) {
            for (const Spike &spike : page.spikes) {
                const auto clipped = visibleSpike(spike.rect.translated(origin), crop);
                if (!clipped.isEmpty())
                    result.append(clipped);
            }
        } else {
            for (const auto &platform : page.platforms)
                append(platform);
            if (m_level.inkPuzzle && m_ink.stamped) {
                const Sheet ownerSheet = m_level.inkPuzzle->freeStamp ? m_ink.stampedSheet : m_level.inkPuzzle->targetSheet;
                if (sheet == ownerSheet) {
                    if (!m_ink.stampedPieces.isEmpty()) {
                        for (const auto &piece : m_ink.stampedPieces)
                            append(piece);
                    } else {
                        append(m_ink.stampedLocalRect);
                    }
                }
            }
            for (const auto &gate : page.gates) {
                if (!pressed(gate.buttonId))
                    append(gate.rect);
            }
        }
    }
    return result;
}

bool WorldSimulation::canOccupy(qsizetype index, const QRectF &candidate) const
{
    BodyState body = m_bodies[index];
    body.body = candidate;
    for (const bool hazards : {false, true}) {
        for (const auto &rect : obstacles(body, hazards)) {
            if (intersects(candidate, rect))
                return false;
        }
    }
    for (qsizetype other = 0; other < m_bodies.size(); ++other) {
        if (other != index && sharesSheet(body, m_bodies[other]) && intersects(candidate, m_bodies[other].body))
            return false;
    }
    return true;
}

bool WorldSimulation::recoverSeam(qsizetype index, const OpenSeam &broken)
{
    auto &body = m_bodies[index];
    const QRectF page = window(body.owner);
    QRectF restore = body.body;
    restore.moveLeft(qBound(page.left(), restore.left(), page.right() - restore.width()));
    restore.moveTop(qBound(page.top(), restore.top(), page.bottom() - restore.height()));
    const int insideDirection = body.owner == broken.first ? -1 : 1;
    const int depth = qCeil(broken.vertical ? page.height() : page.width());
    // Search behind the broken edge, preferring smaller displacements along the opening.
    for (int distance = 0; distance <= qCeil(page.width() + page.height()); ++distance) {
        for (int inward = qMin(distance, depth); inward >= 0; --inward) {
            const int along = distance - inward;
            for (const int sign : {-1, 1}) {
                const QPointF offset = broken.vertical ? QPointF(along * sign, inward * insideDirection)
                                                       : QPointF(inward * insideDirection, along * sign);
                const auto candidate = restore.translated(offset);
                if (inside(page, candidate) && canOccupy(index, candidate)) {
                    body.body = candidate;
                    body.motionX = 0;
                    body.velocityY = 0;
                    return true;
                }
            }
        }
    }
    return false;
}

qreal WorldSimulation::moveAxis(qsizetype index, qreal distance, bool horizontal, int pushes)
{
    auto &body = m_bodies[index];
    const QRectF area = axisBounds(body, horizontal);
    if (horizontal) {
        distance = qBound(qMin(0.0, area.left() - body.body.left()), distance,
                          qMax(0.0, area.right() - body.body.right()));
    } else {
        distance = qBound(qMin(0.0, area.top() - body.body.top()), distance,
                          qMax(0.0, area.bottom() - body.body.bottom()));
    }
    for (const auto &solid : obstacles(body))
        distance = axisLimit(body.body, solid, distance, horizontal);

    const qreal direction = distance > 0 ? 1 : -1;
    BodyState destination = body;
    destination.body.translate(horizontal ? QPointF(distance, 0) : QPointF(0, distance));
    QList<qsizetype> contacts;
    for (qsizetype other = 0; other < m_bodies.size(); ++other) {
        if (other != index && (sharesSheet(body, m_bodies[other]) || sharesSheet(destination, m_bodies[other]))
            && axisLimit(body.body, m_bodies[other].body, distance, horizontal) != distance)
            contacts.append(other);
    }
    std::sort(contacts.begin(), contacts.end(), [&](qsizetype a, qsizetype b) {
        const auto &first = m_bodies[a].body;
        const auto &second = m_bodies[b].body;
        const qreal offset = horizontal ? first.center().x() - second.center().x()
                                        : first.center().y() - second.center().y();
        return offset * direction < 0;
    });
    for (const qsizetype other : contacts) {
        auto &obstacle = m_bodies[other];
        const qreal limit = axisLimit(body.body, obstacle.body, distance, horizontal);
        if (qAbs(distance - limit) <= tolerance)
            continue;
        if (pushes > 0 && (pushes > 1 || other > 0)) {
            const qreal push = pushes == 1 ? direction * qMin(qAbs(distance - limit), pushSpeed * stepSeconds)
                                           : distance - limit;
            const qreal moved = moveAxis(other, push, horizontal, pushes - 1);
            if (horizontal)
                obstacle.motionX = moved / stepSeconds;
        }
        distance = axisLimit(body.body, obstacle.body, distance, horizontal);
    }
    body.body.translate(horizontal ? QPointF(distance, 0) : QPointF(0, distance));
    return distance;
}

bool WorldSimulation::carryEdge(qsizetype index, bool horizontal)
{
    const auto &body = m_bodies[index];
    const QRectF area = axisBounds(body, horizontal);
    const qreal minimum = horizontal ? area.left() - body.body.left() : area.top() - body.body.top();
    const qreal maximum = horizontal ? area.right() - body.body.right() : area.bottom() - body.body.bottom();
    const qreal distance = minimum > tolerance ? minimum : maximum < -tolerance ? maximum : 0;
    if (distance == 0)
        return true;
    return qAbs(moveAxis(index, distance, horizontal, m_bodies.size() + 1) - distance) < tolerance;
}

void WorldSimulation::transfer(BodyState &body, StepEvents &events)
{
    for (const auto &seam : m_seams) {
        if (!seam.involves(body.owner) || !seam.fits(body.body))
            continue;
        const qreal near = seam.vertical ? body.body.top() : body.body.left();
        const qreal far = seam.vertical ? body.body.bottom() : body.body.right();
        const bool crossed = body.owner == seam.first ? near >= seam.axis : far <= seam.axis;
        if (!crossed)
            continue;
        body.owner = seam.other(body.owner);
        const QRectF area = window(body.owner);
        if (seam.vertical)
            body.body.moveTop(qBound(area.top(), body.body.top(), area.bottom() - body.body.height()));
        else
            body.body.moveLeft(qBound(area.left(), body.body.left(), area.right() - body.body.width()));
        events.transferred = true;
        return;
    }
}

QSet<QString> WorldSimulation::traceLasers(const QSet<QString> &openGates)
{
    QSet<QString> powered;
    m_laserSegments.clear();
    for (Sheet source : playableSheets) {
        const QPointF sourceOrigin = paper(source).worldOrigin;
        for (const auto &emitter : m_level.page(source).lasers) {
            if (visibleSpike(emitter.nozzle().translated(sourceOrigin), window(source)).isEmpty())
                continue;
            const bool horizontal = emitter.dir.x() != 0;
            const qreal sign = horizontal ? emitter.dir.x() : emitter.dir.y();
            const QPointF origin = emitter.pos + sourceOrigin;
            const qreal across = horizontal ? origin.y() : origin.x();
            const auto limits = [&](const QRectF &rect) {
                const qreal low = horizontal ? rect.left() : rect.top();
                const qreal high = horizontal ? rect.right() : rect.bottom();
                return sign > 0 ? std::pair{low, high} : std::pair{-high, -low};
            };
            const auto onRay = [&](const QRectF &rect) {
                return !rect.isEmpty() && (horizontal ? across >= rect.top() && across < rect.bottom()
                                                       : across >= rect.left() && across < rect.right());
            };
            const auto pointAt = [&](qreal along) {
                return horizontal ? QPointF(sign * along, across) : QPointF(across, sign * along);
            };

            Sheet sheet = source;
            qreal start = sign * (horizontal ? origin.x() : origin.y());
            constexpr int maxHops = 4;
            for (int hop = 0; hop <= maxHops; ++hop) {
                const QRectF area = window(sheet);
                if (!onRay(area))
                    break;
                const auto [entry, boundary] = limits(area);
                start = qMax(start, entry);
                if (start >= boundary)
                    break;

                qreal end = boundary;
                const LaserReceiver *hit = nullptr;
                const auto block = [&](const QRectF &rect, const LaserReceiver *receiver = nullptr) {
                    if (!onRay(rect))
                        return;
                    const auto [near, far] = limits(rect);
                    const qreal contact = qMax(near, start);
                    if (far > start && contact < end) {
                        end = contact;
                        hit = receiver;
                    }
                };
                const auto &page = m_level.page(sheet);
                const QPointF offset = paper(sheet).worldOrigin;
                for (const auto &platform : page.platforms)
                    block(platform.translated(offset).intersected(area));
                if (m_level.inkPuzzle && m_ink.stamped) {
                    const Sheet ownerSheet = m_level.inkPuzzle->freeStamp ? m_ink.stampedSheet : m_level.inkPuzzle->targetSheet;
                    if (sheet == ownerSheet) {
                        if (!m_ink.stampedPieces.isEmpty()) {
                            for (const auto &piece : m_ink.stampedPieces)
                                block(piece.translated(offset).intersected(area));
                        } else {
                            block(m_ink.stampedLocalRect.translated(offset).intersected(area));
                        }
                    }
                }
                for (const auto &gate : page.gates) {
                    if (!openGates.contains(gate.buttonId))
                        block(gate.rect.translated(offset).intersected(area));
                }
                for (qsizetype index = 0; index < crateCount(); ++index) {
                    if (occupies(crate(index), sheet))
                        block(crate(index).body.intersected(area));
                }
                for (const auto &receiver : page.receivers)
                    block(visibleSpike(receiver.rect.translated(offset), area), &receiver);

                if (hit)
                    powered.insert(hit->id);
                if (end > start || hit)
                    m_laserSegments.append({sheet, pointAt(start), pointAt(end), emitter.lethal, hit != nullptr});
                if (end < boundary || hop == maxHops)
                    break;
                const auto seam = std::find_if(m_seams.cbegin(), m_seams.cend(), [&](const OpenSeam &candidate) {
                    return candidate.vertical != horizontal
                        && (sign > 0 ? candidate.first : candidate.second) == sheet
                        && across > candidate.start && across < candidate.end;
                });
                if (seam == m_seams.cend())
                    break;
                sheet = seam->other(sheet);
                start = limits(window(sheet)).first;
            }
        }
    }
    return powered;
}

bool WorldSimulation::updateButtons(StepEvents &events)
{
    QSet<QString> down;
    for (Sheet sheet : playableSheets) {
        for (const Button &button : m_level.page(sheet).buttons) {
            const QRectF pad = button.rect.translated(paper(sheet).worldOrigin).intersected(window(sheet));
            for (const auto &body : m_bodies) {
                if ((!button.crateOnly || &body != &m_bodies.front())
                    && occupies(body, sheet) && intersects(body.body, pad))
                    down.insert(button.id);
            }
        }
    }
    if (m_level.linkage) {
        const auto &link = *m_level.linkage;
        if (!m_linkage.toggled && down.contains(link.sourceButtonId))
            down.insert(link.highGateId);
        if (m_linkage.toggled)
            down.insert(link.lowGateId);
    }
    // Begin with physical buttons so a receiver cannot hold open a gate blocking its own beam.
    // Opening gates can only expose more receivers, so cascades settle in this step.
    while (true) {
        const auto powered = traceLasers(down);
        if ((powered - down).isEmpty())
            break;
        down.unite(powered);
    }
    const auto released = m_pressed - down;
    events.buttonChanged |= m_pressed != down;
    m_pressed = down;
    if (released.isEmpty())
        return true;
    for (Sheet sheet : playableSheets) {
        for (const auto &gate : m_level.page(sheet).gates) {
            if (!released.contains(gate.buttonId))
                continue;
            const QRectF rect = gate.rect.translated(paper(sheet).worldOrigin).intersected(window(sheet));
            for (qsizetype index = 0; index < m_bodies.size(); ++index) {
                auto &body = m_bodies[index];
                if (!occupies(body, sheet) || !intersects(body.body, rect))
                    continue;
                const bool horizontal = gate.rect.height() >= gate.rect.width();
                const qreal previous = horizontal ? body.body.center().x() - body.motionX * stepSeconds
                                                  : body.body.center().y() - body.velocityY * stepSeconds;
                const bool preferNear = previous <= (horizontal ? rect.center().x() : rect.center().y());
                bool moved = false;
                for (const bool near : {preferNear, !preferNear}) {
                    QRectF safe = body.body;
                    if (horizontal)
                        safe.moveLeft(near ? rect.left() - safe.width() : rect.right());
                    else
                        safe.moveTop(near ? rect.top() - safe.height() : rect.bottom());
                    if (!inside(window(body.owner), safe) || !canOccupy(index, safe))
                        continue;
                    body.body = safe;
                    if (horizontal)
                        body.motionX = 0;
                    else
                        body.velocityY = 0;
                    moved = true;
                    break;
                }
                if (!moved)
                    return false;
            }
        }
    }
    return true;
}

ResetReason WorldSimulation::sweepWindows(const LevelLayout &target, StepEvents &events)
{
    const LevelLayout start = m_layout;
    qreal travel = 0;
    for (Sheet sheet : sheets) {
        const int index = sheetIndex(sheet);
        const auto &from = start[index];
        const auto &to = target[index];
        const QPointF slide = to.worldOrigin - from.worldOrigin;
        const QPointF leading = to.cropRect.topLeft() - from.cropRect.topLeft();
        const QPointF trailing = to.cropRect.bottomRight() - from.cropRect.bottomRight();
        travel = qMax(travel, qMax(qAbs(slide.x()), qAbs(slide.y()))
            + qMax(qMax(qAbs(leading.x()), qAbs(leading.y())), qMax(qAbs(trailing.x()), qAbs(trailing.y()))));
    }
    const int substeps = qCeil(travel);
    for (int substep = 1; substep <= substeps; ++substep) {
        const qreal fraction = qreal(substep) / substeps;
        const LevelLayout previous = m_layout;
        const auto oldSeams = m_seams;
        for (Sheet sheet : sheets) {
            const int index = sheetIndex(sheet);
            const auto &from = start[index];
            const auto &to = target[index];
            m_layout[index] = {from.worldOrigin + (to.worldOrigin - from.worldOrigin) * fraction,
                               interpolate(from.cropRect, to.cropRect, fraction)};
        }
        m_seams = findSeams(m_level, m_layout);
        for (auto &body : m_bodies) {
            const auto &old = previous[sheetIndex(body.owner)];
            body.body.translate(paper(body.owner).worldOrigin - old.worldOrigin);
        }
        for (qsizetype index = 0; index < m_bodies.size(); ++index) {
            auto &body = m_bodies[index];
            const QPointF movement = paper(body.owner).worldOrigin - previous[sheetIndex(body.owner)].worldOrigin;
            const auto before = body.body.translated(-movement);
            for (const auto &old : oldSeams) {
                if (!old.involves(body.owner) || !old.fits(before) || !old.straddles(before))
                    continue;
                const bool usable = std::any_of(m_seams.cbegin(), m_seams.cend(), [&](const OpenSeam &seam) {
                    return seam.sameConnection(old) && seam.fits(body.body);
                });
                if (old.straddles(body.body.translated(-movement))
                    && (!usable || !canOccupy(index, body.body))) {
                    if (!recoverSeam(index, old))
                        return ResetReason::BrokenSeam;
                    events.seamRecovered = true;
                    break;
                }
            }
            if (!carryEdge(index, true) || !carryEdge(index, false))
                return ResetReason::Crush;
            transfer(body, events);
        }
        if (const auto reason = testHazards(false); reason != ResetReason::None)
            return reason;
        if (!updateButtons(events))
            return ResetReason::ClosingGate;
        if (const auto reason = testHazards(); reason != ResetReason::None)
            return reason;
    }
    return ResetReason::None;
}

ResetReason WorldSimulation::testHazards(bool checkLasers) const
{
    for (const auto &body : m_bodies) {
        for (const auto &spike : obstacles(body, true)) {
            if (intersects(body.body, spike))
                return ResetReason::Spikes;
        }
    }
    if (checkLasers) {
        const QRectF hitbox = player().body.adjusted(2, 2, -2, -2);
        for (const auto &segment : m_laserSegments) {
            if (!segment.lethal || !occupies(player(), segment.sheet))
                continue;
            const QRectF beam = QRectF(segment.start, segment.end).normalized();
            if (beam.width() > 0 && beam.top() > hitbox.top() && beam.top() < hitbox.bottom()
                && overlap(beam.left(), beam.right(), hitbox.left(), hitbox.right()))
                return ResetReason::Laser;
            if (beam.height() > 0 && beam.left() > hitbox.left() && beam.left() < hitbox.right()
                && overlap(beam.top(), beam.bottom(), hitbox.top(), hitbox.bottom()))
                return ResetReason::Laser;
        }
    }
    return ResetReason::None;
}

StepEvents WorldSimulation::reset(StepEvents events, ResetReason reason)
{
    if (m_level.verso && m_verso.flipped)
        mirrorVersoLeaf();
    start(m_level, m_initial);
    events.reset = reason;
    return events;
}

StepEvents WorldSimulation::step(const LevelLayout &layout, MoveInput input)
{
    StepEvents events;
    if (m_completed)
        return events;

    ++m_ticks;
    for (auto &body : m_bodies)
        body.motionX = 0;
    const auto reason = sweepWindows(layout, events);
    if (reason != ResetReason::None)
        return reset(events, reason);

    if (m_level.inkPuzzle) {
        m_ink.captureFeedback = qMax(0.0, m_ink.captureFeedback - stepSeconds * 2.2);
        m_ink.stampFeedback = qMax(0.0, m_ink.stampFeedback - stepSeconds * 1.8);
        m_ink.rejectFeedback = qMax(0.0, m_ink.rejectFeedback - stepSeconds * 2.5);
        if (m_level.inkPuzzle->freeStamp && m_ink.hasCarry) {
            const QRectF traceInner = QRectF(QPointF(), window(m_level.inkPuzzle->traceSheet).size()).adjusted(4.0, 4.0, -4.0, -4.0);
            if (!traceInner.isEmpty() && !traceInner.contains(m_ink.carryLocalRect)) {
                QList<QRectF> trimmed;
                QRectF bounds;
                for (const QRectF &piece : m_ink.carryPieces) {
                    const QRectF clipped = piece.intersected(traceInner);
                    if (clipped.width() >= 8.0 && clipped.height() >= 8.0) {
                        trimmed.append(clipped);
                        bounds = bounds.united(clipped);
                    }
                }
                if (trimmed.isEmpty()) {
                    m_ink.hasCarry = false;
                    m_ink.carryLocalRect = {};
                    m_ink.carryPieces.clear();
                } else {
                    m_ink.carryPieces = trimmed;
                    m_ink.carryLocalRect = bounds;
                }
            }
        }
        if (input.lensReleased)
            settleInkRelease(events);
    }
    if (m_level.verso) {
        m_verso.flipFeedback = qMax(0.0, m_verso.flipFeedback - stepSeconds * 2.4);
        m_verso.rejectFeedback = qMax(0.0, m_verso.rejectFeedback - stepSeconds * 2.6);
        if (input.versoFlip)
            settleVersoFlip(events);
    }
    if (m_level.linkage) {
        m_linkage.toggleFeedback = qMax(0.0, m_linkage.toggleFeedback - stepSeconds * 2.4);
        if (input.interact && linkagePlayerNear()) {
            m_linkage.toggled = !m_linkage.toggled;
            m_linkage.toggleFeedback = 1.0;
            events.linkageToggled = true;
            if (!updateButtons(events))
                return reset(events, ResetReason::ClosingGate);
        }
    }

    // A jump can only use support still present after the window motion.
    const QRectF lens = m_level.lensAntiGravity ? window(Sheet::Lens) : QRectF();
    for (qsizetype index = 0; index < m_bodies.size(); ++index) {
        auto &body = m_bodies[index];
        const int direction = !lens.isEmpty() && lens.contains(body.body.center()) ? -1 : 1;
        const qreal probe = direction * 0.001;
        const qreal moved = moveAxis(index, probe, false);
        body.body.translate(0, -moved);
        if (direction != body.gravityDir || qAbs(moved) > tolerance)
            body.onGround = false;
        else
            body.onGround = true;
        body.gravityDir = direction;
    }

    auto &player = m_bodies.front();
    const bool wasGrounded = player.onGround;
    if (input.jump && player.onGround) {
        player.velocityY = -jumpSpeed * player.gravityDir;
        events.jumped = true;
    }
    if (input.horizontal != 0) {
        m_facing = input.horizontal;
        player.motionX = moveAxis(0, input.horizontal * runSpeed * stepSeconds, true, 1) / stepSeconds;
    }
    for (auto &body : m_bodies)
        transfer(body, events);
    if (const auto reason = testHazards(false); reason != ResetReason::None)
        return reset(events, reason);

    // Move crates first so a crate falling away also releases the player standing on it.
    for (qsizetype index = m_bodies.size() - 1; index >= 0; --index) {
        auto &body = m_bodies[index];
        body.gravityDir = !lens.isEmpty() && lens.contains(body.body.center()) ? -1 : 1;
        body.velocityY += body.gravityDir * gravity * stepSeconds;
        const qreal distance = body.velocityY * stepSeconds;
        const bool stopped = qAbs(moveAxis(index, distance, false) - distance) > tolerance;
        body.onGround = stopped && distance * body.gravityDir > 0;
        if (stopped)
            body.velocityY = 0;
        transfer(body, events);
    }
    if (const auto reason = testHazards(false); reason != ResetReason::None)
        return reset(events, reason);
    if (!updateButtons(events))
        return reset(events, ResetReason::ClosingGate);
    if (const auto reason = testHazards(); reason != ResetReason::None)
        return reset(events, reason);

    events.landed = !wasGrounded && player.onGround;
    m_landing = events.landed ? 0.15 : qMax(0.0, m_landing - stepSeconds);
    if (const auto &flag = m_level.page(player.owner).flag) {
        const QPointF base = *flag + paper(player.owner).worldOrigin;
        const QRectF marker(base - QPointF(5, 26), QSizeF(14, 26));
        if (inside(window(player.owner), marker) && intersects(player.body, marker)) {
            m_completed = true;
            events.completed = true;
        }
    }
    return events;
}
