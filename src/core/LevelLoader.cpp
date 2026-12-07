#include "core/LevelLoader.h"
#include "render/Handwriting.h"

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <cmath>

namespace {
constexpr std::array paperNames{"west", "east", "north", "hub", "lens", "trace"};

bool supportedLabel(QStringView label, const QString &path, int chapter, const char *field)
{
    if (Handwriting::isSupported(label))
        return true;
    qWarning().noquote() << path << "- unsupported handwriting in chapter" << chapter
                         << field << ':' << label << "- rejecting level file";
    return false;
}

QList<int> coordinates(const QJsonValue &value, int count)
{
    const auto array = value.toArray();
    if (array.size() != count)
        return {};
    QList<int> result;
    for (const auto &coordinate : array) {
        const double number = coordinate.toDouble(-1);
        if (number < 0 || number > 4096 || number != std::floor(number))
            return {};
        result.append(static_cast<int>(number));
    }
    return result;
}

QSize size(const QJsonValue &value)
{
    const auto xy = coordinates(value, 2);
    return xy.isEmpty() ? QSize() : QSize(xy[0], xy[1]);
}

std::optional<QPointF> point(const QJsonValue &value)
{
    const auto xy = coordinates(value, 2);
    if (xy.isEmpty())
        return {};
    return QPointF(xy[0], xy[1]);
}

QRectF rectangle(const QJsonValue &value)
{
    const auto xywh = coordinates(value, 4);
    return xywh.isEmpty() ? QRectF() : QRectF(xywh[0], xywh[1], xywh[2], xywh[3]);
}

Qt::Edges edges(const QString &value)
{
    Qt::Edges result;
    if (value.contains('L')) result |= Qt::LeftEdge;
    if (value.contains('T')) result |= Qt::TopEdge;
    if (value.contains('R')) result |= Qt::RightEdge;
    if (value.contains('B')) result |= Qt::BottomEdge;
    return result;
}

bool readPaper(const QJsonObject &object, PaperSize &paper)
{
    paper = {size(object["initial"]), size(object["minimum"]), size(object["maximum"]),
             edges(object["resize"].toString()), edges(object["seam"].toString())};
    return !paper.minimum.isEmpty() && !paper.initial.isEmpty()
        && paper.initial.expandedTo(paper.minimum) == paper.initial
        && paper.initial.boundedTo(paper.maximum) == paper.initial;
}

bool readPage(const QJsonObject &object, PageGeometry &page, const QRectF &arena,
              const QString &path, int chapter)
{
    if (object.isEmpty())
        return false;
    for (const auto &entry : object["platforms"].toArray()) {
        const auto rect = rectangle(entry);
        if (rect.isEmpty() || !arena.contains(rect))
            return false;
        page.platforms.append(rect);
    }
    for (const auto &entry : object["spikes"].toArray()) {
        const auto spike = entry.toObject();
        const auto rect = rectangle(spike["rect"]);
        if (rect.isEmpty() || !arena.contains(rect))
            return false;
        page.spikes.append({rect, spike["ceiling"].toBool()});
    }
    for (const auto &entry : object["crates"].toArray()) {
        const auto spawn = point(entry);
        if (!spawn || !arena.contains(QRectF(*spawn, QSizeF(crateSize, crateSize))))
            return false;
        page.crates.append(*spawn);
    }
    for (const auto &entry : object["buttons"].toArray()) {
        const auto button = entry.toObject();
        const auto rect = rectangle(button["rect"]);
        const QString id = button["id"].toString();
        if (!supportedLabel(id, path, chapter, "button ID") || id.isEmpty()
            || rect.height() != 8 || rect.isEmpty() || !arena.contains(rect))
            return false;
        page.buttons.append({id, rect});
    }
    if ((object.contains("lasers") && !object["lasers"].isArray())
        || (object.contains("receivers") && !object["receivers"].isArray()))
        return false;
    for (const auto &entry : object["lasers"].toArray()) {
        const auto laser = entry.toObject();
        const auto pos = point(laser["pos"]);
        const QString direction = laser["dir"].toString();
        const auto lethal = laser["lethal"];
        if (!pos || !arena.contains(*pos) || (laser.contains("lethal") && !lethal.isBool()))
            return false;
        QPointF dir;
        if (direction == "L") dir = {-1, 0};
        else if (direction == "R") dir = {1, 0};
        else if (direction == "U") dir = {0, -1};
        else if (direction == "D") dir = {0, 1};
        else return false;
        page.lasers.append({*pos, dir, lethal.toBool(true)});
    }
    for (const auto &entry : object["receivers"].toArray()) {
        const auto receiver = entry.toObject();
        const auto rect = rectangle(receiver["rect"]);
        const QString id = receiver["id"].toString();
        if (!supportedLabel(id, path, chapter, "receiver ID") || id.isEmpty()
            || rect.isEmpty() || !arena.contains(rect))
            return false;
        page.receivers.append({id, rect});
    }
    for (const auto &entry : object["gates"].toArray()) {
        const auto gate = entry.toObject();
        const auto rect = rectangle(gate["rect"]);
        const QString id = gate["buttonId"].toString();
        if (id.isEmpty() || rect.isEmpty() || !arena.contains(rect))
            return false;
        page.gates.append({id, rect});
    }
    if (object.contains("flag")) {
        page.flag = point(object["flag"]);
        if (!page.flag || !arena.contains(*page.flag))
            return false;
    }
    return true;
}

QList<LevelData> parse(const QByteArray &json, const QString &path)
{
    const auto stages = QJsonDocument::fromJson(json).object()["stages"].toArray();
    QList<LevelData> result;
    for (const auto &entry : stages) {
        const auto object = entry.toObject();
        LevelData level;
        level.number = object["number"].toInt();
        level.title = object["title"].toString();
        if (level.number == 1)
            level.note = object["note"].toString();
        const auto spawn = point(object["spawn"]);
        if (!supportedLabel(level.title, path, level.number, "title")
            || level.number != result.size() + 1 || level.title.isEmpty() || !spawn || !object.contains("west"))
            return {};
        level.spawn = *spawn;
        for (Sheet sheet : sheets) {
            const int index = sheetIndex(sheet);
            const auto key = QLatin1String(paperNames[index]);
            if (!object.contains(key))
                continue;
            if (!readPaper(object[key].toObject(), level.papers[index]))
                return {};
            if (!isOverlay(sheet)
                && !readPage(object["pages"].toObject()[key].toObject(), level.pages[index],
                             QRectF(QPointF(), level.paper(sheet).maximum), path, level.number))
                return {};
        }
        const QRectF west(QPointF(), level.paper(Sheet::West).initial);
        if (!west.contains(QRectF(*spawn, QSizeF(playerSize, playerSize))))
            return {};
        QSet<QString> controlIds;
        int flags = 0;
        for (const auto &page : level.pages) {
            flags += page.flag.has_value();
            for (const auto &button : page.buttons)
                controlIds.insert(button.id);
            for (const auto &receiver : page.receivers)
                controlIds.insert(receiver.id);
        }
        for (const auto &page : level.pages) {
            for (const auto &gate : page.gates) {
                if (!controlIds.contains(gate.buttonId))
                    return {};
            }
        }
        if (flags != 1)
            return {};
        result.append(level);
    }
    return result.size() == nativeStageCount ? result : QList<LevelData>();
}

Levels read(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return {parse(file.readAll(), path), path};
}
}

