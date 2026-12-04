#include "ui/GameController.h"

#include "render/SketchPainter.h"
#include "ui/BackdropWindow.h"
#include "ui/PaperWindow.h"
#include "ui/TitleWindow.h"

#include <QAbstractButton>
#include <QApplication>
#include <QCoreApplication>
#include <QDialog>
#include <QKeyEvent>
#include <QScreen>
#include <QtMath>
#include <algorithm>
#include <chrono>
#include <utility>

namespace {
constexpr qint64 stepUnits = 1'000'000'000;

qint64 monotonicNanos()
{
    using namespace std::chrono;
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

void focusWindow(QWidget &window)
{
    window.show();
    window.raise();
    window.activateWindow();
    window.setFocus();
}

qreal computeDisplayScale(const QSize &workSize)
{
    const qreal sx = workSize.width() / 880.0;
    const qreal sy = workSize.height() / 470.0;
    return qBound(1.0, qMin(sx, sy), 1.65);
}

QRect scaleRect(const QRect &rect, qreal scale)
{
    const int l = qRound(rect.left() * scale);
    const int t = qRound(rect.top() * scale);
    const int r = qRound((rect.left() + rect.width()) * scale);
    const int b = qRound((rect.top() + rect.height()) * scale);
    return QRect(l, t, qMax(1, r - l), qMax(1, b - t));
}

class JournalButton final : public QAbstractButton {
public:
    JournalButton(QStringView label, const QRect &logicalGeometry, qreal scale,
                  GameController &controller, QWidget *parent)
        : QAbstractButton(parent), m_logicalSize(logicalGeometry.size()), m_controller(controller)
    {
        setText(label.toString());
        setGeometry(scaleRect(logicalGeometry, scale));
        setFocusPolicy(Qt::StrongFocus);
        setAttribute(Qt::WA_Hover);
        setCursor(Qt::PointingHandCursor);
    }

protected:
    void enterEvent(QEnterEvent *event) override
    {
        m_controller.playUiHover();
        QAbstractButton::enterEvent(event);
    }

    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.scale(qreal(width()) / m_logicalSize.width(), qreal(height()) / m_logicalSize.height());
        SketchPainter::paintJournalButton(painter, QRectF(QPointF(), m_logicalSize), text(),
                                          underMouse() || hasFocus(), isDown());
    }

    void keyPressEvent(QKeyEvent *event) override
    {
        if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
            event->accept();
            if (!event->isAutoRepeat())
                click();
        } else {
            QAbstractButton::keyPressEvent(event);
        }
    }

private:
    QSize m_logicalSize;
    GameController &m_controller;
};

class Journal final : public QDialog {
public:
    Journal(QWidget &parent, const QList<LevelData> &levels, const QSet<int> &finished, qreal scale)
        : QDialog(&parent, Qt::Dialog | Qt::FramelessWindowHint), m_levels(levels), m_finished(finished)
    {
        setWindowTitle(PaperCopy::product.toString());
        setWindowModality(Qt::ApplicationModal);
        const QSize logical = SketchPainter::journalSize();
        setFixedSize(qRound(logical.width() * scale), qRound(logical.height() * scale));
        setAttribute(Qt::WA_OpaquePaintEvent);
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        const QSize logical = SketchPainter::journalSize();
        painter.scale(qreal(width()) / logical.width(), qreal(height()) / logical.height());
        SketchPainter::paintJournal(painter, m_levels, m_finished);
    }

private:
    const QList<LevelData> &m_levels;
    const QSet<int> &m_finished;
};
}

GameController::GameController(Levels levels, QRect workArea)
    : m_levels(std::move(levels)),
      m_workArea(workArea.isValid() ? workArea : QApplication::primaryScreen()->availableGeometry()),
      m_displayScale(computeDisplayScale(m_workArea.size())),
      m_virtualWorkSize(qRound(m_workArea.width() / m_displayScale),
                        qRound(m_workArea.height() / m_displayScale)),
      m_backdrop(std::make_unique<BackdropWindow>(*this)),
      m_title(std::make_unique<TitleWindow>(*this, m_levels))
{
    QApplication::setQuitOnLastWindowClosed(false);
    m_backdrop->setGeometry(m_workArea);
    for (Sheet sheet : sheets)
        m_windows[sheetIndex(sheet)] = std::make_unique<PaperWindow>(sheet, *this);
    m_timer.setTimerType(Qt::PreciseTimer);
    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &GameController::advance);
    connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        if (state != Qt::ApplicationActive) {
            m_keys.clear();
            m_jump = false;
        }
    });
}

GameController::~GameController() = default;

FrameProbe::FrameProbe(FrameTiming *frame, FrameWork work) : m_frame(frame), m_work(work)
{
    if (m_frame)
        m_started = monotonicNanos();
}

