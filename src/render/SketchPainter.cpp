#include "render/SketchPainter.h"

#include "render/PencilAssets.h"
#include "render/RenderCache.h"
#include "ui/PaperWindow.h"
#include "ui/TitleWindow.h"

#include <QLinearGradient>
#include <QElapsedTimer>
#include <QPainterPathStroker>
#include <QRadialGradient>
#include <QVarLengthArray>
#include <QtMath>
#include <cmath>

namespace {
bool needsInk(const QPainter &p, const QRegion &dirty, const QRectF &bounds)
{
    return dirty.isEmpty() || dirty.intersects(p.worldTransform().mapRect(bounds).toAlignedRect().adjusted(-2, -2, 2, 2));
}

void letter(QPainter &p, QStringView text, qreal height, const QRectF &area, const QColor &ink,
            Qt::Alignment alignment = Qt::AlignLeft | Qt::AlignVCenter)
{
    Handwriting::draw(p, Handwriting::fitCached(text, height, area, alignment), ink);
}

void drawMuteGlyph(QPainter &p, const QRectF &rect, bool muted, const QColor &ink, qreal height = 13)
{
    letter(p, PaperCopy::muteIcon, height, rect, muted ? QColor(126, 108, 92, 165) : ink, Qt::AlignCenter);
    if (muted) {
        p.save();
        p.setPen(QPen(Pencil::red, 1.5, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(rect.topLeft() + QPointF(2.5, 2.5), rect.bottomRight() - QPointF(2.5, 2.5));
        p.restore();
    }
}

void drawBackdropGlyph(QPainter &p, const QRectF &rect, bool active, const QColor &ink)
{
    p.save();
    const QRectF frame = rect.adjusted(2.0, 3.0, -2.0, -3.0);
    if (active) {
        p.setBrush(QColor(236, 178, 196, 165));
        p.setPen(QPen(QColor(148, 76, 102, 225), 1.15, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    } else {
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(ink, 1.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    }
    p.drawRoundedRect(frame, 1.5, 1.5);
    // Tiny drafting-mat inner card silhouette.
    const QRectF card = frame.adjusted(frame.width() * 0.22, frame.height() * 0.24,
                                       -frame.width() * 0.22, -frame.height() * 0.24);
    p.setBrush(active ? QColor("#FAF4E6") : QColor(ink.red(), ink.green(), ink.blue(), 42));
    p.setPen(QPen(active ? QColor(148, 76, 102, 200) : ink, 0.75));
    p.drawRect(card);
    p.restore();
}

void drawDraftingGrid(QPainter &p, const QRectF &rect, const QPointF &anchorOffset)
{
    constexpr qreal step = 24.0;
    const qreal startX = std::fmod(-anchorOffset.x(), step);
    const qreal startY = std::fmod(-anchorOffset.y(), step);
    p.save();
    p.setPen(QPen(QColor(112, 95, 75, 16), 0.6));
    for (qreal x = startX < 0 ? startX + step : startX; x < rect.width(); x += step)
        p.drawLine(QPointF(x, 0), QPointF(x, rect.height()));
    for (qreal y = startY < 0 ? startY + step : startY; y < rect.height(); y += step)
        p.drawLine(QPointF(0, y), QPointF(rect.width(), y));
    p.restore();
}

void drawPaperOutline(QPainter &p, const QRectF &rect, qreal time)
{
    const auto outline = rect.adjusted(0.8, 0.8, -0.8, -0.8);
    Pencil::stroke(p, {outline.topLeft(), outline.topRight(), outline.bottomRight(),
                       outline.bottomLeft(), outline.topLeft()}, time, 143, QColor(76, 63, 46, 122), false);
}

void drawPaper(QPainter &p, Sheet sheet, const QRectF &rect, qreal time, const QPointF &gridAnchor = {},
               bool isolatedLens = false, bool directLensInk = true)
{
    if (isLens(sheet)) {
        // Source-over with a uniform tint commutes with premultiplied gradient interpolation.
        // Combine the amber tint and diagonal sheen so resizing only shades the pixels once.
        static const auto stops = [] {
            const QColor amber(246, 197, 90, 86);
            const auto overAmber = [&](const QColor &sheen) {
                const qreal top = sheen.alphaF();
                const qreal bottom = amber.alphaF() * (1 - top);
                const qreal alpha = top + bottom;
                return QColor::fromRgbF((sheen.redF() * top + amber.redF() * bottom) / alpha,
                                        (sheen.greenF() * top + amber.greenF() * bottom) / alpha,
                                        (sheen.blueF() * top + amber.blueF() * bottom) / alpha,
                                        alpha);
            };
            return QGradientStops{{0.0, overAmber(QColor(255, 248, 224, 52))},
                                  {0.45, overAmber(QColor(255, 232, 168, 12))},
                                  {1.0, overAmber(QColor(218, 152, 48, 34))}};
        }();
        QLinearGradient sheen(rect.topLeft(), rect.bottomRight());
        sheen.setStops(stops);
        p.setRenderHint(QPainter::Antialiasing, false);
        if (isolatedLens)
            p.setCompositionMode(QPainter::CompositionMode_Source);
        p.fillRect(rect, sheen);
        p.setCompositionMode(QPainter::CompositionMode_SourceOver);
        p.setRenderHint(QPainter::Antialiasing);

        QColor ink = Pencil::amber.darker(148);
        ink.setAlpha(228);
        const auto outline = rect.adjusted(0.65, 0.65, -0.65, -0.65);
        p.setPen(QPen(ink, 2.0, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
        p.setBrush(Qt::NoBrush);
        p.drawRect(outline);
        // Subtle ruler ticks along left & right edges of the tracing sheet.
        p.setPen(QPen(QColor(135, 92, 34, 92), 0.85));
        QVarLengthArray<QLineF, 64> ticks;
        for (qreal y = 16.0; y < rect.height() - 12.0; y += 14.0) {
            const qreal len = (int(y / 14.0) % 2 == 0) ? 5.5 : 3.2;
            ticks.append(QLineF(2.5, y, 2.5 + len, y));
            ticks.append(QLineF(rect.width() - 2.5, y, rect.width() - 2.5 - len, y));
        }
        p.drawLines(ticks.constData(), int(ticks.size()));
        if (directLensInk)
            Pencil::stroke(p, {outline.topLeft(), outline.topRight(), outline.bottomRight(),
                               outline.bottomLeft(), outline.topLeft()}, time, 143, ink, false);
    } else {
        p.fillRect(rect, Pencil::paper(sheet));
        drawDraftingGrid(p, rect, gridAnchor);
        drawPaperOutline(p, rect, time);
    }
}

void drawPaperEdges(QPainter &p, RenderCache &cache, Sheet sheet, const QRectF &visible,
                    const QSize &maximum, int frame, qreal scale)
{
    const qreal inset = isLens(sheet) ? 0.65 : 0.8;
    QColor color = isLens(sheet) ? Pencil::amber.darker(148) : QColor(76, 63, 46, 122);
    if (isLens(sheet))
        color.setAlpha(228);
    for (int edge = 0; edge != 4; ++edge) {
        const bool horizontal = edge % 2 == 0;
        const qreal span = (horizontal ? maximum.width() : maximum.height()) + 2;
        const QPointF end = horizontal ? QPointF(span, 0) : QPointF(0, span);
        const QRectF ink = QRectF(QPointF(), end).adjusted(-5, -5, 5, 5);
        const QPointF anchor = horizontal ? QPointF(inset, edge == 0 ? inset : visible.height() - inset)
                                          : QPointF(edge == 1 ? visible.width() - inset : inset, inset);
        cache.sprite(p, anchor, ink, {RenderLayer::Outline, 0, sheet, ink.size(), frame, edge + 1},
                     scale, [&](QPainter &target) {
            const auto points = edge < 2 ? QPolygonF{QPointF(), end} : QPolygonF{end, QPointF()};
            Pencil::stroke(target, points, (frame + 0.125) / 6, 143 + 757 * edge, color, false);
        });
    }
}

void drawFoldedPlayer(QPainter &p, qreal time, int facing, qreal motionX, bool onGround,
                      HeroMood mood = HeroMood::Idle, qreal runPhase = 0.0)
{
    const qreal tailEnd = -facing * (19 + qAbs(motionX) / 40 + (mood == HeroMood::Jump ? 3.0 : 0.0));
    const qreal sway = qSin(time * 14.5) * (1.5 + qAbs(motionX) / 88);
    QPainterPath tail(QPointF(-facing * 9, 6));
    tail.quadTo(-facing * 17, 8 - sway, tailEnd, 3.5 + sway);
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(Pencil::red, 2.35, Qt::SolidLine, Qt::RoundCap));
    p.drawPath(tail);

    p.setPen(Qt::NoPen);
    QRadialGradient shadow(QPointF(0, 13), 18);
    shadow.setColorAt(0, QColor(63, 48, 36, onGround ? 90 : 32));
    shadow.setColorAt(1, QColor(63, 48, 36, 0));
    p.setBrush(shadow);
    p.drawEllipse(QRectF(-17, 9, 34, 8));

    p.save();
    if (mood == HeroMood::Run)
        p.rotate(qSin(runPhase) * 3.8 + facing * 2.2);
    else if (mood == HeroMood::Push)
        p.rotate(facing * 6.5);
    else if (mood == HeroMood::Celebrate)
        p.translate(0, -qAbs(qSin(time * 9.5)) * 4.5);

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
    // Fast pre-clipped pencil corner shading (avoids per-frame QPainterPath clip mask).
    p.setPen(QPen(QColor(110, 91, 73, 66), 0.68, Qt::SolidLine, Qt::RoundCap));
    for (int i = 0; i < 6; ++i) {
        const qreal x = -8.0 + i * 3.2;
        const qreal len = qMin(5.0, 11.5 - x);
        p.drawLine(QPointF(x, 12.0), QPointF(x + len, 12.0 - len * 0.82));
    }
    const qreal j = (Pencil::boilFrame(time) & 1) ? 0.35 : -0.35;
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(Pencil::graphite, 1.55, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.drawPath(eraser);
    p.setPen(QPen(QColor(68, 54, 40, 82), 0.9, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.drawPath(eraser.translated(j, -j * 0.7));
    const QPolygonF fold{{7, -13}, {6, -6}, {13, -7}};
    p.setBrush(QColor("#E9DFCE"));
    p.setPen(QPen(QColor(72, 57, 40, 165), 1.05, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.drawPolygon(fold);

    // Expressive eyes, blush & mouth!
    const qreal look = facing * 1.55;
    const qreal blink = std::fmod(time + 0.65, 3.2);

    // Rosy cheeks on celebrate / inverted / push.
    if (mood == HeroMood::Celebrate || mood == HeroMood::Inverted || mood == HeroMood::Push) {
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(217, 75, 67, mood == HeroMood::Celebrate ? 85 : 52));
        p.drawEllipse(QPointF(look - 7.0, 4.2), 2.3, 1.35);
        p.drawEllipse(QPointF(look + 7.0, 4.2), 2.3, 1.35);
    }

    for (const int side : {-1, 1}) {
        const qreal x = look + side * 4.8;
        p.setPen(QPen(Pencil::graphite, 1.25, Qt::SolidLine, Qt::RoundCap));
        p.setBrush(Qt::NoBrush);
        if (mood == HeroMood::Celebrate) {
            // Happy ^ ^ arches!
            p.drawArc(QRectF(x - 2.3, -0.5, 4.6, 3.6), 20 * 16, 140 * 16);
        } else if (mood == HeroMood::Push) {
            // Focused determined > < eyes!
            p.drawLine(QPointF(x - 1.6, 0.2), QPointF(x + 1.6, 1.8));
            p.drawLine(QPointF(x + 1.6, 1.8), QPointF(x - 1.4, 3.0));
        } else if (blink < 0.11 && mood != HeroMood::Jump && mood != HeroMood::Fall) {
            p.drawLine(QPointF(x - 1.6, 1.5), QPointF(x + 1.6, 1.5));
        } else {
            const qreal ry = (mood == HeroMood::Jump || mood == HeroMood::Fall || mood == HeroMood::Inverted)
                ? 2.55 : 2.15;
            p.setPen(Qt::NoPen);
            p.setBrush(Pencil::graphite);
            p.drawEllipse(QPointF(x, 0.9), 1.65, ry);
            // Tiny lively eye highlight dot.
            p.setBrush(QColor("#FFFDF7"));
            p.drawEllipse(QPointF(x + 0.45 * facing, 0.1), 0.55, 0.55);
        }
    }

    p.setPen(QPen(Pencil::graphite, 0.95, Qt::SolidLine, Qt::RoundCap));
    p.setBrush(Qt::NoBrush);
    if (mood == HeroMood::Jump || mood == HeroMood::Inverted) {
        p.drawEllipse(QPointF(look, 5.2), 1.5, 1.7);
    } else if (mood == HeroMood::Fall) {
        QPainterPath wavy(QPointF(look - 2.2, 5.5));
        wavy.quadTo(look - 1.0, 4.4, look, 5.5);
        wavy.quadTo(look + 1.0, 6.6, look + 2.2, 5.5);
        p.drawPath(wavy);
    } else if (mood == HeroMood::Push) {
        p.drawLine(QPointF(look - 1.9, 5.5), QPointF(look + 1.9, 5.1));
    } else if (mood == HeroMood::Celebrate) {
        p.drawArc(QRectF(look - 2.6, 3.3, 5.2, 3.6), 195 * 16, 150 * 16);
    } else {
        p.drawArc(QRectF(look - 1.9, 4.0, 3.8, 2.5), 195 * 16, 150 * 16);
    }

    // Tiny effort dash when pushing a crate.
    if (mood == HeroMood::Push) {
        p.setPen(QPen(QColor(82, 134, 152, 175), 1.1, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(-facing * 9.5, -6.5), QPointF(-facing * 12.2, -9.2));
    }
    p.restore();
}

void drawPlayer(QPainter &p, const QPointF &contentOrigin, const WorldSimulation &world, const SketchVfx *vfx)
{
    const auto &player = world.player();
    const HeroMood mood = vfx ? vfx->heroMood(world) : HeroMood::Idle;
    const qreal runPhase = vfx ? vfx->runPhase() : 0.0;
    p.save();
    p.translate(player.body.center() - contentOrigin);
    p.scale(1, player.gravityDir);
    const qreal air = player.onGround ? 0 : qMin<qreal>(0.095, qAbs(player.velocityY) * 0.00022);
    const qreal height = 1 + air - world.landing() * 0.64;
    p.translate(0, 13 * (1 - height));
    p.scale(1.0 / height, height);
    drawFoldedPlayer(p, world.time(), world.facing(), player.motionX, player.onGround, mood, runPhase);
    p.restore();
}

void drawJoin(QPainter &p, Sheet sheet, const QRectF &content, const OpenSeam &seam,
              qreal time, qreal flash)
{
    const bool farEdge = sheet == seam.first;
    const qreal edge = farEdge ? (seam.vertical ? content.height() : content.width()) : 0;
    const qreal offset = seam.vertical ? content.left() : content.top();
    const qreal depth = 13.0 + flash * 10.0;
    const qreal inner = edge + (farEdge ? -depth : depth);
    const QPointF start = seam.vertical ? QPointF(seam.start - offset, edge) : QPointF(edge, seam.start - offset);
    const QPointF end = seam.vertical ? QPointF(seam.end - offset, edge) : QPointF(edge, seam.end - offset);
    const QPointF inset = seam.vertical ? QPointF(0, inner - edge) : QPointF(inner - edge, 0);

    QLinearGradient wash(start, start + inset);
    wash.setColorAt(0.0, QColor(47, 158, 143, qRound(140 + 85 * flash)));
    wash.setColorAt(0.55, QColor(47, 158, 143, qRound(44 + 55 * flash)));
    wash.setColorAt(1.0, QColor(47, 158, 143, 0));
    p.fillRect(QRectF(start, end + inset).normalized(), wash);

    // Core mint seam line + traveling stitched thread highlights.
    p.setPen(QPen(Pencil::mint, 2.0 + flash * 1.4));
    p.drawLine(start, end);

    QPen stitchPen(QColor(246, 255, 252, qRound(165 + 75 * flash)), 1.45, Qt::DashLine, Qt::RoundCap);
    stitchPen.setDashPattern({5.0, 9.0});
    stitchPen.setDashOffset(-std::fmod(time * 28.0, 14.0));
    p.setPen(stitchPen);
    p.drawLine(start, end);
}

void drawNearSeam(QPainter &p, Sheet sheet, const QRectF &content, const NearSeam &near, qreal time)
{
    const auto &seam = near.seam;
    const bool farEdge = sheet == seam.first;
    const qreal edge = farEdge ? (seam.vertical ? content.height() - 1.5 : content.width() - 1.5) : 1.5;
    const qreal offset = seam.vertical ? content.left() : content.top();
    const qreal pulse = 0.68 + 0.32 * qSin(time * 7.5);
    const qreal strength = near.proximity * pulse;
    const qreal depth = 8.0 + 7.0 * near.proximity;
    const qreal inner = edge + (farEdge ? -depth : depth);
    const QPointF start = seam.vertical ? QPointF(seam.start - offset, edge) : QPointF(edge, seam.start - offset);
    const QPointF end = seam.vertical ? QPointF(seam.end - offset, edge) : QPointF(edge, seam.end - offset);
    const QPointF inset = seam.vertical ? QPointF(0, inner - edge) : QPointF(inner - edge, 0);

    QLinearGradient wash(start, start + inset);
    wash.setColorAt(0.0, QColor(47, 158, 143, qRound(92 * strength)));
    wash.setColorAt(1.0, QColor(47, 158, 143, 0));
    p.fillRect(QRectF(start, end + inset).normalized(), wash);

    QPen previewPen(QColor(47, 158, 143, qRound(185 * strength)), 1.75, Qt::DashLine, Qt::RoundCap);
    previewPen.setDashPattern({4.0, 5.5});
    previewPen.setDashOffset(-std::fmod(time * 22.0, 9.5));
    p.setPen(previewPen);
    p.drawLine(start, end);
}

void drawPageTurn(QPainter &p, const QRectF &local, qreal progress)
{
    // Subtle sketchbook page-turn sweep & warm veil over 0.28s.
    const qreal eased = progress * progress;
    p.save();
    p.fillRect(local, QColor(248, 242, 228, qRound(165 * eased)));
    const qreal sweepX = local.width() * (1.0 - progress);
    QLinearGradient fold(sweepX - 36.0, 0, sweepX + 18.0, 0);
    fold.setColorAt(0.0, QColor(72, 58, 44, 0));
    fold.setColorAt(0.65, QColor(72, 58, 44, qRound(48 * progress)));
    fold.setColorAt(1.0, QColor(255, 252, 244, qRound(110 * progress)));
    p.fillRect(QRectF(sweepX - 36.0, 0, 54.0, local.height()), fold);
    p.restore();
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

void drawTutorialHints(QPainter &p, Sheet sheet, const QRectF &content,
                       const WorldSimulation &world, const SketchVfx &vfx)
{
    if (world.level().number != 1 || !vfx.hasActiveTutorial())
        return;
    const qreal time = world.time();
    const qreal pulse = 0.5 + 0.5 * qSin(time * 4.2);
    const QPointF offset = world.paper(sheet).worldOrigin - content.topLeft();
    const QSizeF sz = content.size();

    if (sheet == Sheet::West) {
        const qreal a0 = vfx.tutorialAlpha(0);
        if (a0 > 0.01) {
            p.save();
            p.setOpacity(a0 * 0.78);
            const auto drawKey = [&](const QRectF &r, QStringView label, qreal fontSize = 11.5) {
                p.setPen(QPen(QColor(86, 68, 52, 185), 1.1, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                p.setBrush(QColor(252, 248, 238, 190));
                p.drawRoundedRect(r, 4.0, 4.0);
                letter(p, label, fontSize, r.adjusted(2, 2, -2, -2), QColor(74, 58, 44, 225), Qt::AlignCenter);
            };
            const QPointF base = offset + QPointF(14.0, 124.0);
            drawKey(QRectF(base.x() + 26, base.y(), 22, 20), u"W");
            drawKey(QRectF(base.x(), base.y() + 24, 22, 20), u"A");
            drawKey(QRectF(base.x() + 26, base.y() + 24, 22, 20), u"S");
            drawKey(QRectF(base.x() + 52, base.y() + 24, 22, 20), u"D");
            drawKey(QRectF(base.x() + 82, base.y() + 24 - pulse * 2.0, 46, 20), u"空格", 11.0);
            p.setPen(QPen(QColor(112, 88, 66, 145), 1.0, Qt::DashLine, Qt::RoundCap));
            p.setBrush(Qt::NoBrush);
            QPainterPath arc(QPointF(base.x() + 86, base.y() + 18));
            arc.quadTo(base.x() + 105, base.y() + 4 - pulse * 2.0, base.x() + 124, base.y() + 18);
            p.drawPath(arc);
            p.restore();
        }
        const qreal a1 = vfx.tutorialAlpha(1);
        if (a1 > 0.01) {
            p.save();
            p.setOpacity(a1 * (0.72 + 0.24 * pulse));
            const qreal cx = 252.0;
            const qreal by = sz.height() - 8.0;
            const qreal liftY = by - 26.0 - pulse * 6.0;
            p.setPen(QPen(QColor(186, 68, 54, 220), 1.65, Qt::DashLine, Qt::RoundCap));
            p.drawLine(QPointF(cx, by), QPointF(cx, liftY));
            p.setPen(QPen(QColor(186, 68, 54, 235), 1.75, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            const QPolygonF head{{cx - 6.5, liftY + 7.5}, {cx, liftY - 2.0}, {cx + 6.5, liftY + 7.5}};
            p.drawPolyline(head);
            p.setPen(QPen(QColor(186, 68, 54, 155), 1.35, Qt::DashLine, Qt::RoundCap));
            p.drawLine(QPointF(cx - 28, by + 3.5), QPointF(cx + 28, by + 3.5));
            const QRectF tag(cx - 44.0, by - 54.0, 88.0, 18.0);
            p.setPen(QPen(QColor(186, 68, 54, 130), 0.85));
            p.setBrush(QColor(252, 246, 236, 215));
            p.drawRoundedRect(tag, 4.0, 4.0);
            letter(p, u"拖动底边", 12.0, tag.adjusted(4, 1, -4, -1), QColor(172, 58, 46, 235), Qt::AlignCenter);
            p.restore();
        }
        const qreal a2 = vfx.tutorialAlpha(2);
        if (a2 > 0.01) {
            p.save();
            p.setOpacity(a2 * (0.72 + 0.24 * pulse));
            const qreal rx = sz.width() - 8.0;
            const qreal cy = offset.y() + 74.0;
            const qreal tipX = rx - 34.0 - pulse * 7.0;
            p.setPen(QPen(QColor(186, 68, 54, 220), 1.65, Qt::DashLine, Qt::RoundCap));
            p.drawLine(QPointF(rx, cy), QPointF(tipX, cy));
            p.setPen(QPen(QColor(186, 68, 54, 235), 1.75, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            const QPolygonF head{{tipX + 7.5, cy - 6.5}, {tipX - 2.0, cy}, {tipX + 7.5, cy + 6.5}};
            p.drawPolyline(head);
            p.setPen(QPen(QColor(186, 68, 54, 155), 1.35, Qt::DashLine, Qt::RoundCap));
            p.drawLine(QPointF(rx + 3.5, cy - 18), QPointF(rx + 3.5, cy + 18));
            const QRectF tag(sz.width() - 108.0, offset.y() + 114.0, 98.0, 18.0);
            p.setPen(QPen(QColor(186, 68, 54, 130), 0.85));
            p.setBrush(QColor(252, 246, 236, 215));
            p.drawRoundedRect(tag, 4.0, 4.0);
            letter(p, u"拖动右边拨箱", 11.5, tag.adjusted(4, 1, -4, -1), QColor(172, 58, 46, 235), Qt::AlignCenter);
            p.restore();
        }
        const qreal a3 = vfx.tutorialAlpha(3);
        if (a3 > 0.01) {
            p.save();
            p.setOpacity(a3 * (0.72 + 0.24 * pulse));
            const qreal rx = sz.width() - 8.0;
            const qreal cy = offset.y() + 152.0;
            const qreal tipX = rx - 4.0 + pulse * 4.0;
            p.setPen(QPen(Pencil::mint, 1.7, Qt::DashLine, Qt::RoundCap));
            p.drawLine(QPointF(rx - 30.0, cy), QPointF(tipX, cy));
            p.setPen(QPen(Pencil::mint, 1.75, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            const QPolygonF head{{tipX - 7.0, cy - 6.0}, {tipX + 1.0, cy}, {tipX - 7.0, cy + 6.0}};
            p.drawPolyline(head);
            p.restore();
        }
    } else if (sheet == Sheet::East) {
        const qreal a3 = vfx.tutorialAlpha(3);
        if (a3 > 0.01) {
            p.save();
            p.setOpacity(a3 * (0.72 + 0.24 * pulse));
            const qreal lx = 10.0;
            const qreal cy = offset.y() + 152.0;
            const qreal tipX = lx + 4.0 - pulse * 4.0;
            p.setPen(QPen(Pencil::mint, 1.7, Qt::DashLine, Qt::RoundCap));
            p.drawLine(QPointF(lx + 34.0, cy), QPointF(tipX, cy));
            p.setPen(QPen(Pencil::mint, 1.75, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            const QPolygonF head{{tipX + 7.0, cy - 6.0}, {tipX - 1.0, cy}, {tipX + 7.0, cy + 6.0}};
            p.drawPolyline(head);
            const QRectF tag(14.0, offset.y() + 120.0, 102.0, 18.0);
            p.setPen(QPen(QColor(47, 158, 143, 145), 0.85));
            p.setBrush(QColor(246, 252, 248, 220));
            p.drawRoundedRect(tag, 4.0, 4.0);
            letter(p, u"拖动双窗拼合", 11.5, tag.adjusted(4, 1, -4, -1), QColor(36, 128, 115, 240), Qt::AlignCenter);
            p.restore();
        }
    }
}

void drawStageBanner(QPainter &p, const QSizeF &size, const WorldSimulation &world, const SketchVfx &vfx,
                     bool cacheLayout)
{
    const qreal alpha = vfx.bannerAlpha();
    if (alpha <= 0.01)
        return;
    const QString text = QStringLiteral("%1").arg(world.level().number, 2, 10, QLatin1Char('0'));
    const qreal maxW = qMax(72.0, size.width() - 28.0);
    const qreal bannerW = qMin(maxW, 88.0);
    const qreal bannerH = 28.0;
    const qreal y = 34.0 - vfx.bannerSlide() * 14.0;
    const QRectF ribbon((size.width() - bannerW) * 0.5, y, bannerW, bannerH);

    p.save();
    p.setOpacity(alpha);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(54, 42, 30, 34));
    p.drawRoundedRect(ribbon.translated(0, 2.0), 5, 5);
    p.setBrush(QColor(252, 246, 234, 244));
    p.setPen(QPen(QColor(112, 90, 68, 165), 1.0));
    p.drawRoundedRect(ribbon, 5, 5);
    // Tiny crimson bookmark notch on the left.
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(186, 68, 54, 215));
    p.drawRoundedRect(QRectF(ribbon.left() + 3.5, ribbon.top() + 5.0, 2.6, ribbon.height() - 10.0), 1.3, 1.3);
    if (cacheLayout) {
        p.translate(0, y);
        letter(p, text, 14.0, ribbon.translated(0, -y).adjusted(10, 3, -8, -4),
               Pencil::graphite, Qt::AlignCenter);
    } else {
        Handwriting::draw(p, Handwriting::fit(text, 14.0, ribbon.adjusted(10, 3, -8, -4), Qt::AlignCenter),
                          Pencil::graphite);
    }
    p.restore();
}

void drawLensArrow(QPainter &p)
{
    QPainterPath shaft(QPointF(-1.5, 16));
    shaft.cubicTo(1.2, 6, -2.5, -6, 0, -17);
    p.fillPath(graphiteInk(shaft, 1.75) + graphiteInk(arrowHead({0, -17}, {-8, -6}, {7, -7}), 1.55),
               QColor(118, 82, 32, 178));
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(QColor(137, 96, 45, 86), 0.85, Qt::SolidLine, Qt::RoundCap));
    for (const int side : {-1, 1}) {
        QPainterPath current(QPointF(12 * side, 21));
        current.quadTo(15 * side, 12, 11 * side, 5);
        p.drawPath(current);
    }
}

void drawLensMark(QPainter &p, const QSizeF &size, qreal time, RenderCache *cache, qreal scale)
{
    // Subtle animated rising anti-gravity motes & airflow ribbons across the tracing sheet.
    p.save();
    const int streams = qBound(2, int(size.width() / 36.0), 6);
    for (int i = 0; i < streams; ++i) {
        const qreal x = size.width() * (i + 0.5) / streams;
        const qreal cycle = std::fmod(time * 0.48 + i * 0.37, 1.0);
        const qreal y = size.height() * (1.08 - cycle * 1.16);
        const qreal alpha = qSin(qBound(0.0, cycle, 1.0) * M_PI);
        p.setPen(QPen(QColor(152, 102, 34, qRound(76 * alpha)), 0.9, Qt::SolidLine, Qt::RoundCap));
        QPainterPath ribbon(QPointF(x, y + 18));
        ribbon.quadTo(x + qSin(time * 4.0 + i) * 3.5, y + 9, x, y);
        p.drawPath(ribbon);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(255, 246, 210, qRound(155 * alpha)));
        p.drawEllipse(QPointF(x + qCos(time * 3.2 + i) * 4.0, y - 6.0), 1.8, 1.8);
    }

    const qreal bob = qSin(time * 3.4) * 3.0;
    const QPointF anchor(size.width() / 2, size.height() * 0.74 + bob);
    if (cache) {
        cache->sprite(p, anchor, QRectF(-18, -21, 36, 46),
                      {RenderLayer::Lens, 0, Sheet::Lens, {}, 0, 0}, scale, drawLensArrow);
    } else {
        p.translate(anchor);
        drawLensArrow(p);
    }
    p.restore();
}

void drawParticles(QPainter &p, const QRectF &content, const SketchVfx &vfx)
{
    const QPointF origin = content.topLeft();
    const QRectF expanded = content.adjusted(-48, -48, 48, 48);
    for (const auto &pt : vfx.particles()) {
        if (!expanded.contains(pt.pos))
            continue;
        const qreal t = qBound(0.0, pt.age / qMax(0.001, pt.life), 1.0);
        const qreal alpha = 1.0 - t * t;
        const QPointF local = pt.pos - origin;
        QColor c = pt.color;
        c.setAlpha(qRound(c.alpha() * alpha));

        p.save();
        p.translate(local);
        switch (pt.kind) {
        case VfxParticle::Kind::Dust: {
            const qreal r = pt.size + (pt.endSize - pt.size) * t;
            p.setPen(QPen(QColor(c.red(), c.green(), c.blue(), qRound(c.alpha() * 0.65)), 0.7));
            p.setBrush(QColor(c.red(), c.green(), c.blue(), qRound(c.alpha() * 0.42)));
            p.drawEllipse(QPointF(0, 0), r, r * 0.82);
            break;
        }
        case VfxParticle::Kind::Scrap: {
            p.rotate(pt.angle);
            const qreal w = pt.size;
            const qreal h = pt.size * 0.62;
            p.setPen(QPen(QColor(68, 55, 42, qRound(150 * alpha)), 0.7));
            p.setBrush(c);
            p.drawRect(QRectF(-w / 2, -h / 2, w, h));
            break;
        }
        case VfxParticle::Kind::Spark: {
            p.rotate(pt.angle);
            const qreal r = pt.size * (1.0 - 0.55 * t);
            p.setPen(QPen(c, 1.35, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(-r, 0), QPointF(r, 0));
            p.drawLine(QPointF(0, -r), QPointF(0, r));
            p.setPen(QPen(QColor(255, 253, 245, qRound(190 * alpha)), 0.8, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(-r * 0.45, -r * 0.45), QPointF(r * 0.45, r * 0.45));
            break;
        }
        case VfxParticle::Kind::Ring: {
            const qreal r = pt.size + (pt.endSize - pt.size) * std::sqrt(t);
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(c, qMax(0.8, 2.2 * (1.0 - t)), Qt::SolidLine, Qt::RoundCap));
            p.drawEllipse(QPointF(0, 0), r, r * 0.88);
            break;
        }
        case VfxParticle::Kind::Slash: {
            p.rotate(pt.angle);
            const qreal half = pt.size * (0.65 + 0.35 * t);
            p.setPen(QPen(c, 2.2 * (1.0 - t * 0.5), Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(-half, 0), QPointF(half, 0));
            break;
        }
        }
        p.restore();
    }
}

void drawResizeGuides(QPainter &p, const QSizeF &size, Qt::Edges allowed, Qt::Edges hover, qreal time)
{
    if (!allowed)
        return;
    const qreal pulse = 0.5 + 0.5 * qSin(time * 2.8);
    const auto drawEdge = [&](Qt::Edge edge, const QPointF &a, const QPointF &b, const QPointF &mid, const QPointF &n) {
        if (!allowed.testFlag(edge))
            return;
        const bool hot = hover.testFlag(edge);
        QPen guide(hot ? QColor(186, 68, 54, 215) : QColor(92, 74, 56, qRound(58 + 26 * pulse)),
                   hot ? 1.8 : 0.9, Qt::DashLine, Qt::RoundCap);
        guide.setDashPattern({4.0, 4.5});
        p.setPen(guide);
        p.drawLine(a, b);
        // Subtle 3-tick pencil grip in the center of the resizable edge.
        p.setPen(QPen(hot ? QColor(186, 68, 54, 235) : QColor(88, 70, 52, 130), hot ? 1.35 : 0.9,
                      Qt::SolidLine, Qt::RoundCap));
        const QPointF tangent(-n.y(), n.x());
        for (int i = -1; i <= 1; ++i) {
            const QPointF c = mid + tangent * (i * 4.5);
            p.drawLine(c - n * 2.0, c + n * 2.0);
        }
    };

    const qreal w = size.width();
    const qreal h = size.height();
    drawEdge(Qt::TopEdge, {w * 0.24, 3.0}, {w * 0.76, 3.0}, {w * 0.5, 3.5}, {0, 1});
    drawEdge(Qt::BottomEdge, {w * 0.24, h - 3.0}, {w * 0.76, h - 3.0}, {w * 0.5, h - 3.5}, {0, -1});
    drawEdge(Qt::LeftEdge, {3.0, h * 0.24}, {3.0, h * 0.76}, {3.5, h * 0.5}, {1, 0});
    drawEdge(Qt::RightEdge, {w - 3.0, h * 0.24}, {w - 3.0, h * 0.76}, {w - 3.5, h * 0.5}, {-1, 0});
}

void drawWestButtons(QPainter &p, const QSizeF &size, int stage,
                     std::optional<CornerAction> hoverAction, bool muted, bool backdropOn)
{
    const QColor faint(74, 59, 44, 198);
    const auto band = PaperWindow::cornerButton(size, CornerAction::Home)
        .united(PaperWindow::cornerButton(size, CornerAction::Quit))
        .adjusted(-3, -2, 3, 2);
    // Crisp opaque sketchbook pill so HUD stays 100% readable even above ceiling spikes.
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(54, 42, 30, 28));
    p.drawRoundedRect(band.translated(0, 1.5), 5, 5);
    p.setBrush(QColor(250, 244, 230, 242));
    p.setPen(QPen(QColor(96, 78, 58, 128), 0.9));
    p.drawRoundedRect(band, 5, 5);

    for (const auto action : PaperWindow::cornerActions) {
        const auto button = PaperWindow::cornerButton(size, action);
        const int number = static_cast<int>(action) - static_cast<int>(CornerAction::Stage1) + 1;
        const bool isCurrent = (action >= CornerAction::Stage1 && action <= CornerAction::Stage6
                                && number == stage);
        const bool isHot = (hoverAction && *hoverAction == action);
        if (isCurrent) {
            p.setPen(QPen(QColor(186, 68, 54, 150), 0.9));
            p.setBrush(QColor(217, 75, 67, 40));
            p.drawEllipse(button.adjusted(0.5, 2.5, -0.5, -2.5));
        } else if (isHot) {
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(148, 114, 76, 48));
            p.drawRoundedRect(button.adjusted(0.5, 1.5, -0.5, -1.5), 3, 3);
        }
        if (action == CornerAction::Backdrop) {
            drawBackdropGlyph(p, button, backdropOn, isHot ? Pencil::graphite : faint);
            continue;
        }
        if (action == CornerAction::Mute) {
            drawMuteGlyph(p, button.adjusted(1.0, 2, -1.0, -2), muted, isHot ? Pencil::graphite : faint, 11.5);
            continue;
        }
        auto mark = QString::number(number);
        if (action == CornerAction::Home)
            mark = PaperCopy::homeIcon.toString();
        else if (action == CornerAction::Reset)
            mark = PaperCopy::resetIcon.toString();
        else if (action == CornerAction::Quit)
            mark = PaperCopy::quitIcon.toString();
        const QColor ink = isCurrent ? QColor("#A6392E") : (isHot ? Pencil::graphite : faint);
        letter(p, mark, 11.8, button.adjusted(1.0, 2, -1.0, -2), ink, Qt::AlignCenter);
    }

}

void drawWestHeading(QPainter &p, const LevelData &level, const QRectF &heading)
{
    const QString caption = QStringLiteral("%1").arg(level.number, 2, 10, QLatin1Char('0'));
    const auto run = Handwriting::fitCached(caption, 12.5, heading, Qt::AlignLeft | Qt::AlignVCenter);
    const QRectF pill = run.inkBounds.adjusted(-7, -3.5, 6, 3.5).intersected(
        QRectF(4, 4, heading.right() + 2, 24));
    if (pill.width() > 8) {
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(54, 42, 30, 24));
        p.drawRoundedRect(pill.translated(0, 1.4), 4.5, 4.5);
        p.setBrush(QColor(250, 244, 230, 238));
        p.setPen(QPen(QColor(96, 78, 58, 118), 0.85));
        p.drawRoundedRect(pill, 4.5, 4.5);
        // Tiny terracotta bookmark bar on the left of the stage pill.
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(186, 68, 54, 190));
        p.drawRoundedRect(QRectF(pill.left() + 2.2, pill.top() + 3.2, 2.2, pill.height() - 6.4), 1, 1);
    }
    Handwriting::draw(p, run, QColor(68, 53, 39, 224));
}

void drawControls(QPainter &p, Sheet sheet, const QSizeF &size, const WorldSimulation &world,
                  Qt::Edges hover, std::optional<CornerAction> hoverAction, bool muted, bool backdropOn,
                  const QRegion &dirty, RenderCache *cache, qreal scale)
{
    if (sheet == Sheet::West) {
        const auto &level = world.level();
        const auto heading = SketchPainter::levelHeadingRect(size);
        if (!cache || Handwriting::Audit::recording()) {
            drawWestButtons(p, size, level.number, hoverAction, muted, backdropOn);
            drawWestHeading(p, level, heading);
        } else {
            // The right pill depends on its distance from the edge. The heading only depends
            // on the portion of the logical width that its text can actually occupy.
            constexpr int buttonWidth = PaperWindow::buttonCount * 12 + 8;
            const QPointF anchor(size.width() - buttonWidth, 0);
            const QRectF buttons(-5, 0, buttonWidth + 5, 32);
            if (needsInk(p, dirty, buttons.translated(anchor))) {
                const int variant = (muted ? 1 : 0) | (backdropOn ? 2 : 0);
                const int active = hoverAction ? int(*hoverAction) + 1 : 0;
                cache->sprite(p, anchor, buttons, {RenderLayer::Hud, quint64(level.number), sheet, buttons.size(), active, variant},
                              scale, [&](QPainter &target) {
                    drawWestButtons(target, QSizeF(buttonWidth, size.height()), level.number, hoverAction, muted, backdropOn);
                });
            }
            const QRectF title(0, 0, heading.right() + 9, 32);
            if (needsInk(p, dirty, title)) {
                cache->sprite(p, {}, title, {RenderLayer::Hud, quint64(level.number), sheet, heading.size(), 0, 4},
                              scale, [&](QPainter &target) { drawWestHeading(target, level, heading); });
            }
        }
    } else if (isLens(sheet)) {
        drawLensMark(p, size, world.time(), cache, scale);
    }

    if (!isLens(sheet))
        drawResizeGuides(p, size, world.level().paper(sheet).resizeEdges, hover, world.time());

    if (hover) {
        p.setPen(QPen(QColor(186, 68, 54, 210), 2.2));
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
}

// Coordinates within a sprite stay fixed as its world position and the crop move.
template<typename Draw>
void drawObject(QPainter &p, RenderCache *cache, const QRectF &visible, const QRegion &dirty,
                const QPointF &anchor, const QRectF &ink, const LayerKey &key, qreal scale, Draw draw)
{
    if (!cache) {
        p.save();
        p.translate(anchor);
        draw(p);
        p.restore();
    } else if (const QRectF placed = ink.translated(anchor);
               visible.adjusted(-8, -8, 8, 8).intersects(placed) && needsInk(p, dirty, placed)) {
        cache->sprite(p, anchor, ink, key, scale, draw);
    }
}

void drawSpikes(QPainter &p, Sheet sheet, const QRectF &content, const WorldSimulation &world,
                RenderCache *cache, qreal scale, const QRegion &dirty)
{
    const auto &page = world.level().page(sheet);
    const QPointF origin = world.paper(sheet).worldOrigin;
    const QRectF visible(QPointF(), content.size());
    for (const auto &spike : page.spikes) {
        const QRectF fullWorld = spike.rect.translated(origin);
        const auto clipped = visibleSpike(fullWorld, content);
        if (clipped.isEmpty())
            continue;
        const QRectF strip(QPointF(), fullWorld.size());
        drawObject(p, cache, visible, dirty, fullWorld.topLeft() - content.topLeft(), strip,
                   {RenderLayer::Spike, 0, Sheet::West, strip.size(), Pencil::boilFrame(world.time()), int(spike.ceiling)},
                   scale, [&](QPainter &target) { Pencil::spikes(target, strip, world.time(), spike.ceiling); });
    }
}

void drawTerrain(QPainter &p, Sheet sheet, const QRectF &content, const WorldSimulation &world,
                 RenderCache *cache, qreal scale, const QRegion &dirty)
{
    const auto &level = world.level();
    const auto &platforms = level.page(sheet).platforms;
    const QPointF offset = world.paper(sheet).worldOrigin - content.topLeft();
    quint32 seed = 213;
    if (cache && !platforms.isEmpty()) {
        QRectF bounds;
        for (const auto &platform : platforms)
            bounds = bounds.united(platform);
        bounds.adjust(-14, -14, 14, 14);
        const QRectF visible(QPointF(), content.size());
        drawObject(p, cache, visible, dirty, offset, bounds,
                   {RenderLayer::Outline, quint64(level.number), sheet, bounds.size(), Pencil::boilFrame(world.time()), 0},
                   scale, [&](QPainter &target) {
            int index = 0;
            for (const auto &platform : platforms) {
                const QRectF board(QPointF(), platform.size());
                const QRectF surface = board.adjusted(-1, -1, 1, 7);
                cache->sprite(target, platform.topLeft(), surface, {RenderLayer::Terrain, quint64(level.number),
                              sheet, board.size(), 0, index++}, 0,
                              [&](QPainter &raster) { Pencil::platformSurface(raster, board, seed, Pencil::graphite, true); });
                Pencil::platformOutline(target, platform, world.time(), seed, Pencil::graphite);
                seed += 53;
            }
        });
    } else {
        for (const auto &platform : platforms) {
            Pencil::platform(p, platform.translated(offset), world.time(), seed);
            seed += 53;
        }
    }
    drawSpikes(p, sheet, content, world, cache, scale, dirty);
}

void drawPageObjects(QPainter &p, Sheet sheet, const QRectF &content, const WorldSimulation &world,
                     const SketchVfx *vfx, RenderCache *cache, qreal scale, const QRegion &dirty)
{
    const auto &level = world.level();
    const auto &page = level.page(sheet);
    const QPointF offset = world.paper(sheet).worldOrigin - content.topLeft();
    const QRectF visible(QPointF(), content.size());
    const auto time = world.time();
    const int frame = Pencil::boilFrame(time);
    for (const auto &button : page.buttons) {
        const bool down = world.pressed(button.id);
        const qreal depth = vfx ? vfx->buttonDepth(button.id, down) : (down ? 1.0 : 0.0);
        const bool ceiling = button.rect.top() == 0;
        const QRectF pad(QPointF(), button.rect.size());
        const qreal margin = qMax(pad.width(), pad.height() * 2.2) + 5;
        const int pose = qRound(depth * 32);
        drawObject(p, cache, visible, dirty, button.rect.topLeft() + offset, pad.adjusted(-margin, -margin, margin, margin),
                   {RenderLayer::Button, 0, Sheet::West, pad.size(), frame, pose * 2 + int(ceiling)}, scale,
                   [&](QPainter &target) { Pencil::button(target, pad, time, cache ? pose / 32.0 : depth, ceiling); });
    }
    quint32 gateSeed = 681;
    for (const auto &gate : page.gates) {
        const QRectF barrier(QPointF(), gate.rect.size());
        const qreal open = vfx ? vfx->gateOpen(gate.buttonId, world.pressed(gate.buttonId))
                               : (world.pressed(gate.buttonId) ? 1.0 : 0.0);
        const int pose = qRound(open * 128);
        drawObject(p, cache, visible, dirty, gate.rect.topLeft() + offset, barrier.adjusted(-8, -8, 8, 8),
                   {RenderLayer::Gate, gateSeed, Sheet::West, barrier.size(), frame, pose}, scale,
                   [&](QPainter &target) { Pencil::gate(target, barrier, time, cache ? pose / 128.0 : open, gateSeed); });
        gateSeed += 37;
    }
    if (page.flag) {
        const QPointF anchor = *page.flag + offset;
        const QRectF ink(-13, -39, 44, 47);
        if (cache) {
            drawObject(p, cache, visible, dirty, anchor, QRectF(-12, -38, 24, 43),
                       {RenderLayer::Flag, 0, Sheet::West, {}, frame, 0}, scale,
                       [&](QPainter &target) { Pencil::flagPole(target, {}, time); });
            if (visible.intersects(ink.translated(anchor)) && needsInk(p, dirty, ink.translated(anchor)))
                Pencil::flagCloth(p, anchor, time);
        } else {
            Pencil::flag(p, anchor, time);
        }
    }
}

void drawTitleButton(QPainter &p, const QRectF &button, bool highlighted)
{
    if (highlighted) {
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(136, 103, 72, 24));
        p.drawRoundedRect(button.translated(0, 1.5), 3, 3);
        Pencil::platform(p, button, 0, 538, QColor(136, 103, 72, 92));
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(186, 68, 54, 215));
        p.drawRoundedRect(QRectF(button.left() + 3.5, button.top() + 5.5, 3.0, button.height() - 11.0), 1.5, 1.5);
        Pencil::stroke(p, {button.bottomLeft() + QPointF(12, -3.5), button.bottomRight() - QPointF(12, 4.5)},
                       0, 542, QColor(176, 61, 49, 210), false);
    } else {
        Pencil::stroke(p, {button.bottomLeft() + QPointF(0, -1), button.bottomRight()},
                       0, 277, QColor(98, 76, 52, 72), false);
    }
}

void drawTitleMuteButton(QPainter &p, const QRectF &rect, bool muted, bool hovered)
{
    p.save();
    p.setPen(QPen(hovered ? QColor(176, 61, 49, 185) : QColor(102, 82, 62, 118), hovered ? 1.2 : 0.9));
    p.setBrush(hovered ? QColor(246, 232, 206, 230) : QColor(250, 244, 230, 195));
    p.drawEllipse(rect);
    drawMuteGlyph(p, rect.adjusted(3, 3, -3, -3), muted, Pencil::graphite, 13.5);
    p.restore();
}

void drawTitleBackdropButton(QPainter &p, const QRectF &rect, bool active, bool hovered)
{
    p.save();
    p.setPen(QPen(active ? QColor(148, 76, 102, 205) : (hovered ? QColor(176, 61, 49, 185) : QColor(102, 82, 62, 118)),
                  (active || hovered) ? 1.2 : 0.9));
    p.setBrush(active ? QColor(246, 212, 223, 232) : (hovered ? QColor(246, 232, 206, 230) : QColor(250, 244, 230, 195)));
    p.drawEllipse(rect);
    drawBackdropGlyph(p, rect.adjusted(3.5, 2.5, -3.5, -2.5), active, Pencil::graphite);
    p.restore();
}

void drawTitleButtonIcon(QPainter &p, int index, const QPointF &center, bool highlighted)
{
    const QColor ink = highlighted ? QColor("#A6392E") : QColor(98, 78, 60, 178);
    p.save();
    p.translate(center);
    p.setPen(QPen(ink, 1.35, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    if (index == 0) {
        // Play triangle
        const QPolygonF tri{{-3.5, -5.0}, {5.0, 0.0}, {-3.5, 5.0}};
        p.setBrush(highlighted ? QColor(217, 75, 67, 130) : QColor(126, 98, 72, 48));
        p.drawPolygon(tri);
    } else if (index == 1) {
        // 2x2 mini chapter cards
        p.setBrush(highlighted ? QColor(217, 75, 67, 45) : Qt::NoBrush);
        p.drawRoundedRect(QRectF(-5.5, -4.8, 4.4, 3.8), 0.8, 0.8);
        p.drawRoundedRect(QRectF(1.0, -4.8, 4.4, 3.8), 0.8, 0.8);
        p.drawRoundedRect(QRectF(-5.5, 0.8, 4.4, 3.8), 0.8, 0.8);
        p.drawRoundedRect(QRectF(1.0, 0.8, 4.4, 3.8), 0.8, 0.8);
    } else {
        // Exit door & arrow
        p.setBrush(Qt::NoBrush);
        p.drawPolyline(QPolygonF{{0.5, -5.0}, {-4.8, -5.0}, {-4.8, 5.0}, {0.5, 5.0}});
        p.drawLine(QPointF(-1.5, 0.0), QPointF(5.2, 0.0));
        p.drawPolyline(QPolygonF{{2.4, -2.8}, {5.2, 0.0}, {2.4, 2.8}});
    }
    p.restore();
}

void drawDioramaBase(QPainter &p)
{
    p.save();
    p.translate(292, 65);
    const QRectF scene(0, 0, 251, 248);

    // Subtle card drop shadow on the sketchbook page.
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(68, 54, 40, 28));
    p.drawRect(scene.translated(2.5, 3.5));

    // Soft blush-white mini drafting-mat backdrop inside the diorama card!
    QLinearGradient wash(scene.topLeft(), scene.bottomRight());
    wash.setColorAt(0.0, QColor("#FDF4F6"));
    wash.setColorAt(1.0, QColor("#F3E2E8"));
    p.fillRect(scene, wash);

    p.save();
    p.setClipRect(scene, Qt::IntersectClip);
    p.setPen(QPen(QColor(196, 160, 174, 42), 0.65));
    for (qreal x = 24.0; x < scene.width(); x += 24.0)
        p.drawLine(QPointF(x, 0), QPointF(x, scene.height()));
    for (qreal y = 24.0; y < scene.height(); y += 24.0)
        p.drawLine(QPointF(0, y), QPointF(scene.width(), y));
    // Faint blueprint crosshairs.
    p.setPen(QPen(QColor(148, 114, 126, 76), 0.7, Qt::SolidLine, Qt::RoundCap));
    p.drawLine(QPointF(10, 20), QPointF(28, 20));
    p.drawLine(QPointF(19, 11), QPointF(19, 29));
    p.drawLine(QPointF(218, 224), QPointF(236, 224));
    p.drawLine(QPointF(227, 215), QPointF(227, 233));
    p.restore();

    Pencil::stroke(p, {{0, 0}, {251, 1}, {250, 248}, {-1, 247}, {0, 0}},
                   0, 567, QColor(83, 64, 46, 152));
    // Two tasteful translucent masking-tape strips pinned to the static cached diorama frame.
    Pencil::tape(p, QRectF(-10, -7, 36, 13), -26.0, 91u);
    Pencil::tape(p, QRectF(224, -7, 36, 13), 24.0, 147u);
    p.restore();
}

void drawDiorama(QPainter &p, qreal time, qreal pokeAge, int pokeCount)
{
    p.save();
    p.translate(292, 65);
    p.save();
    p.setClipRect(QRectF(1, 1, 249, 246), Qt::IntersectClip);

    // Lightweight sketchbook primitives (zero QPainterPathStroker work per 60 Hz frame).
    const auto miniPlatform = [&](const QRectF &r) {
        p.fillRect(r, QColor(186, 166, 140, 108));
        p.setPen(QPen(QColor(118, 92, 68, 92), 0.85, Qt::SolidLine, Qt::RoundCap));
        const qreal h = r.height();
        for (qreal d = -h + 5.0; d < r.width(); d += 10.5) {
            const qreal x0 = qMax(r.left(), r.left() + d);
            const qreal y0 = r.bottom() - (x0 - (r.left() + d));
            const qreal x1 = qMin(r.right(), r.left() + d + h);
            const qreal y1 = r.bottom() - (x1 - (r.left() + d));
            if (x1 > x0)
                p.drawLine(QPointF(x0, y0), QPointF(x1, y1));
        }
        p.setPen(QPen(QColor(92, 70, 50, 192), 1.25, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        p.drawRect(r);
    };
    const auto miniWindowFrame = [&](const QRectF &r, const QColor &ink) {
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(ink, 1.35, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawRect(r);
        QColor ghost = ink;
        ghost.setAlpha(68);
        p.setPen(QPen(ghost, 0.85, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawRect(r.adjusted(-0.5, 0.4, 0.4, -0.5));
    };

    // 5.2s dual-window choreography:
    // 0.00..0.24: Left mini-window bottom edge lifts hero up onto cliff
    // 0.24..0.46: Right sage mini-window glides left and snaps onto Left with mint seam!
    // 0.46..0.66: Hero hops joyfully across the glowing mint seam into Right window!
    // 0.66..0.88: Hero celebrates at the fluttering red flag with golden sparkles!
    // 0.88..1.00: Smooth reset glide back to start.
    const qreal loop = std::fmod(time, 5.2) / 5.2;
    const auto smooth = [](qreal t) {
        const qreal c = qBound(0.0, t, 1.0);
        return c * c * (3.0 - 2.0 * c);
    };

    qreal lift = 0.0;
    if (loop < 0.24)
        lift = smooth(loop / 0.20);
    else if (loop < 0.88)
        lift = 1.0;
    else
        lift = 1.0 - smooth((loop - 0.88) / 0.12);

    qreal join = 0.0;
    if (loop >= 0.24 && loop < 0.46)
        join = smooth((loop - 0.24) / 0.18);
    else if (loop >= 0.46 && loop < 0.88)
        join = 1.0;
    else if (loop >= 0.88)
        join = 1.0 - smooth((loop - 0.88) / 0.12);

    const bool stitched = join > 0.96;
    const qreal seamX = 126.0;

    // Left mini-window (West cream paper, bottom edge lifts from 208 -> 154)
    const qreal westBottom = 208.0 - 54.0 * lift;
    const QRectF westWin(16.0, 44.0, seamX - 16.0, westBottom - 44.0);
    // Right mini-window (East sage paper, slides from x=156 -> x=126)
    const qreal eastX = 156.0 - 30.0 * join;
    const QRectF eastWin(eastX, 44.0, 82.0, 164.0);

    // Draw miniature paper shadows.
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(84, 62, 70, 28));
    p.drawRect(westWin.translated(2.0, 3.0));
    p.drawRect(eastWin.translated(2.0, 3.0));

    // Draw West mini-sheet.
    p.save();
    p.setClipRect(westWin, Qt::IntersectClip);
    p.fillRect(westWin, QColor("#F6EFE0"));
    miniPlatform(QRectF(westWin.left(), 188.0, 56.0, 20.0));
    miniPlatform(QRectF(72.0, 140.0, 54.0, 68.0));
    p.restore();
    miniWindowFrame(westWin, QColor(82, 66, 50, 182));
    // Red dashed bottom-edge lift indicator right underneath West's rising edge.
    if (lift < 0.98) {
        const qreal cx = westWin.center().x();
        const qreal by = westWin.bottom();
        p.setPen(QPen(QColor(186, 68, 54, 195), 1.45, Qt::DashLine, Qt::RoundCap));
        p.drawLine(QPointF(westWin.left() + 14, by + 0.5), QPointF(westWin.right() - 14, by + 0.5));
        p.setPen(QPen(QColor(186, 68, 54, 215), 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawLine(QPointF(cx, by + 16.0), QPointF(cx, by + 5.0));
        const QPolygonF up{{cx - 4.5, by + 10.0}, {cx, by + 4.5}, {cx + 4.5, by + 10.0}};
        p.drawPolyline(up);
    }

    // Draw East mini-sheet (pale sage green, contains matching ledge + fluttering flag!).
    p.save();
    p.setClipRect(eastWin, Qt::IntersectClip);
    p.fillRect(eastWin, QColor("#EDF4EC"));
    miniPlatform(QRectF(eastWin.left(), 140.0, eastWin.width(), 20.0));
    {
        const QPointF pole(eastWin.left() + 58.0, 140.0);
        const qreal wave = qSin(time * 5.2) * 2.2;
        p.setPen(QPen(QColor(72, 56, 42, 220), 1.5, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(pole, pole + QPointF(0, -28.0));
        QPainterPath pennant(pole + QPointF(0.6, -27.5));
        pennant.quadTo(pole.x() + 10.0, pole.y() - 29.5 + wave, pole.x() + 20.0, pole.y() - 25.5 - wave * 0.5);
        pennant.lineTo(pole.x() + 15.5, pole.y() - 20.5);
        pennant.quadTo(pole.x() + 10.0, pole.y() - 16.0 + wave, pole.x() + 0.6, pole.y() - 15.5);
        pennant.closeSubpath();
        p.setBrush(QColor(214, 72, 62, 224));
        p.setPen(QPen(QColor(148, 46, 38, 215), 1.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPath(pennant);
    }
    p.restore();
    miniWindowFrame(eastWin, QColor(72, 86, 74, 182));

    // Glowing mint seam (preview dashed when approaching, bright stitched seam when snapped!).
    if (join > 0.25) {
        const qreal glowAlpha = stitched ? 1.0 : (join - 0.25) / 0.75 * 0.65;
        QLinearGradient wash(QPointF(seamX - 10, 0), QPointF(seamX + 10, 0));
        wash.setColorAt(0.0, QColor(47, 158, 143, 0));
        wash.setColorAt(0.5, QColor(47, 158, 143, qRound(145 * glowAlpha)));
        wash.setColorAt(1.0, QColor(47, 158, 143, 0));
        p.fillRect(QRectF(seamX - 10, 46, 20, westBottom - 48), wash);
        QPen seamPen(QColor(47, 158, 143, qRound(225 * glowAlpha)), stitched ? 2.0 : 1.3,
                     stitched ? Qt::SolidLine : Qt::DashLine, Qt::RoundCap);
        p.setPen(seamPen);
        p.drawLine(QPointF(seamX, 46), QPointF(seamX, westBottom - 2));
        if (stitched && loop >= 0.42 && loop < 0.56) {
            const qreal sp = (loop - 0.42) / 0.14;
            for (int k = 0; k < 3; ++k) {
                const QPointF pt(seamX + (k - 1) * 7.0 * sp, 84.0 + k * 24.0);
                const qreal r = 4.2 * (1.0 - sp);
                p.setPen(QPen(QColor(47, 158, 143, qRound(220 * (1.0 - sp))), 1.25, Qt::SolidLine, Qt::RoundCap));
                p.drawLine(pt + QPointF(-r, 0), pt + QPointF(r, 0));
                p.drawLine(pt + QPointF(0, -r), pt + QPointF(0, r));
            }
        }
    }

    // Hero choreography across the two mini-windows!
    qreal hx = 44.0;
    qreal hy = qMin(188.0, westBottom) - 16.0;
    int facing = 1;
    qreal motionX = 16.0;
    bool onGround = true;
    HeroMood mood = HeroMood::Idle;

    if (loop < 0.24) {
        hx = 44.0;
        hy = qMin(188.0, westBottom) - 16.0;
        mood = lift > 0.15 ? HeroMood::Jump : HeroMood::Idle;
    } else if (loop < 0.44) {
        const qreal u = (loop - 0.24) / 0.20;
        hx = 44.0 + (98.0 - 44.0) * u;
        hy = (154.0 - 16.0) * (1.0 - u) + (140.0 - 16.0) * u - qSin(u * M_PI) * 24.0;
        onGround = false;
        motionX = 130.0;
        mood = u < 0.5 ? HeroMood::Jump : HeroMood::Fall;
    } else if (loop < 0.66) {
        const qreal u = (loop - 0.44) / 0.22;
        hx = 98.0 + (164.0 - 98.0) * u;
        hy = (140.0 - 16.0) - qSin(u * M_PI) * 28.0;
        onGround = false;
        motionX = 140.0;
        mood = u < 0.5 ? HeroMood::Jump : HeroMood::Fall;
    } else if (loop < 0.88) {
        hx = 164.0;
        hy = 140.0 - 16.0;
        motionX = 0.0;
        mood = HeroMood::Celebrate;
        for (int s = 0; s < 4; ++s) {
            const qreal phase = std::fmod((loop - 0.66) * 4.5 + s * 0.27, 1.0);
            const qreal a = s * 1.45 - 0.9;
            const QPointF sp(184.0 + std::cos(a) * (11.0 + phase * 20.0),
                             118.0 + std::sin(a) * (9.0 + phase * 16.0));
            const qreal r = 3.8 * (1.0 - phase);
            p.setPen(QPen(QColor(232, 168, 56, qRound(210 * (1.0 - phase))), 1.2, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(sp + QPointF(-r, 0), sp + QPointF(r, 0));
            p.drawLine(sp + QPointF(0, -r), sp + QPointF(0, r));
        }
    } else {
        const qreal u = (loop - 0.88) / 0.12;
        hx = 164.0 + (44.0 - 164.0) * u;
        hy = (140.0 - 16.0) * (1.0 - u) + (188.0 - 16.0) * u - qSin(u * M_PI) * 24.0;
        facing = -1;
        onGround = false;
        motionX = -150.0;
        mood = HeroMood::Jump;
    }

    // Interactive poke Easter Egg bounce + sparkle burst!
    if (pokeAge >= 0.0 && pokeAge < 0.68) {
        const qreal pu = pokeAge / 0.68;
        hy -= qSin(pu * M_PI) * 26.0;
        mood = HeroMood::Celebrate;
        onGround = false;
        const std::array<QColor, 3> colors{Pencil::amber, Pencil::red, Pencil::mint};
        for (int s = 0; s < 7; ++s) {
            const qreal a = s * (2.0 * M_PI / 7.0) + pokeCount * 0.65;
            const qreal dist = 12.0 + pu * 34.0;
            const QPointF sp(hx + std::cos(a) * dist, hy + std::sin(a) * dist * 0.85);
            const qreal r = 4.6 * (1.0 - pu);
            QColor c = colors[s % 3];
            c.setAlpha(qRound(235 * (1.0 - pu)));
            p.setPen(QPen(c, 1.35, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(sp + QPointF(-r, 0), sp + QPointF(r, 0));
            p.drawLine(sp + QPointF(0, -r), sp + QPointF(0, r));
        }
    }

    p.translate(hx, hy);
    p.scale(1.22, 1.22);
    drawFoldedPlayer(p, time, facing, motionX, onGround, mood, time * 14.0);
    p.restore();
    p.restore();
}

void drawTitleLettering(QPainter &p)
{
    // Subtle architect's sketchbook spine shadow, crease & binding stitch along the left edge.
    QLinearGradient spine(0, 0, 22, 0);
    spine.setColorAt(0.0, QColor(96, 76, 56, 34));
    spine.setColorAt(0.75, QColor(96, 76, 56, 10));
    spine.setColorAt(1.0, QColor(96, 76, 56, 0));
    p.fillRect(QRectF(0, 0, 22, 380), spine);
    p.setPen(QPen(QColor(112, 88, 66, 72), 0.85, Qt::DashLine));
    p.drawLine(QPointF(16, 14), QPointF(16, 366));
    p.setPen(QPen(QColor(112, 88, 66, 95), 0.8));
    p.setBrush(QColor(238, 228, 212, 165));
    for (const qreal hy : {88.0, 190.0, 292.0})
        p.drawEllipse(QPointF(8.5, hy), 3.0, 3.0);

    // Warm sunlit watercolor highlight wash behind the tilted title frame.
    const QPolygonF titleBox{{29, 142}, {24, 65}, {258, 58}, {266, 145}, {29, 153}};
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(246, 218, 174, 46));
    p.drawPolygon(titleBox);

    const QColor draft(130, 103, 74, 94);
    p.setPen(QPen(draft, 0.7, Qt::DashLine));
    p.drawLine(QPointF(31, 101), QPointF(262, 93));
    p.drawLine(QPointF(31, 148), QPointF(264, 141));
    p.setPen(QPen(QColor(167, 60, 48, 170), 1.1, Qt::DashLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    p.drawPolyline(titleBox);
    QTransform tilt;
    tilt.translate(32, 130);
    tilt.rotate(-2.5);
    tilt.translate(-32, -130);
    Handwriting::draw(p, Handwriting::fit(PaperCopy::coverFirst, 26, QRectF(38, 72, 214, 29),
                                          Qt::AlignLeft, tilt), QColor("#564133"));
    Handwriting::draw(p, Handwriting::fit(PaperCopy::coverSecond, 51, QRectF(49, 101, 200, 42),
                                          Qt::AlignLeft, tilt), QColor("#42342B"));
}

void drawTitleToggles(QPainter &p, const TitleWindow &title, const QRegion &dirty)
{
    if (needsInk(p, dirty, title.logicalBackdropButtonRect().united(title.logicalMuteButtonRect()).adjusted(-3, -3, 3, 4))) {
        drawTitleBackdropButton(p, title.logicalBackdropButtonRect(), title.isBackdropEnabled(), title.backdropHovered());
        drawTitleMuteButton(p, title.logicalMuteButtonRect(), title.isMuted(), title.muteHovered());
    }
}

void drawTitleHome(QPainter &p, const TitleWindow &title, qreal time, const QRegion &dirty)
{
    for (int i = 0; i < title.buttonCount(); ++i) {
        const auto button = title.logicalButtonRect(i);
        if (!needsInk(p, dirty, button.adjusted(-13, -13, 18, 13)))
            continue;
        const bool hot = title.highlightedButton() == i;
        const QRectF visual = hot ? button.translated(4.0, 0.0) : button;
        drawTitleButton(p, visual, hot);
        drawTitleButtonIcon(p, i, QPointF(visual.left() + 20.0, visual.center().y()), hot);
        letter(p, title.buttonText(i), 20, visual.adjusted(32, 4, -12, -6), Pencil::graphite);
    }

    // Bottom-left completion progress pill on the cover page.
    const QRectF stamp(38, 334, 72, 24);
    if (needsInk(p, dirty, stamp.adjusted(-4, -4, 4, 4))) {
        const bool allDone = title.finishedCount() == title.levels().stages.size() && title.finishedCount() > 0;
        p.save();
        p.setPen(QPen(allDone ? QColor(174, 68, 57, 175) : QColor(122, 98, 76, 118), 0.9, Qt::DashLine));
        p.setBrush(allDone ? QColor(217, 75, 67, 22) : QColor(250, 244, 230, 175));
        p.drawRoundedRect(stamp, 4.5, 4.5);
        p.restore();
        const QString progress = QStringLiteral("%1/%2")
            .arg(title.finishedCount()).arg(title.levels().stages.size());
        letter(p, progress, 13.5, stamp.adjusted(6, 2, -6, -2),
               allDone ? QColor("#AE4439") : QColor("#7B604B"), Qt::AlignCenter);
    }

    if (needsInk(p, dirty, QRectF(273, 42, 294, 283)))
        drawDiorama(p, time, title.pokeAge(), title.pokeCount());
    drawTitleToggles(p, title, dirty);
}

void drawLasers(QPainter &p, Sheet sheet, const QRectF &content, const WorldSimulation &world)
{
    p.save();
    const QPointF view = content.topLeft();
    const QPointF offset = world.paper(sheet).worldOrigin - view;
    const auto &page = world.level().page(sheet);
    for (const auto &beam : world.laserSegments()) {
        if (beam.sheet != sheet)
            continue;
        const QPointF start = beam.start - view;
        const QPointF end = beam.end - view;
        const QColor ink = beam.lethal ? Pencil::red : Pencil::amber;
        const QColor glow = beam.lethal ? QColor(182, 20, 54, 45) : QColor(238, 158, 30, 58);
        p.setPen(QPen(glow, 8, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(start, end);
        p.setPen(QPen(ink, 2, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(start, end);
        QPen dash(QColor(255, 249, 211, 220), 0.9, Qt::SolidLine, Qt::RoundCap);
        dash.setDashPattern({5, 11});
        dash.setDashOffset(-std::fmod(world.time() * 38, 16.0));
        p.setPen(dash);
        p.drawLine(start, end);
        if (beam.hitReceiver || content.adjusted(1, 1, -1, -1).contains(beam.end)) {
            p.setPen(QPen(beam.hitReceiver ? Pencil::mint : ink, 1.1, Qt::SolidLine, Qt::RoundCap));
            for (const QPointF ray : {QPointF(5, -2), QPointF(-3, -5), QPointF(-5, 2), QPointF(2, 4)})
                p.drawLine(end + ray * 0.3, end + ray);
        }
    }
    for (const auto &emitter : page.lasers) {
        if (visibleSpike(emitter.nozzle().translated(offset), QRectF(QPointF(), content.size())).isEmpty())
            continue;
        const QPointF center = emitter.pos + offset;
        const QPointF forward = emitter.dir;
        const QPointF side(-forward.y(), forward.x());
        p.setPen(QPen(Pencil::graphite, 1.1, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(QColor("#C4A77A"));
        p.drawPolygon(QPolygonF{center - forward * 4 - side * 5, center + forward * 2 - side * 4,
                                center + forward * 5 - side * 2, center + forward * 5 + side * 2,
                                center + forward * 2 + side * 4, center - forward * 4 + side * 5});
        p.drawLine(center - forward * 2 - side * 3, center - forward * 2 + side * 3);
        p.setPen(Qt::NoPen);
        p.setBrush(emitter.lethal ? Pencil::red : Pencil::amber);
        p.drawEllipse(center + forward * 2, 2.2, 2.2);
    }
    for (const auto &receiver : page.receivers) {
        const QRectF rect = receiver.rect.translated(offset);
        if (visibleSpike(rect, QRectF(QPointF(), content.size())).isEmpty())
            continue;
        const QPointF center = rect.center();
        const bool powered = world.pressed(receiver.id);
        if (powered) {
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(92, 207, 174, 72));
            p.drawEllipse(center, rect.width() / 2 + 5, rect.height() / 2 + 5);
            p.setPen(QPen(Pencil::mint, 1.2, Qt::SolidLine, Qt::RoundCap));
            for (const QPointF ray : {QPointF(-1, -1), QPointF(1, -1), QPointF(-1, 1), QPointF(1, 1)}) {
                const QPointF tick(ray.x() * rect.width() / 2, ray.y() * rect.height() / 2);
                p.drawLine(center + tick + ray, center + tick + ray * 4);
            }
        }
        p.setPen(QPen(powered ? Pencil::mint.darker(135) : Pencil::graphite, 1.2, Qt::SolidLine,
                      Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(powered ? QColor("#F8DE8C") : QColor("#D4CABB"));
        p.drawPolygon(QPolygonF{QPointF(center.x(), rect.top()), QPointF(rect.right(), center.y() - 1),
                                QPointF(center.x() + 1, rect.bottom()), QPointF(rect.left(), center.y())});
        p.setPen(Qt::NoPen);
        p.setBrush(powered ? Pencil::mint.darker(115) : QColor(112, 92, 74, 150));
        p.drawEllipse(center, 2.3, 2.3);
    }
    p.restore();
}

void drawStageThumbnail(QPainter &p, const QRectF &frame, const LevelData &level, const LevelLayout &layout)
{
    p.save();
    p.setPen(QPen(QColor(102, 84, 64, 135), 0.85));
    p.setBrush(QColor(232, 235, 228, 220));
    p.drawRoundedRect(frame, 3, 3);
    p.setClipRect(frame.adjusted(1.5, 1.5, -1.5, -1.5), Qt::IntersectClip);

    QRectF bounds;
    for (Sheet s : sheets) {
        const auto &st = layout[sheetIndex(s)];
        if (!st.cropRect.isEmpty())
            bounds = bounds.united(st.worldRect());
    }
    if (bounds.isEmpty()) {
        p.restore();
        return;
    }
    const QRectF inner = frame.adjusted(4, 4, -4, -4);
    const qreal scale = qMin(inner.width() / bounds.width(), inner.height() / bounds.height());
    const QPointF offset = inner.center() - bounds.center() * scale;
    WorldSimulation preview;
    preview.start(level, layout);

    const auto mapRect = [&](const QRectF &r) {
        return QRectF(r.x() * scale + offset.x(), r.y() * scale + offset.y(),
                      qMax(1.0, r.width() * scale), qMax(1.0, r.height() * scale));
    };

    for (Sheet s : sheets) {
        const auto &st = layout[sheetIndex(s)];
        if (st.cropRect.isEmpty())
            continue;
        const QRectF wr = mapRect(st.worldRect());
        if (isLens(s)) {
            p.setPen(QPen(Pencil::amber.darker(140), 0.8));
            p.setBrush(QColor(246, 197, 90, 120));
            p.drawRect(wr);
            continue;
        }
        static const std::array fills{QColor("#F6EFE0"), QColor("#EDF4EC"), QColor("#F5EDE4"), QColor("#E8F2EF")};
        p.setPen(QPen(QColor(84, 68, 52, 165), 0.75));
        p.setBrush(fills[sheetIndex(s)]);
        p.drawRect(wr);

        const auto &page = level.page(s);
        const QPointF o = st.worldOrigin;
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(64, 52, 40, 195));
        for (const auto &plat : page.platforms)
            p.drawRect(mapRect(plat.translated(o)).intersected(wr));
        p.setBrush(Pencil::red);
        for (const auto &sp : page.spikes)
            p.drawRect(mapRect(sp.rect.translated(o)).intersected(wr));
        p.setBrush(QColor("#92644F"));
        for (const auto &g : page.gates)
            p.drawRect(mapRect(g.rect.translated(o)).intersected(wr));
        p.setBrush(QColor("#D8A660"));
        for (const auto &cr : page.crates)
            p.drawRect(mapRect(QRectF(cr + o, QSizeF(crateSize, crateSize))).intersected(wr));
        for (const auto &beam : preview.laserSegments()) {
            if (beam.sheet == s) {
                p.setPen(QPen(beam.lethal ? Pencil::red : Pencil::amber, 1.0, Qt::SolidLine, Qt::RoundCap));
                p.drawLine(beam.start * scale + offset, beam.end * scale + offset);
            }
        }
        if (page.flag) {
            const QPointF fp((*page.flag + o).x() * scale + offset.x(),
                             (*page.flag + o).y() * scale + offset.y());
            p.setPen(QPen(Pencil::red, 1.1));
            p.drawLine(fp, fp + QPointF(0, -4.5));
            p.setBrush(Pencil::red);
            p.drawRect(QRectF(fp.x(), fp.y() - 4.5, 3.2, 2.2));
        }
    }
    p.restore();
}

void drawChapters(QPainter &p, const TitleWindow &title, bool cached, const QRegion &dirty)
{
    if (needsInk(p, dirty, QRectF(32, 30, 518, 51))) {
        letter(p, PaperCopy::chapterHeading, 29, QRectF(42, 32, 220, 34), QColor("#47372C"));
        const QString progress = QStringLiteral("%1/%2").arg(title.finishedCount()).arg(title.levels().stages.size());
        letter(p, progress, 15.5, QRectF(432, 39, 66, 22), QColor("#8A4E40"), Qt::AlignRight | Qt::AlignVCenter);
    }
    drawTitleToggles(p, title, dirty);
    if (needsInk(p, dirty, QRectF(30, 69, 520, 12)))
        Pencil::stroke(p, {{42, 74}, {178, 73}, {322, 74}, {538, 73.5}},
                       0, 747, QColor(159, 61, 50, 168), false);

    const int back = title.buttonCount() - 1;
    for (int i = 0; i < title.buttonCount(); ++i) {
        const QRectF button = title.logicalButtonRect(i);
        const int margin = i == back ? 13 : 4;
        if (!needsInk(p, dirty, button.adjusted(-margin, -margin, margin, margin)))
            continue;
        const bool highlighted = title.highlightedButton() == i;
        if (i == back) {
            drawTitleButton(p, button, highlighted);
            letter(p, title.buttonText(i), 16, button.adjusted(14, 3, -12, -5), QColor("#664C3B"));
            continue;
        }

        p.save();
        if (highlighted) {
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(88, 68, 48, 28));
            p.drawRoundedRect(button.translated(0, 2), 4, 4);
            p.setBrush(QColor(252, 246, 232, 240));
            p.setPen(QPen(QColor(176, 61, 49, 195), 1.3));
            p.drawRoundedRect(button, 4, 4);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(186, 68, 54, 210));
            p.drawRoundedRect(QRectF(button.left() + 2.5, button.top() + 5, 2.8, button.height() - 10), 1.4, 1.4);
        } else {
            p.setBrush(QColor(252, 248, 238, 162));
            p.setPen(QPen(QColor(112, 92, 70, 96), 0.9));
            p.drawRoundedRect(button, 4, 4);
        }
        p.restore();

        const auto drawThumbnail = [&](QPainter &target) {
            drawStageThumbnail(target, QRectF(button.left() + 10, button.top() + 8, 76, 42),
                               title.levels().stages[i], title.thumbnailLayout(i));
        };
        if (cached) {
            // Keep the pencil commands shared by both card states so translucent ink
            // blends against the current highlight with the original raster rounding.
            auto &ink = title.thumbnailInk(i);
            if (ink.isNull()) {
                QPainter record(&ink);
                record.setRenderHint(QPainter::Antialiasing);
                drawThumbnail(record);
            }
            p.save();
            ink.play(&p);
            p.restore();
        } else {
            drawThumbnail(p);
        }

        const QString stageNum = QStringLiteral("%1").arg(i + 1, 2, 10, QLatin1Char('0'));
        letter(p, stageNum, 24.0,
               QRectF(button.left() + 98, button.top() + 12, 86, 30), Pencil::graphite,
               Qt::AlignLeft | Qt::AlignVCenter);
        p.save();
        p.setPen(QPen(highlighted ? QColor(186, 68, 54, 150) : QColor(122, 98, 76, 86), 1.0, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(button.left() + 98, button.bottom() - 12),
                   QPointF(button.left() + 144, button.bottom() - 12));
        p.restore();
        if (title.chapterFinished(i)) {
            const QRectF stamp(button.right() - 32, button.center().y() - 12, 24, 24);
            p.save();
            p.setPen(QPen(QColor(174, 68, 57, 175), 1.15, Qt::DashLine));
            p.setBrush(QColor(217, 75, 67, 24));
            p.drawEllipse(stamp);
            p.restore();
            letter(p, PaperCopy::complete, 15.0, stamp.adjusted(2, 2, -2, -2), QColor("#AE4439"), Qt::AlignCenter);
        }
    }
}

void drawDesktop(QPainter &p, const QSize &size)
{
    SketchPainter::paintDeskMat(p, QRect(QPoint(), size), false);
}

void drawPaperShadow(QPainter &p, const QSizeF &size)
{
    p.setBrush(Qt::NoBrush);
    for (int i = 8; i >= 2; i -= 2) {
        p.setPen(QPen(QColor(112, 68, 84, 9), i * 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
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
        PaperCopy::quitIcon, PaperCopy::resetIcon, PaperCopy::muteIcon, PaperCopy::sealText
    };
    for (const auto text : copy)
        if (!Handwriting::isSupported(text))
            return false;
    return Handwriting::isSupported(Handwriting::repertoire());
}

QRectF SketchPainter::levelHeadingRect(const QSizeF &paperSize)
{
    const qreal buttonLeft = PaperWindow::cornerButton(paperSize, CornerAction::Home).left();
    return QRectF(12, 7, qBound(0.0, buttonLeft - 22, 128.0), 18);
}

namespace {
QRegion outlineDamage(const QTransform &transform, const QRectF &bounds, qreal margin, qreal end)
{
    const auto pixels = [&](const QRectF &r) {
        return transform.mapRect(r).toAlignedRect().adjusted(-1, -1, 1, 1);
    };
    const auto h = bounds.adjusted(-end, -margin, end, margin);
    const auto v = bounds.adjusted(-margin, -end, margin, end);
    return QRegion(pixels(QRectF(h.left(), h.top(), h.width(), 2 * margin)))
         | pixels(QRectF(h.left(), h.bottom() - 2 * margin, h.width(), 2 * margin))
         | pixels(QRectF(v.left(), v.top(), 2 * margin, v.height()))
         | pixels(QRectF(v.right() - 2 * margin, v.top(), 2 * margin, v.height()));
}

QRegion terrainInkDamage(const QTransform &transform, Sheet sheet, const QRectF &content,
                         const WorldSimulation &world)
{
    QRegion dirty;
    const auto add = [&](const QRectF &r) {
        dirty += transform.mapRect(r).toAlignedRect().adjusted(-1, -1, 1, 1);
    };
    dirty += outlineDamage(transform, QRectF(QPointF(), content.size()), 5, 3);
    const auto &page = world.level().page(sheet);
    const QPointF origin = world.paper(sheet).worldOrigin;
    for (const auto &platform : page.platforms)
        dirty += outlineDamage(transform, platform.translated(origin - content.topLeft()), 14, 14);
    for (const auto &spike : page.spikes) {
        const auto clipped = visibleSpike(spike.rect.translated(origin), content);
        if (!clipped.isEmpty())
            add(clipped.translated(-content.topLeft()).adjusted(-2, -2, 2, 2));
    }
    return dirty;
}
}

QRegion SketchPainter::animatedPaper(const QTransform &toWidget, Sheet sheet, const QRectF &content,
                                     const WorldSimulation &world, const SketchVfx &vfx, PaperPaintState &previous)
{
    const QRectF local(QPointF(), content.size());
    const auto origin = content.topLeft();
    PaperPaintState current;
    QRegion damage;
    const auto widgetBounds = [&](const QRectF &bounds) {
        return toWidget.mapRect(bounds).toAlignedRect().adjusted(-1, -1, 1, 1);
    };
    const auto addDamage = [&](QRegion &region, const QRectF &bounds) {
        if (!bounds.isEmpty())
            region += widgetBounds(bounds);
    };
    const auto add = [&](const QRectF &bounds) { addDamage(current.movingInk, bounds); };
    const auto finish = [&] {
        QRegion dirty = damage | current.movingInk | previous.movingInk | current.laserInk | previous.laserInk;
        // Keep an overlapping object's full antialiased strokes inside the repaint clip.
        QRegion expanded = dirty;
        do {
            dirty = expanded;
            for (const auto &item : current.items) {
                const QRect bounds = widgetBounds(item.bounds);
                if (!item.bounds.isEmpty() && expanded.intersects(bounds))
                    expanded += bounds;
            }
        } while (expanded != dirty);
        previous = std::move(current);
        return dirty;
    };
    const auto around = [&](const QRectF &bounds, qreal margin) {
        add(bounds.adjusted(-margin, -margin, margin, margin));
    };
    const auto border = [&](const QRectF &bounds, qreal margin, Qt::Edges edges) {
        const auto r = bounds.adjusted(-margin, -margin, margin, margin);
        if (edges.testFlag(Qt::TopEdge))
            add(QRectF(r.left(), r.top(), r.width(), 2 * margin));
        if (edges.testFlag(Qt::BottomEdge))
            add(QRectF(r.left(), r.bottom() - 2 * margin, r.width(), 2 * margin));
        if (edges.testFlag(Qt::LeftEdge))
            add(QRectF(r.left(), r.top(), 2 * margin, r.height()));
        if (edges.testFlag(Qt::RightEdge))
            add(QRectF(r.right() - 2 * margin, r.top(), 2 * margin, r.height()));
    };
    constexpr auto allEdges = Qt::TopEdge | Qt::BottomEdge | Qt::LeftEdge | Qt::RightEdge;
    current.inkPhase = Pencil::boilFrame(world.time());
    const bool inkChanged = previous.inkPhase != current.inkPhase;

    if (isLens(sheet)) {
        // Keep diagonal gradient sampling continuous across one translucent native surface.
        add(local);
        return finish();
    }

    if (!vfx.shakeOffset().isNull() || vfx.pageTurnProgress() > 0.01) {
        add(local);
        return finish();
    }

    const auto &page = world.level().page(sheet);
    const QPointF offset = world.paper(sheet).worldOrigin - origin;
    for (const auto &beam : world.laserSegments()) {
        if (beam.sheet == sheet) {
            const QRectF line = QRectF(beam.start - origin, beam.end - origin).normalized();
            addDamage(current.laserInk, line.adjusted(-8, -8, 8, 8));
        }
    }
    for (const auto &emitter : page.lasers)
        addDamage(current.laserInk, emitter.nozzle().translated(offset).adjusted(-3, -3, 3, 3));
    for (const auto &receiver : page.receivers)
        addDamage(current.laserInk, receiver.rect.translated(offset).adjusted(-8, -8, 8, 8));
    if (inkChanged)
        damage += terrainInkDamage(toWidget, sheet, content, world);
    const auto item = [&](const QRectF &bounds, qreal pose, bool grounded = false) {
        const auto index = current.items.size();
        current.items.append({bounds, pose, grounded});
        if (inkChanged || index >= previous.items.size() || !(current.items[index] == previous.items[index])) {
            addDamage(damage, bounds);
            if (index < previous.items.size())
                addDamage(damage, previous.items[index].bounds);
        }
    };
    for (const auto &button : page.buttons) {
        const auto r = button.rect.translated(offset);
        const auto margin = qMax(r.width(), r.height() * 2.2) + 5;
        item(r.adjusted(-margin, -margin, margin, margin), vfx.buttonDepth(button.id, world.pressed(button.id)));
    }
    for (const auto &gate : page.gates)
        item(gate.rect.translated(offset).adjusted(-16, -16, 16, 16),
             vfx.gateOpen(gate.buttonId, world.pressed(gate.buttonId)));
    if (page.flag)
        add(QRectF(*page.flag + offset - QPointF(13, 39), QSizeF(44, 47)));
    if (world.occupies(world.player(), sheet))
        around(world.player().body.translated(-origin), 24);
    for (qsizetype i = 0; i < world.crateCount(); ++i) {
        const auto &crate = world.crate(i);
        const auto bounds = world.occupies(crate, sheet) ? crate.body.translated(-origin).adjusted(-10, -10, 10, 10) : QRectF();
        item(bounds, crate.gravityDir, crate.onGround);
    }
    for (qsizetype i = current.items.size(); i < previous.items.size(); ++i)
        addDamage(damage, previous.items[i].bounds);
    const auto seamBounds = [&](const OpenSeam &seam) {
        if (!seam.involves(sheet))
            return;
        const bool far = seam.first == sheet;
        const qreal edge = far ? (seam.vertical ? local.height() : local.width()) : 0;
        const qreal start = seam.start - (seam.vertical ? origin.x() : origin.y());
        const qreal length = seam.end - seam.start;
        add(seam.vertical ? QRectF(start - 4, edge - 26, length + 8, 52)
                          : QRectF(edge - 26, start - 4, 52, length + 8));
    };
    for (const auto &seam : world.seams())
        seamBounds(seam);
    for (const auto &near : vfx.nearSeams())
        seamBounds(near.seam);
    for (const auto &particle : vfx.particles()) {
        const qreal radius = qMax(particle.size, particle.endSize) + 4;
        add(QRectF(particle.pos - origin - QPointF(radius, radius), QSizeF(2 * radius, 2 * radius)));
    }
    border(local, 5, world.level().paper(sheet).resizeEdges);
    if (vfx.resetFlash() > 0.01)
        border(local, 6, allEdges);
    if (sheet == Sheet::West && vfx.bannerAlpha() > 0.01)
        add(QRectF(local.width() / 2 - 96, 16, 192, 52));
    if (world.level().number == 1 && vfx.hasActiveTutorial()) {
        if (sheet == Sheet::West) {
            if (vfx.tutorialAlpha(0) > 0.01)
                add(QRectF(offset.x() + 8, offset.y() + 104, 144, 72));
            if (vfx.tutorialAlpha(1) > 0.01)
                add(QRectF(192, local.height() - 72, 120, 72));
            if (vfx.tutorialAlpha(2) > 0.01)
                add(QRectF(local.width() - 116, offset.y() + 48, 116, 92));
            if (vfx.tutorialAlpha(3) > 0.01)
                add(QRectF(local.width() - 48, offset.y() + 136, 48, 34));
        } else if (sheet == Sheet::East && vfx.tutorialAlpha(3) > 0.01) {
            add(QRectF(0, offset.y() + 114, 134, 62));
        }
    }
    return finish();
}

void SketchPainter::paint(QPainter &p, Sheet sheet, const QRectF &content,
                          const WorldSimulation &world, Qt::Edges hover,
                          const SketchVfx *vfx, std::optional<CornerAction> hoverAction,
                          bool muted, bool backdropOn, RenderCache *cache, qreal rasterScale, const QRegion &dirty,
                          bool isolatedLens)
{
    p.save();
    const QRectF local(QPointF(), content.size());
    p.setClipRect(local, Qt::IntersectClip);
    p.setRenderHint(QPainter::Antialiasing);

    const QRectF crop = world.paper(sheet).cropRect;
    const QPointF shake = vfx ? vfx->shakeOffset() : QPointF();
    const bool profile = cache && cache->profile;
    QElapsedTimer work;
    if (profile)
        work.start();
    p.save();
    if (cache && !isLens(sheet)) {
        cache->grain(p, sheet, local, world.paper(sheet).worldOrigin - content.topLeft(), rasterScale);
        drawPaperEdges(p, *cache, sheet, local, world.level().paper(sheet).maximum,
                       Pencil::boilFrame(world.time()), rasterScale);
    } else {
        drawPaper(p, sheet, local, world.time(), crop.topLeft(), isolatedLens, cache == nullptr);
        if (cache)
            drawPaperEdges(p, *cache, sheet, local, world.level().paper(sheet).maximum,
                           Pencil::boilFrame(world.time()), rasterScale);
    }
    p.restore();
    if (profile) {
        cache->notePaperWork(0, work.nsecsElapsed());
        work.start();
    }

    if (!isLens(sheet)) {
        p.save();
        p.translate(shake);
        drawTerrain(p, sheet, content, world, cache, rasterScale, dirty);
        if (profile) {
            cache->notePaperWork(1, work.nsecsElapsed());
            work.start();
        }
        drawPageObjects(p, sheet, content, world, vfx, cache, rasterScale, dirty);
        if (vfx) {
            for (const auto &near : vfx->nearSeams())
                if (near.seam.involves(sheet))
                    drawNearSeam(p, sheet, content, near, world.time());
        }
        for (const auto &seam : world.seams()) {
            if (seam.involves(sheet))
                drawJoin(p, sheet, content, seam, world.time(), vfx ? vfx->seamFlash(seam) : 0.0);
        }
        drawLasers(p, sheet, content, world);
        for (qsizetype index = 0; index < world.crateCount(); ++index) {
            const auto &crate = world.crate(index);
            if (!world.occupies(crate, sheet))
                continue;
            const QRectF body(QPointF(), crate.body.size());
            const int variant = (crate.onGround ? 1 : 0) | (crate.gravityDir < 0 ? 2 : 0);
            drawObject(p, cache, local, dirty, crate.body.topLeft() - content.topLeft(),
                       body.adjusted(-8, -8, 8, 8),
                       {RenderLayer::Crate, 0, Sheet::West, body.size(), Pencil::boilFrame(world.time()), variant},
                       rasterScale, [&](QPainter &target) {
                Pencil::crate(target, body, world.time(), crate.onGround, crate.gravityDir);
            });
        }
        if (world.occupies(world.player(), sheet))
            drawPlayer(p, content.topLeft(), world, vfx);
        if (vfx) {
            drawTutorialHints(p, sheet, content, world, *vfx);
            drawParticles(p, content, *vfx);
        }
        p.restore();

        // Subtle crimson rim flash when resetting from hazards.
        if (vfx && vfx->resetFlash() > 0.01) {
            const qreal f = vfx->resetFlash();
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(QColor(217, 75, 67, qRound(140 * f)), 8.0));
            p.drawRect(local);
        }
        // Subtle sketchbook page-turn sweep when entering/resetting a stage.
        if (vfx && vfx->pageTurnProgress() > 0.01)
            drawPageTurn(p, local, vfx->pageTurnProgress());
    }
    if (profile) {
        cache->notePaperWork(2, work.nsecsElapsed());
        work.start();
    }
    drawControls(p, sheet, local.size(), world, hover, hoverAction, muted, backdropOn, dirty, cache, rasterScale);
    if (sheet == Sheet::West && vfx && vfx->bannerAlpha() > 0.01)
        drawStageBanner(p, local.size(), world, *vfx, cache != nullptr);
    if (profile)
        cache->notePaperWork(3, work.nsecsElapsed());
    p.restore();
}

void SketchPainter::paintTitle(QPainter &p, const TitleWindow &title, qreal time, RenderCache *cache,
                               const QRegion &dirty)
{
    p.save();
    const QRectF paper(QPointF(), TitleWindow::logicalSize());
    p.setClipRect(paper, Qt::IntersectClip);
    p.setRenderHint(QPainter::Antialiasing);
    const auto drawBase = [&](QPainter &base) {
        base.save();
        base.setClipRect(paper, Qt::IntersectClip);
        drawPaper(base, Sheet::West, paper, 0);
        if (!title.isChapterPage()) {
            drawTitleLettering(base);
            drawDioramaBase(base);
        }
        base.restore();
    };
    if (cache && !Handwriting::Audit::recording())
        cache->paint(p, paper, {RenderLayer::Title, 0, Sheet::West, {}, int(title.isChapterPage()), 0}, drawBase);
    else
        drawBase(p);
    if (title.isChapterPage())
        drawChapters(p, title, cache, dirty);
    else
        drawTitleHome(p, title, time, dirty);
    p.restore();
}

QSize SketchPainter::journalSize()
{
    return {480, 310};
}

QRect SketchPainter::journalButtonRect(int index)
{
    return {30 + index * 216, 253, 204, 34};
}

void SketchPainter::paintJournal(QPainter &p, const QList<LevelData> &levels, const QSet<int> &finished)
{
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF bounds(QPointF(), journalSize());
    drawPaper(p, Sheet::West, bounds, 0);
    // Decorative double sketchbook frame + tiny masking tape accents.
    p.setPen(QPen(QColor(112, 90, 68, 64), 0.8));
    p.setBrush(Qt::NoBrush);
    p.drawRect(bounds.adjusted(8, 8, -8, -8));
    Pencil::tape(p, QRectF(-6, 4, 28, 10), -34.0, 33u);
    Pencil::tape(p, QRectF(bounds.width() - 22, 4, 28, 10), 34.0, 57u);

    letter(p, PaperCopy::product, 27, QRectF(30, 18, 346, 34), Pencil::graphite);
    const QString count = QStringLiteral("%1/%2").arg(finished.size()).arg(levels.size());
    letter(p, count, 15, QRectF(386, 24, 62, 22), QColor("#8A4E40"), Qt::AlignRight | Qt::AlignVCenter);
    Pencil::stroke(p, {{30, 59}, {174, 58}, {277, 59}, {450, 58}},
                   0, 747, QColor(159, 61, 50, 168), false);

    for (qsizetype stage = 0; stage < levels.size(); ++stage) {
        const qreal top = 78 + (stage / 2) * 52;
        const qreal left = 30 + (stage % 2) * 216;
        const bool won = finished.contains(stage);
        if (won) {
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(217, 75, 67, 16));
            p.drawRoundedRect(QRectF(left - 2, top - 2, 206, 32), 4, 4);
        }
        letter(p, won ? PaperCopy::complete : PaperCopy::incomplete, 17.5, QRectF(left, top, 24, 28),
               won ? QColor("#AE4439") : QColor("#88735C"), Qt::AlignCenter);
        const QString stageNum = QStringLiteral("%1").arg(levels[stage].number, 2, 10, QLatin1Char('0'));
        letter(p, stageNum, 18.0, QRectF(left + 32, top, 168, 28), Pencil::graphite, Qt::AlignLeft | Qt::AlignVCenter);
        Pencil::stroke(p, {{left, top + 34}, {left + 98, top + 33.5}, {left + 202, top + 34}},
                       0, 277 + quint32(stage), QColor(98, 76, 52, 50), false);
    }

    // Hand-drawn red circular completion seal stamp when all stages are cleared!
    if (finished.size() == levels.size() && !levels.isEmpty()) {
        p.save();
        p.translate(418, 224);
        p.rotate(-12.0);
        const QRectF ring(-24, -24, 48, 48);
        p.setPen(QPen(QColor(174, 68, 57, 175), 1.6));
        p.setBrush(QColor(217, 75, 67, 22));
        p.drawEllipse(ring);
        p.setPen(QPen(QColor(174, 68, 57, 125), 0.9, Qt::DashLine));
        p.drawEllipse(ring.adjusted(4, 4, -4, -4));
        p.restore();
        letter(p, PaperCopy::sealText, 13.5, QRectF(396, 214, 44, 20), QColor("#AE4439"), Qt::AlignCenter);
    }
    p.restore();
}

void SketchPainter::paintDeskMat(QPainter &p, const QRect &bounds, bool withFrame)
{
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    // Airy, near-white pastel blush pink drafting desk mat.
    QLinearGradient mat(bounds.topLeft(), bounds.bottomRight());
    mat.setColorAt(0.0, QColor("#FDF5F7"));
    mat.setColorAt(0.55, QColor("#F9ECF0"));
    mat.setColorAt(1.0, QColor("#F3E1E7"));
    p.fillRect(bounds, mat);

    // Subtle soft radial center highlight.
    QRadialGradient glow(bounds.center(), qMax(bounds.width(), bounds.height()) * 0.65);
    glow.setColorAt(0.0, QColor(255, 255, 255, 72));
    glow.setColorAt(1.0, QColor(186, 134, 152, 18));
    p.fillRect(bounds, glow);

    // Ultra-delicate architectural cutting-mat hairlines.
    constexpr int step = 48;
    const int margin = withFrame ? 16 : 0;
    p.setPen(QPen(QColor(204, 168, 180, 36), 0.75));
    for (int x = step; x < bounds.width(); x += step)
        p.drawLine(x, margin, x, bounds.height() - margin);
    for (int y = step; y < bounds.height(); y += step)
        p.drawLine(margin, y, bounds.width() - margin, y);

    if (withFrame) {
        p.setPen(QPen(QColor(188, 146, 160, 62), 1.0));
        p.setBrush(Qt::NoBrush);
        p.drawRect(bounds.adjusted(16, 16, -16, -16));
    }
    p.restore();
}

void SketchPainter::paintJournalButton(QPainter &p, const QRectF &rect, QStringView label, bool highlighted, bool down)
{
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    if (down)
        p.fillRect(rect, QColor(136, 103, 72, 42));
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
    const QSize logical = TitleWindow::logicalSize();
    const qreal scale = qMin((size.width() - 140.0) / logical.width(), (size.height() - 108.0) / logical.height());
    p.translate((QPointF(size.width(), size.height()) - QPointF(logical.width(), logical.height()) * scale) / 2);
    p.scale(scale, scale);
    drawPaperShadow(p, logical);
    paintTitle(p, title, 0.82);
    return image;
}

QImage SketchPainter::desktop(const QSize &size, const WorldSimulation &world, const SketchVfx *vfx)
{
    RenderCache cache;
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
        paint(p, sheet, content, world, {}, vfx, {}, false, false, &cache, scale);
        p.restore();
    }
    return image;
}
