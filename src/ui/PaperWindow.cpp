#include "ui/PaperWindow.h"

#include "render/SketchPainter.h"
#include "ui/GameController.h"

#include <QCloseEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QtMath>

PaperWindow::PaperWindow(Sheet sheet, GameController &controller)
    : QWidget(nullptr, Qt::FramelessWindowHint | Qt::Window
                | (isOverlay(sheet) ? Qt::WindowStaysOnTopHint : Qt::WindowFlags())),
      m_sheet(sheet), m_controller(controller)
{
    QString title = PaperCopy::product.toString();
    if (sheet == Sheet::East)
        title += QStringLiteral(" · East");
    else if (sheet == Sheet::North)
        title += QStringLiteral(" · North");
    else if (sheet == Sheet::Hub)
        title += QStringLiteral(" · Hub");
    else if (isLens(sheet))
        title += QStringLiteral(" · Lens");
    else if (isTrace(sheet))
        title += QStringLiteral(" · Trace");
    setWindowTitle(title);
    setAttribute(isOverlay(sheet) ? Qt::WA_TranslucentBackground : Qt::WA_OpaquePaintEvent);
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
}

bool PaperWindow::setPaperState(const PaperState &paper, const QRect &screenGeometry)
{
    m_repaintPage |= m_visibleCrop != paper.cropRect || size() != screenGeometry.size();
    m_visibleCrop = paper.cropRect;
    if (geometry() == screenGeometry)
        return false;
    setGeometry(screenGeometry);
    return true;
}

void PaperWindow::present()
{
    if (m_visibleCrop.isEmpty())
        return;
    if (m_controller.legacyRendering()) {
        update();
        return;
    }
    const auto &world = m_controller.world();
    const auto content = m_visibleCrop.translated(world.paper(m_sheet).worldOrigin);
    const QTransform scale = QTransform::fromScale(width() / content.width(), height() / content.height());
    const auto ink = SketchPainter::animatedPaper(scale, m_sheet, content, world, m_controller.vfx(), m_paintState);
    if (m_repaintPage) {
        update();
        m_repaintPage = false;
    } else {
        const QRegion dirty = ink & rect();
        if (!dirty.isEmpty())
            update(dirty);
    }
}

void PaperWindow::updateControls()
{
    if (m_sheet == Sheet::West)
        update(QRect(0, 0, width(), qCeil(toWidget(QPointF(0, 29)).y())));
}

void PaperWindow::invalidatePage()
{
    m_repaintPage = true;
    m_paintState = {};
}

QPointF PaperWindow::toLogical(const QPointF &widgetPosition) const
{
    if (m_visibleCrop.isEmpty() || width() <= 0 || height() <= 0)
        return widgetPosition;
    return QPointF(widgetPosition.x() * m_visibleCrop.width() / width(),
                   widgetPosition.y() * m_visibleCrop.height() / height());
}

QPointF PaperWindow::toWidget(const QPointF &logicalPosition) const
{
    if (m_visibleCrop.isEmpty() || width() <= 0 || height() <= 0)
        return logicalPosition;
    return QPointF(logicalPosition.x() * width() / m_visibleCrop.width(),
                   logicalPosition.y() * height() / m_visibleCrop.height());
}

QRectF PaperWindow::widgetCornerButton(CornerAction action) const
{
    const QRectF r = cornerButton(m_visibleCrop.size(), action);
    return QRectF(toWidget(r.topLeft()), toWidget(r.bottomRight()));
}

QRectF PaperWindow::pauseBadge() const
{
    if (m_sheet != Sheet::West || m_visibleCrop.isEmpty())
        return {};
    const auto badge = SketchPainter::levelBadgeRect(m_controller.world().level(), m_visibleCrop.size());
    return QRectF(toWidget(badge.topLeft()), toWidget(badge.bottomRight()));
}

void PaperWindow::configure(const PaperSize &size)
{
    m_size = size;
    m_repaintPage = true;
    m_paintState = {};
    cancelDrag();
}

void PaperWindow::cancelDrag()
{
    m_dragPaper.reset();
    m_resizeEdges = {};
    clearHover();
    if (mouseGrabber() == this)
        releaseMouse();
    unsetCursor();
}

void PaperWindow::paintEvent(QPaintEvent *event)
{
    const FrameProbe probe(m_controller.frameTiming(), static_cast<FrameWork>(int(FrameWork::West) + sheetIndex(m_sheet)));
    QPainter painter(this);
    const auto &world = m_controller.world();
    if (!m_visibleCrop.isEmpty() && width() > 0 && height() > 0)
        painter.scale(width() / m_visibleCrop.width(), height() / m_visibleCrop.height());
    auto *cache = m_controller.renderCache();
    SketchPainter::paint(painter, m_sheet, m_visibleCrop.translated(world.paper(m_sheet).worldOrigin),
                         world, m_hoverEdges, &m_controller.vfx(), m_hoverAction,
                         false, m_controller.isBackdropEnabled(),
                         cache, m_controller.displayScale(), cache ? event->region() : QRegion(),
                         isOverlay(m_sheet), m_hoverClip, m_hoverBadge);
}