FrameProbe::~FrameProbe()
{
    if (!m_frame)
        return;
    m_frame->nanos[static_cast<int>(m_work)] += monotonicNanos() - m_started;
    if (m_work == FrameWork::Physics) {
        ++m_frame->steps;
    } else if (m_work == FrameWork::Layout) {
        ++m_frame->commits;
    } else {
        if (m_frame->paints++ == 0)
            m_frame->firstPaint = m_started;
    }
}

void GameController::beginCoverFrame()
{
    if (m_beforeFrame)
        m_beforeFrame();
}

PaperWindow &GameController::window(Sheet sheet)
{
    return *m_windows[sheetIndex(sheet)];
}

QRect GameController::screenRect(const QRectF &virtualRect) const
{
    const qreal s = m_displayScale;
    const int l = m_workArea.left() + qRound(virtualRect.left() * s);
    const int t = m_workArea.top() + qRound(virtualRect.top() * s);
    const int r = m_workArea.left() + qRound(virtualRect.right() * s);
    const int b = m_workArea.top() + qRound(virtualRect.bottom() * s);
    return QRect(l, t, qMax(1, r - l), qMax(1, b - t));
}

void GameController::start(bool animate)
{
    m_inkPrototype = false;
    m_inkTutorial = false;
    m_versoMode = false;
    m_pendingVersoFlip = false;
    m_pendingInteract = false;
    m_animate = animate;
    m_backdrop->prime();
    if (animate) {
        m_sound.enableAudio(QCoreApplication::applicationDirPath());
        m_title->move(workOrigin() + QPoint((m_workArea.width() - m_title->width()) / 2,
                                            (m_workArea.height() - m_title->height()) / 2));
        showHome();
    } else {
        selectStage(0);
    }
}

void GameController::startInkPrototype(bool animate, bool borrow)
{
    m_inkPrototype = true;
    m_inkTutorial = !borrow;
    m_versoMode = false;
    m_pendingVersoFlip = false;
    m_pendingInteract = false;
    m_inkLevel = borrow ? createBorrowStepLevel() : createInkPrototypeLevel();
    m_animate = animate;
    m_backdrop->prime();
    if (animate)
        m_sound.enableAudio(QCoreApplication::applicationDirPath());
    resetInkPrototype();
}

void GameController::startVerso(bool animate)
{
    m_inkPrototype = false;
    m_inkTutorial = false;
    m_versoMode = true;
    m_pendingVersoFlip = false;
    m_pendingInteract = false;
    m_inkLevel = createVersoLevel();
    m_animate = animate;
    m_backdrop->prime();
    if (animate)
        m_sound.enableAudio(QCoreApplication::applicationDirPath());
    resetInkPrototype();
}

void GameController::startVersoStairs(bool animate)
{
    m_inkPrototype = false;
    m_inkTutorial = false;
    m_versoMode = true;
    m_pendingVersoFlip = false;
    m_pendingInteract = false;
    m_inkLevel = createVersoStairsLevel();
    m_animate = animate;
    m_backdrop->prime();
    if (animate)
        m_sound.enableAudio(QCoreApplication::applicationDirPath());
    resetInkPrototype();
}

void GameController::startVersoFinale(bool animate)
{
    m_inkPrototype = false;
    m_inkTutorial = false;
    m_versoMode = true;
    m_pendingVersoFlip = false;
    m_pendingInteract = false;
    m_inkLevel = createVersoFinaleLevel();
    m_animate = animate;
    m_backdrop->prime();
    if (animate)
        m_sound.enableAudio(QCoreApplication::applicationDirPath());
    resetInkPrototype();
}

void GameController::requestVersoFlip()
{
    if (m_screen == AppScreen::Playing && m_world.level().verso && !(m_journal && m_journal->isVisible()))
        m_pendingVersoFlip = true;
}

void GameController::resetInkPrototype()
{
    if (isStandalone())
        loadStage(m_inkLevel);
}

void GameController::toggleMute()
{
    m_sound.toggleMuted();
    if (m_title && m_title->isVisible())
        m_title->updateToggles();
    if (m_screen == AppScreen::Playing)
        window(Sheet::West).updateControls();
}

void GameController::toggleBackdrop()
{
    m_backdropEnabled = !m_backdropEnabled;
    if (m_backdropEnabled) {
        m_backdrop->setGeometry(m_workArea);
        syncBackdropShadows();
        m_backdrop->show();
        m_backdrop->lower();
        refocusActive();
    } else {
        m_backdrop->hide();
    }
    if (m_title && m_title->isVisible())
        m_title->updateToggles();
    if (m_screen == AppScreen::Playing)
        window(Sheet::West).updateControls();
}

