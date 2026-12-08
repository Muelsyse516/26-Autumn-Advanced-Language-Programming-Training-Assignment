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
    if (isOverlay(sheet)) {
        const bool trace = isTrace(sheet);
        // Source-over with a uniform tint commutes with premultiplied gradient interpolation.
        // Combine the translucent tint and diagonal sheen so resizing only shades the pixels once.
        static const auto amberStops = [] {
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
        static const auto traceStops = [] {
            const QColor vellum(222, 244, 238, 92);
            const auto overVellum = [&](const QColor &sheen) {
                const qreal top = sheen.alphaF();
                const qreal bottom = vellum.alphaF() * (1 - top);
                const qreal alpha = top + bottom;
                return QColor::fromRgbF((sheen.redF() * top + vellum.redF() * bottom) / alpha,
                                        (sheen.greenF() * top + vellum.greenF() * bottom) / alpha,
                                        (sheen.blueF() * top + vellum.blueF() * bottom) / alpha,
                                        alpha);
            };
            return QGradientStops{{0.0, overVellum(QColor(255, 255, 250, 56))},
                                  {0.5, overVellum(QColor(210, 238, 230, 14))},
                                  {1.0, overVellum(QColor(112, 186, 172, 34))}};
        }();
        QLinearGradient sheen(rect.topLeft(), rect.bottomRight());
        sheen.setStops(trace ? traceStops : amberStops);
        p.setRenderHint(QPainter::Antialiasing, false);
        if (isolatedLens)
            p.setCompositionMode(QPainter::CompositionMode_Source);
        p.fillRect(rect, sheen);
        p.setCompositionMode(QPainter::CompositionMode_SourceOver);
        p.setRenderHint(QPainter::Antialiasing);

        QColor ink = trace ? Pencil::mint.darker(126) : Pencil::amber.darker(148);
        ink.setAlpha(228);
        const auto outline = rect.adjusted(0.65, 0.65, -0.65, -0.65);
        p.setPen(QPen(ink, 2.0, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
        p.setBrush(Qt::NoBrush);
        p.drawRect(outline);
        // Subtle ruler ticks along edges of the translucent sheet.
        p.setPen(QPen(trace ? QColor(42, 118, 108, 96) : QColor(135, 92, 34, 92), 0.85));
        QVarLengthArray<QLineF, 64> ticks;
        if (trace) {
            for (qreal x = 16.0; x < rect.width() - 12.0; x += 14.0) {
                const qreal len = (int(x / 14.0) % 2 == 0) ? 5.2 : 3.0;
                ticks.append(QLineF(x, 2.5, x, 2.5 + len));
                ticks.append(QLineF(x, rect.height() - 2.5, x, rect.height() - 2.5 - len));
            }
        } else {
            for (qreal y = 16.0; y < rect.height() - 12.0; y += 14.0) {
                const qreal len = (int(y / 14.0) % 2 == 0) ? 5.5 : 3.2;
                ticks.append(QLineF(2.5, y, 2.5 + len, y));
                ticks.append(QLineF(rect.width() - 2.5, y, rect.width() - 2.5 - len, y));
            }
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
    const qreal inset = isOverlay(sheet) ? 0.65 : 0.8;
    QColor color = isTrace(sheet) ? Pencil::mint.darker(126)
        : (isLens(sheet) ? Pencil::amber.darker(148) : QColor(76, 63, 46, 122));
    if (isOverlay(sheet))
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

bool isInkTutorial(const LevelData &level)
{
    return level.inkPuzzle.has_value() && (level.isTutorial || level.number == 99);
}

int shownStageNumber(const LevelData &level)
{
    if (level.isTutorial)
        return level.title.toInt();
    if (level.number <= stageCount)
        return level.number;
    return level.verso ? stageCount : nativeStageCount + 1;
}

QString stageCaption(const LevelData &level)
{
    const QString number = QStringLiteral("%1").arg(shownStageNumber(level), 2, 10, QLatin1Char('0'));
    return level.isTutorial || isInkTutorial(level) ? number + QStringLiteral(" 教程") : number;
}

bool playerOnOrAboveStamped(const WorldSimulation &world)
{
    if (!world.level().inkPuzzle || !world.ink().stamped)
        return false;
    const auto &spec = *world.level().inkPuzzle;
    const Sheet owner = spec.freeStamp ? world.ink().stampedSheet : spec.targetSheet;
    const QRectF stampedWorld = world.ink().stampedLocalRect.translated(
        world.paper(owner).worldOrigin);
    const auto &player = world.player();
    return player.body.bottom() <= stampedWorld.top() + 1.5
        && player.body.right() > stampedWorld.left() + 2.0
        && (player.onGround || player.body.left() >= stampedWorld.right() - 8.0);
}

void drawStageBanner(QPainter &p, const QSizeF &size, const WorldSimulation &world, const SketchVfx &vfx,
                     bool cacheLayout)
{
    const qreal alpha = vfx.bannerAlpha();
    if (alpha <= 0.01)
        return;
    const QString text = stageCaption(world.level());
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

void drawCornerBrackets(QPainter &p, const QRectF &rect, qreal arm, const QColor &color, qreal width)
{
    p.save();
    p.setPen(QPen(color, width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    const QPointF tl = rect.topLeft();
    const QPointF tr = rect.topRight();
    const QPointF br = rect.bottomRight();
    const QPointF bl = rect.bottomLeft();
    p.drawPolyline(QPolygonF{{tl.x(), tl.y() + arm}, tl, {tl.x() + arm, tl.y()}});
    p.drawPolyline(QPolygonF{{tr.x() - arm, tr.y()}, tr, {tr.x(), tr.y() + arm}});
    p.drawPolyline(QPolygonF{{br.x(), br.y() - arm}, br, {br.x() - arm, br.y()}});
    p.drawPolyline(QPolygonF{{bl.x() + arm, bl.y()}, bl, {bl.x(), bl.y() - arm}});
    p.restore();
}

void drawStepBadge(QPainter &p, const QPointF &topLeft, QStringView mark, bool done, bool highlight)
{
    const QRectF badge(topLeft, QSizeF(18, 16));
    p.save();
    p.setBrush(done ? QColor(47, 158, 143, 38) : (highlight ? QColor(232, 168, 56, 52) : QColor(250, 244, 230, 224)));
    p.setPen(QPen(done ? Pencil::mint : (highlight ? Pencil::amber.darker(130) : QColor(112, 92, 70, 148)), 1.0));
    p.drawRoundedRect(badge, 4, 4);
    letter(p, mark, 11.0, badge.adjusted(1.5, 1.5, -1.5, -1.5),
           done ? Pencil::mint.darker(130) : Pencil::graphite, Qt::AlignCenter);
    p.restore();
}

void drawInkLensOverlay(QPainter &p, const QSizeF &size, const WorldSimulation &world)
{
    p.save();
    const auto *spec = world.level().inkPuzzle ? &*world.level().inkPuzzle : nullptr;
    const Sheet traceSheet = spec ? spec->traceSheet : Sheet::Lens;
    const QColor frameAccent = isTrace(traceSheet) ? QColor(42, 128, 116, 175) : QColor(135, 92, 34, 155);
    const QRectF frame(8, 8, qMax(1.0, size.width() - 16), qMax(1.0, size.height() - 16));
    drawCornerBrackets(p, frame, 10.0, frameAccent, 1.35);

    const auto &ink = world.ink();
    const qreal time = world.time();
    const bool canReprint = spec && spec->canReprint();
    if (ink.hasCarry && (!ink.stamped || canReprint)) {
        const bool aligned = world.inkTargetAligned();
        const bool blocked = aligned && world.inkTargetBlocked();
        const QList<QRectF> pieces = !ink.carryPieces.isEmpty()
            ? ink.carryPieces
            : (ink.carryLocalRect.isEmpty() ? QList<QRectF>{} : QList<QRectF>{ink.carryLocalRect});
        const QColor fill = blocked ? QColor(217, 75, 67, 56)
            : (aligned ? QColor(47, 158, 143, 62) : QColor(41, 36, 31, 40));
        const QColor outline = blocked ? Pencil::red
            : (aligned ? Pencil::mint : Pencil::graphite);
        for (const QRectF &carry : pieces) {
            p.fillRect(carry, fill);
            p.save();
            p.setClipRect(carry, Qt::IntersectClip);
            p.setPen(QPen(QColor(outline.red(), outline.green(), outline.blue(), 86), 0.75, Qt::SolidLine, Qt::RoundCap));
            for (qreal x = carry.left() - carry.height(); x < carry.right() + 4; x += 6.5)
                p.drawLine(QPointF(x, carry.bottom() + 1), QPointF(x + carry.height() + 2, carry.top() - 1));
            p.restore();
            Pencil::platformOutline(p, carry, time, 487, outline);
        }
        if (aligned && !ink.carryLocalRect.isEmpty())
            drawCornerBrackets(p, ink.carryLocalRect.adjusted(-4, -4, 4, 4), 7.0,
                               blocked ? Pencil::red : Pencil::mint, 1.6);
        if (ink.captureFeedback > 0.01 && !ink.carryLocalRect.isEmpty()) {
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(QColor(232, 168, 56, qRound(185 * ink.captureFeedback)), 2.2));
            p.drawRect(ink.carryLocalRect.adjusted(-3, -3, 3, 3));
        }
        if (ink.rejectFeedback > 0.01 && !ink.carryLocalRect.isEmpty()) {
            const QColor rej = ink.lastAction == InkAction::BlockedByBody ? Pencil::red : Pencil::amber.darker(130);
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(QColor(rej.red(), rej.green(), rej.blue(), qRound(175 * ink.rejectFeedback)), 1.9, Qt::DashLine));
            p.drawRect(ink.carryLocalRect.adjusted(-3, -3, 3, 3));
        }
    } else if (!ink.stamped || canReprint) {
        if (world.inkCanCapture()) {
            const QPointF traceOrigin = world.window(traceSheet).topLeft();
            QRectF previewBounds;
            for (const QRectF &worldPiece : world.inkPreviewCaptureWorldRects()) {
                const QRectF localPiece = worldPiece.translated(-traceOrigin);
                p.fillRect(localPiece, QColor(47, 158, 143, 46));
                previewBounds = previewBounds.united(localPiece);
            }
            if (!previewBounds.isEmpty())
                drawCornerBrackets(p, previewBounds.adjusted(-4, -4, 4, 4), 8.0, Pencil::mint, 1.8);
        } else if (!ink.stamped) {
            if (isInkTutorial(world.level()))
                letter(p, QStringLiteral("描图窗"), 11.0, QRectF(14, 11, 56, 14),
                       isTrace(traceSheet) ? QColor(36, 118, 108, 210) : QColor(118, 82, 32, 192),
                       Qt::AlignLeft | Qt::AlignVCenter);
            const QRectF hint((size.width() - 46.0) * 0.5, (size.height() - 12.0) * 0.5, 46.0, 12.0);
            QPen dash(isTrace(traceSheet) ? QColor(42, 122, 112, 150) : QColor(118, 82, 32, 138),
                      1.35, Qt::DashLine, Qt::RoundCap);
            dash.setDashPattern({5.0, 4.0});
            p.setPen(dash);
            p.setBrush(isTrace(traceSheet) ? QColor(242, 252, 248, 62) : QColor(255, 248, 224, 52));
            p.drawRect(hint);
        }
        if (ink.stampFeedback > 0.01) {
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(QColor(47, 158, 143, qRound(155 * ink.stampFeedback)), 2.0));
            p.drawRect(frame);
        }
    } else if (ink.stampFeedback > 0.01) {
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(47, 158, 143, qRound(155 * ink.stampFeedback)), 2.0));
        p.drawRect(frame);
    }
    p.restore();
}

void drawBridgeCornerIcon(QPainter &p, const QRectF &box, qreal time)
{
    p.save();
    // Folded paper corner silhouette (square swatch with torn/notched bottom-right corner and folded top-right ear).
    const qreal l = box.left();
    const qreal t = box.top();
    const qreal r = box.right();
    const qreal b = box.bottom();
    const qreal fold = box.width() * 0.30;

    QPolygonF sheet{{l, t}, {r - fold, t}, {r, t + fold}, {r, b - 2.5}, {l + 2.5, b}, {l, b - 2.0}};
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(68, 52, 36, 36));
    p.drawPolygon(sheet.translated(1.5, 2.0));

    p.setBrush(QColor("#FFF8E5"));
    p.drawPolygon(sheet);

    // Subtle paper hatching inside the lower corner.
    p.save();
    QPainterPath clip;
    clip.addPolygon(sheet);
    p.setClipPath(clip);
    p.setPen(QPen(QColor(156, 128, 92, 54), 0.7));
    for (qreal x = l - 4; x < r + 4; x += 5.0)
        p.drawLine(QPointF(x, b), QPointF(x + 6.0, b - 6.0));
    p.restore();

    // Miniature bridge pattern sketch (deck, piers, arch) in graphite + mint ink.
    const qreal deckY = t + box.height() * 0.56;
    const qreal pierBottom = b - box.height() * 0.16;
    const qreal leftX = l + box.width() * 0.14;
    const qreal rightX = r - box.width() * 0.14;
    const qreal pierL = l + box.width() * 0.28;
    const qreal pierR = r - box.width() * 0.28;
    p.setPen(QPen(Pencil::mint.darker(110), 1.35, Qt::SolidLine, Qt::RoundCap));
    p.drawLine(QPointF(leftX, deckY), QPointF(rightX, deckY));
    p.setPen(QPen(Pencil::graphite, 1.15, Qt::SolidLine, Qt::RoundCap));
    p.drawLine(QPointF(pierL, deckY), QPointF(pierL, pierBottom));
    p.drawLine(QPointF(pierR, deckY), QPointF(pierR, pierBottom));
    QPainterPath arch(QPointF(pierL, pierBottom - 1.0));
    arch.quadTo((pierL + pierR) * 0.5, deckY + 0.5, pierR, pierBottom - 1.0);
    p.setBrush(Qt::NoBrush);
    p.drawPath(arch);
    // Tiny vertical bridge rail ticks above deck.
    p.setPen(QPen(Pencil::graphite, 0.8, Qt::SolidLine, Qt::RoundCap));
    for (int i = 0; i <= 3; ++i) {
        const qreal x = leftX + (rightX - leftX) * (i / 3.0);
        p.drawLine(QPointF(x, deckY), QPointF(x, deckY - 3.0));
    }

    // Folded dog-ear flap on top-right.
    const QPolygonF ear{{r - fold, t}, {r - fold, t + fold}, {r, t + fold}};
    p.setBrush(QColor("#E9DAC0"));
    p.setPen(QPen(QColor(96, 76, 54, 175), 0.9, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.drawPolygon(ear);

    // Hand-drawn graphite border + dashed terracotta cut-line along bottom edge.
    QPolygonF closed = sheet;
    closed.append(sheet.first());
    Pencil::stroke(p, closed, time, 619, QColor(78, 60, 44, 210), false);
    QPen cutPen(QColor(186, 68, 54, 185), 1.0, Qt::DashLine, Qt::RoundCap);
    cutPen.setDashPattern({2.5, 2.5});
    p.setPen(cutPen);
    p.drawLine(QPointF(l + 2.0, b - 0.5), QPointF(r - 1.0, b - 2.5));
    p.restore();
}

void drawBridgeCornerGoal(QPainter &p, const QPointF &base, qreal time, bool collected)
{
    const qreal bob = collected ? -4.0 : qSin(time * 3.1) * 2.2;
    const qreal pulse = 0.5 + 0.5 * qSin(time * 4.4);
    p.save();
    // Ground contact shadow.
    p.setPen(Qt::NoPen);
    QRadialGradient shadow(QPointF(base.x(), base.y() - 1.0), 14.0);
    shadow.setColorAt(0.0, QColor(63, 48, 36, collected ? 34 : 74));
    shadow.setColorAt(1.0, QColor(63, 48, 36, 0));
    p.setBrush(shadow);
    p.drawEllipse(QRectF(base.x() - 13.0, base.y() - 4.0, 26.0, 6.0));

    // Soft amber/mint paper glow behind the collectible corner.
    const QPointF center(base.x() + 1.0, base.y() - 19.0 + bob);
    QRadialGradient glow(center, collected ? 22.0 : 19.0 + pulse * 3.0);
    glow.setColorAt(0.0, collected ? QColor(47, 158, 143, 72) : QColor(232, 168, 56, qRound(58 + 26 * pulse)));
    glow.setColorAt(1.0, QColor(232, 168, 56, 0));
    p.setBrush(glow);
    p.drawEllipse(center, 20.0, 20.0);

    p.save();
    p.translate(center);
    p.rotate(collected ? -2.0 : -5.5 + qSin(time * 2.2) * 1.8);
    if (collected)
        p.setOpacity(0.68);
    drawBridgeCornerIcon(p, QRectF(-12.5, -12.5, 25.0, 25.0), time);
    p.restore();

    if (collected) {
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(47, 158, 143, 185), 1.5, Qt::DashLine));
        p.drawEllipse(center, 16.5, 16.5);
    } else {
        // Tiny golden star glint near the folded corner.
        const QPointF glint = center + QPointF(12.0, -12.0);
        const qreal r = 2.6 + 1.4 * pulse;
        p.setPen(QPen(QColor(214, 142, 42, qRound(140 + 90 * pulse)), 1.15, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(glint + QPointF(-r, 0), glint + QPointF(r, 0));
        p.drawLine(glint + QPointF(0, -r), glint + QPointF(0, r));
    }
    p.restore();
}

void drawCreaseCornerIcon(QPainter &p, const QRectF &box, qreal time)
{
    p.save();
    const qreal l = box.left();
    const qreal t = box.top();
    const qreal r = box.right();
    const qreal b = box.bottom();
    const qreal midX = box.center().x();
    const qreal fold = box.width() * 0.28;

    QPolygonF sheet{{l, t}, {r - fold, t}, {r, t + fold}, {r, b - 2.0}, {l + 2.0, b}, {l, b - 1.5}};
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(68, 52, 36, 36));
    p.drawPolygon(sheet.translated(1.5, 2.0));

    p.setBrush(QColor("#FFF8E5"));
    p.drawPolygon(sheet);

    // Shaded verso half on the right of the vertical crease.
    p.save();
    QPainterPath clip;
    clip.addPolygon(sheet);
    p.setClipPath(clip);
    p.fillRect(QRectF(midX, t, r - midX, b - t), QColor(226, 206, 178, 118));
    p.setPen(QPen(QColor(156, 128, 92, 58), 0.7));
    for (qreal y = t + 3; y < b; y += 4.5)
        p.drawLine(QPointF(midX + 1.5, y), QPointF(r - 1.5, y - 3.0));
    p.restore();

    // Central dashed crease fold line in terracotta.
    QPen creasePen(QColor(186, 68, 54, 210), 1.25, Qt::DashLine, Qt::RoundCap);
    creasePen.setDashPattern({2.6, 2.2});
    p.setPen(creasePen);
    p.drawLine(QPointF(midX, t + 1.5), QPointF(midX, b - 1.5));

    // Curved flip/mirror arc across the crease in mint + graphite.
    const qreal arcY = t + box.height() * 0.54;
    QPainterPath flipArc(QPointF(l + box.width() * 0.20, arcY + 1.5));
    flipArc.quadTo(midX, arcY - 6.0, r - box.width() * 0.20, arcY + 1.5);
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(Pencil::mint.darker(115), 1.35, Qt::SolidLine, Qt::RoundCap));
    p.drawPath(flipArc);
    // Tiny left-pointing arrowhead on the flip arc.
    const QPointF tip(l + box.width() * 0.19, arcY + 1.5);
    p.drawLine(tip, tip + QPointF(3.6, -2.6));
    p.drawLine(tip, tip + QPointF(3.8, 1.8));
    // Two corridor step bars mirrored on either side of the crease.
    p.setPen(QPen(Pencil::graphite, 1.15, Qt::SolidLine, Qt::RoundCap));
    p.drawLine(QPointF(l + box.width() * 0.16, b - 5.5), QPointF(midX - 2.5, b - 5.5));
    p.drawLine(QPointF(midX + 2.5, b - 5.5), QPointF(r - box.width() * 0.16, b - 5.5));

    // Folded dog-ear flap on top-right.
    const QPolygonF ear{{r - fold, t}, {r - fold, t + fold}, {r, t + fold}};
    p.setBrush(QColor("#E4D2B5"));
    p.setPen(QPen(QColor(96, 76, 54, 175), 0.9, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.drawPolygon(ear);

    QPolygonF closed = sheet;
    closed.append(sheet.first());
    Pencil::stroke(p, closed, time, 733, QColor(78, 60, 44, 210), false);
    p.restore();
}

void drawCreaseCornerGoal(QPainter &p, const QPointF &base, qreal time, bool collected)
{
    const qreal bob = collected ? -4.0 : qSin(time * 3.1) * 2.2;
    const qreal pulse = 0.5 + 0.5 * qSin(time * 4.4);
    p.save();
    p.setPen(Qt::NoPen);
    QRadialGradient shadow(QPointF(base.x(), base.y() - 1.0), 14.0);
    shadow.setColorAt(0.0, QColor(63, 48, 36, collected ? 34 : 74));
    shadow.setColorAt(1.0, QColor(63, 48, 36, 0));
    p.setBrush(shadow);
    p.drawEllipse(QRectF(base.x() - 13.0, base.y() - 4.0, 26.0, 6.0));

    const QPointF center(base.x() + 1.0, base.y() - 19.0 + bob);
    QRadialGradient glow(center, collected ? 22.0 : 19.0 + pulse * 3.0);
    glow.setColorAt(0.0, collected ? QColor(47, 158, 143, 72) : QColor(186, 68, 54, qRound(48 + 24 * pulse)));
    glow.setColorAt(1.0, QColor(186, 68, 54, 0));
    p.setBrush(glow);
    p.drawEllipse(center, 20.0, 20.0);

    p.save();
    p.translate(center);
    p.rotate(collected ? -1.5 : 4.5 + qSin(time * 2.2) * 1.8);
    if (collected)
        p.setOpacity(0.68);
    drawCreaseCornerIcon(p, QRectF(-12.5, -12.5, 25.0, 25.0), time);
    p.restore();

    if (collected) {
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(47, 158, 143, 185), 1.5, Qt::DashLine));
        p.drawEllipse(center, 16.5, 16.5);
    } else {
        const QPointF glint = center + QPointF(-12.0, -12.0);
        const qreal r = 2.6 + 1.4 * pulse;
        p.setPen(QPen(QColor(186, 68, 54, qRound(140 + 90 * pulse)), 1.15, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(glint + QPointF(-r, 0), glint + QPointF(r, 0));
        p.drawLine(glint + QPointF(0, -r), glint + QPointF(0, r));
    }
    p.restore();
}

QString versoPromptText(const WorldSimulation &world, QColor &accent)
{
    const auto &verso = world.verso();
    if (world.level().linkage && world.linkagePlayerNear()) {
        accent = world.linkage().toggled ? QColor(47, 158, 143, 225) : QColor(196, 134, 44, 225);
        return QStringLiteral("按 E 切换 G1/G2");
    }
    if (verso.rejectFeedback > 0.01 && verso.lastAction == VersoAction::BlockedByBody) {
        accent = QColor(186, 68, 54, 220);
        return QStringLiteral("页内有物 · 不可翻面");
    }
    if (verso.rejectFeedback > 0.01 && verso.lastAction == VersoAction::NotAligned) {
        accent = QColor(186, 108, 42, 220);
        return QStringLiteral("先靠折痕边 · 再按 F 翻面");
    }
    if (world.level().isTutorial && verso.flipped) {
        accent = QColor(47, 158, 143, 225);
        return world.player().owner == world.level().verso->leafSheet
            ? QStringLiteral("拼合终窗 · 前往终点")
            : QStringLiteral("拼合双窗 · 走上翻面页");
    }
    if (world.versoCanFlip()) {
        accent = QColor(47, 158, 143, 225);
        return QStringLiteral("按 F 或点回形针 · 左右翻面");
    }
    if (world.versoLeafAligned() && world.versoLeafOccupied()) {
        accent = QColor(186, 68, 54, 215);
        return QStringLiteral("页内有物 · 清空后再翻面");
    }
    if (!verso.flipped) {
        accent = QColor(196, 134, 44, 215);
        return QStringLiteral("拖空页靠折痕边 · F 翻面");
    }
    return {};
}

void drawVersoPrompt(QPainter &p, const QSizeF &size, const WorldSimulation &world, const SketchVfx *vfx)
{
    if (!world.level().verso || world.completed())
        return;
    const qreal alpha = 1.0 - (vfx ? vfx->bannerAlpha() : 0.0);
    if (alpha <= 0.01)
        return;
    QColor accent;
    const QString text = versoPromptText(world, accent);
    if (text.isEmpty())
        return;
    const qreal w = qMin(256.0, qMax(148.0, size.width() - 24.0));
    const QRectF pill((size.width() - w) * 0.5, 36.0, w, 25.0);
    p.save();
    p.setOpacity(alpha);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(54, 42, 30, 28));
    p.drawRoundedRect(pill.translated(0, 1.8), 5, 5);
    p.setBrush(QColor(252, 246, 234, 244));
    p.setPen(QPen(QColor(112, 90, 68, 160), 1.0));
    p.drawRoundedRect(pill, 5, 5);
    p.setPen(Qt::NoPen);
    p.setBrush(accent);
    p.drawRoundedRect(QRectF(pill.left() + 3.5, pill.top() + 5.0, 2.6, pill.height() - 10.0), 1.3, 1.3);
    letter(p, text, 12.0, pill.adjusted(10, 3, -8, -4), Pencil::graphite, Qt::AlignCenter);
    p.restore();
}

bool inkTutorialDocked(const WorldSimulation &world)
{
    const QRectF w = world.window(Sheet::West);
    const QRectF e = world.window(Sheet::East);
    return !w.isEmpty() && !e.isEmpty()
        && qAbs(e.left() - w.right()) <= 14.0
        && qAbs(e.top() - w.top()) <= 26.0;
}

void drawInkTutorialPrompt(QPainter &p, const QSizeF &size, const WorldSimulation &world, const SketchVfx *vfx)
{
    if (!isInkTutorial(world.level()) || world.completed())
        return;
    const qreal alpha = 1.0 - (vfx ? vfx->bannerAlpha() : 0.0);
    if (alpha <= 0.01)
        return;
    const auto &ink = world.ink();
    const bool freeMode = world.level().inkPuzzle && world.level().inkPuzzle->freeStamp;
    QString text;
    QColor accent(196, 134, 44, 215);
    if (freeMode) {
        const bool docked = inkTutorialDocked(world);
        if (!ink.hasCarry && !ink.stamped) {
            if (!docked) {
                text = QStringLiteral("1  先拖右窗靠左窗 · 拼合双窗");
            } else {
                const auto preview = world.inkPreviewCaptureWorldRects();
                if (preview.size() >= 2) {
                    text = QStringLiteral("2  已盖双窗实线 · 松手取印");
                    accent = QColor(47, 158, 143, 215);
                } else if (!preview.isEmpty()) {
                    text = QStringLiteral("2  再往边拖 · 盖住双窗实线");
                } else {
                    text = QStringLiteral("2  拖描图窗盖双窗实线 · 松手取印");
                }
            }
        } else if (ink.hasCarry && !ink.stamped) {
            const bool aligned = world.inkTargetAligned();
            const bool blocked = aligned && world.inkTargetBlocked();
            if (blocked) {
                text = QStringLiteral("3  印迹被挡 · 走开再放");
                accent = QColor(186, 68, 54, 215);
            } else if (aligned) {
                text = QStringLiteral("3  把印迹放进左窗 · 松手成形");
                accent = QColor(47, 158, 143, 215);
            } else {
                text = QStringLiteral("3  拖到左窗内 · 松手成形");
                accent = QColor(186, 108, 42, 215);
            }
        } else {
            accent = QColor(47, 158, 143, 215);
            text = QStringLiteral("4  印板可挡光 · 跳上前往终点");
        }
    } else if (!ink.hasCarry && !ink.stamped) {
        if (world.inkCanCapture()) {
            text = QStringLiteral("1  已盖住样板 · 松手取印");
            accent = QColor(47, 158, 143, 215);
        } else {
            text = QStringLiteral("1  拖描图窗盖住实线样板 · 松手取印");
        }
    } else if (ink.hasCarry && !ink.stamped) {
        const bool aligned = world.inkTargetAligned();
        const bool blocked = aligned && world.inkTargetBlocked();
        if (blocked) {
            text = QStringLiteral("2  缺口被挡 · 走开再放");
            accent = QColor(186, 68, 54, 215);
        } else if (aligned) {
            text = QStringLiteral("2  已对准缺口 · 松手成形");
            accent = QColor(47, 158, 143, 215);
        } else if (ink.rejectFeedback > 0.01 && ink.lastAction == InkAction::Misaligned) {
            text = QStringLiteral("2  未对准虚线缺口 · 再拖松手");
            accent = QColor(186, 108, 42, 215);
        } else {
            text = QStringLiteral("2  把印迹拖到虚线缺口 · 松手成形");
            accent = QColor(47, 158, 143, 195);
        }
    } else {
        accent = QColor(47, 158, 143, 215);
        text = playerOnOrAboveStamped(world)
            ? QStringLiteral("3  印板已成形 · 前往终点")
            : QStringLiteral("3  跳上实体印板 · 前往终点");
    }

    const qreal w = qMin(312.0, qMax(148.0, size.width() - 28.0));
    const QRectF pill((size.width() - w) * 0.5, 36.0, w, 26.0);
    p.save();
    p.setOpacity(alpha);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(54, 42, 30, 28));
    p.drawRoundedRect(pill.translated(0, 1.8), 5, 5);
    p.setBrush(QColor(252, 246, 234, 244));
    p.setPen(QPen(QColor(112, 90, 68, 160), 1.0));
    p.drawRoundedRect(pill, 5, 5);
    p.setPen(Qt::NoPen);
    p.setBrush(accent);
    p.drawRoundedRect(QRectF(pill.left() + 3.5, pill.top() + 5.0, 2.6, pill.height() - 10.0), 1.3, 1.3);
    letter(p, text, 12.6, pill.adjusted(12, 3, -10, -4), Pencil::graphite, Qt::AlignCenter);
    p.restore();
}

void drawInkCompletionCard(QPainter &p, const QSizeF &size, GoalStyle goalStyle, qreal time)
{
    const bool cornerGoal = goalStyle == GoalStyle::BridgeCorner || goalStyle == GoalStyle::CreaseCorner;
    const bool creaseCorner = goalStyle == GoalStyle::CreaseCorner;
    const qreal w = qMin(cornerGoal ? 256.0 : 312.0, qMax(140.0, size.width() - 24.0));
    const qreal h = cornerGoal ? 72.0 : 94.0;
    const QRectF card((size.width() - w) * 0.5, 38.0, w, h);
    p.save();
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(54, 42, 30, 34));
    p.drawRoundedRect(card.translated(0, 2.5), 5, 5);
    p.setBrush(QColor(252, 246, 234, 246));
    p.setPen(QPen(QColor(112, 90, 68, 170), 1.1));
    p.drawRoundedRect(card, 5, 5);
    p.setPen(QPen(QColor(112, 90, 68, 72), 0.75));
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(card.adjusted(4, 4, -4, -4), 3, 3);
    p.setPen(Qt::NoPen);
    p.setBrush(cornerGoal ? QColor(47, 158, 143, 215) : QColor(186, 68, 54, 215));
    p.drawRoundedRect(QRectF(card.left() + 4, card.top() + 9, 2.8, card.height() - 18), 1.4, 1.4);

    if (cornerGoal) {
        const QRectF iconBox(card.left() + 16, card.top() + 10, 24, 24);
        if (creaseCorner)
            drawCreaseCornerIcon(p, iconBox, time);
        else
            drawBridgeCornerIcon(p, iconBox, time);
        const QRectF badge(iconBox.right() - 7, iconBox.bottom() - 8, 13, 13);
        p.setPen(QPen(Pencil::mint.darker(115), 1.1));
        p.setBrush(QColor("#F3FBF8"));
        p.drawEllipse(badge);
        letter(p, PaperCopy::complete, 9.0, badge.adjusted(1.5, 1.5, -1.5, -1.5),
               Pencil::mint.darker(125), Qt::AlignCenter);
        letter(p, creaseCorner ? QStringLiteral("手账收纸 · Verso") : QStringLiteral("手账收纸 · Bridge"), 15.5,
               QRectF(iconBox.right() + 12, card.top() + 10, card.width() - 62, 24),
               QColor("#A6392E"), Qt::AlignLeft | Qt::AlignVCenter);
        letter(p, QStringLiteral("R 再玩一次 · Esc 退出"), 12.2,
               QRectF(card.left() + 16, card.top() + 44, card.width() - 28, 18),
               Pencil::graphite, Qt::AlignCenter);
    } else {
        const QRectF seal(card.left() + 16, card.top() + 9, 22, 22);
        p.setPen(QPen(QColor(47, 158, 143, 195), 1.3));
        p.setBrush(QColor(47, 158, 143, 28));
        p.drawEllipse(seal);
        letter(p, PaperCopy::complete, 13.0, seal.adjusted(2, 2, -2, -2), Pencil::mint.darker(125), Qt::AlignCenter);
        letter(p, QStringLiteral("教程完成"), 16.0, QRectF(seal.right() + 10, card.top() + 8, card.width() - 58, 24),
               QColor("#A6392E"), Qt::AlignLeft | Qt::AlignVCenter);
        letter(p, QStringLiteral("可改印时会替换原印板"), 11.4,
               QRectF(card.left() + 14, card.top() + 39, card.width() - 24, 18),
               QColor(96, 78, 58, 220), Qt::AlignCenter);
        const QRectF actionBand(card.left() + 14, card.top() + 62, card.width() - 24, 22);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(47, 158, 143, 24));
        p.drawRoundedRect(actionBand, 4, 4);
        letter(p, QStringLiteral("Enter 进入第一幕 · R 重置 · Esc 退出"), 11.8,
               actionBand.adjusted(4, 2, -4, -2), Pencil::graphite, Qt::AlignCenter);
    }
    p.restore();
}

