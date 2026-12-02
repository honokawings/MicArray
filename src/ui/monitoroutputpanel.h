#pragma once

#include <QFrame>

class QCheckBox;
class QComboBox;
class QLabel;
class QSpinBox;

namespace MicArray {

struct NoiseReductionSettings;
class ParameterSlider;

class MonitorOutputPanel : public QFrame
{
    Q_OBJECT

public:
    explicit MonitorOutputPanel(QWidget *parent = nullptr);

    void restore(const NoiseReductionSettings &settings);
    void applyTo(NoiseReductionSettings &settings) const;
    void selectRawChannel(int channel);
    void setDeveloperMode(bool enabled);
    void setDefaultGainDb(double gainDb);
    void setExternalReferenceEnabled(bool enabled);

signals:
    void settingsChanged();
    void gainChanged(double gainDb);
    void gainEditingFinished();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void updateGainText();

    QCheckBox *m_enabled;
    QComboBox *m_source;
    int m_rawChannel = 0;
    ParameterSlider *m_gain;
    int m_defaultGain = 0;
    QLabel *m_gainValue;
    QWidget *m_bufferRow;
    QSpinBox *m_buffer;
};

} // namespace MicArray
