#pragma once

#include "physics/WorldSimulation.h"

#include <QColor>
#include <QHash>
#include <QPointF>
#include <QVector>

enum class HeroMood { Idle, Run, Jump, Fall, Push, Inverted, Celebrate };

struct VfxParticle {
    enum class Kind { Dust, Scrap, Spark, Ring, Slash };

    Kind kind = Kind::Dust;
    QPointF pos;
    QPointF vel;
    qreal size = 4.0;
    qreal endSize = 0.0;
    qreal angle = 0.0;
    qreal spin = 0.0;
    qreal age = 0.0;
    qreal life = 0.4;
    qreal gravity = 0.0;
    QColor color;
    quint32 seed = 1;
};

struct VfxStepSignals {
    bool buttonPressed = false;
    bool buttonReleased = false;
    bool gravityFlipped = false;
    bool cropped = false;
    bool cratePushed = false;
    bool seamSnapped = false;
};

struct NearSeam {
    OpenSeam seam;
    qreal proximity = 0.0; // 0 at outer preview edge, 1 right before snapping
};

class SketchVfx {
public:
    void resetForStage(const WorldSimulation &world, bool showBanner = true);
    VfxStepSignals observe(const WorldSimulation &world,
                           const StepEvents &events,
                           const QList<OpenSeam> &oldSeams,
                           const LevelLayout &oldLayout,
                           const QPointF &oldPlayerCenter,
                           int oldPlayerGravity,
                           const QVector<QPointF> &oldCrateCenters,
                           const QVector<int> &oldCrateGravities,
                           const QSet<QString> &oldPressed);

    const QVector<VfxParticle> &particles() const { return m_particles; }
    const QVector<NearSeam> &nearSeams() const { return m_nearSeams; }
    qreal gateOpen(const QString &buttonId, bool pressedFallback) const;
    qreal buttonDepth(const QString &buttonId, bool pressedFallback) const;
    qreal resetFlash() const { return m_resetFlash; }
    qreal pageTurnProgress() const { return m_pageTurn; } // 1 -> 0 over 0.28s
    qreal bannerAlpha() const;
    qreal bannerSlide() const;
    QPointF shakeOffset() const;
    HeroMood heroMood(const WorldSimulation &world) const;
    qreal runPhase() const { return m_runPhase; }
    qreal seamFlash(const OpenSeam &seam) const;
    qreal tutorialAlpha(int beat) const;
    bool hasActiveTutorial() const;

private:
    struct SeamGlow {
        Sheet first;
        Sheet second;
        bool vertical;
        qreal start;
        qreal end;
        qreal flash;
    };

    qreal rand01();
    qreal randRange(qreal lo, qreal hi);
    void updateNearSeams(const WorldSimulation &world);
    void spawnDust(const QPointF &pos, int count, const QColor &color,
                   qreal speedMin, qreal speedMax, qreal upBias = -25.0);
    void spawnScraps(const QPointF &pos, int count, const QList<QColor> &palette,
                     qreal speedMin, qreal speedMax, qreal upBias = -85.0);
    void spawnSparks(const QPointF &pos, int count, const QColor &color,
                     qreal speedMin, qreal speedMax);
    void spawnRing(const QPointF &pos, qreal startR, qreal endR, const QColor &color, qreal life = 0.36);
    void spawnSlashes(const QPointF &pos);
    void emitSeamBurst(const OpenSeam &seam, const WorldSimulation &world);

    QVector<VfxParticle> m_particles;
    QVector<SeamGlow> m_seamGlows;
    QVector<NearSeam> m_nearSeams;
    QHash<QString, qreal> m_gateOpen;
    QHash<QString, qreal> m_buttonDepth;
    qreal m_resetFlash = 0.0;
    qreal m_pageTurn = 0.0;
    qreal m_bannerAge = 99.0;
    qreal m_shakeTime = 0.0;
    qreal m_runPhase = 0.0;
    qreal m_pushTimer = 0.0;
    qreal m_runDustAccum = 0.0;
    bool m_tutorialEnabled = false;
    bool m_tutWalked = false;
    bool m_tutJumped = false;
    bool m_tutLifted = false;
    bool m_tutPushed = false;
    bool m_tutStitched = false;
    std::array<qreal, 4> m_tutorialAlpha{};
    quint32 m_rng = 0x91e10da5u;
};