Levels loadLevels(const QString &applicationDirectory)
{
    auto levels = read(QDir(applicationDirectory).filePath("levels/windows_levels.json"));
    if (levels.stages.isEmpty())
        levels = read(QStringLiteral(":/levels/windows_levels.json"));
    if (levels.stages.isEmpty())
        return levels;

    auto span = createBorrowStepLevel();
    span.number = nativeStageCount + 1;
    span.title = QStringLiteral("07");
    levels.stages.append(span);

    auto verso = createVersoFinaleLevel();
    verso.number = nativeStageCount + 2;
    verso.title = QStringLiteral("08");
    levels.stages.append(verso);
    return levels;
}

std::optional<LevelData> createStageTutorial(int stageIndex)
{
    if (stageIndex == 2) {
        LevelData level;
        level.number = 111;
        level.title = QStringLiteral("03");
        level.note = QStringLiteral("拖动窗口盖住小人");
        level.isTutorial = true;
        level.papers[sheetIndex(Sheet::West)] = {{360, 270}, {360, 270}, {360, 270}, {}, {}, true, {}};
        level.papers[sheetIndex(Sheet::Lens)] = {{164, 236}, {164, 236}, {164, 236}, {}, {}, false, {}};
        level.spawn = QPointF(72, 218);

        auto &west = level.pages[sheetIndex(Sheet::West)];
        west.platforms = {
            QRectF(0, 62, 360, 12),  // Catch the player during the lift.
            QRectF(170, 130, 190, 18),
            QRectF(0, 246, 360, 24)
        };
        west.flag = QPointF(286, 130);
        return level;
    }
    if (stageIndex == 5) {
        LevelData level;
        level.number = 112;
        level.title = QStringLiteral("06");
        level.note = QStringLiteral("拖动上边裁切光源");
        level.isTutorial = true;
        level.papers[sheetIndex(Sheet::West)] = {{360, 246}, {360, 146}, {360, 246}, Qt::TopEdge, {}, true, {}};
        level.spawn = QPointF(38, 186);

        auto &west = level.pages[sheetIndex(Sheet::West)];
        west.platforms = {QRectF(0, 214, 360, 32)};
        west.lasers = {{QPointF(174, 74), QPointF(0, 1), true}};
        west.flag = QPointF(306, 214);
        return level;
    }
    if (stageIndex == nativeStageCount) {
        auto level = createInkPrototypeLevel();
        level.number = 109;
        level.title = QStringLiteral("07");
        level.isTutorial = true;
        return level;
    }
    if (stageIndex == nativeStageCount + 1) {
        auto level = createVersoLevel();
        level.number = 110;
        level.title = QStringLiteral("08");
        level.isTutorial = true;
        level.goalStyle = GoalStyle::Flag;

        level.pages[sheetIndex(Sheet::West)].crates.clear();
        level.pages[sheetIndex(Sheet::East)].platforms = {QRectF(0, 240, 272, 76)};
        auto &goal = level.pages[sheetIndex(Sheet::Hub)];
        goal.platforms = {QRectF(0, 240, 244, 32)};
        goal.flag = QPointF(76, 240);
        return level;
    }
    return std::nullopt;
}

LevelData createInkPrototypeLevel()
{
    LevelData level;
    // Distinct cache key (> stageCount) so prototype sprites never collide with stages 1-8.
    level.number = 99;
    level.title = QStringLiteral("初印 · Trace");
    level.lensAntiGravity = false;

    // 07 Tutorial: Natural two-room architecture teaching cross-window composite rubbing (┗),
    // resizable Trace frame, free stamping, and laser blocking with clear 4-step visual guidance.
    level.papers[sheetIndex(Sheet::West)] = {
        QSize(420, 280), QSize(420, 280), QSize(420, 280), {}, {}, false, {}
    };
    level.papers[sheetIndex(Sheet::East)] = {
        QSize(156, 180), QSize(156, 180), QSize(156, 180), {}, {}, false, {}
    };
    level.papers[sheetIndex(Sheet::Trace)] = {
        QSize(132, 96), QSize(72, 56), QSize(148, 104), Qt::RightEdge | Qt::BottomEdge, {}, false, {}
    };

    auto &west = level.pages[sheetIndex(Sheet::West)];
    west.platforms = {
        QRectF(0, 246, 284, 34),     // Start floor (walk cleanly under stamped ┗, hop onto step, climb cliff)
        QRectF(284, 148, 136, 132),  // High goal cliff (98px climb: unreachable in one 91.85px jump)
        QRectF(404, 0, 16, 86)       // Natural upper-right room wall (pairs with East's balcony floor -> ┗)
    };
    west.lasers = {{QPointF(10, 128), QPointF(1, 0), true}}; // Lethal red laser across goal terrace
    west.flag = QPointF(368, 148);

    auto &east = level.pages[sheetIndex(Sheet::East)];
    east.platforms = {
        QRectF(0, 70, 156, 16),      // Natural balcony floor (aligns flush with West's y=0..86 wall -> ┗)
        QRectF(140, 0, 16, 70)       // Natural right balcony wall
    };

    level.spawn = QPointF(38, 218);
    level.inkPuzzle = InkPuzzleSpec{
        Sheet::West, {},
        Sheet::West, {},
        18.0, {},
        Sheet::Trace, false, 0.0, false, 0.0, true
    };
    return level;
}

