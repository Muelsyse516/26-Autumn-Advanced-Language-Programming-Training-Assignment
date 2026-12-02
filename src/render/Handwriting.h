#pragma once

#include <QColor>
#include <QPainterPath>
#include <QStringView>
#include <QTransform>
#include <QVector>

class QPainter;

namespace Handwriting {
struct Stroke {
    QPainterPath ink;
    qreal opacity;
};

struct Layout {
    QString text;
    QVector<Stroke> strokes;
    QRectF inkBounds;
    qreal advance = 0;
};

struct DrawRecord {
    QString text;
    QRectF inkBounds;
    qsizetype strokeCount;
};

// Records the actual painter transform and paths submitted by draw().
class Audit final {
public:
    explicit Audit(const QPainter *painter = nullptr);
    ~Audit();
    Audit(const Audit &) = delete;
    Audit &operator=(const Audit &) = delete;
    const QVector<DrawRecord> &records() const { return m_records; }
    static bool recording();

private:
    friend void draw(QPainter &, const Layout &, const QColor &);
    const QPainter *m_painter;
    Audit *m_previous;
    QVector<DrawRecord> m_records;
};

QStringView repertoire();
bool isSupported(QStringView text);
Layout layout(QStringView text, qreal height, const QTransform &pose = {});
Layout fit(QStringView text, qreal height, const QRectF &area,
           Qt::Alignment alignment = Qt::AlignLeft | Qt::AlignVCenter,
           const QTransform &pose = {});
Layout fitCached(QStringView text, qreal height, const QRectF &area, Qt::Alignment alignment);
void draw(QPainter &painter, const Layout &layout, const QColor &color);
}
