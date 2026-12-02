#include "core/LevelLoader.h"
#include "physics/WorldSimulation.h"
#include "render/SketchPainter.h"
#include "ui/BackdropWindow.h"
#include "ui/GameController.h"
#include "ui/PaperWindow.h"
#include "ui/TitleWindow.h"

#include <QAbstractButton>
#include <QApplication>
#include <QDataStream>
#include <QDebug>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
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
#include <mmsystem.h>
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
    static void useReference(GameController &game) { game.m_legacyRendering = true; }
    static void enableClock(GameController &game) { game.m_animate = true; }
    static void stopClock(GameController &game) { game.stopClock(); }
    static SoundEngine &sound(GameController &game) { return game.m_sound; }
    static void playStageEffects(GameController &game) { game.m_vfx.resetForStage(game.m_world, true); }
};

namespace {
const QSize workSize(853, 440);
const QSize captureSize(1280, 720);
constexpr std::array shotNames{
    "01_crop.png", "02_lift.png", "03_fold.png", "04_suspend.png",
    "05_windows.png", "06_scale.png", "07_mirror.png", "08_hub.png"
};
constexpr std::array newShotNames{
    "00_title.png", "00_chapters.png", "00_glyph_sheet.png", "08_journal.png"
};

void require(bool condition, const QString &message)
{
    if (!condition)
        throw std::runtime_error(message.toStdString());
}

class TextAudit final : public QPaintDevice {
public:
    explicit TextAudit(const QSize &size) : m_size(size) {}