LevelData createBorrowStepLevel()
{
    LevelData level;
    level.number = 105;
    level.title = QStringLiteral("纸隙浮桥 · Span");
    level.lensAntiGravity = true;
    level.horizontalPaperTravel = false;
    level.westLiftLatch.clear();
    level.goalStyle = GoalStyle::BridgeCorner;

    // 07 Formal V4 (5-window architectural synthesis — 4 distinct rubbing applications, ZERO artificial blocks!):
    //   - 3 natural rooms: West (Courtyard + 2F Balcony, right-crop), East (Laser Vault, top-crop),
    //                      Hub (Dual-Laser Upper Sanctuary).
    //   - 2 tool overlays: resizable Trace (56x48..148x104) + Lens (anti-gravity).
    // Act 1 (Rubbing #1 - Short Step): Trace a short segment of West's natural ceiling, stamp it mid-air in West
    //        to climb the 100px 2F balcony (ceiling spikes block anti-gravity bypass) and push the Crate down to 1F!
    // Act 2 (Rubbing #2 - Long Bridge): Crop West's right edge & East's top edge to cut vertical doorway lasers;
    //        stretch Trace wide to trace a long ceiling bridge and stamp it cleanly into East's 132px spike pit
    //        (2D slot-snap seats it flush with zero jitter!); push Crate across as a mobile shield against
    //        Horizontal Laser L_B (y=174) onto Button A (opening Gate A in Hub).
    // Act 3 (Rubbing #3 - Vertical Laser Shield): Resize Trace narrow & tall, trace West's natural left outer wall,
    //        and stamp it in Hub to block Lower Laser L_C2 (y=140, shooting under the safe balcony across the low
    //        entry doorway); dock East->Hub, walk safely into Hub, and hop onto the y=118 safe cantilevered balcony!
    // Act 4 (Rubbing #4 - Cross-Window ┛): Join West's natural ceiling (y=0..16) with East's natural upper-left
    //        doorway wall (x=0..16, y=26..112), resize Trace to capture the cross-window rigid ┛, free-stamp ┛ in
    //        Hub (bar clears y=14..38 ceiling spikes while right fin blocks y=34 Upper Laser L_C1), glide inverted
    //        under ┛ via Lens, exit the 40px safe chimney through open Gate A, and collect Bridge Paper Corner!
    level.papers[sheetIndex(Sheet::West)] = {
        QSize(312, 224), QSize(284, 224), QSize(312, 224), Qt::RightEdge, Qt::RightEdge, false, {}
    };
    level.papers[sheetIndex(Sheet::East)] = {
        QSize(260, 224), QSize(260, 192), QSize(260, 224), Qt::TopEdge, Qt::LeftEdge, false, {}
    };
    level.papers[sheetIndex(Sheet::Hub)] = {
        QSize(340, 184), QSize(340, 184), QSize(340, 184), {}, Qt::RightEdge, false, {}
    };
    level.papers[sheetIndex(Sheet::Trace)] = {
        QSize(104, 76), QSize(56, 48), QSize(148, 104), Qt::RightEdge | Qt::BottomEdge, {}, false, {}
    };
    level.papers[sheetIndex(Sheet::Lens)] = {
        QSize(96, 220), QSize(72, 220), QSize(216, 220), Qt::RightEdge, {}, false, {}
    };

    // Room A (West): Two-story cottage courtyard with 2F Crate Loft (96px climb -> requires Rubbing #1 short step!)
    // Zero ceiling spikes: a natural loft doorway lintel (y=16..50) blocks Lens ceiling-skip while letting
    // players jump straight up from ANY mid-height stamped step through the 46px loft doorway (y=50..96)!
    auto &west = level.pages[sheetIndex(Sheet::West)];
    west.platforms = {
        QRectF(0, 0, 312, 16),       // Natural room ceiling (source for Rubbing #1 short step, #2 long bridge, #4 ┛!)
        QRectF(0, 16, 16, 176),      // Natural left outer wall (source for Rubbing #3 vertical laser shield!)
        QRectF(144, 16, 16, 34),     // Natural 2F loft doorway lintel (y=16..50: blocks Lens skip, leaves 46px doorway!)
        QRectF(16, 96, 144, 16),     // Natural 2F loft floor holding Crate (96px above 1F floor -> unreachable in 1 jump)
        QRectF(296, 16, 16, 96),     // Upper-right doorway lintel (leaves y=112..192 right exit)
        QRectF(0, 192, 312, 32)      // Solid 1F courtyard floor
    };
    west.lasers = {
        {QPointF(292, 110), QPointF(0, 1), true} // Vertical doorway laser: crop West's right edge (312->284) to disable!
    };
    west.crates = {QPointF(80, 64)}; // Inside 2F loft (64px clear left, 32px full-headroom jump zone right of Crate!)

    // Room B (East): Laser Vault & Button A (120px headroom under ceiling spikes; Crate shields player from L_B!)
    auto &east = level.pages[sheetIndex(Sheet::East)];
    east.platforms = {
        QRectF(0, 0, 260, 16),       // Top roof holding vertical entrance laser L_B2 (crop top down to y=26 to disable!)
        QRectF(0, 16, 16, 96),       // Upper-left doorway wall (remains 86px tall after top-crop -> pairs with West ceiling!)
        QRectF(58, 42, 132, 14),     // Arch beam carrying ceiling spikes above pit (below max top-crop y=32)
        QRectF(244, 16, 16, 76),     // Upper-right vault wall
        QRectF(244, 156, 16, 36),    // Lower-right laser pedestal (36px tall; too short for Hub's ┛ laser)
        QRectF(0, 192, 58, 32),      // Left entry floor (y=192)
        QRectF(190, 192, 70, 32)     // Right Button A floor (70px wide; too narrow for Hub's 84px ceiling spikes)
    };
    east.spikes = {
        {{58, 56, 132, 16}, true},   // Ceiling spikes over pit (blocks anti-gravity crate bypass; leaves 120px headroom)
        {{58, 210, 132, 14}, false}  // 132px floor spike pit (12px wider than 120px bridge -> effortless 2D slot-snap!)
    };
    east.lasers = {
        {QPointF(44, 18), QPointF(0, 1), true},    // Entrance vertical laser (top-crop East to disable)
        {QPointF(242, 174), QPointF(-1, 0), true}  // Mid-height horizontal laser (blocked by Crate while crossing bridge!)
    };
    east.buttons = {{QStringLiteral("A"), QRectF(196, 184, 46, 8), false}};

    // Room C (Hub): Dual-Laser Upper Sanctuary
    //   - Lower Laser L_C2 (y=140) shoots under the y=118 cantilevered balcony across the 38px low entry doorway (y=118..156):
    //     requires Rubbing #3 vertical laser shield to enter and hop onto the safe y=118 balcony!
    //   - Upper Laser L_C1 (y=34) shoots through Ceiling Spikes (y=14..38); 40px chimney rejects ┗:
    //     requires Rubbing #4 cross-window ┛ + Lens underside crossing!
    auto &hub = level.pages[sheetIndex(Sheet::Hub)];
    hub.platforms = {
        QRectF(0, 0, 228, 14),       // Upper ceiling beam (keeps inverted travel below y=14 so Laser L_C1 y=34 cannot be skimmed)
        QRectF(0, 14, 14, 46),       // Left outer seal wall
        QRectF(0, 60, 104, 124),     // Goal terrace (y=60, clear of top-left HUD, squarely inside Laser L_C1 y=34 line)
        QRectF(248, 118, 44, 14),    // Safe cantilevered balcony (above y=140 Laser L_C2, lets L_C2 shoot under into doorway!)
        QRectF(292, 156, 48, 28),    // Right entry floor (y=156, aligns with East y=192)
        QRectF(324, 0, 16, 118)      // Upper-right laser wall + low doorway lintel (38px doorway y=118..156 blocks L_C2 jump!)
    };
    hub.spikes = {
        {{144, 14, 84, 24}, true},   // Upper ceiling spikes (y=14..38; 40px safe chimney x=104..144 rejects ┗ left-fin!)
        {{104, 166, 144, 18}, false} // Floor spikes across lower sanctuary pit
    };
    hub.lasers = {
        {QPointF(322, 34), QPointF(-1, 0), true},  // Upper laser through ceiling spikes & Goal chamber
        {QPointF(106, 140), QPointF(1, 0), true}   // Lower entry laser shooting under balcony across low doorway
    };
    hub.gates = {{QStringLiteral("A"), QRectF(80, 14, 18, 46)}};
    hub.flag = QPointF(48, 60);

    level.spawn = QPointF(246, 164);
    level.inkPuzzle = InkPuzzleSpec{
        Sheet::West, {},
        Sheet::Hub, {},
        18.0, {},
        Sheet::Trace, false, 0.0, false, 0.0, true
    };
    return level;
}

