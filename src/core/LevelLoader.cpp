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

    // 07 Tutorial: Teaches cross-window composite tracing (┗) + free stamping + laser blocking in ~15 seconds.
    // Slide East flush against West to join West's vertical fin + East's horizontal bar into an ┗,
    // capture both with Trace, and stamp freely in West so the left fin blocks the red laser while
    // you walk cleanly underneath it, hop onto the laser-free horizontal step, and reach the Flag!
    level.papers[sheetIndex(Sheet::West)] = {
        QSize(440, 300), QSize(440, 300), QSize(440, 300), {}, {}, false, {}
    };
    level.papers[sheetIndex(Sheet::East)] = {
        QSize(152, 200), QSize(152, 200), QSize(152, 200), {}, {}, false, {}
    };
    level.papers[sheetIndex(Sheet::Trace)] = {
        QSize(132, 96), QSize(132, 96), QSize(132, 96), {}, {}, false, {}
    };

    auto &west = level.pages[sheetIndex(Sheet::West)];
    west.platforms = {
        QRectF(0, 266, 296, 34),     // Clean start floor (walk under ┗, hop onto laser-free step, climb to cliff!)
        QRectF(296, 156, 144, 144),  // High goal cliff (110px climb: unreachable in one 91.85px jump)
        QRectF(422, 42, 18, 66)      // Vertical raw-material fin on West right edge (pairs with East's bar -> ┗)
    };
    west.lasers = {{QPointF(10, 136), QPointF(1, 0), true}}; // Lethal red laser across goal terrace
    west.flag = QPointF(386, 156);

    auto &east = level.pages[sheetIndex(Sheet::East)];
    east.platforms = {
        QRectF(0, 92, 96, 16)        // Horizontal raw-material bar on East left edge (pairs with West's fin -> ┗)
    };

    level.spawn = QPointF(38, 238);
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

    // 07 Formal (A+B: Free Cross-Page Stamping + Cross-Window Composite Rubbing):
    // Act 1: Trace a horizontal bar from West and stamp it INSIDE movable East (bridging East's dual-spike bay),
    //        dock East to West's Left Doorway L1, ferry the Crate inside East across to West's Right Doorway R2,
    //        and press Button A to open Gate A.
    // Act 2: Ride East up to West's Upper-Right Doorway R1 (safely below Red Laser L1 at y=66).
    // Act 3: Dock East's upper-left vertical pillar flush against West's upper-right horizontal ledge to compose
    //        a rigid ┛ (umbrella-bridge + laser-shield fin) across the seam, stamp ┛ freely in the upper pit
    //        (vertical fin blocks Laser L1; horizontal underside lets player glide inverted under the fin past
    //        ceiling & floor spikes), then exit into the laser-free Goal chamber and collect Bridge Paper Corner!
    level.papers[sheetIndex(Sheet::West)] = {
        QSize(400, 360), QSize(400, 360), QSize(400, 360), {}, Qt::LeftEdge | Qt::RightEdge, false, {}
    };
    level.papers[sheetIndex(Sheet::East)] = {
        QSize(180, 240), QSize(180, 240), QSize(180, 240), {}, Qt::LeftEdge | Qt::RightEdge, false, {}
    };
    level.papers[sheetIndex(Sheet::Lens)] = {
        QSize(108, 360), QSize(84, 360), QSize(240, 360), Qt::LeftEdge | Qt::RightEdge, {}, false, {}
    };
    level.papers[sheetIndex(Sheet::Trace)] = {
        QSize(132, 96), QSize(132, 96), QSize(132, 96), {}, {}, false, {}
    };

    auto &west = level.pages[sheetIndex(Sheet::West)];
    west.platforms = {
        // Upper Hall (y=0..142)
        QRectF(0, 0, 264, 14),       // Upper ceiling beam (keeps inverted travel below y=14 so Laser L1 y=36 cannot be skimmed)
        QRectF(0, 14, 14, 46),       // Upper-left outer seal wall (prevents left-seam bypass into Goal)
        QRectF(0, 60, 114, 82),      // Upper-left Goal terrace (y=60, cleanly below HUD badge and inside Laser L1 y=36 line)
        QRectF(384, 0, 16, 78),      // Upper-right wall holding Laser L1 (y=36, clear of HUD pills) above Doorway R1 (y=78..142)
        // Single clean 18px Mid Divider & Horizontal Raw-Material Bar (y=142..160)
        QRectF(0, 142, 400, 18),     // Isolates Upper Hall from Lower Hall; clean right end pairs with East's pillar -> ┛
        // Lower Hall (y=160..360)
        QRectF(0, 160, 14, 78),      // Lower-left upper seal wall above start roof
        QRectF(0, 238, 152, 18),     // Low start ceiling (leaves Left Doorway L1 y=256..320; blocks pit jump)
        QRectF(0, 320, 124, 40),     // Lower-left start floor (Player + Crate)
        QRectF(284, 320, 116, 40)    // Lower-right Button A chamber floor (clean air below y=160 beam for ┛ tracing)
    };
    west.spikes = {
        {{172, 14, 92, 24}, true},    // Upper Ceiling Spikes (y=14..38; Laser L1 y=36 shoots inside -> flat bar cannot do both!)
        {{114, 126, 162, 16}, false}, // Upper Floor Spikes on top of mid divider
        {{124, 160, 160, 18}, true},  // Lower Ceiling Spikes (blocks anti-gravity crate bypass across lower pit)
        {{124, 338, 160, 22}, false}  // Lower Floor Spikes (160px > Trace 132px width: forces East ferry!)
    };
    west.lasers = {
        {QPointF(382, 36), QPointF(-1, 0), true} // Red Laser L1: clear of top-right HUD, cuts through spikes & Goal chamber
    };
    west.crates = {QPointF(36, 288)};
    west.buttons = {{QStringLiteral("A"), QRectF(304, 312, 48, 8), false}};
    west.gates = {{QStringLiteral("A"), QRectF(86, 14, 18, 46)}};
    west.flag = QPointF(50, 60);

    auto &east = level.pages[sheetIndex(Sheet::East)];
    east.platforms = {
        QRectF(0, 6, 18, 64),        // Upper-left vertical raw-material pillar (64px tall; pairs with West's 18px beam -> ┛!)
        QRectF(18, 96, 162, 16),     // Divider ceiling inside East (26px gap below pillar prevents accidental capture)
        QRectF(0, 96, 14, 46),       // Left doorway header (leaves y=142..206 doorway)
        QRectF(166, 112, 14, 30),    // Right doorway header (leaves y=142..206 doorway)
        QRectF(0, 206, 26, 34),      // Left entry threshold (y=206; 128px gap fits 124px traced bar cleanly!)
        QRectF(154, 206, 26, 34)     // Right entry threshold (y=206)
    };
    east.spikes = {
        {{26, 112, 128, 18}, true},  // East ceiling spikes (blocks anti-gravity bypass of East ferry)
        {{26, 226, 128, 14}, false}  // East floor spikes (bridged by stamping a horizontal ink bar inside East!)
    };

    level.spawn = QPointF(80, 292);
    level.inkPuzzle = InkPuzzleSpec{
        Sheet::West, {},
        Sheet::West, {},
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
        const int rowGap = 16;
        if (lens.isEmpty()) {
            // 07 Tutorial layout: West + East (close for L composition) + Trace on right.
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