void GameController::syncBackdropShadows()
{
    if (!m_backdropEnabled || !m_backdrop)
        return;
    QList<QRect> rects;
    if (m_screen != AppScreen::Playing) {
        if (m_title && m_title->isVisible())
            rects.append(m_title->geometry());
    } else {
        for (Sheet sheet : playableSheets) {
            auto &w = window(sheet);
            if (w.isVisible())
                rects.append(w.geometry());
        }
    }
    if (m_journal && m_journal->isVisible())
        rects.append(m_journal->geometry());
    m_backdrop->setShadowRects(rects);
}

void GameController::refocusActive()
{
    if (m_backdropEnabled && m_backdrop && m_backdrop->isVisible())
        m_backdrop->lower();
    if (m_journal && m_journal->isVisible()) {
        focusWindow(*m_journal);
        return;
    }
    if (m_screen != AppScreen::Playing) {
        if (m_title && m_title->isVisible())
            focusWindow(*m_title);
        return;
    }
    for (Sheet sheet : sheets) {
        auto &w = window(sheet);
        if (w.isVisible())
            w.raise();
    }
    focusWindow(window(Sheet::West));
}

void GameController::playPaperPickup(Sheet sheet)
{
    if (m_animate)
        m_sound.play(SoundEngine::Cue::PaperPickup, stereoPan(m_world.window(sheet).center().x()));
}

void GameController::playPaperDrop(Sheet sheet)
{
    if (m_animate)
        m_sound.play(SoundEngine::Cue::PaperDrop, stereoPan(m_world.window(sheet).center().x()));
}

void GameController::playDioramaPoke()
{
    if (m_animate) {
        m_sound.play(SoundEngine::Cue::Jump, 0.25);
        m_sound.play(SoundEngine::Cue::Stitch, 0.30);
    }
}

void GameController::playUiHover()
{
    if (m_animate)
        m_sound.play(SoundEngine::Cue::UiHover);
}

void GameController::playUiClick()
{
    if (m_animate)
        m_sound.play(SoundEngine::Cue::UiClick);
}

qreal GameController::stereoPan(qreal worldX) const
{
    const qreal w = qMax<qreal>(1.0, m_workArea.width());
    return qBound(-0.65, (worldX / w) * 2.0 - 1.0, 0.65);
}

void GameController::showTitle(AppScreen screen)
{
    stopClock();
    m_screen = screen;
    m_title->setPage(screen == AppScreen::TitleChapters,
                     m_hasPausedSession && !m_world.completed(), m_finishedStages);
    if (m_backdropEnabled && m_backdrop) {
        m_backdrop->show();
        m_backdrop->lower();
    }
    focusWindow(*m_title);
    syncBackdropShadows();
}

void GameController::showHome()
{
    if (isStandalone()) {
        requestQuit();
        return;
    }
    if (m_screen == AppScreen::Playing) {
        m_keys.clear();
        m_jump = false;
        for (Sheet sheet : sheets)
            window(sheet).cancelDrag();
        m_turnPage = 0;
        // Completion is recorded on the flag tick and remains visible in the chapter list.
        m_hasPausedSession = true;
    }
    if (m_journal)
        m_journal->hide();
    showTitle(AppScreen::TitleHome);
    for (Sheet sheet : sheets)
        window(sheet).hide();
}

void GameController::showChapters()
{
    showTitle(AppScreen::TitleChapters);
}

void GameController::playFromTitle()
{
    if (m_hasPausedSession && !m_world.completed())
        showPlaying();
    else
        selectStage(0);
}

void GameController::titleEscape()
{
    if (m_screen == AppScreen::TitleChapters)
        showHome();
    else if (m_screen == AppScreen::TitleHome)
        requestQuit();
}

void GameController::showPlaying()
{
    m_hasPausedSession = false;
    m_screen = AppScreen::Playing;
    // Show the saved layout before the first tick sweeps any pending drag target through physics.
    applyLayout(m_requested);
    if (m_backdropEnabled && m_backdrop) {
        m_backdrop->show();
        m_backdrop->lower();
    }
    if (m_journal)
        m_journal->hide();
    for (Sheet sheet : sheets)
        if (window(sheet).isVisible())
            window(sheet).raise();
    focusWindow(window(Sheet::West));
    m_title->hide();
    syncBackdropShadows();
    m_clock.start();
    m_lastStepNanos = m_stepUnits = 0;
    m_timer.setSingleShot(!m_legacyRendering);
    m_running = m_animate;
    if (m_running)
        scheduleStep();
}

void GameController::selectStage(int stage)
{
    if (isStandalone() || stage < 0 || stage >= m_levels.stages.size())
        return;
    m_stage = stage;
    if (const auto tutorial = createStageTutorial(stage))
        loadStage(*tutorial);
    else
        loadStage(m_levels.stages[stage]);
}