LevelData createVersoLevel()
{
    LevelData level;
    // Distinct cache key (> stageCount) so Act 2 sprites never collide with stages 1-8 or Act 1.
    level.number = 106;
    level.title = QStringLiteral("折痕回廊 · Verso");
    level.lensAntiGravity = false;
    level.horizontalPaperTravel = false;
    level.goalStyle = GoalStyle::CreaseCorner;

    // A (West): start page with player + sole wooden crate; doorway faces right.
    level.papers[sheetIndex(Sheet::West)] = {
        QSize(280, 228), QSize(280, 228), QSize(280, 228), {}, Qt::RightEdge
    };
    // B (East): movable flippable leaf; initially both high and low doorways face right.
    level.papers[sheetIndex(Sheet::East)] = {
        QSize(272, 316), QSize(272, 316), QSize(272, 316), {}, Qt::RightEdge
    };
    // C (Hub): goal page with left binding crease spine and right doorway.
    level.papers[sheetIndex(Sheet::Hub)] = {
        QSize(244, 272), QSize(244, 272), QSize(244, 272), {}, Qt::RightEdge
    };

    auto &west = level.pages[sheetIndex(Sheet::West)];
    west.platforms = {
        QRectF(0, 188, 280, 40) // Start floor
    };
    west.crates = {QPointF(126, 156)};
    level.spawn = QPointF(36, 160);

    // B initial (Recto) geometry: horizontal mirror (x -> 272 - r.right()) of the Verso state.
    // Once flipped at C's left crease edge, both high (y=92) and low (y=290) doorways open on the left.
    auto &east = level.pages[sheetIndex(Sheet::East)];
    east.platforms = {
        QRectF(136, 92, 136, 16),  // High doorway ledge (Verso: x=0..136, y=92)
        QRectF(184, 224, 88, 18),  // Low corridor ceiling (Verso: x=0..88, bottom=242 -> 48px corridor)
        QRectF(144, 290, 128, 26), // Low corridor floor (Verso: x=0..128, y=290)
        QRectF(96, 276, 48, 40),   // 14px step & rear push alcove (Verso: x=128..176, y=276)
        QRectF(54, 156, 90, 18),   // Upper crate landing deck (Verso: x=128..218, y=156)
        QRectF(0, 144, 54, 30),    // 12px crate-stop shelf leaving room behind crate (Verso: x=218..272, y=144)
        QRectF(0, 174, 96, 142)    // Lower solid block sealing the rear alcove (Verso: x=176..272, y=174..316)
    };

    auto &hub = level.pages[sheetIndex(Sheet::Hub)];
    hub.platforms = {
        QRectF(0, 240, 244, 32),   // Lower floor aligned with B's low exit
        QRectF(0, 132, 108, 108),  // High goal cliff (108px climb: impossible solo, easy with crate)
        QRectF(198, 0, 46, 178)    // Right entry header tunnel (62px doorway y=178..240)
    };
    hub.flag = QPointF(44, 132);

    level.verso = VersoSpec{Sheet::East, Sheet::Hub, Qt::LeftEdge, 18.0, seamOverlap};
    return level;
}

