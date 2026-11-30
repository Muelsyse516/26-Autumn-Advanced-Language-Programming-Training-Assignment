#include "core/LevelLoader.h"
#include "render/SketchPainter.h"
#include "ui/GameController.h"
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QTextStream>
#include <stdexcept>

namespace {
void check(bool ok, const char *message)
{
    if (!ok)
        throw std::runtime_error(message);
}

// Drive the same fixed-step simulation as the game, using only walking and paper motions.
class Playthrough {
public:
    explicit Playthrough(const LevelData &stage) : layout(placeLevel(stage, QSize(1000, 470)))
    {
        world.start(stage, layout);
    }

    void advance(int frames, int direction = 0)
    {
        for (int i = 0; i < frames; ++i)
            check(world.step(layout, {direction, false}).reset == ResetReason::None, "unexpected reset");
    }

    void walkTo(int x)
    {
        for (int i = 0; i < 240 && localPlayer().left() < x && !world.completed(); ++i)
            advance(1, 1);
        check(localPlayer().left() >= x || world.completed(), "walk blocked");
    }

    void go(Sheet sheet, int x, int direction)
    {
        const auto destination = layout[sheetIndex(sheet)].worldOrigin.x() + x;
        for (int i = 0; i < 300; ++i) {
            if (world.completed() || (world.player().owner == sheet &&
                direction * (world.player().body.left() - destination) >= 0))
                return;
            advance(1, direction);
        }
        throw std::runtime_error(QString("blocked on way to %1; player at %2,%3")
            .arg(x).arg(localPlayer().x()).arg(localPlayer().y()).toStdString());
    }

    void jump(int direction)
    {
        const auto event = world.step(layout, {direction, true});
        check(event.jumped && event.reset == ResetReason::None, "jump lacked support");
    }

    QRectF localPlayer() const { return world.player().body.translated(-layout[0].worldOrigin); }

    WorldSimulation world;
    LevelLayout layout;
};

int verify(const Levels &levels, const QString &directory)
{
    QDir output(directory);
    if (!output.mkpath("."))
        return 1;
    QFile log(output.filePath("verify.log"));
    if (!log.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text))
        return 1;
    QTextStream report(&log);
    try {
        for (const auto &stage : levels.stages) {
            report << "Testing " << stage.title << Qt::endl;
            Playthrough run(stage);
            run.advance(2);
            check(SketchPainter::desktop(QSize(1000,470), run.world)
                      .save(output.filePath(QString::number(stage.number) + ".png")), "preview write failed");
            auto &west = run.layout[0];
            if (stage.number == 1) {
                run.advance(50, 1);
                check(run.localPlayer().right() <= 146, "wall should stop walking");
                west.cropRect.setBottom(218);
                run.walkTo(286);
                check(!run.world.pressed("A"), "empty loading dock opened the gate");
                west.cropRect.setLeft(208);
                run.advance(6);
                check(run.world.pressed("A"), "edge failed to deliver lifted crate");
                run.walkTo(565);
            } else if (stage.number == 2) {
                auto &east = run.layout[sheetIndex(Sheet::East)];
                east.worldOrigin.setX(west.worldRect().right());
                west.worldOrigin.setY(east.worldOrigin.y() + 31);
                run.go(Sheet::East, 96, 1);
                check(run.world.pressed("A") && run.world.crate(0).owner == Sheet::East, "first delivery failed");
                run.jump(1);
                run.go(Sheet::East, 277, 1);
                run.advance(50);
                check(qAbs(run.world.player().body.bottom() - east.worldOrigin.y() - 304) < 1,
                      "could not descend freight shaft");
                // At the outbound alignment the middle west floor is too high for the return crate.
                auto misaligned = run.world;
                for (int i = 0; i < 180; ++i)
                    misaligned.step(run.layout, {-1, false});
                check(!misaligned.pressed("B"), "return delivery bypassed the second alignment");
                east.worldOrigin.setY(4);
                west.worldOrigin.setY(east.worldOrigin.y() + 79);
                run.go(Sheet::West, 203, -1);
                check(run.world.pressed("B") && run.world.crate(1).owner == Sheet::West,
                      "second cargo failed to return");
                run.jump(-1);
                run.go(Sheet::West, 56, -1);
                run.advance(60);
                check(qAbs(run.localPlayer().bottom() - 341) < 1, "missed basement");
                run.go(Sheet::West, 86, 1);
                run.jump(1);
                run.go(Sheet::West, 316, 1);
            } else {
                auto &east = run.layout[sheetIndex(Sheet::East)];
                auto &lens = run.layout[sheetIndex(Sheet::Lens)];
                // Raising the west crate from its starting spot sends it into the teeth.
                auto earlyLift = run.world;
                auto earlyLayout = run.layout;
                earlyLayout[sheetIndex(Sheet::Lens)].worldOrigin = west.worldOrigin;
                ResetReason reason = ResetReason::None;
                for (int i = 0; i < 90 && reason == ResetReason::None; ++i)
                    reason = earlyLift.step(earlyLayout).reset;
                check(reason == ResetReason::Spikes, "unsafe ceiling lane failed to reset");
                west.cropRect.setLeft(119);
                lens.cropRect.setWidth(70);
                lens.worldOrigin = west.worldOrigin + QPointF(105, 0);
                run.advance(70);
                check(run.world.pressed("A"), "west lift was not engaged");
                east.worldOrigin = west.worldOrigin + QPointF(350, 117);
                run.go(Sheet::East, 92, 1);
                check(run.world.crate(1).owner == Sheet::East, "transfer crate missing");
                // Lower the east paper before setting the lift so both return decks fit.
                east.worldOrigin.setY(12);
                run.advance(1);
                lens.worldOrigin = east.worldOrigin + QPointF(114, 0);
                run.advance(75);
                check(!run.world.pressed("A") && run.world.pressed("B"), "lift handover failed");
                lens.cropRect.setHeight(116);
                run.advance(1);
                run.go(Sheet::East, 289, 1);
                run.advance(55);
                check(qAbs(run.world.player().body.bottom() - east.worldOrigin.y() - 275) < 1,
                      "missed east basement");
                run.go(Sheet::East, 137, -1);
                check(run.world.pressed("C"), "basement cargo failed to hold C");
                west.worldOrigin.setY(east.worldOrigin.y() + 97);
                run.advance(2);
                run.jump(-1);
                run.go(Sheet::East, 46, -1);
                run.advance(38);
                check(run.world.pressed("B") && run.world.pressed("C"), "return doors lost power");
                run.go(Sheet::West, 160, -1);
            }
            check(run.world.completed(), "flag missed");
            report << "PASS " << stage.title << Qt::endl;
        }
    } catch (const std::exception &e) {
        report << "FAIL " << e.what() << Qt::endl;
        return 1;
    }
    return 0;
}
}

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    app.setApplicationName("Paper Atlas");
    const auto levels = loadLevels(app.applicationDirPath());
    if (!SketchPainter::supportsInterface() || levels.stages.size() != 3)
        return 1;
    const auto args = app.arguments();
    if (args.size() == 3 && args.at(1) == "--verify")
        return verify(levels, args.at(2));
    GameController controller(levels);
    controller.start();
    controller.selectStage(1);
    return app.exec();
}