void GameController::reloadStage()
{
    if (isStandalone())
        resetInkPrototype();
    else if (isStageTutorial())
        selectStage(m_stage);
    else
        loadStage(m_levels.stages[m_stage]);
}

void GameController::loadStage(const LevelData &level)
{
    stopClock();
    ++m_sceneGeneration;
    m_turnPage = 0;
    m_nextStagePending = m_tutorialDonePending = m_journalPending = m_configurePapers = false;
    m_pendingLensRelease = false;
    m_pendingVersoFlip = false;
    m_pendingInteract = false;
    m_keys.clear();
    m_jump = false;
    m_requested = placeLevel(level, m_virtualWorkSize);
    m_world.start(level, m_requested);
    m_vfx.resetForStage(m_world, m_animate);
    for (Sheet sheet : sheets) {
        auto &paper = window(sheet);
        paper.configure(level.paper(sheet));
        if (!level.paper(sheet).enabled())
            paper.hide();
    }
    showPlaying();
}

void GameController::cornerActivated(CornerAction action)
{
    if (m_screen != AppScreen::Playing || (m_journal && m_journal->isVisible()))
        return;
    if (isStandalone()) {
        switch (action) {
        case CornerAction::Reset: resetInkPrototype(); break;
        case CornerAction::Backdrop: toggleBackdrop(); break;
        case CornerAction::Mute: toggleMute(); break;
        case CornerAction::Quit: requestQuit(); break;
        default: break;
        }
        return;
    }
    switch (action) {
    case CornerAction::Home: showHome(); break;
    case CornerAction::Stage1:
    case CornerAction::Stage2:
    case CornerAction::Stage3:
    case CornerAction::Stage4:
    case CornerAction::Stage5:
    case CornerAction::Stage6:
    case CornerAction::Stage7:
    case CornerAction::Stage8:
        selectStage(static_cast<int>(action) - static_cast<int>(CornerAction::Stage1));
        break;
    case CornerAction::Reset: reloadStage(); break;
    case CornerAction::Backdrop: toggleBackdrop(); break;
    case CornerAction::Mute: toggleMute(); break;
    case CornerAction::Quit: requestQuit(); break;
    }
}

void GameController::requestQuit()
{
    stopClock();
    if (m_backdrop)
        m_backdrop->hide();
    m_title->hide();
    for (Sheet sheet : sheets)
        window(sheet).hide();
    if (m_journal)
        m_journal->hide();
    qApp->quit();
}

void GameController::applyLayout(const LevelLayout &layout)
{
    bool geometryChanged = false;
    int visibleSheets = 0;
    {
        const FrameProbe probe(m_frameTiming, FrameWork::Layout);
        for (Sheet sheet : sheets) {
            const auto &state = layout[sheetIndex(sheet)];
            if (state.cropRect.isEmpty())
                continue;
            auto &paper = window(sheet);
            ++visibleSheets;
            geometryChanged |= paper.setPaperState(state, screenRect(state.worldRect()));
            if (!paper.isVisible())
                paper.show();
            paper.present();
        }
        syncBackdropShadows();
    }
    // Commit the queued backing-store updates together after moving the native windows.
    // Otherwise expose notifications can postpone one window into the next presentation.
    if (m_running && !m_legacyRendering && geometryChanged && visibleSheets > 1)
        QCoreApplication::sendPostedEvents(nullptr, QEvent::UpdateRequest);
}