LevelData createVersoStairsLevel()
{
    LevelData level;
    // Distinct cache key (> stageCount, distinct from old Verso 106).
    level.number = 107;
    level.title = QStringLiteral("折痕回廊 · Stairs");
    level.lensAntiGravity = false;
    level.horizontalPaperTravel = false;
    level.goalStyle = GoalStyle::CreaseCorner;

    // A (West, fixed at x=0..160, y=20..244): 3 stone steps descending to right port (global y=168..216).
    level.papers[sheetIndex(Sheet::West)] = {
        QSize(160, 224), QSize(160, 224), QSize(160, 224), {}, Qt::RightEdge, true,
        {{Qt::RightEdge, 148, 196}}
    };
    // B (East, movable & flippable 180x210): Recto starts with 3 right ports + asymmetric top shaft entry.
    // Flipping at C's left crease swaps side ports to LeftEdge and mirrors TopEdge [50, 98] -> [82, 130].
    level.papers[sheetIndex(Sheet::East)] = {
        QSize(180, 210), QSize(180, 210), QSize(180, 210), {}, Qt::RightEdge | Qt::TopEdge, false,
        {
            {Qt::RightEdge, 39, 87, PortProfile::Triple},
            {Qt::RightEdge, 93, 141, PortProfile::Double},
            {Qt::RightEdge, 147, 195},
            {Qt::TopEdge, 50, 98}
        }
    };
    // C (Hub, fixed at x=370..520, y=0..222): left binding crease, 3 right ports + bottom shaft exit.
    level.papers[sheetIndex(Sheet::Hub)] = {
        QSize(150, 222), QSize(150, 222), QSize(150, 222), {}, Qt::RightEdge | Qt::BottomEdge, true,
        {
            {Qt::RightEdge, 48, 96, PortProfile::Triple},
            {Qt::RightEdge, 102, 150, PortProfile::Double},
            {Qt::RightEdge, 156, 204},
            {Qt::BottomEdge, 8, 56}
        }
    };
    // D (North, fixed at x=730..853, y=20..244): 3 stone steps up to Crease Pattern Paper Corner.
    level.papers[sheetIndex(Sheet::North)] = {
        QSize(123, 224), QSize(123, 224), QSize(123, 224), {}, Qt::LeftEdge, true,
        {{Qt::LeftEdge, 148, 196}}
    };

    // A: 3 stone steps (A1, A2, A3).
    auto &west = level.pages[sheetIndex(Sheet::West)];
    west.platforms = {
        QRectF(0, 152, 56, 72),    // A1: spawn ledge
        QRectF(56, 174, 48, 50),   // A2: mid step
        QRectF(104, 196, 56, 28)   // A3: right doorway threshold (global y=216)
    };
    level.spawn = QPointF(14, 124);

    // B initial (Recto) geometry: horizontal mirror (x -> 180 - r.right()) of Verso state.
    // 4 stone steps (B1..B4) + 1 vertical divider wall separating B mid from the 108px high->low drop shaft.
    auto &east = level.pages[sheetIndex(Sheet::East)];
    east.platforms = {
        QRectF(0, 195, 180, 15),   // B1: low floor (Verso: x=0..180, y=195)
        QRectF(56, 141, 124, 12),  // B2: mid seam floor & low ceiling (Verso: x=0..124, y=141)
        QRectF(124, 87, 56, 8),    // B3: high seam ledge (Verso: x=0..56, y=87)
        QRectF(56, 114, 36, 8),    // B4: high landing / climb step (Verso: x=88..124, y=114)
        QRectF(48, 87, 8, 74)      // Divider wall (Verso: x=124..132, y=87..161; 34px pass below, 108px drop)
    };

    // C: 5 stone steps (C1..C5) + 2 thin shaft/spine walls.
    auto &hub = level.pages[sheetIndex(Sheet::Hub)];
    hub.platforms = {
        QRectF(56, 96, 94, 8),     // C1: solid high corridor beam sealing C mid from C high
        QRectF(118, 150, 32, 6),   // C2: mid seam step (y=150)
        QRectF(64, 168, 26, 54),   // C3: upper relay step (y=168)
        QRectF(90, 190, 28, 32),   // C4: lower relay step (y=190)
        QRectF(118, 204, 32, 18),  // C5: low seam floor (y=204)
        QRectF(0, 0, 8, 222),      // Left binding crease spine wall
        QRectF(56, 104, 8, 118)    // Shaft divider wall sealing shaft (x=8..56) from C low/mid
    };

    // D: 3 stone steps (D1..D3) + Crease Corner goal.
    auto &north = level.pages[sheetIndex(Sheet::North)];
    north.platforms = {
        QRectF(0, 196, 44, 28),    // D1: left doorway threshold (global y=216)
        QRectF(44, 170, 34, 54),   // D2: mid ascent step
        QRectF(78, 144, 45, 80)    // D3: goal terrace
    };
    north.flag = QPointF(100, 144);

    level.verso = VersoSpec{Sheet::East, Sheet::Hub, Qt::LeftEdge, 18.0, seamOverlap};
    return level;
}

