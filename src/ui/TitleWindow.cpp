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
    for (int index = 0; index < levels.stages.size(); ++index) {
        m_thumbnails.append(placeLevel(levels.stages[index], QSize(853, 440)));
        if (createStageTutorial(index))
            m_tutorials.insert(index);
    }
    m_thumbnailInk.resize(levels.stages.size());
}

void TitleWindow::setPage(bool chapters, bool canResume, const QSet<int> &finished)
{
    m_chapters = chapters;
    m_canResume = canResume;
    m_finished = finished;
    m_selected = 0;
    m_hover = m_pressed = {};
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
    const bool extended = m_levels.stages.size() > nativeStageCount;
    const int top = extended ? 88 : 92;
    const int rowPitch = extended ? 58 : 72;
    const int height = extended ? 48 : 58;
    return QRectF(40 + (index % 2) * 256, top + (index / 2) * rowPitch, 244, height);
}

QRectF TitleWindow::logicalTutorialButtonRect(int index) const
{
    if (!m_chapters || !m_tutorials.contains(index))
        return {};
    const QRectF card = logicalButtonRect(index);
    return QRectF(card.right() - 90, card.center().y() - 12, 52, 24);
}

QRectF TitleWindow::logicalMuteButtonRect() const
{
    return QRectF(logicalSize().width() - 40, 14, 24, 24);
}

QRectF TitleWindow::logicalBackdropButtonRect() const
{
    return QRectF(logicalSize().width() - 70, 14, 24, 24);
}

QRectF TitleWindow::logicalDioramaRect() const
{
    return QRectF(292, 65, 251, 248);
}

QRectF TitleWindow::buttonRect(int index) const
{
    return widgetRect(logicalButtonRect(index));
}

QRectF TitleWindow::tutorialButtonRect(int index) const
{
    return widgetRect(logicalTutorialButtonRect(index));
}

QRectF TitleWindow::widgetRect(const QRectF &r) const
{
    const qreal sx = qreal(width()) / logicalSize().width();
    const qreal sy = qreal(height()) / logicalSize().height();
    return QRectF(r.x() * sx, r.y() * sy, r.width() * sx, r.height() * sy);
}

QRectF TitleWindow::muteButtonRect() const
{
    return widgetRect(logicalMuteButtonRect());
}

QRectF TitleWindow::backdropButtonRect() const
{
    return widgetRect(logicalBackdropButtonRect());
}

QRectF TitleWindow::dioramaRect() const
{
    return widgetRect(logicalDioramaRect());
}