void GameController::requestPaper(Sheet sheet, PaperState target, bool translation)
{
    if (m_screen != AppScreen::Playing || (m_journal && m_journal->isVisible()))
        return;
    if (translation && m_world.level().paper(sheet).fixed)
        return;
    const auto &liftLatch = m_world.level().westLiftLatch;
    if (!translation && sheet == Sheet::West && !liftLatch.isEmpty()
        && target.cropRect.bottom() < m_requested[sheetIndex(sheet)].cropRect.bottom()
        && !m_world.pressed(liftLatch))
        return;
    if (translation) {
        if (m_world.level().horizontalPaperTravel && !isLens(sheet))
            target.worldOrigin.setY(m_requested[sheetIndex(sheet)].worldOrigin.y());
        const auto rect = target.worldRect();
        const QPointF clamped(qBound(0.0, rect.x(), qMax(0.0, m_virtualWorkSize.width() - rect.width())),
                              qBound(0.0, rect.y(), qMax(0.0, m_virtualWorkSize.height() - rect.height())));
        target.worldOrigin += clamped - rect.topLeft();
    }
    const int index = sheetIndex(sheet);
    m_requested[index] = target;
    if (translation && !isLens(sheet)) {
        QPointF snap;
        const auto &level = m_world.level();
        const QRectF rect = target.worldRect();
        const auto &sheetPaper = level.paper(sheet);
        if (!sheetPaper.ports.isEmpty()) {
            constexpr qreal portAlignHoriz = 8.0;
            constexpr qreal portAlignVert = 14.0;
            constexpr qreal portMinOverlap = playerSize + 4.0;
            struct SnapCandidate {
                QPointF delta;
                int openCount = 0;
                qreal cost = 1e9;
                bool aligned = false;
            };
            std::optional<SnapCandidate> best;
            const auto consider = [&](const SnapCandidate &cand) {
                if (cand.openCount <= 0)
                    return;
                const QRectF moved = rect.translated(cand.delta);
                if (moved.left() < -0.01 || moved.right() > m_virtualWorkSize.width() + 0.01
                    || moved.top() < -0.01 || moved.bottom() > m_virtualWorkSize.height() + 0.01)
                    return;
                if (!best
                    || (cand.aligned != best->aligned ? cand.aligned
                        : (cand.aligned && cand.openCount != best->openCount ? cand.openCount > best->openCount
                           : cand.cost < best->cost)))
                    best = cand;
            };
            const auto collectIntervals = [&](Sheet s, Qt::Edge edge, QPointF extraOffset) {
                auto layout = m_requested;
                layout[sheetIndex(s)].worldOrigin += extraOffset;
                return worldEdgePorts(level, layout, s, edge);
            };
            const auto countOpen = [](const QList<EdgePort> &a, const QList<EdgePort> &b) {
                int count = 0;
                for (const auto &left : a) {
                    for (const auto &right : b) {
                        if (left.profile == right.profile
                            && qMin(left.end, right.end) - qMax(left.start, right.start) >= portMinOverlap)
                            ++count;
                    }
                }
                return count;
            };
            for (Sheet other : playableSheets) {
                if (other == sheet || !level.paper(other).enabled())
                    continue;
                const QRectF neighbor = m_requested[sheetIndex(other)].worldRect();
                if (neighbor.isEmpty())
                    continue;
                for (const bool sheetFirst : {true, false}) {
                    const Qt::Edge sEdge = sheetFirst ? Qt::RightEdge : Qt::LeftEdge;
                    const Qt::Edge oEdge = sheetFirst ? Qt::LeftEdge : Qt::RightEdge;
                    const qreal gapX = sheetFirst ? neighbor.left() - rect.right() : neighbor.right() - rect.left();
                    if (qAbs(gapX) <= magnetRange) {
                        const auto sInts0 = collectIntervals(sheet, sEdge, QPointF(gapX, 0));
                        const auto oInts = collectIntervals(other, oEdge, {});
                        if (!sInts0.isEmpty() && !oInts.isEmpty()) {
                            consider({QPointF(gapX, 0), countOpen(sInts0, oInts), qAbs(gapX), false});
                            for (const auto &source : sInts0) {
                                for (const auto &otherPort : oInts) {
                                    const qreal dy = otherPort.end - source.end;
                                    if (source.profile == otherPort.profile && qAbs(dy) <= portAlignHoriz) {
                                        const auto sInts = collectIntervals(sheet, sEdge, QPointF(gapX, dy));
                                        consider({QPointF(gapX, dy), countOpen(sInts, oInts),
                                                  qAbs(gapX) + qAbs(dy), true});
                                    }
                                }
                            }
                        }
                    }
                }
                for (const bool sheetFirst : {true, false}) {
                    const Qt::Edge sEdge = sheetFirst ? Qt::BottomEdge : Qt::TopEdge;
                    const Qt::Edge oEdge = sheetFirst ? Qt::TopEdge : Qt::BottomEdge;
                    const qreal gapY = sheetFirst ? neighbor.top() - rect.bottom() : neighbor.bottom() - rect.top();
                    if (qAbs(gapY) <= magnetRange) {
                        const auto sInts0 = collectIntervals(sheet, sEdge, QPointF(0, gapY));
                        const auto oInts = collectIntervals(other, oEdge, {});
                        if (!sInts0.isEmpty() && !oInts.isEmpty()) {
                            consider({QPointF(0, gapY), countOpen(sInts0, oInts), qAbs(gapY), false});
                            for (const auto &source : sInts0) {
                                for (const auto &otherPort : oInts) {
                                    const qreal dx = otherPort.start - source.start;
                                    if (source.profile == otherPort.profile && qAbs(dx) <= portAlignVert) {
                                        const auto sInts = collectIntervals(sheet, sEdge, QPointF(dx, gapY));
                                        consider({QPointF(dx, gapY), countOpen(sInts, oInts),
                                                  qAbs(dx) + qAbs(gapY), true});
                                    }
                                }
                            }
                        }
                    }
                }
            }
            if (best)
                snap = best->delta;
        } else {
            qreal closestX = magnetRange + 1;
            qreal closestY = magnetRange + 1;
            for (const auto &seam : findSeams(level, m_requested, magnetRange)) {
                if (!seam.involves(sheet))
                    continue;
                const auto neighbor = m_requested[sheetIndex(seam.other(sheet))].worldRect();
                const bool first = sheet == seam.first;
                const qreal gap = seam.vertical
                    ? (first ? neighbor.top() - rect.bottom() : neighbor.bottom() - rect.top())
                    : (first ? neighbor.left() - rect.right() : neighbor.right() - rect.left());
                if (seam.vertical && qAbs(gap) < closestY && rect.top() + gap >= 0
                    && rect.bottom() + gap <= m_virtualWorkSize.height()) {
                    closestY = qAbs(gap);
                    snap.setY(gap);
                } else if (!seam.vertical && qAbs(gap) < closestX && rect.left() + gap >= 0
                           && rect.right() + gap <= m_virtualWorkSize.width()) {
                    closestX = qAbs(gap);
                    snap.setX(gap);
                }
            }
        }
        m_requested[index].worldOrigin += snap;
        if (snap.x() == 0.0 && m_world.level().verso) {
            const auto &verso = *m_world.level().verso;
            if (sheet == verso.leafSheet || sheet == verso.creaseSheet) {
                const QRectF leaf = m_requested[sheetIndex(verso.leafSheet)].worldRect();
                const QRectF crease = m_requested[sheetIndex(verso.creaseSheet)].worldRect();
                const qreal overlap = qMin(leaf.bottom(), crease.bottom()) - qMax(leaf.top(), crease.top());
                if (overlap >= verso.minOverlap) {
                    const qreal gap = verso.creaseEdge == Qt::LeftEdge
                        ? (crease.left() - leaf.right())
                        : (crease.right() - leaf.left());
                    const qreal delta = (sheet == verso.leafSheet) ? gap : -gap;
                    const QRectF moved = m_requested[index].worldRect();
                    if (qAbs(delta) <= magnetRange && moved.left() + delta >= 0
                        && moved.right() + delta <= m_virtualWorkSize.width()) {
                        m_requested[index].worldOrigin.rx() += delta;
                    }
                }
            }
        }
    }
}

