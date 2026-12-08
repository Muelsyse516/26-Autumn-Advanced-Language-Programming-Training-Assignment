#include "core/LevelLoader.h"
#include "physics/WorldSimulation.h"
#include "render/SketchPainter.h"
#include "ui/BackdropWindow.h"
#include "ui/GameController.h"
#include "ui/PaperWindow.h"
#include "ui/TitleWindow.h"

#include <QApplication>
#include <QBuffer>
#include <QDataStream>
#include <QDebug>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPaintEngine>
#include <QProcess>
#include <QScreen>
#include <QSettings>
#include <QTemporaryDir>
#include <QTextStream>
#include <QThread>
#include <QtMath>
#include <algorithm>
#include <numeric>
#include <stdexcept>
#include <tuple>
#include <utility>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

class ControllerVerification {
public:
    struct Input {
        quint64 generation;
        int stage;
        LevelLayout layout;
        QSet<int> keys;
        bool jump;
    };

    static Input input(const GameController &game)
    {
        return {game.m_sceneGeneration, game.m_stage, game.m_requested, game.m_keys, game.m_jump};
    }

    static void apply(GameController &game, const Input &input)
    {
        game.m_requested = input.layout;
        game.m_keys = input.keys;
        game.m_jump = input.jump;
    }

    static void replay(GameController &game, qint64 nanos, FrameTiming &frame,
                       const std::function<void()> &before, const std::function<void(const StepEvents &)> &after)
    {
        game.m_frameTiming = &frame;
        game.m_beforeStep = before;
        game.m_afterStep = after;
        game.advanceElapsed(nanos);
        game.m_beforeStep = {};
        game.m_afterStep = {};
        game.m_frameTiming = nullptr;
    }

    static void setFrameHook(GameController &game, FrameTiming *frame, std::function<void()> before = {})
    {
        game.m_frameTiming = frame;
        game.m_beforeFrame = std::move(before);
    }

    static const RenderCache::Stats &cacheStats(const GameController &game) { return game.m_cache.stats(); }
    static QWidget &mat(GameController &game) { return *game.m_backdrop; }
    static PauseCard &pauseCard(GameController &game) { return *game.m_pauseCard; }
    static void useReference(GameController &game) { game.m_legacyRendering = true; }
    static void enableClock(GameController &game) { game.m_animate = true; }
    static void stopClock(GameController &game) { game.stopClock(); }
    static SoundEngine &sound(GameController &game) { return game.m_sound; }
    static QString bgmMode(const SoundEngine &sound) { return sound.bgmStatus(QStringLiteral("mode")); }
    static void playStageEffects(GameController &game) { game.m_vfx.resetForStage(game.m_world, true); }
};

namespace {
const QSize workSize(853, 440);
const QSize captureSize(1280, 720);
constexpr std::array shotNames{
    "01_crop.png", "02_fold.png", "03_windows.png",
    "04_scale.png", "05_mirror.png", "06_hub.png"
};
constexpr std::array newShotNames{
    "00_title.png", "00_chapters.png", "00_glyph_sheet.png", "06_pause.png"
};

void require(bool condition, const QString &message)
{
    if (!condition)
        throw std::runtime_error(message.toStdString());
}

class TextAudit final : public QPaintDevice {
public:
    explicit TextAudit(const QSize &size, const QRectF &pathArea = {}) : m_size(size), m_engine(pathArea) {}

    QPaintEngine *paintEngine() const override { return &m_engine; }
    int systemTextCalls() const { return m_engine.textCalls; }
    const QList<QPainterPath> &paths() const { return m_engine.paths; }

protected:
    int metric(PaintDeviceMetric kind) const override
    {
        switch (kind) {
        case PdmWidth: return m_size.width();
        case PdmHeight: return m_size.height();
        case PdmDepth: return 32;
        case PdmNumColors: return 0;
        case PdmDevicePixelRatio: return 1;
        case PdmDevicePixelRatioScaled: return int(devicePixelRatioFScale());
        default: return 96;
        }
    }

private:
    class Engine final : public QPaintEngine {
    public:
        explicit Engine(const QRectF &area) : QPaintEngine(AllFeatures), m_area(area) {}
        Type type() const override { return User; }
        bool begin(QPaintDevice *) override { return true; }
        bool end() override { return true; }
        void updateState(const QPaintEngineState &state) override { m_transform = state.transform(); }
        void drawPixmap(const QRectF &, const QPixmap &, const QRectF &) override {}
        void drawPath(const QPainterPath &path) override
        {
            if (m_area.isEmpty())
                return;
            const auto mapped = m_transform.map(path);
            if (m_area.contains(mapped.boundingRect()))
                paths.append(mapped);
        }
        void drawPolygon(const QPointF *, int, PolygonDrawMode) override {}
        void drawTextItem(const QPointF &, const QTextItem &) override { ++textCalls; }
        int textCalls = 0;
        QList<QPainterPath> paths;

    private:
        QRectF m_area;
        QTransform m_transform;
    };

    QSize m_size;
    mutable Engine m_engine;
};

void assertPainted(const TextAudit &device, const Handwriting::Audit &ink,
                   const QStringList &expected, const QString &scene)
{
    require(device.systemTextCalls() == 0, scene + " painted system text");
    QStringList actual;
    for (const auto &record : ink.records()) {
        require(record.strokeCount > 0 && record.inkBounds.isValid(), scene + " has missing ink for " + record.text);
        actual.append(record.text);
    }
    require(actual == expected,
            QStringLiteral("%1 painted [%2] instead of [%3]").arg(scene, actual.join(" | "), expected.join(" | ")));
}

bool closeTo(qreal a, qreal b)
{
    return qAbs(a - b) < 0.001;
}

void key(QWidget &window, int code, bool down)
{
    QKeyEvent event(down ? QEvent::KeyPress : QEvent::KeyRelease, code, Qt::NoModifier);
    QApplication::sendEvent(&window, &event);
}

void tap(QWidget &window, int code)
{
    key(window, code, true);
    key(window, code, false);
}

QPoint physicalPoint(QWidget &window, const QPoint &local)
{
#ifdef Q_OS_WIN
    RECT geometry{};
    require(GetWindowRect(reinterpret_cast<HWND>(window.winId()), &geometry), "GetWindowRect failed");
    return {geometry.left + qFloor((local.x() + 0.5) * (geometry.right - geometry.left) / window.width()),
            geometry.top + qFloor((local.y() + 0.5) * (geometry.bottom - geometry.top) / window.height())};
#else
    return window.mapToGlobal(local);
#endif
}

void assertHit(QWidget &window, const QPoint &local)
{
    const QPoint point = physicalPoint(window, local);
#ifdef Q_OS_WIN
    const auto hit = WindowFromPoint(POINT{point.x(), point.y()});
    require(hit == reinterpret_cast<HWND>(window.winId()),
            QStringLiteral("Win32 hit missed %1 at local %2,%3 (physical %4,%5, DPR %6)")
                .arg(window.windowTitle()).arg(local.x()).arg(local.y()).arg(point.x()).arg(point.y())
                .arg(window.devicePixelRatioF()));
#else
    require(QApplication::widgetAt(point) == &window, "native hit missed the paper");
#endif
}

void mouse(QWidget &window, QEvent::Type type, const QPoint &global)
{
    const auto button = type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton;
    const auto buttons = type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton;
    QMouseEvent event(type, window.mapFromGlobal(global), global, button, buttons, Qt::NoModifier);
    QApplication::sendEvent(&window, &event);
}

template <typename Condition>
bool waitFor(const Condition &condition, qint64 timeout = 1500)
{
    QElapsedTimer clock;
    clock.start();
    do {
        QApplication::processEvents();
        if (condition())
            return true;
        QThread::msleep(2);
    } while (clock.elapsed() < timeout);
    return false;
}

template <typename Condition>
void await(const Condition &condition, const QString &message)
{
    require(waitFor(condition), message);
}

void assertFocus(QWidget &window)
{
    QString observed;
    const auto address = [](const void *pointer) { return QString::number(quintptr(pointer), 16); };
    const bool focused = waitFor([&] {
        const auto *focus = QApplication::focusWidget();
        const bool qtFocused = QApplication::activeWindow() == &window && focus && focus->window() == &window;
        observed = QStringLiteral("Qt active %1 expected %2 focus %3")
            .arg(address(QApplication::activeWindow()), address(&window), address(focus));
#ifdef Q_OS_WIN
        const auto native = reinterpret_cast<HWND>(window.winId());
        observed += QStringLiteral("; native active %1 expected %2 focus %3")
            .arg(address(GetActiveWindow()), address(native), address(GetFocus()));
        return qtFocused && GetActiveWindow() == native && GetAncestor(GetFocus(), GA_ROOT) == native;
#else
        return qtFocused;
#endif
    }, 700);
    require(focused, QStringLiteral("Qt or native focus did not reach %1 (%2) - %3")
           .arg(window.windowTitle(), QString::fromLatin1(typeid(window).name()), observed));
}

void click(QWidget &window, const QPoint &local)
{
    assertHit(window, local);
    const QPoint global = window.mapToGlobal(local);
    mouse(window, QEvent::MouseButtonPress, global);
    mouse(window, QEvent::MouseButtonRelease, global);
}

void assertTitle(GameController &game, AppScreen screen)
{
    require(game.screen() == screen && game.titleWindow().isVisible() && !game.physicsRunning()
                && !game.isPaused() && !ControllerVerification::pauseCard(game).isVisible(),
            "title screen, visibility or paused timer is wrong");
    for (const auto sheet : sheets)
        require(!game.window(sheet).isVisible(), "paper is still visible behind the title");
    assertFocus(game.titleWindow());
}

void clickPause(GameController &game, PauseAction action)
{
    auto &card = ControllerVerification::pauseCard(game);
    require(game.isPaused() && card.isVisible() && !game.physicsRunning(), "pause card or stopped clock missing");
    assertFocus(card);
    click(card, card.buttonRect(action).center().toPoint());
}

struct RecordedStep {
    ControllerVerification::Input input;
    StepEvents events;
    WorldSimulation result;
};

class Run {
public:
    explicit Run(const Levels &levels)
        : game(levels, QRect(QApplication::primaryScreen()->availableGeometry().topLeft(), workSize))
    {
        game.start(false);
        QApplication::processEvents();
    }

    GameController game;
    QList<RecordedStep> recorded;
    bool recordSteps = false;
    const WorldSimulation &world() const { return game.world(); }
    PaperWindow &paper(Sheet sheet = Sheet::West) { return game.window(sheet); }
    QPointF origin(Sheet sheet = Sheet::West) const { return world().paper(sheet).worldOrigin; }
    QRectF player() const { return world().player().body.translated(-origin(world().player().owner)); }
    QRectF crate(qsizetype index = 0) const
    {
        const auto &body = world().crate(index);
        return body.body.translated(-origin(body.owner));
    }

    QString state() const
    {
        const auto describe = [&](const BodyState &body) {
            const auto local = body.body.translated(-origin(body.owner));
            return QStringLiteral(" %1,%2 [%3]").arg(local.x()).arg(local.bottom()).arg(sheetIndex(body.owner));
        };
        QString result = " player" + describe(world().player());
        for (qsizetype index = 0; index < world().crateCount(); ++index)
            result += " crate" + describe(world().crate(index));
        return result + QStringLiteral(" buttons %1%2%3").arg(world().pressed("A")).arg(world().pressed("B"))
                            .arg(world().pressed("C"));
    }

    void check(bool condition, const QString &message) const { require(condition, message + state()); }

    void stage(int number)
    {
        tap(paper(), Qt::Key_0 + number);
        QApplication::processEvents();
        check(world().level().number == number, "stage key failed");
    }

    StepEvents step(bool allowReset = false)
    {
        const auto input = recordSteps ? std::optional(ControllerVerification::input(game)) : std::nullopt;
        const auto events = game.fixedStep();
        if (input)
            recorded.append({*input, events, world()});
        check(allowReset || events.reset == ResetReason::None,
              QStringLiteral("unexpected reset %1").arg(static_cast<int>(events.reset)));
        return events;
    }

    ResetReason ticks(int count, int direction = 0, bool jump = false, bool allowReset = false)
    {
        auto &west = paper();
        const int code = direction > 0 ? Qt::Key_Right : Qt::Key_Left;
        if (direction)
            key(west, code, true);
        if (jump)
            tap(west, Qt::Key_Space);
        ResetReason reason = ResetReason::None;
        for (int i = 0; i < count; ++i) {
            reason = step(allowReset).reset;
            if (reason != ResetReason::None || world().completed())
                break;
        }
        if (direction)
            key(west, code, false);
        return reason;
    }

    template <typename Condition>
    void walk(int direction, const Condition &done, const QString &message)
    {
        const int code = direction > 0 ? Qt::Key_Right : Qt::Key_Left;
        key(paper(), code, true);
        for (int tick = 0; tick < 380 && !done() && !world().completed(); ++tick)
            step();
        key(paper(), code, false);
        check(done(), message);
    }

    StepEvents drag(Sheet sheet, const QPoint &local, QPoint delta, bool allowReset = false)
    {
        auto &window = paper(sheet);
        QApplication::processEvents();
        assertHit(window, local);
        const QPoint global = window.mapToGlobal(local);
        mouse(window, QEvent::MouseButtonPress, global);
        mouse(window, QEvent::MouseMove, global + delta);
        mouse(window, QEvent::MouseButtonRelease, global + delta);
        const auto events = step(allowReset);
        QApplication::processEvents();
        return events;
    }

    StepEvents bottom(int y, bool allowReset = false)
    {
        return drag(Sheet::West, {55, paper().height() - 3},
                    {0, y - qRound(world().paper(Sheet::West).cropRect.bottom())}, allowReset);
    }

    void movePaper(Sheet sheet, QPointF target, QPoint grab = {44, 88})
    {
        drag(sheet, grab, (target - world().window(sheet).topLeft()).toPoint());
    }

    void place(Sheet sheet, QPointF topLeft)
    {
        auto target = game.requestedPaper(sheet);
        target.worldOrigin = topLeft - target.cropRect.topLeft();
        game.requestPaper(sheet, target, true);
        step();
        const auto actual = world().window(sheet).topLeft();
        check(actual == topLeft, QStringLiteral("sheet %1 docked at %2,%3 instead of %4,%5")
                                     .arg(sheetIndex(sheet)).arg(actual.x()).arg(actual.y()).arg(topLeft.x()).arg(topLeft.y()));
    }

    StepEvents crop(Sheet sheet, Qt::Edge edge, qreal coordinate, bool allowReset = false)
    {
        auto target = game.requestedPaper(sheet);
        QPointF delta;
        if (edge == Qt::LeftEdge)
            delta.setX(coordinate - target.cropRect.left());
        else if (edge == Qt::RightEdge)
            delta.setX(coordinate - target.cropRect.right());
        else if (edge == Qt::TopEdge)
            delta.setY(coordinate - target.cropRect.top());
        else
            delta.setY(coordinate - target.cropRect.bottom());
        target.cropRect = resizeCrop(target.cropRect, world().level().paper(sheet), edge, delta);
        game.requestPaper(sheet, target, false);
        return step(allowReset);
    }

    void fold(int dy)
    {
        const QRectF west = world().window(Sheet::West);
        movePaper(Sheet::East, {west.right() + 8, origin().y() + dy});
        check(!world().seams().isEmpty() && closeTo(world().window(Sheet::East).left(), west.right())
              && closeTo(origin(Sheet::East).y() - origin().y(), dy), "fold did not magnetically align");
    }

    void lensWidth(int width)
    {
        auto &lens = paper(Sheet::Lens);
        drag(Sheet::Lens, {lens.width() - 3, 70}, {width - lens.width(), 0});
        check(lens.width() == width, "lens resize failed");
    }

