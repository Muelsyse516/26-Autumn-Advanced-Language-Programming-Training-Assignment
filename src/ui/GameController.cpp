#include "ui/GameController.h"

#include "render/SketchPainter.h"
#include "ui/PaperWindow.h"
#include "ui/TitleWindow.h"

#include <QAbstractButton>
#include <QApplication>
#include <QDialog>
#include <QKeyEvent>
#include <QScreen>
#include <utility>

namespace {
void focusWindow(QWidget &window)
{
    window.show();
    window.raise();
    window.activateWindow();
    window.setFocus();
}

class JournalButton final : public QAbstractButton {
public:
    JournalButton(QStringView label, const QRect &geometry, QWidget *parent) : QAbstractButton(parent)
    {
        setText(label.toString());
        setGeometry(geometry);
        setFocusPolicy(Qt::StrongFocus);
        setAttribute(Qt::WA_Hover);
        setCursor(Qt::PointingHandCursor);
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        SketchPainter::paintJournalButton(painter, rect(), text(), underMouse() || hasFocus(), isDown());
    }

    void keyPressEvent(QKeyEvent *event) override
    {
        if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
            event->accept();
            if (!event->isAutoRepeat())
                click();
        } else {
            QAbstractButton::keyPressEvent(event);
        }
    }
};

class Journal final : public QDialog {
public:
    Journal(QWidget &parent, const QList<LevelData> &levels, const QSet<int> &finished)
        : QDialog(&parent, Qt::Dialog | Qt::FramelessWindowHint), m_levels(levels), m_finished(finished)
    {
        setWindowTitle(PaperCopy::product.toString());
        setWindowModality(Qt::ApplicationModal);
        setFixedSize(SketchPainter::journalSize());
        setAttribute(Qt::WA_OpaquePaintEvent);
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        SketchPainter::paintJournal(painter, m_levels, m_finished);
    }

private:
    const QList<LevelData> &m_levels;
    const QSet<int> &m_finished;
};
}

GameController::GameController(Levels levels, QRect workArea)
    : m_levels(std::move(levels)),
      m_workArea(workArea.isValid() ? workArea : QApplication::primaryScreen()->availableGeometry()),
      m_title(std::make_unique<TitleWindow>(*this, m_levels))
{
    QApplication::setQuitOnLastWindowClosed(false);
    for (Sheet sheet : sheets)
        m_windows[sheetIndex(sheet)] = std::make_unique<PaperWindow>(sheet, *this);
    m_timer.setTimerType(Qt::PreciseTimer);
    m_timer.setInterval(8);
    connect(&m_timer, &QTimer::timeout, this, &GameController::advance);
    connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        if (state != Qt::ApplicationActive) {
            m_keys.clear();
            m_jump = false;
        }
    });
}

GameController::~GameController() = default;

PaperWindow &GameController::window(Sheet sheet)
{
    return *m_windows[sheetIndex(sheet)];
}

void GameController::start(bool animate)
{
    m_animate = animate;
    if (animate) {
        m_title->move(workOrigin() + QPoint((m_workArea.width() - m_title->width()) / 2,
                                           (m_workArea.height() - m_title->height()) / 2));
        showHome();
    } else {
        selectStage(0);
    }
}

void GameController::showTitle(AppScreen screen)
{
    m_screen = screen;
    m_title->setPage(screen == AppScreen::TitleChapters,
                     m_hasPausedSession && !m_world.completed(), m_finishedStages);
    focusWindow(*m_title);
}

void GameController::showHome()
{
    if (m_screen == AppScreen::Playing) {
        m_timer.stop();
        m_keys.clear();
        m_jump = false;
        for (Sheet sheet : sheets)
            window(sheet).cancelDrag();
        m_turnPage = 0;
        // Completion is recorded on the flag tick and remains visible in the chapter list.
        m_hasPausedSession = true;
    }
    if (m_journal)
        m_journal->hide();
    showTitle(AppScreen::TitleHome);
    for (Sheet sheet : sheets)
        window(sheet).hide();
}