    QPaintEngine *paintEngine() const override { return &m_engine; }
    int systemTextCalls() const { return m_engine.textCalls; }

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
        Engine() : QPaintEngine(AllFeatures) {}
        Type type() const override { return User; }
        bool begin(QPaintDevice *) override { return true; }
        bool end() override { return true; }
        void updateState(const QPaintEngineState &) override {}
        void drawPixmap(const QRectF &, const QPixmap &, const QRectF &) override {}
        void drawPath(const QPainterPath &) override {}
        void drawPolygon(const QPointF *, int, PolygonDrawMode) override {}
        void drawTextItem(const QPointF &, const QTextItem &) override { ++textCalls; }
        int textCalls = 0;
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

void assertJournal(QDialog &journal, const Levels &levels, const QSet<int> &finished, qreal scale)
{
    const QSize logical = SketchPainter::journalSize();
    const QSize expectedSize(qRound(logical.width() * scale), qRound(logical.height() * scale));
    require(journal.windowTitle() == QStringLiteral("The World in Windows")
            && journal.windowFlags().testFlag(Qt::FramelessWindowHint) && journal.isModal()
            && QApplication::activeModalWidget() == &journal && journal.size() == expectedSize,
            "journal title, frameless geometry or active modality is wrong");
    TextAudit device(journal.size());
    QPainter painter(&device);
    Handwriting::Audit ink;
    journal.render(&painter);
    painter.end();
    QStringList expected{QStringLiteral("The World in Windows"),
                         QStringLiteral("%1/%2").arg(finished.size()).arg(levels.stages.size())};
    for (qsizetype i = 0; i < levels.stages.size(); ++i) {
        expected.append(finished.contains(i) ? QStringLiteral("✓") : QStringLiteral("○"));
        expected.append(levels.stages[i].title);
    }
    if (finished.size() == levels.stages.size() && !levels.stages.isEmpty())
        expected.append(QStringLiteral("完结"));
    expected << QStringLiteral("返回主页") << QStringLiteral("再玩一次");
    assertPainted(device, ink, expected, "journal");
    const auto &records = ink.records();
    const qreal buttonTop = SketchPainter::journalButtonRect(0).top() * scale;
    QList<QRectF> entries;
    for (qsizetype stage = 0; stage < levels.stages.size(); ++stage) {
        const auto &mark = records[2 + stage * 2].inkBounds;
        const auto &name = records[3 + stage * 2].inkBounds;
        const QRectF entry = mark.united(name);
        require(mark.right() < name.left() && QRectF(journal.rect()).contains(entry)
                && entry.bottom() < buttonTop + 1.0,
                "journal marks and chapter names overlap or clip");
        for (const auto &previous : entries)
            require(!entry.intersects(previous), "journal chapter entries overlap");
        entries.append(entry);
    }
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
    require(game.screen() == screen && game.titleWindow().isVisible() && !game.physicsRunning(),
            "title screen, visibility or paused timer is wrong");
    for (const auto sheet : sheets)
        require(!game.window(sheet).isVisible(), "paper is still visible behind the title");
    assertFocus(game.titleWindow());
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
        if (edge == Qt::RightEdge)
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
        movePaper(Sheet::East, {west.right() + 16, origin().y() + dy});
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
    const auto &mezzanine = run.world().level().page(Sheet::West);
    const QRectF wall(446, 0, 18, 124);
    const QRectF floorBoard(446, 124, 194, 16);
    const auto &button = mezzanine.buttons.front().rect;
    run.check(mezzanine.platforms.contains(wall) && mezzanine.platforms.contains(floorBoard)
              && button.left() >= wall.right() && closeTo(button.bottom(), floorBoard.top()),
              "mezzanine wall, floor and button no longer align");
    for (const auto action : PaperWindow::cornerActions) {
        run.check(!PaperWindow::cornerButton(run.paper().size(), action).intersects(wall),
                  "mezzanine wall overlaps a corner control");
    }
    run.bottom(170);
    run.walk(1, [&] { return run.player().right() >= 438; }, "could not approach mezzanine wall");
    run.ticks(19, 0, true);
    run.ticks(10, 1);
    run.check(closeTo(run.player().right(), wall.left()) && run.player().bottom() < floorBoard.top(),
              "player crossed the mezzanine wall");
    run.ticks(55, 1);
    tap(run.paper(), Qt::Key_Space);
    run.step();
    run.check(run.player().left() > wall.right() && closeTo(run.player().top(), floorBoard.bottom())
              && !run.world().pressed("A"), "player entered mezzanine from below");

    run.stage(1);
    run.walk(1, [&] { return run.player().left() >= 107; }, "cliff approach");
    const qreal floor = run.player().bottom();
    qreal apex = floor;
    key(run.paper(), Qt::Key_Right, true);
    tap(run.paper(), Qt::Key_Space);
    for (int i = 0; i < 52; ++i) {
        run.step();
        apex = qMin(apex, run.player().bottom());
    }
    key(run.paper(), Qt::Key_Right, false);
    run.check(closeTo(floor - apex, 91.85) && run.player().right() <= 136 && closeTo(run.player().bottom(), 380),
              "unassisted jump or underpass bypassed the solid cliff");

    run.bottom(224);
    run.check(closeTo(run.player().bottom(), 224), "window bottom did not lift player");
    run.walk(1, [&] { return run.player().left() >= 294; }, "could not cross the cliff");
    run.bottom(329);
    run.ticks(55);
    run.check(closeTo(run.player().bottom(), 329), "3px spike should be harmless");
    run.check(run.bottom(330, true).reset == ResetReason::Spikes, "exactly 4px spike should be lethal during the sweep");

    run.bottom(224);
    run.walk(1, [&] { return run.player().left() >= 294; }, "could not reach cut-spike bridge");
    run.bottom(322);
    run.ticks(50);
    run.check(closeTo(run.player().bottom(), 322), "extending the bottom did not release support");
    run.walk(1, [&] { return run.player().left() >= 474; }, "failed to cross the cropped pit");
    run.bottom(380);
    run.ticks(34);
    run.check(closeTo(run.player().bottom(), 360), "did not drop through the 58px opening");
    run.ticks(36, 1);
    run.check(run.player().right() <= 518 && !run.world().pressed("A") && !run.world().completed(),
              "closed gate allowed entry");
    const QPointF origin = run.origin();
    run.drag(Sheet::West, {637, 185}, {-86, 0});
    run.check(run.origin() == origin && closeTo(run.crate().right(), 554) && run.world().pressed("A"),
              "right edge did not sweep the separated crate onto A");
    const auto croppedBand = PaperWindow::cornerButton(run.paper().size(), CornerAction::Home)
        .united(PaperWindow::cornerButton(run.paper().size(), CornerAction::Quit));
    run.check(croppedBand.intersects(wall), "cropped band no longer crosses the wall in the intended route");
    for (const auto action : PaperWindow::cornerActions) {
        const QPoint center = PaperWindow::cornerButton(run.paper().size(), action).center().toPoint();
        assertHit(run.paper(), center);
        mouse(run.paper(), QEvent::MouseMove, run.paper().mapToGlobal(center));
        run.check(run.paper().cursor().shape() == Qt::PointingHandCursor, "cropped corner control did not get a hit");
        run.check(!PaperWindow::resizeEdges(run.paper().size(), center, Qt::LeftEdge | Qt::RightEdge
                                             | Qt::TopEdge | Qt::BottomEdge),
                  "cropped corner control center hits a resize edge");
    }
    run.drag(Sheet::West, {551, 185}, {86, 0});
    run.finish();
    shot(directory, run);
    out << "PASS Stage 1  clear controls, sealed mezzanine, jump rise " << floor - apex
        << " px, solid cliff, live 3/4 px cutoff, bridge, drop and edge-pushed crate" << Qt::endl;
}

void liftCrate(Run &run)
{
    run.ticks(30, 1);
    run.check(closeTo(run.player().bottom(), 400) && run.player().right() <= 160, "shaft floor approach failed");
    run.ticks(44, 1, true);
    run.check(closeTo(run.player().bottom(), 368), "could not jump out of the first-floor shaft");
    run.walk(1, [&] { return run.player().right() >= run.crate().left() - 0.5; }, "could not reach first-floor crate");
    run.ticks(32, 1, true);
    run.ticks(20);
    run.check(run.player().left() > run.crate().right(), "could not jump to far side of first-floor crate");
    run.walk(-1, [&] { return run.crate().left() <= 88; }, "could not push crate into shaft");
    run.ticks(25);
    run.check(closeTo(run.player().bottom(), 400) && closeTo(run.crate().bottom(), 400), "both bodies must be in shaft");
    run.bottom(248);
    run.check(closeTo(run.player().bottom(), 248) && closeTo(run.crate().bottom(), 248), "elevator did not carry both bodies");
    run.ticks(29, -1, true);
    run.ticks(24);
    run.check(run.player().right() < run.crate().left() && closeTo(run.player().bottom(), 248), "could not get behind lifted crate");
    run.walk(1, [&] { return run.crate().left() >= 476; }, "could not place crate on second-floor button");
    run.check(run.world().pressed("A"), "second-floor crate did not open gate");
}

void verifyLift(Run &run, const QDir &directory, QTextStream &out)
{
    run.stage(2);
    run.ticks(30, 1);
    run.ticks(44, 1, true);
    run.check(closeTo(run.player().bottom(), 368), "direct jump failed to reach first floor");
    run.walk(1, [&] { return run.player().right() >= run.crate().left() - 0.1; }, "first-floor crate approach");
    run.ticks(42, 0, true);
    run.check(closeTo(run.crate().bottom(), 368) && !run.world().pressed("A"), "crate bypassed the lift");

    run.stage(2);
    liftCrate(run);
    run.bottom(238);
    run.check(!run.world().pressed("A") && closeTo(run.crate().bottom(), 238), "over-lift did not dislodge crate and reclose gate");
    const auto overLift = run.bottom(215, true);
    run.check(overLift.reset == ResetReason::Crush && !run.world().pressed("A")
              && closeTo(run.crate().left(), 420) && closeTo(run.crate().bottom(), 368),
              "less than 32px under the third floor did not safely reset the dislodged crate");

    run.stage(2);
    liftCrate(run);
    run.walk(-1, [&] { return run.player().left() <= 132; }, "failed to return to lift shaft");
    run.check(run.world().pressed("A") && closeTo(run.player().bottom(), 248), "crate did not hold the gate while returning");
    run.ticks(19, 0, true);
    run.check(run.player().bottom() < 164, "84px reach is above the jump apex");
    run.ticks(30, 1);
    run.check(closeTo(run.player().bottom(), 164) && run.world().pressed("A")
              && closeTo(run.world().paper(Sheet::West).cropRect.bottom(), 248), "third-floor jump disturbed the crate");
    run.finish();
    shot(directory, run);
    out << "PASS Stage 2  first-floor crate needs lift, over-lift recloses A and y=215 safely resets, y=248 permits 84px jump and flag" << Qt::endl;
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
    verifyReverse(run, 3);
    run.stage(3);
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
    run.stage(3);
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
    out << "PASS Stage 3  reverse wall, interrupted player and crate seams, +120 px transport, refold and flag" << Qt::endl;
}

void suspendPosition(Run &run)
{
    run.stage(4);
    run.walk(1, [&] { return run.crate().left() >= 221; }, "could not push crate beneath ceiling slot");
    run.walk(-1, [&] { return run.player().left() <= 162; }, "could not back out of lens column");
}

void verifyWideLens(Run &run, QTextStream &out)
{
    suspendPosition(run);
    auto &paper = run.paper(Sheet::Lens);
    run.check(paper.size() == QSize(210, 308), "unexpected initial Lens size in Stage 4");
    run.drag(Sheet::Lens, {45, paper.height() - 3}, {0, -100});
    run.movePaper(Sheet::Lens, run.origin() + QPointF(196, 0));
    const auto &page = run.world().level().page(Sheet::West);
    const auto lens = run.world().window(Sheet::Lens);
    const QRectF rightSpikes = page.spikes[1].rect;
    run.check(paper.size() == QSize(210, 304)
              && lens.contains(page.buttons.front().rect.translated(run.origin()))
              && lens.intersects(rightSpikes.translated(run.origin()))
              && lens.bottom() >= run.world().player().body.center().y(),
              "wide Lens did not span the ceiling button, right spikes and floor-height center");
    run.ticks(62);
    run.check(closeTo(run.crate().top(), 0) && run.world().pressed("A"),
              "crate did not open A before the wide Lens crossing");

    ResetReason reset = ResetReason::None;
    QRectF beforeImpact;
    int gravityBeforeImpact = 1;
    key(run.paper(), Qt::Key_Right, true);
    for (int tick = 0; tick < 100 && reset == ResetReason::None && !run.world().completed(); ++tick) {
        beforeImpact = run.player();
        gravityBeforeImpact = run.world().player().gravityDir;
        reset = run.step(true).reset;
    }
    key(run.paper(), Qt::Key_Right, false);
    run.check(reset == ResetReason::Spikes && !run.world().completed()
              && gravityBeforeImpact == -1
              && beforeImpact.right() > rightSpikes.left() && beforeImpact.left() < rightSpikes.right()
              && beforeImpact.top() >= rightSpikes.bottom() && beforeImpact.top() < rightSpikes.bottom() + 16,
              "player did not hit the right ceiling spikes while running through the 210px Lens");
    out << "PASS Stage 4 wide Lens guard  210x304 Lens opens A with the crate, player hits right ceiling spikes at x="
        << beforeImpact.left() << " and respawns" << Qt::endl;
}

void verifySuspend(Run &run, const QDir &directory, QTextStream &out)
{
    suspendPosition(run);
    run.lensWidth(88);
    run.movePaper(Sheet::Lens, run.origin() + QPointF(196, 0));
    run.ticks(62);
    run.check(closeTo(run.crate().top(), 0) && run.world().pressed("A"), "narrow Lens did not hang crate on A");
    run.walk(1, [&] { return run.player().left() >= 289; }, "could not reach the edge of the left platform");
    run.ticks(57);
    run.check(closeTo(run.player().bottom(), 306) && run.player().left() < 290, "player did not settle at pit lip");
    const auto failedJump = run.ticks(55, 1, true, true);
    run.check(failedJump == ResetReason::Spikes, "jump crossed the 188px uncut spike pit");

    suspendPosition(run);
    run.lensWidth(88);
    run.movePaper(Sheet::Lens, run.origin() + QPointF(196, 0));
    run.ticks(62);
    run.check(run.world().pressed("A"), "narrow lens failed on retry");
    run.walk(1, [&] { return run.player().left() >= 286; }, "could not reach bridge lip");
    run.check(run.player().bottom() < 306 && run.world().player().gravityDir == 1,
              "player did not lift and exit the narrow Lens");
    run.ticks(65);
    run.check(closeTo(run.player().bottom(), 306) && run.world().pressed("A"),
              "player did not land at the bridge lip while the crate held A");
    run.bottom(306);
    run.finish();
    shot(directory, run);
    out << "PASS Stage 4  188px pit defeats jump, 88px Lens opens A, y=306 bridge reaches flag" << Qt::endl;
}

void verifyGateClosure(Run &run, QTextStream &out)
{
    suspendPosition(run);
    run.lensWidth(88);
    run.movePaper(Sheet::Lens, run.origin() + QPointF(196, 0));
    run.ticks(62);
    run.bottom(306);
    run.walk(1, [&] { return run.player().right() > 518; }, "could not enter the open gate");
    run.check(run.world().pressed("A") && run.player().left() < 518, "player did not overlap gate");
    run.movePaper(Sheet::Lens, run.origin() + QPointF(560, 0));
    run.ticks(30);
    run.check(!run.world().pressed("A") && closeTo(run.player().right(), 518),
              "closing gate did not return the player to the same side");
    out << "PASS gate  releasing A safely pushes the player back to the approach side" << Qt::endl;
}

void verifyWindows(Run &run, const QDir &directory, QTextStream &out)
{
    verifyReverse(run, 5);
    run.stage(5);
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
    run.check(QApplication::activeModalWidget() == nullptr, "stage 5 opened the finale journal");
    out << "PASS Stage 5  853x440 layout, reverse wall, y=260 transport, fixed Lens through refold and flag" << Qt::endl;
}

void verifyJournal(Run &run, const Levels &levels, const QDir &directory)
{
    QDialog *journal = nullptr;
    for (auto *widget : QApplication::topLevelWidgets()) {
        auto *dialog = qobject_cast<QDialog *>(widget);
        if (dialog && dialog->isVisible() && dialog->windowTitle() == QStringLiteral("The World in Windows"))
            journal = dialog;
    }
    run.check(journal != nullptr, "Windows journal did not show the eight completed stages");
    assertFocus(*journal);
    assertJournal(*journal, levels, {0, 1, 2, 3, 4, 5, 6, 7}, run.game.displayScale());
    saveCapture(directory, newShotNames[3], run.game.journalPreview(captureSize));
    tap(*QApplication::focusWidget(), Qt::Key_Escape);
    assertTitle(run.game, AppScreen::TitleHome);
    require(!journal->isVisible() && run.game.titleWindow().buttonText(0) == QStringLiteral("开始游戏"),
            "journal Esc left a dialog or resumed a completed game");
    run.game.start(false);
}

void verifyScale(Run &run, const QDir &directory, QTextStream &out)
{
    run.stage(6);
    run.check(run.crop(Sheet::West, Qt::RightEdge, 452, true).reset == ResetReason::Spikes,
              "closed attic chute let the premature right crop bypass the spike");
    run.crop(Sheet::West, Qt::RightEdge, 566);
    run.crop(Sheet::West, Qt::RightEdge, 620);
    run.check(closeTo(run.crate(1).left(), 534) && closeTo(run.crate().left(), 528),
              "small crop did not free only the lower crate");
    run.crop(Sheet::West, Qt::BottomEdge, 370);
    // Match the ledges so a rolling crate can traverse both lips of the cropped pit.
    run.crop(Sheet::West, Qt::BottomEdge, 368);
    run.ticks(132, 1);
    run.ticks(25, 1, true);
    run.ticks(25);
    run.ticks(170, -1);
    run.check(run.world().pressed("B") && !run.world().pressed("A"), "lower crate did not open the attic chute");
    run.crop(Sheet::West, Qt::RightEdge, 470);
    run.ticks(48);
    run.check(run.world().pressed("A") && closeTo(run.crate().left(), 438) && closeTo(run.crate().bottom(), 260),
              "attic crate did not fall through the chute onto A");

    run.ticks(40, -1);
    run.ticks(28, -1, true);
    run.ticks(20);
    run.check(!run.world().pressed("B") && run.crate(1).right() < 124 && run.player().right() < 124,
              "lower crate and player did not enter the lift shaft");
    run.crop(Sheet::West, Qt::BottomEdge, 0);
    run.check(closeTo(run.world().paper(Sheet::West).cropRect.bottom(), 260) && run.world().pressed("A"),
              "requested over-lift moved the border above Floor 2 or released A");
    run.ticks(22, 0, true);
    run.check(run.player().bottom() > 148 && run.player().bottom() < 169,
              "a jump from the lift floor alone reached Floor 3");
    run.ticks(24);
    run.ticks(31, 1);
    run.ticks(6, 0, true);
    run.ticks(8, 1);
    run.ticks(32);
    run.check(closeTo(run.player().bottom(), run.crate(1).top()), "player did not land on the stepping crate");
    run.ticks(15, 0, true);
    run.finish();
    shot(directory, run);
    out << "PASS Stage 6  attic spike guard, chute to A, y=260 over-lift stop, crate-only stair and flag" << Qt::endl;
}

void verifyMirror(Run &run, const QDir &directory, QTextStream &out)
{
    run.stage(7);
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
    run.ticks(5, -1);
    run.ticks(10, 0, true);
    run.ticks(3, 1);
    run.ticks(34);
    run.check(closeTo(run.player().bottom(), 122), "player missed the first stair");
    run.ticks(10, 0, true);
    run.ticks(5, 1);
    run.ticks(34);
    run.check(closeTo(run.player().bottom(), 62), "player missed the upper stair");
    run.ticks(15, 0, true);
    run.check(run.world().player().owner == Sheet::East && run.player().bottom() < 190,
              "jump did not transfer vertically into East above its landing");
    run.finish();
    shot(directory, run);
    out << "PASS Stage 7  uncroppable floor, lethal uncut ceiling, horizontal crate transfer,"
           " Lens-held A, vertical player transfer and flag" << Qt::endl;
}

void verifyHub(Run &run, const Levels &levels, const QDir &directory, QTextStream &out)
{
    run.stage(8);
    const auto hub = [&](qreal x, qreal y) { run.place(Sheet::Hub, {x, y}); };
    const auto lift = [&](qreal bottom) { run.crop(Sheet::Hub, Qt::BottomEdge, bottom); };
    run.place(Sheet::West, {210, 218});
    hub(430, 226);
    run.ticks(86, 1);
    run.ticks(24);
    run.check(run.world().player().owner == Sheet::Hub && closeTo(run.player().bottom(), 200),
              "player did not enter the Hub lift shaft");
    run.ticks(22, 0, true);
    run.check(run.player().bottom() > 68, "jump from the unraised shaft reached the upper shelf");
    run.ticks(24);
    lift(68);
    run.check(closeTo(run.player().bottom(), 68), "Hub bottom failed to lift the player");
    hub(141, 76);
    run.ticks(42, 1);
    run.ticks(48, 1, true);
    run.check(run.world().player().owner == Sheet::North && closeTo(run.player().right(), 72)
              && !run.world().pressed("B") && !run.world().completed(), "North allowed a jump past closed Gate B");
    run.ticks(31, -1);

    // Approach the upper crate from the left. The short ceiling limits a jump across the spike from the right.
    hub(50, 150);
    run.ticks(20, 1);
    hub(30, 224);
    run.ticks(14, 1, true);
    run.check(run.world().player().owner == Sheet::West && closeTo(run.player().bottom(), 42),
              "upper left dock did not put the player on the crate");
    run.ticks(26);
    run.ticks(9, 1);
    run.ticks(20);
    run.ticks(39, -1);
    run.check(run.world().crate(0).owner == Sheet::Hub, "upper crate did not enter Hub on the left seam");
    hub(30, 332);
    run.ticks(5, 0, true);
    run.ticks(24, -1);
    run.ticks(20);
    run.ticks(98, 1);
    run.check(run.world().crate(0).owner == Sheet::West && run.world().pressed("A"),
              "first crate did not hold A on West's ground floor");

    run.ticks(66, -1);
    run.place(Sheet::East, {610, 218});
    hub(430, 332);
    run.check(run.world().seams().size() == 2, "Hub did not stitch to both side neighbors");
    run.ticks(48, 1);
    run.check(run.world().player().owner == Sheet::East, "player did not cross both side docks into East");
    run.place(Sheet::East, {610, 12});
    hub(673, 222);
    lift(200);
    run.ticks(45, 1);
    run.ticks(45);
    run.check(run.world().crate(1).owner == Sheet::Hub && closeTo(run.crate(1).bottom(), 200),
              "East's bottom opening did not transfer its crate to Hub");
    run.ticks(10, 1);
    run.ticks(35);
    run.ticks(12, 1);
    lift(68);
    hub(430, 224);
    run.ticks(78, -1);
    run.check(run.world().crate(1).owner == Sheet::West && run.world().pressed("B"),
              "lifted second crate did not hold B on West's upper floor");

    run.ticks(25, 1);
    hub(141, 76);
    run.ticks(65, 1);
    run.check(run.world().player().owner == Sheet::North && closeTo(run.player().right(), 112)
              && !run.world().pressed("C") && !run.world().completed(), "North allowed access with only B open");
    run.ticks(43, -1);
    hub(430, 332);
    run.ticks(40, -1);
    run.ticks(5, 0, true);
    run.ticks(24, -1);
    run.ticks(20);
    run.ticks(94, 1);
    run.check(run.world().crate(0).owner == Sheet::Hub && !run.world().pressed("A"),
              "first crate could not be reclaimed for the upper chute");
    lift(90);
    run.place(Sheet::East, {610, 220});
    hub(654, 130);
    run.ticks(40);
    run.check(run.world().crate(0).owner == Sheet::East && run.world().pressed("C") && run.world().pressed("B"),
              "Hub's bottom opening did not land the first crate on East's C");
    lift(68);
    hub(141, 76);
    run.finish();
    shot(directory, run);
    verifyJournal(run, levels, directory);
    out << "PASS Stage 8  four playable windows, dual side seams, lift, two vertical drops,"
           " independent gate guards, flag and eight-stage journal" << Qt::endl;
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
                if (level.number >= 6) {
                    for (Sheet other : sheets)
                        require(sheet == other || !paper.intersects(layout[sheetIndex(other)].worldRect()),
                                "new chapter starts with overlapping paper");
                }
            }
            if (level.number == 3 || level.number == 5) {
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
    for (int i = 1; i <= stageCount; ++i) {
        run.stage(i);
        for (Sheet sheet : sheets) {
            auto &window = run.paper(sheet);
            const auto &size = run.world().level().paper(sheet);
            run.check(window.isVisible() == size.enabled(), "paper visibility does not match layout");
            if (!size.enabled())
                continue;
            constexpr std::array<QStringView, sheets.size()> titles{
                u"The World in Windows", u"The World in Windows · East", u"The World in Windows · North",
                u"The World in Windows · Hub", u"The World in Windows · Lens"
            };
            run.check(window.windowTitle() == titles[sheetIndex(sheet)] && window.frameGeometry() == window.geometry()
                      && window.mask().isEmpty() && window.size() == size.initial, "native paper frame or title is wrong");
            assertHit(window, {44, 78});
            if (isLens(sheet)) {
                run.check(window.windowFlags().testFlag(Qt::WindowStaysOnTopHint)
                          && window.testAttribute(Qt::WA_TranslucentBackground), "Lens is not translucent and topmost");
            }
        }
    }
    run.stage(7);
    run.drag(Sheet::West, {55, 3}, {0, 24});
    run.check(closeTo(run.world().paper(Sheet::West).cropRect.top(), 24),
              "Stage 07 top resize grip did not move the crop edge");
    run.stage(8);
    run.place(Sheet::West, {50, 200});
    run.place(Sheet::Hub, {0, 0});
    run.place(Sheet::East, {300, 0});
    auto hub = run.game.requestedPaper(Sheet::Hub);
    hub.worldOrigin = {287, 221};
    run.game.requestPaper(Sheet::Hub, hub, true);
    run.step();
    run.check(run.world().window(Sheet::Hub).topLeft() == QPointF(270, 210)
              && run.world().seams().size() == 2, "Hub failed to snap independently on both axes");
    const auto corner = [&](CornerAction action) { return PaperWindow::cornerButton(run.paper().size(), action).center().toPoint(); };
    for (int chapter = 1; chapter <= stageCount; ++chapter) {
        run.stage(8);
        const auto action = static_cast<CornerAction>(static_cast<int>(CornerAction::Stage1) + chapter - 1);
        run.drag(Sheet::West, corner(action), {});
        run.check(run.world().level().number == chapter, "chapter button failed on 220px West");
    }
    run.drag(Sheet::West, corner(CornerAction::Stage1), {});
    run.check(run.world().level().number == 1, "paper stage button failed");
    const auto before = run.world().paper(Sheet::West);
    const auto initialCrate = run.crate();
    const auto initialPlayer = run.player();
    run.drag(Sheet::West, {64, 83}, {32, 13});
    run.check(run.origin() == before.worldOrigin + QPointF(32, 13)
              && run.world().paper(Sheet::West).cropRect == before.cropRect
              && run.crate() == initialCrate && run.player() == initialPlayer, "whole paper drag was not rigid");
    run.drag(Sheet::West, {3, 3}, {12, 15});
    run.check(run.origin() == before.worldOrigin + QPointF(32, 13)
              && run.world().paper(Sheet::West).cropRect.topLeft() == QPointF(12, 15),
              "top-left drag did not keep the world origin anchored");
    tap(run.paper(), Qt::Key_R);
    run.check(run.origin() == before.worldOrigin && run.world().paper(Sheet::West).cropRect == before.cropRect,
              "keyboard reset did not restore the layout");
    run.bottom(290);
    run.drag(Sheet::West, corner(CornerAction::Reset), {});
    run.check(run.world().paper(Sheet::West).cropRect == before.cropRect, "paper reset button did not restore layout");
    const bool mutedBefore = run.game.isMuted();
    run.drag(Sheet::West, corner(CornerAction::Mute), {});
    run.check(run.game.isMuted() == !mutedBefore, "paper mute button did not toggle audio mute");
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
    const std::array cropSizes{QSize(640, 380), QSize(640, 224), QSize(640, 322), QSize(554, 224)};
    for (const auto size : cropSizes) {
        run.stage(1);
        if (size.height() != 380)
            run.bottom(size.height());
        if (size.width() != 640)
            run.drag(Sheet::West, {637, 185}, {size.width() - 640, 0});
        const auto visible = run.world().paper(Sheet::West).cropRect;
        require(visible == QRectF(QPointF(), size), "crop did not reach the specified right and bottom edges");
        TextAudit device(size);
        QPainter painter(&device);
        Handwriting::Audit drawn(&painter);
        SketchPainter::paint(painter, Sheet::West, run.world().window(Sheet::West), run.world());
        painter.end();
        const QString scene = QStringLiteral("stage 1 at %1x%2").arg(size.width()).arg(size.height());
        QStringList expected{QStringLiteral("⌂"), "1", "2", "3", "4", "5", "6", "7", "8", "R",
                             QStringLiteral("♪"), QStringLiteral("×"), QStringLiteral("01  裁切世界")};
        assertPainted(device, drawn, expected, scene);
        for (const auto &record : drawn.records())
            require(visible.contains(record.inkBounds), scene + " clipped label " + record.text);
    }
    for (const int width : {640, 600, 554, 300, 220}) {
        const QSizeF size(width, 224);
        int x = width - 8 - 156;
        for (const auto action : PaperWindow::cornerActions) {
            require(PaperWindow::cornerButton(size, action) == QRectF(x, 7, 12, 18),
                    "corner control dimensions or spacing changed");
            x += 12;
        }
        require(SketchPainter::levelHeadingRect(size).right() <= width - 8 - 156,
                "chapter heading overlaps the corner controls");
    }
    out << "PASS crop labels  only the chapter heading and 13 corner controls at 640x380, 640x224, 640x322 and 554x224;"
           " label ink stays on the paper and all thirteen controls keep their spacing" << Qt::endl;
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
    titleClick(2);
    assertFocus(west);
    require(game.screen() == AppScreen::Playing && game.world().level().number == 3
            && !title.isVisible() && east.isVisible() && game.physicsRunning(), "chapter 3 did not open its two papers");

    const QPointF eastBefore = game.world().paper(Sheet::East).worldOrigin;
    const QPoint eastLocal(qRound(44 * scale), qRound(88 * scale));
    const QPoint eastGrab = east.mapToGlobal(eastLocal);
    const int dy1 = qRound(40 * scale);
    const int dy2 = qRound(48 * scale);
    assertHit(east, eastLocal);
    mouse(east, QEvent::MouseButtonPress, eastGrab);
    mouse(east, QEvent::MouseMove, eastGrab + QPoint(0, dy1));
    game.fixedStep();
    require(qAbs(game.world().paper(Sheet::East).worldOrigin.y() - (eastBefore.y() + dy1 / scale)) < 0.05
            && !game.world().seams().isEmpty(),
            "test did not move and snap East");
    mouse(east, QEvent::MouseMove, eastGrab + QPoint(0, dy2));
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

    click(west, west.widgetCornerButton(CornerAction::Home).center().toPoint());
    assertTitle(game, AppScreen::TitleHome);
    titleClick(1);
    assertTitle(game, AppScreen::TitleChapters);
    titleClick(0);
    assertFocus(west);
    require(game.world().level().number == 1 && !east.isVisible() && !title.isVisible(),
            "chapter 1 did not replace the paused session");
    for (int chapter = 0; chapter < stageCount; ++chapter) {
        tap(west, Qt::Key_Escape);
        assertTitle(game, AppScreen::TitleHome);
        titleClick(1);
        assertTitle(game, AppScreen::TitleChapters);
        titleClick(chapter);
        require(game.world().level().number == chapter + 1, "chapter grid hit target opened the wrong stage");
    }
    tap(west, Qt::Key_Escape);
    assertTitle(game, AppScreen::TitleHome);
    titleClick(1);
    tap(title, Qt::Key_Right);
    for (int row = 0; row < 3; ++row)
        tap(title, Qt::Key_Down);
    tap(title, Qt::Key_Return);
    require(game.world().level().number == stageCount, "keyboard grid navigation missed Stage 08");
    out << "PASS title  focused default launch, 580x380 framing, drag, live animation, mouse and keyboard chapter"
           " navigation, Esc pause, stage 3 state/focus/clock resume, Home control and stage 1" << Qt::endl;
}

void verifyCompletionNavigation(Levels levels, QTextStream &out)
{
    // Flags beside the spawn make the delayed transition and journal repeatable with a live timer.
    levels.stages[0].pages[sheetIndex(Sheet::West)].flag = QPointF(62, 380);
    levels.stages[7].pages[sheetIndex(Sheet::West)].flag = QPointF(36, 182);
    levels.stages[7].pages[sheetIndex(Sheet::North)].flag.reset();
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
    click(west, west.widgetCornerButton(CornerAction::Stage8).center().toPoint());

    const auto journalButton = [&](const QString &label, bool keyboard) {
        QDialog *journal = nullptr;
        await([&] {
            journal = qobject_cast<QDialog *>(QApplication::activeWindow());
            return journal && journal->isVisible();
        }, "finale did not activate the journal");
        assertFocus(*journal);
        assertJournal(*journal, levels, {0, 7}, game.displayScale());
        QAbstractButton *action = nullptr;
        const auto buttons = journal->findChildren<QAbstractButton *>();
        for (auto *button : buttons) {
            if (button->text() == label)
                action = button;
        }
        require(action && buttons.size() == 2, "journal does not offer both navigation actions");
        require(QApplication::focusWidget() == buttons[0]
                && buttons[0]->text() == QStringLiteral("返回主页"), "journal did not initially focus Home");
        const QPoint local = action->rect().center();
        assertHit(*journal, action->mapTo(journal, local));
        if (keyboard) {
            if (QApplication::focusWidget() != action)
                tap(*QApplication::focusWidget(), Qt::Key_Tab);
            require(QApplication::focusWidget() == action, "Tab did not focus Replay");
            tap(*action, Qt::Key_Return);
        } else {
            const QPoint global = action->mapToGlobal(local);
            mouse(*action, QEvent::MouseButtonPress, global);
            mouse(*action, QEvent::MouseButtonRelease, global);
        }
        require(!journal->isVisible(), "journal stayed visible after activating an action");
    };
    for (const bool keyboard : {false, true}) {
        if (keyboard)
            click(west, west.widgetCornerButton(CornerAction::Stage8).center().toPoint());
        journalButton(QStringLiteral("返回主页"), keyboard);
        assertTitle(game, AppScreen::TitleHome);
        choose(1);
        assertTitle(game, AppScreen::TitleChapters);
        require(title.chapterFinished(7), "stage 8 completion was not recorded");
        choose(7);
        journalButton(QStringLiteral("再玩一次"), keyboard);
        require(game.screen() == AppScreen::Playing && game.world().level().number == 1
                && !title.isVisible() && game.physicsRunning(), "Replay did not restart from stage 1");
        assertFocus(west);
    }
    out << "PASS completion  canceled page turn, persistent chapter checks, journal Home and Replay via mouse and Tab/Return" << Qt::endl;
}

void verifyNotes(const Levels &levels, const QByteArray &json, const QString &applicationDirectory)
{
    const auto fallback = loadLevels(QDir(applicationDirectory).filePath(QStringLiteral("levels/windows_levels.json")));
    const auto stages = QJsonDocument::fromJson(json).object().value(QStringLiteral("stages")).toArray();
    require(fallback.stages.size() == stageCount && fallback.source == QStringLiteral(":/levels/windows_levels.json")
            && stages.size() == stageCount, "embedded fallback did not load all eight levels");
    for (int i = 1; i < stageCount; ++i) {
        const auto note = stages[i].toObject().value(QStringLiteral("note"));
        require(note.isString() && note.toString().isEmpty()
                && levels.stages[i].note.isEmpty() && fallback.stages[i].note.isEmpty(),
                QStringLiteral("chapter %1 has a nonempty hint").arg(i + 1));
    }
}

void verifyPaintedLabels(const Levels &levels, QTextStream &out)
{
    for (auto level : levels.stages) {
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
                expected << QStringLiteral("⌂") << "1" << "2" << "3" << "4" << "5" << "6" << "7" << "8"
                         << "R" << QStringLiteral("♪") << QStringLiteral("×");
                QString heading = QStringLiteral("%1").arg(level.number, 2, 10, QLatin1Char('0'));
                if (SketchPainter::levelHeadingRect(content.size()).width() >= 92)
                    heading += "  " + level.title.section(QStringLiteral(" · "), 0, 0);
                expected << heading;
            }
            assertPainted(device, ink, expected, QStringLiteral("stage %1 sheet %2")
                          .arg(level.number).arg(sheetIndex(sheet)));
        }
    }