    void finish()
    {
        walk(1, [&] { return world().completed(); }, "exit flag did not complete the stage");
    }
};

void saveCapture(const QDir &directory, const char *filename, const QImage &capture)
{
    const auto path = directory.filePath(QLatin1String(filename));
    require(capture.save(path, "PNG"), "could not save " + path);
    const QImage image(path, "PNG");
    require(!image.isNull() && image.size() == captureSize, "could not read back a 1280x720 PNG at " + path);
}

void shot(const QDir &directory, const Run &run)
{
    saveCapture(directory, shotNames[run.world().level().number - 1],
                SketchPainter::desktop(captureSize, run.world(), &run.game.vfx()));
}

void verifySpikeBounds()
{
    const QRectF spike(20, 20, 20, 20);
    require(visibleSpike(spike, QRectF(0, 0, 24, 24)) == QRectF(20, 20, 4, 4),
            "4x4 spike intersection disappeared");
    require(visibleSpike(spike, QRectF(0, 0, 23.99, 24)).isEmpty(), "sub-4 width is still visible");
    require(visibleSpike(spike, QRectF(0, 0, 24, 23.99)).isEmpty(), "sub-4 height is still visible");

}

void verifyCrop(Run &run, const QDir &directory, QTextStream &out)
{
    run.stage(1);
    const auto &westPage = run.world().level().page(Sheet::West);
    const QRectF wall(330, 32, 16, 60);
    const QRectF floorBoard(330, 92, 150, 16);
    const auto &button = westPage.buttons.front().rect;
    run.check(westPage.platforms.contains(wall) && westPage.platforms.contains(floorBoard)
              && button.left() >= wall.right() && closeTo(button.bottom(), floorBoard.top()),
              "Stage 1 attic wall, floor and button no longer align");
    for (const auto action : PaperWindow::cornerActions) {
        run.check(!PaperWindow::cornerButton(run.paper().size(), action).intersects(wall),
                  "Stage 1 attic wall overlaps a corner control");
    }

    // 1. Unassisted jump cannot climb the 114px cliff.
    run.walk(1, [&] { return run.player().left() >= 96; }, "cliff approach");
    const qreal floor = run.player().bottom();
    qreal apex = floor;
    key(run.paper(), Qt::Key_Right, true);
    tap(run.paper(), Qt::Key_Space);
    for (int i = 0; i < 52; ++i) {
        run.step();
        apex = qMin(apex, run.player().bottom());
    }
    key(run.paper(), Qt::Key_Right, false);
    run.check(closeTo(floor - apex, 91.85) && run.player().right() <= 128 && closeTo(run.player().bottom(), 288),
              "unassisted jump bypassed the Stage 1 tutorial cliff");

    // 2. Lift bottom edge up to y=180 -> lifts player onto cliff & crops red spikes cleanly.
    run.bottom(180);
    run.check(closeTo(run.player().bottom(), 180), "window bottom did not lift player");
    run.walk(1, [&] { return run.player().left() >= 210; }, "could not cross cliff onto bridge");
    // Verify 3px safe vs 4px lethal spike cutoff (spikes top = 212 -> 215 safe, 216 lethal).
    run.bottom(215);
    run.ticks(32);
    run.check(closeTo(run.player().bottom(), 215), "3px spike should be harmless");
    run.check(run.bottom(216, true).reset == ResetReason::Spikes, "exactly 4px spike should be lethal during the sweep");

    // 3. Complete full tutorial route: lift bottom -> cross cropped pit -> blocked by Gate A -> pull right edge -> open Gate A -> stitch East -> Flag!
    run.bottom(180);
    run.walk(1, [&] { return run.player().left() >= 306; }, "failed to cross the cropped pit");
    run.ticks(24, 1);
    run.check(run.player().right() <= 342 && !run.world().pressed("A") && !run.world().completed(),
              "closed Gate A allowed entry");
    const QPointF origin = run.origin();
    run.drag(Sheet::West, {477, 160}, {-82, 0});
    run.check(run.origin() == origin && closeTo(run.crate().right(), 398) && run.world().pressed("A"),
              "right edge did not sweep the attic crate onto A");
    run.drag(Sheet::West, {395, 160}, {82, 0});
    run.walk(1, [&] { return run.player().left() >= 420; }, "could not pass through opened Gate A");
    // Drag East left by 18px to stitch flush with West!
    run.drag(Sheet::East, {90, 120}, {-18, 0});
    run.check(!run.world().seams().isEmpty(), "East did not stitch with West in Stage 1 tutorial");
    run.finish();
    shot(directory, run);
    out << "PASS Stage 1  4-beat onboarding tutorial (jump rise " << floor - apex
        << " px, cliff lift, 3/4 px spike cutoff, right-edge crate push, two-window stitch and flag)" << Qt::endl;
}

void verifyReverse(Run &run, int stage)
{
    run.stage(stage);
    // Move East away first, leaving a clear grab near West's right edge.
    run.movePaper(Sheet::East, {0, run.origin().y()});
    run.movePaper(Sheet::West, {300, run.origin().y()}, {278, 87});
    run.check(closeTo(run.world().window(Sheet::East).right(), run.world().window(Sheet::West).left())
              && run.world().seams().isEmpty(), "reverse windows opened a seam");
    run.ticks(55, -1);
    run.check(run.world().player().owner == Sheet::West && closeTo(run.player().left(), 0)
              && !run.world().completed(), "reverse seam bypassed the gate");
}

void verifyFold(Run &run, const QDir &directory, QTextStream &out)
{
    verifyReverse(run, 2);
    run.stage(2);
    run.fold(120);
    run.walk(1, [&] {
        return run.world().seams().front().straddles(run.world().player().body);
    }, "player did not enter the straddling position");
    run.check(run.world().player().owner == Sheet::West, "partially crossed player switched owner");
    const auto east = run.world().window(Sheet::East);
    const auto recovery = run.drag(Sheet::East, {44, 88}, {42, 0});
    run.check(recovery.seamRecovered && run.world().seams().isEmpty()
              && run.world().window(Sheet::West).contains(run.world().player().body), "broken seam did not recover player to West");
    run.movePaper(Sheet::East, east.topLeft());
    run.walk(1, [&] { return run.world().player().owner == Sheet::East && run.player().right() >= 143; },
             "could not cross into East upper floor");
    run.ticks(29, 1, true);
    run.ticks(24);
    run.check(run.player().left() > run.crate().right(), "could not get to right side of crate");
    run.walk(-1, [&] { return run.world().seams().front().straddles(run.world().crate(0).body); },
             "crate did not start crossing");
    run.check(run.world().crate(0).owner == Sheet::East, "partially crossed crate switched owner");
    run.check(run.drag(Sheet::East, {44, 88}, {42, 0}).seamRecovered
              && run.world().window(Sheet::East).contains(run.world().crate(0).body), "broken seam did not recover crate to East");
    run.stage(2);
    run.fold(120);
    run.walk(1, [&] { return run.world().player().owner == Sheet::East && run.player().right() >= 143; },
             "could not cross into East upper floor on the solution route");
    run.ticks(29, 1, true);
    run.ticks(24);
    run.walk(-1, [&] {
        return run.world().crate(0).owner == Sheet::West && run.crate().left() <= 148;
    }, "did not push crate through seam onto West button");
    run.check(run.world().pressed("A"), "transported crate did not press A");
    run.check(run.world().crate(0).owner == Sheet::West && run.world().player().owner == Sheet::West,
              "both bodies must return to West before refolding");
    run.fold(0);
    run.finish();
    shot(directory, run);
    out << "PASS Stage 2  reverse wall, interrupted player and crate seams, +120 px transport, refold and flag" << Qt::endl;
}

void verifyGateClosure(Run &run, QTextStream &out)
{
    run.stage(3);
    run.bottom(260);
    run.walk(1, [&] { return run.crate().left() >= 245; }, "failed to push crate across bridge");
    run.fold(120);
    run.walk(1, [&] { return run.world().crate(0).owner == Sheet::East && run.crate().left() >= 132; },
             "failed to push crate into East upper floor");
    run.lensWidth(88);
    run.movePaper(Sheet::Lens, {run.origin(Sheet::East).x() + 122, run.origin().y()});
    run.ticks(61);
    run.walk(-1, [&] { return run.world().player().owner == Sheet::West; }, "could not return to West");
    run.fold(0);
    run.walk(1, [&] { return run.world().player().owner == Sheet::East && run.player().right() > 148; },
             "could not enter the open gate");
    run.check(run.world().pressed("A") && run.player().left() < 148, "player did not overlap gate");
    run.movePaper(Sheet::Lens, run.origin(Sheet::West));
    run.ticks(30);
    run.check(!run.world().pressed("A") && closeTo(run.player().right(), 148),
              "closing gate did not return the player to the same side");
    out << "PASS gate  releasing A safely pushes the player back to the approach side" << Qt::endl;
}

void verifyWindows(Run &run, const QDir &directory, QTextStream &out)
{
    verifyReverse(run, 3);
    run.stage(3);
    const QRectF work(QPointF(), workSize);
    for (Sheet sheet : sheets) {
        if (run.world().window(sheet).isEmpty())
            continue;
        run.check(work.contains(run.world().window(sheet)), "narrow layout clips a paper");
        assertHit(run.paper(sheet), {45, 85});
        for (Sheet other : sheets) {
            if (other != sheet)
                run.check(!run.world().window(sheet).intersects(run.world().window(other)), "narrow layout overlaps papers");
        }
    }
    run.check(run.world().window(Sheet::West).top() <= 16 && run.world().window(Sheet::West).bottom() + 120 <= 440,
              "narrow initial layout leaves no fold room");
    run.check(run.ticks(100, 1, false, true) == ResetReason::Spikes,
              "uncut West pit allowed the crate through");
    run.bottom(260);
    run.walk(1, [&] { return run.crate().left() >= 245; }, "failed to push crate across the level bridge");
    run.check(closeTo(run.crate().bottom(), 260), "crate did not stay on level bridge");
    run.fold(120);
    run.walk(1, [&] { return run.world().crate(0).owner == Sheet::East && run.crate().left() >= 132; },
             "failed to push crate into East upper floor");
    run.lensWidth(88);
    run.movePaper(Sheet::Lens, {run.origin(Sheet::East).x() + 122, run.origin().y()});
    run.ticks(61);
    run.check(closeTo(run.crate().top(), 0) && run.world().pressed("A"), "East ceiling crate did not open A");
    run.walk(-1, [&] { return run.world().player().owner == Sheet::West; }, "could not return to West");
    const auto lens = run.world().window(Sheet::Lens);
    run.fold(0);
    run.check(run.world().window(Sheet::Lens) == lens && run.world().pressed("A")
              && closeTo(run.crate().top(), 0), "refolding removed continuous lens coverage");
    run.finish();
    shot(directory, run);
    run.check(run.game.screen() == AppScreen::Playing, "stage 3 left the active game");
    out << "PASS Stage 3  853x440 layout, reverse wall, y=260 transport, fixed Lens through refold and flag" << Qt::endl;
}

void verifyScale(Run &run, const QDir &directory, QTextStream &out)
{
    run.stage(4);
    run.place(Sheet::Lens, run.origin(Sheet::West));
    run.check(run.ticks(90, 0, false, true) == ResetReason::Spikes,
              "Stage 4 unsafe ceiling lane failed to reset");

    run.stage(4);
    run.crop(Sheet::West, Qt::LeftEdge, 119);
    run.lensWidth(70);
    run.place(Sheet::Lens, run.origin(Sheet::West) + QPointF(105, 0));
    run.ticks(70);
    run.check(run.world().pressed("A"), "Stage 4 west lift was not engaged");

    run.place(Sheet::West, {run.world().window(Sheet::West).left(), 12});
    run.place(Sheet::East, run.origin(Sheet::West) + QPointF(350, 117));
    run.walk(1, [&] { return run.world().player().owner == Sheet::East && run.player().left() >= 92; },
             "player did not cross into East");
    run.check(run.world().crate(1).owner == Sheet::East, "Stage 4 transfer crate missing");

    run.place(Sheet::East, {run.origin(Sheet::East).x(), 12});
    run.place(Sheet::Lens, run.origin(Sheet::East) + QPointF(114, 0));
    run.ticks(75);
    run.check(!run.world().pressed("A") && run.world().pressed("B"), "Stage 4 lift handover failed");

    run.crop(Sheet::Lens, Qt::BottomEdge, 116);
    run.walk(1, [&] { return run.player().left() >= 289; }, "could not cross East top deck");
    run.ticks(55);
    run.check(closeTo(run.player().bottom(), 275), "missed East basement");
    run.walk(-1, [&] { return run.world().pressed("C"); }, "basement cargo failed to hold C");

    run.place(Sheet::West, {run.world().window(Sheet::West).left(), run.origin(Sheet::East).y() + 97});
    run.ticks(2);
    run.ticks(1, -1, true);
    run.walk(-1, [&] { return run.player().left() <= 46; }, "could not climb East step");
    run.ticks(38);
    run.check(run.world().pressed("B") && run.world().pressed("C"), "return doors lost power");
    run.walk(-1, [&] { return run.world().completed() || (run.world().player().owner == Sheet::West && run.player().left() <= 160); },
             "could not reach Stage 4 flag");
    run.check(run.world().completed(), "Stage 4 flag missed");
    shot(directory, run);
    out << "PASS Stage 4  Gravity Exchange (West L-crop, ceiling A/B handover, basement C, return seam and flag)" << Qt::endl;
}

void verifyMirror(Run &run, const QDir &directory, QTextStream &out)
{
    run.stage(5);
    run.crop(Sheet::West, Qt::BottomEdge, 182);
    run.check(closeTo(run.world().paper(Sheet::West).cropRect.bottom(), 210), "West floor spikes were croppable");
    run.check(run.ticks(120, 1, true, true) == ResetReason::Spikes, "floor pit let the player jump across");
    const auto coverWest = [&](bool trimTop) {
        run.place(Sheet::East, {400, 196});
        run.place(Sheet::West, {13, 196});
        if (trimTop)
            run.crop(Sheet::West, Qt::TopEdge, 24);
        run.place(Sheet::East, {353, 196});
        run.place(Sheet::Lens, {13, 196});
        run.crop(Sheet::Lens, Qt::RightEdge, 340);
    };
    coverWest(false);
    run.ticks(45);
    run.check(run.ticks(140, 1, false, true) == ResetReason::Spikes,
              "uncropped ceiling spikes let the inverted crate through");
    coverWest(true);
    run.ticks(45);
    run.ticks(120, 1);
    run.check(closeTo(run.crate().top(), 24) && closeTo(run.crate().right(), 340),
              "cropped ceiling did not carry the crate to the seam");

    // Release inversion at the seam so the crate enters under East's ceiling spikes.
    run.crop(Sheet::Lens, Qt::RightEdge, 60);
    run.ticks(15);
    run.ticks(27, 1);
    run.ticks(35);
    run.ticks(21, 1);
    run.check(run.world().crate(0).owner == Sheet::East && closeTo(run.crate().left(), 76),
              "crate did not cross horizontally and stop between the ceiling spikes");
    run.place(Sheet::Lens, {421, 196});
    run.ticks(48);
    run.check(run.world().pressed("A") && closeTo(run.crate().top(), 0), "narrow Lens did not hold A");
    run.ticks(32, -1);
    run.check(run.world().player().owner == Sheet::West, "player did not return to West");
    run.place(Sheet::West, {13, 244});
    run.crop(Sheet::West, Qt::TopEdge, 0);

    // Widen coverage temporarily to keep A pressed throughout East's trip.
    run.crop(Sheet::Lens, Qt::RightEdge, 340);
    run.crop(Sheet::Lens, Qt::BottomEdge, 220);
    run.place(Sheet::Lens, {125, 0});
    run.place(Sheet::East, {69, 10});
    run.crop(Sheet::Lens, Qt::RightEdge, 60);
    run.check(run.world().pressed("A") && run.world().seams().size() == 1 && run.world().seams().front().vertical,
              "restacking failed to preserve A and form the skylight seam");
    run.walk(-1, [&] { return run.player().left() <= 278; }, "approach first stair jump");
    run.ticks(18, -1, true);
    run.ticks(26);
    run.check(closeTo(run.player().bottom(), 126), "player missed the first stair");
    run.walk(-1, [&] { return run.player().right() <= 230; }, "approach upper stair jump");
    run.ticks(10, 0, true);
    run.ticks(10, 1);
    run.ticks(24);
    run.check(closeTo(run.player().bottom(), 70), "player missed the upper stair");
    run.walk(1, [&] { return run.player().left() >= 252; }, "align under skylight");
    run.ticks(20, 1, true);
    run.check(run.world().player().owner == Sheet::East && run.player().bottom() < 190,
              "jump did not transfer vertically into East above its landing");
    run.finish();
    shot(directory, run);
    out << "PASS Stage 5  uncroppable floor, lethal uncut ceiling, horizontal crate transfer,"
           " Lens-held A, vertical player transfer and flag" << Qt::endl;
}

void verifyHub(Run &run, const QDir &directory, QTextStream &out)
{
    run.stage(6);
    run.check(run.ticks(80, 1, false, true) == ResetReason::Spikes,
              "Stage 6 West spike pit allowed an uncropped crossing");
    run.crop(Sheet::West, Qt::BottomEdge, 150);
    run.check(run.ticks(70, 1, false, true) == ResetReason::Laser,
              "Stage 6 West vertical red laser gate allowed an uncropped crossing");
    run.stage(6);
    const auto eastBeam = [&](bool lethal) {
        for (const auto &beam : run.world().laserSegments()) {
            if (beam.sheet == Sheet::East && beam.lethal == lethal)
                return std::optional(beam);
        }
        return std::optional<LaserSegment>();
    };
    const auto prepareSkylight = [&] {
        run.crop(Sheet::West, Qt::RightEdge, 240);
        const auto &beams = run.world().laserSegments();
        run.check(run.world().pressed("A") && std::none_of(beams.cbegin(), beams.cend(), [](const auto &beam) {
            return beam.sheet == Sheet::West && beam.lethal;
        }), "Stage 6 West right crop did not cut the laser and press Button A");

        run.crop(Sheet::West, Qt::BottomEdge, 150);
        run.crop(Sheet::East, Qt::BottomEdge, 150);
        run.place(Sheet::East, run.origin() + QPointF(240, 0));
        const auto gold = eastBeam(false);
        run.check(run.world().seams().size() == 1 && gold && !gold->hitReceiver && !run.world().pressed("B")
                  && closeTo(gold->start.x(), run.origin(Sheet::East).x())
                  && closeTo(gold->end.x(), run.origin(Sheet::East).x() + run.crate(1).left()),
                  "Stage 6 golden laser did not cross the seam at level alignment");
        run.walk(1, [&] { return run.world().player().owner == Sheet::East && run.player().left() >= 20; },
                 "player did not cross the golden beam into East");
        run.walk(1, [&] { return run.crate(1).left() >= 216; }, "could not push Crate 1 beneath the ceiling");
        run.walk(-1, [&] { return run.player().left() <= 116; }, "could not return under the East skylight");
        const QPointF eastOrigin = run.origin(Sheet::East);
        run.place(Sheet::North, eastOrigin + QPointF(80, -150));
        run.check(run.world().seams().size() == 2 && !run.world().pressed("B"),
                  "Stage 6 vertical skylight seam did not open or B activated early");
        return eastOrigin;
    };
    const QPointF unsafeEast = prepareSkylight();
    run.crop(Sheet::Lens, Qt::BottomEdge, 260);
    run.place(Sheet::Lens, unsafeEast + QPointF(86, -110));
    run.check(run.ticks(42, 0, false, true) == ResetReason::Laser,
              "Stage 6 unshielded skylight ascent survived the ceiling laser");

    const QPointF eastOrigin = prepareSkylight();
    run.crop(Sheet::Lens, Qt::RightEdge, 180);
    run.crop(Sheet::Lens, Qt::BottomEdge, 260);
    run.place(Sheet::Lens, eastOrigin + QPointF(86, -110));
    run.ticks(42);
    // Slide West UP by 52px so its Golden Signal Laser (y=128) aligns with East's Receiver B (y=76)!
    run.place(Sheet::West, run.origin(Sheet::West) + QPointF(0, -52));
    const auto red = eastBeam(true);
    const auto gold = eastBeam(false);
    run.check(run.world().pressed("A") && run.world().pressed("B") && gold && gold->hitReceiver
              && closeTo(run.crate(1).top(), 0) && red
              && closeTo(red->end.x(), eastOrigin.x() + run.crate(1).right()),
              "Stage 6 floating crate did not shield the red beam and aimed golden beam did not power Receiver B");
    run.check(run.world().player().owner == Sheet::North && run.player().bottom() <= 124,
              "Stage 6 anti-gravity skylight launch did not carry player into North");
    run.ticks(24, 1);
    run.ticks(24);
    run.finish();
    shot(directory, run);
    run.game.start(false);
    out << "PASS Stage 6  red laser cutoff, gold signal across seam, floating crate shield, skylight and flag" << Qt::endl;
}

void verifyLayout(const Levels &levels)
{
    for (const auto size : {workSize, QSize(1280, 720), QSize(2560, 1440)}) {
        const QRectF area(QPointF(), size);
        for (const auto &level : levels.stages) {
            auto layout = placeLevel(level, size);
            for (Sheet sheet : sheets) {
                const auto paper = layout[sheetIndex(sheet)].worldRect();
                if (!level.paper(sheet).enabled())
                    continue;
                require(area.contains(paper), "initial paper outside work area");
                if (level.number >= 4) {
                    for (Sheet other : sheets)
                        require(sheet == other || !paper.intersects(layout[sheetIndex(other)].worldRect()),
                                "new chapter starts with overlapping paper");
                }
            }
            if (level.number == 2 || level.number == 3) {
                auto &east = layout[sheetIndex(Sheet::East)];
                const auto &west = layout[sheetIndex(Sheet::West)];
                east.worldOrigin = west.worldOrigin + QPointF(west.cropRect.width() + 2, 120);
                require(area.contains(east.worldRect()) && !findSeams(level, layout).isEmpty(), "2px join or +120px displacement failed");
                east.worldOrigin.rx() += 0.01;
                require(findSeams(level, layout).isEmpty(), "gap beyond 2px was accepted");
                east.worldOrigin = west.worldOrigin + QPointF(west.cropRect.width(), 252);
                require(!findSeams(level, layout).isEmpty(), "48px overlap was rejected");
                east.worldOrigin.ry() += 0.01;
                require(findSeams(level, layout).isEmpty(), "overlap below 48px was accepted");
            }
        }
    }
}

void verifySeamAxes(QTextStream &out)
{
    LevelData fixture;
    const QSize size(100, 100);
    const Qt::Edges allEdges = Qt::LeftEdge | Qt::RightEdge | Qt::TopEdge | Qt::BottomEdge;
    for (Sheet sheet : playableSheets)
        fixture.papers[sheetIndex(sheet)] = {size, size, size, {}, allEdges};
    LevelLayout layout;
    const auto put = [&](Sheet sheet, QPointF origin) {
        layout[sheetIndex(sheet)] = {origin, QRectF(QPointF(), size)};
    };
    put(Sheet::West, {100, 100});
    put(Sheet::East, {200, 150});
    put(Sheet::North, {150, 0});
    put(Sheet::Hub, {0, 100});
    fixture.spawn = {44, 72};
    WorldSimulation world;
    world.start(fixture, layout);
    require(world.seams().size() == 3, "three simultaneous connections were not discovered");
    for (int tick = 0; tick < 11; ++tick)
        world.step(layout, {1, false});
    require(world.occupies(world.player(), Sheet::East) && !world.occupies(world.player(), Sheet::North),
            "a side crossing attributed the player to the orthogonal neighbor");
    world.step(layout, {0, true});
    for (int tick = 0; tick < 10; ++tick) {
        world.step(layout);
        require(world.player().body.top() >= 150, "side seam let the player jump outside its opening");
    }
    put(Sheet::East, {220, 150});
    auto events = world.step(layout);
    require(events.reset == ResetReason::None && events.seamRecovered && world.seams().size() == 2
            && world.window(Sheet::West).contains(world.player().body),
            "breaking one side connection did not recover the player while the others stayed open");

    fixture.spawn = {60, 32};
    fixture.pages[sheetIndex(Sheet::West)].platforms = {{0, 60, 100, 40}};
    world.start(fixture, layout);
    world.step(layout, {0, true});
    for (int tick = 0; tick < 5; ++tick)
        world.step(layout);
    require(world.occupies(world.player(), Sheet::North) && !world.occupies(world.player(), Sheet::Hub),
            "vertical jump did not straddle only the upper seam");
    put(Sheet::North, {220, 0});
    events = world.step(layout);
    require(events.reset == ResetReason::None && events.seamRecovered && world.seams().size() == 1
            && world.window(Sheet::West).contains(world.player().body),
            "breaking the vertical seam did not recover the player along Y");

    LevelData gate;
    gate.spawn = {40, 110};
    gate.papers[sheetIndex(Sheet::West)] = {{200, 200}, {200, 200}, {200, 200}, {}, {}};
    auto &page = gate.pages[sheetIndex(Sheet::West)];
    page.platforms = {{0, 138, 200, 62}};
    page.buttons = {{QStringLiteral("A"), {40, 130, 8, 8}}};
    page.gates = {{QStringLiteral("A"), {32, 110, 120, 16}}};
    layout = {};
    layout[sheetIndex(Sheet::West)] = {{0, 0}, {0, 0, 200, 200}};
    world.start(gate, layout);
    require(world.pressed("A"), "horizontal gate did not start open");
    for (int tick = 0; tick < 3; ++tick)
        events = world.step(layout, {1, false});
    require(events.reset == ResetReason::None && !world.pressed("A") && closeTo(world.player().body.bottom(), 110),
            "horizontal gate did not try the opposite vertical side when the preferred side was blocked");
    out << "PASS seams  simultaneous neighbors, orthogonal opening guard, pair-specific X/Y recovery and horizontal gate fallback"
        << Qt::endl;
}

void verifyControls(Run &run, QTextStream &out)
{
    for (int i = 1; i <= nativeStageCount; ++i) {
        run.stage(i);
        for (Sheet sheet : sheets) {
            auto &window = run.paper(sheet);
            const auto &size = run.world().level().paper(sheet);
            run.check(window.isVisible() == size.enabled(), "paper visibility does not match layout");
            if (!size.enabled())
                continue;
            constexpr std::array<QStringView, sheets.size()> titles{
                u"The World in Windows", u"The World in Windows · East", u"The World in Windows · North",
                u"The World in Windows · Hub", u"The World in Windows · Lens", u"The World in Windows · Trace"
            };
            run.check(window.windowTitle() == titles[sheetIndex(sheet)] && window.frameGeometry() == window.geometry()
                      && window.mask().isEmpty() && window.size() == size.initial, "native paper frame or title is wrong");
            assertHit(window, {44, 78});
            if (isOverlay(sheet)) {
                run.check(window.windowFlags().testFlag(Qt::WindowStaysOnTopHint)
                          && window.testAttribute(Qt::WA_TranslucentBackground), "Overlay is not translucent and topmost");
            }
        }
    }
    run.stage(5);
    run.drag(Sheet::West, {55, 3}, {0, 24});
    run.check(closeTo(run.world().paper(Sheet::West).cropRect.top(), 24),
              "Stage 05 top resize grip did not move the crop edge");
    run.stage(6);
    run.place(Sheet::East, {520, 210});
    run.place(Sheet::West, {40, 190});
    run.place(Sheet::North, {420, 40});
    auto eastState = run.game.requestedPaper(Sheet::East);
    eastState.worldOrigin = {368, 198};
    run.game.requestPaper(Sheet::East, eastState, true);
    run.step();
    run.check(run.world().window(Sheet::East).topLeft() == QPointF(360, 190)
              && run.world().seams().size() == 2, "East failed to snap independently on both axes");
    const auto corner = [&](CornerAction action) { return run.paper().widgetCornerButton(action).center().toPoint(); };
    for (int chapter = 1; chapter <= nativeStageCount; ++chapter) {
        run.stage(6);
        run.stage(chapter);
    }
    run.stage(1);
    const auto before = run.world().paper(Sheet::West);
    const auto initialCrate = run.crate();
    const auto initialPlayer = run.player();
    run.drag(Sheet::West, {64, 83}, {-32, 13});
    run.check(run.origin() == before.worldOrigin + QPointF(-32, 13)
              && run.world().paper(Sheet::West).cropRect == before.cropRect
              && run.crate() == initialCrate && run.player() == initialPlayer, "whole paper drag was not rigid");
    run.drag(Sheet::West, {477, 317}, {-20, -24});
    run.check(run.origin() == before.worldOrigin + QPointF(-32, 13)
              && run.world().paper(Sheet::West).cropRect.size() == QSizeF(460, 296),
              "bottom-right drag did not keep the world origin anchored");
    tap(run.paper(), Qt::Key_R);
    run.check(run.origin() == before.worldOrigin && run.world().paper(Sheet::West).cropRect == before.cropRect,
              "keyboard reset did not restore the layout");
    run.bottom(290);
    run.drag(Sheet::West, corner(CornerAction::Reset), {});
    run.check(run.world().paper(Sheet::West).cropRect == before.cropRect, "paper reset button did not restore layout");
    const bool mutedBefore = run.game.isMuted();
    tap(run.paper(), Qt::Key_M);
    run.check(run.game.isMuted() == !mutedBefore, "keyboard M did not toggle audio mute");
    tap(run.paper(), Qt::Key_M);
    run.check(run.game.isMuted() == mutedBefore, "keyboard M did not restore audio mute");
    const bool backdropBefore = run.game.isBackdropEnabled();
    run.drag(Sheet::West, corner(CornerAction::Backdrop), {});
    run.check(run.game.isBackdropEnabled() == !backdropBefore, "paper backdrop button did not toggle desk mat");
    tap(run.paper(), Qt::Key_B);
    run.check(run.game.isBackdropEnabled() == backdropBefore, "keyboard B did not restore desk mat");
    const auto dpr = run.paper().devicePixelRatioF();

    // Exercise the real application exit loop from the title and the paper.
    for (bool keyboard : {true, false}) {
        run.stage(1);
        const QPoint local = corner(CornerAction::Quit);
        if (keyboard) {
            tap(run.paper(), Qt::Key_Escape);
            clickPause(run.game, PauseAction::Title);
            assertTitle(run.game, AppScreen::TitleHome);
        } else {
            assertHit(run.paper(), local);
        }
        QTimer::singleShot(0, [&] {
            if (keyboard)
                tap(*QApplication::focusWidget(), Qt::Key_Escape);
            else
                click(run.paper(), local);
        });
        QTimer timeout;
        QObject::connect(&timeout, &QTimer::timeout, [] { QApplication::exit(99); });
        timeout.start(1000);
        require(QApplication::exec() == 0 && !run.paper().isVisible() && !run.game.titleWindow().isVisible(),
                "title Esc or paper close did not exit");
        run.game.start(false);
    }
    out << "PASS native  Win32 hit, frameless geometry, drag, crop, corner/keyboard controls, DPR " << dpr << Qt::endl;
}

void verifyCropLabels(Run &run, QTextStream &out)
{
    const std::array cropSizes{QSize(480, 320), QSize(480, 180), QSize(480, 212), QSize(398, 180)};
    for (const auto size : cropSizes) {
        run.stage(1);
        if (size.height() != 320)
            run.bottom(size.height());
        if (size.width() != 480)
            run.drag(Sheet::West, {477, 160}, {size.width() - 480, 0});
        const auto visible = run.world().paper(Sheet::West).cropRect;
        require(visible == QRectF(QPointF(), size), "crop did not reach the specified right and bottom edges");
        TextAudit device(size);
        QPainter painter(&device);
        Handwriting::Audit drawn(&painter);
        SketchPainter::paint(painter, Sheet::West, run.world().window(Sheet::West), run.world());
        painter.end();
        const QString scene = QStringLiteral("stage 1 at %1x%2").arg(size.width()).arg(size.height());
        const QStringList expected{QStringLiteral("×"), QStringLiteral("01")};
        assertPainted(device, drawn, expected, scene);
        for (const auto &record : drawn.records())
            require(visible.contains(record.inkBounds), scene + " clipped label " + record.text);
    }
    constexpr std::array actions{CornerAction::Reset, CornerAction::Backdrop, CornerAction::Quit};
    require(PaperWindow::cornerActions == actions, "expected Reset, Backdrop and Quit in that order");
    for (const int width : {480, 440, 398, 300, 220, 160}) {
        const QSizeF size(width, 180);
        constexpr int controlsWidth = 36;
        const int controlsLeft = width - 8 - controlsWidth;
        int x = controlsLeft;
        for (const auto action : actions) {
            require(PaperWindow::cornerButton(size, action) == QRectF(x, 7, 12, 18),
                    "corner control dimensions or spacing changed");
            x += 12;
        }
        require(SketchPainter::levelHeadingRect(size).right() <= controlsLeft - 10,
                "chapter heading needs room beside the corner controls");
    }
    out << "PASS crop labels  stage number and close mark stay on the paper, three corner controls keep their spacing"
        << Qt::endl;
}

void verifyPause(const Levels &levels, const QDir &directory, QTextStream &out)
{
    GameController game(levels);
    game.start();
    game.selectStage(5);
    auto &west = game.window(Sheet::West);
    auto &card = ControllerVerification::pauseCard(game);
    assertFocus(west);
    require(waitFor([&] { return game.world().time() > 2.0; }, 4000), "stage 6 did not finish its entry animation");
    const auto badge = west.pauseBadge().toAlignedRect();
    const auto badgeBefore = west.grab(badge).toImage();
    mouse(west, QEvent::MouseMove, west.mapToGlobal(badge.center()));
    require(west.cursor().shape() == Qt::PointingHandCursor && west.grab(badge).toImage() != badgeBefore,
            "stage badge did not highlight with a pointing cursor");
    click(west, badge.center());
    require(game.screen() == AppScreen::Playing && game.isPaused() && !game.physicsRunning()
                && card.isVisible() && west.geometry().contains(card.geometry()), "badge did not pause over West");
    assertFocus(card);

    const auto pausedTime = game.world().time();
    const auto player = game.world().player().body;
    FrameTiming frame;
    ControllerVerification::replay(game, 100'000'000, frame, {}, {});
    game.fixedStep();
    tap(card, Qt::Key_Space);
    require(!waitFor([&] { return game.world().time() != pausedTime; }, 90)
                && frame.steps == 0 && game.world().player().body == player,
            "physics advanced while the card was open");

    const auto music = card.buttonRect(PauseAction::Music).toAlignedRect();
    const auto plain = card.grab(music).toImage();
    mouse(card, QEvent::MouseMove, card.mapToGlobal(music.center()));
    const auto highlighted = card.grab(music).toImage();
    require(card.cursor().shape() == Qt::PointingHandCursor && highlighted != plain,
            "pause option hover did not highlight with a pointing cursor");
    const bool wasMuted = game.isMuted();
    clickPause(game, PauseAction::Music);
    require(game.isMuted() != wasMuted && card.grab(music).toImage() != highlighted,
            "music control did not toggle mute and repaint its status");
    clickPause(game, PauseAction::Music);
    require(game.isMuted() == wasMuted && game.world().time() == pausedTime,
            "music control did not restore mute or keep physics paused");

    for (bool muted : {false, true}) {
        const auto size = PauseCard::logicalSize();
        TextAudit device(size.toSize());
        QPainter painter(&device);
        Handwriting::Audit ink(&painter);
        SketchPainter::paintPauseCard(painter, size, {}, muted);
        painter.end();
        assertPainted(device, ink, {QStringLiteral("暂停"), QStringLiteral("Esc"), QStringLiteral("继续"),
                                   QStringLiteral("重来"), QStringLiteral("选关"), QStringLiteral("音乐开关"),
                                   muted ? QStringLiteral("关") : QStringLiteral("开"), QStringLiteral("返回标题")},
                      QStringLiteral("pause card"));
    }
    mouse(card, QEvent::MouseMove, card.mapToGlobal(card.buttonRect(PauseAction::Continue).center().toPoint()));
    QImage capture(captureSize, QImage::Format_ARGB32_Premultiplied);
    {
        QPainter painter(&capture);
        SketchPainter::paintDeskMat(painter, capture.rect());
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        const qreal scale = (capture.height() - 156.0) / west.height();
        painter.translate(QPointF(capture.width(), capture.height()) / 2 - QPointF(west.width(), west.height()) * scale / 2);
        painter.scale(scale, scale);
        painter.drawPixmap(QPoint(), west.grab());
        painter.drawPixmap(card.pos() - west.pos(), card.grab());
    }
    saveCapture(directory, "06_pause.png", capture);

    clickPause(game, PauseAction::Continue);
    require(!game.isPaused() && !card.isVisible() && game.physicsRunning() && game.world().time() == pausedTime,
            "Continue did not resume the same world");
    await([&] { return game.world().time() > pausedTime; }, "Continue did not restart physics");
    assertFocus(west);
    tap(west, Qt::Key_Escape);
    require(game.isPaused() && card.isVisible(), "Esc did not open the pause card");
    const auto escTime = game.world().time();
    tap(card, Qt::Key_Escape);
    require(!game.isPaused() && !card.isVisible() && game.physicsRunning(), "Esc did not close the pause card");
    await([&] { return game.world().time() > escTime; }, "Esc did not restart physics");

    auto smaller = game.requestedPaper(Sheet::West);
    smaller.cropRect.setSize(game.world().level().paper(Sheet::West).minimum);
    game.requestPaper(Sheet::West, smaller, false);
    auto lens = game.requestedPaper(Sheet::Lens);
    lens.worldOrigin = smaller.worldRect().center() - lens.cropRect.center();
    game.requestPaper(Sheet::Lens, lens, true);
    game.fixedStep();
    tap(west, Qt::Key_Escape);
    require(west.geometry().contains(card.geometry()) && card.geometry().top() > west.geometry().top() + badge.bottom(),
            "pause card did not fit below the controls of the smallest West crop");
    require(game.window(Sheet::Lens).geometry().contains(card.mapToGlobal(card.buttonRect(PauseAction::Restart).center().toPoint())),
            "test lens did not overlap the pause button");
    const auto generation = game.sceneGeneration();
    clickPause(game, PauseAction::Restart);
    require(!game.isPaused() && !card.isVisible() && game.world().level().number == 6 && game.physicsRunning()
                && game.sceneGeneration() == generation + 1 && game.world().time() == 0
                && game.world().paper(Sheet::West).cropRect.size() == game.world().level().paper(Sheet::West).initial,
            "Restart did not restore the current stage and resume play");

    tap(west, Qt::Key_Escape);
    clickPause(game, PauseAction::Chapters);
    assertTitle(game, AppScreen::TitleChapters);
    click(game.titleWindow(), game.titleWindow().buttonRect(1).center().toPoint());
    require(game.world().level().number == 2 && !game.isPaused(), "Chapters could not launch a different level");
    tap(west, Qt::Key_Escape);
    clickPause(game, PauseAction::Title);
    assertTitle(game, AppScreen::TitleHome);
    out << "PASS pause  badge/hover and Esc, frozen clock and manual step, Continue/Restart/Chapters/Music/Title,"
           " narrow crop, overlapping Lens, hand-lettered copy and live audio status" << Qt::endl;
}

void verifyTitle(const Levels &levels, const QDir &directory, QTextStream &out)
{
    for (const auto size : {workSize, QSize(1280, 720), QSize(2560, 1440)}) {
        const QRect area(QApplication::primaryScreen()->availableGeometry().topLeft(), size);
        GameController game(levels, area);
        game.start();
        assertTitle(game, AppScreen::TitleHome);
        const auto &title = game.titleWindow();
        const QSize expected(qRound(TitleWindow::logicalSize().width() * game.displayScale()),
                             qRound(TitleWindow::logicalSize().height() * game.displayScale()));
        require(title.size() == expected && title.frameGeometry() == title.geometry()
                && area.contains(title.geometry()) && qAbs(area.center().x() - title.geometry().center().x()) <= 1
                && qAbs(area.center().y() - title.geometry().center().y()) <= 1,
                "title is not a centered borderless scaled paper");
        if (size.width() >= 1280)
            require(game.displayScale() > 1.35, "larger desktop did not scale up window size");
    }

    GameController game(levels);
    game.start();
    auto &title = game.titleWindow();
    auto &west = game.window(Sheet::West);
    auto &east = game.window(Sheet::East);
    const qreal scale = game.displayScale();
    assertTitle(game, AppScreen::TitleHome);
    require(title.buttonText(0) == QStringLiteral("开始游戏"), "fresh title must offer Start");
    saveCapture(directory, newShotNames[0], SketchPainter::titleDesktop(captureSize, title));
    const QRect diorama(qRound(310 * scale), qRound(78 * scale), qRound(214 * scale), qRound(224 * scale));
    const auto pixels = [&] { return title.grab(diorama).toImage(); };
    const auto first = pixels();
    await([&] { return pixels() != first; }, "live diorama did not animate");
    const auto before = title.pos();
    // Clicking inside the diorama pokes the hero without dragging the title window!
    click(title, title.dioramaRect().center().toPoint());
    require(title.pokeCount() == 1 && title.pos() == before, "diorama poke failed or moved the title window");
    const QPoint grabLocal(qRound(275 * scale), qRound(351 * scale));
    const auto grab = title.mapToGlobal(grabLocal);
    const QPoint offset(27, 16);
    assertHit(title, grabLocal);
    mouse(title, QEvent::MouseButtonPress, grab);
    mouse(title, QEvent::MouseMove, grab + offset);
    mouse(title, QEvent::MouseButtonRelease, grab + offset);
    require(title.pos() == before + offset, "title paper could not be dragged");

    const auto titleClick = [&](int index) { click(title, title.buttonRect(index).center().toPoint()); };
    titleClick(1);
    assertTitle(game, AppScreen::TitleChapters);
    saveCapture(directory, newShotNames[1], SketchPainter::titleDesktop(captureSize, title));
    tap(*QApplication::focusWidget(), Qt::Key_Escape);
    assertTitle(game, AppScreen::TitleHome);
    tap(title, Qt::Key_Down);
    tap(title, Qt::Key_Return);
    assertTitle(game, AppScreen::TitleChapters);
    titleClick(title.buttonCount() - 1);
    assertTitle(game, AppScreen::TitleHome);
    tap(title, Qt::Key_Up);
    tap(title, Qt::Key_Up);
    tap(title, Qt::Key_Space);
    assertTitle(game, AppScreen::TitleChapters);
    titleClick(1);
    assertFocus(west);
    require(game.screen() == AppScreen::Playing && game.world().level().number == 2
            && !title.isVisible() && east.isVisible() && game.physicsRunning(), "chapter 2 did not open its two papers");

    const QPointF eastBefore = game.world().paper(Sheet::East).worldOrigin;
    const QPoint eastLocal(qRound(44 * scale), qRound(88 * scale));
    const QPoint eastGrab = east.mapToGlobal(eastLocal);
    const int dxSnap = -qRound(18 * scale);
    const int dy1 = qRound(40 * scale);
    const int dy2 = qRound(48 * scale);
    assertHit(east, eastLocal);
    mouse(east, QEvent::MouseButtonPress, eastGrab);
    mouse(east, QEvent::MouseMove, eastGrab + QPoint(dxSnap, dy1));
    game.fixedStep();
    require(qAbs(game.world().paper(Sheet::East).worldOrigin.y() - (eastBefore.y() + dy1 / scale)) < 0.05
            && !game.world().seams().isEmpty(),
            "test did not move and snap East");
    mouse(east, QEvent::MouseMove, eastGrab + QPoint(dxSnap, dy2));
    LevelLayout saved;
    for (const auto sheet : sheets)
        saved[sheetIndex(sheet)] = game.requestedPaper(sheet);
    const auto player = game.world().player();
    const qreal pausedTick = game.world().time();
    require(qAbs(saved[sheetIndex(Sheet::East)].worldOrigin.y() - (eastBefore.y() + dy2 / scale)) < 0.05,
            "test failed to queue the final drag position");
    key(west, Qt::Key_Right, true);
    key(west, Qt::Key_Space, true);
    tap(*QApplication::focusWidget(), Qt::Key_Escape);
    clickPause(game, PauseAction::Title);
    assertTitle(game, AppScreen::TitleHome);
    require(title.buttonText(0) == QStringLiteral("继续游戏"), "paused title must offer Continue");
    require(!game.fixedStep().completed && game.world().time() == pausedTick, "paused physics advanced");
    titleClick(0);
    require(game.world().time() == pausedTick && game.world().player().body == player.body,
            "Continue rebuilt or advanced the world");
    for (const auto sheet : sheets) {
        const auto &expected = saved[sheetIndex(sheet)];
        const auto &actual = game.requestedPaper(sheet);
        require(actual.cropRect == expected.cropRect && actual.worldOrigin == expected.worldOrigin,
                "Continue lost a requested paper layout");
        if (!expected.cropRect.isEmpty())
            require(game.window(sheet).geometry() == game.screenRect(expected.worldRect()),
                    "Continue lost a paper's actual window position");
    }
    mouse(east, QEvent::MouseMove, eastGrab + QPoint(15, 75));
    require(game.requestedPaper(Sheet::East).worldOrigin == saved[sheetIndex(Sheet::East)].worldOrigin,
            "the drag stayed active after returning home");
    await([&] { return game.world().time() > pausedTick; }, "Continue did not restart physics");
    assertFocus(west);
    require(game.world().player().body == player.body && !title.isVisible() && east.isVisible(),
            "Continue retained movement or jump input");
    require(game.world().paper(Sheet::East).worldOrigin == saved[sheetIndex(Sheet::East)].worldOrigin,
            "resumed physics did not apply the final drag position");

    tap(west, Qt::Key_Escape);
    clickPause(game, PauseAction::Title);
    assertTitle(game, AppScreen::TitleHome);
    titleClick(1);
    assertTitle(game, AppScreen::TitleChapters);
    titleClick(0);
    assertFocus(west);
    require(game.world().level().number == 1 && east.isVisible() && !title.isVisible(),
            "chapter 1 did not replace the paused session");
    for (int chapter = 0; chapter < stageCount; ++chapter) {
        tap(west, Qt::Key_Escape);
        clickPause(game, PauseAction::Chapters);
        assertTitle(game, AppScreen::TitleChapters);
        titleClick(chapter);
        require(game.world().level().number == chapter + 1 && !game.isStageTutorial(),
                "chapter card did not open the matching formal stage");
    }
    for (int chapter = 1; chapter <= stageCount; ++chapter) {
        tap(west, Qt::Key_0 + chapter);
        require(game.world().level().number == chapter && !game.isStageTutorial(),
                "number key did not open the matching formal stage");
    }
    tap(west, Qt::Key_Escape);
    clickPause(game, PauseAction::Chapters);
    tap(title, Qt::Key_Right);
    for (int row = 0; row < (stageCount - 1) / 2; ++row)
        tap(title, Qt::Key_Down);
    tap(title, Qt::Key_Return);
    require(game.world().level().number == stageCount && !game.isStageTutorial(),
            "keyboard grid navigation missed the last formal stage");
    out << "PASS title  focused default launch, 580x380 framing, drag, live animation, mouse and keyboard chapter"
           " navigation, Esc pause, stage 2 state/focus/clock resume and number keys 1-8" << Qt::endl;
}

void verifyCompletionNavigation(Levels levels, QTextStream &out)
{
    // Flags beside the spawn make both completion paths repeatable with a live timer.
    levels.stages[0].pages[sheetIndex(Sheet::West)].flag = QPointF(62, 288);
    levels.stages[0].pages[sheetIndex(Sheet::East)].flag.reset();
    auto &last = levels.stages.last();
    last.pages[sheetIndex(Sheet::West)].flag = last.spawn + QPointF(5, playerSize);
    last.pages[sheetIndex(Sheet::North)].flag.reset();
    GameController game(levels);
    game.start();
    auto &title = game.titleWindow();
    auto &west = game.window(Sheet::West);
    assertTitle(game, AppScreen::TitleHome);
    const auto choose = [&](int i) { click(title, title.buttonRect(i).center().toPoint()); };
    choose(0);
    require(game.world().level().number == 1 && game.physicsRunning(), "Start did not begin stage 1");
    game.fixedStep();
    require(game.world().completed(), "stage 1 flag fixture was not reached");
    tap(west, Qt::Key_Escape);
    clickPause(game, PauseAction::Title);
    assertTitle(game, AppScreen::TitleHome);
    for (int i = 0; i < 60; ++i)
        game.fixedStep();
    require(game.world().level().number == 1 && title.buttonText(0) == QStringLiteral("开始游戏"),
            "completion delay changed stages behind the title or exposed Continue");
    choose(1);
    assertTitle(game, AppScreen::TitleChapters);
    require(title.chapterFinished(0) && !title.chapterFinished(1), "paused completion did not mark the correct chapter");
    choose(1);
    require(game.world().level().number == 2, "could not start the next chapter after a completed pause");
    assertFocus(west);
    tap(west, Qt::Key_8);
    await([&] { return game.screen() == AppScreen::TitleHome; }, "Stage 8 did not return to the title after completion");
    assertTitle(game, AppScreen::TitleHome);
    require(game.world().level().number == stageCount && game.world().completed()
                && QApplication::activeModalWidget() == nullptr && title.buttonText(0) == QStringLiteral("开始游戏"),
            "Stage 8 did not reach a fresh home screen after its flag");

    tap(title, Qt::Key_Down);
    tap(title, Qt::Key_Return);
    assertTitle(game, AppScreen::TitleChapters);
    require(title.finishedCount() == 2 && title.chapterFinished(0) && title.chapterFinished(stageCount - 1),
            "The chapter page did not preserve the first and last completion stamps");
    tap(title, Qt::Key_Escape);
    assertTitle(game, AppScreen::TitleHome);
    tap(title, Qt::Key_Return);
    require(game.screen() == AppScreen::Playing && game.world().level().number == 1
                && !title.isVisible() && game.physicsRunning(), "Start did not restart from stage 1");
    assertFocus(west);
    out << "PASS completion  canceled page turn, stage 8 returns home, persistent chapter stamps and a fresh Start" << Qt::endl;
}

void verifyNotes(const Levels &levels, const QByteArray &json, const QString &applicationDirectory)
{
    const auto fallback = loadLevels(QDir(applicationDirectory).filePath(QStringLiteral("levels/windows_levels.json")));
    const auto stages = QJsonDocument::fromJson(json).object().value(QStringLiteral("stages")).toArray();
    require(fallback.stages.size() == stageCount && fallback.source == QStringLiteral(":/levels/windows_levels.json")
            && stages.size() == nativeStageCount, "embedded fallback did not load all levels");
    for (int i = 1; i < nativeStageCount; ++i) {
        const auto note = stages[i].toObject().value(QStringLiteral("note"));
        require(note.isString() && note.toString().isEmpty()
                && levels.stages[i].note.isEmpty() && fallback.stages[i].note.isEmpty(),
                QStringLiteral("chapter %1 has a nonempty hint").arg(i + 1));
    }
}

void verifyPaintedLabels(const Levels &levels, QTextStream &out)
{
    for (auto level : levels.stages.sliced(0, nativeStageCount)) {
        level.note = QStringLiteral("抬底");
        WorldSimulation world;
        world.start(level, placeLevel(level, workSize));
        for (const auto sheet : sheets) {
            const auto content = world.window(sheet);
            if (content.isEmpty())
                continue;
            TextAudit device(content.size().toSize());
            QPainter painter(&device);
            Handwriting::Audit ink(&painter);
            SketchPainter::paint(painter, sheet, content, world);
            painter.end();
            QStringList expected;
            if (!isLens(sheet) && sheet == Sheet::West) {
                expected << QStringLiteral("×")
                         << QStringLiteral("%1").arg(level.number, 2, 10, QLatin1Char('0'));
            }
            assertPainted(device, ink, expected, QStringLiteral("stage %1 sheet %2")
                          .arg(level.number).arg(sheetIndex(sheet)));
        }
    }

    const auto &level = levels.stages[2];
    WorldSimulation narrow;
    narrow.start(level, placeLevel(level, workSize));
    RenderCache hudAuditCache;
    QRectF content = narrow.window(Sheet::West);
    for (const int width : {160, 193, 194, 220, 300}) {
        content.setWidth(width);
        const auto reset = PaperWindow::cornerButton(content.size(), CornerAction::Reset);
        TextAudit device(content.size().toSize(), reset.adjusted(0.6, 0.6, -0.6, -0.6));
        QPainter painter(&device);
        Handwriting::Audit ink(&painter);
        SketchPainter::paint(painter, Sheet::West, content, narrow, {}, nullptr, {}, false, false, &hudAuditCache);
        painter.end();
        const QStringList expected{QStringLiteral("×"), QStringLiteral("03")};
        assertPainted(device, ink, expected, QStringLiteral("West width %1").arg(width));
        const auto heading = ink.records().last().inkBounds;
        require(SketchPainter::levelHeadingRect(content.size()).adjusted(-0.001, -0.001, 0.001, 0.001)
                    .contains(heading), "heading ink exceeds its area");
        require(heading.right() < reset.left(), "heading overlaps corner controls at narrow West width");
        require(PaperWindow::cornerButton(content.size(), CornerAction::Quit).contains(ink.records().first().inkBounds),
                "close mark exceeds its button at narrow West width");
        const auto &paths = device.paths();
        require(std::any_of(paths.cbegin(), paths.cend(), [](const QPainterPath &path) {
            const int count = path.elementCount();
            return count >= 7 && path.elementAt(1).isCurveTo() && path.elementAt(count - 3).isMoveTo()
                && path.elementAt(count - 2).isLineTo() && path.elementAt(count - 1).isLineTo();
        }), "reset loop and arrowhead must fit within the button at narrow West width");
    }
    out << "PASS painter  stage labels, reset arrow path, close mark and control spacing" << Qt::endl;
}

void verifyPaintedCover(const Levels &levels, QTextStream &out)
{
    GameController game(levels);
    auto &title = game.titleWindow();
    const QRectF logicalPaper(QPointF(), TitleWindow::logicalSize());
    for (const bool canResume : {false, true}) {
        title.setPage(false, canResume, {});
        TextAudit device(TitleWindow::logicalSize());
        QPainter painter(&device);
        Handwriting::Audit ink(&painter);
        SketchPainter::paintTitle(painter, title, 0);
        painter.end();
        assertPainted(device, ink, {"The World in", "Windows",
                      canResume ? QStringLiteral("继续游戏") : QStringLiteral("开始游戏"),
                      QStringLiteral("选择关卡"), QStringLiteral("退出"), QStringLiteral("♪")}, "cover");
        require(ink.records()[0].inkBounds.bottom() < ink.records()[1].inkBounds.top()
                && ink.records()[1].inkBounds.bottom() < title.logicalButtonRect(0).top(),
                "the two cover lines overlap or intersect navigation");
        require(title.buttonCount() == 3, "the cover must offer three buttons");
        for (int i = 0; i < title.buttonCount(); ++i) {
            const auto button = title.logicalButtonRect(i);
            const auto visual = title.highlightedButton() == i ? button.translated(4.0, 0.0) : button;
            require(logicalPaper.contains(visual) && visual.contains(ink.records()[i + 2].inkBounds)
                    && (i == 0 || !button.intersects(title.logicalButtonRect(i - 1))),
                    "cover buttons or lettering overlap or leave the paper");
        }
        require(title.logicalMuteButtonRect().contains(ink.records().last().inkBounds),
                "cover mute glyph left its button");
    }
    const QSet<int> tutorials{2, 5, 6, 7};
    const QSet<int> finished{0, 2, 5, 6, 7};
    title.setPage(true, false, finished);
    TextAudit device(TitleWindow::logicalSize());
    QPainter painter(&device);
    Handwriting::Audit ink(&painter);
    SketchPainter::paintTitle(painter, title, 0);
    painter.end();
    QStringList expected{QStringLiteral("关卡"), QStringLiteral("%1/%2").arg(finished.size()).arg(levels.stages.size()),
                         QStringLiteral("♪")};
    for (qsizetype i = 0; i < levels.stages.size(); ++i) {
        expected << QStringLiteral("%1").arg(i + 1, 2, 10, QLatin1Char('0'));
        if (tutorials.contains(i))
            expected << QStringLiteral("教学");
        if (finished.contains(i))
            expected << QStringLiteral("✓");
    }
    expected << QStringLiteral("← 返回");
    assertPainted(device, ink, expected, "chapters");
    qsizetype record = 3;
    for (int i = 0; i < title.buttonCount(); ++i) {
        const auto button = title.logicalButtonRect(i);
        require(logicalPaper.contains(button), "chapter target exceeds the title paper");
        for (int j = 0; j < i; ++j)
            require(!button.intersects(title.logicalButtonRect(j)), "chapter targets overlap");
        const auto number = ink.records()[record++].inkBounds;
        const auto tutorial = title.logicalTutorialButtonRect(i);
        require(button.contains(number) && tutorials.contains(i) == !tutorial.isEmpty(),
                "chapter lettering clips or tutorial target availability is incorrect");
        if (!tutorial.isEmpty()) {
            const QRectF thumbnail(button.left() + 10, button.center().y() - 21, 76, 42);
            require(button.contains(tutorial) && tutorial.left() > qMax(thumbnail.right(), number.right())
                    && tutorial.contains(ink.records()[record++].inkBounds),
                    "tutorial target or lettering overlaps the thumbnail or chapter number");
        }
        if (finished.contains(i)) {
            const auto stamp = ink.records()[record++].inkBounds;
            require(button.contains(stamp) && stamp.left() > (tutorial.isEmpty() ? number.right() : tutorial.right()),
                    "completion stamp overlaps chapter lettering or the tutorial target");
        }
    }
    out << "PASS cover  hand-lettered title, chapter cards, tutorial buttons and completion stamps" << Qt::endl;
}

void verifyRepertoire(const QDir &directory, QTextStream &out)
{
    const QString expected = QStringLiteral(
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789←→↑↓/·—…[]()×✓○⌂♪ "
        "开始游戏继续选择关卡退出手账教学程返回裁切世界竖井升降机折纸大楼悬顶之重终幕"
        "空格抬底刺放收边拨箱全部通再玩一次主页完结错尺倒影双四窗转盘拖动右合拼"
        "隙浮桥初印描图盖住实线样板松取已把迹到虚缺口成形未对准被挡走跳上体前往点可改时会替换原进入第置"
        "痕廊靠翻面按或针左内有物不清后先小人光源来音乐标题暂停");
    require(SketchPainter::supportsInterface() && Handwriting::repertoire() == expected
            && !Handwriting::isSupported(u"XYZ?") && !Handwriting::isSupported(u"\n"),
            "required characters, UI copy or missing-glyph rejection failed");
    const auto space = Handwriting::layout(u" ", 14);
    require(space.strokes.isEmpty() && space.inkBounds.isEmpty() && closeTo(space.advance, 14 * 0.42),
            "space rendered ink or did not advance 0.42 times the height");
    QSet<QChar> seen;
    for (const QChar glyph : expected) {
        require(!seen.contains(glyph), "duplicate character in glyph sheet");
        seen.insert(glyph);
        if (glyph == u' ')
            continue;
        const QString text(glyph);
        for (const qreal height : {14.0, 31.0}) {
            QImage image(80, 80, QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::transparent);
            QPainter painter(&image);
            painter.setRenderHint(QPainter::Antialiasing);
            Handwriting::Audit ink(&painter);
            const QRectF cell(13, 12, 48, 43);
            const auto run = Handwriting::fit(text, height, cell, Qt::AlignCenter);
            Handwriting::draw(painter, run, Qt::black);
            painter.end();
            const auto &records = ink.records();
            require(records.size() == 1 && records[0].strokeCount > 0 && records[0].inkBounds == run.inkBounds
                    && cell.contains(run.inkBounds), "invalid layout or character ink for " + text);
            int painted = 0;
            for (int y = 0; y < image.height(); ++y) {
                for (int x = 0; x < image.width(); ++x) {
                    if (qAlpha(image.pixel(x, y)) == 0)
                        continue;
                    ++painted;
                    require(run.inkBounds.adjusted(-1, -1, 1, 1).contains(QPointF(x + 0.5, y + 0.5)),
                            "raster pixels exceed the layout bounds for " + text);
                }
            }
            require(painted >= 2, "glyph did not rasterize at the requested height: " + text);
        }
    }
    const auto original = Handwriting::layout(u"抬底 A", 14);
    QTransform pose;
    pose.translate(42, 31);
    pose.rotate(-11);
    const auto mapped = Handwriting::layout(u"抬底 A", 14, pose);
    require(mapped.strokes.size() == original.strokes.size() && mapped.advance == original.advance,
            "layout transform changed advance or dropped paths");
    for (qsizetype i = 0; i < mapped.strokes.size(); ++i)
        require(mapped.strokes[i].ink == pose.map(original.strokes[i].ink), "deterministic transformed ink did not match");
    saveCapture(directory, newShotNames[2], SketchPainter::glyphSheet(captureSize));
    out << "PASS glyphs  " << seen.size() - 1 << " visible glyphs rasterized at 14px and 31px, space and transformed ink checked" << Qt::endl;
}

QStringList glyphWarnings;

void captureGlyphWarning(QtMsgType type, const QMessageLogContext &, const QString &message)
{
    if (type == QtWarningMsg)
        glyphWarnings.append(message);
}

void verifyGlyphFallback(const QDir &directory, QTextStream &out)
{
    QFile embedded(QStringLiteral(":/levels/windows_levels.json"));
    require(embedded.open(QIODevice::ReadOnly), "could not open embedded levels for glyph fallback");
    const auto shipped = QJsonDocument::fromJson(embedded.readAll()).object();
    QTemporaryDir fixture(directory.filePath("glyph-fixture-XXXXXX"));
    require(fixture.isValid() && QDir(fixture.path()).mkdir("levels"), "could not make a missing-glyph fixture");
    const auto external = fixture.filePath(QStringLiteral("levels/windows_levels.json"));
    const auto fixtureLevels = [&](const QJsonObject &data) {
        QFile file(external);
        const auto json = QJsonDocument(data).toJson();
        require(file.open(QIODevice::WriteOnly) && file.write(json) == json.size() && file.flush(),
                "could not write external missing-glyph fixture");
        file.close();
        glyphWarnings.clear();
        const auto handler = qInstallMessageHandler(captureGlyphWarning);
        const auto levels = loadLevels(fixture.path());
        qInstallMessageHandler(handler);
        return levels;
    };
    auto data = shipped;
    auto stages = data.value("stages").toArray();
    auto first = stages[0].toObject();
    first["title"] = QStringLiteral("手账 · Windows");
    stages[0] = first;
    data["stages"] = stages;
    require(fixtureLevels(data).source == external && glyphWarnings.isEmpty(),
            "an external file with supported custom text was rejected");
    first["title"] = QStringLiteral("手账?");
    stages[0] = first;
    data["stages"] = stages;
    auto fallback = fixtureLevels(data);
    require(fallback.source == QStringLiteral(":/levels/windows_levels.json") && fallback.stages.size() == stageCount
            && glyphWarnings.join(' ').contains("unsupported handwriting in chapter 1 title"),
            "unsupported external title did not warn and fall back");

    data = shipped;
    stages = data.value("stages").toArray();
    first = stages[0].toObject();
    auto pages = first.value("pages").toObject();
    auto west = pages.value("west").toObject();
    auto buttons = west.value("buttons").toArray();
    require(!buttons.isEmpty() && buttons[0].toObject().value("id").toString() == "A",
            "missing the stage 1 pressure-switch fixture");
    auto button = buttons[0].toObject();
    button["id"] = QStringLiteral("按?");
    buttons[0] = button;
    west["buttons"] = buttons;
    pages["west"] = west;
    first["pages"] = pages;
    stages[0] = first;
    data["stages"] = stages;
    fallback = fixtureLevels(data);
    require(fallback.source == QStringLiteral(":/levels/windows_levels.json") && fallback.stages.size() == stageCount
            && glyphWarnings.join(' ').contains("button ID : 按?"), "unsupported button ID did not warn and fall back");
    out << "PASS fallback  supported external text loaded; unsupported title and button ID warned and loaded eight embedded levels" << Qt::endl;
}

void verifyStepBatches(const Levels &levels, const QList<RecordedStep> &steps, QTextStream &out)
{
    GameController batch(levels, QRect(QApplication::primaryScreen()->availableGeometry().topLeft(), workSize));
    batch.start(false);
    quint64 generation = 0;
    qsizetype index = 0;
    int fullBatches = 0;
    while (index < steps.size()) {
        const auto &first = steps[index].input;
        if (first.generation != generation) {
            batch.selectStage(first.stage);
            generation = first.generation;
        }
        int count = 1;
        while (count < 3 && index + count < steps.size() && steps[index + count].input.generation == generation)
            ++count;
        const qsizetype end = index + count;
        FrameTiming timing;
        ControllerVerification::replay(batch, (count * 1'000'000'000LL + 59) / 60, timing,
            [&] { ControllerVerification::apply(batch, steps[index].input); },
            [&](const StepEvents &actual) {
                const auto &expected = steps[index++];
                const auto eventValues = [](const StepEvents &e) {
                    return std::tie(e.reset, e.jumped, e.landed, e.seamRecovered, e.transferred, e.buttonChanged, e.completed);
                };
                const auto bodyValues = [](const BodyState &body) {
                    return std::tie(body.body, body.owner, body.velocityY, body.motionX, body.gravityDir, body.onGround);
                };
                const QString label = QStringLiteral("batch route step %1 (stage %2)").arg(index).arg(first.stage + 1);
                require(eventValues(actual) == eventValues(expected.events), label + " events differ");
                const auto &world = batch.world();
                const auto &reference = expected.result;
                require(world.completed() == reference.completed() && world.time() == reference.time()
                        && world.facing() == reference.facing() && world.landing() == reference.landing()
                        && bodyValues(world.player()) == bodyValues(reference.player())
                        && world.crateCount() == reference.crateCount(), label + " player state differs");
                for (qsizetype i = 0; i < world.crateCount(); ++i)
                    require(bodyValues(world.crate(i)) == bodyValues(reference.crate(i)), label + " crate differs");
                for (const Sheet sheet : sheets) {
                    require(world.paper(sheet).worldOrigin == reference.paper(sheet).worldOrigin
                            && world.paper(sheet).cropRect == reference.paper(sheet).cropRect, label + " crop differs");
                    if (!isOverlay(sheet)) {
                        for (const auto &button : world.level().page(sheet).buttons)
                            require(world.pressed(button.id) == reference.pressed(button.id), label + " button differs");
                        for (const auto &receiver : world.level().page(sheet).receivers)
                            require(world.pressed(receiver.id) == reference.pressed(receiver.id), label + " receiver differs");
                    }
                }
                require(world.laserSegments().size() == reference.laserSegments().size(), label + " laser count differs");
                const auto beamValues = [](const LaserSegment &beam) {
                    return std::tie(beam.sheet, beam.start, beam.end, beam.lethal, beam.hitReceiver);
                };
                for (qsizetype i = 0; i < world.laserSegments().size(); ++i)
                    require(beamValues(world.laserSegments()[i]) == beamValues(reference.laserSegments()[i]),
                            label + " laser segment differs");
                require(world.seams().size() == reference.seams().size(), label + " seam count differs");
                for (qsizetype i = 0; i < world.seams().size(); ++i) {
                    const auto &a = world.seams()[i];
                    const auto &b = reference.seams()[i];
                    require(a.sameConnection(b) && a.axis == b.axis && a.start == b.start && a.end == b.end,
                            label + " seam differs");
                }
            });
        require(index == end && timing.steps == count && timing.commits == 1,
                "batch must publish exactly once after its physics steps");
        fullBatches += count == 3;
        for (const auto sheet : sheets)
            if (!batch.world().paper(sheet).cropRect.isEmpty())
                require(batch.window(sheet).geometry() == batch.screenRect(batch.world().window(sheet)),
                        "batch must publish final geometry synchronously");
    }
    require(fullBatches > 0, "no 50 ms input batches were exercised");
    out << "PASS fixed step  " << steps.size() << " route steps matched, " << fullBatches
        << " 50 ms batches each ran three steps and one layout commit" << Qt::endl;
}

void assertPixels(const QImage &reference, const QImage &candidate, const QString &label)
{
    if (reference == candidate)
        return;
    QRect difference;
    qsizetype pixels = 0;
    int maxDelta = 0;
    for (int y = 0; y < reference.height(); ++y) {
        const auto *a = reinterpret_cast<const QRgb *>(reference.constScanLine(y));
        const auto *b = reinterpret_cast<const QRgb *>(candidate.constScanLine(y));
        for (int x = 0; x < reference.width(); ++x) {
            if (a[x] == b[x])
                continue;
            difference |= QRect(x, y, 1, 1);
            ++pixels;
            maxDelta = qMax(maxDelta, std::max({qAbs(qRed(a[x]) - qRed(b[x])), qAbs(qGreen(a[x]) - qGreen(b[x])),
                                               qAbs(qBlue(a[x]) - qBlue(b[x])), qAbs(qAlpha(a[x]) - qAlpha(b[x]))}));
        }
    }
    require(false, QStringLiteral("%1 differs at %2 pixels, physical bounds (%3,%4 %5x%6), max channel delta %7")
            .arg(label).arg(pixels).arg(difference.x()).arg(difference.y()).arg(difference.width())
            .arg(difference.height()).arg(maxDelta));
}

void verifyRasterCache(const Levels &levels, QTextStream &out)
{
    GameController game(levels);
    game.start(false);
    RenderCache cache;
    const auto crop = [&](Sheet sheet, Qt::Edge edge, qreal coordinate) {
        auto state = game.requestedPaper(sheet);
        const QPointF delta = edge == Qt::RightEdge ? QPointF(coordinate - state.cropRect.right(), 0)
                            : edge == Qt::LeftEdge ? QPointF(coordinate - state.cropRect.left(), 0)
                            : QPointF(0, coordinate - (edge == Qt::TopEdge ? state.cropRect.top() : state.cropRect.bottom()));
        state.cropRect = resizeCrop(state.cropRect, game.world().level().paper(sheet), edge, delta);
        game.requestPaper(sheet, state, false);
    };
    for (const int stage : {1, 2, 3, 4, 6}) {
        game.selectStage(stage - 1);
        ControllerVerification::playStageEffects(game);
        std::array<QImage, sheets.size()> previous;
        std::array<PaperPaintState, sheets.size()> paintState;
        std::array<QRectF, sheets.size()> previousCrop;
        for (int frame = 0; frame < 32; ++frame) {
            if (stage == 1 && frame == 5) crop(Sheet::West, Qt::BottomEdge, 180);
            if (stage == 1 && frame == 8) crop(Sheet::West, Qt::BottomEdge, 212);
            if (stage == 1 && frame == 12) crop(Sheet::West, Qt::RightEdge, 398);
            if (stage == 1 && frame == 13) crop(Sheet::West, Qt::BottomEdge, 180);
            if (stage == 1 && frame == 18) {
                auto west = game.requestedPaper(Sheet::West);
                west.cropRect.translate(3, 4);
                game.requestPaper(Sheet::West, west, false);
            }
            if (stage == 2 && frame == 10) {
                auto east = game.requestedPaper(Sheet::East);
                east.worldOrigin += QPointF(-34, 25);
                game.requestPaper(Sheet::East, east, true);
            }
            if (stage == 3 && frame == 8) crop(Sheet::Lens, Qt::RightEdge, 88);
            if (stage == 3 && frame == 12) crop(Sheet::Lens, Qt::RightEdge, 210);
            if (stage == 4 && frame == 10) crop(Sheet::West, Qt::LeftEdge, 119);
            if (stage == 6 && frame == 5) crop(Sheet::West, Qt::RightEdge, 240);
            if (stage == 6 && frame == 6) crop(Sheet::West, Qt::BottomEdge, 150);
            if (stage == 6 && frame == 9) crop(Sheet::East, Qt::BottomEdge, 150);
            if (stage == 6 && (frame == 11 || frame == 26)) {
                auto east = game.requestedPaper(Sheet::East);
                east.worldOrigin = game.world().window(Sheet::West).topRight() + QPointF(frame == 11 ? 0 : 30, 0);
                game.requestPaper(Sheet::East, east, false);
            }
            if (stage == 6 && frame == 12) crop(Sheet::Lens, Qt::RightEdge, 220);
            if (stage == 6 && frame == 13) {
                auto lens = game.requestedPaper(Sheet::Lens);
                lens.worldOrigin = game.world().window(Sheet::East).topLeft() + QPointF(155, -65);
                game.requestPaper(Sheet::Lens, lens, false);
            }
            if (frame == 3) game.keyChanged(Qt::Key_Right, true, false);
            if (frame == 7) game.keyChanged(Qt::Key_Space, true, false);
            if (frame == 24) game.keyChanged(Qt::Key_Right, false, false);
            game.fixedStep();
            const auto &world = game.world();
            const qreal dpr = frame < 27 ? 2 : 1.5;
            for (const Sheet sheet : sheets) {
                const auto content = world.window(sheet);
                if (content.isEmpty())
                    continue;
                const auto dip = game.screenRect(content).size();
                const QSize size = dip * dpr;
                const QPointF phase = frame < 28 ? QPointF() : QPointF(0.25, 0.25);
                const auto transform = QTransform(dip.width() / content.width(), 0, 0, dip.height() / content.height(),
                                                  phase.x(), phase.y());
                const auto render = [&](QImage &image, RenderCache *renderCache, const QRegion &dirty, bool isolated = true) {
                    QPainter painter(&image);
                    if (dirty != QRegion(QRect(QPoint(), dip)))
                        painter.setClipRegion(dirty);
                    if (isOverlay(sheet) && !isolated) {
                        painter.setCompositionMode(QPainter::CompositionMode_Source);
                        painter.fillRect(QRect(QPoint(), dip), Qt::transparent);
                        painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
                    }
                    painter.setWorldTransform(transform);
                    SketchPainter::paint(painter, sheet, content, world, {}, &game.vfx(), {}, false, false,
                                         renderCache, game.displayScale(), renderCache ? dirty : QRegion(),
                                         isOverlay(sheet) && isolated);
                };
                const auto fresh = [&] {
                    QImage image(size, QImage::Format_ARGB32_Premultiplied);
                    image.setDevicePixelRatio(dpr);
                    image.fill(Qt::transparent);
                    return image;
                };
                const QRegion full(QRect(QPoint(), dip));
                const QString label = QStringLiteral("stage %1 sheet %2 frame %3 at DPR %4")
                    .arg(stage).arg(sheetIndex(sheet)).arg(frame).arg(dpr);
                auto whole = fresh();
                render(whole, &cache, full);
                // Full-page hatching and the four-frame assets are the new rendering contract.
                // A fresh cache must reproduce the warmed renderer at the same coordinates.
                if (isOverlay(sheet) || frame == 0 || frame == 13 || frame == 18 || frame == 29) {
                    auto cold = fresh();
                    RenderCache freshCache;
                    render(cold, &freshCache, full);
                    assertPixels(cold, whole, label + " cold cache");
                }
                if (isOverlay(sheet) && (frame == 8 || frame == 12 || frame == 29)) {
                    auto overlay = fresh();
                    render(overlay, &cache, full, false);
                    assertPixels(overlay, whole, label + " Lens compositing on transparent pixels");
                }
                const auto index = sheetIndex(sheet);
                const auto ink = SketchPainter::animatedPaper(transform, sheet, content, world, game.vfx(), paintState[index]);
                if (frame < 27 && frame && previous[index].size() == size
                    && previousCrop[index] == world.paper(sheet).cropRect) {
                    if (!(ink & full).isEmpty())
                        render(previous[index], &cache, ink & full);
                    assertPixels(whole, previous[index], label + " dirty paint");
                }
                previous[index] = whole;
                previousCrop[index] = world.paper(sheet).cropRect;
            }
        }
    }
    game.showHome();
    for (int page = 0; page < 2; ++page) {
        if (page == 1)
            game.showChapters();
        auto &title = game.titleWindow();
        for (const qreal time : {0.0, 0.8, 2.5}) {
            const auto render = [&](RenderCache *renderCache) {
                QImage image(title.size() * 2, QImage::Format_ARGB32_Premultiplied);
                image.setDevicePixelRatio(2);
                image.fill(Qt::transparent);
                QPainter painter(&image);
                painter.scale(qreal(title.width()) / TitleWindow::logicalSize().width(),
                              qreal(title.height()) / TitleWindow::logicalSize().height());
                SketchPainter::paintTitle(painter, title, time, renderCache);
                return image;
            };
            assertPixels(render(nullptr), render(&cache), page ? "Chapters cache" : "Title cache");
            tap(title, Qt::Key_Down);
        }
    }
    require(cache.stats().hits > 0 && cache.stats().misses > 0 && cache.stats().peakBytes <= 64 * 1024 * 1024,
            "pixel verification did not exercise the bounded cache");
    const QRect matBounds(QPoint(), QApplication::primaryScreen()->availableGeometry().size());
    const auto paintMat = [&](QImage &image, const QList<QRect> &shadows, const QRegion &dirty, bool cached) {
        QPainter painter(&image);
        painter.setClipRegion(dirty);
        const auto base = [&](QPainter &raster) { SketchPainter::paintDeskMat(raster, matBounds); };
        if (cached)
            cache.paint(painter, matBounds, {RenderLayer::Mat, 0, Sheet::West, {}, 0, 0}, base);
        else
            base(painter);
        BackdropWindow::paintShadows(painter, shadows, dirty);
    };
    auto freshMat = QImage(matBounds.size() * 2, QImage::Format_ARGB32_Premultiplied);
    freshMat.setDevicePixelRatio(2);
    freshMat.fill(Qt::transparent);
    auto partial = freshMat;
    QList<QRect> previousShadows;
    paintMat(partial, {}, matBounds, true);
    for (const QList<QRect> &shadows : {QList<QRect>{{180, 126, 540, 300}, {666, 380, 360, 190}},
                                      QList<QRect>{{302, 187, 540, 300}, {666, 380, 360, 190}},
                                      QList<QRect>{{666, 380, 360, 190}}, QList<QRect>{}}) {
        auto reference = freshMat;
        paintMat(reference, shadows, matBounds, false);
        const QRegion dirty = BackdropWindow::shadowDamage(previousShadows, shadows);
        paintMat(partial, shadows, dirty, true);
        assertPixels(reference, partial, "Desk Mat moved, overlapping and removed shadows");
        require(BackdropWindow::shadowDamage(shadows, shadows).isEmpty(), "unchanged Mat damaged its backing store");
        previousShadows = shadows;
    }
    out << "PASS raster cache  cold/hot/full/dirty pixels, fractional phase and DPR, transparent Lens, title pages and Mat shadows" << Qt::endl;
}

void verifyExternalBgm(const Levels &levels, QTextStream &out)
{
#ifdef Q_OS_WIN
    QTemporaryDir fixture;
    require(fixture.isValid() && QDir(fixture.path()).mkdir("audio"), "could not create temporary BGM fixture");
    QFile wave(fixture.filePath("audio/bgm.wav"));
    require(wave.open(QIODevice::WriteOnly), "could not write BGM fixture");
    constexpr quint32 sampleRate = 44100;
    constexpr quint32 samples = sampleRate / 4;
    QDataStream pcm(&wave);
    pcm.setByteOrder(QDataStream::LittleEndian);
    pcm.writeRawData("RIFF", 4);
    pcm << quint32(36 + samples * 2);
    pcm.writeRawData("WAVEfmt ", 8);
    pcm << quint32(16) << quint16(1) << quint16(1) << sampleRate << quint32(sampleRate * 2)
        << quint16(2) << quint16(16);
    pcm.writeRawData("data", 4);
    pcm << quint32(samples * 2);
    for (quint32 i = 0; i < samples; ++i)
        pcm << qint16(180 * qSin(i * (2 * M_PI * 240 / sampleRate)));
    require(pcm.status() == QDataStream::Ok, "could not write PCM samples");
    wave.close();
    GameController game(levels);
    game.start(false);
    auto &sound = ControllerVerification::sound(game);
    const auto mode = [&] { return ControllerVerification::bgmMode(sound); };
    sound.enableAudio(fixture.path());
    require(waitFor([&] { return sound.hasExternalBgm(); }, 5000),
            "external WAV was not loaded by the runtime audio backend");
    require(waitFor([&] { return mode() == "playing"; }), "external WAV did not start: " + mode());
    QElapsedTimer elapsed;
    elapsed.start();
    require(waitFor([&] { return elapsed.elapsed() >= 650; }) && mode() == "playing",
            "external WAV stopped after its 250 ms duration");
    tap(game.window(Sheet::West), Qt::Key_M);
    require(game.isMuted() && waitFor([&] { return mode() == "paused" || mode() == "stopped"; }),
            "M did not pause external BGM: " + mode());
    tap(game.window(Sheet::West), Qt::Key_M);
    require(!game.isMuted() && waitFor([&] { return mode() == "playing"; }),
            "M did not resume external BGM: " + mode());
    out << "PASS external BGM  temporary 250 ms WAV loads, repeats and pauses/resumes via M" << Qt::endl;
#else
    Q_UNUSED(levels);
    Q_UNUSED(out);
    require(false, "external BGM verification requires the Windows audio backend");
#endif
}

qint64 processCpuNanos()
{
#ifdef Q_OS_WIN
    FILETIME created{}, exited{}, kernel{}, user{};
    if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) {
        const auto nanos = [](FILETIME time) { return ((qint64(time.dwHighDateTime) << 32) + time.dwLowDateTime) * 100; };
        return nanos(kernel) + nanos(user);
    }
#endif
    return -1;
}

struct PerfScenario {
    const char *name;
    int stage;
    bool interactive;
};

qreal sweep(int frame, int halfPeriod)
{
    const int phase = frame % (halfPeriod * 2);
    return qreal(qMin(phase, halfPeriod * 2 - phase)) / halfPeriod;
}

void renderWorkload(GameController &game, const PerfScenario &scene, int frame, const LevelLayout &initial)
{
    if (scene.stage == 0) {
        if (frame == 0) {
            auto &title = game.titleWindow();
            mouse(title, QEvent::MouseButtonPress, title.mapToGlobal(QPoint(35, 38)));
        }
        auto &title = game.titleWindow();
        auto base = QApplication::primaryScreen()->availableGeometry().topLeft();
        mouse(title, QEvent::MouseMove, base + QPoint(105 + qRound(sweep(frame, 97) * 270),
                                                     95 + qRound(sweep(frame, 133) * 100)));
        return;
    }
    if (scene.stage < 0) {
        auto &title = game.titleWindow();
        const int current = title.highlightedButton();
        const int next = frame % 2 || current == title.buttonCount() - 1
            ? Qt::Key_Down : (current % 2 ? Qt::Key_Left : Qt::Key_Right);
        tap(title, next);
        return;
    }
    const auto move = [&](Sheet sheet, const QPointF &pos) {
        auto target = game.requestedPaper(sheet);
        target.worldOrigin = pos - target.cropRect.topLeft();
        game.requestPaper(sheet, target, true);
    };
    const auto resize = [&](Sheet sheet, qreal w, qreal h) {
        auto target = game.requestedPaper(sheet);
        target.cropRect.setSize(QSizeF(w, h));
        game.requestPaper(sheet, target, false);
    };
    if (scene.stage == 1) {
        if (frame % 100 == 0) {
            tap(game.window(Sheet::West), Qt::Key_Space);
            const bool right = (frame / 100) % 2 == 0;
            key(game.window(Sheet::West), right ? Qt::Key_Left : Qt::Key_Right, false);
            key(game.window(Sheet::West), right ? Qt::Key_Right : Qt::Key_Left, true);
        }
        if (scene.interactive) {
            constexpr std::array<QSize, 5> sizes{{{480, 320}, {480, 180}, {480, 212}, {398, 180}, {480, 320}}};
            const int leg = frame / 45 % 4;
            const qreal t = qreal(frame % 45) / 45;
            resize(Sheet::West, qRound(sizes[leg].width() * (1 - t) + sizes[leg + 1].width() * t),
                   qRound(sizes[leg].height() * (1 - t) + sizes[leg + 1].height() * t));
        }
    } else if (scene.stage == 2 && scene.interactive) {
        move(Sheet::West, initial[sheetIndex(Sheet::West)].worldRect().topLeft() + QPointF(0, qRound(sweep(frame, 61) * 30)));
        const auto west = game.requestedPaper(Sheet::West).worldRect();
        move(Sheet::East, {west.right() + qRound(sweep(frame, 89) * 26),
                           west.top() + qRound(sweep(frame, 79) * 120)});
    } else if (scene.stage == 3 && scene.interactive) {
        resize(Sheet::Lens, 88 + qRound(sweep(frame, 60) * 122), initial[sheetIndex(Sheet::Lens)].cropRect.height());
    } else if (scene.stage == 6 && scene.interactive) {
        resize(Sheet::East, 300, 150 + qRound(sweep(frame, 50) * 80));
        resize(Sheet::Lens, 110 + qRound(sweep(frame, 60) * 110), 220);
    }
}

struct PerfResult {
    QList<FrameTiming> frames;
    qreal cpuRatio = 0;
    RenderCache::Stats warmCache;
    RenderCache::Stats cache;
};

PerfResult measureNativeFrames(const Levels &levels, const PerfScenario &scene, bool reference)
{
    constexpr int warm = 120;
    constexpr int sampled = 600;
    GameController game(levels);
    if (reference)
        ControllerVerification::useReference(game);
    else
        game.renderCache()->profile = true;
    game.start(false);
    ControllerVerification::enableClock(game);
    if (scene.stage > 0) {
        game.selectStage(scene.stage - 1);
        assertFocus(game.window(Sheet::West));
    } else {
        game.showHome();
        tap(game.titleWindow(), Qt::Key_B);
        if (scene.stage < 0)
            game.showChapters();
        assertFocus(game.titleWindow());
    }
    const LevelLayout initial = game.world().layout();
    PerfResult result;
    result.frames.reserve(sampled);
    FrameTiming frame;
    QElapsedTimer elapsed;
    QEventLoop loop;
    QTimer chapterClock;
    chapterClock.setSingleShot(true);
    chapterClock.setTimerType(Qt::PreciseTimer);
    int index = -1;
    qint64 wallStart = 0;
    qint64 cpuStart = 0;
    auto tick = [&] {
        if (index >= warm)
            result.frames.append(frame);
        if (++index == warm) {
            wallStart = elapsed.nsecsElapsed();
            cpuStart = processCpuNanos();
            result.warmCache = ControllerVerification::cacheStats(game);
        }
        if (index == warm + sampled) {
            const auto cpu = processCpuNanos();
            result.cpuRatio = qreal(cpu - cpuStart) / (elapsed.nsecsElapsed() - wallStart);
            loop.quit();
            return;
        }
        frame = {};
        renderWorkload(game, scene, index, initial);
    };
    ControllerVerification::setFrameHook(game, &frame, tick);
    QObject::connect(&chapterClock, &QTimer::timeout, &loop, [&] {
        tick();
        if (index < warm + sampled)
            chapterClock.start(int(qMax<qint64>(0, ((index + 2) * 1000 + 59) / 60 - elapsed.elapsed())));
    });
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    elapsed.start();
    if (scene.stage < 0)
        chapterClock.start(17);
    timeout.start(110'000);
    loop.exec();
    ControllerVerification::setFrameHook(game, nullptr);
    ControllerVerification::stopClock(game);
    require(result.frames.size() == sampled,
            QStringLiteral("%1 %2 stopped at frame %3 of 720 after %4 ms (world time %5)")
            .arg(reference ? "reference" : "optimized", QLatin1String(scene.name)).arg(index)
            .arg(elapsed.elapsed()).arg(game.world().time()));
    result.cache = ControllerVerification::cacheStats(game);
    return result;
}

qint64 percentile(QList<qint64> values, qreal fraction)
{
    if (values.isEmpty())
        return 0;
    std::sort(values.begin(), values.end());
    return values[qCeil(values.size() * fraction) - 1];
}

bool logPerf(const PerfScenario &scene, const PerfResult &result, bool reference, QTextStream &out)
{
    constexpr int firstPaint = int(FrameWork::West);
    QList<qint64> paint;
    QList<qint64> lensPaint;
    QList<qint64> intervals;
    std::array<qint64, int(FrameWork::Count)> totals{};
    qint64 lastFrame = 0;
    for (const auto &frame : result.frames) {
        if (frame.paints) {
            paint.append(std::accumulate(frame.nanos.begin() + firstPaint, frame.nanos.end(), qint64(0)));
            if (lastFrame)
                intervals.append(frame.firstPaint - lastFrame);
            lastFrame = frame.firstPaint;
        }
        if (frame.nanos[int(FrameWork::Lens)] > 0)
            lensPaint.append(frame.nanos[int(FrameWork::Lens)]);
        for (size_t i = 0; i < totals.size(); ++i)
            totals[i] += frame.nanos[i];
    }
    const auto p95 = percentile(paint, 0.95);
    const auto p99 = percentile(paint, 0.99);
    const qreal hz = 1e9 * intervals.size() / qMax<qint64>(1, std::accumulate(intervals.begin(), intervals.end(), qint64(0)));
    const auto interval99 = percentile(intervals, 0.99);
    const auto maxGap = intervals.isEmpty() ? 0 : *std::max_element(intervals.begin(), intervals.end());
    out << (reference ? "REF " : "PERF ") << scene.name << " paint frames=" << paint.size()
        << " P95=" << p95 / 1e6 << "ms P99=" << p99 / 1e6 << "ms"
        << " Hz=" << hz << " interval P99=" << interval99 / 1e6 << "ms max=" << maxGap / 1e6
        << "ms CPU/wall=" << result.cpuRatio << " cache hits=" << result.cache.hits
        << " misses=" << result.cache.misses << " peak=" << result.cache.peakBytes
        << " bytes miss-total=" << result.cache.missNanos / 1e6 << "ms"
        << " avg ms [physics/layout/W/E/N/Hub/Lens/title/mat]";
    for (auto total : totals)
        out << ' ' << total / (1e6 * result.frames.size());
    out << " hot miss ms/count [grain/terrain/outline/spike/crate/button/gate/flag/HUD/title/mat/lens]";
    for (int i = 0; i < int(RenderLayer::Count); ++i)
        out << ' ' << (result.cache.layerMissNanos[i] - result.warmCache.layerMissNanos[i]) / 1e6
            << '/' << result.cache.layerMisses[i] - result.warmCache.layerMisses[i];
    out << " total ms [paper/hatching/objects/HUD]";
    for (const auto elapsed : result.cache.paperWorkNanos)
        out << ' ' << elapsed / 1e6;
    const qint64 lens95 = percentile(lensPaint, 0.95);
    if (!lensPaint.isEmpty())
        out << " Lens P95=" << lens95 / 1e6 << "ms";
    out << Qt::endl;
    const auto misses = [&](RenderLayer layer) {
        return result.cache.layerMisses[int(layer)] - result.warmCache.layerMisses[int(layer)];
    };
    return p95 <= 8'000'000 && p99 <= 12'000'000 && hz >= 59 && hz <= 61
        && interval99 <= 20'000'000 && maxGap <= 33'300'000
        && result.cache.peakBytes <= 64 * 1024 * 1024
        && (scene.stage != 1 || !scene.interactive || (misses(RenderLayer::Grain) == 0 && misses(RenderLayer::Terrain) == 0))
        && (scene.stage != 3 || !scene.interactive || (!lensPaint.isEmpty() && lens95 < 2'000'000));
}

void verifyRenderPerf(const Levels &levels, QTextStream &out)
{
    const auto screen = QApplication::primaryScreen();
    require(QApplication::platformName() == "windows" && screen->availableGeometry().size() == QSize(1280, 752)
            && screen->devicePixelRatio() == 2 && qAbs(screen->refreshRate() - 60) <= 0.5,
            "performance sign-off requires a visible qwindows desktop at 1280x752, DPR 2, 60 Hz");
    QSettings bios(QStringLiteral("HKEY_LOCAL_MACHINE\\HARDWARE\\DESCRIPTION\\System\\BIOS"), QSettings::NativeFormat);
    QProcess power;
    power.start(QStringLiteral("powercfg.exe"), {QStringLiteral("/getactivescheme")});
    power.waitForFinished(1500);
    out << "PERF machine " << bios.value("SystemManufacturer").toString() << ' '
        << bios.value("SystemProductName").toString() << ", " << screen->refreshRate() << " Hz, "
        << QString::fromLocal8Bit(power.readAllStandardOutput()).trimmed() << Qt::endl;

    qint64 firstMat = 0;
    {
        QElapsedTimer cold;
        cold.start();
        GameController game(levels);
        FrameTiming frame;
        ControllerVerification::setFrameHook(game, &frame);
        game.start();
        require(game.virtualWorkSize() == QSize(880, 517) && game.titleWindow().size() == QSize(844, 553),
                "sign-off desktop mapping or cover raster size changed");
        require(waitFor([&] { return frame.paints > 0; }), "cold title did not paint");
        out << "PERF cold launch " << cold.nsecsElapsed() / 1e6 << "ms" << Qt::endl;
        auto &title = game.titleWindow();
        frame = {};
        cold.restart();
        tap(title, Qt::Key_B);
        QApplication::sendPostedEvents(nullptr, QEvent::UpdateRequest);
        QApplication::processEvents();
        firstMat = cold.nsecsElapsed();
        require(frame.nanos[int(FrameWork::Mat)] > 0, "first B did not paint the Mat");
        assertFocus(title);
        out << "PERF first B switch+paint " << firstMat / 1e6 << "ms, Mat "
            << frame.nanos[int(FrameWork::Mat)] / 1e6 << "ms" << Qt::endl;
        tap(title, Qt::Key_B);
        require(!ControllerVerification::mat(game).isVisible(), "second B did not hide the Mat");
        tap(title, Qt::Key_B);
        require(ControllerVerification::mat(game).isVisible(), "third B did not re-open the Mat");
        frame = {};
        cold.restart();
        game.showChapters();
        require(waitFor([&] { return frame.nanos[int(FrameWork::Title)] > 0; }), "first Chapters did not paint");
        out << "PERF first chapter cards " << cold.nsecsElapsed() / 1e6 << "ms, title "
            << frame.nanos[int(FrameWork::Title)] / 1e6 << "ms" << Qt::endl;
        QApplication::processEvents();
        frame = {};
        QEventLoop idle;
        QTimer::singleShot(2000, &idle, &QEventLoop::quit);
        idle.exec();
        require(frame.paints == 0, QStringLiteral("Chapters or unchanged Mat repainted %1 times during idle").arg(frame.paints));
        out << "PERF idle two seconds: Chapters=0 Mat=0" << Qt::endl;
        ControllerVerification::setFrameHook(game, nullptr);
    }
    constexpr std::array scenes{
        PerfScenario{"01 run+jump", 1, false}, PerfScenario{"01 continuous crop", 1, true},
        PerfScenario{"02 steady", 2, false}, PerfScenario{"02 two-window drag", 2, true},
        PerfScenario{"03 steady", 3, false}, PerfScenario{"03 Lens resize", 3, true},
        PerfScenario{"06 steady", 6, false}, PerfScenario{"06 Hub crop+seams", 6, true},
        PerfScenario{"Title drag with Mat", 0, true}, PerfScenario{"Chapters switching with Mat", -1, true}
    };
    QStringList failures;
    if (firstMat > 16'670'000)
        failures.append("first B");
    for (const auto &scene : scenes) {
        try {
            if (!logPerf(scene, measureNativeFrames(levels, scene, false), false, out))
                failures.append(QLatin1String(scene.name));
        } catch (const std::exception &error) {
            failures.append(QString::fromLocal8Bit(error.what()));
        }
        try {
            logPerf(scene, measureNativeFrames(levels, scene, true), true, out);
        } catch (const std::exception &error) {
            failures.append(QString::fromLocal8Bit(error.what()));
        }
    }
    require(failures.isEmpty(), "performance budget exceeded: " + failures.join(", "));
    out << "PASS render perf  120 warm + 600 sampled native frames per scene, paint and cadence within budget" << Qt::endl;
}

int verifyBorrowStep(const QString &output)
{
    const QDir dir(QDir::current().absoluteFilePath(output));
    if (!QDir().mkpath(dir.absolutePath()))
        return 1;
    QFile log(dir.filePath("verify.log"));
    if (!log.open(QIODevice::WriteOnly | QIODevice::Text))
        return 1;
    QTextStream out(&log);
    try {
        const auto level = createBorrowStepLevel();
        require(level.inkPuzzle.has_value() && level.goalStyle == GoalStyle::Flag
                    && level.lensAntiGravity && level.inkPuzzle->freeStamp
                    && level.inkPuzzle->traceSheet == Sheet::Trace
                    && Handwriting::isSupported(level.title),
                "Stage 07 A+B spec, goal style, or handwriting copy invalid");

        GameController game(loadLevels(QCoreApplication::applicationDirPath()), QRect(QPoint(), workSize));
        auto &west = game.window(Sheet::West);
        game.startInkPrototype(false, true);
        const auto &world = game.world();

        const auto shot = [&](const QString &name) {
            require(SketchPainter::desktop(captureSize, world).save(dir.filePath(name)), "screenshot failed");
        };
        const auto dragPaper = [&](Sheet sheet, QPointF targetTopLeft) {
            auto &win = game.window(sheet);
            const QPoint local(qMin(24, win.width() / 2), qMin(24, win.height() / 2));
            const QPoint start = win.mapToGlobal(local);
            const QPoint end = game.screenRect(QRectF(targetTopLeft, QSizeF(1, 1))).topLeft() + local;
            mouse(win, QEvent::MouseButtonPress, start);
            mouse(win, QEvent::MouseMove, end);
            mouse(win, QEvent::MouseButtonRelease, end);
            return game.fixedStep();
        };
        const auto cropEdge = [&](Sheet sheet, Qt::Edge edge, qreal deltaLogical) {
            auto &win = game.window(sheet);
            QPoint local(win.width() / 2, win.height() / 2);
            QPoint deltaPx(0, 0);
            if (edge == Qt::RightEdge) {
                local = QPoint(win.width() - 3, win.height() / 2);
                deltaPx = QPoint(qRound(deltaLogical * game.displayScale()), 0);
            } else if (edge == Qt::TopEdge) {
                local = QPoint(win.width() / 2, 3);
                deltaPx = QPoint(0, qRound(deltaLogical * game.displayScale()));
            } else if (edge == Qt::BottomEdge) {
                local = QPoint(win.width() / 2, win.height() - 3);
                deltaPx = QPoint(0, qRound(deltaLogical * game.displayScale()));
            }
            const QPoint start = win.mapToGlobal(local);
            const QPoint end = start + deltaPx;
            mouse(win, QEvent::MouseButtonPress, start);
            mouse(win, QEvent::MouseMove, end);
            mouse(win, QEvent::MouseButtonRelease, end);
            return game.fixedStep();
        };
        const auto cropRight = [&](Sheet sheet, qreal targetWidth) {
            const qreal current = world.paper(sheet).cropRect.width();
            return cropEdge(sheet, Qt::RightEdge, targetWidth - current);
        };
        const auto cropBottom = [&](Sheet sheet, qreal targetHeight) {
            const qreal current = world.paper(sheet).cropRect.height();
            return cropEdge(sheet, Qt::BottomEdge, targetHeight - current);
        };
        const auto cropTop = [&](Sheet sheet, qreal targetTop) {
            const qreal current = world.paper(sheet).cropRect.top();
            return cropEdge(sheet, Qt::TopEdge, targetTop - current);
        };
        const auto localLeft = [&] {
            return world.player().body.left() - world.paper(world.player().owner).worldOrigin.x();
        };
        const auto localFeet = [&] {
            return world.player().body.bottom() - world.paper(world.player().owner).worldOrigin.y();
        };
        const auto localTop = [&] {
            return world.player().body.top() - world.paper(world.player().owner).worldOrigin.y();
        };
        const auto crateLocalLeft = [&] {
            const auto &c = world.crate(0);
            return c.body.left() - world.paper(c.owner).worldOrigin.x();
        };
        const auto settle = [&](int ticks, bool allowReset = false) {
            ResetReason reset = ResetReason::None;
            for (int i = 0; i < ticks && reset == ResetReason::None && !world.completed(); ++i)
                reset = game.fixedStep().reset;
            require(allowReset || reset == ResetReason::None, "Unexpected reset while settling");
            return reset;
        };
        const auto walkUntil = [&](int dir, const auto &done, const QString &msg, int maxTicks = 320) {
            const int code = dir > 0 ? Qt::Key_D : Qt::Key_A;
            key(west, code, true);
            for (int i = 0; i < maxTicks && !done() && !world.completed(); ++i) {
                const auto ev = game.fixedStep();
                require(ev.reset == ResetReason::None,
                        msg + QStringLiteral(" (unexpected reset=%1 owner=%2 x=%3 top=%4 feet=%5 crateOwner=%6 crateX=%7)")
                            .arg(int(ev.reset)).arg(sheetIndex(world.player().owner)).arg(localLeft())
                            .arg(localTop()).arg(localFeet()).arg(sheetIndex(world.crate(0).owner)).arg(crateLocalLeft()));
            }
            key(west, code, false);
            require(done() || world.completed(),
                    msg + QStringLiteral(" owner=%1 x=%2 top=%3 feet=%4 crateOwner=%5 crateX=%6")
                        .arg(sheetIndex(world.player().owner)).arg(localLeft()).arg(localTop()).arg(localFeet())
                        .arg(sheetIndex(world.crate(0).owner)).arg(crateLocalLeft()));
        };

        const auto jumpOnce = [&] {
            key(west, Qt::Key_Space, true);
            const auto first = game.fixedStep();
            key(west, Qt::Key_Space, false);
            require(first.jumped && first.reset == ResetReason::None, "Expected clean grounded jump");
        };

        // 1. Verify initial 5-window layout (West, East, Hub, Trace, Lens) inside 853x440 with zero overlap!
        const QRectF work(QPointF(), workSize);
        const std::array activeSheets{Sheet::West, Sheet::East, Sheet::Hub, Sheet::Trace, Sheet::Lens};
        for (Sheet s : activeSheets)
            require(work.contains(world.window(s)), "Initial 5-window layout clipped outside 853x440 work area");
        for (size_t i = 0; i < activeSheets.size(); ++i) {
            for (size_t j = i + 1; j < activeSheets.size(); ++j)
                require(!world.window(activeSheets[i]).intersects(world.window(activeSheets[j])),
                        "Initial 5 windows overlap");
        }
        require(world.crateCount() == 1 && !world.pressed(QStringLiteral("A")) && world.laserSegments().size() == 5,
                "Initial state should have 1 crate on 2F balcony, unpressed Button A, and 5 active lasers");
        shot("01-start.png");

        // 2. Act 1 (Rubbing #1 - Short Step): Shrink Trace to 76x52, trace a short horizontal step from West's ceiling,
        //    also verify right-click clears carried ink cleanly (no accidental re-capture!), re-trace and stamp mid-air
        //    in West, climb the 100px 2F balcony, jump cleanly over Crate, and push Crate down to 1F!
        require(cropRight(Sheet::Trace, 76.0).reset == ResetReason::None
                    && cropBottom(Sheet::Trace, 52.0).reset == ResetReason::None,
                "Failed to shrink Trace to 76x52 for Rubbing #1");
        const QPointF w0 = world.paper(Sheet::West).worldOrigin;
        require(dragPaper(Sheet::Trace, QPointF(w0.x() + 180.0, w0.y() - 12.0)).inkAction == InkAction::Captured,
                "Failed to trace short ceiling step for Rubbing #1");
        // Verify right-click discards carried ink cleanly!
        {
            auto &traceWin = game.window(Sheet::Trace);
            const QPoint center = traceWin.mapToGlobal(traceWin.rect().center());
            QMouseEvent rpress(QEvent::MouseButtonPress, traceWin.rect().center(), center,
                               Qt::RightButton, Qt::RightButton, Qt::NoModifier);
            QApplication::sendEvent(&traceWin, &rpress);
            require(!world.ink().hasCarry, "Right-click on Trace did not discard carried ink");
        }
        // Re-trace short step and stamp at natural midpoint y=144 in West (zero ceiling spikes -> direct clean jump!)
        require(dragPaper(Sheet::Trace, QPointF(w0.x() + 180.0, w0.y() - 12.0)).inkAction == InkAction::Captured,
                "Failed to re-trace short step for Rubbing #1");
        const QPointF stepOff = world.ink().carryLocalRect.topLeft();
        require(dragPaper(Sheet::Trace, QPointF(w0.x() + 198.0 - stepOff.x(), w0.y() + 144.0 - stepOff.y())).inkAction
                    == InkAction::Stamped && world.ink().stampedSheet == Sheet::West,
                "Failed to stamp Rubbing #1 short step in West");
        dragPaper(Sheet::Trace, QPointF(24, 24));
        // Approach left side of Rubbing #1 step (x<=166), jump right onto step -> jump directly into 2F loft -> hop over Crate!
        walkUntil(-1, [&] { return localLeft() <= 166.0; }, "Walk left of Rubbing #1 step failed", 120);
        jumpOnce();
        settle(14);
        walkUntil(1, [&] { return localLeft() >= 208.0; }, "Steer right onto Rubbing #1 step failed", 60);
        settle(22);
        require(world.player().onGround && closeTo(localFeet(), 144.0), "Player did not land on Rubbing #1 short step");
        walkUntil(-1, [&] { return localLeft() <= 202.0; }, "Approach loft doorway on step failed", 80);
        jumpOnce();
        walkUntil(-1, [&] { return localLeft() <= 114.0; }, "Jump directly onto 2F loft failed", 80);
        settle(24);
        require(world.player().onGround && closeTo(localFeet(), 96.0), "Player did not land on West 2F loft");
        // Hop cleanly over Crate (80px 2F headroom, clear of lintel!) to its left side, then push Crate right off loft to 1F!
        jumpOnce();
        walkUntil(-1, [&] { return localLeft() <= 42.0; }, "Jump cleanly over Crate in 2F loft failed", 80);
        settle(24);
        require(world.player().onGround && closeTo(localFeet(), 96.0) && localLeft() < crateLocalLeft(),
                "Player did not land cleanly left of Crate in 2F loft");
        walkUntil(1, [&] { return crateLocalLeft() >= 161.0; }, "Push Crate off 2F loft failed", 180);
        settle(42);
        require(closeTo(world.crate(0).body.bottom() - w0.y(), 192.0), "Crate did not drop cleanly onto West 1F floor");
        // Drop behind Crate on West 1F so we can push it right into East!
        walkUntil(1, [&] { return localLeft() >= 162.0; }, "Step off 2F loft failed", 120);
        settle(20);
        walkUntil(-1, [&] { return localLeft() <= 130.0; }, "Steer left behind Crate on West 1F failed", 120);
        settle(28);
        require(closeTo(localFeet(), 192.0) && localLeft() < crateLocalLeft(),
                "Player not back on West 1F floor behind Crate");

        // 3. Act 2 (Rubbing #2 - Long Bridge + 2D Slot-Snap + Crate-as-Laser-Shield):
        //    Crop West right edge (312->284) + East top edge (0->26), stretch Trace to 128x52, trace West ceiling,
        //    and intentionally drop 6px off-center over East's 132px pit to verify jitter-free 2D slot-snap!
        require(cropRight(Sheet::West, 284.0).reset == ResetReason::None
                    && closeTo(world.paper(Sheet::West).cropRect.width(), 284.0),
                "Failed to crop West right edge to cut vertical doorway laser L_A");
        require(cropTop(Sheet::East, 26.0).reset == ResetReason::None
                    && closeTo(world.paper(Sheet::East).cropRect.top(), 26.0),
                "Failed to crop East top edge to cut vertical entrance laser L_B2");
        require(world.laserSegments().size() == 3,
                QStringLiteral("Expected 3 remaining lasers (East L_B + Hub L_C1 + Hub L_C2), got %1")
                    .arg(world.laserSegments().size()));

        require(cropRight(Sheet::Trace, 128.0).reset == ResetReason::None
                    && cropBottom(Sheet::Trace, 52.0).reset == ResetReason::None,
                "Failed to stretch Trace to 128x52 for Rubbing #2");
        require(dragPaper(Sheet::Trace, QPointF(w0.x() + 158.0, w0.y() - 12.0)).inkAction == InkAction::Captured,
                "Failed to trace long horizontal bridge from West ceiling");
        require(world.ink().carryPieces.size() == 1 && world.ink().carryLocalRect.width() >= 116.0,
                "Traced ceiling bridge should be >= 116px wide");

        const QPointF e0 = world.paper(Sheet::East).worldOrigin;
        const QPointF carryOff = world.ink().carryLocalRect.topLeft();
        // Deliberately test slight left-overlap (x=54 overlaps left floor x=0..58 by 4px!) -> 2D slot-snap MUST seat it cleanly!
        require(dragPaper(Sheet::Trace, QPointF(e0.x() + 54.0 - carryOff.x(), e0.y() + 188.0 - carryOff.y())).inkAction
                    == InkAction::Stamped
                    && world.ink().stampedSheet == Sheet::East
                    && closeTo(world.ink().stampedLocalRect.top(), 192.0),
                "2D slot-snap failed to seat slightly off-center Rubbing #2 bridge flush inside East's 132px pit");
        dragPaper(Sheet::Trace, QPointF(24, 24));
        shot("02-east-bridge.png");

        // Dock West (right) to East (left) aligning y=192 floors, then push Crate shielding Horizontal Laser L_B onto Button A!
        const qreal eastCropTop = world.paper(Sheet::East).cropRect.top();
        dragPaper(Sheet::East, QPointF(w0.x() + 284.0, w0.y() + eastCropTop));
        require(!world.seams().isEmpty(), "Cropped West did not dock flush to East");
        walkUntil(1, [&] {
            return world.crate(0).owner == Sheet::East && world.pressed(QStringLiteral("A")) && crateLocalLeft() >= 196.0;
        }, "Failed to push Crate across stamped bridge shielding Horizontal Laser L_B onto Button A", 480);
        require(world.pressed(QStringLiteral("A")), "Button A did not stay pressed");

        // 4. Act 3 (Rubbing #3 - Vertical Laser Shield -> Enter Hub Low Doorway -> Safe Cantilevered Balcony):
        //    Walk back to East left entry floor, resize Trace narrow & tall (56x76), trace West's natural left wall,
        //    and stamp it in Hub to block Lower Entry Laser L_C2 (y=140)!
        walkUntil(-1, [&] { return world.player().owner == Sheet::East && localLeft() <= 24.0; },
                  "Failed to return to East entry floor after pressing Button A", 260);
        require(cropRight(Sheet::Trace, 56.0).reset == ResetReason::None
                    && cropBottom(Sheet::Trace, 76.0).reset == ResetReason::None,
                "Failed to resize Trace narrow & tall (56x76) for Rubbing #3 vertical laser shield");
        require(dragPaper(Sheet::Trace, QPointF(w0.x() - 12.0, w0.y() + 108.0)).inkAction == InkAction::Captured,
                "Failed to trace vertical wall from West's natural left outer wall");
        require(world.ink().carryPieces.size() == 1 && world.ink().carryLocalRect.height() >= 60.0,
                "Rubbing #3 vertical laser shield should be >= 60px tall");

        dragPaper(Sheet::Hub, QPointF(124, 10));
        const QPointF h0 = world.paper(Sheet::Hub).worldOrigin;
        const QPointF vOff = world.ink().carryLocalRect.topLeft();
        // Stamp vertical shield in Hub blocking Lower Laser L_C2 (y=140) at x=216..232, y=94..162!
        require(dragPaper(Sheet::Trace, QPointF(h0.x() + 216.0 - vOff.x(), h0.y() + 94.0 - vOff.y())).inkAction
                    == InkAction::Stamped && world.ink().stampedSheet == Sheet::Hub,
                "Failed to stamp Rubbing #3 vertical shield in Hub");
        dragPaper(Sheet::Trace, QPointF(20, 20));
        bool lowerLaserBlocked = false;
        for (const auto &seg : world.laserSegments()) {
            if (qAbs(seg.start.y() - (h0.y() + 140.0)) < 1.0 && seg.end.x() - h0.x() <= 240.0)
                lowerLaserBlocked = true;
        }
        require(lowerLaserBlocked, "Rubbing #3 vertical wall did not block Hub Lower Laser L_C2 (y=140)");

        // Dock East (left) to Hub (right) aligning East y=192 to Hub y=156, walk through low doorway, hop onto y=118 safe balcony!
        const auto dockHubEv = dragPaper(Sheet::East, QPointF(h0.x() + 340.0, h0.y() + 156.0 - 192.0 + eastCropTop));
        require(dockHubEv.reset == ResetReason::None && !world.seams().isEmpty(),
                "East did not cleanly dock to Hub right doorway");
        walkUntil(-1, [&] { return world.player().owner == Sheet::Hub && localLeft() <= 296.0; },
                  "Failed to walk through Hub low doorway behind Rubbing #3 laser shield", 200);
        require(closeTo(localFeet(), 156.0), "Player did not reach Hub right entry floor");
        jumpOnce();
        walkUntil(-1, [&] { return localLeft() <= 262.0; }, "Failed to hop onto Hub y=118 safe cantilevered balcony", 60);
        settle(24);
        require(world.player().onGround && closeTo(localFeet(), 118.0) && world.pressed(QStringLiteral("A")),
                "Player not safely on Hub y=118 cantilevered balcony above Lower Laser L_C2");

        // 5. Act 4 Anti-Skip: flat bar stamped under Hub Ceiling Spikes (y=14..38) CANNOT block Upper Laser L_C1 (y=34),
        //    and replacing Rubbing #3 lets L_C2 re-ignite safely BELOW the player on the y=118 balcony!
        require(cropRight(Sheet::Trace, 128.0).reset == ResetReason::None
                    && cropBottom(Sheet::Trace, 52.0).reset == ResetReason::None,
                "Failed to resize Trace for Act 4 anti-skip flat bar");
        const QPointF wCur = world.paper(Sheet::West).worldOrigin;
        require(dragPaper(Sheet::Trace, QPointF(wCur.x() + 158.0, wCur.y() - 12.0)).inkAction == InkAction::Captured,
                "Failed to trace flat ceiling bar for Act 4 anti-skip check");
        const QPointF flatOff = world.ink().carryLocalRect.topLeft();
        require(dragPaper(Sheet::Trace, QPointF(h0.x() + 136.0 - flatOff.x(), h0.y() + 44.0 - flatOff.y())).inkAction
                    == InkAction::Stamped,
                "Flat bar anti-skip placement in Hub failed");
        bool hubLaserBlocked = false;
        for (const auto &seg : world.laserSegments()) {
            if (qAbs(seg.start.y() - (h0.y() + 34.0)) < 1.0 && seg.end.x() - h0.x() > 40.0)
                hubLaserBlocked = true;
        }
        require(!hubLaserBlocked, "Flat bar below Hub ceiling spikes should NOT block Upper Laser L_C1 (y=34)!");

        // 6. Act 4 Solution (Rubbing #4 - Cross-Window ┛ from West ceiling + East upper-left doorway wall):
        dragPaper(Sheet::Hub, QPointF(12, 8));
        const QPointF hFinal = world.paper(Sheet::Hub).worldOrigin;
        dragPaper(Sheet::West, QPointF(168, 212));
        const QPointF wJoin = world.paper(Sheet::West).worldOrigin;
        dragPaper(Sheet::East, QPointF(wJoin.x() + 284.0, wJoin.y() - 96.0 + eastCropTop));
        require(cropRight(Sheet::Trace, 132.0).reset == ResetReason::None
                    && cropBottom(Sheet::Trace, 84.0).reset == ResetReason::None,
                "Failed to resize Trace to 132x84 for cross-window ┛ capture");
        require(dragPaper(Sheet::Trace, QPointF(wJoin.x() + 176.0, wJoin.y() - 60.0)).inkAction == InkAction::Captured,
                "Failed to cross-window capture ┛ from West ceiling + East upper-left wall");
        require(world.ink().carryPieces.size() == 2,
                QStringLiteral("Cross-window architectural ┛ should contain 2 pieces, got %1")
                    .arg(world.ink().carryPieces.size()));
        shot("03-compose-L.png");

        // Free-stamp ┛ in Hub: bar clears y=14..38 ceiling spikes while right fin blocks y=34 Upper Laser L_C1!
        const QPointF jOff = world.ink().carryLocalRect.topLeft();
        require(dragPaper(Sheet::Trace, QPointF(hFinal.x() + 136.0 - jOff.x(), hFinal.y() + 6.0 - jOff.y())).inkAction
                    == InkAction::Stamped && world.ink().stampedSheet == Sheet::Hub,
                "Failed to free-stamp cross-window ┛ into Hub");
        dragPaper(Sheet::Trace, QPointF(600, 16));
        hubLaserBlocked = false;
        for (const auto &seg : world.laserSegments()) {
            if (qAbs(seg.start.y() - (hFinal.y() + 34.0)) < 1.0 && seg.end.x() - hFinal.x() >= 228.0)
                hubLaserBlocked = true;
        }
        require(hubLaserBlocked, "Stamped architectural ┛ vertical fin did not block Hub Upper Laser L_C1");

        // Walk to left edge of safe balcony right under ┛, cover pit with Lens, glide inverted -> 40px chimney -> Gate A -> Goal!
        walkUntil(-1, [&] { return localLeft() <= 246.0; }, "Failed to position under stamped ┛ on balcony", 120);
        dragPaper(Sheet::Lens, QPointF(hFinal.x() + 104.0, hFinal.y()));
        require(cropRight(Sheet::Lens, 172.0).reset == ResetReason::None, "Failed to widen Lens over Hub pit");
        settle(36);
        shot("04-umbrella-underside.png");
        walkUntil(-1, [&] { return localLeft() <= 112.0 && closeTo(localTop(), 14.0); },
                  "Failed to glide inverted under ┛ and float up 40px safe chimney", 320);
        dragPaper(Sheet::Lens, QPointF(hFinal.x() + 14.0, hFinal.y()));
        walkUntil(-1, [&] { return localLeft() <= 60.0; }, "Failed to walk inverted through open Gate A", 180);
        dragPaper(Sheet::Lens, QPointF(workSize.width() - world.window(Sheet::Lens).width() - 4, 24));
        settle(32);
        walkUntil(-1, [&] { return world.completed(); }, "Failed to collect Bridge Paper Corner in Hub", 180);
        require(world.completed() && world.player().owner == Sheet::Hub && world.pressed(QStringLiteral("A")),
                "Stage 07 V4 completion check failed");
        shot("05-finish.png");

        out << "PASS 5-window V4 with 4 distinct rubbing acts (1: short step climb for 2F Crate, 2: 2D slot-snap long bridge "
               "+ Crate-as-laser-shield, 3: narrow-tall vertical shield against Hub lower laser onto cantilevered balcony, "
               "4: cross-window architectural ┛ + Lens underside crossing), right-click discard, and zero jitter\n"
            << "VERIFY_BORROW_OK" << Qt::endl;
        return 0;
    } catch (const std::exception &ex) {
        out << "VERIFY_BORROW_FAIL " << ex.what() << Qt::endl;
        return 1;
    }
}

int verifyVerso(const QString &output)
{
    const QDir dir(QDir::current().absoluteFilePath(output));
    if (!QDir().mkpath(dir.absolutePath()))
        return 1;
    QFile log(dir.filePath("verify.log"));
    if (!log.open(QIODevice::WriteOnly | QIODevice::Text))
        return 1;
    QTextStream out(&log);
    try {
        const auto level = createVersoLevel();
        require(level.verso.has_value() && !level.inkPuzzle.has_value()
                    && level.goalStyle == GoalStyle::Flag
                    && !level.paper(Sheet::Lens).enabled(),
                "Act 2 level spec, goal style, or lens absence invalid");
        for (const QString &copy : {
                 level.title,
                 QStringLiteral("02  折痕回廊"),
                 QStringLiteral("手账收纸 · Verso"),
                 QStringLiteral("R 再玩一次 · Esc 退出"),
                 QStringLiteral("拖空页靠折痕边 · F 翻面"),
                 QStringLiteral("按 F 或点回形针 · 左右翻面"),
                 QStringLiteral("页内有物 · 不可翻面"),
                 QStringLiteral("页内有物 · 清空后再翻面"),
                 QStringLiteral("先靠折痕边 · 再按 F 翻面"),
             }) {
            require(Handwriting::isSupported(copy), "Unsupported Act 2 handwriting copy: " + copy);
        }

        GameController game(loadLevels(QCoreApplication::applicationDirPath()), QRect(QPoint(), workSize));
        game.startVerso(false);
        auto &west = game.window(Sheet::West);
        const auto &world = game.world();

        const auto shot = [&](const QString &name) {
            require(SketchPainter::desktop(captureSize, world, &game.vfx()).save(dir.filePath(name)),
                    "Act 2 screenshot failed: " + name);
        };
        const auto dragPaper = [&](Sheet sheet, QPointF targetTopLeft) {
            auto &win = game.window(sheet);
            const QPoint local(80, 48);
            const QPoint start = win.mapToGlobal(local);
            const QPoint end = game.screenRect(QRectF(targetTopLeft, QSizeF(1, 1))).topLeft() + local;
            mouse(win, QEvent::MouseButtonPress, start);
            mouse(win, QEvent::MouseMove, end);
            mouse(win, QEvent::MouseButtonRelease, end);
            return game.fixedStep();
        };
        const auto pressF = [&] {
            tap(west, Qt::Key_F);
            return game.fixedStep();
        };
        const auto clickClip = [&](Sheet sheet) {
            auto &win = game.window(sheet);
            const QRectF clip = SketchPainter::versoClipRect(sheet, world.window(sheet), world);
            require(!clip.isEmpty(), "Expected clickable Verso paperclip rect");
            const QPoint local = win.toWidget(clip.center()).toPoint();
            const QPoint global = win.mapToGlobal(local);
            mouse(win, QEvent::MouseButtonPress, global);
            mouse(win, QEvent::MouseButtonRelease, global);
            return game.fixedStep();
        };
        const auto localLeft = [&] {
            return world.player().body.left() - world.paper(world.player().owner).worldOrigin.x();
        };
        const auto localRight = [&] {
            return world.player().body.right() - world.paper(world.player().owner).worldOrigin.x();
        };
        const auto localFeet = [&] {
            return world.player().body.bottom() - world.paper(world.player().owner).worldOrigin.y();
        };
        const auto crateLocalLeft = [&] {
            const auto &c = world.crate(0);
            return c.body.left() - world.paper(c.owner).worldOrigin.x();
        };
        const auto crateLocalRight = [&] {
            const auto &c = world.crate(0);
            return c.body.right() - world.paper(c.owner).worldOrigin.x();
        };
        const auto crateLocalFeet = [&] {
            const auto &c = world.crate(0);
            return c.body.bottom() - world.paper(c.owner).worldOrigin.y();
        };
        const auto settle = [&](int ticks) {
            for (int i = 0; i < ticks && !world.completed(); ++i)
                require(game.fixedStep().reset == ResetReason::None, "Unexpected reset while settling");
        };
        const auto walkUntil = [&](int dir, const auto &done, const QString &msg, int maxTicks = 280) {
            const int code = dir > 0 ? Qt::Key_D : Qt::Key_A;
            key(west, code, true);
            for (int i = 0; i < maxTicks && !done() && !world.completed(); ++i)
                require(game.fixedStep().reset == ResetReason::None, msg + QStringLiteral(" (unexpected reset)"));
            key(west, code, false);
            require(done() || world.completed(),
                    msg + QStringLiteral(" owner=%1 x=%2 feet=%3 crateOwner=%4 cx=%5 cfeet=%6")
                        .arg(sheetIndex(world.player().owner)).arg(localLeft()).arg(localFeet())
                        .arg(sheetIndex(world.crate(0).owner)).arg(crateLocalLeft()).arg(crateLocalFeet()));
        };
        const auto jumpRun = [&](int dir, int moveTicks, int settleTicks = 0) {
            const int code = dir > 0 ? Qt::Key_D : Qt::Key_A;
            if (dir != 0)
                key(west, code, true);
            key(west, Qt::Key_Space, true);
            const auto first = game.fixedStep();
            key(west, Qt::Key_Space, false);
            require(first.jumped && first.reset == ResetReason::None, "Expected clean grounded jump");
            for (int i = 0; i < moveTicks && !world.completed(); ++i)
                require(game.fixedStep().reset == ResetReason::None, "Unexpected reset during jump");
            if (dir != 0)
                key(west, code, false);
            for (int i = 0; i < settleTicks && !world.completed(); ++i)
                require(game.fixedStep().reset == ResetReason::None, "Unexpected reset settling after jump");
        };
        const auto resetLevel = [&] {
            tap(west, Qt::Key_R);
            game.fixedStep();
            require(!world.verso().flipped
                        && world.level().paper(Sheet::East).seamEdges == Qt::RightEdge
                        && world.player().owner == Sheet::West && closeTo(localLeft(), 36.0)
                        && world.crate(0).owner == Sheet::West && closeTo(crateLocalLeft(), 126.0)
                        && !world.completed(),
                    "R did not cleanly restore Act 2 initial state and orientation");
        };

        // 1. Initial 3-window layout, bounds, no Lens, no initial seam, unaligned F rejected.
        const QRectF work(QPointF(), workSize);
        for (Sheet s : {Sheet::West, Sheet::East, Sheet::Hub})
            require(work.contains(world.window(s)), "Initial Act 2 window clipped outside 853x440 work area");
        require(!world.window(Sheet::West).intersects(world.window(Sheet::East))
                && !world.window(Sheet::East).intersects(world.window(Sheet::Hub))
                && !world.window(Sheet::West).intersects(world.window(Sheet::Hub))
                && world.window(Sheet::Lens).isEmpty() && !game.window(Sheet::Lens).isVisible(),
                "Initial Act 2 windows overlap or Lens is unexpectedly active");
        require(world.seams().isEmpty() && !world.verso().flipped && !world.versoLeafAligned()
                && world.level().paper(Sheet::West).seamEdges == Qt::RightEdge
                && world.level().paper(Sheet::East).seamEdges == Qt::RightEdge
                && world.level().paper(Sheet::Hub).seamEdges == Qt::RightEdge,
                "All three sheets must start with right-facing passable edges and no open seam");
        require(pressF().versoAction == VersoAction::NotAligned && !world.verso().flipped,
                "Unaligned F must not flip B");
        shot("01-start.png");

        // 2. Unflipped dragging cannot open any passable seam between A, B, and C.
        dragPaper(Sheet::West, QPointF(world.window(Sheet::East).left() - 280.0, world.window(Sheet::East).top()));
        require(world.seams().isEmpty(), "Unflipped A-to-B contact opened an illegal seam");
        dragPaper(Sheet::East, QPointF(world.window(Sheet::Hub).left() - 272.0 - 8.0, world.window(Sheet::Hub).top()));
        require(closeTo(world.window(Sheet::East).right(), world.window(Sheet::Hub).left())
                && world.seams().isEmpty() && world.versoLeafAligned() && world.versoCanFlip(),
                "B against C's crease edge should snap geometrically without opening a seam");
        dragPaper(Sheet::Hub, QPointF(300.0, 84.0));
        dragPaper(Sheet::East, QPointF(world.window(Sheet::Hub).right(), 84.0));
        require(world.seams().isEmpty(), "Unflipped B against C's right doorway opened an illegal seam");

        // 3. In-place F flip preserves world entity positions, opens left seam, and refuses when B is occupied.
        resetLevel();
        walkUntil(1, [&] { return localLeft() >= 58.0; }, "Walk inside A before flip failed");
        const QRectF playerBeforeFlip = world.player().body;
        const QRectF crateBeforeFlip = world.crate(0).body;
        dragPaper(Sheet::East, QPointF(world.window(Sheet::Hub).left() - 272.0 - 6.0, world.window(Sheet::Hub).top()));
        const QRectF eastBeforeFlip = world.window(Sheet::East);
        require(pressF().versoAction == VersoAction::Flipped
                    && world.verso().flipped
                    && world.level().paper(Sheet::East).seamEdges == Qt::LeftEdge
                    && world.window(Sheet::East) == eastBeforeFlip
                    && world.player().body == playerBeforeFlip
                    && world.crate(0).body == crateBeforeFlip,
                "In-place F flip did not mirror B's seam edge or failed to preserve world entities");
        dragPaper(Sheet::East, QPointF(308.0, 112.0));
        dragPaper(Sheet::West, QPointF(308.0 - 280.0 - 6.0, 16.0));
        require(world.seams().size() == 1
                && world.seams().front().first == Sheet::West
                && world.seams().front().second == Sheet::East
                && closeTo(world.window(Sheet::West).right(), world.window(Sheet::East).left()),
                "Flipped B did not open the expected left-side seam with A");
        shot("02-flipped-seam.png");

        walkUntil(1, [&] { return world.crate(0).owner == Sheet::East && crateLocalLeft() >= 30.0; },
                  "Push crate onto flipped B for occupied-flip guard failed");
        dragPaper(Sheet::East, QPointF(world.window(Sheet::Hub).left() - world.window(Sheet::East).width(),
                                       world.window(Sheet::Hub).top()));
        require(world.versoLeafAligned() && world.versoLeafOccupied() && !world.versoCanFlip(),
                "Occupied B should be detected as non-flippable");
        require(pressF().versoAction == VersoAction::BlockedByBody && world.verso().flipped,
                "Flip was not rejected while crate occupied B");

        // 4. R reset + Paperclip click flip + Low doorway right-push blocked by step & low ceiling + Recovery without R.
        resetLevel();
        dragPaper(Sheet::East, QPointF(world.window(Sheet::Hub).left() - 272.0 - 6.0, world.window(Sheet::Hub).top()));
        require(clickClip(Sheet::Hub).versoAction == VersoAction::Flipped && world.verso().flipped,
                "Clicking the crease paperclip did not flip B");
        dragPaper(Sheet::East, QPointF(308.0, 40.0));
        dragPaper(Sheet::West, QPointF(308.0 - 280.0 - 4.0, 142.0));
        require(world.seams().size() == 1, "Low doorway seam A->B did not open");
        key(west, Qt::Key_D, true);
        for (int i = 0; i < 220; ++i)
            require(game.fixedStep().reset == ResetReason::None, "Unexpected reset pushing into low corridor");
        key(west, Qt::Key_D, false);
        require(world.crate(0).owner == Sheet::East && closeTo(crateLocalRight(), 128.0)
                    && closeTo(crateLocalFeet(), 290.0),
                "Low doorway right-push did not stop crate against the step");
        jumpRun(1, 28, 22);
        require(world.player().owner == Sheet::East && localRight() <= 96.5 && closeTo(localFeet(), 290.0),
                "Low corridor ceiling did not stop player from crossing over the crate/step");
        shot("03-low-blocked.png");

        // Recover from mistaken low-corridor push without pressing R: return to A, dock high, drop behind crate.
        walkUntil(-1, [&] { return world.player().owner == Sheet::West && localLeft() <= 190.0; },
                  "Could not walk back to A from low corridor");
        dragPaper(Sheet::East, QPointF(308.0, 112.0));
        dragPaper(Sheet::West, QPointF(28.0, 16.0));
        walkUntil(1, [&] { return world.player().owner == Sheet::East && localLeft() >= 140.0; },
                  "Could not enter B via high doorway during recovery");
        settle(28);
        walkUntil(-1, [&] { return localRight() <= 127.0; }, "Could not step into drop shaft during recovery");
        settle(36);
        require(closeTo(localFeet(), 258.0), "Did not land on crate in drop shaft during recovery");
        walkUntil(1, [&] { return localLeft() >= 134.0; }, "Could not step behind crate into rear alcove");
        settle(16);
        require(world.player().owner == Sheet::East && localLeft() >= 128.0 && closeTo(localFeet(), 276.0),
                "Recovery route did not place player behind crate");

        // 5. Anti-skip in C: solo entry cannot climb C's 108px goal cliff without the crate.
        resetLevel();
        dragPaper(Sheet::East, QPointF(world.window(Sheet::Hub).left() - 272.0 - 6.0, world.window(Sheet::Hub).top()));
        require(pressF().versoAction == VersoAction::Flipped, "Flip for C anti-skip failed");
        dragPaper(Sheet::East, QPointF(308.0, 112.0));
        dragPaper(Sheet::West, QPointF(28.0, 16.0));
        walkUntil(1, [&] { return localLeft() >= 74.0; }, "Approach crate in A for solo hop failed");
        jumpRun(1, 26, 24);
        walkUntil(1, [&] { return world.player().owner == Sheet::East && localLeft() >= 48.0; },
                  "Solo entry into B high ledge failed");
        dragPaper(Sheet::West, QPointF(6.0, 12.0));
        dragPaper(Sheet::Hub, QPointF(294.0, 0.0));
        dragPaper(Sheet::East, QPointF(294.0 + 244.0 + 4.0, 124.0));
        walkUntil(-1, [&] { return world.player().owner == Sheet::Hub && localLeft() <= 165.0; },
                  "Solo entry into C failed");
        settle(32);
        walkUntil(-1, [&] { return localLeft() <= 112.0; }, "Approach C cliff solo failed");
        jumpRun(-1, 26, 28);
        require(!world.completed() && world.player().owner == Sheet::Hub
                    && closeTo(localFeet(), 240.0) && localLeft() >= 107.5,
                "Solo player bypassed C's 108px goal cliff without the crate");

        // 6. Full clean solution route: Flip B -> High doorway drop -> Jump over crate -> Push down drop shaft
        //    -> Dock B low to C right -> Push crate into C -> Climb crate to Crease Corner!
        resetLevel();
        dragPaper(Sheet::East, QPointF(world.window(Sheet::Hub).left() - 272.0 - 6.0, world.window(Sheet::Hub).top()));
        require(pressF().versoAction == VersoAction::Flipped && world.verso().flipped,
                "Solution flip failed");
        dragPaper(Sheet::East, QPointF(308.0, 112.0));
        dragPaper(Sheet::West, QPointF(28.0, 16.0));
        walkUntil(1, [&] { return world.crate(0).owner == Sheet::East && crateLocalLeft() >= 136.5; },
                  "Solution push crate off B high ledge failed", 320);
        settle(32);
        require(world.crate(0).owner == Sheet::East && closeTo(crateLocalFeet(), 156.0)
                    && crateLocalLeft() >= 135.5 && crateLocalRight() <= 218.5,
                "Crate did not land cleanly on B upper landing deck");

        walkUntil(1, [&] { return world.player().owner == Sheet::East && localLeft() >= crateLocalRight() + 8.0; },
                  "Player did not cross over crate from high ledge to right side");
        settle(32);
        require(world.player().owner == Sheet::East && localLeft() >= crateLocalRight() - 0.1
                    && (closeTo(localFeet(), 156.0) || closeTo(localFeet(), 144.0)),
                "Player did not land on the right side of the crate");
        shot("04-around-crate.png");

        walkUntil(-1, [&] { return crateLocalRight() <= 128.0; },
                  "Could not push crate left off upper deck into drop shaft");
        settle(40);
        require(world.crate(0).owner == Sheet::East && closeTo(crateLocalFeet(), 290.0)
                    && crateLocalLeft() >= 88.0 && crateLocalRight() <= 128.5,
                "Crate did not drop cleanly onto B low corridor floor");

        walkUntil(-1, [&] { return localRight() <= 127.0; }, "Could not step off upper deck into drop shaft");
        settle(36);
        require(closeTo(localFeet(), 258.0), "Player did not land on top of dropped crate");
        walkUntil(1, [&] { return localLeft() >= 134.0; }, "Player did not step into rear alcove behind crate");
        settle(16);
        require(closeTo(localFeet(), 276.0), "Player did not settle on rear alcove floor");
        walkUntil(-1, [&] { return crateLocalLeft() <= 48.0; },
                  "Player could not push crate left from rear alcove into low corridor");
        require(closeTo(crateLocalFeet(), 290.0) && closeTo(localFeet(), 290.0),
                "Crate and player did not enter low corridor together");

        dragPaper(Sheet::West, QPointF(8.0, 12.0));
        dragPaper(Sheet::East, QPointF(548.0, 62.0));
        dragPaper(Sheet::Hub, QPointF(548.0 - 244.0 - 6.0, 112.0));
        require(world.seams().size() == 1
                && world.seams().front().first == Sheet::Hub
                && world.seams().front().second == Sheet::East
                && closeTo(world.window(Sheet::Hub).right(), world.window(Sheet::East).left()),
                "B low doorway did not magnetically snap to C right doorway");

        walkUntil(-1, [&] { return world.crate(0).owner == Sheet::Hub && crateLocalLeft() <= 108.5; },
                  "Could not push crate through low seam into C", 320);
        require(world.crate(0).owner == Sheet::Hub && closeTo(crateLocalLeft(), 108.0)
                    && closeTo(crateLocalFeet(), 240.0),
                "Crate did not reach C goal cliff base");
        shot("05-crate-in-goal.png");

        walkUntil(1, [&] { return world.player().owner == Sheet::Hub && localLeft() >= 152.0; },
                  "Could not position player in C climb shaft");
        jumpRun(-1, 16, 28);
        require(world.player().owner == Sheet::Hub && closeTo(localFeet(), 208.0),
                "Player did not climb onto crate in C");
        // Land on the terrace before walking into the goal's midair trigger.
        jumpRun(-1, 18, 26);
        require(world.player().owner == Sheet::Hub && closeTo(localFeet(), 132.0),
                "Player did not climb from crate onto C high goal platform");
        if (!world.completed())
            walkUntil(-1, [&] { return world.completed(); }, "Player did not collect Crease Pattern Paper Corner");
        require(world.completed() && world.player().owner == Sheet::Hub,
                "Crease Pattern Paper Corner not collected");
        shot("06-finish.png");

        out << "PASS layout clear, unflipped drags blocked, F & paperclip in-place flips preserve world state, "
               "occupied B rejected, low-corridor step + ceiling blocks right-push and recovers via high route, "
               "C cliff blocks solo skip, full high-drop + around-crate + low-seam-exit route collects Crease Corner\n"
            << "VERIFY_VERSO_OK" << Qt::endl;
        return 0;
    } catch (const std::exception &ex) {
        out << "VERIFY_VERSO_FAIL " << ex.what() << Qt::endl;
        return 1;
    }
}

int verifyVersoStairs(const QString &output)
{
    const QDir dir(QDir::current().absoluteFilePath(output));
    if (!QDir().mkpath(dir.absolutePath()))
        return 1;
    QFile log(dir.filePath("verify.log"));
    if (!log.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text))
        return 1;
    QTextStream out(&log);
    const QSize workSize(853, 440);
    const QSize captureSize(1280, 660);
    try {
        const auto level = createVersoStairsLevel();
        for (const QString &copy : {
                 level.title,
                 QStringLiteral("手账收纸 · Verso"),
                 QStringLiteral("拖空页靠折痕边 · F 翻面"),
                 QStringLiteral("按 F 或点回形针 · 左右翻面"),
                 QStringLiteral("页内有物 · 不可翻面"),
                 QStringLiteral("页内有物 · 清空后再翻面"),
                 QStringLiteral("先靠折痕边 · 再按 F 翻面"),
             }) {
            require(Handwriting::isSupported(copy), "Unsupported Verso Stairs handwriting copy: " + copy);
        }

        GameController game(loadLevels(QCoreApplication::applicationDirPath()), QRect(QPoint(), workSize));
        game.startVersoStairs(false);
        auto &west = game.window(Sheet::West);
        const auto &world = game.world();

        const auto shot = [&](const QString &name) {
            require(SketchPainter::desktop(captureSize, world, &game.vfx()).save(dir.filePath(name)),
                    "Verso Stairs screenshot failed: " + name);
        };
        const auto dragPaper = [&](Sheet sheet, QPointF targetTopLeft) {
            auto &win = game.window(sheet);
            const QPoint local(48, 48);
            const QPoint start = win.mapToGlobal(local);
            const QPoint end = game.screenRect(QRectF(targetTopLeft, QSizeF(1, 1))).topLeft() + local;
            mouse(win, QEvent::MouseButtonPress, start);
            mouse(win, QEvent::MouseMove, end);
            mouse(win, QEvent::MouseButtonRelease, end);
            return game.fixedStep();
        };
        const auto pressF = [&] {
            tap(west, Qt::Key_F);
            return game.fixedStep();
        };
        const auto clickClip = [&](Sheet sheet) {
            auto &win = game.window(sheet);
            const QRectF clip = SketchPainter::versoClipRect(sheet, world.window(sheet), world);
            require(!clip.isEmpty(), "Expected clickable Verso Stairs paperclip rect");
            const QPoint local = win.toWidget(clip.center()).toPoint();
            const QPoint global = win.mapToGlobal(local);
            mouse(win, QEvent::MouseButtonPress, global);
            mouse(win, QEvent::MouseButtonRelease, global);
            return game.fixedStep();
        };
        const auto localLeft = [&] {
            return world.player().body.left() - world.paper(world.player().owner).worldOrigin.x();
        };
        const auto localFeet = [&] {
            return world.player().body.bottom() - world.paper(world.player().owner).worldOrigin.y();
        };
        const auto topPortOfB = [&]() -> EdgePort {
            for (const auto &p : world.level().paper(Sheet::East).ports)
                if (p.edge == Qt::TopEdge)
                    return p;
            require(false, "Missing TopEdge port on B");
            return {};
        };
        const auto settle = [&](int ticks) {
            for (int i = 0; i < ticks && !world.completed(); ++i)
                require(game.fixedStep().reset == ResetReason::None, "Unexpected reset while settling");
        };
        const auto walkUntil = [&](int dir, const auto &done, const QString &msg, int maxTicks = 280) {
            const int code = dir > 0 ? Qt::Key_D : Qt::Key_A;
            key(west, code, true);
            for (int i = 0; i < maxTicks && !done() && !world.completed(); ++i)
                require(game.fixedStep().reset == ResetReason::None, msg + QStringLiteral(" (unexpected reset)"));
            key(west, code, false);
            require(done() || world.completed(),
                    msg + QStringLiteral(" owner=%1 x=%2 feet=%3")
                        .arg(sheetIndex(world.player().owner)).arg(localLeft()).arg(localFeet()));
        };
        const auto jumpRun = [&](int dir, int moveTicks, int settleTicks = 0) {
            const int code = dir > 0 ? Qt::Key_D : Qt::Key_A;
            if (dir != 0)
                key(west, code, true);
            key(west, Qt::Key_Space, true);
            const auto first = game.fixedStep();
            key(west, Qt::Key_Space, false);
            require(first.jumped && first.reset == ResetReason::None, "Expected clean grounded jump");
            for (int i = 0; i < moveTicks && !world.completed(); ++i)
                require(game.fixedStep().reset == ResetReason::None, "Unexpected reset during jump");
            if (dir != 0)
                key(west, code, false);
            for (int i = 0; i < settleTicks && !world.completed(); ++i)
                require(game.fixedStep().reset == ResetReason::None, "Unexpected reset settling after jump");
        };
        const auto climbFromCLowToCHigh = [&](const QString &tag) {
            require(world.player().owner == Sheet::Hub && closeTo(localFeet(), 204.0),
                    tag + QStringLiteral(": expected player on C low"));
            walkUntil(-1, [&] { return localLeft() <= 118.5; }, tag + QStringLiteral(": approach C4 failed"));
            jumpRun(-1, 10, 16);
            require(world.player().owner == Sheet::Hub && closeTo(localFeet(), 190.0),
                    tag + QStringLiteral(": climb onto C4 failed"));
            walkUntil(-1, [&] { return localLeft() <= 90.5; }, tag + QStringLiteral(": approach C3 failed"));
            jumpRun(-1, 12, 24);
            require(world.player().owner == Sheet::Hub && closeTo(localFeet(), 168.0),
                    tag + QStringLiteral(": climb onto C3 failed"));
            jumpRun(1, 16, 20);
            require(world.player().owner == Sheet::Hub && closeTo(localFeet(), 150.0),
                    tag + QStringLiteral(": climb onto C2 failed"));
            // Verify solid C1 beam blocks jumping straight from C mid to C high.
            jumpRun(0, 16, 20);
            require(world.player().owner == Sheet::Hub && closeTo(localFeet(), 150.0),
                    tag + QStringLiteral(": solid beam did not block C mid -> C high jump"));
            // Cross from C mid into B mid, climb B mid -> B4 -> B3, and cross into C high.
            walkUntil(1, [&] { return world.player().owner == Sheet::East && localLeft() >= 58.0; },
                      tag + QStringLiteral(": enter B mid failed"));
            require(closeTo(localFeet(), 141.0), tag + QStringLiteral(": expected player on B mid floor"));
            jumpRun(1, 7, 35);
            require(world.player().owner == Sheet::East && closeTo(localFeet(), 114.0),
                    tag + QStringLiteral(": climb onto B4 failed"));
            walkUntil(-1, [&] { return localLeft() <= 88.5; }, tag + QStringLiteral(": align on B4 edge failed"));
            jumpRun(-1, 16, 26);
            require(world.player().owner == Sheet::East && closeTo(localFeet(), 87.0),
                    tag + QStringLiteral(": climb onto B3 failed"));
            walkUntil(-1, [&] { return world.player().owner == Sheet::Hub && localLeft() <= 102.0; },
                      tag + QStringLiteral(": cross from B high into C high failed"));
            require(closeTo(localFeet(), 96.0), tag + QStringLiteral(": expected player on C high beam"));
        };

        // 1. Initial 4-window layout, fixed sheets immovable, Lens disabled, unaligned F rejected.
        const QRectF work(QPointF(), workSize);
        for (Sheet s : playableSheets)
            require(work.contains(world.window(s)), "Initial Verso Stairs window clipped outside 853x440");
        for (qsizetype i = 0; i < playableSheets.size(); ++i)
            for (qsizetype j = i + 1; j < playableSheets.size(); ++j)
                require(!world.window(playableSheets[i]).intersects(world.window(playableSheets[j])),
                        "Initial Verso Stairs windows overlap");
        require(world.window(Sheet::Lens).isEmpty() && !game.window(Sheet::Lens).isVisible(),
                "Lens should be hidden in Verso Stairs");
        require(world.seams().isEmpty() && !world.verso().flipped && !world.versoLeafAligned(),
                "Verso Stairs should start with no seams and unflipped B");
        const QRectF origA = world.window(Sheet::West);
        const QRectF origC = world.window(Sheet::Hub);
        const QRectF origD = world.window(Sheet::North);
        dragPaper(Sheet::West, QPointF(40, 40));
        dragPaper(Sheet::Hub, QPointF(310, 30));
        dragPaper(Sheet::North, QPointF(680, 40));
        require(world.window(Sheet::West) == origA && world.window(Sheet::Hub) == origC
                    && world.window(Sheet::North) == origD,
                "Fixed sheets A/C/D must not move on user drag");
        require(pressF().versoAction == VersoAction::NotAligned && !world.verso().flipped,
                "Unaligned F must not flip B");
        shot("01-start.png");

        // 2. Flip #1 (Recto -> Verso) at C's left crease; verify side & top port mirroring.
        dragPaper(Sheet::East, QPointF(184.0, 9.0));
        require(closeTo(world.window(Sheet::East).right(), world.window(Sheet::Hub).left())
                    && world.versoCanFlip() && world.seams().isEmpty(),
                "Empty B should snap to C left crease without opening a seam");
        require(pressF().versoAction == VersoAction::Flipped && world.verso().flipped
                    && world.level().paper(Sheet::East).seamEdges == (Qt::LeftEdge | Qt::TopEdge),
                "Flip #1 did not mirror B to Verso");
        const auto versoTop = topPortOfB();
        require(closeTo(versoTop.start, 82.0) && closeTo(versoTop.end, 130.0),
                "Top port x-interval did not mirror on flip #1");

        // 3. Dock flipped B to A, enter B low, verify occupied-B flip rejected & B drop shaft non-climbable.
        dragPaper(Sheet::East, QPointF(166.0, 25.0));
        require(closeTo(world.window(Sheet::East).left(), 160.0)
                    && closeTo(world.window(Sheet::East).top(), 21.0)
                    && world.seams().size() == 1,
                "Flipped B did not snap cleanly to A right port");
        walkUntil(1, [&] { return world.player().owner == Sheet::East && localLeft() >= 48.0; },
                  "Walk from A into B low failed");
        require(closeTo(localFeet(), 195.0), "Player did not land on B low floor");
        dragPaper(Sheet::East, QPointF(190.0, 9.0));
        require(world.versoLeafAligned() && world.versoLeafOccupied() && !world.versoCanFlip()
                    && pressF().versoAction == VersoAction::BlockedByBody && world.verso().flipped,
                "Occupied B must not flip at C crease");
        walkUntil(1, [&] { return localLeft() >= 140.0; }, "Walk into B drop shaft base failed");
        jumpRun(0, 28, 30);
        require(world.player().owner == Sheet::East && closeTo(localFeet(), 195.0),
                "B high->low drop shaft must not be climbable in reverse");

        // 4. Dock flipped B to C right: verify 3 simultaneous seams + low-dragged-up anti-skip fails.
        dragPaper(Sheet::East, QPointF(526.0, 14.0));
        require(closeTo(world.window(Sheet::East).left(), 520.0)
                    && closeTo(world.window(Sheet::East).top(), 9.0)
                    && world.seams().size() == 3,
                "B docked to C right must snap to (520, 9) and open all 3 seams simultaneously");
        shot("02-three-seams.png");

        // Geometric overlap alone must not let C middle enter B high.
        auto wrongAlignment = world.layout();
        wrongAlignment[sheetIndex(Sheet::East)].worldOrigin.setY(63.0);
        require(findSeams(world.level(), wrongAlignment).isEmpty(),
                "Offset docking bypassed the B middle-to-high staircase");
        wrongAlignment[sheetIndex(Sheet::East)].worldOrigin = QPointF(550, 21);
        require(findSeams(world.level(), wrongAlignment).isEmpty(),
                "A single flip allowed passage to the goal sheet");

        // Drag B all the way to y=0 against C right: B low must NOT connect to C mid or C high.
        walkUntil(-1, [&] { return world.player().owner == Sheet::East && localLeft() <= 4.0; },
                  "Position at B low left edge for anti-skip failed");
        dragPaper(Sheet::East, QPointF(520.0, 0.0));
        require(closeTo(world.window(Sheet::East).top(), 0.0), "B should clamp cleanly at y=0");
        for (const auto &s : world.seams()) {
            require(!(s.start < 150.0 && s.end > 147.0), "B low illegally bridged into C mid at y=0");
            require(!(s.start < 96.0 && s.end > 93.0), "B mid illegally bridged into C high at y=0");
        }
        jumpRun(-1, 20, 26);
        require((world.player().owner == Sheet::East && closeTo(localFeet(), 195.0))
                    || (world.player().owner == Sheet::Hub && closeTo(localFeet(), 204.0)),
                "Dragging B to y=0 bypassed low tier into C mid/high");

        // Re-dock cleanly to (520, 9) and ascend B low -> C low -> C mid -> B mid -> B high -> C high.
        dragPaper(Sheet::East, QPointF(524.0, 12.0));
        require(world.seams().size() == 3 && closeTo(world.window(Sheet::East).top(), 9.0),
                "Re-docking B to C right did not restore 3 seams");
        if (world.player().owner == Sheet::East)
            walkUntil(-1, [&] { return world.player().owner == Sheet::Hub && localLeft() <= 119.0; },
                      "Walk from B low into C low failed");
        climbFromCLowToCHigh(QStringLiteral("pass1"));
        shot("03-high-corridor.png");

        // 5. Forgot-to-flip shaft drop recovery without pressing R: drop into flipped B, return to C low, re-climb.
        dragPaper(Sheet::East, QPointF(302.0, 228.0));
        require(closeTo(world.window(Sheet::East).left(), 296.0)
                    && closeTo(world.window(Sheet::East).top(), 222.0)
                    && world.seams().size() == 1 && world.seams().front().vertical,
                "Flipped B did not dock under C vertical shaft");
        walkUntil(-1, [&] { return world.player().owner == Sheet::Hub && localLeft() <= 24.0; },
                  "Step into C shaft for forgot-to-flip recovery failed");
        settle(46);
        require(world.player().owner == Sheet::East && localFeet() <= 115.0,
                "Player did not drop from C shaft into flipped B");
        if (localFeet() > 90.0) {
            jumpRun(1, 14, 42);
        } else {
            walkUntil(1, [&] { return localLeft() >= 134.0; }, "Step off divider cap into flipped B drop shaft failed");
            settle(42);
        }
        require(world.player().owner == Sheet::East && closeTo(localFeet(), 195.0),
                "Player did not drop to B low during forgot-to-flip recovery");
        walkUntil(-1, [&] { return localLeft() <= 50.0; }, "Walk under divider wall in flipped B failed");
        dragPaper(Sheet::East, QPointF(524.0, 12.0));
        walkUntil(-1, [&] { return world.player().owner == Sheet::Hub && localLeft() <= 119.0; },
                  "Return from flipped B low to C low failed");
        climbFromCLowToCHigh(QStringLiteral("recovery"));

        // 6. Flip #2 (Verso -> Recto via paperclip click) while player waits in C high, then dock under C and drop.
        dragPaper(Sheet::East, QPointF(186.0, 9.0));
        require(world.versoCanFlip() && clickClip(Sheet::Hub).versoAction == VersoAction::Flipped
                    && !world.verso().flipped
                    && world.level().paper(Sheet::East).seamEdges == (Qt::RightEdge | Qt::TopEdge),
                "Paperclip flip #2 did not restore B to Recto");
        const auto rectoTop = topPortOfB();
        require(closeTo(rectoTop.start, 50.0) && closeTo(rectoTop.end, 98.0),
                "Top port x-interval did not mirror back on flip #2");
        dragPaper(Sheet::East, QPointF(334.0, 228.0));
        require(closeTo(world.window(Sheet::East).left(), 328.0)
                    && closeTo(world.window(Sheet::East).top(), 222.0)
                    && world.seams().size() == 1 && world.seams().front().vertical,
                "Recto B did not snap under C vertical shaft");
        shot("04-shaft-dock.png");

        walkUntil(-1, [&] { return world.player().owner == Sheet::Hub && localLeft() <= 24.0; },
                  "Walk into C vertical shaft failed");
        settle(46);
        require(world.player().owner == Sheet::East && localFeet() <= 115.0,
                "Player did not drop through C bottom seam onto Recto B high platform");
        if (localFeet() > 90.0) {
            jumpRun(-1, 14, 42);
        } else {
            walkUntil(-1, [&] { return localLeft() <= 18.0; }, "Step into Recto B drop shaft failed");
            settle(42);
        }
        require(world.player().owner == Sheet::East && closeTo(localFeet(), 195.0),
                "Player did not drop from Recto B high to B low");
        walkUntil(1, [&] { return localLeft() >= 100.0; }, "Walk under divider wall to Recto B right low exit failed");

        // 7. Dock Recto B to D left, climb D's 3 stone steps, and collect Crease Pattern Paper Corner.
        dragPaper(Sheet::East, QPointF(544.0, 25.0));
        require(closeTo(world.window(Sheet::East).left(), 550.0)
                    && closeTo(world.window(Sheet::East).top(), 21.0)
                    && world.seams().size() == 1
                    && world.seams().front().first == Sheet::East
                    && world.seams().front().second == Sheet::North,
                "Recto B did not snap cleanly to D left port");
        walkUntil(1, [&] { return world.player().owner == Sheet::North && localLeft() >= 16.0; },
                  "Walk from Recto B low into D failed");
        require(closeTo(localFeet(), 196.0), "Player did not land on D1 threshold");
        jumpRun(1, 7, 35);
        require(world.player().owner == Sheet::North && closeTo(localFeet(), 170.0),
                "Climb onto D2 failed");
        jumpRun(1, 14, 24);
        if (!world.completed())
            walkUntil(1, [&] { return world.completed(); }, "Collect Crease Corner on D3 failed");
        require(world.completed() && world.player().owner == Sheet::North,
                "Crease Pattern Paper Corner not collected on D");
        shot("05-finish.png");

        // 8. R reset restores initial orientation, positions, ports, and incomplete state.
        tap(west, Qt::Key_R);
        game.fixedStep();
        const auto resetTop = topPortOfB();
        require(!world.verso().flipped && !world.completed()
                    && world.player().owner == Sheet::West && closeTo(localLeft(), 14.0)
                    && closeTo(localFeet(), 152.0)
                    && closeTo(world.window(Sheet::East).left(), 168.0)
                    && closeTo(world.window(Sheet::East).top(), 226.0)
                    && closeTo(resetTop.start, 50.0) && closeTo(resetTop.end, 98.0),
                "R reset did not cleanly restore Verso Stairs initial state");

        out << "PASS fixed pages locked, F & paperclip flips mirror side/top ports, occupied B blocked, "
               "3 simultaneous B/C seams open, y=0 low->mid/high skip blocked, C mid->high beam & B reverse drop blocked, "
               "forgot-to-flip shaft recovery works, full route collects Crease Corner, R resets cleanly\n"
            << "VERIFY_VERSO_STAIRS_OK" << Qt::endl;
        return 0;
    } catch (const std::exception &ex) {
        out << "VERIFY_VERSO_STAIRS_FAIL " << ex.what() << Qt::endl;
        return 1;
    }
}

int verifyVersoFinale(const QString &output)
{
    const QDir dir(QDir::current().absoluteFilePath(output));
    if (!QDir().mkpath(dir.absolutePath()))
        return 1;
    QFile log(dir.filePath("verify.log"));
    if (!log.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text))
        return 1;
    QTextStream out(&log);
    const QSize compactWork(880, 470);
    const QSize captureSize(1280, 720);
    try {
        const auto level = createVersoFinaleLevel();
        for (const QString &copy : {
                 level.title,
                 QStringLiteral("手账收纸 · Verso"),
                 QStringLiteral("按 E 切换 G1/G2"),
                 QStringLiteral("拖空页靠折痕边 · F 翻面"),
                 QStringLiteral("按 F 或点回形针 · 左右翻面"),
                 QStringLiteral("页内有物 · 不可翻面"),
                 QStringLiteral("页内有物 · 清空后再翻面"),
                 QStringLiteral("先靠折痕边 · 再按 F 翻面"),
                 QStringLiteral("G1"),
                 QStringLiteral("G2"),
                 QStringLiteral("P1"),
                 QStringLiteral("E")
             }) {
            require(Handwriting::isSupported(copy), "Unsupported Verso Finale handwriting copy: " + copy);
        }

        // Verify compact (853x440 & 880x470) and large (1164x655) initial layouts.
        for (const QSize &sz : {QSize(853, 440), QSize(880, 470), QSize(1164, 655)}) {
            const auto lay = placeLevel(level, sz);
            const QRectF bounds(QPointF(), sz);
            for (Sheet s : playableSheets)
                require(bounds.contains(lay[sheetIndex(s)].worldRect()),
                        QStringLiteral("Initial layout clipped on %1x%2").arg(sz.width()).arg(sz.height()));
            const QRectF rA = lay[sheetIndex(Sheet::West)].worldRect();
            const QRectF rB = lay[sheetIndex(Sheet::East)].worldRect();
            const QRectF rC = lay[sheetIndex(Sheet::Hub)].worldRect();
            const QRectF rD = lay[sheetIndex(Sheet::North)].worldRect();
            require(!rD.intersects(rB) && !rB.intersects(rC) && !rA.intersects(rB) && !rA.intersects(rC),
                    "Initial layout overlaps non-AD pairs");
            if (rA.intersects(rD)) {
                const QRectF inter = rA.intersected(rD);
                require(inter.top() - rA.top() >= 188.0 && inter.bottom() - rD.top() <= 56.0,
                        "Compact A/D overlap intrudes outside A solid base or D empty sky");
            }
            if (sz.width() >= 1136)
                require(!rA.intersects(rD), "Large desktop layout should separate all 4 windows without overlap");
            require(findSeams(level, lay).isEmpty(), "Initial layout opened an unintended seam");
        }

        GameController game(loadLevels(QCoreApplication::applicationDirPath()), QRect(QPoint(), compactWork));
        game.startVersoFinale(false);
        auto &west = game.window(Sheet::West);
        const auto &world = game.world();

        const auto shot = [&](const QString &name) {
            require(SketchPainter::desktop(captureSize, world, &game.vfx()).save(dir.filePath(name)),
                    "Verso Finale screenshot failed: " + name);
        };
        const auto dragPaper = [&](Sheet sheet, QPointF targetTopLeft) {
            auto &win = game.window(sheet);
            const QPoint local(48, 48);
            const QPoint start = win.mapToGlobal(local);
            const QPoint end = game.screenRect(QRectF(targetTopLeft, QSizeF(1, 1))).topLeft() + local;
            mouse(win, QEvent::MouseButtonPress, start);
            mouse(win, QEvent::MouseMove, end);
            mouse(win, QEvent::MouseButtonRelease, end);
            return game.fixedStep();
        };
        const auto pressKey = [&](int code) {
            tap(west, code);
            return game.fixedStep();
        };
        const auto clickClip = [&](Sheet sheet) {
            auto &win = game.window(sheet);
            const QRectF clip = SketchPainter::versoClipRect(sheet, world.window(sheet), world);
            require(!clip.isEmpty(), "Expected clickable Verso Finale paperclip rect");
            const QPoint local = win.toWidget(clip.center()).toPoint();
            const QPoint global = win.mapToGlobal(local);
            mouse(win, QEvent::MouseButtonPress, global);
            mouse(win, QEvent::MouseButtonRelease, global);
            return game.fixedStep();
        };
        const auto pLeft = [&] { return world.player().body.left() - world.paper(world.player().owner).worldOrigin.x(); };
        const auto pFeet = [&] { return world.player().body.bottom() - world.paper(world.player().owner).worldOrigin.y(); };
        const auto cLeft = [&] { return world.crate(0).body.left() - world.paper(world.crate(0).owner).worldOrigin.x(); };
        const auto cFeet = [&] { return world.crate(0).body.bottom() - world.paper(world.crate(0).owner).worldOrigin.y(); };
        const auto settle = [&](int ticks) {
            for (int i = 0; i < ticks && !world.completed(); ++i)
                require(game.fixedStep().reset == ResetReason::None, "Unexpected reset while settling");
        };
        const auto walkUntil = [&](int dir, const auto &done, const QString &msg, int maxTicks = 320) {
            const int code = dir > 0 ? Qt::Key_D : Qt::Key_A;
            key(west, code, true);
            for (int i = 0; i < maxTicks && !done() && !world.completed(); ++i)
                require(game.fixedStep().reset == ResetReason::None, msg + QStringLiteral(" (unexpected reset)"));
            key(west, code, false);
            require(done() || world.completed(),
                    msg + QStringLiteral(" p=(%1,%2 [%3]) c=(%4,%5 [%6])")
                        .arg(pLeft()).arg(pFeet()).arg(sheetIndex(world.player().owner))
                        .arg(cLeft()).arg(cFeet()).arg(sheetIndex(world.crate(0).owner)));
        };
        const auto jumpRun = [&](int dir, int moveTicks, int settleTicks = 0) {
            const int code = dir > 0 ? Qt::Key_D : Qt::Key_A;
            if (dir != 0)
                key(west, code, true);
            key(west, Qt::Key_Space, true);
            const auto first = game.fixedStep();
            key(west, Qt::Key_Space, false);
            require(first.jumped && first.reset == ResetReason::None, "Expected clean grounded jump");
            for (int i = 0; i < moveTicks && !world.completed(); ++i)
                require(game.fixedStep().reset == ResetReason::None, "Unexpected reset during jump");
            if (dir != 0)
                key(west, code, false);
            for (int i = 0; i < settleTicks && !world.completed(); ++i)
                require(game.fixedStep().reset == ResetReason::None, "Unexpected reset settling after jump");
        };

        // 1. Check sizes, initial state, and free 2D dragging of all 4 windows.
        require(world.window(Sheet::West).size() == QSizeF(260, 230)
                    && world.window(Sheet::East).size() == QSizeF(276, 268)
                    && world.window(Sheet::Hub).size() == QSizeF(284, 276)
                    && world.window(Sheet::North).size() == QSizeF(260, 230)
                    && world.window(Sheet::Lens).isEmpty(),
                "Verso Finale window dimensions or Lens visibility wrong");
        require(world.seams().isEmpty() && !world.verso().flipped && !world.versoLeafAligned()
                    && !world.linkage().toggled && !world.pressed("G1") && !world.pressed("G2"),
                "Verso Finale initial state wrong");
        shot("01-start.png");

        for (Sheet s : playableSheets) {
            const QPointF before = world.window(s).topLeft();
            const QPointF shifted = before + QPointF(s == Sheet::Hub ? -12.0 : 12.0, s == Sheet::North ? -14.0 : 14.0);
            dragPaper(s, shifted);
            require((world.window(s).topLeft() - before).manhattanLength() >= 10.0,
                    QStringLiteral("Sheet %1 failed free 2D drag").arg(sheetIndex(s)));
            dragPaper(s, before);
        }

        // 2. Anti-bypass #1: A direct to D, unflipped B direct to D, and C direct to D must open ZERO seams.
        {
            auto testLay = world.layout();
            const auto goalHasSeam = [&] {
                for (const auto &seam : findSeams(world.level(), testLay)) {
                    if (seam.involves(Sheet::North))
                        return true;
                }
                return false;
            };
            testLay[sheetIndex(Sheet::North)].worldOrigin = testLay[sheetIndex(Sheet::West)].worldOrigin + QPointF(260.0, -2.0);
            require(!goalHasSeam(), "Bypass: A docked directly to D");
            testLay[sheetIndex(Sheet::North)].worldOrigin = testLay[sheetIndex(Sheet::East)].worldOrigin + QPointF(276.0, 52.0);
            require(!goalHasSeam(), "Bypass: unflipped B docked directly to D");
            testLay[sheetIndex(Sheet::North)].worldOrigin = testLay[sheetIndex(Sheet::Hub)].worldOrigin + QPointF(284.0, 56.0);
            require(!goalHasSeam(), "Bypass: C docked directly to D");
        }
        // Also test live mouse drag of D directly against A right edge: player/crate cannot enter D.
        dragPaper(Sheet::East, QPointF(600.0, 190.0));
        dragPaper(Sheet::North, world.window(Sheet::West).topLeft() + QPointF(260.0, -2.0));
        require(world.seams().isEmpty(), "Live drag A->D opened a seam");
        dragPaper(Sheet::North, QPointF(24.0, 232.0));

        // 3. Dock A — B(recto) — C simultaneously in 880x470 (width 820px); verify Arch + 3-tier seams.
        dragPaper(Sheet::Hub, QPointF(580.0, 96.0));
        dragPaper(Sheet::East, QPointF(300.0, 102.0));
        require(closeTo(world.window(Sheet::East).right(), world.window(Sheet::Hub).left())
                    && closeTo(world.window(Sheet::East).top(), 100.0)
                    && world.seams().size() == 3,
                "B(recto) did not snap 3-tier seams cleanly to C left");
        // Verify vertical offset between B and C never cross-connects tiers.
        {
            auto shifted = world.layout();
            shifted[sheetIndex(Sheet::East)].worldOrigin.ry() -= 80.0;
            require(findSeams(world.level(), shifted).isEmpty(), "Bypass: shifted B low bridged C mid");
            shifted[sheetIndex(Sheet::East)].worldOrigin.ry() += 160.0;
            require(findSeams(world.level(), shifted).isEmpty(), "Bypass: shifted B high bridged C mid");
        }
        dragPaper(Sheet::West, QPointF(40.0, 68.0));
        require(closeTo(world.window(Sheet::West).right(), world.window(Sheet::East).left())
                    && closeTo(world.window(Sheet::West).top(), 68.0)
                    && world.seams().size() == 4,
                "A did not snap Arch mid seam to B(recto) while B-C stayed docked");
        shot("02-a-b-c.png");

        // 4. Keep pushing through the drop so the test can catch a crate snagging on the recovery step.
        walkUntil(1, [&] { return world.crate(0).owner == Sheet::East && closeTo(cFeet(), 242.0); },
                  "Continuous push did not drop the crate onto B(recto) low floor");
        // Verify occupied B cannot flip even if dragged against C's right crease.
        {
            const QPointF savedB = world.window(Sheet::East).topLeft();
            const QPointF savedC = world.window(Sheet::Hub).topLeft();
            dragPaper(Sheet::Hub, QPointF(300.0, 96.0));
            dragPaper(Sheet::East, QPointF(586.0, 100.0));
            require(world.versoLeafAligned() && world.versoLeafOccupied() && !world.versoCanFlip()
                        && pressKey(Qt::Key_F).versoAction == VersoAction::BlockedByBody && !world.verso().flipped,
                    "Occupied B must not flip at C right crease");
            dragPaper(Sheet::Hub, savedC);
            dragPaper(Sheet::East, savedB);
        }
        // Drop player into B low behind crate, then push crate into C left-low onto P1.
        walkUntil(1, [&] { return world.player().owner == Sheet::East && pLeft() >= 49.0; },
                  "Walk player off B shaft lip failed");
        settle(28);
        // Player may land on crate or floor; step left off crate onto B low floor behind crate.
        if (pFeet() < 240.0) {
            walkUntil(-1, [&] { return pFeet() > 241.0; }, "Step left off crate onto B low floor failed");
            settle(8);
        }
        require(closeTo(pFeet(), 242.0) && pLeft() + playerSize <= cLeft() + 1.0,
                "Player should have clean standing room behind crate in B low");
        // Push crate across B low into C left-low onto P1 (stopped cleanly by closed G2!).
        walkUntil(1, [&] { return world.crate(0).owner == Sheet::Hub && world.pressed("P1"); },
                  "Push crate through B low onto C P1 failed", 520);
        // Keep pushing right to prove closed G2 stably stops crate on P1 AND blocks sneaking through C low!
        key(west, Qt::Key_D, true);
        settle(45);
        key(west, Qt::Key_D, false);
        require(world.pressed("P1") && world.pressed("G1") && !world.pressed("G2")
                    && closeTo(cLeft(), 102.0) && world.player().owner == Sheet::Hub && pLeft() + playerSize <= 103.0,
                "Anti-bypass #2 failed: closed G2 did not seat crate on P1 or block C low passage");

        // Also test B recovery step: walk left into B low, hop to recovery step y=198, hop back to B left-mid y=156 & A.
        walkUntil(-1, [&] { return world.player().owner == Sheet::East && pLeft() <= 42.0; },
                  "Walk back to B low for recovery step check failed");
        jumpRun(1, 14, 24);
        require(world.player().owner == Sheet::East && closeTo(pFeet(), 198.0),
                "B low->mid recovery step (y=198) unreachable");
        jumpRun(-1, 22, 26);
        require(world.player().owner == Sheet::East && closeTo(pFeet(), 156.0),
                "B recovery step -> left-mid shelf (y=156) unreachable");
        walkUntil(-1, [&] { return world.player().owner == Sheet::West; }, "Return from B left-mid to A failed");
        // Drop back down into B low and return to C left-low.
        walkUntil(1, [&] { return world.player().owner == Sheet::East && pLeft() >= 52.0; }, "Re-enter B shaft failed");
        settle(30);
        walkUntil(1, [&] { return world.player().owner == Sheet::Hub && pLeft() >= 40.0; }, "Return to C left-low failed");

        // 5. Climb C left-low -> C left-mid, test Anti-bypass #2 (solid beam blocks C mid -> C high).
        jumpRun(1, 14, 24);
        require(world.player().owner == Sheet::Hub && closeTo(pFeet(), 202.0), "Climb onto C left step (y=202) failed");
        jumpRun(-1, 19, 26);
        require(world.player().owner == Sheet::Hub && closeTo(pFeet(), 160.0), "Climb onto C left-mid (y=160) failed");
        jumpRun(0, 18, 22);
        require(world.player().owner == Sheet::Hub && closeTo(pFeet(), 160.0),
                "Anti-bypass #2 failed: solid C high beam did not block C mid -> C high jump");

        // 6. Cross C left-mid -> B(recto) mid -> B step -> B high -> C left-high!
        walkUntil(-1, [&] { return world.player().owner == Sheet::East && pLeft() <= 208.0; },
                  "Cross from C left-mid into B(recto) right-mid failed");
        require(closeTo(pFeet(), 156.0), "Expected player on B(recto) mid floor");
        // Let the player jump before pressing left, as well as jumping while running.
        key(west, Qt::Key_Space, true);
        const auto jumpFromMid = game.fixedStep();
        key(west, Qt::Key_Space, false);
        require(jumpFromMid.jumped && jumpFromMid.reset == ResetReason::None, "Expected grounded B(recto) mid jump");
        settle(8);
        walkUntil(-1, [&] { return pLeft() <= 165.0; }, "Jump left from B(recto) mid failed", 24);
        settle(24);
        require(world.player().owner == Sheet::East && closeTo(pFeet(), 116.0), QStringLiteral("Climb onto B(recto) step failed at x=%1 feet=%2").arg(pLeft()).arg(pFeet()));
        walkUntil(1, [&] { return pLeft() >= 160.0; }, "Align at B(recto) step edge failed");
        jumpRun(1, 18, 24);
        require(world.player().owner == Sheet::East && closeTo(pFeet(), 76.0), "Climb onto B(recto) high (y=76) failed");
        walkUntil(1, [&] { return world.player().owner == Sheet::Hub && pLeft() >= 48.0; },
                  "Cross from B(recto) high into C left-high failed");
        require(closeTo(pFeet(), 80.0), "Expected player on C left-high beam");

        // Proximity guard: pressing E far from lever L (left of G1) must NOT toggle linkage!
        require(!world.linkagePlayerNear() && !pressKey(Qt::Key_E).linkageToggled && !world.linkage().toggled,
                "E toggled linkage while player was far from lever L");

        // Cross open G1 into C right-high, approach lever L, test E toggle + reversibility + G1 closure!
        walkUntil(1, [&] { return world.linkagePlayerNear(); }, "Walk through open G1 to lever L failed");
        require(pressKey(Qt::Key_E).linkageToggled && world.linkage().toggled
                    && !world.pressed("G1") && world.pressed("G2"),
                "E at lever L did not close G1 and open G2");
        // Verify closed G1 now blocks walking back left to C left-high.
        walkUntil(-1, [&] { return pLeft() <= 151.0; }, "Approach closed G1 from right failed");
        require(pLeft() >= 149.5, "Closed G1 allowed player to walk back left");
        // Verify E is reversible (restores G1 open & G2 closed), then toggle back on!
        walkUntil(1, [&] { return world.linkagePlayerNear(); }, "Return to lever L for reverse check failed");
        require(pressKey(Qt::Key_E).linkageToggled && !world.linkage().toggled
                    && world.pressed("G1") && !world.pressed("G2"),
                "Reversing lever L did not reopen G1 and reclose G2");
        require(pressKey(Qt::Key_E).linkageToggled && world.linkage().toggled
                    && !world.pressed("G1") && world.pressed("G2"),
                "Re-toggling lever L did not close G1 and open G2");
        shot("03-high-linkage.png");

        // 7. Player & crate are both in C, B is empty: move C left, dock empty B to C right crease, click paperclip to flip!
        dragPaper(Sheet::West, QPointF(10.0, 12.0));
        dragPaper(Sheet::Hub, QPointF(296.0, 96.0));
        dragPaper(Sheet::East, QPointF(584.0, 100.0));
        require(world.versoCanFlip() && !world.verso().flipped && world.seams().isEmpty(),
                "Empty B(recto) should snap to C right crease ready to flip without opening seams");
        require(clickClip(Sheet::Hub).versoAction == VersoAction::Flipped && world.verso().flipped
                    && world.seams().size() == 3,
                "Paperclip click did not flip B to Verso and open 3 C-right seams");
        shot("04-verso-flipped.png");

        // 8. Descend C right-high -> B(verso) high -> B(verso) mid -> C right-mid -> C right-low, AND test climbing back up!
        walkUntil(1, [&] { return world.player().owner == Sheet::East && pLeft() >= 57.0; },
                  "Walk from C right-high onto B(verso) high drop failed");
        settle(32);
        if (pFeet() < 150.0) {
            walkUntil(-1, [&] { return pLeft() <= 60.0; }, "Step off B(verso) step to B(verso) mid failed");
            settle(24);
        }
        require(world.player().owner == Sheet::East && closeTo(pFeet(), 156.0),
                "Did not land on B(verso) mid floor after dropping from B(verso) high");
        walkUntil(-1, [&] { return world.player().owner == Sheet::Hub && pLeft() <= 216.0; },
                  "Cross from B(verso) mid into C right-mid failed");
        settle(28);
        if (pFeet() < 240.0) {
            walkUntil(-1, [&] { return pLeft() <= 156.0; }, "Step off C right step to C right-low failed");
            settle(24);
        }
        require(world.player().owner == Sheet::Hub && closeTo(pFeet(), 246.0),
                "Did not drop from C right-mid to C right-low");

        // Test mistake recovery: climb back up C right-low -> step (y=202) -> C right-mid (y=160) -> B(verso) -> C right-high!
        walkUntil(1, [&] { return pLeft() >= 240.0; }, "Position right of C right step failed");
        jumpRun(-1, 14, 24);
        require(world.player().owner == Sheet::Hub && closeTo(pFeet(), 202.0), "Climb onto C right step (y=202) failed");
        jumpRun(1, 19, 26);
        require(world.player().owner == Sheet::Hub && closeTo(pFeet(), 160.0), "Climb onto C right-mid (y=160) failed");
        walkUntil(1, [&] { return world.player().owner == Sheet::East && pLeft() >= 40.0; }, "Re-enter B(verso) mid failed");
        jumpRun(1, 14, 24);
        require(world.player().owner == Sheet::East && closeTo(pFeet(), 116.0), "Re-climb B(verso) step failed");
        walkUntil(-1, [&] { return pLeft() <= 88.0; }, "Align at B(verso) step edge failed");
        jumpRun(-1, 18, 24);
        require(world.player().owner == Sheet::East && closeTo(pFeet(), 76.0), "Re-climb B(verso) high failed");
        walkUntil(-1, [&] { return world.player().owner == Sheet::Hub && pLeft() <= 230.0; }, "Return to C right-high failed");
        // Descend back down to C right-low.
        walkUntil(1, [&] { return world.player().owner == Sheet::East && pLeft() >= 57.0; }, "Descend B(verso) again failed");
        settle(32);
        if (pFeet() < 150.0) {
            walkUntil(-1, [&] { return pLeft() <= 60.0; }, "Step off B(verso) step again failed");
            settle(24);
        }
        walkUntil(-1, [&] { return world.player().owner == Sheet::Hub && pLeft() <= 216.0; }, "Re-enter C right-mid failed");
        settle(28);
        if (pFeet() < 240.0) {
            walkUntil(-1, [&] { return pLeft() <= 156.0; }, "Step off C right step again failed");
            settle(24);
        }
        require(world.player().owner == Sheet::Hub && closeTo(pFeet(), 246.0), "Expected player back on C right-low");

        // 9. Pass through open G2, get behind crate (left side), recover crate through G2 -> C right-low -> B(verso) low -> D!
        walkUntil(-1, [&] { return pLeft() <= 152.0; }, "Walk left through open G2 toward crate failed");
        jumpRun(-1, 18, 24);
        require(world.player().owner == Sheet::Hub && pFeet() <= 215.0, "Jump onto crate/step to cross behind crate failed");
        if (pFeet() > 200.5) {
            // Land under the mid ledge, rather than jumping all the way back onto it.
            jumpRun(-1, 10, 38);
        }
        walkUntil(-1, [&] { return pLeft() <= 38.0; }, "Walk left off step to behind crate failed");
        settle(24);
        require(world.player().owner == Sheet::Hub && closeTo(pFeet(), 246.0) && pLeft() + playerSize <= cLeft() + 1.0,
                QStringLiteral("Player did not reach left side of crate in C left-low (x=%1 feet=%2 crate=%3)")
                    .arg(pLeft()).arg(pFeet()).arg(cLeft()));

        // Arrange C — B(verso) — D side-by-side cleanly inside 880x470 (total width 820px)!
        dragPaper(Sheet::Hub, QPointF(24.0, 96.0));
        dragPaper(Sheet::East, QPointF(308.0, 100.0));
        dragPaper(Sheet::North, QPointF(584.0, 152.0));
        require(closeTo(world.window(Sheet::Hub).right(), world.window(Sheet::East).left())
                    && closeTo(world.window(Sheet::East).right(), world.window(Sheet::North).left())
                    && world.seams().size() == 4,
                "C — B(verso) — D did not open 3 C/B seams + 1 Dovetail B/D seam simultaneously");

        // Push crate all the way from C left-low -> open G2 -> C right-low -> B(verso) low -> D low onto P2!
        walkUntil(1, [&] { return world.crate(0).owner == Sheet::North && world.pressed("D") && cLeft() >= 103.5; },
                  "Push crate through G2 -> B(verso) low -> D P2 failed", 780);
        require(world.pressed("D") && closeTo(cLeft(), 104.0) && closeTo(cFeet(), 190.0),
                "Crate did not seat stably against D pedestal on P2");
        // Climb onto crate/pedestal and walk through open D gate to collect Crease Pattern Paper Corner!
        walkUntil(1, [&] { return world.player().owner == Sheet::North && pLeft() >= 60.0; }, "Approach crate in D failed");
        jumpRun(1, 16, 20);
        if (pFeet() > 130.0)
            jumpRun(1, 16, 22);
        require(world.player().owner == Sheet::North && closeTo(pFeet(), 128.0),
                "Player did not climb onto D goal pedestal");
        walkUntil(1, [&] { return world.completed(); }, "Walk through open D gate to Crease Corner failed");
        require(world.completed() && world.player().owner == Sheet::North,
                "Crease Pattern Paper Corner not collected on D");
        shot("05-finish.png");

        // 10. R reset restores all 4 windows, crate, flip state, linkage, and gates cleanly.
        const QRectF initA = placeLevel(level, compactWork)[sheetIndex(Sheet::West)].worldRect();
        const QRectF initB = placeLevel(level, compactWork)[sheetIndex(Sheet::East)].worldRect();
        const QRectF initC = placeLevel(level, compactWork)[sheetIndex(Sheet::Hub)].worldRect();
        const QRectF initD = placeLevel(level, compactWork)[sheetIndex(Sheet::North)].worldRect();
        pressKey(Qt::Key_R);
        require(!world.completed() && !world.verso().flipped && !world.linkage().toggled
                    && !world.pressed("P1") && !world.pressed("G1") && !world.pressed("G2") && !world.pressed("D")
                    && world.player().owner == Sheet::West && closeTo(pLeft(), 42.0) && closeTo(pFeet(), 188.0)
                    && world.crate(0).owner == Sheet::West && closeTo(cLeft(), 132.0) && closeTo(cFeet(), 188.0)
                    && world.window(Sheet::West) == initA && world.window(Sheet::East) == initB
                    && world.window(Sheet::Hub) == initC && world.window(Sheet::North) == initD,
                "R reset did not restore all windows, crate, flip state, and linkage cleanly");

        out << "PASS compact+large layouts, 4 free 2D drags, A->D & unflipped B->D & C->D blocked, "
               "A-B-C 3-tier + Arch docking, B drop shaft & recovery step, G2 stops crate on P1 & blocks C low sneak, "
               "C high beam blocks C mid->high skip, 3-tier climb to C high, E proximity + reversible G1/G2 linkage, "
               "occupied B flip blocked, paperclip flip opens C-right 3-tier seams, bidirectional C-right recovery, "
               "crate recovery through open G2 -> B(verso) low -> D Dovetail -> P2/G3 -> Crease Corner, R full reset\n"
            << "VERIFY_VERSO_FINALE_OK" << Qt::endl;
        return 0;
    } catch (const std::exception &ex) {
        out << "VERIFY_VERSO_FINALE_FAIL " << ex.what() << Qt::endl;
        return 1;
    }
}