void GameController::showChapters()
{
    showTitle(AppScreen::TitleChapters);
}

void GameController::playFromTitle()
{
    if (m_hasPausedSession && !m_world.completed())
        showPlaying();
    else
        selectStage(0);
}

void GameController::titleEscape()
{
    if (m_screen == AppScreen::TitleChapters)
        showHome();
    else if (m_screen == AppScreen::TitleHome)
        requestQuit();
}

void GameController::showPlaying()
{
    m_hasPausedSession = false;
    m_screen = AppScreen::Playing;
    // Show the saved layout before the first tick sweeps any pending drag target through physics.
    applyLayout(m_requested);
    if (m_journal)
        m_journal->hide();
    focusWindow(window(Sheet::West));
    m_title->hide();
    m_clock.restart();
    m_accumulator = 0;
    if (m_animate)
        m_timer.start();
}

void GameController::selectStage(int stage)
{
    if (stage < 0 || stage >= m_levels.stages.size())
        return;
    m_stage = stage;
    m_turnPage = 0;
    m_keys.clear();
    m_jump = false;
    const auto &level = m_levels.stages[stage];
    m_requested = placeLevel(level, m_workArea.size());
    m_world.start(level, m_requested);
    for (Sheet sheet : sheets) {
        auto &paper = window(sheet);
        paper.configure(level.paper(sheet));
        if (!level.paper(sheet).enabled())
            paper.hide();
    }
    showPlaying();
}

void GameController::cornerActivated(CornerAction action)
{
    if (m_screen != AppScreen::Playing || (m_journal && m_journal->isVisible()))
        return;
    switch (action) {
    case CornerAction::Home: showHome(); break;
    case CornerAction::Stage1:
    case CornerAction::Stage2:
    case CornerAction::Stage3:
        selectStage(static_cast<int>(action) - static_cast<int>(CornerAction::Stage1));
        break;
    case CornerAction::Reset: selectStage(m_stage); break;
    case CornerAction::Quit: requestQuit(); break;
    }
}

void GameController::requestQuit()
{
    m_timer.stop();
    m_title->hide();
    for (Sheet sheet : sheets)
        window(sheet).hide();
    if (m_journal)
        m_journal->hide();
    qApp->quit();
}

void GameController::applyLayout(const LevelLayout &layout)
{
    for (Sheet sheet : sheets) {
        const auto &state = layout[sheetIndex(sheet)];
        if (state.cropRect.isEmpty())
            continue;
        auto &paper = window(sheet);
        paper.setPaperState(state, workOrigin());
        if (!paper.isVisible())
            paper.show();
        paper.update();
    }
}

void GameController::requestPaper(Sheet sheet, PaperState target, bool translation)
{
    if (m_screen != AppScreen::Playing || (m_journal && m_journal->isVisible()))
        return;
    if (translation) {
        const auto rect = target.worldRect();
        const QPointF clamped(qBound(0.0, rect.x(), qMax(0.0, m_workArea.width() - rect.width())),
                              qBound(0.0, rect.y(), qMax(0.0, m_workArea.height() - rect.height())));
        target.worldOrigin += clamped - rect.topLeft();
    }
    const int index = sheetIndex(sheet);
    m_requested[index] = target;
    if (translation && !isLens(sheet) && findSeam(m_world.level(), m_requested, magnetRange)) {
        const qreal gap = m_requested[sheetIndex(Sheet::East)].worldRect().left()
            - m_requested[sheetIndex(Sheet::West)].worldRect().right();
        m_requested[index].worldOrigin.rx() += sheet == Sheet::West ? gap : -gap;
    }
}

