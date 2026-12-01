#pragma once

#include <QFrame>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QSpinBox;
class QToolButton;

namespace MicArray {

struct NoiseReductionSettings;

class MonitorOutputPanel : public QFrame
{
    Q_OBJECT

public:
    explicit MonitorOutputPanel(QWidget *parent = nullptr);

    void restore(const NoiseReductionSettings &settings);
    void applyTo(NoiseReductionSettings &settings) const;
    void setDeveloperMode(bool enabled);

signals:
    void settingsChanged();
    void parametersExpandedChanged(bool expanded);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    QCheckBox *m_enabled;
    QToolButton *m_parameters;
    QComboBox *m_source;
    QDoubleSpinBox *m_gain;
    QSpinBox *m_buffer;
    QFormLayout *m_form;
};

} // namespace MicArray
