#pragma once

#include <QObject>
#include <QSettings>

#include <memory>

class QAction;
class QWidget;

namespace MicArray {

class DeveloperAccess : public QObject
{
    Q_OBJECT

public:
    explicit DeveloperAccess(QWidget *window);
    DeveloperAccess(QWidget *window, std::unique_ptr<QSettings> machineSettings);

    QAction *action() const;
    bool isUnlocked() const;

signals:
    void unlockedChanged(bool unlocked);

private:
    QString readCredential() const;
    void toggleAccess();
    void setUnlocked(bool unlocked);

    QWidget *m_window;
    QAction *m_action;
    std::unique_ptr<QSettings> m_machineSettings;
    bool m_unlocked = false;
};

} // namespace MicArray
