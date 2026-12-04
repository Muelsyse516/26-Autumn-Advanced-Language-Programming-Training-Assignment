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
            const auto aEdges = level.paper(first).seamEdges;
            const auto bEdges = level.paper(second).seamEdges;
            const qreal top = qMax(a.top(), b.top());
            const qreal bottom = qMin(a.bottom(), b.bottom());
            if (aEdges.testFlag(Qt::RightEdge) && bEdges.testFlag(Qt::LeftEdge)
                && qAbs(b.left() - a.right()) <= maximumGap && bottom - top >= seamOverlap)
                result.append({first, second, false, (a.right() + b.left()) / 2, top, bottom});
            const qreal left = qMax(a.left(), b.left());
            const qreal right = qMin(a.right(), b.right());
            if (aEdges.testFlag(Qt::BottomEdge) && bEdges.testFlag(Qt::TopEdge)
                && qAbs(b.top() - a.bottom()) <= maximumGap && right - left >= seamOverlap)
                result.append({first, second, true, (a.bottom() + b.top()) / 2, left, right});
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
    StepEvents events;
    updateButtons(events);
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
                if (occupies(body, sheet) && intersects(body.body, pad))
                    down.insert(button.id);
            }
        }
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

    // A jump can only use support still present after the window motion.
    const QRectF lens = window(Sheet::Lens);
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