int verifyInk(const QString &output)
{
    const QDir dir(QDir::current().absoluteFilePath(output));
    if (!QDir().mkpath(dir.absolutePath()))
        return 1;
    QFile log(dir.filePath("verify.log"));
    if (!log.open(QIODevice::WriteOnly | QIODevice::Text))
        return 1;
    QTextStream out(&log);
    try {
        const auto levels = loadLevels(QCoreApplication::applicationDirPath());
        const auto tutorialLevel = createInkPrototypeLevel();
        const auto actOneLevel = createBorrowStepLevel();
        for (const QString &copy : {
                 tutorialLevel.title,
                 actOneLevel.title,
                 QStringLiteral("教程  初印"),
                 QStringLiteral("01  纸隙浮桥"),
                 QStringLiteral("描图窗"),
                 QStringLiteral("1  先拖右窗靠左窗 · 拼合双窗"),
                 QStringLiteral("2  拖描图窗盖双窗实线 · 松手取印"),
                 QStringLiteral("2  再往边拖 · 盖住双窗实线"),
                 QStringLiteral("2  已盖双窗实线 · 松手取印"),
                 QStringLiteral("3  把印迹放进左窗 · 松手成形"),
                 QStringLiteral("3  拖到左窗内 · 松手成形"),
                 QStringLiteral("3  印迹被挡 · 走开再放"),
                 QStringLiteral("4  印板可挡光 · 跳上前往终点"),
                 QStringLiteral("教程完成"),
                 QStringLiteral("可改印时会替换原印板"),
                 QStringLiteral("Enter 进入第一幕 · R 重置 · Esc 退出"),
             }) {
            require(Handwriting::isSupported(copy), "Unsupported handwriting copy: " + copy);
        }

        // Verify normal 8-act play ignores Enter when not in completed tutorial.
        {
            GameController normal(levels, QRect(QPoint(), workSize));
            normal.start(false);
            auto &normalWest = normal.window(Sheet::West);
            key(normalWest, Qt::Key_Return, true);
            key(normalWest, Qt::Key_Return, false);
            normal.fixedStep();
            require(!normal.isInkPrototype() && normal.world().level().number == 1 && !normal.world().completed(),
                    "Enter must not skip during normal 8-act gameplay");
        }

        GameController game(levels, QRect(QPoint(), workSize));
        game.startInkPrototype(false);
        const auto &world = game.world();
        auto &west = game.window(Sheet::West);
        require(game.isInkTutorial() && world.level().number == 99
                    && world.level().title == QStringLiteral("初印 · Trace")
                    && world.level().goalStyle == GoalStyle::Flag,
                "Tutorial did not start with expected title and non-BridgeCorner goal");
        const auto pressEnter = [&] {
            key(west, Qt::Key_Return, true);
            key(west, Qt::Key_Return, false);
            game.fixedStep();
        };
        const auto shot = [&](const QString &name) {
            require(SketchPainter::desktop(captureSize, world, &game.vfx()).save(dir.filePath(name)),
                    "Could not save prototype screenshot");
        };
        const auto dragSheet = [&](Sheet sheet, QPointF topLeft) {
            auto &win = game.window(sheet);
            const QPoint local(30, 45);
            const QPoint grab = win.mapToGlobal(local);
            const QPoint end = game.screenRect(QRectF(topLeft, QSizeF(1, 1))).topLeft() + local;
            mouse(win, QEvent::MouseButtonPress, grab);
            mouse(win, QEvent::MouseMove, end);
            mouse(win, QEvent::MouseButtonRelease, end);
            return game.fixedStep();
        };
        const auto moveTrace = [&](QPointF topLeft) { return dragSheet(Sheet::Trace, topLeft); };
        const auto composeAndStampL = [&] {
            const QRectF wRect = world.window(Sheet::West);
            // Slide East flush against West's right edge -> joins West upper wall (404..420, 0..86) + East balcony (0..156, 70..86) into ┗
            dragSheet(Sheet::East, QPointF(wRect.right(), wRect.top()));
            const QPointF capturePos(wRect.left() + 394.0, wRect.top() + 8.0);
            require(moveTrace(capturePos).inkAction == InkAction::Captured
                        && world.ink().hasCarry && world.ink().carryPieces.size() == 2,
                    "Cross-window release over West+East did not capture 2-piece ┗ shape");
            // Free-stamp ┗ into West: left fin blocks y=128 red laser; bottom bar at y=168..184 forms laser-free step!
            const QPointF carryOff = world.ink().carryLocalRect.topLeft();
            const QPointF stampPos(wRect.left() + 136.0 - carryOff.x(), wRect.top() + 114.0 - carryOff.y());
            require(moveTrace(stampPos).inkAction == InkAction::Stamped
                        && world.ink().stamped && world.ink().stampedSheet == Sheet::West,
                    "Free-stamp release did not build composite ┗ platform");
            moveTrace(QPointF(680, 120));
        };
        shot("01-start.png");
        pressEnter();
        require(game.isInkTutorial() && world.level().number == 99 && !world.completed(),
                "Enter must not skip tutorial before capture");
        {
            const QRectF wRect = world.window(Sheet::West);
            dragSheet(Sheet::East, QPointF(wRect.right(), wRect.top()));
            require(moveTrace(QPointF(wRect.left() + 394.0, wRect.top() + 8.0)).inkAction == InkAction::Captured
                        && world.ink().hasCarry && world.ink().carryPieces.size() == 2,
                    "Mouse release over West+East did not capture composite ┗ ink");
            shot("02-captured.png");
            pressEnter();
            require(game.isInkTutorial() && world.level().number == 99 && world.ink().hasCarry && !world.completed(),
                    "Enter must not skip tutorial after capture");
            // Releasing off-paper must preserve carried ink without stamping
            require(moveTrace(QPointF(710, 320)).inkAction == InkAction::Misaligned
                        && !world.ink().stamped && world.ink().hasCarry,
                    "An off-paper release must preserve the copy without building a platform");
            const QPointF carryOff = world.ink().carryLocalRect.topLeft();
            require(moveTrace(QPointF(wRect.left() + 136.0 - carryOff.x(), wRect.top() + 114.0 - carryOff.y())).inkAction
                        == InkAction::Stamped && world.ink().stamped,
                    "Free-stamp release in open West area did not build ┗ platform");
            moveTrace(QPointF(680, 120));
            require(world.ink().stamped, "Moving the tracing window removed the platform");
            require(!world.laserSegments().isEmpty()
                        && world.laserSegments().front().end.x() - wRect.left() < 164.0,
                    "Composite ┗ vertical fin did not block the tutorial red laser");
        }
        shot("03-printed.png");
        pressEnter();
        require(game.isInkTutorial() && world.level().number == 99 && world.ink().stamped && !world.completed(),
                "Enter must not skip tutorial before reaching flag");

        const auto original = game.requestedPaper(Sheet::West);
        auto moved = original;
        moved.worldOrigin += QPointF(24, 0);
        const auto targetBefore = world.inkTargetWorldRect();
        game.requestPaper(Sheet::West, moved, true);
        game.fixedStep();
        require(world.inkTargetWorldRect() == targetBefore.translated(24, 0),
                "The printed L did not move with its paper");
        game.requestPaper(Sheet::West, original, true);
        game.fixedStep();
        out << "PASS real mouse cross-window ┗ pickup, off-paper reject, free-stamp, laser block and paper move\n";

        const auto left = [&] { return world.player().body.left() - world.paper(Sheet::West).worldOrigin.x(); };
        const auto bottom = [&] { return world.player().body.bottom() - world.paper(Sheet::West).worldOrigin.y(); };
        const auto walk = [&](qreal destination, int maxTicks) {
            key(west, Qt::Key_D, true);
            for (int i = 0; i < maxTicks && left() < destination && !world.completed(); ++i)
                game.fixedStep();
            key(west, Qt::Key_D, false);
        };
        const auto jump = [&] {
            key(west, Qt::Key_Space, true);
            const auto first = game.fixedStep();
            key(west, Qt::Key_Space, false);
            require(first.jumped, "Expected a grounded jump");
        };
        const auto walkLeft = [&](qreal destination, int maxTicks) {
            key(west, Qt::Key_A, true);
            for (int i = 0; i < maxTicks && left() > destination && !world.completed(); ++i)
                game.fixedStep();
            key(west, Qt::Key_A, false);
        };
        const auto finishTutorialRoute = [&] {
            // Walk cleanly under ┗ (y=188..246) past its right edge, jump straight up,
            // steer left onto the laser-free ┗ step (~y=172), then jump right onto the Goal cliff (y=148)!
            walk(254, 120);
            jump();
            for (int i = 0; i < 16; ++i)
                game.fixedStep();
            walkLeft(206, 24);
            for (int i = 0; i < 24; ++i)
                game.fixedStep();
            require(world.player().onGround && bottom() < 190.0 && bottom() > 160.0,
                    QString("Player did not land on the printed ┗ step: x=%1 feet=%2").arg(left()).arg(bottom()));
            walk(236, 24);
            jump();
            walk(390, 90);
            require(world.completed(), QString("Printed ┗ route did not reach flag: x=%1 feet=%2").arg(left()).arg(bottom()));
        };
        finishTutorialRoute();
        shot("04-finished.png");
        key(west, Qt::Key_R, true);
        key(west, Qt::Key_R, false);
        game.fixedStep();
        require(game.isInkTutorial() && !world.ink().stamped && !world.ink().hasCarry && !world.completed()
                    && left() < 70, "R did not restore the initial tutorial state");

        // Re-complete tutorial and verify Enter transitions cleanly into a fresh Act 1.
        composeAndStampL();
        finishTutorialRoute();
        pressEnter();
        require(!game.isInkTutorial() && game.isInkPrototype()
                    && world.level().number == 105
                    && world.level().title == QStringLiteral("纸隙浮桥 · Span")
                    && world.level().goalStyle == GoalStyle::Flag
                    && !world.completed(),
                "Enter after tutorial completion did not enter Act 1");
        require(!world.ink().hasCarry && !world.ink().stamped && world.ink().stampedLocalRect.isEmpty()
                    && world.crateCount() == 1 && world.level().paper(Sheet::East).enabled()
                    && game.window(Sheet::East).isVisible(),
                "Transition to Act 1 leaked tutorial ink state or did not initialize Act 1 cleanly");
        shot("05-act1-entered.png");
        pressEnter();
        require(!game.isInkTutorial() && world.level().number == 105 && !world.completed(),
                "Enter must not trigger inside Act 1");
        key(west, Qt::Key_R, true);
        key(west, Qt::Key_R, false);
        game.fixedStep();
        require(!game.isInkTutorial() && world.level().number == 105 && !world.ink().stamped && !world.completed(),
                "R inside Act 1 after tutorial transition did not reset Act 1 cleanly");

        out << "PASS real jump collision, flag, R reset, Enter guard, and tutorial-to-Act-1 transition\nVERIFY_INK_OK\n";
        return 0;
    } catch (const std::exception &error) {
        out << "VERIFY_INK_FAIL " << error.what() << Qt::endl;
        return 1;
    }
}

