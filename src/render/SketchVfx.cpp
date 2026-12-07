#include "render/SketchVfx.h"

#include "render/PencilAssets.h"

#include <QtMath>
#include <algorithm>
#include <cmath>

namespace {
constexpr qreal dt = stepSeconds;
constexpr int maxParticles = 240;
}

qreal SketchVfx::rand01()
{
    m_rng ^= m_rng << 13;
    m_rng ^= m_rng >> 17;
    m_rng ^= m_rng << 5;
    return (m_rng & 0xffffu) / 65535.0;
}

qreal SketchVfx::randRange(qreal lo, qreal hi)
{
    return lo + (hi - lo) * rand01();
}

void SketchVfx::resetForStage(const WorldSimulation &world, bool showBanner)
{
    m_particles.clear();
    m_seamGlows.clear();
    m_nearSeams.clear();
    m_gateOpen.clear();
    m_buttonDepth.clear();
    m_resetFlash = 0.0;
    m_pageTurn = showBanner ? 1.0 : 0.0;
    m_bannerAge = showBanner ? 0.0 : 99.0;
    m_shakeTime = 0.0;
    m_runPhase = 0.0;
    m_pushTimer = 0.0;
    m_runDustAccum = 0.0;
    m_tutorialEnabled = showBanner && world.level().number == 1;
    m_tutWalked = false;
    m_tutJumped = false;
    m_tutLifted = false;
    m_tutPushed = false;
    m_tutStitched = false;
    m_tutorialAlpha = {m_tutorialEnabled ? 1.0 : 0.0, 0.0, 0.0, 0.0};
    for (Sheet sheet : playableSheets) {
        const auto &page = world.level().page(sheet);
        for (const auto &btn : page.buttons) {
            const bool down = world.pressed(btn.id);
            m_buttonDepth.insert(btn.id, down ? 1.0 : 0.0);
            m_gateOpen.insert(btn.id, down ? 1.0 : 0.0);
        }
        for (const auto &gate : page.gates) {
            const bool open = world.pressed(gate.buttonId);
            m_gateOpen.insert(gate.buttonId, open ? 1.0 : 0.0);
        }
    }
    updateNearSeams(world);
}

void SketchVfx::updateNearSeams(const WorldSimulation &world)
{
    constexpr qreal previewRange = 52.0;
    m_nearSeams.clear();
    const auto candidates = findSeams(world.level(), world.layout(), previewRange);
    for (const auto &cand : candidates) {
        const bool alreadyOpen = std::any_of(world.seams().cbegin(), world.seams().cend(), [&](const OpenSeam &open) {
            return cand.sameConnection(open);
        });
        if (alreadyOpen)
            continue;
        const QRectF a = world.window(cand.first);
        const QRectF b = world.window(cand.second);
        const qreal gap = cand.vertical ? qAbs(b.top() - a.bottom()) : qAbs(b.left() - a.right());
        const qreal proximity = qBound(0.0, 1.0 - (gap - seamGap) / qMax(1.0, previewRange - seamGap), 1.0);
        if (proximity > 0.02)
            m_nearSeams.append({cand, proximity});
    }
}

void SketchVfx::spawnDust(const QPointF &pos, int count, const QColor &color,
                          qreal speedMin, qreal speedMax, qreal upBias)
{
    for (int i = 0; i < count; ++i) {
        if (m_particles.size() >= maxParticles)
            m_particles.removeFirst();
        const qreal angle = randRange(0.0, 2.0 * M_PI);
        const qreal speed = randRange(speedMin, speedMax);
        VfxParticle p;
        p.kind = VfxParticle::Kind::Dust;
        p.pos = pos + QPointF(randRange(-6.0, 6.0), randRange(-2.5, 2.5));
        p.vel = QPointF(std::cos(angle) * speed, std::sin(angle) * speed * 0.55 + upBias);
        p.size = randRange(3.2, 6.5);
        p.endSize = p.size * 1.65;
        p.life = randRange(0.24, 0.44);
        p.gravity = -18.0;
        p.color = color;
        p.seed = m_rng;
        m_particles.append(p);
    }
}