void drawResetGlyph(QPainter &p, const QRectF &button, const QColor &ink)
{
    QPainterPath arrow;
    arrow.moveTo(2.8, 3.4);
    arrow.cubicTo(0.8, 5.2, -3.2, 4.1, -4.0, 1.4);
    arrow.cubicTo(-4.9, -1.1, -3.2, -4.1, -0.5, -4.2);
    arrow.cubicTo(1.5, -4.4, 3.2, -3.5, 4.0, -1.5);
    arrow.moveTo(1.2, -1.8);
    arrow.lineTo(4.0, -1.5);
    arrow.lineTo(4.3, -4.4);

    p.save();
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(ink, 1.15, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.drawPath(arrow.translated(button.center()));
    p.restore();
}

void drawWestButtons(QPainter &p, const QSizeF &size,
                     std::optional<CornerAction> hoverAction, bool backdropOn)
{
    const QColor faint(74, 59, 44, 198);
    const auto band = PaperWindow::cornerButton(size, PaperWindow::cornerActions.front())
        .united(PaperWindow::cornerButton(size, PaperWindow::cornerActions.back()))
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
        const bool isHot = (hoverAction && *hoverAction == action);
        if (isHot) {
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(148, 114, 76, 48));
            p.drawRoundedRect(button.adjusted(0.5, 1.5, -0.5, -1.5), 3, 3);
        }
        const QColor ink = isHot ? Pencil::graphite : faint;
        switch (action) {
        case CornerAction::Reset:
            drawResetGlyph(p, button, ink);
            break;
        case CornerAction::Backdrop:
            drawBackdropGlyph(p, button, backdropOn, ink);
            break;
        case CornerAction::Quit:
            letter(p, PaperCopy::quitIcon, 11.8, button.adjusted(1.0, 2, -1.0, -2), ink, Qt::AlignCenter);
            break;
        }
    }
}