Qt::Edges PaperWindow::resizeEdges(const QSizeF &size, const QPointF &position, Qt::Edges allowed)
{
    Qt::Edges edges;
    if (!QRectF(QPointF(), size).contains(position))
        return edges;
    if (position.x() < resizeHotspot)
        edges |= Qt::LeftEdge;
    if (position.x() >= size.width() - resizeHotspot)
        edges |= Qt::RightEdge;
    if (position.y() < resizeHotspot)
        edges |= Qt::TopEdge;
    if (position.y() >= size.height() - resizeHotspot)
        edges |= Qt::BottomEdge;
    return edges & allowed;
}

QRectF PaperWindow::cornerButton(const QSizeF &size, CornerAction action)
{
    constexpr qreal width = 12;
    constexpr qreal inset = 8;
    const int index = static_cast<int>(action);
    return QRectF(size.width() - inset - (buttonCount - index) * width, 7, width, 18);
}

std::optional<CornerAction> PaperWindow::buttonAt(const QPointF &position) const
{
    if (m_sheet == Sheet::West) {
        const QPointF logical = toLogical(position);
        const QSizeF logicalSize = m_visibleCrop.isEmpty() ? QSizeF(size()) : m_visibleCrop.size();
        for (const auto action : cornerActions) {
            if (cornerButton(logicalSize, action).contains(logical))
                return action;
        }
    }
    return std::nullopt;
}

bool PaperWindow::versoClipAt(const QPointF &position) const
{
    const auto &world = m_controller.world();
    if (!world.level().verso || m_visibleCrop.isEmpty())
        return false;
    const QRectF content = m_visibleCrop.translated(world.paper(m_sheet).worldOrigin);
    const QRectF clip = SketchPainter::versoClipRect(m_sheet, content, world);
    return !clip.isEmpty() && clip.contains(toLogical(position));
}

void PaperWindow::updateCursor(const QPointF &position)
{
    const auto button = buttonAt(position);
    const bool badge = pauseBadge().contains(position);
    const bool controls = button.has_value() || badge;
    const bool paused = m_controller.isPaused();
    const bool clip = !paused && !controls && versoClipAt(position);
    const QSizeF logicalSize = m_visibleCrop.isEmpty() ? QSizeF(size()) : m_visibleCrop.size();
    const auto edges = (paused || controls || clip) ? Qt::Edges{}
        : resizeEdges(logicalSize, toLogical(position), m_size.resizeEdges);
    bool repaint = false;
    if (m_hoverAction != button) {
        if (button)
            m_controller.playUiHover();
        m_hoverAction = button;
        repaint = true;
    }
    if (m_hoverBadge != badge) {
        if (badge)
            m_controller.playUiHover();
        m_hoverBadge = badge;
        repaint = true;
    }
    if (m_hoverClip != clip) {
        if (clip)
            m_controller.playUiHover();
        m_hoverClip = clip;
        repaint = true;
    }
    if (m_hoverEdges != edges) {
        m_hoverEdges = edges;
        repaint = true;
    }
    if (repaint)
        update();

    const bool horizontal = edges & (Qt::LeftEdge | Qt::RightEdge);
    const bool vertical = edges & (Qt::TopEdge | Qt::BottomEdge);
    if (controls || clip)
        setCursor(Qt::PointingHandCursor);
    else if (horizontal && vertical)
        setCursor(edges.testFlag(Qt::LeftEdge) == edges.testFlag(Qt::TopEdge)
                  ? Qt::SizeFDiagCursor : Qt::SizeBDiagCursor);
    else if (horizontal)
        setCursor(Qt::SizeHorCursor);
    else if (vertical)
        setCursor(Qt::SizeVerCursor);
    else if (paused || m_size.fixed)
        setCursor(Qt::ArrowCursor);
    else
        setCursor(Qt::OpenHandCursor);
}

void PaperWindow::mousePressEvent(QMouseEvent *event)
{
    const bool paused = m_controller.isPaused();
    if (!paused && event->button() == Qt::RightButton && isTrace(m_sheet)) {
        m_controller.clearTraceCarry();
        event->accept();
        return;
    }
    if (event->button() != Qt::LeftButton) {
        if (paused)
            m_controller.refocusActive();
        return;
    }
    if (!paused)
        raise();
    if (const auto button = buttonAt(event->position())) {
        m_controller.playUiClick();
        m_controller.cornerActivated(*button);
    } else if (pauseBadge().contains(event->position())) {
        m_controller.togglePause();
    } else if (paused) {
        m_controller.refocusActive();
    } else if (versoClipAt(event->position())) {
        m_controller.playUiClick();
        m_controller.requestVersoFlip();
    } else {
        const QSizeF logicalSize = m_visibleCrop.isEmpty() ? QSizeF(size()) : m_visibleCrop.size();
        m_resizeEdges = resizeEdges(logicalSize, toLogical(event->position()), m_size.resizeEdges);
        if (m_resizeEdges || !m_size.fixed) {
            m_dragOrigin = event->globalPosition();
            m_dragPaper = m_controller.requestedPaper(m_sheet);
            if (!m_resizeEdges) {
                setCursor(Qt::ClosedHandCursor);
                m_controller.playPaperPickup(m_sheet);
            }
        }
    }
    event->accept();
}