void SketchVfx::spawnScraps(const QPointF &pos, int count, const QList<QColor> &palette,
                            qreal speedMin, qreal speedMax, qreal upBias)
{
    if (palette.isEmpty())
        return;
    for (int i = 0; i < count; ++i) {
        if (m_particles.size() >= maxParticles)
            m_particles.removeFirst();
        const qreal angle = randRange(-M_PI, 0.0);
        const qreal speed = randRange(speedMin, speedMax);
        VfxParticle p;
        p.kind = VfxParticle::Kind::Scrap;
        p.pos = pos + QPointF(randRange(-7.0, 7.0), randRange(-5.0, 5.0));
        p.vel = QPointF(std::cos(angle) * speed, std::sin(angle) * speed + upBias);
        p.size = randRange(3.8, 7.2);
        p.angle = randRange(0.0, 360.0);
        p.spin = randRange(-420.0, 420.0);
        p.life = randRange(0.45, 0.95);
        p.gravity = 290.0;
        p.color = palette[int(rand01() * palette.size()) % palette.size()];
        p.seed = m_rng;
        m_particles.append(p);
    }
}

void SketchVfx::spawnSparks(const QPointF &pos, int count, const QColor &color,
                            qreal speedMin, qreal speedMax)
{
    for (int i = 0; i < count; ++i) {
        if (m_particles.size() >= maxParticles)
            m_particles.removeFirst();
        const qreal angle = randRange(0.0, 2.0 * M_PI);
        const qreal speed = randRange(speedMin, speedMax);
        VfxParticle p;
        p.kind = VfxParticle::Kind::Spark;
        p.pos = pos + QPointF(randRange(-4.0, 4.0), randRange(-4.0, 4.0));
        p.vel = QPointF(std::cos(angle) * speed, std::sin(angle) * speed);
        p.size = randRange(4.0, 7.5);
        p.angle = randRange(0.0, 90.0);
        p.spin = randRange(-140.0, 140.0);
        p.life = randRange(0.28, 0.52);
        p.gravity = 0.0;
        p.color = color;
        p.seed = m_rng;
        m_particles.append(p);
    }
}

void SketchVfx::spawnRing(const QPointF &pos, qreal startR, qreal endR, const QColor &color, qreal life)
{
    if (m_particles.size() >= maxParticles)
        m_particles.removeFirst();
    VfxParticle p;
    p.kind = VfxParticle::Kind::Ring;
    p.pos = pos;
    p.size = startR;
    p.endSize = endR;
    p.life = life;
    p.color = color;
    p.seed = m_rng;
    m_particles.append(p);
}

void SketchVfx::spawnSlashes(const QPointF &pos)
{
    for (int i = 0; i < 3; ++i) {
        if (m_particles.size() >= maxParticles)
            m_particles.removeFirst();
        VfxParticle p;
        p.kind = VfxParticle::Kind::Slash;
        p.pos = pos + QPointF(randRange(-8.0, 8.0), randRange(-8.0, 8.0));
        p.size = randRange(18.0, 28.0);
        p.angle = randRange(-65.0, 65.0) + i * 52.0;
        p.life = 0.24;
        p.color = Pencil::red;
        p.seed = m_rng;
        m_particles.append(p);
    }
}

void SketchVfx::emitSeamBurst(const OpenSeam &seam, const WorldSimulation &world)
{
    const QRectF firstRect = world.window(seam.first);
    const int samples = qBound(4, qRound((seam.end - seam.start) / 28.0), 10);
    for (int i = 0; i <= samples; ++i) {
        const qreal t = samples > 0 ? qreal(i) / samples : 0.5;
        const qreal along = seam.start + (seam.end - seam.start) * t;
        const QPointF pt = seam.vertical ? QPointF(along, firstRect.bottom())
                                         : QPointF(firstRect.right(), along);
        spawnSparks(pt, 2, Pencil::mint, 20.0, 74.0);
    }
}

