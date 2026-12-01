#pragma once

#include <QObject>
#include <QSettings>

#include <memory>
#include <optional>

class QAction;
class QWidget;

namespace MicArray {

class DeveloperAccess : public QObject
{
    Q_OBJECT

public:
    explicit DeveloperAccess(QWidget *window);
    DeveloperAccess(QWidget *window, std::unique_ptr<QSettings> machineSettings,
                    std::unique_ptr<QSettings> userSettings);

    QAction *action() const;
    QAction *changePasswordAction() const;
    bool isUnlocked() const;

signals:
    void unlockedChanged(bool unlocked);

private:
    struct Credential {
        QSettings *store = nullptr;
        QString value;

        bool operator==(const Credential &) const = default;
    };

    std::optional<Credential> readCredential() const;
    QString replaceCredential(const Credential &previous, const QString &replacement);
    void openPasswordDialog(bool changing, const QString &notice = {});
    void setUnlocked(bool unlocked);

    QWidget *m_window;
    QAction *m_action;
    QAction *m_changePassword;
    std::unique_ptr<QSettings> m_machineSettings;
    std::unique_ptr<QSettings> m_userSettings;
    bool m_unlocked = false;
};

} // namespace MicArray