    const auto &level = levels.stages[4];
    WorldSimulation narrow;
    narrow.start(level, placeLevel(level, workSize));
    RenderCache hudAuditCache;
    QRectF content = narrow.window(Sheet::West);
    for (const int width : {220, 259, 277, 278, 300}) {
        content.setWidth(width);
        TextAudit device(content.size().toSize());
        QPainter painter(&device);
        Handwriting::Audit ink(&painter);
        SketchPainter::paint(painter, Sheet::West, content, narrow, {}, nullptr, {}, false, false, &hudAuditCache);
        painter.end();
        QStringList expected{QStringLiteral("⌂"), "1", "2", "3", "4", "5", "6", "7", "8", "R",
                             QStringLiteral("♪"), QStringLiteral("×")};
        expected << (width < 278 ? QStringLiteral("05") : QStringLiteral("05  终幕"));
        assertPainted(device, ink, expected, QStringLiteral("West width %1").arg(width));
        const auto heading = ink.records().last().inkBounds;
        require(SketchPainter::levelHeadingRect(content.size()).adjusted(-0.001, -0.001, 0.001, 0.001)
                    .contains(heading), "heading ink exceeds its area");
        qsizetype recordIdx = 0;
        for (const auto action : PaperWindow::cornerActions) {
            const auto hit = PaperWindow::cornerButton(content.size(), action);
            require(heading.right() < hit.left(), "heading overlaps corner control at narrow West width");
            if (action == CornerAction::Backdrop)
                continue;
            require(hit.contains(ink.records()[recordIdx++].inkBounds),
                    "control ink overlaps at narrow West width");
        }
    }
    out << "PASS painter  eight chapter headings, mute pill, label-free buttons, gates and secondary sheets, no control overlap" << Qt::endl;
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
            require(logicalPaper.contains(button) && button.contains(ink.records()[i + 2].inkBounds)
                    && (i == 0 || !button.intersects(title.logicalButtonRect(i - 1))),
                    "cover buttons or lettering overlap or leave the paper");
        }
        require(title.logicalMuteButtonRect().contains(ink.records().last().inkBounds),
                "cover mute glyph left its button");
    }
    title.setPage(true, false, {0, 7});
    TextAudit device(TitleWindow::logicalSize());
    QPainter painter(&device);
    Handwriting::Audit ink(&painter);
    SketchPainter::paintTitle(painter, title, 0);
    painter.end();
    QStringList expected{QStringLiteral("关卡手账"), QStringLiteral("2/8"), QStringLiteral("♪")};
    for (qsizetype i = 0; i < levels.stages.size(); ++i) {
        expected << QStringLiteral("%1").arg(i + 1, 2, 10, QLatin1Char('0'));
        expected << levels.stages[i].title.split(QStringLiteral(" · "));
        if (i == 0 || i == 7)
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
        const int labels = i == stageCount ? 1 : title.chapterFinished(i) ? 4 : 3;
        QRectF previous;
        for (int j = 0; j < labels; ++j) {
            const auto bounds = ink.records()[record++].inkBounds;
            require(button.contains(bounds) && !previous.intersects(bounds), "chapter lettering overlaps or clips");
            previous = previous.united(bounds);
        }
    }
    out << "PASS cover  two hand-lettered lines, three actions, mute toggle, live-thumbnail chapter cards and completion stamps" << Qt::endl;
}