VfxStepSignals SketchVfx::observe(const WorldSimulation &world,
                                  const StepEvents &events,
                                  const QList<OpenSeam> &oldSeams,
                                  const LevelLayout &oldLayout,
                                  const QPointF &oldPlayerCenter,
                                  int oldPlayerGravity,
                                  const QVector<QPointF> &oldCrateCenters,
                                  const QVector<int> &oldCrateGravities,
                                  const QSet<QString> &oldPressed)
{
    VfxStepSignals sig;

    // 1. Advance existing particles.
    for (qsizetype i = m_particles.size() - 1; i >= 0; --i) {
        auto &p = m_particles[i];
        p.age += dt;
        if (p.age >= p.life) {
            m_particles.removeAt(i);
            continue;
        }
        p.vel.setY(p.vel.y() + p.gravity * dt);
        if (p.kind == VfxParticle::Kind::Scrap) {
            p.vel.setX(p.vel.x() * 0.96 + std::sin(p.age * 13.0 + p.seed) * 14.0 * dt);
            p.vel.setY(qMin(p.vel.y(), 140.0));
        } else {
            p.vel *= 0.93;
        }
        p.pos += p.vel * dt;
        p.angle += p.spin * dt;
    }

    // 2. Decay screen flash, page-turn veil, chapter banner, shake, seam flashes, push timer.
    m_resetFlash = qMax(0.0, m_resetFlash - dt * 3.4);
    m_pageTurn = qMax(0.0, m_pageTurn - dt / 0.28);
    if (m_bannerAge < 3.0)
        m_bannerAge += dt;
    m_shakeTime = qMax(0.0, m_shakeTime - dt);
    m_pushTimer = qMax(0.0, m_pushTimer - dt);
    updateNearSeams(world);

    for (qsizetype i = m_seamGlows.size() - 1; i >= 0; --i) {
        m_seamGlows[i].flash -= dt * 2.4;
        if (m_seamGlows[i].flash <= 0.0)
            m_seamGlows.removeAt(i);
    }

    // 3. Smoothly animate buttons and sliding gates.
    for (Sheet sheet : playableSheets) {
        const auto &page = world.level().page(sheet);
        const QPointF origin = world.paper(sheet).worldOrigin;
        for (const auto &btn : page.buttons) {
            const bool nowDown = world.pressed(btn.id);
            const bool wasDown = oldPressed.contains(btn.id);
            qreal &depth = m_buttonDepth[btn.id];
            depth += ((nowDown ? 1.0 : 0.0) - depth) * 0.35;
            if (nowDown && !wasDown) {
                sig.buttonPressed = true;
                const QPointF center = btn.rect.center() + origin;
                spawnRing(center, 6.0, 34.0, Pencil::mint, 0.38);
                spawnSparks(center, 6, Pencil::mint, 32.0, 88.0);
            } else if (!nowDown && wasDown) {
                sig.buttonReleased = true;
                spawnDust(btn.rect.center() + origin, 3, QColor(120, 100, 80, 130), 15.0, 42.0, -10.0);
            }
        }
        for (const auto &gate : page.gates) {
            const qreal target = world.pressed(gate.buttonId) ? 1.0 : 0.0;
            qreal &open = m_gateOpen[gate.buttonId];
            const qreal prev = open;
            if (open < target)
                open = qMin(target, open + 0.13);
            else if (open > target)
                open = qMax(target, open - 0.13);
            if (qAbs(open - prev) > 0.01 && (int(world.time() * 60) % 2 == 0)) {
                const QRectF r = gate.rect.translated(origin);
                const bool horizontal = r.width() > r.height();
                const QPointF edgePt = horizontal
                    ? QPointF(r.left() + r.width() * (1.0 - open), r.center().y())
                    : QPointF(r.center().x(), r.top() + r.height() * (1.0 - open));
                spawnDust(edgePt, 1, QColor(115, 92, 74, 120), 12.0, 34.0, -8.0);
            }
        }
    }

    // 4. Shared reset flash for spikes, lasers, crush, broken seams, and closing gates.
    if (events.reset != ResetReason::None) {
        m_resetFlash = 0.85;
        m_pageTurn = 0.55;
        m_shakeTime = 0.24;
        spawnSlashes(oldPlayerCenter);
        spawnScraps(oldPlayerCenter, 12,
                    {QColor("#FFFDF7"), Pencil::red, QColor("#E9DFCE"), Pencil::graphite},
                    55.0, 165.0, -65.0);
        spawnRing(oldPlayerCenter, 8.0, 42.0, Pencil::red, 0.30);
        return sig;
    }

    // 5. Player jump, land, run, crate push, gravity flip.
    const auto &player = world.player();
    const QPointF foot = QPointF(player.body.center().x(),
                                 player.gravityDir > 0 ? player.body.bottom() : player.body.top());
    if (events.jumped) {
        spawnDust(foot, 6, QColor(95, 80, 64, 130), 26.0, 72.0, -14.0 * player.gravityDir);
        spawnScraps(foot, 2, {QColor("#FFFDF7"), QColor("#E8DEC8")}, 28.0, 68.0, -35.0 * player.gravityDir);
    }
    if (events.landed) {
        spawnDust(foot, 7, QColor(90, 74, 58, 145), 34.0, 86.0, -18.0 * player.gravityDir);
    }
    if (player.onGround && qAbs(player.motionX) > 25.0) {
        m_runPhase += dt * 15.0;
        m_runDustAccum += dt;
        if (m_runDustAccum >= 0.14) {
            m_runDustAccum = 0.0;
            spawnDust(foot, 1, QColor(102, 86, 68, 95), 10.0, 28.0, -10.0 * player.gravityDir);
        }
    } else if (!player.onGround) {
        m_runDustAccum = 0.0;
    }

    // Detect crate push by checking crate displacement near player.
    for (qsizetype i = 0; i < world.crateCount() && i < oldCrateCenters.size(); ++i) {
        const auto &crate = world.crate(i);
        const QPointF delta = crate.body.center() - oldCrateCenters[i];
        if (qAbs(delta.x()) > 0.35 && qAbs(player.motionX) > 10.0
            && crate.body.adjusted(-6, -4, 6, 4).intersects(player.body)) {
            m_pushTimer = 0.14;
            sig.cratePushed = true;
            if (int(world.time() * 60) % 4 == 0) {
                const QPointF base(crate.body.center().x(),
                                   crate.gravityDir > 0 ? crate.body.bottom() : crate.body.top());
                spawnDust(base, 1, QColor(135, 102, 68, 125), 14.0, 38.0, -10.0 * crate.gravityDir);
            }
        }
        if (i < oldCrateGravities.size() && crate.gravityDir != oldCrateGravities[i]) {
            sig.gravityFlipped = true;
            spawnRing(crate.body.center(), 10.0, 36.0, Pencil::amber, 0.34);
            spawnSparks(crate.body.center(), 5, Pencil::amber, 25.0, 75.0);
        }
    }

    if (player.gravityDir != oldPlayerGravity) {
        sig.gravityFlipped = true;
        spawnRing(player.body.center(), 8.0, 38.0, Pencil::amber, 0.36);
        spawnSparks(player.body.center(), 6, Pencil::amber, 30.0, 84.0);
    }

    // 6. Newly snapped seams.
    for (const auto &seam : world.seams()) {
        const bool isNew = std::none_of(oldSeams.cbegin(), oldSeams.cend(), [&](const OpenSeam &old) {
            return seam.sameConnection(old);
        });
        if (isNew) {
            sig.seamSnapped = true;
            m_seamGlows.append({seam.first, seam.second, seam.vertical, seam.start, seam.end, 1.0});
            emitSeamBurst(seam, world);
        }
    }

    // 7. Window cropping paper scraps + rustle cue.
    for (Sheet sheet : sheets) {
        const auto &nowCrop = world.paper(sheet).cropRect;
        const auto &wasCrop = oldLayout[sheetIndex(sheet)].cropRect;
        if (nowCrop.isEmpty() || wasCrop.isEmpty())
            continue;
        const qreal diff = qAbs(nowCrop.left() - wasCrop.left()) + qAbs(nowCrop.right() - wasCrop.right())
            + qAbs(nowCrop.top() - wasCrop.top()) + qAbs(nowCrop.bottom() - wasCrop.bottom());
        if (diff > 1.2) {
            sig.cropped = true;
            if (!isOverlay(sheet) && rand01() < 0.55) {
                const QRectF wr = world.window(sheet);
                QPointF edgePt = wr.center();
                if (qAbs(nowCrop.right() - wasCrop.right()) > 0.5)
                    edgePt = QPointF(wr.right(), randRange(wr.top() + 12.0, wr.bottom() - 12.0));
                else if (qAbs(nowCrop.left() - wasCrop.left()) > 0.5)
                    edgePt = QPointF(wr.left(), randRange(wr.top() + 12.0, wr.bottom() - 12.0));
                else if (qAbs(nowCrop.bottom() - wasCrop.bottom()) > 0.5)
                    edgePt = QPointF(randRange(wr.left() + 12.0, wr.right() - 12.0), wr.bottom());
                else if (qAbs(nowCrop.top() - wasCrop.top()) > 0.5)
                    edgePt = QPointF(randRange(wr.left() + 12.0, wr.right() - 12.0), wr.top());
                spawnScraps(edgePt, 1, {QColor("#FFFDF7"), QColor("#E8DEC8"), QColor("#D5C7AE")},
                            24.0, 68.0, -30.0);
            }
        }
    }

    // 8. Stage 01 progressive diegetic tutorial fade states.
    if (m_tutorialEnabled && world.level().number == 1) {
        const QPointF pLocal = player.body.topLeft() - world.paper(player.owner).worldOrigin;
        if (qAbs(pLocal.x() - world.level().spawn.x()) > 22.0)
            m_tutWalked = true;
        if (events.jumped)
            m_tutJumped = true;
        if (world.paper(Sheet::West).cropRect.bottom() <= 212.0 || pLocal.y() <= 160.0)
            m_tutLifted = true;
        if (world.pressed(QStringLiteral("A")))
            m_tutPushed = true;
        if (!world.seams().isEmpty())
            m_tutStitched = true;

        const bool show0 = !(m_tutWalked && m_tutJumped) && !m_tutLifted;
        const bool show1 = !m_tutLifted && (m_tutWalked || pLocal.x() > 68.0);
        const bool show2 = m_tutLifted && !m_tutPushed && (pLocal.x() > 140.0 || pLocal.y() <= 165.0);
        const bool show3 = m_tutPushed && !m_tutStitched && !world.completed();
        const std::array<bool, 4> targets{show0, show1, show2, show3};
        for (int i = 0; i < 4; ++i) {
            const qreal target = targets[i] ? 1.0 : 0.0;
            const qreal step = (target > m_tutorialAlpha[i]) ? dt * 3.4 : dt * 2.8;
            if (m_tutorialAlpha[i] < target)
                m_tutorialAlpha[i] = qMin(target, m_tutorialAlpha[i] + step);
            else if (m_tutorialAlpha[i] > target)
                m_tutorialAlpha[i] = qMax(target, m_tutorialAlpha[i] - step);
        }
    }

    // Prototype interaction effects.
    if (events.inkAction == InkAction::Captured) {
        const QPointF center = world.inkTemplateWorldRect().center();
        spawnRing(center, 8.0, 40.0, Pencil::amber, 0.38);
        spawnSparks(center, 7, Pencil::amber, 28.0, 82.0);
    } else if (events.inkAction == InkAction::Stamped) {
        const QPointF center = world.inkTargetWorldRect().center();
        spawnRing(center, 8.0, 48.0, Pencil::mint, 0.44);
        spawnSparks(center, 10, Pencil::mint, 36.0, 104.0);
        spawnScraps(center, 8, {QColor("#FFFDF7"), QColor("#E8DEC8"), Pencil::mint}, 32.0, 92.0, -45.0);
    } else if (events.inkAction == InkAction::BlockedByBody) {
        const QPointF center = world.inkTargetWorldRect().center();
        m_shakeTime = 0.14;
        spawnRing(center, 8.0, 34.0, Pencil::red, 0.30);
    }

    if (events.versoAction == VersoAction::Flipped && world.level().verso) {
        const Sheet leaf = world.level().verso->leafSheet;
        for (qsizetype i = m_seamGlows.size() - 1; i >= 0; --i) {
            if (m_seamGlows[i].first == leaf || m_seamGlows[i].second == leaf)
                m_seamGlows.removeAt(i);
        }
        const QPointF clipCenter = world.versoClipWorldRect().center();
        spawnRing(clipCenter, 8.0, 44.0, Pencil::mint, 0.42);
        spawnSparks(clipCenter, 10, Pencil::mint, 32.0, 96.0);
        spawnScraps(world.window(leaf).center(), 10,
                    {QColor("#FFFDF7"), QColor("#E8DEC8"), Pencil::mint}, 36.0, 108.0, -48.0);
    } else if (events.versoAction == VersoAction::BlockedByBody && world.level().verso) {
        const QPointF clipCenter = world.versoClipWorldRect().center();
        m_shakeTime = 0.14;
        spawnRing(clipCenter, 8.0, 34.0, Pencil::red, 0.30);
    }

    if (events.linkageToggled && world.level().linkage) {
        const QPointF leverPos = world.linkageLeverWorldPos() + QPointF(0.0, -14.0);
        const QColor color = world.linkage().toggled ? Pencil::mint : Pencil::amber;
        spawnRing(leverPos, 6.0, 38.0, color, 0.36);
        spawnSparks(leverPos, 8, color, 28.0, 86.0);
    }

    if (events.completed) {
        const QPointF origin = world.paper(player.owner).worldOrigin;
        QPointF burstCenter = player.body.center();
        if (world.level().page(player.owner).flag)
            burstCenter = *world.level().page(player.owner).flag + origin + QPointF(8.0, -22.0);
        spawnRing(burstCenter, 8.0, 58.0, Pencil::red, 0.48);
        spawnRing(burstCenter, 4.0, 42.0, Pencil::amber, 0.42);
        spawnSparks(burstCenter, 12, Pencil::amber, 42.0, 128.0);
        spawnScraps(burstCenter, 26,
                    {Pencil::red, Pencil::amber, Pencil::mint, QColor("#FFFDF7"), QColor("#E48F68")},
                    55.0, 175.0, -110.0);
    }

    return sig;
}

