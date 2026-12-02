#include "ui/TitleWindow.h"

#include "render/SketchPainter.h"
#include "ui/GameController.h"

#include <QCloseEvent>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QScreen>
#include <QtMath>

TitleWindow::TitleWindow(GameController &controller, const Levels &levels)
    : QWidget(nullptr, Qt::Window | Qt::FramelessWindowHint),
      m_controller(controller), m_levels(levels), m_scale(controller.displayScale())
{
    setWindowTitle(PaperCopy::product.toString());
    setFixedSize(qRound(logicalSize().width() * m_scale), qRound(logicalSize().height() * m_scale));
    setAttribute(Qt::WA_OpaquePaintEvent);
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    m_timer.setTimerType(Qt::PreciseTimer);
    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &TitleWindow::scheduleFrame);
    for (const auto &level : levels.stages)
        m_thumbnails.append(placeLevel(level, QSize(853, 440)));
    m_thumbnailInk.resize(levels.stages.size());
}

void TitleWindow::setPage(bool chapters, bool canResume, const QSet<int> &finished)
{
    m_chapters = chapters;
    m_canResume = canResume;
    m_finished = finished;
    m_selected = 0;
    m_hover = m_pressed = -1;
    m_hoverMute = m_pressedMute = false;
    m_hoverBackdrop = m_pressedBackdrop = false;
    m_dragOffset.reset();
    if (mouseGrabber() == this)
        releaseMouse();
    unsetCursor();
    if (isVisible()) {
        if (m_chapters)
            m_timer.stop();
        else if (!m_timer.isActive())
            scheduleFrame();
    }
    update();
}

QRectF TitleWindow::logicalButtonRect(int index) const
{
    if (!m_chapters)
        return QRectF(38, 184 + index * 46, 208, 38);
    if (index == m_levels.stages.size())
        return QRectF(40, 326, 118, 32);
    return QRectF(40 + (index % 2) * 256, 86 + (index / 2) * 58, 244, 48);
}

QRectF TitleWindow::logicalMuteButtonRect() const
{
    return QRectF(logicalSize().width() - 40, 14, 24, 24);
}

QRectF TitleWindow::logicalBackdropButtonRect() const
{
    return QRectF(logicalSize().width() - 70, 14, 24, 24);
}

QRectF TitleWindow::buttonRect(int index) const
{
    const QRectF r = logicalButtonRect(index);
    const qreal sx = qreal(width()) / logicalSize().width();
    const qreal sy = qreal(height()) / logicalSize().height();
    return QRectF(r.x() * sx, r.y() * sy, r.width() * sx, r.height() * sy);
}

QRectF TitleWindow::muteButtonRect() const
{
    const QRectF r = logicalMuteButtonRect();
    const qreal sx = qreal(width()) / logicalSize().width();
    const qreal sy = qreal(height()) / logicalSize().height();
    return QRectF(r.x() * sx, r.y() * sy, r.width() * sx, r.height() * sy);
}

QRectF TitleWindow::backdropButtonRect() const
{
    const QRectF r = logicalBackdropButtonRect();
    const qreal sx = qreal(width()) / logicalSize().width();
    const qreal sy = qreal(height()) / logicalSize().height();
    return QRectF(r.x() * sx, r.y() * sy, r.width() * sx, r.height() * sy);
}

bool TitleWindow::isMuted() const
{
    return m_controller.isMuted();
}

bool TitleWindow::isBackdropEnabled() const
{
    return m_controller.isBackdropEnabled();
}

QString TitleWindow::buttonText(int index) const
{
    if (m_chapters) {
        if (index == m_levels.stages.size())
            return PaperCopy::back.toString();
        return m_levels.stages[index].title;
    }
    if (index == 0)
        return (m_canResume ? PaperCopy::resume : PaperCopy::start).toString();
    return (index == 1 ? PaperCopy::chapters : PaperCopy::quit).toString();
}

int TitleWindow::buttonCount() const
{
    return m_chapters ? m_levels.stages.size() + 1 : 3;
}