void PaperWindow::dragTo(const QPointF &position)
{
    const QPointF delta = (position - m_dragOrigin) / qMax<qreal>(0.01, m_controller.displayScale());
    auto target = *m_dragPaper;
    if (m_resizeEdges)
        target.cropRect = resizeCrop(target.cropRect, m_size, m_resizeEdges, delta);
    else
        target.worldOrigin += delta;
    m_controller.requestPaper(m_sheet, target, !m_resizeEdges);
}

void PaperWindow::mouseMoveEvent(QMouseEvent *event)
{
    if (m_dragPaper)
        dragTo(event->globalPosition());
    else
        updateCursor(event->position());
}

void PaperWindow::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && m_dragPaper) {
        const bool wasMove = !m_resizeEdges;
        dragTo(event->globalPosition());
        m_dragPaper.reset();
        if (wasMove) {
            m_controller.onPaperReleased(m_sheet);
            m_controller.playPaperDrop(m_sheet);
        }
    }
    updateCursor(event->position());
}

void PaperWindow::leaveEvent(QEvent *)
{
    if (!m_dragPaper)
        clearHover();
}

void PaperWindow::clearHover()
{
    if (m_hoverEdges || m_hoverAction || m_hoverClip || m_hoverBadge) {
        m_hoverEdges = {};
        m_hoverAction.reset();
        m_hoverClip = false;
        m_hoverBadge = false;
        update();
    }
}

void PaperWindow::keyPressEvent(QKeyEvent *event)
{
    m_controller.keyChanged(event->key(), true, event->isAutoRepeat());
}

void PaperWindow::keyReleaseEvent(QKeyEvent *event)
{
    m_controller.keyChanged(event->key(), false, event->isAutoRepeat());
}

void PaperWindow::closeEvent(QCloseEvent *event)
{
    event->ignore();
    m_controller.requestQuit();
}

PauseCard::PauseCard(PaperWindow &paper, GameController &controller)
    : QWidget(&paper, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint), m_controller(controller)
{
    setAttribute(Qt::WA_TranslucentBackground);
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
}

QSizeF PauseCard::logicalSize()
{
    return {176, 148};
}

void PauseCard::placeOver(const PaperWindow &paper, qreal displayScale)
{
    const QSizeF design = logicalSize();
    const QRectF available = QRectF(paper.geometry()).adjusted(6 * displayScale, 29 * displayScale,
                                                             -6 * displayScale, -5 * displayScale);
    const qreal scale = qMin(displayScale, qMin(available.width() / design.width(), available.height() / design.height()));
    QRectF frame(QPointF(), design * scale);
    frame.moveCenter(available.center());
    setGeometry(frame.toRect());
}

QRectF PauseCard::logicalButton(PauseAction action)
{
    return {13, 31.0 + 21 * int(action), logicalSize().width() - 26, 21};
}

QRectF PauseCard::buttonRect(PauseAction action) const
{
    return QTransform::fromScale(width() / logicalSize().width(), height() / logicalSize().height())
        .mapRect(logicalButton(action));
}

void PauseCard::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.scale(width() / logicalSize().width(), height() / logicalSize().height());
    SketchPainter::paintPauseCard(painter, logicalSize(), m_hover, m_controller.isMuted());
}

void PauseCard::hoverAt(const QPointF &position)
{
    std::optional<PauseAction> action;
    for (const auto candidate : actions) {
        if (buttonRect(candidate).contains(position)) {
            action = candidate;
            break;
        }
    }
    if (m_hover != action) {
        m_hover = action;
        if (action)
            m_controller.playUiHover();
        setCursor(action ? Qt::PointingHandCursor : Qt::ArrowCursor);
        update();
    }
}

void PauseCard::mouseMoveEvent(QMouseEvent *event)
{
    hoverAt(event->position());
}

void PauseCard::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        hoverAt(event->position());
        m_pressed = m_hover;
    }
}

void PauseCard::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton)
        return;
    hoverAt(event->position());
    const auto pressed = m_pressed;
    m_pressed.reset();
    if (pressed && pressed == m_hover)
        m_controller.pauseActivated(*pressed);
}

void PauseCard::leaveEvent(QEvent *)
{
    hoverAt(QPointF(-1, -1));
}

void PauseCard::hideEvent(QHideEvent *)
{
    m_pressed.reset();
    m_hover.reset();
    unsetCursor();
}

void PauseCard::keyPressEvent(QKeyEvent *event)
{
    m_controller.keyChanged(event->key(), true, event->isAutoRepeat());
}

void PauseCard::closeEvent(QCloseEvent *event)
{
    event->ignore();
    m_controller.togglePause();
}
