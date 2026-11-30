#include "ui/PaperWindow.h"

#include "render/SketchPainter.h"
#include "ui/GameController.h"

#include <QCloseEvent>
#include <QKeyEvent>
#include <QMouseEvent>

PaperWindow::PaperWindow(Sheet sheet, GameController &controller)
    : QWidget(nullptr, Qt::FramelessWindowHint | Qt::Window
                | (isLens(sheet) ? Qt::WindowStaysOnTopHint : Qt::WindowFlags())),
      m_sheet(sheet), m_controller(controller)
{
    QString title = QStringLiteral("Paper Atlas");
    if (sheet == Sheet::East)
        title += QStringLiteral(" · East");
    else if (isLens(sheet))
        title += QStringLiteral(" · Lens");
    setWindowTitle(title);
    setAttribute(isLens(sheet) ? Qt::WA_TranslucentBackground : Qt::WA_OpaquePaintEvent);
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
}

void PaperWindow::setPaperState(const PaperState &paper, const QPoint &workOrigin)
{
    m_visibleCrop = paper.cropRect;
    const QRect aligned = paper.worldRect().translated(workOrigin).toRect();
    if (geometry() != aligned)
        setGeometry(aligned);
}

void PaperWindow::configure(const PaperSize &size)
{
    m_size = size;
    cancelDrag();
}

void PaperWindow::cancelDrag()
{
    m_dragPaper.reset();
    m_resizeEdges = {};
    m_hoverEdges = {};
    if (mouseGrabber() == this)
        releaseMouse();
    unsetCursor();
}

void PaperWindow::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    if (isLens(m_sheet)) {
        painter.setCompositionMode(QPainter::CompositionMode_Source);
        painter.fillRect(rect(), Qt::transparent);
        painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    }
    const auto &world = m_controller.world();
    SketchPainter::paint(painter, m_sheet, m_visibleCrop.translated(world.paper(m_sheet).worldOrigin),
                         world, m_hoverEdges);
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
    constexpr qreal width = 17;
    constexpr qreal inset = 14;
    const int index = static_cast<int>(action);
    return QRectF(size.width() - inset - (buttonCount - index) * width, inset, width, 18);
}

std::optional<CornerAction> PaperWindow::buttonAt(const QPointF &position) const
{
    if (m_sheet == Sheet::West) {
        for (const auto action : cornerActions) {
            if (cornerButton(size(), action).contains(position))
                return action;
        }
    }
    return std::nullopt;
}

void PaperWindow::updateCursor(const QPointF &position)
{
    const auto edges = resizeEdges(size(), position, m_size.resizeEdges);
    if (m_hoverEdges != edges) {
        m_hoverEdges = edges;
        update();
    }
    const bool horizontal = edges & (Qt::LeftEdge | Qt::RightEdge);
    const bool vertical = edges & (Qt::TopEdge | Qt::BottomEdge);
    if (buttonAt(position))
        setCursor(Qt::PointingHandCursor);
    else if (horizontal && vertical)
        setCursor(edges.testFlag(Qt::LeftEdge) == edges.testFlag(Qt::TopEdge)
                  ? Qt::SizeFDiagCursor : Qt::SizeBDiagCursor);
    else if (horizontal)
        setCursor(Qt::SizeHorCursor);
    else if (vertical)
        setCursor(Qt::SizeVerCursor);
    else
        setCursor(Qt::OpenHandCursor);
}

void PaperWindow::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton)
        return;
    raise();
    if (const auto button = buttonAt(event->position())) {
        m_controller.cornerActivated(*button);
    } else {
        m_resizeEdges = resizeEdges(size(), event->position(), m_size.resizeEdges);
        m_dragOrigin = event->globalPosition();
        m_dragPaper = m_controller.requestedPaper(m_sheet);
        if (!m_resizeEdges)
            setCursor(Qt::ClosedHandCursor);
    }
    event->accept();
}

void PaperWindow::dragTo(const QPointF &position)
{
    const QPointF delta = position - m_dragOrigin;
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
        dragTo(event->globalPosition());
        m_dragPaper.reset();
    }
    updateCursor(event->position());
}

void PaperWindow::leaveEvent(QEvent *)
{
    if (!m_dragPaper) {
        m_hoverEdges = {};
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