int verifyIntegratedTutorials(const QString &destination)
{
    const QDir directory(destination);
    QFile log(directory.filePath(QStringLiteral("verify.log")));
    if (!QDir().mkpath(directory.absolutePath()) || !log.open(QIODevice::WriteOnly | QIODevice::Text))
        return 1;
    QTextStream out(&log);
    try {
        const auto levels = loadLevels(QCoreApplication::applicationDirPath());
        require(levels.stages.size() == stageCount, "Expected eight formal stages");
        for (int stage = 0; stage < stageCount; ++stage) {
            const auto &level = levels.stages[stage];
            require(level.number == stage + 1 && !level.isTutorial
                        && level.title == QStringLiteral("%1").arg(stage + 1, 2, 10, QLatin1Char('0')),
                    "Formal chapter title or index is incorrect");
        }

        GameController game(levels, QRect(QPoint(), workSize));
        game.start(false);
        auto &title = game.titleWindow();
        auto &west = game.window(Sheet::West);
        const auto &world = game.world();
        const auto shot = [&](const char *name) {
            saveCapture(directory, name, SketchPainter::desktop(captureSize, world, &game.vfx()));
        };
        const auto openChapters = [&] {
            game.showHome();
            game.showChapters();
        };
        openChapters();
        saveCapture(directory, "00-chapters.png", SketchPainter::titleDesktop(captureSize, title));
        const auto openTutorial = [&](int stage) {
            openChapters();
            require(!title.chapterFinished(stage), "A tutorial incorrectly completed its formal chapter");
            const QRectF tutorial = title.tutorialButtonRect(stage);
            require(!tutorial.isEmpty(), "Chapter card is missing its tutorial button");
            const QPoint card = title.mapToGlobal(title.buttonRect(stage).center().toPoint());
            const QPoint pick = title.mapToGlobal(tutorial.center().toPoint());
            mouse(title, QEvent::MouseMove, card);
            require(title.highlightedButton() == stage && !title.tutorialHovered(stage),
                    "Hovering the card body highlighted its tutorial");
            mouse(title, QEvent::MouseMove, pick);
            require(title.highlightedButton() == 0 && title.tutorialHovered(stage),
                    "The tutorial hover did not highlight the badge independently");
            tap(title, Qt::Key_T);
            require(game.screen() == AppScreen::TitleChapters, "T opened a tutorial based on mouse hover");
            mouse(title, QEvent::MouseMove, card);
            require(!title.tutorialHovered(stage), "Tutorial hover remained active after leaving the badge");
            mouse(title, QEvent::MouseButtonPress, card);
            mouse(title, QEvent::MouseButtonRelease, pick);
            require(game.screen() == AppScreen::TitleChapters, "A release over the other target activated the card");
            mouse(title, QEvent::MouseButtonPress, card);
            mouse(title, QEvent::MouseButtonRelease, card);
            require(game.screen() == AppScreen::Playing && !game.isStageTutorial()
                        && world.level().number == stage + 1,
                    "Clicking the card body did not open its formal stage");
            openChapters();
            const QPoint reopened = title.mapToGlobal(tutorial.center().toPoint());
            mouse(title, QEvent::MouseButtonPress, reopened);
            mouse(title, QEvent::MouseButtonRelease, reopened);
            const auto tutorialIsOpen = [&] {
                return game.screen() == AppScreen::Playing && game.isStageTutorial()
                    && world.level().title == levels.stages[stage].title && world.level().goalStyle == GoalStyle::Flag;
            };
            require(tutorialIsOpen(), "Clicking the tutorial button did not open its flag tutorial");
            openChapters();
            if (stage % 2 != 0)
                tap(title, Qt::Key_Right);
            for (int row = 0; row < stage / 2; ++row)
                tap(title, Qt::Key_Down);
            require(title.highlightedButton() == stage, "Arrow keys did not highlight the expected chapter");
            tap(title, Qt::Key_T);
            require(tutorialIsOpen(), "T did not open the keyboard-selected chapter tutorial");
            require(Handwriting::isSupported(world.level().note), "Tutorial instructions contain missing glyphs");
        };
        const auto dragPaper = [&](Sheet sheet, QPointF position) {
            auto &paper = game.window(sheet);
            const QPoint local(30, 45);
            const QPoint grab = paper.mapToGlobal(local);
            const QPoint end = game.screenRect(QRectF(position, QSizeF(1, 1))).topLeft() + local;
            mouse(paper, QEvent::MouseButtonPress, grab);
            mouse(paper, QEvent::MouseMove, end);
            mouse(paper, QEvent::MouseButtonRelease, end);
            return game.fixedStep();
        };
        const auto localLeft = [&](Sheet sheet) {
            return world.player().body.left() - world.paper(sheet).worldOrigin.x();
        };
        const auto localBottom = [&] {
            return world.player().body.bottom() - world.paper(Sheet::West).worldOrigin.y();
        };
        const auto advance = [&](int ticks) {
            for (int frame = 0; frame < ticks; ++frame)
                require(game.fixedStep().reset == ResetReason::None, "Tutorial route unexpectedly reset");
        };
        const auto walk = [&](int direction, int frameLimit, const auto &done) {
            const auto moveKey = direction > 0 ? Qt::Key_D : Qt::Key_A;
            key(west, moveKey, true);
            for (int frame = 0; frame < frameLimit && !done(); ++frame)
                advance(1);
            key(west, moveKey, false);
            require(done(), QStringLiteral("Tutorial walk missed its target at x=%1, y=%2, sheet=%3")
                        .arg(world.player().body.left()).arg(world.player().body.bottom())
                        .arg(sheetIndex(world.player().owner)));
        };
        const auto jump = [&] {
            key(west, Qt::Key_Space, true);
            const auto first = game.fixedStep();
            key(west, Qt::Key_Space, false);
            require(first.jumped && first.reset == ResetReason::None, "Expected a grounded tutorial jump");
        };
        const auto finish = [&](int stage) {
            require(!game.isStageTutorial() && world.level().number == stage + 1
                        && world.level().goalStyle == levels.stages[stage].goalStyle && !world.completed(),
                    "Tutorial flag did not enter a fresh formal stage automatically");
            require(!world.ink().stamped && !world.ink().hasCarry && !world.verso().flipped,
                    "Tutorial ink or orientation leaked into the formal stage");
            tap(west, Qt::Key_R);
            advance(1);
            require(!game.isStageTutorial() && world.level().number == stage + 1,
                    "Reset in the formal stage returned to its tutorial");
        };

        openTutorial(2);
        shot("03-tutorial.png");
        advance(1);
        require(world.player().onGround && world.player().gravityDir == 1 && closeTo(localBottom(), 246),
                "03 did not spawn safely on the floor outside the lens");
        jump();
        advance(24);
        require(localBottom() > 130, "03 regular jump can bypass the gravity lift");
        advance(32);
        const auto gravityStart = world.window(Sheet::West);
        const QPointF lensPosition(gravityStart.left() + 54, world.window(Sheet::Lens).top());
        require(dragPaper(Sheet::Lens, lensPosition).reset == ResetReason::None, "03 lens drag caused a reset");
        advance(45);
        require(world.player().gravityDir == -1 && world.player().onGround && closeTo(localBottom(), 102),
                "03 lens did not lift the player to the ceiling");
        walk(1, 50, [&] { return world.player().gravityDir == 1; });
        walk(1, 40, [&] { return !game.isStageTutorial(); });
        finish(2);
        shot("03-formal.png");

        openTutorial(5);
        shot("06-tutorial.png");
        advance(1);
        require(world.player().onGround && closeTo(localBottom(), 214) && world.laserSegments().size() == 1
                    && world.laserSegments().front().lethal, "06 did not spawn safely beside a live red beam");
        key(west, Qt::Key_D, true);
        ResetReason reset = ResetReason::None;
        for (int frame = 0; frame < 60 && reset == ResetReason::None; ++frame)
            reset = game.fixedStep().reset;
        key(west, Qt::Key_D, false);
        require(reset == ResetReason::Laser && game.isStageTutorial(), "06 red beam did not reset the player");
        const QPoint top = west.mapToGlobal(QPoint(west.width() / 2, 2));
        const QPoint cropped = top + QPoint(0, qRound(90 * game.displayScale()));
        mouse(west, QEvent::MouseButtonPress, top);
        mouse(west, QEvent::MouseMove, cropped);
        mouse(west, QEvent::MouseButtonRelease, cropped);
        advance(1);
        require(closeTo(world.paper(Sheet::West).cropRect.top(), 90) && world.laserSegments().isEmpty(),
                "06 dragging the top edge did not cut off the laser");
        walk(1, 90, [&] { return !game.isStageTutorial(); });
        finish(5);
        shot("06-formal.png");

        openTutorial(6);
        shot("07-tutorial.png");
        const auto stamp = [&] {
            const QRectF wRect = world.window(Sheet::West);
            dragPaper(Sheet::East, QPointF(wRect.right(), wRect.top()));
            require(dragPaper(Sheet::Trace, QPointF(wRect.left() + 394.0, wRect.top() + 8.0)).inkAction == InkAction::Captured,
                    "07 failed to pick up cross-window ┗ ink");
            const QPointF carryOff = world.ink().carryLocalRect.topLeft();
            require(dragPaper(Sheet::Trace, QPointF(wRect.left() + 136.0 - carryOff.x(), wRect.top() + 114.0 - carryOff.y())).inkAction
                        == InkAction::Stamped,
                    "07 failed to free-stamp its ┗ platform");
            dragPaper(Sheet::Trace, QPointF(680, 120));
        };
        stamp();
        tap(west, Qt::Key_R);
        advance(1);
        require(game.isStageTutorial() && !world.ink().stamped, "07 tutorial reset did not clear the stamp");
        stamp();
        walk(1, 120, [&] { return localLeft(Sheet::West) >= 254; });
        jump();
        advance(16);
        walk(-1, 24, [&] { return localLeft(Sheet::West) <= 206; });
        advance(24);
        require(world.player().onGround && localBottom() < 190.0 && localBottom() > 160.0,
                "07 did not land on the tutorial's printed ┗ platform");
        walk(1, 24, [&] { return localLeft(Sheet::West) >= 236; });
        jump();
        walk(1, 90, [&] { return !game.isStageTutorial(); });
        finish(6);
        shot("07-formal.png");

        openTutorial(7);
        shot("08-tutorial.png");
        const auto flip = [&] {
            const auto crease = world.window(Sheet::Hub);
            dragPaper(Sheet::East, QPointF(crease.left() - world.window(Sheet::East).width(), crease.top()));
            tap(west, Qt::Key_F);
            require(game.fixedStep().versoAction == VersoAction::Flipped && world.verso().flipped,
                    "08 failed to flip the empty tutorial window");
        };
        flip();
        tap(west, Qt::Key_R);
        advance(1);
        require(game.isStageTutorial() && !world.verso().flipped, "08 tutorial reset did not restore the page orientation");
        flip();
        const auto start = world.window(Sheet::West);
        dragPaper(Sheet::East, QPointF(start.right(), start.top() + 188.0 - 240.0));
        walk(1, 140, [&] { return world.player().owner == Sheet::East && localLeft(Sheet::East) >= 48; });
        const qreal height = world.window(Sheet::East).top();
        dragPaper(Sheet::Hub, QPointF(316, height));
        dragPaper(Sheet::East, QPointF(world.window(Sheet::Hub).right(), world.window(Sheet::Hub).top()));
        walk(-1, 145, [&] { return !game.isStageTutorial(); });
        finish(7);
        shot("08-formal.png");
        openChapters();
        require(title.finishedCount() == 0, "Completing tutorials stamped formal chapters");

        out << "PASS formal cards, independent tutorial hover, mouse and T activation, gravity lift, laser cutoff, ink stamp and page flip,"
               " immediate formal transitions,"
               " phase-preserving reset, and chapter stamps reserved for formal completion\nVERIFY_INTEGRATED_OK\n";
        return 0;
    } catch (const std::exception &error) {
        out << "VERIFY_INTEGRATED_FAIL " << error.what() << Qt::endl;
        return 1;
    }
}

