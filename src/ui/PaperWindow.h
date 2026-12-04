#pragma once

#include "core/LevelData.h"
#include "render/SketchPainter.h"

#include <QWidget>
#include <optional>

class GameController;

enum class CornerAction {
    Home,
    Stage1,
    Stage2,
    Stage3,
    Stage4,
    Stage5,
    Stage6,
    Stage7,
    Stage8,
    Reset,
    Backdrop,
    Mute,
    Quit
};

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
    QPointF toLogical(const QPointF &widgetPosition) const;
    QPointF toWidget(const QPointF &logicalPosition) const;
    static constexpr std::array cornerActions{
        CornerAction::Home, CornerAction::Stage1, CornerAction::Stage2, CornerAction::Stage3,
        CornerAction::Stage4, CornerAction::Stage5, CornerAction::Stage6,
        CornerAction::Stage7, CornerAction::Stage8,
        CornerAction::Reset, CornerAction::Backdrop, CornerAction::Mute, CornerAction::Quit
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
};
