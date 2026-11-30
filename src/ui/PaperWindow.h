#pragma once

#include "core/LevelData.h"

#include <QWidget>

class GameController;

enum class CornerAction { Home, Stage1, Stage2, Stage3, Reset, Quit };

class PaperWindow final : public QWidget {
public:
    PaperWindow(Sheet sheet, GameController &controller);

    void setPaperState(const PaperState &paper, const QPoint &workOrigin);
    void configure(const PaperSize &size);
    void cancelDrag();

    static Qt::Edges resizeEdges(const QSizeF &size, const QPointF &position, Qt::Edges allowed);
    static QRectF cornerButton(const QSizeF &size, CornerAction action);
    static constexpr std::array cornerActions{CornerAction::Home, CornerAction::Stage1,
        CornerAction::Stage2, CornerAction::Stage3,
        CornerAction::Reset, CornerAction::Quit};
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
    std::optional<CornerAction> buttonAt(const QPointF &position) const;
    void dragTo(const QPointF &globalPosition);

    Sheet m_sheet;
    GameController &m_controller;
    PaperSize m_size;
    QRectF m_visibleCrop;
    std::optional<PaperState> m_dragPaper;
    QPointF m_dragOrigin;
    Qt::Edges m_resizeEdges;
    Qt::Edges m_hoverEdges;
};