qreal SketchVfx::gateOpen(const QString &buttonId, bool pressedFallback) const
{
    const auto it = m_gateOpen.constFind(buttonId);
    return it != m_gateOpen.cend() ? *it : (pressedFallback ? 1.0 : 0.0);
}

qreal SketchVfx::buttonDepth(const QString &buttonId, bool pressedFallback) const
{
    const auto it = m_buttonDepth.constFind(buttonId);
    return it != m_buttonDepth.cend() ? *it : (pressedFallback ? 1.0 : 0.0);
}

qreal SketchVfx::bannerAlpha() const
{
    // 0.00..0.22 fade in, 0.22..1.42 hold, 1.42..1.88 fade out.
    if (m_bannerAge < 0.0 || m_bannerAge >= 1.88)
        return 0.0;
    if (m_bannerAge < 0.22)
        return m_bannerAge / 0.22;
    if (m_bannerAge <= 1.42)
        return 1.0;
    return qBound(0.0, (1.88 - m_bannerAge) / 0.46, 1.0);
}

qreal SketchVfx::bannerSlide() const
{
    if (m_bannerAge < 0.22) {
        const qreal t = m_bannerAge / 0.22;
        return (1.0 - t) * (1.0 - t);
    }
    if (m_bannerAge > 1.42 && m_bannerAge < 1.88) {
        const qreal t = (m_bannerAge - 1.42) / 0.46;
        return t * t * 0.55;
    }
    return 0.0;
}

