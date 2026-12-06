#pragma once

#include "core/LevelLoader.h"

#include <QElapsedTimer>
#include <QPicture>
#include <QSet>
#include <QTimer>
#include <QWidget>
#include <optional>

class GameController;

class TitleWindow final : public QWidget {
public:
    TitleWindow(GameController &controller, const Levels &levels);

    void setPage(bool chapters, bool canResume, const QSet<int> &finished);
    // Logical (580x380) rects are used by SketchPainter; widget rects are scaled for hit testing.
    static constexpr QSize logicalSize() { return {580, 380}; }
    qreal displayScale() const { return m_scale; }
    QRectF logicalButtonRect(int index) const;
    QRectF logicalTutorialButtonRect(int index) const;
    QRectF logicalMuteButtonRect() const;
    QRectF logicalBackdropButtonRect() const;
    QRectF logicalDioramaRect() const;
    QRectF buttonRect(int index) const;
    QRectF tutorialButtonRect(int index) const;
    QRectF muteButtonRect() const;
    QRectF backdropButtonRect() const;
    QRectF dioramaRect() const;
    QString buttonText(int index) const;
    int buttonCount() const;
    int highlightedButton() const { return m_hover.index >= 0 && !m_hover.tutorial ? m_hover.index : m_selected; }
    bool tutorialHovered(int index) const { return m_hover.index == index && m_hover.tutorial; }
    bool muteHovered() const { return m_hoverMute; }
    bool backdropHovered() const { return m_hoverBackdrop; }
    qreal pokeAge() const;
    int pokeCount() const { return m_pokeCount; }
    bool isMuted() const;
    bool isBackdropEnabled() const;
    bool isChapterPage() const { return m_chapters; }
    bool chapterFinished(int index) const { return m_finished.contains(index); }
    int finishedCount() const { return m_finished.size(); }
    const Levels &levels() const { return m_levels; }
    const LevelLayout &thumbnailLayout(int index) const { return m_thumbnails[index]; }
    QPicture &thumbnailInk(int index) const { return m_thumbnailInk[index]; }
    void updateToggles();

protected:
    void paintEvent(QPaintEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void closeEvent(QCloseEvent *event) override;

private:
    struct ButtonTarget {
        int index = -1;
        bool tutorial = false;

        bool operator==(const ButtonTarget &other) const
        {
            return index == other.index && tutorial == other.tutorial;
        }
    };

    struct ButtonHighlights {
        int card;
        int tutorial;
    };

    void scheduleFrame();
    void activate(ButtonTarget button);
    void hoverAt(const QPointF &position);
    void updateHighlights(ButtonHighlights previous);
    ButtonTarget buttonAt(const QPointF &position) const;
    ButtonHighlights buttonHighlights() const { return {highlightedButton(), m_hover.tutorial ? m_hover.index : -1}; }
    QRectF widgetRect(const QRectF &logicalRect) const;

    GameController &m_controller;
    const Levels &m_levels;
    QList<LevelLayout> m_thumbnails;
    mutable QList<QPicture> m_thumbnailInk;
    QSet<int> m_tutorials;
    qreal m_scale = 1.0;
    QSet<int> m_finished;
    QTimer m_timer;
    QElapsedTimer m_clock;
    qint64 m_frame = 0;
    qint64 m_pokeFrame = -1000;
    int m_pokeCount = 0;
    bool m_chapters = false;
    bool m_canResume = false;
    int m_selected = 0;
    ButtonTarget m_hover;
    ButtonTarget m_pressed;
    bool m_hoverMute = false;
    bool m_pressedMute = false;
    bool m_hoverBackdrop = false;
    bool m_pressedBackdrop = false;
    std::optional<QPoint> m_dragOffset;
};