LevelData createVersoFinaleLevel()
{
    LevelData level;
    // Distinct cache key (> stageCount, distinct from Verso 106 and Verso Stairs 107).
    level.number = 108;
    level.title = QStringLiteral("折痕回廊 · Verso");
    level.lensAntiGravity = false;
    level.horizontalPaperTravel = false;
    level.goalStyle = GoalStyle::CreaseCorner;

    // A (West, 260x230, freely draggable): start chamber with player + crate; exclusive Arch mid port.
    level.papers[sheetIndex(Sheet::West)] = {
        QSize(260, 230), QSize(260, 230), QSize(260, 230), {}, Qt::RightEdge, false,
        {{Qt::RightEdge, 132, 188, PortProfile::Arch}}
    };
    // B (East, 276x268, freely draggable & flippable):
    // Recto LeftEdge: [Mid Arch (from A), Low Dovetail (mirrors to RightEdge for D)].
    // Recto RightEdge: [High Triple, Mid Double, Low Single] matching C's 3 tiers.
    level.papers[sheetIndex(Sheet::East)] = {
        QSize(276, 268), QSize(276, 268), QSize(276, 268), {}, Qt::LeftEdge | Qt::RightEdge, false,
        {
            {Qt::LeftEdge, 100, 156, PortProfile::Arch},
            {Qt::LeftEdge, 186, 242, PortProfile::Dovetail},
            {Qt::RightEdge, 22, 76, PortProfile::Triple},
            {Qt::RightEdge, 100, 156, PortProfile::Double},
            {Qt::RightEdge, 186, 242, PortProfile::Single}
        }
    };
    // C (Hub, 284x276, freely draggable): dual 3-tier walls, G1/G2 linkage, right-edge binding crease.
    level.papers[sheetIndex(Sheet::Hub)] = {
        QSize(284, 276), QSize(284, 276), QSize(284, 276), {}, Qt::LeftEdge | Qt::RightEdge, false,
        {
            {Qt::LeftEdge, 26, 80, PortProfile::Triple},
            {Qt::LeftEdge, 104, 160, PortProfile::Double},
            {Qt::LeftEdge, 190, 246, PortProfile::Single},
            {Qt::RightEdge, 26, 80, PortProfile::Triple},
            {Qt::RightEdge, 104, 160, PortProfile::Double},
            {Qt::RightEdge, 190, 246, PortProfile::Single}
        }
    };
    // D (North, 260x230, freely draggable): exclusive Dovetail low port, P2/G3 chamber, Crease Corner goal.
    level.papers[sheetIndex(Sheet::North)] = {
        QSize(260, 230), QSize(260, 230), QSize(260, 230), {}, Qt::LeftEdge, false,
        {{Qt::LeftEdge, 134, 190, PortProfile::Dovetail}}
    };

    // A: flat start floor with thick 42px solid base so compact initial overlap with D only touches stone.
    auto &west = level.pages[sheetIndex(Sheet::West)];
    west.platforms = {
        QRectF(0, 188, 260, 42),   // Solid start floor & foundation
        QRectF(244, 114, 16, 18)   // Doorway lintel above Arch exit
    };
    west.crates = {QPointF(132, 156)};
    level.spawn = QPointF(42, 160);

    // B (Recto): Left-mid drop shaft + recovery step; full-width low corridor; Right-mid -> High staircase.
    // Horizontal mirror (x -> 276 - r.right()) turns the staircase into the C-right descent/ascent route
    // and moves the Low Dovetail port to B's RightEdge to mate with D.
    auto &east = level.pages[sheetIndex(Sheet::East)];
    east.platforms = {
        QRectF(0, 242, 276, 26),   // Full-width low corridor floor
        QRectF(0, 156, 24, 12),    // Release the crate early enough to clear the recovery step
        QRectF(94, 198, 24, 6),    // Recovery step back to A, above the crate lane
        QRectF(118, 0, 12, 176),   // Vertical divider wall sealing drop shaft from stairs (66px clearance below)
        QRectF(130, 156, 146, 14), // Right-mid floor sealing low corridor from stairs
        QRectF(130, 116, 54, 12),  // Intermediate stone climb step (40px above mid)
        QRectF(240, 76, 36, 8)     // High seam ledge with a 56px open jump lane
    };

    // C: Full-width solid high beam, central divider + G1 (high) / G2 (low) gates, P1 pressure plate,
    // symmetric low<->mid stairwells above the crate lane, and linkage lever L on high-right.
    auto &hub = level.pages[sheetIndex(Sheet::Hub)];
    hub.platforms = {
        QRectF(0, 246, 284, 30),   // Full-width low floor
        QRectF(0, 80, 284, 14),    // Full-width high beam sealing mid from high
        QRectF(134, 0, 16, 20),    // High gate G1 header
        QRectF(134, 94, 16, 78),   // Central mid divider wall sealing left-mid from right-mid
        QRectF(0, 160, 36, 12),    // Left-mid seam ledge (48px open jump lane)
        QRectF(84, 202, 24, 6),    // Left low<->mid step (38px clearance for the crate)
        QRectF(248, 160, 36, 12),  // Right-mid seam ledge (48px open jump lane)
        QRectF(176, 202, 24, 6)    // Right low<->mid step (38px clearance for the crate)
    };
    hub.buttons = {
        {QStringLiteral("P1"), QRectF(96, 238, 38, 8), false}
    };
    hub.gates = {
        {QStringLiteral("G1"), QRectF(134, 20, 16, 60)},
        {QStringLiteral("G2"), QRectF(134, 172, 16, 74)}
    };

    // D: Low entry corridor, P2 plate backed solidly by goal pedestal, sealed G3 chamber with Crease Corner.
    auto &north = level.pages[sheetIndex(Sheet::North)];
    north.platforms = {
        QRectF(0, 190, 260, 40),   // Low floor & foundation
        QRectF(136, 128, 124, 62), // Goal pedestal (x=136 backstop stably seats crate on P2)
        QRectF(168, 56, 92, 14)    // Goal chamber roof sealed to right edge (y=0..56 empty sky)
    };
    north.buttons = {
        {QStringLiteral("D"), QRectF(94, 182, 42, 8), false}
    };
    north.gates = {
        {QStringLiteral("D"), QRectF(168, 70, 18, 58)}
    };
    north.flag = QPointF(224, 128);

    level.verso = VersoSpec{Sheet::East, Sheet::Hub, Qt::RightEdge, 18.0, seamOverlap};
    level.linkage = LinkageSpec{
        Sheet::Hub,
        QPointF(214, 80),
        QRectF(186, 40, 56, 40),
        QStringLiteral("P1"),
        QStringLiteral("G1"),
        QStringLiteral("G2")
    };
    return level;
}

