#pragma once

#include <QList>
#include <QRect>
#include <QWidget>

class GameController;

class BackdropWindow final : public QWidget {
public:
    explicit BackdropWindow(GameController &controller);

    void setShadowRects(const QList<QRect> &globalRects);
    void prime();
    static QRegion shadowDamage(const QList<QRect> &before, const QList<QRect> &after);
    static void paintShadows(QPainter &painter, const QList<QRect> &shadows, const QRegion &dirty);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

private:
    void paintBase(QPainter &painter, bool prewarm = false);
    GameController &m_controller;
    QList<QRect> m_shadows;
};