void GameController::keyChanged(int key, bool pressed, bool autoRepeat)
{
    if (autoRepeat || m_screen != AppScreen::Playing || (m_journal && m_journal->isVisible()))
        return;
    if (!pressed) {
        m_keys.remove(key);
        return;
    }
    m_keys.insert(key);
    if (key >= Qt::Key_1 && key <= Qt::Key_3)
        selectStage(key - Qt::Key_1);
    else if (key == Qt::Key_R)
        selectStage(m_stage);
    else if (key == Qt::Key_Escape)
        showHome();
    else if (key == Qt::Key_Space || key == Qt::Key_Up || key == Qt::Key_W)
        m_jump = true;
}

void GameController::advance()
{
    m_accumulator += qMin(0.1, m_clock.nsecsElapsed() / 1.0e9);
    m_clock.restart();
    while (m_accumulator >= stepSeconds && m_timer.isActive()) {
        m_accumulator -= stepSeconds;
        fixedStep();
    }
}

StepEvents GameController::fixedStep()
{
    if (m_screen != AppScreen::Playing)
        return {};
    if (m_turnPage > 0 && --m_turnPage == 0) {
        selectStage(m_stage + 1);
        return {};
    }
    const int direction = int(m_keys.contains(Qt::Key_Right) || m_keys.contains(Qt::Key_D))
        - int(m_keys.contains(Qt::Key_Left) || m_keys.contains(Qt::Key_A));
    const auto seamWasOpen = m_world.seam().has_value();
    const auto events = m_world.step(m_requested, {direction, std::exchange(m_jump, false)});
    if (events.reset != ResetReason::None) {
        m_requested = m_world.layout();
        for (Sheet sheet : sheets)
            window(sheet).configure(m_world.level().paper(sheet));
    }
    if (m_animate) {
        if (events.reset != ResetReason::None)
            m_sound.play(SoundEngine::Cue::Reset);
        else if (events.completed)
            m_sound.play(SoundEngine::Cue::Finish);
        else if (events.buttonChanged)
            m_sound.play(SoundEngine::Cue::Button);
        else if (!seamWasOpen && m_world.seam())
            m_sound.play(SoundEngine::Cue::Stitch);
        else if (events.jumped)
            m_sound.play(SoundEngine::Cue::Jump);
        else if (events.landed)
            m_sound.play(SoundEngine::Cue::Land);
    }
    applyLayout(m_world.layout());
    if (events.completed) {
        m_finishedStages.insert(m_stage);
        if (m_stage + 1 == m_levels.stages.size())
            showJournal();
        else if (m_animate)
            m_turnPage = 55;
    }
    return events;
}

void GameController::showJournal()
{
    m_timer.stop();
    m_keys.clear();
    m_jump = false;
    for (Sheet sheet : sheets)
        window(sheet).cancelDrag();
    if (!m_journal) {
        m_journal = std::make_unique<Journal>(window(Sheet::West), m_levels.stages, m_finishedStages);
        auto *home = new JournalButton(PaperCopy::home, SketchPainter::journalButtonRect(0), m_journal.get());
        auto *replay = new JournalButton(PaperCopy::replay, SketchPainter::journalButtonRect(1), m_journal.get());
        QWidget::setTabOrder(home, replay);
        connect(home, &QAbstractButton::clicked, this, &GameController::showHome);
        connect(replay, &QAbstractButton::clicked, this, [this] { selectStage(0); });
        connect(m_journal.get(), &QDialog::rejected, this, &GameController::showHome);
    }
    const QPoint position = workOrigin() + m_world.window(Sheet::West).center().toPoint()
        - m_journal->rect().center();
    m_journal->move(qBound(m_workArea.left(), position.x(),
                           qMax(m_workArea.left(), m_workArea.right() - m_journal->width() + 1)),
                    qBound(m_workArea.top(), position.y(),
                           qMax(m_workArea.top(), m_workArea.bottom() - m_journal->height() + 1)));
    focusWindow(*m_journal);
    m_journal->findChild<QAbstractButton *>()->setFocus();
}

QImage GameController::journalPreview(const QSize &size) const
{
    return SketchPainter::journalDesktop(size, m_levels.stages, m_finishedStages);
}