int verify(const QString &destination, bool runPerf = true)
{
    const QDir directory(destination);
    QFile log(directory.filePath(QStringLiteral("verify.log")));
    if (!QDir().mkpath(directory.absolutePath()) || !log.open(QIODevice::WriteOnly | QIODevice::Unbuffered))
        return 1;
    QTextStream out(&log);
    const auto levels = loadLevels(QCoreApplication::applicationDirPath());
    if (!SketchPainter::supportsInterface() || levels.stages.size() != stageCount) {
        out << "VERIFY_FAIL interface glyphs or eight level definitions unavailable" << Qt::endl;
        return 1;
    }

    out << "Platform " << QApplication::platformName() << ", DPR " << QApplication::primaryScreen()->devicePixelRatio()
        << ", logical desktop " << QApplication::primaryScreen()->availableGeometry().size().width() << 'x'
        << QApplication::primaryScreen()->availableGeometry().size().height()
        << ", native gameplay area 853x440, level data " << levels.source << Qt::endl;
    auto nativeLevels = levels;
    nativeLevels.stages.resize(nativeStageCount);
    bool passed = true;
    const auto test = [&](const char *name, const auto &run) {
        try {
            run();
        } catch (const std::exception &exception) {
            passed = false;
            out << "VERIFY_FAIL " << name << "  " << exception.what() << Qt::endl;
        }
    };
    test("runtime and data", [&] {
        require(QApplication::platformName() == QStringLiteral("windows"), "verification requires the qwindows platform");
        const auto packaged = QDir(QCoreApplication::applicationDirPath()).filePath("levels/windows_levels.json");
        require(QDir::cleanPath(levels.source) == QDir::cleanPath(packaged), "verification did not load shipped data");
        QFile external(packaged);
        QFile embedded(QStringLiteral(":/levels/windows_levels.json"));
        require(external.open(QIODevice::ReadOnly) && embedded.open(QIODevice::ReadOnly),
                "could not open external and embedded level data");
        const QByteArray json = external.readAll();
        require(json == embedded.readAll(), "external and embedded level data differ");
        verifyNotes(levels, json, QCoreApplication::applicationDirPath());
        out << "PASS runtime  qwindows, shipped JSON equals embedded JSON" << Qt::endl;
        out << "PASS notes  empty original chapter 2-6 hints in shipped data and embedded fallback" << Qt::endl;
    });
    test("crop and layout boundaries", [&] {
        verifySpikeBounds();
        verifyLayout(nativeLevels);
        out << "PASS geometry  4x4 threshold, 2px gap, 48px overlap, layout 853x440 to 2560x1440" << Qt::endl;
    });
    test("orthogonal seams and recovery", [&] { verifySeamAxes(out); });
    test("audio and vfx", [&] {
        require(SoundEngine::selfTest(), "SoundEngine multi-voice synthesis or mixer self-test failed");
        WorldSimulation world;
        world.start(levels.stages[1], placeLevel(levels.stages[1], workSize));
        SketchVfx vfx;
        vfx.resetForStage(world, true);
        require(vfx.pageTurnProgress() > 0.9 && vfx.bannerAlpha() <= 0.05, "initial stage transition state wrong");
        StepEvents fakeJump;
        fakeJump.jumped = true;
        const auto oldLayout = world.layout();
        vfx.observe(world, fakeJump, world.seams(), oldLayout, world.player().body.center(),
                    world.player().gravityDir, {}, {}, {});
        require(!vfx.particles().isEmpty() && vfx.bannerAlpha() > 0.0,
                "SketchVfx did not spawn jump dust/scrap particles or advance stage banner");
        // Stage 2 starts with West and East separated by 18px (< 52px preview range), so nearSeams must trigger!
        require(!vfx.nearSeams().isEmpty(), "SketchVfx did not detect proximity seam preview on Stage 2");
        out << "PASS audio+vfx  14 synthesized SFX cues, multi-voice mixer, page-turn/banner and seam proximity preview verified" << Qt::endl;
    });
    test("painted labels", [&] { verifyPaintedLabels(levels, out); });
    test("painted cover", [&] { verifyPaintedCover(levels, out); });
    test("glyph repertoire", [&] { verifyRepertoire(directory, out); });
    test("external glyph fallback", [&] { verifyGlyphFallback(directory, out); });

    test("pause card", [&] { verifyPause(levels, directory, out); });
    test("title navigation", [&] { verifyTitle(levels, directory, out); });
    test("completion navigation", [&] { verifyCompletionNavigation(levels, out); });
    {
        Run run(nativeLevels);
        run.recordSteps = true;
        test("stage 1 crop labels", [&] { verifyCropLabels(run, out); });
        test("Stage 1", [&] { verifyCrop(run, directory, out); });
        test("Stage 2", [&] { verifyFold(run, directory, out); });
        test("Stage 3", [&] { verifyWindows(run, directory, out); });
        test("gate closure", [&] { verifyGateClosure(run, out); });
        test("Stage 4", [&] { verifyScale(run, directory, out); });
        test("Stage 5", [&] { verifyMirror(run, directory, out); });
        test("Stage 6", [&] { verifyHub(run, directory, out); });
        test("native controls", [&] { verifyControls(run, out); });
        test("fixed step batches", [&] { verifyStepBatches(nativeLevels, run.recorded, out); });
    }
    test("raster cache", [&] { verifyRasterCache(levels, out); });
    test("external BGM", [&] { verifyExternalBgm(levels, out); });
    test("capture readback", [&] {
        const auto readBack = [&](const auto &names) {
            for (const auto *filename : names) {
                const QImage capture(directory.filePath(QLatin1String(filename)), "PNG");
                require(capture.size() == captureSize, QStringLiteral("missing or invalid capture ") + QLatin1String(filename));
            }
        };
        readBack(shotNames);
        readBack(newShotNames);
        out << "PASS captures  " << shotNames.size() + newShotNames.size() << " readable 1280x720 PNGs" << Qt::endl;
    });
    if (runPerf)
        test("render perf", [&] { verifyRenderPerf(levels, out); });
    out << (passed ? "VERIFY_OK" : "VERIFY_FAIL") << Qt::endl;
    if (out.status() != QTextStream::Ok || !log.flush())
        return 1;
    return passed ? 0 : 1;
}
}

