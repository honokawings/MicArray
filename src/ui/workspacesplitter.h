#pragma once

#include <QSplitter>

#include <functional>

namespace MicArray {

class AppSettings;

class WorkspaceSplitter final : public QSplitter
{
public:
    WorkspaceSplitter(Qt::Orientation direction, const QString &name, AppSettings *settings, QWidget *parent);
    void initialize(const QStringList &handleNames, std::function<QList<int>()> defaultSizes);
    void refreshDefaultSizes();
    void resetSizes();

protected:
    QSplitterHandle *createHandle() override;
    void showEvent(QShowEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    AppSettings *m_settings;
    std::function<QList<int>()> m_defaultSizes;
    bool m_customized = false;
    bool m_initialized = false;
};

} // namespace MicArray
