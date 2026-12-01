#pragma once

#include <QFrame>

class QCheckBox;
class QComboBox;
class QLabel;
class QSlider;
class QSpinBox;

namespace MicArray {

struct NoiseReductionSettings;

class MonitorOutputPanel : public QFrame
{
    Q_OBJECT

public:
    explicit MonitorOutputPanel(QWidget *parent = nullptr);

    void restore(const NoiseReductionSettings &settings);
    void applyTo(NoiseReductionSettings &settings) const;
    void selectRawChannel(int channel);
    void setDeveloperMode(bool enabled);

signals:
    void settingsChanged();
    void gainChanged(double gainDb);
    void gainEditingFinished();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    QCheckBox *m_enabled;
    QComboBox *m_source;
    int m_rawChannel = 0;
    QSlider *m_gain;
    QLabel *m_gainValue;
    QWidget *m_bufferRow;
    QSpinBox *m_buffer;
};

} // namespace MicArray