int exportAppIcon(const QString &icoPath)
{
    QList<QByteArray> pngs;
    const std::array<int, 7> sizes{16, 24, 32, 48, 64, 128, 256};
    for (int sz : sizes) {
        QByteArray bytes;
        QBuffer buf(&bytes);
        buf.open(QIODevice::WriteOnly);
        if (!SketchPainter::renderAppIcon(sz).save(&buf, "PNG"))
            return 1;
        pngs.append(bytes);
    }
    const QFileInfo info(icoPath);
    if (!QDir().mkpath(info.absolutePath()))
        return 1;
    QFile file(icoPath);
    if (!file.open(QIODevice::WriteOnly))
        return 1;
    QDataStream out(&file);
    out.setByteOrder(QDataStream::LittleEndian);
    out << quint16(0) << quint16(1) << quint16(sizes.size());
    quint32 offset = 6u + 16u * quint32(sizes.size());
    for (size_t i = 0; i < sizes.size(); ++i) {
        const quint8 dim = sizes[i] >= 256 ? 0 : quint8(sizes[i]);
        const quint32 len = quint32(pngs[int(i)].size());
        out << dim << dim << quint8(0) << quint8(0) << quint16(1) << quint16(32) << len << offset;
        offset += len;
    }
    for (const QByteArray &bytes : pngs)
        file.write(bytes);
    return file.flush() ? 0 : 1;
}

