#include "ui/BackdropWindow.h"

#include "render/SketchPainter.h"
#include "ui/GameController.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>

namespace {
QRect shadowBounds(const QRect &rect)
{
    return rect.translated(0, 6).adjusted(-11, -11, 11, 11);
}
}

BackdropWindow::BackdropWindow(GameController &controller)
    : QWidget(nullptr, Qt::Window | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus),
      m_controller(controller)
{
    setWindowTitle(PaperCopy::product.toString() + QStringLiteral(" · Mat"));
    setAttribute(Qt::WA_ShowWithoutActivating);
    setAttribute(Qt::WA_OpaquePaintEvent);
    setFocusPolicy(Qt::NoFocus);
}

void BackdropWindow::setShadowRects(const QList<QRect> &globalRects)
{
    QList<QRect> local;
    local.reserve(globalRects.size());
    const QPoint origin = pos();
    for (const auto &r : globalRects)
        local.append(r.translated(-origin));
    if (local != m_shadows) {
        const QRegion dirty = shadowDamage(m_shadows, local);
        m_shadows = std::move(local);
        if (isVisible()) {
            if (m_controller.legacyRendering())
                update();
            else
                update(dirty & rect());
        }
    }
}

QRegion BackdropWindow::shadowDamage(const QList<QRect> &before, const QList<QRect> &after)
{
    QRegion dirty;
    for (qsizetype i = 0; i < qMax(before.size(), after.size()); ++i) {
        if (i >= before.size()) {
            dirty += shadowBounds(after[i]);
        } else if (i >= after.size()) {
            dirty += shadowBounds(before[i]);
        } else if (before[i] != after[i]) {
            dirty += shadowBounds(before[i]);
            dirty += shadowBounds(after[i]);
        }
    }
    return dirty;
}

void BackdropWindow::paintBase(QPainter &p, bool prewarm)
{
    const auto draw = [&](QPainter &target) { SketchPainter::paintDeskMat(target, rect(), true); };
    if (auto *cache = m_controller.renderCache())
        cache->paint(p, rect(), {RenderLayer::Mat, 0, Sheet::West, {}, 0, 0}, draw, prewarm);
    else
        draw(p);
}

void BackdropWindow::prime()
{
    if (!m_controller.renderCache())
        return;
    QImage probe(1, 1, QImage::Format_ARGB32_Premultiplied);
    probe.setDevicePixelRatio(devicePixelRatioF());
    QPainter painter(&probe);
    paintBase(painter, true);
}

void BackdropWindow::paintEvent(QPaintEvent *event)
{
    const FrameProbe probe(m_controller.frameTiming(), FrameWork::Mat);
    QPainter p(this);
    paintBase(p);
    paintShadows(p, m_shadows, event->region());
}

void BackdropWindow::paintShadows(QPainter &p, const QList<QRect> &shadows, const QRegion &dirty)
{
    // Soft cast shadows directly underneath every visible paper window.
    p.setRenderHint(QPainter::Antialiasing);
    p.setBrush(Qt::NoBrush);
    for (const auto &r : shadows) {
        if (!dirty.intersects(shadowBounds(r)))
            continue;
        for (int i = 10; i >= 2; i -= 2) {
            p.setPen(QPen(QColor(112, 68, 84, 10), i * 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawRect(QRectF(r).translated(0, 6));
        }
    }
}

void BackdropWindow::mousePressEvent(QMouseEvent *event)
{
    event->accept();
    m_controller.refocusActive();
}

void BackdropWindow::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_B && !event->isAutoRepeat())
        m_controller.toggleBackdrop();
    else
        m_controller.refocusActive();
}
