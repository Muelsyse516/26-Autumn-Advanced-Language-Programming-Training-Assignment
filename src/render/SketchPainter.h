#pragma once

#include "physics/WorldSimulation.h"
#include "render/Handwriting.h"
#include "render/SketchVfx.h"

#include <QIcon>
#include <QImage>
#include <QPainter>
#include <array>
#include <optional>

class TitleWindow;
class RenderCache;
enum class CornerAction;
enum class PauseAction;

struct PaperPaintState {
    struct Item {
        QRectF bounds;
        qreal state = 0;
        bool grounded = false;

        bool operator==(const Item &other) const
        {
            return bounds == other.bounds && state == other.state && grounded == other.grounded;
        }
    };

    QList<Item> items;
    QRegion movingInk;
    QRegion laserInk;
    int inkPhase = -1;
    bool versoFlipped = false;
};

namespace PaperCopy {
inline constexpr QStringView product = u"The World in Windows";
inline constexpr QStringView coverFirst = u"The World in";
inline constexpr QStringView coverSecond = u"Windows";
inline constexpr QStringView start = u"开始游戏";
inline constexpr QStringView resume = u"继续游戏";
inline constexpr QStringView chapters = u"选择关卡";
inline constexpr QStringView quit = u"退出";
inline constexpr QStringView chapterHeading = u"关卡";
inline constexpr QStringView tutorial = u"教学";
inline constexpr QStringView back = u"← 返回";
inline constexpr QStringView complete = u"✓";
inline constexpr QStringView homeIcon = u"⌂";
inline constexpr QStringView quitIcon = u"×";
inline constexpr QStringView resetIcon = u"R";
inline constexpr QStringView muteIcon = u"♪";
inline constexpr QStringView pauseHeading = u"暂停";
inline constexpr QStringView pauseKey = u"Esc";
inline constexpr QStringView pauseMusicOn = u"开";
inline constexpr QStringView pauseMusicOff = u"关";
inline constexpr std::array<QStringView, 5> pauseActions{u"继续", u"重来", u"选关", u"音乐开关", u"返回标题"};
}

class SketchPainter {
public:
    static void paint(QPainter &painter, Sheet sheet, const QRectF &content,
                      const WorldSimulation &world, Qt::Edges hover = {},
                      const SketchVfx *vfx = nullptr,
                      std::optional<CornerAction> hoverAction = std::nullopt,
                      bool muted = false,
                      bool backdropOn = false, RenderCache *cache = nullptr, qreal rasterScale = 0,
                      const QRegion &dirty = {}, bool isolatedLens = false, bool hoverClip = false,
                      bool hoverBadge = false);
    static QRectF versoClipRect(Sheet sheet, const QRectF &content, const WorldSimulation &world);
    static QRegion animatedPaper(const QTransform &toWidget, Sheet sheet, const QRectF &content,
                                 const WorldSimulation &world, const SketchVfx &vfx, PaperPaintState &previous);
    static bool supportsInterface();
    static QRectF levelHeadingRect(const QSizeF &paperSize);
    static QRectF levelBadgeRect(const LevelData &level, const QSizeF &paperSize);
    static void paintPauseCard(QPainter &painter, const QSizeF &size, std::optional<PauseAction> hover, bool muted);
    static void paintTitle(QPainter &painter, const TitleWindow &title, qreal time, RenderCache *cache = nullptr,
                           const QRegion &dirty = {});
    static void paintDeskMat(QPainter &painter, const QRect &bounds, bool withFrame = true);
    static QImage titleDesktop(const QSize &size, const TitleWindow &title);
    static QImage glyphSheet(const QSize &size);
    static QImage desktop(const QSize &size, const WorldSimulation &world, const SketchVfx *vfx = nullptr);
    static QImage renderAppIcon(int size);
    static QIcon appIcon();
};