int main(int argc, char *argv[])
{
    const int argumentCount = argc;
    QApplication app(argc, argv);
    app.setApplicationName(PaperCopy::product.toString());
    app.setWindowIcon(SketchPainter::appIcon());
    const QStringList arguments = app.arguments();
    if (arguments.size() == 3 && arguments.at(1) == QStringLiteral("--export-icon"))
        return exportAppIcon(arguments.at(2));
    if (arguments.contains(QStringLiteral("--verify"))) {
        if (argumentCount != 3 || arguments.size() != 3 || arguments.at(1) != QStringLiteral("--verify")
            || arguments.at(2) == QStringLiteral("--verify") || arguments.at(2).trimmed().isEmpty())
            return 2;
        return verify(arguments.at(2), true);
    }
    if (argumentCount == 3 && arguments.size() == 3 && arguments.at(1) == QStringLiteral("--verify-quick")
        && !arguments.at(2).trimmed().isEmpty()) {
        return verify(arguments.at(2), false);
    }
    if (arguments.size() == 3 && arguments.at(1) == QStringLiteral("--verify-ink"))
        return verifyInk(arguments.at(2));
    if (arguments.size() == 3 && (arguments.at(1) == QStringLiteral("--verify-borrow")
                                  || arguments.at(1) == QStringLiteral("--verify-single-print")))
        return verifyBorrowStep(arguments.at(2));
    if (arguments.size() == 3 && arguments.at(1) == QStringLiteral("--verify-verso"))
        return verifyVerso(arguments.at(2));
    if (arguments.size() == 3 && arguments.at(1) == QStringLiteral("--verify-verso-stairs"))
        return verifyVersoStairs(arguments.at(2));
    if (arguments.size() == 3 && arguments.at(1) == QStringLiteral("--verify-verso-finale"))
        return verifyVersoFinale(arguments.at(2));
    if (arguments.size() == 3 && (arguments.at(1) == QStringLiteral("--verify-tutorials")
                                  || arguments.at(1) == QStringLiteral("--verify-integrated")))
        return verifyIntegratedTutorials(arguments.at(2));
    const auto levels = loadLevels(app.applicationDirPath());
    if (!SketchPainter::supportsInterface() || levels.stages.size() != stageCount) {
        qCritical() << "Interface glyphs or eight level definitions unavailable";
        return 1;
    }
    GameController controller(levels);
    if (arguments.size() == 2 && (arguments.at(1) == QStringLiteral("--ink-tutorial")
                                  || arguments.at(1) == QStringLiteral("--ink-prototype")))
        controller.startInkPrototype();
    else if (arguments.size() == 2 && (arguments.at(1) == QStringLiteral("--borrow-step")
                                       || arguments.at(1) == QStringLiteral("--single-print")))
        controller.startInkPrototype(true, true);
    else if (arguments.size() == 2 && arguments.at(1) == QStringLiteral("--verso"))
        controller.startVerso();
    else if (arguments.size() == 2 && arguments.at(1) == QStringLiteral("--verso-stairs"))
        controller.startVersoStairs();
    else if (arguments.size() == 2 && arguments.at(1) == QStringLiteral("--verso-finale"))
        controller.startVersoFinale();
    else
        controller.start();
    return app.exec();
}
