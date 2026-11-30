#include <algorithm>
#include "render/SketchPainter.h"
#include "render/PencilAssets.h"
#include "ui/PaperWindow.h"
#include "ui/TitleWindow.h"

#include <QLinearGradient>
#include <QPainterPathStroker>
#include <QRadialGradient>
#include <QtMath>
#include <cmath>

namespace {
void letter(QPainter &p, QStringView text, qreal height, const QRectF &area, const QColor &ink,
            Qt::Alignment alignment = Qt::AlignLeft | Qt::AlignVCenter)
{
    Handwriting::draw(p, Handwriting::fit(text, height, area, alignment), ink);
}

void drawPaper(QPainter &p, Sheet sheet, const QRectF &rect, qreal time)
{
    if (isLens(sheet)) {
        p.setRenderHint(QPainter::Antialiasing, false);
        p.fillRect(rect, QColor(246, 197, 90, 88));
        p.setRenderHint(QPainter::Antialiasing);
        QColor ink = Pencil::amber.darker(144);
        ink.setAlpha(225);
        const auto outline = rect.adjusted(0.65, 0.65, -0.65, -0.65);
        // The clipped stroke also covers rounded device pixels on fractional-DPI edges.
        p.setPen(QPen(ink, 2.1, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
        p.setBrush(Qt::NoBrush);
        p.drawRect(outline);
        Pencil::stroke(p, {outline.topLeft(), outline.topRight(), outline.bottomRight(),
                          outline.bottomLeft(), outline.topLeft()}, time, 143, ink, false);
    } else {
        p.fillRect(rect, Pencil::paper(sheet));
        const auto outline = rect.adjusted(0.8, 0.8, -0.8, -0.8);
        Pencil::stroke(p, {outline.topLeft(), outline.topRight(), outline.bottomRight(),
                          outline.bottomLeft(), outline.topLeft()}, time, 143, QColor(76, 63, 46, 118), false);
    }

    for (const QPointF corner : {rect.topLeft(), rect.topRight(), rect.bottomLeft(), rect.bottomRight()}) {
        const QPointF inward(corner.x() == 0 ? 1 : -1, corner.y() == 0 ? 1 : -1);
        QRadialGradient shade(corner, 31);
        shade.setColorAt(0, QColor(82, 63, 41, 56));
        shade.setColorAt(1, QColor(82, 63, 41, 0));
        p.fillRect(QRectF(corner, corner + inward * 31).normalized(), shade);
        p.setPen(QPen(QColor(89, 69, 49, 72), 0.55, Qt::SolidLine, Qt::RoundCap));
        for (int i = 0; i < 4; ++i) {
            const qreal length = 6 + i * 2.4;
            p.drawLine(corner + QPointF(inward.x() * length, inward.y() * (2 + i * 0.54)),
                       corner + QPointF(inward.x() * (2 + i * 0.8), inward.y() * (length + qSin(i * 6.0))));
        }
    }
}

void drawFoldedPlayer(QPainter &p, qreal time, int facing, qreal motionX, bool onGround)
{
    const qreal tailEnd = -facing * (19 + qAbs(motionX) / 42);
    const qreal sway = qSin(time * 14) * (1.4 + qAbs(motionX) / 95);
    QPainterPath tail(QPointF(-facing * 9, 6));
    tail.quadTo(-facing * 17, 8 - sway, tailEnd, 4 + sway);
    p.setPen(QPen(Pencil::red, 2.3, Qt::SolidLine, Qt::RoundCap));
    p.drawPath(tail);

    p.setPen(Qt::NoPen);
    QRadialGradient shadow(QPointF(0, 13), 18);
    shadow.setColorAt(0, QColor(63, 48, 36, onGround ? 86 : 30));
    shadow.setColorAt(1, QColor(63, 48, 36, 0));
    p.setBrush(shadow);
    p.drawEllipse(QRectF(-17, 9, 34, 8));
    QPainterPath eraser;
    eraser.moveTo(-11, -13);
    eraser.lineTo(7, -13.5);
    eraser.lineTo(13, -7);
    eraser.lineTo(13, 10);
    eraser.quadTo(13, 13, 9, 13);
    eraser.lineTo(-10, 13);
    eraser.quadTo(-13, 13, -13, 9);
    eraser.lineTo(-13, -9);
    eraser.quadTo(-13, -12, -11, -13);
    p.fillPath(eraser, QColor("#FFFDF7"));
    p.save();
    p.setClipPath(eraser);
    p.setPen(QPen(QColor(110, 91, 73, 70), 0.64, Qt::SolidLine, Qt::RoundCap));
    for (int i = 0; i < 10; ++i) {
        const qreal x = -8 + i * 2.8 + qSin(i * 14) * 0.7;
        p.drawLine(QPointF(x, 13), QPointF(x + 6, 7 - i * 0.63));
    }
    p.restore();
    Pencil::stroke(p, eraser.toSubpathPolygons().first(), time, 192, Pencil::graphite, false);
    const QPolygonF fold{{7, -13}, {6, -6}, {13, -7}};
    p.setBrush(QColor("#E9DFCE"));
    p.setPen(Qt::NoPen);
    p.drawPolygon(fold);
    Pencil::stroke(p, fold, time, 44, QColor(72, 57, 40, 145), false);

    const qreal look = facing * 1.45;
    const qreal blink = std::fmod(time + 0.65, 3.2);
    for (const int side : {-1, 1}) {
        const qreal x = look + side * 4.8;
        p.setPen(QPen(Pencil::graphite, 1.25, Qt::SolidLine, Qt::RoundCap));
        if (blink < 0.11) {
            p.drawLine(QPointF(x - 1.5, 1.5), QPointF(x + 1.5, 1.5));
        } else {
            p.setPen(Qt::NoPen);
            p.setBrush(Pencil::graphite);
            p.drawEllipse(QPointF(x, 1), 1.6, 2.15);
        }
    }
    p.setPen(QPen(Pencil::graphite, 0.85, Qt::SolidLine, Qt::RoundCap));
    p.drawArc(QRectF(look - 1.8, 4, 3.6, 2.4), 195 * 16, 150 * 16);
}

void drawPlayer(QPainter &p, const QPointF &contentOrigin, const WorldSimulation &world)
{
    const auto &player = world.player();
    p.save();
    p.translate(player.body.center() - contentOrigin);
    p.scale(1, player.gravityDir);
    const qreal air = player.onGround ? 0 : qMin<qreal>(0.095, qAbs(player.velocityY) * 0.00022);
    const qreal height = 1 + air - world.landing() * 0.64;
    p.translate(0, 13 * (1 - height));
    p.scale(1.0 / height, height);
    drawFoldedPlayer(p, world.time(), world.facing(), player.motionX, player.onGround);
    p.restore();
}

void drawJoin(QPainter &p, Sheet sheet, const QRectF &content, const OpenSeam &seam)
{
    const qreal x = sheet == Sheet::West ? content.width() : 0;
    const qreal inner = sheet == Sheet::West ? x - 12 : x + 12;
    const qreal top = seam.top - content.top();
    const qreal bottom = seam.bottom - content.top();
    QLinearGradient wash(x, 0, inner, 0);
    wash.setColorAt(0, QColor(47, 158, 143, 134));
    wash.setColorAt(1, QColor(47, 158, 143, 0));
    p.fillRect(QRectF(qMin(x, inner), top, 12, bottom - top), wash);
    p.setPen(QPen(Pencil::mint, 2));
    p.drawLine(QPointF(x, top), QPointF(x, bottom));
}

QPainterPath arrowHead(const QPointF &tip, const QPointF &wing1, const QPointF &wing2)
{
    QPainterPath path(wing1);
    path.quadTo((wing1 + tip) / 2 + QPointF(0.7, 0.4), tip);
    path.quadTo((tip + wing2) / 2 + QPointF(-0.5, 0.4), wing2);
    return path;
}

QPainterPath graphiteInk(const QPainterPath &line, qreal width, bool dashed = false)
{
    QPainterPathStroker stroke;
    stroke.setWidth(width);
    stroke.setCapStyle(Qt::RoundCap);
    stroke.setJoinStyle(Qt::RoundJoin);
    if (dashed)
        stroke.setDashPattern({4.0, 4.0});
    return stroke.createStroke(line);
}

void drawLensMark(QPainter &p, const QSizeF &size)
{
    p.save();
    p.translate(size.width() / 2, size.height() * 0.75);
    QPainterPath shaft(QPointF(-2, 15));
    shaft.cubicTo(1, 6, -3, -6, 0, -17);
    p.fillPath(graphiteInk(shaft, 1.7) + graphiteInk(arrowHead({0, -17}, {-8, -6}, {7, -7}), 1.5),
               QColor(119, 85, 38, 163));
    p.setPen(QPen(QColor(137, 96, 45, 70), 0.8, Qt::SolidLine, Qt::RoundCap));
    for (const int side : {-1, 1}) {
        QPainterPath current(QPointF(12 * side, 21));
        current.quadTo(15 * side, 12, 11 * side, 5);
        p.drawPath(current);
    }
    p.restore();
}

void drawControls(QPainter &p, Sheet sheet, const QSizeF &size, const WorldSimulation &world, Qt::Edges hover)
{
    const QColor faint(78, 63, 48, 167);
    if (sheet == Sheet::West) {
        const auto band = PaperWindow::cornerButton(size, CornerAction::Home)
            .united(PaperWindow::cornerButton(size, CornerAction::Quit));
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(246, 239, 224, 210));
        p.drawRoundedRect(band, 3, 3);
        for (const auto action : PaperWindow::cornerActions) {
            const auto button = PaperWindow::cornerButton(size, action);
            const int number = static_cast<int>(action) - static_cast<int>(CornerAction::Stage1) + 1;
            if (number == world.level().number) {
                p.setPen(Qt::NoPen);
                p.setBrush(QColor(72, 56, 36, 33));
                p.drawEllipse(button.adjusted(2, 2, -2, -2));
            }
            auto mark = QString::number(number);
            if (action == CornerAction::Home)
                mark = PaperCopy::homeIcon.toString();
            else if (action == CornerAction::Reset)
                mark = PaperCopy::resetIcon.toString();
            else if (action == CornerAction::Quit)
                mark = PaperCopy::quitIcon.toString();
            letter(p, mark, 13, button.adjusted(2, 2, -2, -2), faint, Qt::AlignCenter);
        }
        QRectF heading = SketchPainter::levelHeadingRect(size);
        if (world.level().number == 3)
            heading.translate(0, 28);
        QString caption = QStringLiteral("%1").arg(world.level().number, 2, 10, QLatin1Char('0'));
        if (heading.width() >= 96)
            caption += QStringLiteral("  ") + world.level().title.section(QStringLiteral(" · "), 0, 0);
        letter(p, caption, 13, heading, QColor(89, 73, 55, 205));
        if (world.level().paper(sheet).resizeEdges.testFlag(Qt::BottomEdge)) {
            const qreal y = size.height() - 4;
            const qreal x = size.width() / 2;
            p.setPen(QPen(faint, 0.75, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(x - 10, y), QPointF(x + 9, y - 0.4));
            for (int i = -1; i <= 1; ++i)
                p.drawLine(QPointF(x + i * 4, y - 3), QPointF(x + i * 4, y + 1));
        }
    } else if (isLens(sheet)) {
        drawLensMark(p, size);
    } else {
        letter(p, PaperCopy::eastMark, 13, QRectF(16, 13, 32, 18), QColor(63, 83, 69, 149));
    }
    if (!hover)
        return;
    p.setPen(QPen(QColor(41, 36, 31, 200), 2));
    const auto w = size.width();
    const auto h = size.height();
    if (hover.testFlag(Qt::TopEdge))
        p.drawLine(QPointF(0, 1), QPointF(w, 1));
    if (hover.testFlag(Qt::BottomEdge))
        p.drawLine(QPointF(0, h - 1), QPointF(w, h - 1));
    if (hover.testFlag(Qt::LeftEdge))
        p.drawLine(QPointF(1, 0), QPointF(1, h));
    if (hover.testFlag(Qt::RightEdge))
        p.drawLine(QPointF(w - 1, 0), QPointF(w - 1, h));
}

void drawPage(QPainter &p, Sheet sheet, const QRectF &content, const WorldSimulation &world)
{
    const auto &page = world.level().page(sheet);
    const QPointF origin = world.paper(sheet).worldOrigin;
    const QPointF offset = origin - content.topLeft();
    quint32 seed = 213;
    if (world.level().number == 1) {
        p.save();
        p.translate(offset);
        p.setPen(QPen(QColor(93, 86, 72, 130), 1, Qt::DashLine));
        for (const auto &platform : page.platforms) {
            p.drawLine(QPointF(2, platform.top()), platform.topLeft());
            p.drawLine(QPointF(2, platform.top() - 4), QPointF(2, platform.top() + 4));
        }
        p.restore();
    }
    for (const auto &platform : page.platforms) {
        Pencil::platform(p, platform.translated(offset), world.time(), seed);
        seed += 53;
    }
    for (const Spike &spike : page.spikes) {
        const auto clipped = visibleSpike(spike.rect.translated(origin), content);
        if (!clipped.isEmpty())
            Pencil::spikes(p, clipped.translated(-content.topLeft()), world.time(), spike.ceiling);
    }
    for (const auto &button : page.buttons) {
        const bool down = world.pressed(button.id);
        const QRectF pad = button.rect.translated(offset);
        Pencil::platform(p, down ? pad.adjusted(0, 2, 0, -2) : pad,
                         world.time(), 335, down ? Pencil::mint : Pencil::amber.darker(160));
        const qreal y = button.rect.top() == 0 ? pad.bottom() + 15 : pad.top() - 4;
        letter(p, button.id, 11, QRectF(pad.left() + 2, y - 11, qMax(10.0, pad.width() - 4), 11),
               Pencil::graphite);
    }
    for (const auto &gate : page.gates) {
        const QRectF barrier = gate.rect.translated(offset);
        if (world.pressed(gate.buttonId)) {
            p.setPen(QPen(QColor(120, 108, 90, 95), 1.0, Qt::DashLine));
            p.setBrush(QColor(255, 252, 244, 91));
            p.drawRect(barrier);
        } else {
            Pencil::platform(p, barrier, world.time(), 681, QColor(109, 75, 58));
        }
    }
    for (const auto &gate : page.gates) {
        const auto rect = gate.rect.translated(offset);
        letter(p, gate.buttonId, 12, QRectF(rect.left() - 16, rect.bottom() - 56, 15, 16),
               Pencil::graphite, Qt::AlignCenter);
    }
    if (world.level().paper(sheet).seamEdges) {
        // Draw half diamonds at the floors that actually reach the joining edge.
        p.save();
        p.translate(offset);
        p.setPen(QPen(QColor(91, 109, 99, 190), 1.4));
        const bool west = sheet == Sheet::West;
        const int x = west ? world.level().paper(sheet).maximum.width() : 0;
        for (const auto &floor : page.platforms) {
            if (floor.width() < 36 || (west ? floor.right() : floor.left()) != x)
                continue;
            const QPointF entry(x + (west ? -2 : 2), floor.top() - 15);
            const bool blocked = std::any_of(page.platforms.cbegin(), page.platforms.cend(),
                [&](const QRectF &solid) { return solid.contains(entry); });
            if (blocked)
                continue;
            const auto y = floor.top() - 15;
            const int tip = x + (west ? -9 : 9);
            p.drawLine(QPointF(x, y - 7), QPointF(tip, y));
            p.drawLine(QPointF(tip, y), QPointF(x, y + 7));
        }
        p.restore();
    }
    if (page.flag)
        Pencil::flag(p, *page.flag + offset, world.time());
}

bool visibleBody(const BodyState &body, Sheet sheet, const std::optional<OpenSeam> &seam)
{
    return body.owner == sheet || (seam && seam->fits(body.body) && seam->straddles(body.body));
}

void drawCrate(QPainter &p, const QRectF &box, qreal time)
{
    p.fillRect(box, QColor("#DFBE8D"));
    Pencil::platform(p, box, time, 394, QColor("#765439"));
    const auto inner = box.adjusted(4, 4, -4, -4);
    Pencil::stroke(p, {inner.topLeft(), inner.bottomRight()}, time, 451, QColor("#765439"), false);
    Pencil::stroke(p, {inner.bottomLeft(), inner.topRight()}, time, 476, QColor("#765439"), false);
}

void drawTitleButton(QPainter &p, const QRectF &button, bool highlighted)
{
    if (highlighted)
        Pencil::platform(p, button, 0, 538, QColor(136, 103, 72, 88));
    else
        Pencil::stroke(p, {button.bottomLeft() + QPointF(0, -1), button.bottomRight()},
                       0, 277, QColor(98, 76, 52, 72), false);
    if (highlighted)
        Pencil::stroke(p, {button.bottomLeft() + QPointF(12, -4), button.bottomRight() - QPointF(12, 5)},
                       0, 542, QColor(168, 59, 48, 205), false);
}

void drawDiorama(QPainter &p, qreal time)
{
    p.save();
    p.translate(292, 65);
    const QRectF scene(0, 0, 251, 248);
    QLinearGradient wash(scene.topLeft(), scene.bottomRight());
    wash.setColorAt(0, QColor(255, 250, 236, 176));
    wash.setColorAt(1, QColor(211, 187, 153, 50));
    p.fillRect(scene, wash);
    Pencil::stroke(p, {{0, 0}, {251, 1}, {250, 248}, {-1, 247}, {0, 0}},
                   0, 567, QColor(83, 64, 46, 142));
    p.setClipRect(scene, Qt::IntersectClip);
    p.setPen(QPen(QColor(132, 108, 85, 69), 0.7, Qt::SolidLine, Qt::RoundCap));
    p.drawLine(QPointF(10, 23), QPointF(31, 23));
    p.drawLine(QPointF(20, 13), QPointF(20, 34));
    p.drawLine(QPointF(215, 222), QPointF(235, 222));
    p.drawLine(QPointF(225, 211), QPointF(225, 233));

    const QRectF first(32, 170, 61, 26);
    const QRectF middle(93, 149, 62, 47);
    const QRectF last(155, 119, 62, 77);
    for (const auto &step : {first, middle, last})
        Pencil::platform(p, step, 0, quint32(step.x()), QColor(94, 72, 52, 191));
    Pencil::flag(p, {191, last.top()}, time);

    const qreal lift = (1 - qCos(time * 1.8)) / 2;
    const qreal bottom = 211 - 39 * lift;
    QPainterPath movingFrame(QPointF(15, bottom));
    movingFrame.lineTo(15.6, 41);
    movingFrame.quadTo(119, 39, 233, 41.5);
    movingFrame.lineTo(232, bottom - 0.8);
    movingFrame.quadTo(114, bottom + 2.4, 15, bottom);
    p.fillPath(graphiteInk(movingFrame, 1.05, true), QColor(104, 83, 65, 165));
    p.fillPath(graphiteInk(arrowHead({232, bottom - 13}, {228, bottom - 8}, {236, bottom - 8}), 1.1),
               QColor(172, 63, 51, 180));
    Pencil::stroke(p, {{103, bottom + 1}, {124, bottom + 0.2}, {145, bottom + 1}},
                   0, 326, QColor(171, 62, 51, 173), false);

    p.translate(69, first.top() - 18.8 - lift * 2);
    p.scale(1.4, 1.4);
    drawFoldedPlayer(p, time, 1, 24, true);
    p.restore();
}

void drawTitleHome(QPainter &p, const TitleWindow &title, qreal time)
{
    const QColor draft(130, 103, 74, 94);
    p.setPen(QPen(draft, 0.7, Qt::DashLine));
    p.drawLine(QPointF(31, 101), QPointF(262, 93));
    p.drawLine(QPointF(31, 148), QPointF(264, 141));
    p.setPen(QPen(QColor(167, 60, 48, 170), 1.1, Qt::DashLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    p.drawPolyline(QPolygonF{{29, 142}, {24, 65}, {258, 58}, {266, 145}, {29, 153}});
    QTransform tilt;
    tilt.translate(32, 130);
    tilt.rotate(-2.5);
    tilt.translate(-32, -130);
    Handwriting::draw(p, Handwriting::fit(PaperCopy::coverFirst, 26, QRectF(38, 72, 214, 29),
                                          Qt::AlignLeft, tilt), QColor("#564133"));
    Handwriting::draw(p, Handwriting::fit(PaperCopy::coverSecond, 51, QRectF(49, 101, 200, 42),
                                          Qt::AlignLeft, tilt), QColor("#42342B"));
    for (int i = 0; i < title.buttonCount(); ++i) {
        const auto button = title.buttonRect(i);
        drawTitleButton(p, button, title.highlightedButton() == i);
        letter(p, title.buttonText(i), 20, button.adjusted(14, 4, -14, -6), Pencil::graphite);
    }
    drawDiorama(p, time);
}

void drawChapters(QPainter &p, const TitleWindow &title)
{
    letter(p, PaperCopy::chapterHeading, 31, QRectF(45, 42, 246, 34), QColor("#47372C"));
    Pencil::stroke(p, {{46, 83}, {166, 82}, {251, 81}, {532, 83}},
                   0, 747, QColor(159, 61, 50, 162), false);
    const int back = title.buttonCount() - 1;
    for (int i = 0; i < title.buttonCount(); ++i) {
        const QRectF button = title.buttonRect(i);
        const bool highlighted = title.highlightedButton() == i;
        drawTitleButton(p, button, highlighted);
        const auto cell = [&](qreal x, qreal width) { return button.adjusted(x, 3, x + width - button.width(), -6); };
        if (i == back) {
            letter(p, title.buttonText(i), 16, cell(12, 89), QColor("#664C3B"));
            continue;
        }
        letter(p, QStringLiteral("%1").arg(i + 1, 2, 10, QLatin1Char('0')), 16, cell(13, 32), QColor("#785C46"));
        const QString titleText = title.buttonText(i);
        const auto separator = QStringLiteral(" · ");
        letter(p, titleText.section(separator, 0, 0), 18, cell(61, 139), Pencil::graphite);
        const auto subtitle = titleText.section(separator, 1);
        if (!subtitle.isEmpty())
            letter(p, subtitle, 17, cell(210, 140), QColor("#725847"));
        if (title.chapterFinished(i))
            letter(p, PaperCopy::complete, 17, cell(447, 25), QColor("#AE4439"), Qt::AlignCenter);
    }
}

void drawDesktop(QPainter &p, const QSize &size)
{
    QLinearGradient backdrop(0, 0, size.width(), size.height());
    backdrop.setColorAt(0, QColor("#E7EADF"));
    backdrop.setColorAt(1, QColor("#BEC9C0"));
    p.fillRect(QRect(QPoint(), size), backdrop);
}

void drawPaperShadow(QPainter &p, const QSizeF &size)
{
    p.setBrush(Qt::NoBrush);
    for (int i = 8; i >= 2; i -= 2) {
        p.setPen(QPen(QColor(30, 39, 33, 9), i * 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawRect(QRectF(QPointF(0, 5), size));
    }
}
}

bool SketchPainter::supportsInterface()
{
    constexpr std::array copy{
        PaperCopy::product, PaperCopy::coverFirst, PaperCopy::coverSecond, PaperCopy::start, PaperCopy::resume,
        PaperCopy::chapters, PaperCopy::quit, PaperCopy::chapterHeading, PaperCopy::back,
        PaperCopy::home, PaperCopy::replay, PaperCopy::complete, PaperCopy::incomplete, PaperCopy::homeIcon,
        PaperCopy::quitIcon, PaperCopy::resetIcon, PaperCopy::eastMark
    };
    for (const auto text : copy)
        if (!Handwriting::isSupported(text))
            return false;
    return Handwriting::isSupported(Handwriting::repertoire());
}

QRectF SketchPainter::levelHeadingRect(const QSizeF &paperSize)
{
    const qreal buttonLeft = PaperWindow::cornerButton(paperSize, CornerAction::Home).left();
    return QRectF(16, 14, qBound(0.0, buttonLeft - 26, 120.0), 18);
}

void SketchPainter::paint(QPainter &p, Sheet sheet, const QRectF &content,
                          const WorldSimulation &world, Qt::Edges hover)
{
    p.save();
    const QRectF local(QPointF(), content.size());
    p.setClipRect(local, Qt::IntersectClip);
    p.setRenderHint(QPainter::Antialiasing);
    drawPaper(p, sheet, local, world.time());
    if (!isLens(sheet)) {
        drawPage(p, sheet, content, world);
        const auto &seam = world.seam();
        if (seam)
            drawJoin(p, sheet, content, *seam);
        for (qsizetype index = 0; index < world.crateCount(); ++index) {
            const auto &crate = world.crate(index);
            if (visibleBody(crate, sheet, seam))
                drawCrate(p, crate.body.translated(-content.topLeft()), world.time());
        }
        if (visibleBody(world.player(), sheet, seam))
            drawPlayer(p, content.topLeft(), world);
    }
    drawControls(p, sheet, local.size(), world, hover);
    p.restore();
}

void SketchPainter::paintTitle(QPainter &p, const TitleWindow &title, qreal time)
{
    p.save();
    const QRectF paper(QPointF(), title.size());
    p.setClipRect(paper, Qt::IntersectClip);
    p.setRenderHint(QPainter::Antialiasing);
    drawPaper(p, Sheet::West, paper, 0);
    if (title.isChapterPage())
        drawChapters(p, title);
    else
        drawTitleHome(p, title, time);
    p.restore();
}

QSize SketchPainter::journalSize()
{
    return {412, 300};
}

QRect SketchPainter::journalButtonRect(int index)
{
    return {30 + index * 176, 248, 164, 34};
}

void SketchPainter::paintJournal(QPainter &p, const QList<LevelData> &levels, const QSet<int> &finished)
{
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    drawPaper(p, Sheet::West, QRectF(QPointF(), journalSize()), 0);
    letter(p, PaperCopy::product, 29, QRectF(30, 20, 352, 36), Pencil::graphite);
    Pencil::stroke(p, {{30, 61}, {174, 60}, {277, 61}, {382, 60}},
                   0, 747, QColor(159, 61, 50, 162), false);
    for (qsizetype stage = 0; stage < levels.size(); ++stage) {
        const qreal top = 69 + stage * 33;
        const bool won = finished.contains(stage);
        letter(p, won ? PaperCopy::complete : PaperCopy::incomplete, 18, QRectF(29, top, 28, 25),
               won ? QColor("#AE4439") : QColor("#88735C"), Qt::AlignCenter);
        letter(p, levels[stage].title, 18, QRectF(66, top, 310, 25), Pencil::graphite);
        Pencil::stroke(p, {{32, top + 28}, {189, top + 27.5}, {381, top + 28}},
                       0, 277 + quint32(stage), QColor(98, 76, 52, 50), false);
    }
    p.restore();
}

void SketchPainter::paintJournalButton(QPainter &p, const QRectF &rect, QStringView label, bool highlighted, bool down)
{
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    if (down)
        p.fillRect(rect, QColor(136, 103, 72, 35));
    drawTitleButton(p, rect.adjusted(1, 1, -1, -1), highlighted || down);
    letter(p, label, 18, rect.adjusted(12, 3, -12, -5), Pencil::graphite, Qt::AlignCenter);
    p.restore();
}

QImage SketchPainter::glyphSheet(const QSize &size)
{
    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    QPainter p(&image);
    p.setRenderHint(QPainter::Antialiasing);
    drawPaper(p, Sheet::West, QRectF(QPointF(), size), 0);
    constexpr int columns = 17;
    const auto glyphs = Handwriting::repertoire();
    const int rows = (glyphs.size() + columns - 1) / columns;
    const qreal column = (size.width() - 100.0) / columns;
    const qreal row = (size.height() - 150.0) / rows;
    for (qsizetype i = 0; i < glyphs.size(); ++i) {
        const QRectF cell(50 + (i % columns) * column, 32 + (i / columns) * row, column, row);
        p.setPen(QPen(QColor(125, 104, 78, 55), 0.6));
        p.setBrush(Qt::NoBrush);
        p.drawRect(cell);
        letter(p, glyphs.sliced(i, 1), 31, cell, Pencil::graphite, Qt::AlignCenter);
    }
    letter(p, PaperCopy::product, 24, QRectF(50, size.height() - 86, size.width() - 100, 34),
           Pencil::graphite, Qt::AlignCenter);
    return image;
}

QImage SketchPainter::journalDesktop(const QSize &size, const QList<LevelData> &levels, const QSet<int> &finished)
{
    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    QPainter p(&image);
    drawDesktop(p, size);
    const auto journal = journalSize();
    const qreal scale = qMin((size.width() - 140.0) / journal.width(), (size.height() - 108.0) / journal.height());
    p.translate((QPointF(size.width(), size.height()) - QPointF(journal.width(), journal.height()) * scale) / 2);
    p.scale(scale, scale);
    drawPaperShadow(p, journal);
    paintJournal(p, levels, finished);
    paintJournalButton(p, journalButtonRect(0), PaperCopy::home, true);
    paintJournalButton(p, journalButtonRect(1), PaperCopy::replay, false);
    return image;
}

QImage SketchPainter::titleDesktop(const QSize &size, const TitleWindow &title)
{
    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    QPainter p(&image);
    drawDesktop(p, size);
    const qreal scale = qMin((size.width() - 140.0) / title.width(), (size.height() - 108.0) / title.height());
    p.translate((QPointF(size.width(), size.height()) - QPointF(title.width(), title.height()) * scale) / 2);
    p.scale(scale, scale);
    drawPaperShadow(p, title.size());
    paintTitle(p, title, 0.82);
    return image;
}

QImage SketchPainter::desktop(const QSize &size, const WorldSimulation &world)
{
    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    QPainter p(&image);
    drawDesktop(p, size);

    QRectF bounds;
    for (Sheet sheet : sheets)
        bounds = bounds.united(world.window(sheet));
    const qreal scale = qMin((size.width() - 140) / bounds.width(), (size.height() - 108) / bounds.height());
    p.translate(QPointF(size.width() / 2.0, size.height() / 2.0) - bounds.center() * scale);
    p.scale(scale, scale);
    for (Sheet sheet : sheets) {
        const auto content = world.window(sheet);
        if (content.isEmpty())
            continue;
        p.save();
        p.translate(content.topLeft());
        if (!isLens(sheet))
            drawPaperShadow(p, content.size());
        paint(p, sheet, content, world);
        p.restore();
    }
    return image;
}