QPointF SketchVfx::shakeOffset() const
{
    if (m_shakeTime <= 0.0)
        return {};
    const qreal amp = (m_shakeTime / 0.24) * 3.6;
    return QPointF(std::sin(m_shakeTime * 115.0) * amp, std::cos(m_shakeTime * 92.0) * amp * 0.7);
}

HeroMood SketchVfx::heroMood(const WorldSimulation &world) const
{
    if (world.completed())
        return HeroMood::Celebrate;
    const auto &p = world.player();
    if (p.gravityDir < 0)
        return HeroMood::Inverted;
    if (m_pushTimer > 0.0 && p.onGround)
        return HeroMood::Push;
    if (!p.onGround)
        return (p.velocityY * p.gravityDir < -40.0) ? HeroMood::Jump : HeroMood::Fall;
    if (qAbs(p.motionX) > 25.0)
        return HeroMood::Run;
    return HeroMood::Idle;
}

qreal SketchVfx::seamFlash(const OpenSeam &seam) const
{
    for (const auto &g : m_seamGlows) {
        if (g.first == seam.first && g.second == seam.second && g.vertical == seam.vertical
            && qMin(g.end, seam.end) > qMax(g.start, seam.start))
            return qBound(0.0, g.flash, 1.0);
    }
    return 0.0;
}

qreal SketchVfx::tutorialAlpha(int beat) const
{
    return (beat >= 0 && beat < int(m_tutorialAlpha.size())) ? m_tutorialAlpha[beat] : 0.0;
}

bool SketchVfx::hasActiveTutorial() const
{
    for (qreal a : m_tutorialAlpha)
        if (a > 0.01)
            return true;
    return false;
}