LevelLayout placeLevel(const LevelData &level, const QSize &workArea)
{
    constexpr int gap = 24;
    constexpr int top = 12;
    const auto west = level.paper(Sheet::West).initial;
    const auto east = level.paper(Sheet::East).initial;
    const auto north = level.paper(Sheet::North).initial;
    const auto hub = level.paper(Sheet::Hub).initial;
    const auto lens = level.paper(Sheet::Lens).initial;
    const auto trace = level.paper(Sheet::Trace).initial;
    LevelLayout layout;
    const auto place = [&](Sheet sheet, const QSize &size, int x, int y) {
        if (!size.isEmpty())
            layout[sheetIndex(sheet)] = {QPointF(x, y), QRectF(QPointF(), size)};
    };
    if (level.inkPuzzle && !trace.isEmpty()) {
        const int colGap = 18;
        if (lens.isEmpty()) {
            // 07 Tutorial layout: West + East (aligned at top for effortless ┗ joining) + Trace on right.
            const int totalW = west.width() + colGap + east.width() + colGap + trace.width();
            const int x0 = qMax(12, (workArea.width() - totalW) / 2);
            const int westY = qMax(12, (workArea.height() - west.height()) / 2);
            const int eastX = x0 + west.width() + colGap;
            const int traceX = qMin(workArea.width() - trace.width() - 8, eastX + east.width() + colGap);
            const int traceY = qMax(12, (workArea.height() - trace.height()) / 2);
            place(Sheet::West, west, x0, westY);
            place(Sheet::East, east, eastX, westY);
            place(Sheet::Trace, trace, traceX, traceY);
            return layout;
        }
        if (!hub.isEmpty()) {
            // 07 Formal V3 5-window architectural layout:
            // Top row: Trace (top-left) + Hub (Upper Sanctuary, top-center) + Lens (tall right strip).
            // Bottom row: West (Start Courtyard, bottom-left) + East (Laser Vault, bottom-center).
            const int mainColW = west.width() + 24 + east.width();
            const int totalW = mainColW + 32 + lens.width();
            const int x0 = qMax(14, (workArea.width() - totalW) / 2);
            const int rowGap = qBound(12, (workArea.height() - hub.height() - west.height() - 20), 28);
            const int totalH = hub.height() + rowGap + west.height();
            const int y0 = qMax(10, (workArea.height() - totalH) / 2);
            const int bottomY = y0 + hub.height() + rowGap;

            const int traceX = x0 + 6;
            const int traceY = y0 + qMax(8, (hub.height() - trace.height()) / 4);
            const int hubX = qMax(traceX + trace.width() + 18, x0 + (mainColW - hub.width()) / 2 - 20);
            const int eastX = x0 + west.width() + 24;
            const int lensX = qMin(workArea.width() - lens.width() - 8,
                                   qMax(eastX + east.width() + 24, hubX + hub.width() + east.width() + 10));
            const int lensY = qMax(12, (workArea.height() - lens.height()) / 2);

            place(Sheet::Trace, trace, traceX, traceY);
            place(Sheet::Hub, hub, hubX, y0);
            place(Sheet::West, west, x0, bottomY);
            place(Sheet::East, east, eastX, bottomY);
            place(Sheet::Lens, lens, lensX, lensY);
            return layout;
        }
        const int rowGap = 16;
        const int midW = qMax(east.width(), trace.width());
        const int totalW = west.width() + colGap + midW + colGap + lens.width();
        const int x0 = qMax(12, (workArea.width() - totalW) / 2);
        const int westY = qMax(12, (workArea.height() - west.height()) / 2);
        const int midX = x0 + west.width() + colGap;
        const int midH = trace.height() + rowGap + east.height();
        const int traceY = qMax(12, (workArea.height() - midH) / 2);
        const int eastY = traceY + trace.height() + rowGap;
        const int traceX = midX + (midW - trace.width()) / 2;
        const int eastX = midX + (midW - east.width()) / 2;
        const int lensX = qMin(workArea.width() - lens.width() - 12, midX + midW + colGap);
        const int lensY = qMax(12, (workArea.height() - lens.height()) / 2);
        place(Sheet::West, west, x0, westY);
        place(Sheet::Trace, trace, traceX, traceY);
        place(Sheet::East, east, eastX, eastY);
        place(Sheet::Lens, lens, lensX, lensY);
        return layout;
    }
    if (level.verso && level.linkage) {
        if (workArea.width() >= 1136) {
            const int totalPaperW = west.width() + east.width() + hub.width() + north.width();
            const int gapX = qMin(28, (workArea.width() - totalPaperW) / 5);
            const int x0 = qMax(8, (workArea.width() - (totalPaperW + gapX * 3)) / 2);
            const auto cy = [&](const QSize &s) { return qMax(12, (workArea.height() - s.height()) / 2); };
            place(Sheet::West, west, x0, cy(west));
            place(Sheet::East, east, x0 + west.width() + gapX, cy(east));
            place(Sheet::Hub, hub, x0 + west.width() + gapX + east.width() + gapX, cy(hub));
            place(Sheet::North, north, x0 + west.width() + gapX + east.width() + gapX + hub.width() + gapX, cy(north));
        } else if (workArea.height() >= 496) {
            const int stripW = west.width() + east.width() + hub.width();
            const int gapX = qBound(10, (workArea.width() - stripW) / 4, 28);
            const int x0 = qMax(8, (workArea.width() - (stripW + gapX * 2)) / 2);
            const int gapY = qMin(24, (workArea.height() - west.height() - north.height()) / 3);
            const int y0 = qMax(12, (workArea.height() - (west.height() + north.height() + gapY)) / 2);
            const int midY = qMax(12, (workArea.height() - hub.height()) / 2);
            place(Sheet::West, west, x0, y0);
            place(Sheet::North, north, x0, y0 + west.height() + gapY);
            place(Sheet::East, east, x0 + west.width() + gapX, midY + 4);
            place(Sheet::Hub, hub, x0 + west.width() + gapX + east.width() + gapX, midY);
        } else {
            const int stripW = west.width() + east.width() + hub.width();
            const int spareW = qMax(0, workArea.width() - stripW);
            const int marginX = qBound(4, spareW / 5, 16);
            const int gapBC = qBound(8, spareW / 5, 14);
            const int staggerX = qBound(8, spareW / 4, 16);
            const int gapDB = qMax(6, spareW - marginX * 2 - gapBC - staggerX);
            const int aX = marginX;
            const int dX = aX + staggerX;
            const int bX = dX + north.width() + gapDB;
            const int cX = qMin(workArea.width() - hub.width() - 4, bX + east.width() + gapBC);
            const int spareH = qMax(0, workArea.height() - 430);
            const int aY = qBound(8, 10 + spareH / 4, 22);
            const int dY = qBound(aY + 194,
                                  workArea.height() - north.height() - qBound(6, spareH / 3, 18),
                                  workArea.height() - north.height() - 4);
            const int cY = qMax(12, (workArea.height() - hub.height()) / 2);
            place(Sheet::West, west, aX, aY);
            place(Sheet::North, north, dX, dY);
            place(Sheet::East, east, bX, cY + 4);
            place(Sheet::Hub, hub, cX, cY);
        }
        return layout;
    }
    if (level.verso && !north.isEmpty()) {
        // Keep C pinned at y=0 so B.top >= 0 preserves the low-to-mid/high anti-skip on any desktop height.
        const int offsetX = qMax(0, (workArea.width() - 853) / 2);
        place(Sheet::West, west, offsetX + 0, 20);
        place(Sheet::Hub, hub, offsetX + 370, 0);
        place(Sheet::North, north, offsetX + 730, 20);
        place(Sheet::East, east, offsetX + 168, 226);
        return layout;
    }
    if (level.verso) {
        constexpr int versoGap = 22;
        const int strip = west.width() + east.width() + hub.width() + versoGap * 2;
        const int x = qMax(4, (workArea.width() - strip) / 2);
        const auto centerY = [&](const QSize &size) {
            return qBound(top, (workArea.height() - size.height()) / 2, qMax(top, workArea.height() - size.height() - top));
        };
        place(Sheet::West, west, x, centerY(west));
        place(Sheet::East, east, x + west.width() + versoGap, centerY(east));
        place(Sheet::Hub, hub, x + west.width() + versoGap + east.width() + versoGap, centerY(hub));
        return layout;
    }
    if (!north.isEmpty() || !hub.isEmpty()) {
        constexpr int rowGap = 22;
        const int bottomHeight = qMax(west.height(), qMax(east.height(), qMax(hub.height(), lens.height())));
        const int totalHeight = (north.isEmpty() ? 0 : north.height() + rowGap) + bottomHeight;
        const int clusterTop = qMax(top, (workArea.height() - totalHeight) / 2);
        const int bottom = clusterTop + (north.isEmpty() ? 0 : north.height() + rowGap);
        if (hub.isEmpty()) {
            const int strip = west.width() + (east.isEmpty() ? 0 : east.width() + gap)
                + (lens.isEmpty() ? 0 : lens.width() + gap);
            const int stripX = qMax(0, (workArea.width() - strip) / 2);
            const int eastX = stripX + west.width() + gap;
            place(Sheet::West, west, stripX, bottom);
            place(Sheet::East, east, eastX, bottom);
            if (!north.isEmpty()) {
                const int northX = east.isEmpty() ? (workArea.width() - north.width()) / 2
                    : eastX + (east.width() - north.width()) / 2;
                place(Sheet::North, north, qBound(0, northX, qMax(0, workArea.width() - north.width())), clusterTop);
            }
            if (!lens.isEmpty()) {
                const int lensX = eastX + (east.isEmpty() ? 0 : east.width() + gap);
                const int lensY = bottom + (bottomHeight - lens.height()) / 2;
                place(Sheet::Lens, lens, qBound(0, lensX, qMax(0, workArea.width() - lens.width())), lensY);
            }
            return layout;
        }
        const int middle = workArea.width() / 2;
        const int hubWidth = qMax(0, hub.width());
        place(Sheet::West, west, middle - hubWidth / 2 - rowGap - west.width(), bottom);
        place(Sheet::Hub, hub, middle - hubWidth / 2, bottom + bottomHeight - hub.height());
        place(Sheet::East, east, middle + hubWidth / 2 + rowGap, bottom);
        place(Sheet::North, north, middle - north.width() / 2, clusterTop);
        place(Sheet::Lens, lens, workArea.width() - lens.width(), clusterTop);
        return layout;
    }
    const int strip = west.width() + (east.isEmpty() ? 0 : east.width() + gap)
        + (lens.isEmpty() ? 0 : lens.width() + gap);
    const int x = qMax(0, (workArea.width() - strip) / 2);
    const int rowHeight = qMax(west.height(), qMax(east.height(), lens.height()));
    const bool needsFoldRoom = !east.isEmpty() && west.height() == 300 && east.height() == 300;
    int y = qMax(top, (workArea.height() - rowHeight) / 2);
    if (needsFoldRoom)
        y = qMin(y, qMax(top, workArea.height() - west.height() - 124));

    place(Sheet::West, west, x, y);
    place(Sheet::East, east, x + west.width() + gap, y);
    if (!lens.isEmpty()) {
        const int idealX = x + west.width() + gap + (east.isEmpty() ? 0 : east.width() + gap);
        const int lensX = qBound(0, idealX, qMax(0, workArea.width() - lens.width()));
        const int lensY = y + (west.height() - lens.height()) / 2;
        place(Sheet::Lens, lens, lensX, lensY);
    }
    return layout;
}