qreal TitleWindow::pokeAge() const
{
    if (m_pokeFrame < 0 || m_frame < m_pokeFrame)
        return 99.0;
    return (m_frame - m_pokeFrame) / 60.0;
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
    const qint64 elapsedNanos = m_clock.nsecsElapsed();
    const qint64 targetFrame = elapsedNanos * 60 / 1'000'000'000LL;
    m_frame = qMax(m_frame + 1, targetFrame);
    if (m_controller.legacyRendering()) {
        update();
    } else if (pokeAge() < 0.72) {
        update(dioramaRect().toAlignedRect().adjusted(-1, -1, 1, 1));
    } else {
        const qreal sx = qreal(width()) / logicalSize().width();
        const qreal sy = qreal(height()) / logicalSize().height();
        update(QRectF(304 * sx, 105 * sy, 232 * sx, 190 * sy).toAlignedRect().adjusted(-1, -1, 1, 1));
    }
    const qint64 nextNanos = ((m_frame + 1) * 1'000'000'000LL + 59) / 60;
    const qint64 waitMs = (nextNanos - elapsedNanos + 999'999) / 1'000'000;
    m_timer.start(int(qMax<qint64>(1, waitMs)));
}

void TitleWindow::showEvent(QShowEvent *)
{
    m_clock.start();
    m_frame = -1;
    if (!m_chapters)
        scheduleFrame();
}

void TitleWindow::hideEvent(QHideEvent *)
{
    m_timer.stop();
    m_pressed = {};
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

void TitleWindow::updateHighlights(ButtonHighlights previous)
{
    if (m_controller.legacyRendering()) {
        update();
        return;
    }
    const auto current = buttonHighlights();
    QRegion damage;
    if (previous.card != current.card) {
        for (const int index : {previous.card, current.card}) {
            const int margin = qCeil(m_scale * ((!m_chapters || index == buttonCount() - 1) ? 18 : 4));
            damage |= buttonRect(index).toAlignedRect().adjusted(-margin, -margin, margin, margin);
        }
    }
    if (previous.tutorial != current.tutorial) {
        for (const int index : {previous.tutorial, current.tutorial}) {
            if (index >= 0)
                damage |= tutorialButtonRect(index).toAlignedRect().adjusted(-2, -2, 2, 2);
        }
    }
    if (!damage.isEmpty())
        update(damage);
}

void TitleWindow::updateToggles()
{
    if (m_controller.legacyRendering()) {
        update();
        return;
    }
    update(backdropButtonRect().united(muteButtonRect()).toAlignedRect().adjusted(-3, -3, 3, 4));
}

TitleWindow::ButtonTarget TitleWindow::buttonAt(const QPointF &position) const
{
    for (int i = 0; i < buttonCount(); ++i) {
        if (buttonRect(i).contains(position))
            return {i, tutorialButtonRect(i).contains(position)};
    }
    return {};
}

void TitleWindow::hoverAt(const QPointF &position)
{
    const bool muteHit = muteButtonRect().contains(position);
    const bool backdropHit = !muteHit && backdropButtonRect().contains(position);
    const auto hover = (muteHit || backdropHit) ? ButtonTarget{} : buttonAt(position);
    const bool dioramaHit = !m_chapters && !muteHit && !backdropHit && hover.index < 0
        && dioramaRect().contains(position);
    setCursor((hover.index >= 0 || muteHit || backdropHit || dioramaHit) ? Qt::PointingHandCursor : Qt::OpenHandCursor);
    const bool buttonChanged = !(m_hover == hover);
    if (buttonChanged || m_hoverMute != muteHit || m_hoverBackdrop != backdropHit) {
        const auto previous = buttonHighlights();
        const bool togglesChanged = m_hoverMute != muteHit || m_hoverBackdrop != backdropHit;
        if ((hover.index >= 0 && buttonChanged) || (muteHit && !m_hoverMute) || (backdropHit && !m_hoverBackdrop))
            m_controller.playUiHover();
        m_hover = hover;
        m_hoverMute = muteHit;
        m_hoverBackdrop = backdropHit;
        updateHighlights(previous);
        if (togglesChanged)
            updateToggles();
    }
}

void TitleWindow::activate(ButtonTarget button)
{
    m_controller.playUiClick();
    if (m_chapters) {
        if (button.index == m_levels.stages.size())
            m_controller.showHome();
        else
            m_controller.selectStage(button.index, button.tutorial);
    } else if (button.index == 0) {
        m_controller.playFromTitle();
    } else if (button.index == 1) {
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
    m_pressed = (m_pressedMute || m_pressedBackdrop) ? ButtonTarget{} : buttonAt(event->position());
    if (!m_chapters && !m_pressedMute && !m_pressedBackdrop && m_pressed.index < 0
        && dioramaRect().contains(event->position())) {
        m_pokeFrame = m_frame;
        ++m_pokeCount;
        m_controller.playDioramaPoke();
        update(dioramaRect().toAlignedRect().adjusted(-4, -4, 4, 4));
        return;
    }
    if (!m_pressedMute && !m_pressedBackdrop && m_pressed.index < 0) {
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
    const auto button = m_pressed;
    const bool mute = m_pressedMute;
    const bool backdrop = m_pressedBackdrop;
    m_pressed = {};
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
    } else if (button.index >= 0 && button == m_hover) {
        activate(button);
    }
}

void TitleWindow::leaveEvent(QEvent *)
{
    const auto previous = buttonHighlights();
    const bool togglesChanged = m_hoverMute || m_hoverBackdrop;
    m_hover = {};
    m_hoverMute = false;
    m_hoverBackdrop = false;
    updateHighlights(previous);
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
        const auto previous = buttonHighlights();
        const bool up = event->key() == Qt::Key_Up;
        if (!m_chapters)
            m_selected = (m_selected + (up ? -1 : 1) + buttonCount()) % buttonCount();
        else if (m_selected == buttonCount() - 1)
            m_selected = up ? buttonCount() - 3 : 0;
        else if ((up && m_selected < 2) || (!up && m_selected + 2 >= buttonCount() - 1))
            m_selected = buttonCount() - 1;
        else
            m_selected += up ? -2 : 2;
        if (!m_hover.tutorial)
            m_hover = {};
        m_controller.playUiHover();
        updateHighlights(previous);
        break;
    }
    case Qt::Key_Left:
    case Qt::Key_Right:
        if (m_chapters && m_selected < buttonCount() - 1) {
            const auto previous = buttonHighlights();
            m_selected = m_selected / 2 * 2 + (event->key() == Qt::Key_Right ? 1 : 0);
            if (!m_hover.tutorial)
                m_hover = {};
            m_controller.playUiHover();
            updateHighlights(previous);
        }
        break;
    case Qt::Key_T:
        if (m_chapters && !event->isAutoRepeat() && m_tutorials.contains(m_selected))
            activate({m_selected, true});
        break;
    case Qt::Key_Return:
    case Qt::Key_Enter:
    case Qt::Key_Space:
        if (!event->isAutoRepeat())
            activate({m_selected});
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