void TitleWindow::scheduleFrame()
{
    m_controller.beginCoverFrame();
    const qint64 elapsed = m_clock.elapsed();
    m_frame = elapsed * 60 / 1000;
    if (m_controller.legacyRendering())
        update();
    else
        update(QRectF(290 * qreal(width()) / logicalSize().width(), 100 * qreal(height()) / logicalSize().height(),
                      255 * qreal(width()) / logicalSize().width(), 185 * qreal(height()) / logicalSize().height())
                   .toAlignedRect().adjusted(-2, -2, 2, 2));
    const qint64 next = ((m_frame + 1) * 1000 + 59) / 60;
    m_timer.start(int(qMax<qint64>(1, next - elapsed)));
}

void TitleWindow::showEvent(QShowEvent *)
{
    m_clock.start();
    m_frame = 0;
    if (!m_chapters)
        scheduleFrame();
}

void TitleWindow::hideEvent(QHideEvent *)
{
    m_timer.stop();
    m_pressed = -1;
    m_pressedMute = false;
    m_pressedBackdrop = false;
    m_dragOffset.reset();
}

void TitleWindow::paintEvent(QPaintEvent *event)
{
    const FrameProbe probe(m_controller.frameTiming(), FrameWork::Title);
    QPainter painter(this);
    painter.scale(qreal(width()) / logicalSize().width(), qreal(height()) / logicalSize().height());
    auto *cache = m_controller.renderCache();
    SketchPainter::paintTitle(painter, *this, m_frame / 60.0, cache, cache ? event->region() : QRegion());
}

void TitleWindow::updateHighlight(int previous)
{
    if (m_controller.legacyRendering()) {
        update();
        return;
    }
    if (previous == highlightedButton())
        return;
    const auto damage = [&](int index) {
        const int margin = qCeil(m_scale * ((!m_chapters || index == buttonCount() - 1) ? 13 : 4));
        return buttonRect(index).toAlignedRect().adjusted(-margin, -margin, margin, margin);
    };
    update(QRegion(damage(previous)) | damage(highlightedButton()));
}

void TitleWindow::updateToggles()
{
    if (m_controller.legacyRendering()) {
        update();
        return;
    }
    update(backdropButtonRect().united(muteButtonRect()).toAlignedRect().adjusted(-3, -3, 3, 4));
}

int TitleWindow::buttonAt(const QPointF &position) const
{
    for (int i = 0; i < buttonCount(); ++i) {
        if (buttonRect(i).contains(position))
            return i;
    }
    return -1;
}

void TitleWindow::hoverAt(const QPointF &position)
{
    const bool muteHit = muteButtonRect().contains(position);
    const bool backdropHit = !muteHit && backdropButtonRect().contains(position);
    const int hover = (muteHit || backdropHit) ? -1 : buttonAt(position);
    setCursor((hover >= 0 || muteHit || backdropHit) ? Qt::PointingHandCursor : Qt::OpenHandCursor);
    if (m_hover != hover || m_hoverMute != muteHit || m_hoverBackdrop != backdropHit) {
        const int previous = highlightedButton();
        const bool togglesChanged = m_hoverMute != muteHit || m_hoverBackdrop != backdropHit;
        if ((hover >= 0 && hover != m_hover) || (muteHit && !m_hoverMute) || (backdropHit && !m_hoverBackdrop))
            m_controller.playUiHover();
        m_hover = hover;
        m_hoverMute = muteHit;
        m_hoverBackdrop = backdropHit;
        updateHighlight(previous);
        if (togglesChanged)
            updateToggles();
    }
}

void TitleWindow::activate(int button)
{
    m_controller.playUiClick();
    if (m_chapters) {
        if (button == m_levels.stages.size())
            m_controller.showHome();
        else
            m_controller.selectStage(button);
    } else if (button == 0) {
        m_controller.playFromTitle();
    } else if (button == 1) {
        m_controller.showChapters();
    } else {
        m_controller.requestQuit();
    }
}

