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
constexpr std::array paperNames{"west", "east", "north", "hub", "lens"};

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
            if (!isLens(sheet)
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
    return result.size() == stageCount ? result : QList<LevelData>();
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
    const auto packaged = read(QDir(applicationDirectory).filePath("levels/windows_levels.json"));
    if (!packaged.stages.isEmpty())
        return packaged;
    return read(QStringLiteral(":/levels/windows_levels.json"));
}

LevelLayout placeLevel(const LevelData &level, const QSize &workArea)
{
    constexpr int gap = 18;
    constexpr int top = 12;
    const auto west = level.paper(Sheet::West).initial;
    const auto east = level.paper(Sheet::East).initial;
    const auto north = level.paper(Sheet::North).initial;
    const auto hub = level.paper(Sheet::Hub).initial;
    const auto lens = level.paper(Sheet::Lens).initial;
    LevelLayout layout;
    const auto place = [&](Sheet sheet, const QSize &size, int x, int y) {
        if (!size.isEmpty())
            layout[sheetIndex(sheet)] = {QPointF(x, y), QRectF(QPointF(), size)};
    };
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