void GameController::onPaperReleased(Sheet sheet)
{
    if (m_world.level().inkPuzzle && isLens(sheet) && m_screen == AppScreen::Playing)
        m_pendingLensRelease = true;
}

void GameController::keyChanged(int key, bool pressed, bool autoRepeat)
{
    if (autoRepeat || m_screen != AppScreen::Playing || (m_journal && m_journal->isVisible()))
        return;
    if (!pressed) {
        m_keys.remove(key);
        return;
    }
    m_keys.insert(key);
    if (key >= Qt::Key_1 && key <= Qt::Key_8) {
        if (!isStandalone()) {
            playUiClick();
            selectStage(key - Qt::Key_1);
        }
    } else if (key == Qt::Key_R) {
        playUiClick();
        reloadStage();
    } else if (key == Qt::Key_F) {
        if (m_world.level().verso)
            m_pendingVersoFlip = true;
    } else if (key == Qt::Key_E) {
        if (m_world.level().linkage)
            m_pendingInteract = true;
    } else if (key == Qt::Key_M) {
        toggleMute();
        playUiClick();
    } else if (key == Qt::Key_B) {
        toggleBackdrop();
        playUiClick();
    } else if (key == Qt::Key_Escape) {
        playUiClick();
        if (isStandalone())
            requestQuit();
        else
            showHome();
    } else if (key == Qt::Key_Return || key == Qt::Key_Enter) {
        if (m_inkPrototype && m_inkTutorial && m_world.completed()) {
            playUiClick();
            m_inkTutorial = false;
            m_inkLevel = createBorrowStepLevel();
            resetInkPrototype();
        }
    } else if (key == Qt::Key_Space || key == Qt::Key_Up || key == Qt::Key_W) {
        m_jump = true;
    }
}

void GameController::advance()
{
    if (!m_running)
        return;
    const qint64 now = m_clock.nsecsElapsed();
    advanceElapsed(now - std::exchange(m_lastStepNanos, now));
    if (m_running && !m_legacyRendering)
        scheduleStep();
}

void GameController::scheduleStep()
{
    const qint64 remaining = stepUnits - m_stepUnits - 60 * (m_clock.nsecsElapsed() - m_lastStepNanos);
    constexpr qint64 unitsPerMillisecond = 60'000'000;
    m_timer.start(m_legacyRendering ? 8 : int(qMax<qint64>(0, (remaining + unitsPerMillisecond - 1) / unitsPerMillisecond)));
}