QRectF badgeOutline(const Handwriting::Layout &run, const QRectF &heading)
{
    return run.inkBounds.adjusted(-7, -3.5, 6, 3.5).intersected(QRectF(4, 4, heading.right() + 2, 24));
}

void drawWestHeading(QPainter &p, const LevelData &level, const QRectF &heading, bool hovered)
{
    const QString caption = stageCaption(level);
    const auto run = Handwriting::fitCached(caption, 12.5, heading, Qt::AlignLeft | Qt::AlignVCenter);
    const QRectF pill = badgeOutline(run, heading);
    if (pill.width() > 8) {
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(54, 42, 30, 24));
        p.drawRoundedRect(pill.translated(0, 1.4), 4.5, 4.5);
        p.setBrush(hovered ? QColor(248, 226, 197) : QColor(250, 244, 230, 238));
        p.setPen(QPen(hovered ? QColor(168, 76, 56, 210) : QColor(96, 78, 58, 118), 0.85));
        p.drawRoundedRect(pill, 4.5, 4.5);
        // Tiny terracotta bookmark bar on the left of the stage pill.
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(186, 68, 54, 190));
        p.drawRoundedRect(QRectF(pill.left() + 2.2, pill.top() + 3.2, 2.2, pill.height() - 6.4), 1, 1);
    }
    Handwriting::draw(p, run, QColor(68, 53, 39, 224));
}