void verifyRepertoire(const QDir &directory, QTextStream &out)
{
    const QString expected = QStringLiteral(
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789←→↑↓/·—…[]()×✓○⌂♪ "
        "开始游戏继续选择关卡退出手账教程返回裁切世界竖井升降机折纸大楼悬顶之重终幕"
        "空格抬底刺放收边拨箱全部通再玩一次主页完结错尺倒影双四窗转盘");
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
                    for (const auto &button : world.level().page(sheet).buttons)
                        require(world.pressed(button.id) == reference.pressed(button.id), label + " button differs");
                }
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
                            : QPointF(0, coordinate - (edge == Qt::TopEdge ? state.cropRect.top() : state.cropRect.bottom()));
        state.cropRect = resizeCrop(state.cropRect, game.world().level().paper(sheet), edge, delta);
        game.requestPaper(sheet, state, false);
    };
    for (const int stage : {1, 3, 4, 8}) {
        game.selectStage(stage - 1);
        ControllerVerification::playStageEffects(game);
        std::array<QImage, sheets.size()> previous;
        std::array<PaperPaintState, sheets.size()> paintState;
        std::array<QRectF, sheets.size()> previousCrop;
        for (int frame = 0; frame < 32; ++frame) {
            if (stage == 1 && frame == 5) crop(Sheet::West, Qt::BottomEdge, 224);
            if (stage == 1 && frame == 8) crop(Sheet::West, Qt::BottomEdge, 322);
            if (stage == 1 && frame == 12) crop(Sheet::West, Qt::RightEdge, 554);
            if (stage == 1 && frame == 13) crop(Sheet::West, Qt::BottomEdge, 224);
            if (stage == 1 && frame == 18) {
                auto west = game.requestedPaper(Sheet::West);
                west.cropRect.translate(3, 4);
                game.requestPaper(Sheet::West, west, false);
            }
            if (stage == 3 && frame == 10) {
                auto east = game.requestedPaper(Sheet::East);
                east.worldOrigin += QPointF(-34, 25);
                game.requestPaper(Sheet::East, east, true);
            }
            if (stage == 4 && frame == 8) crop(Sheet::Lens, Qt::RightEdge, 88);
            if (stage == 4 && frame == 12) crop(Sheet::Lens, Qt::RightEdge, 210);
            if (stage == 8 && frame == 9) crop(Sheet::Hub, Qt::BottomEdge, 68);
            if (stage == 8 && frame == 14) crop(Sheet::Hub, Qt::BottomEdge, 200);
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
                    if (isLens(sheet) && !isolated) {
                        painter.setCompositionMode(QPainter::CompositionMode_Source);
                        painter.fillRect(QRect(QPoint(), dip), Qt::transparent);
                        painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
                    }
                    painter.setWorldTransform(transform);
                    SketchPainter::paint(painter, sheet, content, world, {}, &game.vfx(), {}, false, false,
                                         renderCache, game.displayScale(), renderCache ? dirty : QRegion(),
                                         isLens(sheet) && isolated);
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
                if (isLens(sheet) || frame == 0 || frame == 13 || frame == 18 || frame == 29) {
                    auto cold = fresh();
                    RenderCache freshCache;
                    render(cold, &freshCache, full);
                    assertPixels(cold, whole, label + " cold cache");
                }
                if (isLens(sheet) && (frame == 8 || frame == 12 || frame == 29)) {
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
    const auto mode = [] {
        wchar_t value[32]{};
        const auto error = mciSendStringW(L"status twiw_bgm mode", value, 32, nullptr);
        return error == 0 ? QString::fromWCharArray(value) : QString::number(error);
    };
    GameController game(levels);
    game.start(false);
    auto &sound = ControllerVerification::sound(game);
    sound.enableAudio(fixture.path());
    require(sound.hasExternalBgm(), "external WAV was not loaded by the runtime audio backend");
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
            constexpr std::array<QSize, 5> sizes{{{640, 380}, {640, 224}, {640, 322}, {554, 224}, {640, 380}}};
            const int leg = frame / 45 % 4;
            const qreal t = qreal(frame % 45) / 45;
            resize(Sheet::West, qRound(sizes[leg].width() * (1 - t) + sizes[leg + 1].width() * t),
                   qRound(sizes[leg].height() * (1 - t) + sizes[leg + 1].height() * t));
        }
    } else if (scene.stage == 3 && scene.interactive) {
        move(Sheet::West, initial[sheetIndex(Sheet::West)].worldRect().topLeft() + QPointF(0, qRound(sweep(frame, 61) * 30)));
        const auto west = game.requestedPaper(Sheet::West).worldRect();
        move(Sheet::East, {west.right() + qRound(sweep(frame, 89) * 26),
                           west.top() + qRound(sweep(frame, 79) * 120)});
    } else if (scene.stage == 4 && scene.interactive) {
        resize(Sheet::Lens, 88 + qRound(sweep(frame, 60) * 122), initial[sheetIndex(Sheet::Lens)].cropRect.height());
    } else if (scene.stage == 8 && scene.interactive) {
        move(Sheet::West, {210, 218});
        move(Sheet::East, {610, 218});
        move(Sheet::Hub, {430, 226.0 + qRound(sweep(frame, 111) * 106)});
        resize(Sheet::Hub, initial[sheetIndex(Sheet::Hub)].cropRect.width(), 68 + qRound(sweep(frame, 50) * 132));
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
        && (scene.stage != 4 || !scene.interactive || (!lensPaint.isEmpty() && lens95 < 2'000'000));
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
        PerfScenario{"03 steady", 3, false}, PerfScenario{"03 two-window drag", 3, true},
        PerfScenario{"04 steady", 4, false}, PerfScenario{"04 Lens resize", 4, true},
        PerfScenario{"08 steady", 8, false}, PerfScenario{"08 Hub crop+seams", 8, true},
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

int verify(const QString &destination)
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
        out << "PASS notes  empty chapter 2-8 hints in both shipped data and embedded fallback" << Qt::endl;
    });
    test("crop and layout boundaries", [&] {
        verifySpikeBounds();
        verifyLayout(levels);
        out << "PASS geometry  4x4 threshold, 2px gap, 48px overlap, layout 853x440 to 2560x1440" << Qt::endl;
    });
    test("orthogonal seams and recovery", [&] { verifySeamAxes(out); });
    test("audio and vfx", [&] {
        require(SoundEngine::selfTest(), "SoundEngine multi-voice synthesis or mixer self-test failed");
        WorldSimulation world;
        world.start(levels.stages[2], placeLevel(levels.stages[2], workSize));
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
        // Stage 3 starts with West and East separated by 34px (< 52px preview range), so nearSeams must trigger!
        require(!vfx.nearSeams().isEmpty(), "SketchVfx did not detect proximity seam preview on Stage 3");
        out << "PASS audio+vfx  14 synthesized SFX cues, multi-voice mixer, page-turn/banner and seam proximity preview verified" << Qt::endl;
    });
    test("painted labels", [&] { verifyPaintedLabels(levels, out); });
    test("painted cover", [&] { verifyPaintedCover(levels, out); });
    test("glyph repertoire", [&] { verifyRepertoire(directory, out); });
    test("external glyph fallback", [&] { verifyGlyphFallback(directory, out); });

    test("title navigation", [&] { verifyTitle(levels, directory, out); });
    test("completion navigation", [&] { verifyCompletionNavigation(levels, out); });
    {
        Run run(levels);
        run.recordSteps = true;
        test("stage 1 crop labels", [&] { verifyCropLabels(run, out); });
        test("Stage 1", [&] { verifyCrop(run, directory, out); });
        test("Stage 2", [&] { verifyLift(run, directory, out); });
        test("Stage 3", [&] { verifyFold(run, directory, out); });
        test("Stage 4 narrow route", [&] { verifySuspend(run, directory, out); });
        test("gate closure", [&] { verifyGateClosure(run, out); });
        test("Stage 5", [&] { verifyWindows(run, directory, out); });
        test("Stage 6", [&] { verifyScale(run, directory, out); });
        test("Stage 7", [&] { verifyMirror(run, directory, out); });
        test("Stage 8", [&] { verifyHub(run, levels, directory, out); });
        test("Stage 4 wide Lens guard", [&] { verifyWideLens(run, out); });
        test("native controls", [&] { verifyControls(run, out); });
        test("fixed step batches", [&] { verifyStepBatches(levels, run.recorded, out); });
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
    test("render perf", [&] { verifyRenderPerf(levels, out); });
    out << (passed ? "VERIFY_OK" : "VERIFY_FAIL") << Qt::endl;
    if (out.status() != QTextStream::Ok || !log.flush())
        return 1;
    return passed ? 0 : 1;
}
}

int main(int argc, char *argv[])
{
    const int argumentCount = argc;
    QApplication app(argc, argv);
    app.setApplicationName(PaperCopy::product.toString());
    const QStringList arguments = app.arguments();
    if (arguments.contains(QStringLiteral("--verify"))) {
        if (argumentCount != 3 || arguments.size() != 3 || arguments.at(1) != QStringLiteral("--verify")
            || arguments.at(2) == QStringLiteral("--verify") || arguments.at(2).trimmed().isEmpty())
            return 2;
        return verify(arguments.at(2));
    }
    const auto levels = loadLevels(app.applicationDirPath());
    if (!SketchPainter::supportsInterface() || levels.stages.size() != stageCount) {
        qCritical() << "Interface glyphs or eight level definitions unavailable";
        return 1;
    }
    GameController controller(levels);
    controller.start();
    return app.exec();
}
