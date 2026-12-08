#pragma once

#include "audio/SoundEngine.h"
#include "core/LevelLoader.h"
#include "physics/WorldSimulation.h"
#include "render/RenderCache.h"
#include "render/SketchVfx.h"

#include <QElapsedTimer>
#include <QObject>
#include <QSet>
#include <QTimer>
#include <memory>
#include <functional>

class BackdropWindow;
class PaperWindow;
class PauseCard;
class TitleWindow;
class ControllerVerification;
enum class CornerAction;
enum class PauseAction;

enum class AppScreen { TitleHome, TitleChapters, Playing };

enum class FrameWork { Physics, Layout, West, East, North, Hub, Lens, Trace, Title, Mat, Count };

struct FrameTiming {
    std::array<qint64, static_cast<int>(FrameWork::Count)> nanos{};
    qint64 firstPaint = 0;
    int paints = 0;
    int steps = 0;
    int commits = 0;
};

class FrameProbe {
public:
    FrameProbe(FrameTiming *frame, FrameWork work);
    ~FrameProbe();

private:
    FrameTiming *m_frame;
    FrameWork m_work;
    qint64 m_started = 0;
};

class GameController final : public QObject {
public:
    explicit GameController(Levels levels, QRect workArea = {});
    ~GameController() override;
    void start(bool animate = true);
    void startInkPrototype(bool animate = true, bool borrow = false);
    void startVerso(bool animate = true);
    void startVersoStairs(bool animate = true);
    void startVersoFinale(bool animate = true);
    void resetInkPrototype();
    void requestVersoFlip();
    void showHome();
    void showChapters();
    void playFromTitle();
    void titleEscape();
    void keyChanged(int key, bool pressed, bool autoRepeat);
    void selectStage(int stage, bool withTutorial = false);
    void cornerActivated(CornerAction action);
    void togglePause();
    void pauseActivated(PauseAction action);
    void toggleMute();
    void toggleBackdrop();
    void syncBackdropShadows();
    void refocusActive();
    void playPaperPickup(Sheet sheet);
    void playPaperDrop(Sheet sheet);
    void playDioramaPoke();
    void playUiHover();
    void playUiClick();
    void requestQuit();
    void requestPaper(Sheet sheet, PaperState target, bool translation);
    void onPaperReleased(Sheet sheet);
    void clearTraceCarry();
    StepEvents fixedStep();

    PaperWindow &window(Sheet sheet);
    TitleWindow &titleWindow() { return *m_title; }
    AppScreen screen() const { return m_screen; }
    bool isInkPrototype() const { return m_inkPrototype; }
    bool isInkTutorial() const { return m_inkPrototype && m_inkTutorial; }
    bool isStageTutorial() const { return !isStandalone() && m_world.level().isTutorial; }
    bool isVerso() const { return m_versoMode; }
    bool isStandalone() const { return m_inkPrototype || m_versoMode; }
    bool physicsRunning() const { return m_running; }
    bool isPaused() const { return m_paused; }
    const WorldSimulation &world() const { return m_world; }
    const SketchVfx &vfx() const { return m_vfx; }
    bool isMuted() const { return m_sound.isMuted(); }
    bool isBackdropEnabled() const { return m_backdropEnabled; }
    qreal displayScale() const { return m_displayScale; }
    QSize virtualWorkSize() const { return m_virtualWorkSize; }
    QRect screenRect(const QRectF &virtualRect) const;
    const PaperState &requestedPaper(Sheet sheet) const { return m_requested[sheetIndex(sheet)]; }
    QPoint workOrigin() const { return m_workArea.topLeft(); }
    RenderCache *renderCache() { return m_legacyRendering ? nullptr : &m_cache; }
    bool legacyRendering() const { return m_legacyRendering; }
    quint64 sceneGeneration() const { return m_sceneGeneration; }
    FrameTiming *frameTiming() const { return m_frameTiming; }
    void beginCoverFrame();

private:
    friend class ControllerVerification;
    void applyLayout(const LevelLayout &layout);
    void showPlaying();
    void showTitle(AppScreen screen);
    void loadStage(const LevelData &level);
    void reloadStage();
    void advance();
    void advanceElapsed(qint64 nanos);
    void scheduleStep();
    void startClock();
    void stopClock();
    void closePauseCard();
    StepEvents simulateStep();
    void presentFrame();
    qreal stereoPan(qreal worldX) const;

    Levels m_levels;
    QRect m_workArea;
    qreal m_displayScale = 1.0;
    QSize m_virtualWorkSize;
    RenderCache m_cache;
    std::unique_ptr<BackdropWindow> m_backdrop;
    std::array<std::unique_ptr<PaperWindow>, sheets.size()> m_windows;
    std::unique_ptr<PauseCard> m_pauseCard;
    std::unique_ptr<TitleWindow> m_title;
    WorldSimulation m_world;
    SketchVfx m_vfx;
    LevelLayout m_requested;
    SoundEngine m_sound;
    QSet<int> m_keys;
    QSet<int> m_finishedStages;
    QTimer m_timer;
    QElapsedTimer m_clock;
    qint64 m_lastStepNanos = 0;
    qint64 m_stepUnits = 0;
    quint64 m_sceneGeneration = 0;
    bool m_running = false;
    bool m_paused = false;
    bool m_legacyRendering = false;
    bool m_configurePapers = false;
    bool m_nextStagePending = false;
    bool m_tutorialDonePending = false;
    FrameTiming *m_frameTiming = nullptr;
    std::function<void()> m_beforeFrame;
    std::function<void()> m_beforeStep;
    std::function<void(const StepEvents &)> m_afterStep;
    bool m_jump = false;
    bool m_animate = true;
    bool m_inkPrototype = false;
    bool m_inkTutorial = false;
    bool m_versoMode = false;
    bool m_pendingLensRelease = false;
    bool m_pendingVersoFlip = false;
    bool m_pendingInteract = false;
    LevelData m_inkLevel;
    bool m_backdropEnabled = false;
    bool m_hasPausedSession = false;
    AppScreen m_screen = AppScreen::TitleHome;
    int m_stage = 0;
    int m_turnPage = 0;
};