void drawControls(QPainter &p, Sheet sheet, const QSizeF &size, const WorldSimulation &world,
                  Qt::Edges hover, std::optional<CornerAction> hoverAction, bool backdropOn, bool hoverBadge,
                  const QRegion &dirty, RenderCache *cache, qreal scale)
{
    if (sheet == Sheet::West) {
        const auto &level = world.level();
        const QRectF heading = SketchPainter::levelHeadingRect(size);
        if (!cache || Handwriting::Audit::recording()) {
            drawWestButtons(p, size, hoverAction, backdropOn);
            drawWestHeading(p, level, heading, hoverBadge);
        } else {
            // The right pill depends on its distance from the edge. The heading only depends
            // on the portion of the logical width that its text can actually occupy.
            const QPointF anchor(PaperWindow::cornerButton(size, PaperWindow::cornerActions.front()).left(), 0);
            const qreal buttonWidth = size.width() - anchor.x();
            const QRectF buttons(-5, 0, buttonWidth + 5, 32);
            if (needsInk(p, dirty, buttons.translated(anchor))) {
                const int variant = backdropOn ? 2 : 0;
                const int active = hoverAction ? int(*hoverAction) + 1 : 0;
                cache->sprite(p, anchor, buttons, {RenderLayer::Hud, 0, sheet, buttons.size(), active, variant},
                              scale, [&](QPainter &target) {
                    drawWestButtons(target, QSizeF(buttonWidth, size.height()), hoverAction, backdropOn);
                });
            }
            const QRectF title(0, 0, heading.right() + 9, 32);
            if (needsInk(p, dirty, title)) {
                cache->sprite(p, {}, title, {RenderLayer::Hud, quint64(level.number), sheet, heading.size(), int(hoverBadge), 4},
                              scale, [&](QPainter &target) { drawWestHeading(target, level, heading, hoverBadge); });
            }
        }
        if (level.isTutorial && !level.note.isEmpty())
            letter(p, level.note, 14, QRectF(12, 32, size.width() - 24, 22), Pencil::graphite);
    } else if (isOverlay(sheet)) {
        if (world.level().inkPuzzle && sheet == world.level().inkPuzzle->traceSheet)
            drawInkLensOverlay(p, size, world);
        else
            drawLensMark(p, size, world.time(), cache, scale);
    }

    if (!isOverlay(sheet))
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
        const quint64 terrainGen = quint64(level.number)
            + ((level.verso && sheet == level.verso->leafSheet && world.verso().flipped) ? 100000ULL : 0ULL);
        QRectF bounds;
        for (const auto &platform : platforms)
            bounds = bounds.united(platform);
        bounds.adjust(-14, -14, 14, 14);
        const QRectF visible(QPointF(), content.size());
        drawObject(p, cache, visible, dirty, offset, bounds,
                   {RenderLayer::Outline, terrainGen, sheet, bounds.size(), Pencil::boilFrame(world.time()), 0},
                   scale, [&](QPainter &target) {
            int index = 0;
            for (const auto &platform : platforms) {
                const QRectF board(QPointF(), platform.size());
                const QRectF surface = board.adjusted(-1, -1, 1, 7);
                cache->sprite(target, platform.topLeft(), surface, {RenderLayer::Terrain, terrainGen,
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

void drawFixedBindingMarks(QPainter &p, Sheet sheet, const QRectF &visible, const WorldSimulation &world,
                           const QRegion &dirty)
{
    if (!world.level().paper(sheet).fixed)
        return;
    const auto drawPin = [&](const QPointF &center) {
        const QRectF bounds(center.x() - 7.0, center.y() - 7.0, 14.0, 14.0);
        if (!visible.intersects(bounds) || !needsInk(p, dirty, bounds))
            return;
        p.save();
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(68, 54, 40, 34));
        p.drawEllipse(center + QPointF(0.7, 1.0), 4.0, 4.0);
        p.setBrush(QColor(232, 218, 194, 235));
        p.setPen(QPen(QColor(96, 76, 56, 205), 1.15));
        p.drawEllipse(center, 3.6, 3.6);
        p.setPen(QPen(QColor(82, 64, 48, 190), 0.95, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(center + QPointF(-1.7, -1.7), center + QPointF(1.7, 1.7));
        p.drawLine(center + QPointF(1.7, -1.7), center + QPointF(-1.7, 1.7));
        p.restore();
    };
    const qreal w = visible.width();
    const qreal h = visible.height();
    if (sheet == Sheet::West) {
        drawPin(QPointF(10.0, qMin(74.0, h - 38.0)));
        drawPin(QPointF(10.0, qMin(132.0, h - 18.0)));
    } else if (sheet == Sheet::Hub && world.level().verso && world.level().verso->creaseSheet == Sheet::Hub
               && world.level().verso->creaseEdge == Qt::LeftEdge) {
        drawPin(QPointF(19.0, 11.0));
        drawPin(QPointF(w - 11.0, 11.0));
    } else {
        drawPin(QPointF(11.0, 11.0));
        drawPin(QPointF(w - 11.0, 11.0));
    }
}

void drawSeamRegistrationTicks(QPainter &p, Sheet sheet, const QRectF &visible, const QPointF &offset,
                               const WorldSimulation &world, const QRegion &dirty)
{
    const auto &paper = world.level().paper(sheet);
    const auto &page = world.level().page(sheet);
    const auto *spec = world.level().inkPuzzle ? &*world.level().inkPuzzle : nullptr;
    const bool versoLeaf = world.level().verso && sheet == world.level().verso->leafSheet;
    const qreal paperW = paper.maximum.width();
    const qreal paperH = paper.maximum.height();
    const auto drawTick = [&](qreal edgeX, qreal dir, qreal floorY) {
        const qreal y = floorY + offset.y();
        const QRectF bounds(qMin(edgeX, edgeX + dir * 10.0) - 2.0, y - 6.0, 14.0, 12.0);
        if (!visible.intersects(bounds) || !needsInk(p, dirty, bounds))
            return;
        p.save();
        p.setPen(QPen(QColor(152, 72, 58, 185), 1.35, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(edgeX + dir * 1.0, y), QPointF(edgeX + dir * 9.5, y));
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(152, 72, 58, 165));
        p.drawPolygon(QPolygonF{{edgeX + dir * 1.0, y - 3.6},
                                {edgeX + dir * 5.6, y},
                                {edgeX + dir * 1.0, y + 3.6}});
        p.restore();
    };
    const auto drawHorizontalEdgeTick = [&](qreal edgeY, qreal dirY, qreal localX) {
        const qreal x = localX + offset.x();
        const QRectF bounds(x - 6.0, qMin(edgeY, edgeY + dirY * 10.0) - 2.0, 12.0, 14.0);
        if (!visible.intersects(bounds) || !needsInk(p, dirty, bounds))
            return;
        p.save();
        p.setPen(QPen(QColor(152, 72, 58, 185), 1.35, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(x, edgeY + dirY * 1.0), QPointF(x, edgeY + dirY * 9.5));
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(152, 72, 58, 165));
        p.drawPolygon(QPolygonF{{x - 3.2, edgeY + dirY * 1.0},
                                {x, edgeY + dirY * 5.2},
                                {x + 3.2, edgeY + dirY * 1.0}});
        p.restore();
    };
    if (!paper.ports.isEmpty()) {
        for (const auto &port : paper.ports) {
            if (!paper.seamEdges.testFlag(port.edge))
                continue;
            if (port.edge == Qt::LeftEdge || port.edge == Qt::RightEdge) {
                const bool right = port.edge == Qt::RightEdge;
                const qreal edgeX = (right ? paperW : 0.0) + offset.x();
                const qreal dir = right ? -1.0 : 1.0;
                const qreal y0 = port.start + offset.y();
                const qreal y1 = port.end + offset.y();
                const qreal yMid = (y0 + y1) * 0.5;
                const QRectF spanBounds(qMin(edgeX, edgeX + dir * 14.0) - 2.0, y0 - 4.0, 18.0, (y1 - y0) + 8.0);
                if (visible.intersects(spanBounds) && needsInk(p, dirty, spanBounds)) {
                    p.save();
                    const bool isArch = port.profile == PortProfile::Arch;
                    const bool isDovetail = port.profile == PortProfile::Dovetail;
                    const QColor ruleColor = isArch ? QColor(186, 108, 42, 195)
                        : (isDovetail ? QColor(44, 128, 118, 205) : QColor(112, 86, 66, 165));
                    p.setPen(QPen(ruleColor, 1.25, Qt::SolidLine, Qt::RoundCap));
                    p.drawLine(QPointF(edgeX + dir * 1.8, y0), QPointF(edgeX + dir * 1.8, y1));

                    constexpr qreal profileScale = 0.78;
                    if (!isArch && !isDovetail) {
                        p.setPen(QPen(QColor(124, 92, 68, 175), 1.0, Qt::SolidLine, Qt::RoundCap));
                        for (int i = 0; i < int(port.profile); ++i) {
                            const qreal y = y0 + i * 3.5 * profileScale;
                            p.drawLine(QPointF(edgeX + dir * 1.0, y),
                                       QPointF(edgeX + dir * 7.5 * profileScale, y));
                        }
                    }

                    p.translate(edgeX, yMid);
                    p.scale(dir * profileScale, profileScale);
                    if (isArch) {
                        p.setBrush(QColor(232, 168, 56, 72));
                        p.setPen(QPen(QColor(178, 92, 34, 220), 1.45, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                        QPainterPath arch;
                        arch.moveTo(1.8, -7.5);
                        arch.arcTo(QRectF(-5.2, -7.5, 14.0, 15.0), 90.0, -180.0);
                        arch.lineTo(1.8, 7.5);
                        p.drawPath(arch);
                    } else if (isDovetail) {
                        p.setBrush(QColor(47, 158, 143, 66));
                        p.setPen(QPen(QColor(38, 122, 112, 225), 1.45, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                        p.drawPolygon(QPolygonF{{1.5, -8.0}, {9.5, -4.0}, {6.0, 0.0},
                                                {9.5, 4.0}, {1.5, 8.0}});
                    } else {
                        p.setBrush(QColor(250, 244, 230, 220));
                        p.setPen(QPen(QColor(96, 74, 54, 210), 1.25, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                        constexpr qreal cx = 6.0;
                        if (port.profile == PortProfile::Single) {
                            p.drawEllipse(QPointF(cx, 0.0), 3.3, 3.3);
                        } else if (port.profile == PortProfile::Double) {
                            p.drawRect(QRectF(cx - 3.2, -3.2, 6.4, 6.4));
                        } else if (port.profile == PortProfile::Triple) {
                            p.drawPolygon(QPolygonF{{cx, -4.0}, {cx + 3.8, 3.2}, {cx - 3.8, 3.2}});
                        }
                    }
                    p.restore();
                }
                drawTick(edgeX, dir, port.end);
            } else {
                const bool bottom = port.edge == Qt::BottomEdge;
                const qreal edgeY = (bottom ? paperH : 0.0) + offset.y();
                const qreal dirY = bottom ? -1.0 : 1.0;
                const qreal x0 = port.start + offset.x();
                const qreal x1 = port.end + offset.x();
                const QRectF spanBounds(x0 - 4.0, qMin(edgeY, edgeY + dirY * 10.0) - 2.0, (x1 - x0) + 8.0, 14.0);
                if (visible.intersects(spanBounds) && needsInk(p, dirty, spanBounds)) {
                    p.save();
                    p.setPen(QPen(QColor(112, 86, 66, 155), 1.15, Qt::SolidLine, Qt::RoundCap));
                    p.drawLine(QPointF(x0, edgeY + dirY * 1.8), QPointF(x1, edgeY + dirY * 1.8));
                    p.restore();
                }
                drawHorizontalEdgeTick(edgeY, dirY, port.start);
                drawHorizontalEdgeTick(edgeY, dirY, port.end);
            }
        }
        return;
    }
    const auto hasFloorSpikeOnTop = [&](const QRectF &plat) {
        for (const auto &spike : page.spikes) {
            if (!spike.ceiling && qAbs(spike.rect.bottom() - plat.top()) < 1.5
                && spike.rect.right() > plat.left() && spike.rect.left() < plat.right())
                return true;
        }
        return false;
    };
    const auto isDoorwayFloor = [&](const QRectF &plat) {
        if (versoLeaf && plat.top() > 140.0 && plat.bottom() < paper.maximum.height() - 2.0)
            return false; // Skip floating low corridor ceiling on B
        return plat.width() >= 40.0 && plat.height() <= 46.0 && !hasFloorSpikeOnTop(plat);
    };
    if (paper.seamEdges.testFlag(Qt::RightEdge)) {
        const qreal edgeX = paperW + offset.x();
        for (const auto &plat : page.platforms) {
            if (qAbs(plat.right() - paperW) < 1.0 && isDoorwayFloor(plat))
                drawTick(edgeX, -1.0, plat.top());
        }
        if (spec && sheet == spec->targetSheet && qAbs(spec->targetRect.right() - paperW) < 1.0)
            drawTick(edgeX, -1.0, spec->targetRect.top());
        if (spec && sheet == spec->targetSheet && !spec->alternateTarget.isEmpty()
            && qAbs(spec->alternateTarget.right() - paperW) < 1.0)
            drawTick(edgeX, -1.0, spec->alternateTarget.top());
    }
    if (paper.seamEdges.testFlag(Qt::LeftEdge)) {
        const qreal edgeX = offset.x();
        for (const auto &plat : page.platforms) {
            if (plat.left() <= 1.0 && isDoorwayFloor(plat))
                drawTick(edgeX, 1.0, plat.top());
        }
        if (paper.resizeEdges.testFlag(Qt::BottomEdge)) {
            const auto &st = world.paper(sheet);
            const QRectF worldWin = st.worldRect();
            bool anySpikeVisible = false;
            for (const auto &spike : page.spikes) {
                if (!visibleSpike(spike.rect.translated(st.worldOrigin), worldWin).isEmpty()) {
                    anySpikeVisible = true;
                    break;
                }
            }
            if (!anySpikeVisible)
                drawTick(edgeX, 1.0, qMax(4.0, st.cropRect.bottom() - 4.0));
        }
    }
}

void drawPaperclip(QPainter &p, const QPointF &center, bool leftSide, bool ready, bool blocked,
                   bool hover, qreal time)
{
    p.save();
    const qreal pulse = 0.65 + 0.35 * qSin(time * 6.0);
    const QColor glowColor = blocked ? QColor(217, 75, 67, qRound(66 + 26 * pulse))
        : (ready ? QColor(47, 158, 143, qRound(58 + 32 * pulse))
                 : (hover ? QColor(186, 128, 52, 54) : QColor(124, 96, 68, 22)));
    p.setPen(Qt::NoPen);
    p.setBrush(glowColor);
    p.drawRoundedRect(QRectF(center.x() - 15.0, center.y() - 18.0, 30.0, 36.0), 8.0, 8.0);

    const QColor wireColor = blocked ? Pencil::red
        : (ready ? Pencil::mint.darker(118) : (hover ? Pencil::graphite : QColor(88, 70, 52, 205)));
    p.translate(center);
    if (!leftSide)
        p.scale(-1.0, 1.0);

    // Hand-drawn bent-wire paperclip silhouette straddling the page edge.
    QPainterPath clip;
    clip.moveTo(-4.0, -11.0);
    clip.lineTo(10.0, -11.0);
    clip.cubicTo(15.5, -11.0, 15.5, 11.0, 10.0, 11.0);
    clip.lineTo(-4.5, 11.0);
    clip.cubicTo(-9.5, 11.0, -9.5, -6.5, -4.5, -6.5);
    clip.lineTo(7.5, -6.5);
    clip.cubicTo(11.0, -6.5, 11.0, 6.5, 7.5, 6.5);
    clip.lineTo(-1.0, 6.5);

    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(QColor(255, 252, 244, 195), 3.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.drawPath(clip);
    p.setPen(QPen(wireColor, ready || hover ? 2.1 : 1.75, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.drawPath(clip);
    p.restore();
}

void drawVersoPageLayer(QPainter &p, Sheet sheet, const QRectF &content, const WorldSimulation &world,
                        const QRegion &dirty, bool hoverClip)
{
    if (!world.level().verso)
        return;
    const auto &spec = *world.level().verso;
    const auto &verso = world.verso();
    const QPointF offset = world.paper(sheet).worldOrigin - content.topLeft();
    const QRectF visible(QPointF(), content.size());
    const qreal time = world.time();

    drawSeamRegistrationTicks(p, sheet, visible, offset, world, dirty);
    drawFixedBindingMarks(p, sheet, visible, world, dirty);

    const bool aligned = world.versoLeafAligned();
    const bool occupied = aligned && world.versoLeafOccupied();
    const bool ready = aligned && !occupied;

    if (sheet == spec.leafSheet) {
        // Subtle verso paper corner fold cue when flipped so front vs back orientation is unmistakable.
        if (verso.flipped) {
            const QRectF cornerArea(0, 0, 26, 26);
            if (needsInk(p, dirty, cornerArea)) {
                p.save();
                const QPolygonF ear{{0, 0}, {18, 0}, {0, 18}};
                p.setPen(Qt::NoPen);
                p.setBrush(QColor(218, 198, 168, 175));
                p.drawPolygon(ear);
                p.setPen(QPen(QColor(112, 88, 64, 145), 0.9, Qt::DashLine));
                p.drawLine(QPointF(18, 0), QPointF(0, 18));
                p.restore();
            }
        }
        if (verso.flipFeedback > 0.01) {
            p.save();
            const qreal f = verso.flipFeedback;
            p.fillRect(visible, QColor(47, 158, 143, qRound(34 * f)));
            const qreal sweepX = visible.width() * (1.0 - f);
            QLinearGradient veil(sweepX - 28.0, 0, sweepX + 28.0, 0);
            veil.setColorAt(0.0, QColor(47, 158, 143, 0));
            veil.setColorAt(0.5, QColor(255, 252, 244, qRound(145 * f)));
            veil.setColorAt(1.0, QColor(47, 158, 143, 0));
            p.fillRect(QRectF(sweepX - 28.0, 0, 56.0, visible.height()), veil);
            p.restore();
        }
        const QRectF clip = SketchPainter::versoClipRect(sheet, content, world);
        if (!clip.isEmpty() && needsInk(p, dirty, clip.adjusted(-8, -8, 8, 8))) {
            const bool leafOnRight = spec.creaseEdge == Qt::RightEdge;
            drawPaperclip(p, QPointF(leafOnRight ? 1.0 : visible.width() - 1.0, clip.center().y()),
                          leafOnRight, ready, occupied, hoverClip, time);
        }
    }

    if (sheet == spec.creaseSheet) {
        // Prominent binding crease spine on C (supports either LeftEdge or RightEdge).
        const bool onLeft = spec.creaseEdge == Qt::LeftEdge;
        const qreal spineX = onLeft ? 0.0 : visible.width() - 12.0;
        const QRectF spineRect(spineX, 0.0, 12.0, visible.height());
        if (needsInk(p, dirty, spineRect.adjusted(onLeft ? -4 : -16, 0, onLeft ? 16 : 4, 0))) {
            p.save();
            QLinearGradient shade(onLeft ? spineRect.left() : spineRect.right(), 0,
                                  onLeft ? spineRect.right() : spineRect.left(), 0);
            shade.setColorAt(0.0, QColor(148, 92, 68, aligned ? 68 : 44));
            shade.setColorAt(1.0, QColor(148, 92, 68, 0));
            p.fillRect(spineRect, shade);

            const QColor lineColor = occupied ? Pencil::red
                : (ready ? Pencil::mint.darker(110) : QColor(168, 72, 56, 195));
            QPen creaseLine(lineColor, aligned ? 1.85 : 1.4, Qt::DashLine, Qt::RoundCap);
            creaseLine.setDashPattern({5.5, 4.0});
            p.setPen(creaseLine);
            const qreal mainX = onLeft ? 3.5 : visible.width() - 3.5;
            const qreal subX = onLeft ? 7.0 : visible.width() - 7.0;
            p.drawLine(QPointF(mainX, 6.0), QPointF(mainX, visible.height() - 6.0));
            p.setPen(QPen(QColor(lineColor.red(), lineColor.green(), lineColor.blue(), 110), 0.85));
            p.drawLine(QPointF(subX, 10.0), QPointF(subX, visible.height() - 10.0));
            for (qreal y = 24.0; y < visible.height() - 20.0; y += 28.0)
                p.drawLine(QPointF(onLeft ? 1.0 : visible.width() - 8.5, y),
                           QPointF(onLeft ? 8.5 : visible.width() - 1.0, y));
            p.restore();
        }
        const QRectF clip = SketchPainter::versoClipRect(sheet, content, world);
        if (!clip.isEmpty() && needsInk(p, dirty, clip.adjusted(onLeft ? -8 : -24, -8, onLeft ? 22 : 8, 8))) {
            drawPaperclip(p, QPointF(onLeft ? 1.0 : visible.width() - 1.0, clip.center().y()),
                          onLeft, ready, occupied, hoverClip, time);
            if (ready || occupied) {
                const QRectF tag(onLeft ? 16.0 : visible.width() - 33.0, clip.center().y() - 9.0, 17.0, 18.0);
                p.save();
                p.setBrush(occupied ? QColor(252, 236, 234, 240) : QColor(238, 250, 247, 242));
                p.setPen(QPen(occupied ? Pencil::red : Pencil::mint.darker(115), 1.1));
                p.drawRoundedRect(tag, 3.5, 3.5);
                letter(p, occupied ? PaperCopy::quitIcon : QStringView(u"F"), 11.0,
                       tag.adjusted(1.5, 1.5, -1.5, -1.5),
                       occupied ? Pencil::red : Pencil::mint.darker(125), Qt::AlignCenter);
                p.restore();
            }
        }
    }
}

void drawLinkageLayer(QPainter &p, Sheet sheet, const QRectF &content, const WorldSimulation &world,
                      const QRegion &dirty)
{
    if (!world.level().linkage || sheet != world.level().linkage->sheet)
        return;
    const auto &spec = *world.level().linkage;
    const auto &state = world.linkage();
    const auto &page = world.level().page(sheet);
    const QPointF offset = world.paper(sheet).worldOrigin - content.topLeft();
    const QRectF visible(QPointF(), content.size());
    if (!needsInk(p, dirty, visible))
        return;

    QRectF g1Rect;
    QRectF g2Rect;
    QRectF p1Rect;
    for (const auto &g : page.gates) {
        if (g.buttonId == spec.highGateId)
            g1Rect = g.rect.translated(offset);
        else if (g.buttonId == spec.lowGateId)
            g2Rect = g.rect.translated(offset);
    }
    for (const auto &b : page.buttons) {
        if (b.id == spec.sourceButtonId)
            p1Rect = b.rect.translated(offset);
    }

    const QPointF base = spec.leverAnchor + offset;
    const bool toggled = state.toggled;
    const bool near = world.linkagePlayerNear();
    const bool p1Down = world.pressed(spec.sourceButtonId);
    const qreal time = world.time();
    const qreal pulse = 0.6 + 0.4 * qSin(time * 6.0);

    p.save();
    // 1. P1 -> G1 dashed pressure-plate ink conduit along the left wall.
    if (!p1Rect.isEmpty() && !g1Rect.isEmpty()) {
        const QColor p1Wire = (p1Down && !toggled) ? Pencil::mint
            : (p1Down ? QColor(186, 128, 52, 165) : QColor(126, 108, 88, 115));
        QPen wirePen(p1Wire, (p1Down && !toggled) ? 1.55 : 1.05, Qt::DashLine, Qt::RoundCap);
        wirePen.setDashPattern({4.0, 3.5});
        p.setPen(wirePen);
        p.setBrush(Qt::NoBrush);
        QPainterPath conduit;
        conduit.moveTo(p1Rect.center().x(), p1Rect.bottom() + 2.0);
        conduit.lineTo(116.0 + offset.x(), p1Rect.bottom() + 2.0);
        conduit.lineTo(116.0 + offset.x(), g1Rect.top() + 12.0);
        conduit.lineTo(g1Rect.left() - 2.0, g1Rect.top() + 12.0);
        p.drawPath(conduit);
    }

    // 2. Visible mechanical linkage rods connecting Lever L <-> G1 top clamp <-> G2 low hoist.
    const QPointF pivot = base + QPointF(0.0, -5.0);
    const QPointF elbow(pivot.x(), 12.0 + offset.y());
    const QPointF g1Pulley(g1Rect.center().x(), 12.0 + offset.y());
    const QPointF g2Top(g2Rect.center().x(), g2Rect.top());
    const QColor rodColor = toggled ? Pencil::mint.darker(115) : QColor(128, 72, 54, 205);

    p.setPen(QPen(QColor(86, 68, 52, 185), 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.drawLine(pivot, elbow);
    p.drawLine(elbow, g1Pulley);
    // Vertical rod passing down the central divider spine from G1 header to G2 top.
    p.setPen(QPen(rodColor, toggled ? 1.9 : 1.35, Qt::SolidLine, Qt::RoundCap));
    p.drawLine(g1Pulley + QPointF(3.5, 0.0), g2Top + QPointF(3.5, -2.0));

    // Pulley wheels at elbow and above G1.
    for (const QPointF &pt : {elbow, g1Pulley}) {
        p.setBrush(QColor("#EFE4D0"));
        p.setPen(QPen(Pencil::graphite, 1.15));
        p.drawEllipse(pt, 3.6, 3.6);
    }

    // Visible counterweight clamp on G1 when toggled (locks G1 closed) vs raised weight when untoggled.
    if (!g1Rect.isEmpty()) {
        const qreal clampY = toggled ? (g1Rect.top() + 2.0) : (g1Rect.top() - 7.0);
        const QRectF clamp(g1Rect.left() - 3.0, clampY, g1Rect.width() + 6.0, 6.5);
        p.setBrush(toggled ? QColor(196, 68, 56, 220) : QColor(168, 148, 122, 180));
        p.setPen(QPen(Pencil::graphite, 1.05));
        p.drawRoundedRect(clamp, 1.5, 1.5);
    }
    // Visible hoist collar on G2 when toggled (lifts G2 open).
    if (!g2Rect.isEmpty()) {
        const QRectF collar(g2Rect.left() - 2.0, g2Rect.top() - 4.0, g2Rect.width() + 4.0, 5.5);
        p.setBrush(toggled ? QColor(47, 158, 143, 225) : QColor(156, 134, 108, 175));
        p.setPen(QPen(Pencil::graphite, 1.0));
        p.drawRoundedRect(collar, 1.5, 1.5);
    }

    // 3. Lever pedestal & tilting handle at base.
    const QRectF plinth(base.x() - 12.0, base.y() - 6.0, 24.0, 6.0);
    p.setBrush(QColor("#D9CBB4"));
    p.setPen(QPen(Pencil::graphite, 1.15));
    p.drawRoundedRect(plinth, 2.0, 2.0);

    const qreal angleDeg = toggled ? 32.0 : -32.0;
    const qreal rad = qDegreesToRadians(angleDeg);
    const QPointF tip = pivot + QPointF(qSin(rad) * 24.0, -qCos(rad) * 24.0);
    p.setPen(QPen(Pencil::graphite, 2.4, Qt::SolidLine, Qt::RoundCap));
    p.drawLine(pivot, tip);
    p.setBrush(toggled ? Pencil::mint : Pencil::red);
    p.setPen(QPen(Pencil::graphite, 1.15));
    p.drawEllipse(tip, 4.2, 4.2);

    if (state.toggleFeedback > 0.01) {
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(toggled ? 47 : 196, toggled ? 158 : 134, toggled ? 143 : 44,
                             qRound(190 * state.toggleFeedback)), 1.8));
        p.drawEllipse(tip, 6.0 + (1.0 - state.toggleFeedback) * 10.0,
                      6.0 + (1.0 - state.toggleFeedback) * 10.0);
    }

    // 4. Crisp miniature labels G1 / G2 / P1 and [E] proximity badge.
    if (!g1Rect.isEmpty())
        letter(p, QStringLiteral("G1"), 9.5, QRectF(g1Rect.left() - 22.0, g1Rect.top() + 2.0, 20.0, 12.0),
               toggled ? Pencil::red : QColor(88, 70, 54, 210), Qt::AlignRight | Qt::AlignVCenter);
    if (!g2Rect.isEmpty())
        letter(p, QStringLiteral("G2"), 9.5, QRectF(g2Rect.right() + 3.0, g2Rect.top() + 4.0, 20.0, 12.0),
               toggled ? Pencil::mint.darker(120) : QColor(88, 70, 54, 210), Qt::AlignLeft | Qt::AlignVCenter);
    if (!p1Rect.isEmpty())
        letter(p, QStringLiteral("P1"), 9.5, QRectF(p1Rect.left() - 22.0, p1Rect.top() - 4.0, 20.0, 12.0),
               p1Down ? Pencil::mint.darker(120) : QColor(88, 70, 54, 210), Qt::AlignRight | Qt::AlignVCenter);

    const QRectF eBadge(base.x() - 10.0, base.y() - 44.0, 20.0, 16.0);
    p.setBrush(near ? QColor(238, 250, 247, qRound(225 + 25 * pulse)) : QColor(250, 244, 230, 195));
    p.setPen(QPen(near ? Pencil::mint.darker(115) : QColor(112, 92, 70, 145), near ? 1.35 : 0.9));
    p.drawRoundedRect(eBadge, 3.5, 3.5);
    letter(p, QStringLiteral("E"), 10.5, eBadge.adjusted(1.5, 1.5, -1.5, -1.5),
           near ? Pencil::mint.darker(125) : QColor(96, 78, 58, 195), Qt::AlignCenter);
    p.restore();
}

void drawInkPageLayer(QPainter &p, Sheet sheet, const QRectF &content, const WorldSimulation &world,
                      RenderCache *cache, qreal scale, const QRegion &dirty)
{
    if (!world.level().inkPuzzle)
        return;
    const auto &spec = *world.level().inkPuzzle;
    const auto &ink = world.ink();
    const QPointF offset = world.paper(sheet).worldOrigin - content.topLeft();
    const QRectF visible(QPointF(), content.size());
    const qreal time = world.time();

    if (spec.freeStamp) {
        drawSeamRegistrationTicks(p, sheet, visible, offset, world, dirty);
        drawFixedBindingMarks(p, sheet, visible, world, dirty);
        if (isInkTutorial(world.level()) && !world.completed()) {
            const bool docked = inkTutorialDocked(world);
            const qreal pulse = 0.55 + 0.45 * qSin(time * 5.2);
            if (!ink.hasCarry && !ink.stamped) {
                if (!docked) {
                    p.save();
                    const QColor guide(214, 142, 42, qRound(140 + 85 * pulse));
                    if (sheet == Sheet::West) {
                        const QRectF edgeMark = QRectF(402, 18, 18, 70).translated(offset);
                        p.fillRect(edgeMark, QColor(232, 168, 56, qRound(26 + 24 * pulse)));
                        p.setPen(QPen(guide, 2.2, Qt::DashLine, Qt::RoundCap));
                        p.drawLine(QPointF(edgeMark.right() - 2.0, edgeMark.top()),
                                   QPointF(edgeMark.right() - 2.0, edgeMark.bottom()));
                    } else if (sheet == Sheet::East) {
                        const QRectF barMark = QRectF(0, 68, 108, 20).translated(offset);
                        p.fillRect(barMark, QColor(232, 168, 56, qRound(26 + 24 * pulse)));
                        const qreal shift = qSin(time * 5.2) * 3.5;
                        const QPointF tip(12.0 - shift, 52.0 + offset.y());
                        p.setPen(QPen(guide, 2.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                        p.drawLine(tip + QPointF(24.0, 0), tip);
                        p.drawPolyline(QPolygonF{tip + QPointF(8.0, -6.0), tip, tip + QPointF(8.0, 6.0)});
                    }
                    p.restore();
                } else {
                    // Highlight the joined West+East ┗ region for Step 2 tracing.
                    p.save();
                    const QColor guide(214, 142, 42, qRound(145 + 80 * pulse));
                    QPen dashPen(guide, 1.8, Qt::DashLine, Qt::RoundCap);
                    dashPen.setDashPattern({5.0, 4.0});
                    dashPen.setDashOffset(-std::fmod(time * 20.0, 9.0));
                    p.setPen(dashPen);
                    p.setBrush(QColor(232, 168, 56, qRound(24 + 22 * pulse)));
                    if (sheet == Sheet::West)
                        p.drawRect(QRectF(402, 16, 18, 72).translated(offset));
                    else if (sheet == Sheet::East)
                        p.drawRect(QRectF(0, 68, 106, 20).translated(offset));
                    p.restore();
                }
            } else if (ink.hasCarry && !ink.stamped && sheet == Sheet::West) {
                // Soft, non-restrictive suggested ┗ stamp zone in West (Step 3).
                p.save();
                const QColor hint(47, 158, 143, qRound(110 + 75 * pulse));
                QPen dashPen(hint, 1.5, Qt::DashLine, Qt::RoundCap);
                dashPen.setDashPattern({5.0, 4.0});
                p.setPen(dashPen);
                p.setBrush(QColor(47, 158, 143, qRound(16 + 16 * pulse)));
                p.drawRect(QRectF(136, 118, 16, 68).translated(offset));
                p.drawRect(QRectF(152, 170, 96, 16).translated(offset));
                p.restore();
            }
        }
        if (ink.stamped && sheet == ink.stampedSheet) {
            const QRectF bounds = ink.stampedLocalRect.translated(offset);
            if (visible.intersects(bounds.adjusted(-16, -16, 16, 16))
                && needsInk(p, dirty, bounds.adjusted(-20, -20, 20, 20))) {
                p.save();
                for (qsizetype i = 0; i < ink.stampedPieces.size(); ++i) {
                    const QRectF rect = ink.stampedPieces[i].translated(offset);
                    Pencil::platformSurface(p, rect, 487 + quint32(i) * 31, Pencil::graphite, false);
                    Pencil::platformOutline(p, rect, time, 487 + quint32(i) * 31, Pencil::graphite);
                    p.setPen(Qt::NoPen);
                    p.setBrush(QColor(47, 158, 143, 175));
                    p.drawEllipse(rect.topLeft() + QPointF(3.5, 3.5), 1.5, 1.5);
                    p.drawEllipse(rect.bottomRight() + QPointF(-3.5, -3.5), 1.5, 1.5);
                }
                if (ink.stampFeedback > 0.01) {
                    for (const QRectF &piece : ink.stampedPieces)
                        p.fillRect(piece.translated(offset).adjusted(-2, -2, 2, 2),
                                   QColor(47, 158, 143, qRound(78 * ink.stampFeedback)));
                    drawCornerBrackets(p, bounds.adjusted(-5, -5, 5, 5), 8.0,
                                       QColor(47, 158, 143, qRound(225 * ink.stampFeedback)), 2.0);
                }
                p.restore();
            }
        }
        if (ink.hasCarry && world.inkFreeTargetSheet() == sheet) {
            const bool aligned = world.inkTargetAligned();
            const bool blocked = aligned && world.inkTargetBlocked();
            const qreal pulse = 0.65 + 0.35 * qSin(time * 6.5);
            if (aligned) {
                p.save();
                const QColor border = blocked ? Pencil::red : Pencil::mint;
                QPen ghostPen(border, 1.8, Qt::DashLine, Qt::RoundCap, Qt::RoundJoin);
                ghostPen.setDashPattern({5.0, 4.0});
                ghostPen.setDashOffset(-std::fmod(time * 22.0, 9.0));
                for (const QRectF &worldPiece : world.inkCarryWorldRects()) {
                    const QRectF localPiece = worldPiece.translated(-content.topLeft());
                    p.fillRect(localPiece, blocked ? QColor(217, 75, 67, qRound(38 + 20 * pulse))
                                                   : QColor(47, 158, 143, qRound(36 + 22 * pulse)));
                    p.setPen(ghostPen);
                    p.setBrush(Qt::NoBrush);
                    p.drawRect(localPiece.adjusted(0.8, 0.8, -0.8, -0.8));
                }
                p.restore();
            }
        }
        return;
    }

    if (spec.cropTemplate) {
        drawSeamRegistrationTicks(p, sheet, visible, offset, world, dirty);
        drawFixedBindingMarks(p, sheet, visible, world, dirty);
        if (sheet == spec.sourceSheet) {
            const QRectF visibleTmpl = world.inkTemplateWorldRect().translated(-content.topLeft());
            if (!visibleTmpl.isEmpty() && visible.intersects(visibleTmpl.adjusted(-10, -10, 10, 10))
                && needsInk(p, dirty, visibleTmpl.adjusted(-12, -12, 12, 12))) {
                const bool canCapture = world.inkCanCapture();
                p.save();
                if (canCapture) {
                    p.fillRect(visibleTmpl.adjusted(-4, -4, 4, 4), QColor(47, 158, 143, 42));
                    drawCornerBrackets(p, visibleTmpl.adjusted(-5, -5, 5, 5), 7.5, Pencil::mint, 1.8);
                } else {
                    drawCornerBrackets(p, visibleTmpl.adjusted(-4, -4, 4, 4), 7.0,
                                       ink.hasCarry ? QColor(118, 92, 64, 110) : QColor(47, 158, 143, 185), 1.45);
                }
                if (spec.shortGuideWidth > 0.0) {
                    const qreal cutX = spec.templateRect.left() + spec.shortGuideWidth + offset.x();
                    if (cutX > visibleTmpl.left() + 8.0 && cutX < visibleTmpl.right() - 8.0) {
                        QPen cutPen(QColor(186, 68, 54, 155), 1.25, Qt::DashLine, Qt::RoundCap);
                        cutPen.setDashPattern({3.0, 3.0});
                        p.setPen(cutPen);
                        p.drawLine(QPointF(cutX, visibleTmpl.top() - 5.0), QPointF(cutX, visibleTmpl.bottom() + 5.0));
                    }
                }
                if (ink.captureFeedback > 0.01) {
                    p.setBrush(Qt::NoBrush);
                    p.setPen(QPen(QColor(232, 168, 56, qRound(185 * ink.captureFeedback)), 2.2));
                    p.drawRect(visibleTmpl.adjusted(-4, -4, 4, 4));
                }
                p.restore();
            }
        }
        if (sheet == spec.targetSheet) {
            const QRectF fullSlot = spec.targetRect.translated(offset);
            const QRectF activeWorld = world.inkTargetWorldRect();
            const QRectF active = activeWorld.translated(-content.topLeft());
            const bool aligned = ink.hasCarry && world.inkTargetAligned();
            const bool blocked = aligned && world.inkTargetBlocked();
            const qreal pulse = 0.65 + 0.35 * qSin(time * 6.5);
            if (visible.intersects(fullSlot.adjusted(-16, -16, 16, 16))
                && needsInk(p, dirty, fullSlot.adjusted(-20, -20, 20, 20))) {
                p.save();
                // Draw faint base slot guide across the entire gap.
                p.fillRect(fullSlot, QColor(112, 92, 70, ink.stamped ? 10 : 20));
                if (!ink.stamped) {
                    p.save();
                    p.setClipRect(fullSlot, Qt::IntersectClip);
                    p.setPen(QPen(QColor(112, 92, 70, 56), 0.75, Qt::SolidLine, Qt::RoundCap));
                    for (qreal x = fullSlot.left() - fullSlot.height(); x < fullSlot.right() + 4; x += 8.0)
                        p.drawLine(QPointF(x, fullSlot.bottom() + 1), QPointF(x + fullSlot.height() + 2, fullSlot.top() - 1));
                    p.restore();
                }
                QPen baseDash(QColor(78, 62, 46, ink.stamped ? 96 : 185), 1.4, Qt::DashLine, Qt::RoundCap, Qt::RoundJoin);
                baseDash.setDashPattern({6.0, 4.0});
                p.setPen(baseDash);
                p.setBrush(Qt::NoBrush);
                p.drawRect(fullSlot.adjusted(0.8, 0.8, -0.8, -0.8));
                drawCornerBrackets(p, fullSlot.adjusted(-3.5, -3.5, 3.5, 3.5), 6.0,
                                   QColor(112, 92, 70, ink.stamped ? 90 : 145), 1.05);
                if (spec.shortGuideWidth > 0.0) {
                    const qreal notchX = (spec.alignRight ? (fullSlot.right() - spec.shortGuideWidth)
                                                          : (fullSlot.left() + spec.shortGuideWidth));
                    QPen notchPen(QColor(47, 158, 143, 145), 1.25, Qt::DashLine, Qt::RoundCap);
                    notchPen.setDashPattern({3.0, 3.0});
                    p.setPen(notchPen);
                    p.drawLine(QPointF(notchX, fullSlot.top() - 4.0), QPointF(notchX, fullSlot.bottom() + 4.0));
                }
                if (ink.stamped) {
                    const QRectF stampedRect = ink.stampedLocalRect.translated(offset);
                    Pencil::platformSurface(p, stampedRect, 487, Pencil::graphite, false);
                    Pencil::platformOutline(p, stampedRect, time, 487, Pencil::graphite);
                    if (ink.stampFeedback > 0.01) {
                        p.fillRect(stampedRect.adjusted(-4, -4, 4, 4), QColor(47, 158, 143, qRound(76 * ink.stampFeedback)));
                        drawCornerBrackets(p, stampedRect.adjusted(-5, -5, 5, 5), 8.0,
                                           QColor(47, 158, 143, qRound(225 * ink.stampFeedback)), 2.0);
                    } else {
                        p.setPen(Qt::NoPen);
                        p.setBrush(QColor(47, 158, 143, 165));
                        p.drawEllipse(stampedRect.topLeft() + QPointF(3.5, 3.5), 1.6, 1.6);
                        p.drawEllipse(stampedRect.topRight() + QPointF(-3.5, 3.5), 1.6, 1.6);
                        p.drawEllipse(stampedRect.bottomLeft() + QPointF(3.5, -3.5), 1.4, 1.4);
                        p.drawEllipse(stampedRect.bottomRight() + QPointF(-3.5, -3.5), 1.4, 1.4);
                    }
                }
                if (aligned && !active.isEmpty()) {
                    if (!blocked) {
                        p.fillRect(active.adjusted(-4, -4, 4, 4), QColor(47, 158, 143, qRound(30 + 22 * pulse)));
                        p.fillRect(active, QColor(47, 158, 143, qRound(48 + 26 * pulse)));
                    } else {
                        p.fillRect(active.adjusted(-3, -3, 3, 3), QColor(217, 75, 67, qRound(44 + 24 * pulse)));
                    }
                    const QColor border = blocked ? Pencil::red : Pencil::mint;
                    QPen activeDash(border, 2.1, Qt::DashLine, Qt::RoundCap, Qt::RoundJoin);
                    activeDash.setDashPattern({6.0, 4.0});
                    activeDash.setDashOffset(-std::fmod(time * 24.0, 10.0));
                    p.setPen(activeDash);
                    p.setBrush(Qt::NoBrush);
                    p.drawRect(active.adjusted(0.8, 0.8, -0.8, -0.8));
                    drawCornerBrackets(p, active.adjusted(-3.5, -3.5, 3.5, 3.5), 6.5, border, 1.75);
                    if (blocked) {
                        const QPointF c = active.center();
                        p.setPen(QPen(Pencil::red, 2.0, Qt::SolidLine, Qt::RoundCap));
                        p.drawLine(c + QPointF(-5, -5), c + QPointF(5, 5));
                        p.drawLine(c + QPointF(5, -5), c + QPointF(-5, 5));
                    }
                } else if (ink.rejectFeedback > 0.01 && ink.lastAction == InkAction::BlockedByBody && !active.isEmpty()) {
                    p.fillRect(active, QColor(217, 75, 67, qRound(60 * ink.rejectFeedback)));
                }
                p.restore();
            }
        }
        return;
    }

    if (!spec.alternateTarget.isEmpty()) {
        drawSeamRegistrationTicks(p, sheet, visible, offset, world, dirty);
    drawFixedBindingMarks(p, sheet, visible, world, dirty);
        if (sheet != spec.targetSheet)
            return;
        const auto origin = world.paper(sheet).worldOrigin;
        const auto active = world.inkTargetWorldRect().translated(-origin);
        const bool aligned = ink.hasCarry && world.inkTargetAligned();
        const bool blocked = aligned && world.inkTargetBlocked();
        const qreal pulse = 0.65 + 0.35 * qSin(time * 6.5);
        for (const auto &slot : {spec.targetRect, spec.alternateTarget}) {
            const auto rect = slot.translated(offset);
            if (!visible.intersects(rect.adjusted(-12, -12, 12, 12))
                || !needsInk(p, dirty, rect.adjusted(-18, -18, 18, 18)))
                continue;
            const bool printed = ink.stamped && slot == ink.stampedLocalRect;
            const bool ready = aligned && slot == active;
            p.save();
            if (printed) {
                Pencil::platformSurface(p, rect, 487, Pencil::graphite, false);
                Pencil::platformOutline(p, rect, time, 487, Pencil::graphite);
                if (ink.stampFeedback > 0.01) {
                    p.fillRect(rect.adjusted(-4, -4, 4, 4), QColor(47, 158, 143, qRound(76 * ink.stampFeedback)));
                    drawCornerBrackets(p, rect.adjusted(-5, -5, 5, 5), 8.0,
                                       QColor(47, 158, 143, qRound(225 * ink.stampFeedback)), 2.0);
                } else {
                    p.setPen(Qt::NoPen);
                    p.setBrush(QColor(47, 158, 143, 150));
                    p.drawEllipse(rect.topLeft() + QPointF(3.5, 3.5), 1.6, 1.6);
                    p.drawEllipse(rect.topRight() + QPointF(-3.5, 3.5), 1.6, 1.6);
                }
            } else {
                if (ready && !blocked) {
                    p.fillRect(rect.adjusted(-4, -4, 4, 4), QColor(47, 158, 143, qRound(30 + 22 * pulse)));
                    p.fillRect(rect, QColor(47, 158, 143, qRound(48 + 26 * pulse)));
                } else if (ready && blocked) {
                    p.fillRect(rect.adjusted(-3, -3, 3, 3), QColor(217, 75, 67, qRound(44 + 24 * pulse)));
                } else if (ink.rejectFeedback > 0.01 && ink.lastAction == InkAction::BlockedByBody && slot == active) {
                    p.fillRect(rect, QColor(217, 75, 67, qRound(60 * ink.rejectFeedback)));
                } else {
                    p.fillRect(rect, QColor(112, 92, 70, 22));
                }

                p.save();
                p.setClipRect(rect, Qt::IntersectClip);
                const QColor hatch = (ready && blocked) ? QColor(217, 75, 67, 118)
                    : (ready ? QColor(47, 158, 143, 128) : QColor(112, 92, 70, 62));
                p.setPen(QPen(hatch, 0.75, Qt::SolidLine, Qt::RoundCap));
                for (qreal x = rect.left() - rect.height(); x < rect.right() + 4; x += 7.5)
                    p.drawLine(QPointF(x, rect.bottom() + 1), QPointF(x + rect.height() + 2, rect.top() - 1));
                p.restore();

                const QColor border = (ready && blocked) ? Pencil::red
                    : (ready ? Pencil::mint : QColor(78, 62, 46, 200));
                QPen dash(border, ready ? 2.1 : 1.55, Qt::DashLine, Qt::RoundCap, Qt::RoundJoin);
                dash.setDashPattern({6.0, 4.0});
                if (ready)
                    dash.setDashOffset(-std::fmod(time * 24.0, 10.0));
                p.setPen(dash);
                p.setBrush(Qt::NoBrush);
                p.drawRect(rect.adjusted(0.8, 0.8, -0.8, -0.8));
                drawCornerBrackets(p, rect.adjusted(-3.5, -3.5, 3.5, 3.5), 6.0,
                                   ready ? border : QColor(112, 92, 70, 145), ready ? 1.7 : 1.05);
                if (ready && blocked) {
                    const QPointF c = rect.center();
                    p.setPen(QPen(Pencil::red, 2.0, Qt::SolidLine, Qt::RoundCap));
                    p.drawLine(c + QPointF(-5, -5), c + QPointF(5, 5));
                    p.drawLine(c + QPointF(5, -5), c + QPointF(-5, 5));
                }
            }
            p.restore();
        }
        const QRectF sample = spec.templateRect.translated(offset);
        if (visible.intersects(sample.adjusted(-8, -8, 8, 8)) && needsInk(p, dirty, sample.adjusted(-8, -8, 8, 8))) {
            const bool canCapture = world.inkCanCapture();
            if (canCapture) {
                p.fillRect(sample.adjusted(-4, -4, 4, 4), QColor(232, 168, 56, 44));
                drawCornerBrackets(p, sample.adjusted(-5, -5, 5, 5), 7.5, Pencil::mint, 1.8);
            } else {
                drawCornerBrackets(p, sample.adjusted(-4, -4, 4, 4), 7.0,
                                   ink.hasCarry ? QColor(118, 92, 64, 110) : QColor(178, 122, 42, 185), 1.45);
            }
            if (ink.captureFeedback > 0.01) {
                p.setBrush(Qt::NoBrush);
                p.setPen(QPen(QColor(232, 168, 56, qRound(185 * ink.captureFeedback)), 2.2));
                p.drawRect(sample.adjusted(-4, -4, 4, 4));
            }
        }
        return;
    }
    if (sheet == spec.sourceSheet && sheet == spec.targetSheet) {
        const QRectF tmpl = spec.templateRect.translated(offset);
        const QRectF target = spec.targetRect.translated(offset);
        const QRectF guideBounds(tmpl.right() - 4, tmpl.top() - 4,
                                 qMax(1.0, target.left() - tmpl.right() + 12),
                                 qMax(1.0, target.bottom() - tmpl.top() + 8));
        if (visible.intersects(guideBounds) && needsInk(p, dirty, guideBounds)) {
            const QPointF start(tmpl.right() + 12, tmpl.center().y() + 2);
            const QPointF end(target.left() - 12, target.center().y() - 6);
            QPainterPath curve(start);
            curve.cubicTo(start.x() + 62, start.y() + 6, end.x() - 56, end.y() - 46, end.x(), end.y());
            const QColor arrowColor = ink.stamped ? QColor(118, 92, 64, 42)
                : (ink.hasCarry ? QColor(47, 158, 143, 188) : QColor(118, 92, 64, 78));
            p.fillPath(graphiteInk(curve, 1.45, true), arrowColor);
            p.fillPath(graphiteInk(arrowHead(end, end + QPointF(-10, -4), end + QPointF(-3, -11)), 1.5), arrowColor);
        }
    }

    if (sheet == spec.sourceSheet) {
        const QRectF tmpl = spec.templateRect.translated(offset);
        const QRectF area = tmpl.adjusted(-16, -26, 16, 16);
        if (visible.intersects(area) && needsInk(p, dirty, area)) {
            const bool ready = world.inkCanCapture();
            if (!ink.stamped) {
                if (ready) {
                    p.fillRect(tmpl.adjusted(-4, -4, 4, 4), QColor(232, 168, 56, 48));
                    drawCornerBrackets(p, tmpl.adjusted(-5, -5, 5, 5), 8.0, Pencil::mint, 1.8);
                } else {
                    const QColor bracketColor = ink.hasCarry ? QColor(118, 92, 64, 92) : QColor(178, 122, 42, 185);
                    drawCornerBrackets(p, tmpl.adjusted(-4, -4, 4, 4), 7.0, bracketColor, 1.45);
                }
            }
            if (ink.captureFeedback > 0.01) {
                p.setBrush(Qt::NoBrush);
                p.setPen(QPen(QColor(232, 168, 56, qRound(185 * ink.captureFeedback)), 2.2));
                p.drawRect(tmpl.adjusted(-4, -4, 4, 4));
            }
            drawStepBadge(p, QPointF(tmpl.left(), tmpl.top() - 22),
                          (ink.hasCarry || ink.stamped) ? PaperCopy::complete : QStringView(u"1"),
                          ink.hasCarry || ink.stamped, ready || (!ink.hasCarry && !ink.stamped));
        }
    }

    if (sheet == spec.targetSheet) {
        const QRectF target = spec.targetRect.translated(offset);
        const QRectF area = target.adjusted(-18, -26, 18, 18);
        if (visible.intersects(area) && needsInk(p, dirty, area)) {
            if (ink.stamped) {
                const QRectF board(QPointF(), spec.targetRect.size());
                const QRectF bounds = board.adjusted(-14, -14, 14, 14);
                drawObject(p, cache, visible, dirty, target.topLeft(), bounds,
                           {RenderLayer::Outline, quint64(world.level().number), sheet, board.size(),
                            Pencil::boilFrame(time), 100},
                           scale, [&](QPainter &targetPainter) {
                    if (cache) {
                        const QRectF surface = board.adjusted(-1, -1, 1, 7);
                        cache->sprite(targetPainter, {}, surface,
                                      {RenderLayer::Terrain, quint64(world.level().number), sheet, board.size(), 0, 100},
                                      0, [&](QPainter &raster) {
                            Pencil::platformSurface(raster, board, 487, Pencil::graphite, true);
                        });
                    } else {
                        Pencil::platformSurface(targetPainter, board, 487, Pencil::graphite, false);
                    }
                    Pencil::platformOutline(targetPainter, board, time, 487, Pencil::graphite);
                });
                if (ink.stampFeedback > 0.01) {
                    p.fillRect(target.adjusted(-4, -4, 4, 4), QColor(47, 158, 143, qRound(76 * ink.stampFeedback)));
                    drawCornerBrackets(p, target.adjusted(-5, -5, 5, 5), 8.0,
                                       QColor(47, 158, 143, qRound(225 * ink.stampFeedback)), 2.0);
                } else {
                    p.setPen(Qt::NoPen);
                    p.setBrush(QColor(47, 158, 143, 150));
                    p.drawEllipse(target.topLeft() + QPointF(3.5, 3.5), 1.6, 1.6);
                    p.drawEllipse(target.topRight() + QPointF(-3.5, 3.5), 1.6, 1.6);
                    if (!world.completed() && !playerOnOrAboveStamped(world))
                        drawCornerBrackets(p, target.adjusted(-4, -4, 4, 4), 6.5, QColor(47, 158, 143, 165), 1.45);
                }
                drawStepBadge(p, QPointF(target.left(), target.top() - 22), PaperCopy::complete, true, false);
            } else {
                const bool aligned = world.inkTargetAligned();
                const bool blocked = aligned && world.inkTargetBlocked();
                const qreal pulse = 0.65 + 0.35 * qSin(time * 6.5);
                if (aligned && !blocked) {
                    p.fillRect(target.adjusted(-5, -5, 5, 5), QColor(47, 158, 143, qRound(34 + 24 * pulse)));
                    p.fillRect(target, QColor(47, 158, 143, qRound(52 + 28 * pulse)));
                } else if (blocked) {
                    p.fillRect(target.adjusted(-3, -3, 3, 3), QColor(217, 75, 67, qRound(48 + 26 * pulse)));
                } else if (ink.rejectFeedback > 0.01 && ink.lastAction == InkAction::BlockedByBody) {
                    p.fillRect(target, QColor(217, 75, 67, qRound(65 * ink.rejectFeedback)));
                } else {
                    p.fillRect(target, QColor(112, 92, 70, 22));
                }

                p.save();
                p.setClipRect(target, Qt::IntersectClip);
                const QColor hatch = blocked ? QColor(217, 75, 67, 118)
                    : (aligned ? QColor(47, 158, 143, 128) : QColor(112, 92, 70, 62));
                p.setPen(QPen(hatch, 0.75, Qt::SolidLine, Qt::RoundCap));
                for (qreal x = target.left() - target.height(); x < target.right() + 4; x += 7.5)
                    p.drawLine(QPointF(x, target.bottom() + 1), QPointF(x + target.height() + 2, target.top() - 1));
                p.restore();

                const QColor border = blocked ? Pencil::red : (aligned ? Pencil::mint : QColor(78, 62, 46, 205));
                QPen dash(border, aligned || blocked ? 2.1 : 1.65, Qt::DashLine, Qt::RoundCap, Qt::RoundJoin);
                dash.setDashPattern({6.0, 4.0});
                if (aligned)
                    dash.setDashOffset(-std::fmod(time * 24.0, 10.0));
                p.setPen(dash);
                p.setBrush(Qt::NoBrush);
                p.drawRect(target);
                drawCornerBrackets(p, target.adjusted(-3.5, -3.5, 3.5, 3.5), 6.5,
                                   aligned ? border : QColor(112, 92, 70, 150), aligned ? 1.7 : 1.1);
                if (blocked) {
                    const QPointF c = target.center();
                    p.setPen(QPen(Pencil::red, 2.0, Qt::SolidLine, Qt::RoundCap));
                    p.drawLine(c + QPointF(-5, -5), c + QPointF(5, 5));
                    p.drawLine(c + QPointF(5, -5), c + QPointF(-5, 5));
                }
                drawStepBadge(p, QPointF(target.left(), target.top() - 22), QStringView(u"2"), false,
                              ink.hasCarry && !blocked);
            }
        }
        if (const auto &flag = world.level().page(sheet).flag) {
            const QPointF badgePos = *flag + offset + QPointF(-28, -42);
            const QRectF badgeArea(badgePos - QPointF(4, 4), QSizeF(26, 24));
            if (visible.intersects(badgeArea) && needsInk(p, dirty, badgeArea)) {
                drawStepBadge(p, badgePos, world.completed() ? PaperCopy::complete : QStringView(u"3"),
                              world.completed(), ink.stamped && !world.completed());
            }
        }
    }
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
        if (level.goalStyle == GoalStyle::BridgeCorner || level.goalStyle == GoalStyle::CreaseCorner) {
            const QRectF bounds(anchor.x() - 22, anchor.y() - 42, 48, 48);
            if (visible.intersects(bounds) && needsInk(p, dirty, bounds)) {
                if (level.goalStyle == GoalStyle::CreaseCorner)
                    drawCreaseCornerGoal(p, anchor, time, world.completed());
                else
                    drawBridgeCornerGoal(p, anchor, time, world.completed());
            }
        } else {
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
        if (isTrace(s)) {
            p.setPen(QPen(Pencil::mint.darker(125), 0.8));
            p.setBrush(QColor(178, 228, 216, 130));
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
            const qreal top = button.center().y() - 21;
            drawStageThumbnail(target, QRectF(button.left() + 10, top, 76, 42),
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
               QRectF(button.left() + 98, button.top() + 12, 46, 30), Pencil::graphite,
               Qt::AlignLeft | Qt::AlignVCenter);
        p.save();
        p.setPen(QPen(highlighted ? QColor(186, 68, 54, 150) : QColor(122, 98, 76, 86), 1.0, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(button.left() + 98, button.bottom() - 12),
                   QPointF(button.left() + 144, button.bottom() - 12));
        p.restore();
        const QRectF tutorial = title.logicalTutorialButtonRect(i);
        if (!tutorial.isEmpty()) {
            const bool hot = title.tutorialHovered(i);
            const QRectF pill = tutorial.adjusted(1, 1.5, -1, -1.5);
            const qreal radius = pill.height() / 2;
            const qreal l = pill.left(), r = pill.right(), y = pill.center().y();
            const qreal t = pill.top(), b = pill.bottom();
            QPainterPath outline(QPointF(l + radius, t + 0.4));
            outline.cubicTo(l + radius + 9, t - 0.3, r - radius - 8, t, r - radius, t + 0.2);
            outline.cubicTo(r + 0.1, t + 0.2, r + 0.2, b - 0.5, r - radius, b - 0.3);
            outline.cubicTo(r - radius - 8, b, l + radius + 9, b - 0.2, l + radius, b);
            outline.cubicTo(l + 3.2, b, l, y + 5.5, l, y);
            outline.cubicTo(l, y - 5.5, l + 3.8, t + 0.5, l + radius, t + 0.4);
            outline.closeSubpath();

            p.save();
            p.setBrush(hot ? QColor("#F7E4D7") : QColor("#FCF2E4"));
            p.setPen(QPen(hot ? QColor(175, 71, 54, 220) : QColor(135, 101, 76, 135), hot ? 1.0 : 0.75));
            p.drawPath(outline);
            letter(p, PaperCopy::tutorial, 13.5, pill.adjusted(6, 2, -6, -2),
                   hot ? QColor("#933D30") : QColor("#735541"), Qt::AlignCenter);
            p.restore();
        }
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
        PaperCopy::chapters, PaperCopy::quit, PaperCopy::chapterHeading, PaperCopy::tutorial, PaperCopy::back,
        PaperCopy::complete, PaperCopy::homeIcon, PaperCopy::quitIcon, PaperCopy::resetIcon, PaperCopy::muteIcon,
        PaperCopy::pauseHeading, PaperCopy::pauseKey, PaperCopy::pauseMusicOn, PaperCopy::pauseMusicOff
    };
    for (const auto text : copy)
        if (!Handwriting::isSupported(text))
            return false;
    for (const auto text : PaperCopy::pauseActions)
        if (!Handwriting::isSupported(text))
            return false;
    return Handwriting::isSupported(Handwriting::repertoire());
}

QRectF SketchPainter::levelHeadingRect(const QSizeF &paperSize)
{
    const qreal buttonLeft = PaperWindow::cornerButton(paperSize, PaperWindow::cornerActions.front()).left();
    return QRectF(12, 7, qBound(0.0, buttonLeft - 22, 128.0), 18);
}

QRectF SketchPainter::levelBadgeRect(const LevelData &level, const QSizeF &paperSize)
{
    const auto heading = levelHeadingRect(paperSize);
    return badgeOutline(Handwriting::fitCached(stageCaption(level), 12.5, heading, Qt::AlignLeft | Qt::AlignVCenter), heading);
}

void SketchPainter::paintPauseCard(QPainter &p, const QSizeF &size, std::optional<PauseAction> hover, bool muted)
{
    p.save();
    p.setRenderHint(QPainter::Antialiasing);
    const QPolygonF edge{{4, 3.5}, {size.width() - 5, 2.5}, {size.width() - 4, size.height() - 6},
                         {3, size.height() - 5}, {4, 3.5}};
    QPainterPath paper;
    paper.addPolygon(edge);
    paper.closeSubpath();
    p.fillPath(paper.translated(1, 3), QColor(64, 49, 37, 47));
    p.fillPath(paper, Pencil::paper(Sheet::West));
    p.fillPath(paper, QColor(255, 252, 244, 95));
    Pencil::stroke(p, edge, 0, 751, QColor(84, 66, 49, 178), false);

    const QColor accent(166, 65, 49, 222);
    Pencil::stroke(p, {{17, 12}, {17.5, 21}}, 0, 752, accent, false);
    Pencil::stroke(p, {{22, 12}, {22, 21}}, 0, 753, accent, false);
    letter(p, PaperCopy::pauseHeading, 15, QRectF(31, 8, 70, 18), Pencil::graphite);
    letter(p, PaperCopy::pauseKey, 10.5, QRectF(size.width() - 50, 8, 31, 18), QColor(102, 83, 62),
           Qt::AlignRight | Qt::AlignVCenter);
    Pencil::stroke(p, {{13, 29}, {size.width() - 13, 28.5}}, 0, 754, accent, false);

    static_assert(PauseCard::actions.size() == PaperCopy::pauseActions.size());
    for (const auto action : PauseCard::actions) {
        const auto row = PauseCard::logicalButton(action);
        const bool hot = hover == action;
        if (hot) {
            p.fillRect(row.adjusted(0, 1, 0, -1), QColor(186, 68, 54, 25));
            const qreal x = row.left() + 4;
            Pencil::stroke(p, {{x, row.top() + 5}, {x + 0.5, row.bottom() - 5}}, 0, 755, accent, false);
        }
        if (action != PauseAction::Title)
            Pencil::stroke(p, {row.bottomLeft() + QPointF(0, -0.5), row.bottomRight()},
                           0, 756 + int(action), QColor(98, 76, 52, 56), false);
        const auto label = row.adjusted(10, 0, -42, 0);
        letter(p, PaperCopy::pauseActions[int(action)], 14, label, hot ? accent : Pencil::graphite);
        if (action == PauseAction::Music) {
            const QRectF status(row.right() - 32, row.center().y() - 7.5, 23, 15);
            const QColor ink = muted ? QColor(117, 92, 70) : QColor(39, 109, 97);
            const QColor fill = muted ? QColor(123, 100, 74, 24) : QColor(47, 158, 143, 34);
            p.setPen(QPen(ink, 0.65));
            p.setBrush(fill);
            p.drawRoundedRect(status, 3, 3);
            letter(p, muted ? PaperCopy::pauseMusicOff : PaperCopy::pauseMusicOn, 9.5, status, ink, Qt::AlignCenter);
        }
    }
    p.restore();
}

QRectF SketchPainter::versoClipRect(Sheet sheet, const QRectF &content, const WorldSimulation &world)
{
    if (!world.level().verso || content.isEmpty())
        return {};
    const auto &spec = *world.level().verso;
    if (sheet != spec.creaseSheet && !(sheet == spec.leafSheet && world.versoLeafAligned()))
        return {};
    const QRectF clip = world.versoClipWorldRect();
    if (clip.isEmpty())
        return {};
    return clip.translated(-content.topLeft()).intersected(QRectF(QPointF(), content.size()));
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
    if (world.level().inkPuzzle && world.ink().stamped) {
        const auto &spec = *world.level().inkPuzzle;
        const Sheet owner = spec.freeStamp ? world.ink().stampedSheet : spec.targetSheet;
        if (sheet == owner) {
            if (!world.ink().stampedPieces.isEmpty()) {
                for (const QRectF &piece : world.ink().stampedPieces)
                    dirty += outlineDamage(transform, piece.translated(origin - content.topLeft()), 14, 14);
            } else {
                dirty += outlineDamage(transform, world.ink().stampedLocalRect.translated(origin - content.topLeft()), 14, 14);
            }
        }
    }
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
    current.versoFlipped = world.level().verso && world.verso().flipped;
    const bool inkChanged = previous.inkPhase != current.inkPhase;

    if (isOverlay(sheet)) {
        // Keep diagonal gradient sampling continuous across one translucent native surface.
        add(local);
        return finish();
    }

    if (!vfx.shakeOffset().isNull() || vfx.pageTurnProgress() > 0.01) {
        add(local);
        return finish();
    }

    if (world.level().verso && sheet == world.level().verso->leafSheet
        && (previous.versoFlipped != current.versoFlipped || world.verso().flipFeedback > 0.01)) {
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
    if (page.flag) {
        if (world.level().goalStyle == GoalStyle::BridgeCorner || world.level().goalStyle == GoalStyle::CreaseCorner)
            add(QRectF(*page.flag + offset - QPointF(22, 42), QSizeF(48, 48)));
        else
            add(QRectF(*page.flag + offset - QPointF(13, 39), QSizeF(44, 47)));
    }
    if (world.occupies(world.player(), sheet))
        around(world.player().body.translated(-origin), 24);
    for (qsizetype i = 0; i < world.crateCount(); ++i) {
        const auto &crate = world.crate(i);
        const auto bounds = world.occupies(crate, sheet) ? crate.body.translated(-origin).adjusted(-10, -10, 10, 10) : QRectF();
        item(bounds, crate.gravityDir, crate.onGround);
    }
    if (world.level().inkPuzzle) {
        const auto &spec = *world.level().inkPuzzle;
        const auto &ink = world.ink();
        if (spec.freeStamp) {
            if (ink.stamped && sheet == ink.stampedSheet) {
                const QRectF stampedArea = ink.stampedLocalRect.translated(offset).adjusted(-18, -18, 18, 18);
                const int stampedPose = 1 | (qRound(ink.stampedLocalRect.x()) << 1)
                    | (qRound(ink.stampedLocalRect.y()) << 11)
                    | (qRound(ink.stampedLocalRect.width()) << 21)
                    | (qRound(ink.stampFeedback * 16) << 26);
                item(stampedArea, stampedPose);
                if (ink.stampFeedback > 0.01)
                    add(stampedArea);
            } else {
                item(QRectF(), 0);
            }
            if (ink.hasCarry && world.inkFreeTargetSheet() == sheet && world.inkTargetAligned()) {
                const QRectF ghostArea = world.inkCarryWorldRect().translated(-origin).adjusted(-16, -16, 16, 16);
                add(ghostArea);
            }
            if (isInkTutorial(world.level()) && !world.completed()) {
                if (!ink.hasCarry && !ink.stamped) {
                    if (sheet == Sheet::West)
                        add(QRectF(396, 12, 28, 82).translated(offset));
                    else if (sheet == Sheet::East)
                        add(QRectF(0, 36, 114, 58).translated(offset));
                } else if (ink.hasCarry && !ink.stamped && sheet == Sheet::West) {
                    add(QRectF(130, 112, 124, 80).translated(offset));
                }
            }
            if (sheet == Sheet::West) {
                const bool bridgeCorner = world.level().goalStyle == GoalStyle::BridgeCorner;
                const qreal w = qMin(bridgeCorner ? 260.0 : 312.0, qMax(140.0, local.width() - 28.0));
                const QRectF card((local.width() - w) * 0.5, 38.0, w, bridgeCorner ? 72.0 : 94.0);
                item(world.completed() ? card.adjusted(-8, -8, 8, 8) : QRectF(), world.completed() ? 1 : 0);
                if (isInkTutorial(world.level())) {
                    const qreal pw = qMin(312.0, qMax(148.0, local.width() - 28.0));
                    const QRectF prompt((local.width() - pw) * 0.5, 36.0, pw, 26.0);
                    const bool aligned = world.inkTargetAligned();
                    const bool blocked = aligned && world.inkTargetBlocked();
                    const int previewCount = qMin(3, int(world.inkPreviewCaptureWorldRects().size()));
                    const int promptPose = (ink.hasCarry ? 1 : 0) | (ink.stamped ? 2 : 0)
                        | (inkTutorialDocked(world) ? 4 : 0) | (aligned ? 8 : 0) | (blocked ? 16 : 0)
                        | (previewCount << 5) | (world.completed() ? 128 : 0)
                        | (vfx.bannerAlpha() > 0.01 ? 256 : 0);
                    item(world.completed() ? QRectF() : prompt.adjusted(-6, -6, 6, 6), promptPose);
                    if (!world.completed() && vfx.bannerAlpha() > 0.01)
                        add(prompt.adjusted(-6, -6, 6, 6));
                }
            }
        } else {
        if (spec.alternateTarget.isEmpty() && sheet == spec.sourceSheet && sheet == spec.targetSheet) {
            const QRectF tmpl = spec.templateRect.translated(offset);
            const QRectF target = spec.targetRect.translated(offset);
            const QRectF guide(tmpl.right() - 4, tmpl.top() - 4,
                               qMax(1.0, target.left() - tmpl.right() + 12),
                               qMax(1.0, target.bottom() - tmpl.top() + 8));
            item(guide, (ink.hasCarry ? 1 : 0) | (ink.stamped ? 2 : 0));
        }
        if (sheet == spec.sourceSheet) {
            const QRectF tmplArea = spec.templateRect.translated(offset).adjusted(-16, -26, 16, 16);
            const int tmplPose = (world.inkCanCapture() ? 1 : 0) | (ink.hasCarry ? 2 : 0)
                | (ink.stamped ? 4 : 0) | (qRound(ink.captureFeedback * 16) << 3)
                | (qRound(world.inkTemplateWorldRect().width()) << 8);
            item(tmplArea, tmplPose);
            if (ink.captureFeedback > 0.01)
                add(tmplArea);
        }
        if (sheet == spec.targetSheet) {
            const bool aligned = world.inkTargetAligned();
            const bool blocked = aligned && world.inkTargetBlocked();
            const QRectF targetArea = spec.targetRect.translated(offset).adjusted(-18, -26, 18, 18);
            if (!spec.alternateTarget.isEmpty()) {
                const QRectF altArea = spec.alternateTarget.translated(offset).adjusted(-18, -26, 18, 18);
                const int altPose = (ink.stamped && ink.stampedLocalRect == spec.alternateTarget ? 1 : 0)
                    | (world.inkTargetWorldRect() == spec.alternateTarget.translated(world.paper(sheet).worldOrigin) ? 2 : 0)
                    | (ink.stamped ? 4 : 0) | (aligned ? 8 : 0) | (blocked ? 16 : 0)
                    | (qRound(ink.stampFeedback * 16) << 5) | (qRound(ink.rejectFeedback * 16) << 10);
                item(altArea, altPose);
                if (aligned || ink.stampFeedback > 0.01 || ink.rejectFeedback > 0.01)
                    add(altArea);
            }
            if (sheet == Sheet::West && !world.level().westLiftLatch.isEmpty())
                item(QRectF(18, local.height() - 38, 65, 36),
                     world.pressed(world.level().westLiftLatch) ? 1 : 0);
            const int targetPose = (ink.stamped ? 1 : 0) | (ink.hasCarry ? 2 : 0)
                | (aligned ? 4 : 0) | (blocked ? 8 : 0)
                | (ink.stamped && ink.stampedLocalRect == spec.targetRect ? 16 : 0)
                | (int(ink.lastAction) << 5)
                | (qRound(ink.stampFeedback * 16) << 9) | (qRound(ink.rejectFeedback * 16) << 14)
                | (playerOnOrAboveStamped(world) ? (1 << 20) : 0)
                | (world.completed() ? (1 << 21) : 0)
                | (qRound(ink.stamped ? ink.stampedLocalRect.width() : 0.0) << 22);
            item(targetArea, targetPose);
            if (aligned || ink.stampFeedback > 0.01 || ink.rejectFeedback > 0.01)
                add(targetArea);
            if (isInkTutorial(world.level()) && page.flag) {
                const QRectF badgeArea(*page.flag + offset + QPointF(-32, -46), QSizeF(26, 24));
                item(badgeArea, (ink.stamped ? 1 : 0) | (world.completed() ? 2 : 0));
            }
        }
        if (sheet == Sheet::West) {
            const bool bridgeCorner = world.level().goalStyle == GoalStyle::BridgeCorner;
            const qreal w = qMin(bridgeCorner ? 260.0 : 312.0, qMax(140.0, local.width() - 28.0));
            const QRectF card((local.width() - w) * 0.5, 38.0, w, bridgeCorner ? 72.0 : 94.0);
            item(world.completed() ? card.adjusted(-8, -8, 8, 8) : QRectF(), world.completed() ? 1 : 0);
            if (isInkTutorial(world.level())) {
                const qreal pw = qMin(312.0, qMax(148.0, local.width() - 28.0));
                const QRectF prompt((local.width() - pw) * 0.5, 36.0, pw, 26.0);
                const bool aligned = world.inkTargetAligned();
                const bool blocked = aligned && world.inkTargetBlocked();
                const bool misaligned = ink.rejectFeedback > 0.01 && ink.lastAction == InkAction::Misaligned;
                const int promptPose = (ink.hasCarry ? 1 : 0) | (ink.stamped ? 2 : 0)
                    | (world.inkCanCapture() ? 4 : 0) | (aligned ? 8 : 0) | (blocked ? 16 : 0)
                    | (misaligned ? 32 : 0) | (playerOnOrAboveStamped(world) ? 64 : 0)
                    | (world.completed() ? 128 : 0) | (vfx.bannerAlpha() > 0.01 ? 256 : 0);
                item(world.completed() ? QRectF() : prompt.adjusted(-6, -6, 6, 6), promptPose);
                if (!world.completed() && vfx.bannerAlpha() > 0.01)
                    add(prompt.adjusted(-6, -6, 6, 6));
            }
        }
        }
    }
    if (world.level().verso) {
        const auto &spec = *world.level().verso;
        const auto &verso = world.verso();
        const bool aligned = world.versoLeafAligned();
        const bool occupied = aligned && world.versoLeafOccupied();
        if (sheet == spec.creaseSheet || sheet == spec.leafSheet) {
            const QRectF clip = SketchPainter::versoClipRect(sheet, content, world);
            const bool onLeft = spec.creaseEdge == Qt::LeftEdge;
            const QRectF clipArea = clip.isEmpty() ? QRectF()
                : clip.adjusted(onLeft ? -10 : -26, -10, onLeft ? 24 : 10, 10);
            const int clipPose = (aligned ? 1 : 0) | (occupied ? 2 : 0) | (verso.flipped ? 4 : 0)
                | (qRound(verso.flipFeedback * 16) << 3) | (qRound(verso.rejectFeedback * 16) << 8);
            item(clipArea, clipPose);
            if (aligned || verso.flipFeedback > 0.01 || verso.rejectFeedback > 0.01)
                add(clipArea);
            if (sheet == spec.creaseSheet)
                item(QRectF(onLeft ? 0.0 : local.width() - 18.0, 0.0, 18.0, local.height()),
                     (aligned ? 1 : 0) | (occupied ? 2 : 0));
        }
        if (world.level().linkage && sheet == world.level().linkage->sheet) {
            const auto &link = world.linkage();
            const bool near = world.linkagePlayerNear();
            const int linkPose = (link.toggled ? 1 : 0) | (near ? 2 : 0)
                | (world.pressed(world.level().linkage->sourceButtonId) ? 4 : 0)
                | (qRound(link.toggleFeedback * 16) << 3);
            item(local, linkPose);
            if (near || link.toggleFeedback > 0.01)
                add(QRectF(world.level().linkage->leverAnchor + offset - QPointF(26, 52), QSizeF(52, 56)));
        }
        if (sheet == Sheet::West) {
            const qreal w = qMin(256.0, qMax(140.0, local.width() - 24.0));
            const QRectF card((local.width() - w) * 0.5, 38.0, w, 72.0);
            item(world.completed() ? card.adjusted(-8, -8, 8, 8) : QRectF(), world.completed() ? 1 : 0);
            const qreal pw = qMin(256.0, qMax(148.0, local.width() - 24.0));
            const QRectF prompt((local.width() - pw) * 0.5, 36.0, pw, 25.0);
            const int promptPose = (verso.flipped ? 1 : 0) | (aligned ? 2 : 0) | (occupied ? 4 : 0)
                | (int(verso.lastAction) << 3) | (verso.rejectFeedback > 0.01 ? 64 : 0)
                | (world.completed() ? 128 : 0) | (vfx.bannerAlpha() > 0.01 ? 256 : 0)
                | (world.linkagePlayerNear() ? 512 : 0)
                | (world.linkage().toggled ? 1024 : 0);
            item(world.completed() ? QRectF() : prompt.adjusted(-6, -6, 6, 6), promptPose);
            if (!world.completed() && vfx.bannerAlpha() > 0.01)
                add(prompt.adjusted(-6, -6, 6, 6));
        }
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
                          bool /*muted*/, bool backdropOn, RenderCache *cache, qreal rasterScale, const QRegion &dirty,
                          bool isolatedLens, bool hoverClip, bool hoverBadge)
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
    if (cache && !isOverlay(sheet)) {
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

    if (!isOverlay(sheet)) {
        p.save();
        p.translate(shake);
        drawTerrain(p, sheet, content, world, cache, rasterScale, dirty);
        drawInkPageLayer(p, sheet, content, world, cache, rasterScale, dirty);
        drawVersoPageLayer(p, sheet, content, world, dirty, hoverClip);
        drawLinkageLayer(p, sheet, content, world, dirty);
        const auto &liftLatch = world.level().westLiftLatch;
        if (sheet == Sheet::West && !liftLatch.isEmpty()) {
            const bool ready = world.pressed(liftLatch);
            drawStepBadge(p, QPointF(22, local.height() - 31), QStringView(u"A"), ready, ready);
            p.save();
            p.setPen(QPen(ready ? Pencil::mint : Pencil::graphite, 1.7));
            const qreal y = local.height() - 14;
            p.drawLine(QPointF(56, y), QPointF(56, y - 14));
            p.drawLine(QPointF(56, y - 14), QPointF(52, y - 10));
            p.drawLine(QPointF(56, y - 14), QPointF(60, y - 10));
            if (!ready)
                p.drawLine(QPointF(49, y - 4), QPointF(63, y - 4));
            p.restore();
        }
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
    drawControls(p, sheet, local.size(), world, hover, hoverAction, backdropOn, hoverBadge, dirty, cache, rasterScale);
    if (sheet == Sheet::West && (world.level().inkPuzzle || world.level().verso)) {
        if (world.completed() && world.level().number > stageCount && !world.level().isTutorial)
            drawInkCompletionCard(p, local.size(), world.level().goalStyle, world.time());
        else if (isInkTutorial(world.level()))
            drawInkTutorialPrompt(p, local.size(), world, vfx);
        else if (world.level().verso)
            drawVersoPrompt(p, local.size(), world, vfx);
    }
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
        if (!isOverlay(sheet))
            drawPaperShadow(p, content.size());
        paint(p, sheet, content, world, {}, vfx, {}, false, false, &cache, scale);
        p.restore();
    }
    return image;
}

QImage SketchPainter::renderAppIcon(int size)
{
    QImage image(size, size, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter p(&image);
    p.setRenderHint(QPainter::Antialiasing);
    // Center the 28x28 hand-drawn paper hero + red scarf tail cleanly inside the icon square.
    p.translate(size * 0.54, size * 0.52);
    const qreal s = size / 35.0;
    p.scale(s, s);
    drawFoldedPlayer(p, 0.0, 1, 0.0, true, HeroMood::Idle, 0.0);
    return image;
}

QIcon SketchPainter::appIcon()
{
    QIcon icon;
    for (int sz : {16, 24, 32, 48, 64, 128, 256})
        icon.addPixmap(QPixmap::fromImage(renderAppIcon(sz)));
    return icon;
}
