#pragma once

#include "app/appsettings.h"

#include <QVector>
#include <QWidget>

namespace MicArray {

class ArrayLevelWidget : public QWidget
{
    Q_OBJECT

public:
    explicit ArrayLevelWidget(QWidget *parent = nullptr);
    void setLevels(const QVector<float> &levelsDbfs);
    void setColorRange(ArrayLevelRange range);
    void clearLevels();
    void setSelectedChannel(int channel);
    int selectedChannel() const { return m_selectedChannel; }
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

signals:
    void channelSelected(int channel);

protected:
    bool event(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

private:
    QRectF gridRect() const;
    bool showsReadout() const;
    int channelAt(const QPointF &point) const;
    QString levelText(int channel) const;
    void chooseChannel(int channel);

    QVector<float> m_levels;
    ArrayLevelRange m_colorRange;
    int m_selectedChannel = 0;
    int m_hoverChannel = -1;
    int m_pressedChannel = -1;
};

} // namespace MicArray