void GameController::stopClock()
{
    m_timer.stop();
    m_running = false;
}

void GameController::advanceElapsed(qint64 nanos)
{
    const quint64 scene = m_sceneGeneration;
    m_stepUnits += 60 * std::clamp<qint64>(nanos, 0, 100'000'000);
    if (m_stepUnits >= stepUnits && m_beforeFrame)
        m_beforeFrame();
    bool hasFrame = false;
    while (m_stepUnits >= stepUnits && scene == m_sceneGeneration && m_screen == AppScreen::Playing
           && !m_nextStagePending && !m_tutorialDonePending && !m_journalPending) {
        m_stepUnits -= stepUnits;
        if (m_beforeStep)
            m_beforeStep();
        const auto events = simulateStep();
        if (m_afterStep)
            m_afterStep(events);
        if (m_legacyRendering)
            presentFrame();
        else
            hasFrame = true;
        if (m_journal && m_journal->isVisible())
            break;
    }
    if (hasFrame && scene == m_sceneGeneration)
        presentFrame();
}

StepEvents GameController::fixedStep()
{
    if (m_screen != AppScreen::Playing || (m_journal && m_journal->isVisible()))
        return {};
    const auto events = simulateStep();
    presentFrame();
    return events;
}

StepEvents GameController::simulateStep()
{
    const FrameProbe probe(m_frameTiming, FrameWork::Physics);
    if (m_turnPage > 0) {
        // Keep celebration particles animating cleanly during the short victory pause!
        const auto emptySeams = m_world.seams();
        const auto curLayout = m_world.layout();
        QVector<QPointF> crateCenters;
        QVector<int> crateGravities;
        for (qsizetype i = 0; i < m_world.crateCount(); ++i) {
            crateCenters.append(m_world.crate(i).body.center());
            crateGravities.append(m_world.crate(i).gravityDir);
        }
        QSet<QString> pressed;
        for (Sheet sheet : playableSheets)
            for (const auto &btn : m_world.level().page(sheet).buttons)
                if (m_world.pressed(btn.id))
                    pressed.insert(btn.id);
        m_vfx.observe(m_world, {}, emptySeams, curLayout, m_world.player().body.center(),
                      m_world.player().gravityDir, crateCenters, crateGravities, pressed);
        if (--m_turnPage == 0)
            m_nextStagePending = true;
        return {};
    }

    const int direction = int(m_keys.contains(Qt::Key_Right) || m_keys.contains(Qt::Key_D))
        - int(m_keys.contains(Qt::Key_Left) || m_keys.contains(Qt::Key_A));
    const auto oldSeams = m_world.seams();
    const auto oldLayout = m_world.layout();
    const QPointF oldPlayerCenter = m_world.player().body.center();
    const int oldPlayerGravity = m_world.player().gravityDir;
    QVector<QPointF> oldCrateCenters;
    QVector<int> oldCrateGravities;
    oldCrateCenters.reserve(m_world.crateCount());
    oldCrateGravities.reserve(m_world.crateCount());
    for (qsizetype i = 0; i < m_world.crateCount(); ++i) {
        oldCrateCenters.append(m_world.crate(i).body.center());
        oldCrateGravities.append(m_world.crate(i).gravityDir);
    }
    QSet<QString> oldPressed;
    for (Sheet sheet : playableSheets)
        for (const auto &btn : m_world.level().page(sheet).buttons)
            if (m_world.pressed(btn.id))
                oldPressed.insert(btn.id);

    const auto events = m_world.step(m_requested,
        {direction, std::exchange(m_jump, false), std::exchange(m_pendingLensRelease, false),
         std::exchange(m_pendingVersoFlip, false), std::exchange(m_pendingInteract, false)});
    if (events.reset != ResetReason::None) {
        m_requested = m_world.layout();
        m_configurePapers = true;
    } else if (events.versoAction == VersoAction::Flipped && m_world.level().verso) {
        const auto &spec = *m_world.level().verso;
        window(spec.leafSheet).invalidatePage();
        window(spec.creaseSheet).invalidatePage();
        window(Sheet::West).invalidatePage();
        if (m_world.level().paper(Sheet::North).enabled())
            window(Sheet::North).invalidatePage();
    }

    const auto vfxSig = m_vfx.observe(m_world, events, oldSeams, oldLayout,
                                      oldPlayerCenter, oldPlayerGravity,
                                      oldCrateCenters, oldCrateGravities, oldPressed);

    if (m_animate) {
        const qreal pan = stereoPan(m_world.player().body.center().x());
        if (events.reset != ResetReason::None) {
            m_sound.play(SoundEngine::Cue::Reset, stereoPan(oldPlayerCenter.x()));
        } else {
            if (events.completed)
                m_sound.play(SoundEngine::Cue::Finish, pan);
            if (events.inkAction == InkAction::Captured)
                m_sound.play(SoundEngine::Cue::PaperPickup, stereoPan(m_world.inkTemplateWorldRect().center().x()));
            else if (events.inkAction == InkAction::Stamped)
                m_sound.play(SoundEngine::Cue::Stitch, stereoPan(m_world.inkTargetWorldRect().center().x()));
            else if (events.inkAction == InkAction::BlockedByBody)
                m_sound.play(SoundEngine::Cue::ButtonUp, stereoPan(m_world.inkTargetWorldRect().center().x()));
            if (events.versoAction == VersoAction::Flipped)
                m_sound.play(SoundEngine::Cue::Stitch, stereoPan(m_world.versoClipWorldRect().center().x()));
            else if (events.versoAction == VersoAction::BlockedByBody
                     || events.versoAction == VersoAction::NotAligned)
                m_sound.play(SoundEngine::Cue::ButtonUp, stereoPan(m_world.versoClipWorldRect().center().x()));
            if (events.linkageToggled)
                m_sound.play(SoundEngine::Cue::Stitch, stereoPan(m_world.linkageLeverWorldPos().x()));
            if (vfxSig.buttonPressed)
                m_sound.play(SoundEngine::Cue::ButtonDown, pan);
            else if (vfxSig.buttonReleased)
                m_sound.play(SoundEngine::Cue::ButtonUp, pan);
            if (vfxSig.seamSnapped)
                m_sound.play(SoundEngine::Cue::Stitch, pan);
            if (vfxSig.gravityFlipped)
                m_sound.play(SoundEngine::Cue::GravityFlip, pan);
            if (events.jumped)
                m_sound.play(SoundEngine::Cue::Jump, pan);
            if (events.landed)
                m_sound.play(SoundEngine::Cue::Land, pan);
            if (vfxSig.cropped)
                m_sound.play(SoundEngine::Cue::CropRustle, pan);
            if (vfxSig.cratePushed)
                m_sound.play(SoundEngine::Cue::CratePush, pan);
        }
    }

    if (events.completed && isStageTutorial()) {
        m_tutorialDonePending = true;
    } else if (events.completed && !isStandalone()) {
        m_finishedStages.insert(m_stage);
        if (m_stage + 1 == m_levels.stages.size())
            m_journalPending = true;
        else if (m_animate)
            m_turnPage = 62;
    }
    return events;
}

