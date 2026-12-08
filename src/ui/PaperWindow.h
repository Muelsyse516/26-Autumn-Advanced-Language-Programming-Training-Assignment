#pragma once

#include "core/LevelData.h"
#include "render/SketchPainter.h"

#include <QWidget>
#include <optional>

class GameController;

enum class CornerAction {
    Reset,
    Backdrop,
    Quit
};

enum class PauseAction { Continue, Restart, Chapters, Music, Title };

class PaperWindow final : public QWidget {
public:
    PaperWindow(Sheet sheet, GameController &controller);

    bool setPaperState(const PaperState &paper, const QRect &screenGeometry);
    void present();
    void updateControls();
    void invalidatePage();
    void configure(const PaperSize &size);
    void cancelDrag();

    static Qt::Edges resizeEdges(const QSizeF &size, const QPointF &position, Qt::Edges allowed);
    static QRectF cornerButton(const QSizeF &size, CornerAction action);
    QRectF widgetCornerButton(CornerAction action) const;
    QRectF pauseBadge() const;
    QPointF toLogical(const QPointF &widgetPosition) const;
    QPointF toWidget(const QPointF &logicalPosition) const;
    static constexpr std::array cornerActions{
        CornerAction::Reset, CornerAction::Backdrop, CornerAction::Quit
    };
    static constexpr int buttonCount = cornerActions.size();

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void keyReleaseEvent(QKeyEvent *event) override;
    void closeEvent(QCloseEvent *event) override;

private:
    void updateCursor(const QPointF &position);
    void clearHover();
    std::optional<CornerAction> buttonAt(const QPointF &position) const;
    bool versoClipAt(const QPointF &position) const;
    void dragTo(const QPointF &globalPosition);

    Sheet m_sheet;
    GameController &m_controller;
    PaperSize m_size;
    QRectF m_visibleCrop;
    PaperPaintState m_paintState;
    bool m_repaintPage = true;
    std::optional<PaperState> m_dragPaper;
    QPointF m_dragOrigin;
    Qt::Edges m_resizeEdges;
    Qt::Edges m_hoverEdges;
    std::optional<CornerAction> m_hoverAction;
    bool m_hoverClip = false;
    bool m_hoverBadge = false;
};

class PauseCard final : public QWidget {
public:
    PauseCard(PaperWindow &paper, GameController &controller);

    void placeOver(const PaperWindow &paper, qreal displayScale);
    QRectF buttonRect(PauseAction action) const;
    static QSizeF logicalSize();
    static QRectF logicalButton(PauseAction action);
    static constexpr std::array actions{
        PauseAction::Continue, PauseAction::Restart, PauseAction::Chapters,
        PauseAction::Music, PauseAction::Title
    };

protected:
    void paintEvent(QPaintEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void closeEvent(QCloseEvent *event) override;

private:
    void hoverAt(const QPointF &position);

    GameController &m_controller;
    std::optional<PauseAction> m_hover;
    std::optional<PauseAction> m_pressed;
};
