#pragma once

#include "physics/WorldSimulation.h"
#include "render/Handwriting.h"

#include <QImage>
#include <QPainter>
#include <QSet>

class TitleWindow;

namespace PaperCopy {
inline constexpr QStringView product = u"Paper Atlas";
inline constexpr QStringView coverFirst = u"Paper";
inline constexpr QStringView coverSecond = u"Atlas";
inline constexpr QStringView start = u"开始游戏";
inline constexpr QStringView resume = u"继续游戏";
inline constexpr QStringView chapters = u"选择关卡";
inline constexpr QStringView quit = u"退出";
inline constexpr QStringView chapterHeading = u"关卡手账";
inline constexpr QStringView back = u"← 返回";
inline constexpr QStringView home = u"返回主页";
inline constexpr QStringView replay = u"再玩一次";
inline constexpr QStringView complete = u"✓";
inline constexpr QStringView incomplete = u"○";
inline constexpr QStringView homeIcon = u"⌂";
inline constexpr QStringView quitIcon = u"×";
inline constexpr QStringView resetIcon = u"R";
inline constexpr QStringView eastMark = u"02";
}

class SketchPainter {
public:
    static void paint(QPainter &painter, Sheet sheet, const QRectF &content,
                      const WorldSimulation &world, Qt::Edges hover = {});
    static bool supportsInterface();
    static QRectF levelHeadingRect(const QSizeF &paperSize);
    static void paintTitle(QPainter &painter, const TitleWindow &title, qreal time);
    static QSize journalSize();
    static QRect journalButtonRect(int index);
    static void paintJournal(QPainter &painter, const QList<LevelData> &levels, const QSet<int> &finished);
    static void paintJournalButton(QPainter &painter, const QRectF &rect, QStringView label,
                                   bool highlighted, bool down = false);
    static QImage titleDesktop(const QSize &size, const TitleWindow &title);
    static QImage glyphSheet(const QSize &size);
    static QImage journalDesktop(const QSize &size, const QList<LevelData> &levels, const QSet<int> &finished);
    static QImage desktop(const QSize &size, const WorldSimulation &world);
};