void GameController::presentFrame()
{
    if (std::exchange(m_tutorialDonePending, false)) {
        loadStage(m_levels.stages[m_stage]);
        return;
    }
    if (std::exchange(m_nextStagePending, false)) {
        selectStage(m_stage + 1);
        return;
    }
    if (std::exchange(m_configurePapers, false))
        for (Sheet sheet : sheets)
            window(sheet).configure(m_world.level().paper(sheet));
    applyLayout(m_world.layout());
    if (std::exchange(m_journalPending, false))
        showJournal();
}

void GameController::showJournal()
{
    stopClock();
    m_keys.clear();
    m_jump = false;
    for (Sheet sheet : sheets)
        window(sheet).cancelDrag();
    if (!m_journal) {
        m_journal = std::make_unique<Journal>(window(Sheet::West), m_levels.stages, m_finishedStages, m_displayScale);
        auto *home = new JournalButton(PaperCopy::home, SketchPainter::journalButtonRect(0),
                                       m_displayScale, *this, m_journal.get());
        auto *replay = new JournalButton(PaperCopy::replay, SketchPainter::journalButtonRect(1),
                                         m_displayScale, *this, m_journal.get());
        QWidget::setTabOrder(home, replay);
        connect(home, &QAbstractButton::clicked, this, [this] {
            playUiClick();
            showHome();
        });
        connect(replay, &QAbstractButton::clicked, this, [this] {
            playUiClick();
            selectStage(0);
        });
        connect(m_journal.get(), &QDialog::rejected, this, &GameController::showHome);
    }
    const QPoint position = screenRect(m_world.window(Sheet::West)).center() - m_journal->rect().center();
    m_journal->move(qBound(m_workArea.left(), position.x(),
                           qMax(m_workArea.left(), m_workArea.right() - m_journal->width() + 1)),
                    qBound(m_workArea.top(), position.y(),
                           qMax(m_workArea.top(), m_workArea.bottom() - m_journal->height() + 1)));
    focusWindow(*m_journal);
    syncBackdropShadows();
    m_journal->findChild<QAbstractButton *>()->setFocus();
}

QImage GameController::journalPreview(const QSize &size) const
{
    return SketchPainter::journalDesktop(size, m_levels.stages, m_finishedStages);
}