void TitleWindow::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton)
        return;
    m_pressedMute = muteButtonRect().contains(event->position());
    m_pressedBackdrop = !m_pressedMute && backdropButtonRect().contains(event->position());
    m_pressed = (m_pressedMute || m_pressedBackdrop) ? -1 : buttonAt(event->position());
    if (!m_pressedMute && !m_pressedBackdrop && m_pressed < 0) {
        m_dragOffset = event->globalPosition().toPoint() - pos();
        setCursor(Qt::ClosedHandCursor);
    }
}

void TitleWindow::mouseMoveEvent(QMouseEvent *event)
{
    if (m_dragOffset) {
        const QPoint global = event->globalPosition().toPoint();
        const QScreen *target = QGuiApplication::screenAt(global);
        const QRect area = (target ? target : screen())->availableGeometry();
        const QPoint proposed = global - *m_dragOffset;
        move(qBound(area.left(), proposed.x(), qMax(area.left(), area.right() - width() + 1)),
             qBound(area.top(), proposed.y(), qMax(area.top(), area.bottom() - height() + 1)));
        m_controller.syncBackdropShadows();
    } else {
        hoverAt(event->position());
    }
}

void TitleWindow::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton)
        return;
    const int button = m_pressed;
    const bool mute = m_pressedMute;
    const bool backdrop = m_pressedBackdrop;
    m_pressed = -1;
    m_pressedMute = false;
    m_pressedBackdrop = false;
    m_dragOffset.reset();
    hoverAt(event->position());
    if (mute && m_hoverMute) {
        m_controller.toggleMute();
        m_controller.playUiClick();
    } else if (backdrop && m_hoverBackdrop) {
        m_controller.toggleBackdrop();
        m_controller.playUiClick();
    } else if (button >= 0 && button == m_hover) {
        activate(button);
    }
}

void TitleWindow::leaveEvent(QEvent *)
{
    const int previous = highlightedButton();
    const bool togglesChanged = m_hoverMute || m_hoverBackdrop;
    m_hover = -1;
    m_hoverMute = false;
    m_hoverBackdrop = false;
    updateHighlight(previous);
    if (togglesChanged)
        updateToggles();
}

void TitleWindow::keyPressEvent(QKeyEvent *event)
{
    switch (event->key()) {
    case Qt::Key_M:
        if (!event->isAutoRepeat()) {
            m_controller.toggleMute();
            m_controller.playUiClick();
        }
        break;
    case Qt::Key_B:
        if (!event->isAutoRepeat()) {
            m_controller.toggleBackdrop();
            m_controller.playUiClick();
        }
        break;
    case Qt::Key_Escape:
        if (!event->isAutoRepeat()) {
            m_controller.playUiClick();
            m_controller.titleEscape();
        }
        break;
    case Qt::Key_Up:
    case Qt::Key_Down: {
        const int previous = highlightedButton();
        const bool up = event->key() == Qt::Key_Up;
        if (!m_chapters)
            m_selected = (m_selected + (up ? -1 : 1) + buttonCount()) % buttonCount();
        else if (m_selected == buttonCount() - 1)
            m_selected = up ? buttonCount() - 3 : 0;
        else if ((up && m_selected < 2) || (!up && m_selected + 2 >= buttonCount() - 1))
            m_selected = buttonCount() - 1;
        else
            m_selected += up ? -2 : 2;
        m_hover = -1;
        m_controller.playUiHover();
        updateHighlight(previous);
        break;
    }
    case Qt::Key_Left:
    case Qt::Key_Right:
        if (m_chapters && m_selected < buttonCount() - 1) {
            const int previous = highlightedButton();
            m_selected = m_selected / 2 * 2 + (event->key() == Qt::Key_Right ? 1 : 0);
            m_hover = -1;
            m_controller.playUiHover();
            updateHighlight(previous);
        }
        break;
    case Qt::Key_Return:
    case Qt::Key_Enter:
    case Qt::Key_Space:
        if (!event->isAutoRepeat())
            activate(m_selected);
        break;
    default:
        QWidget::keyPressEvent(event);
        break;
    }
}

void TitleWindow::closeEvent(QCloseEvent *event)
{
    event->ignore();
    m_controller.requestQuit();
}
