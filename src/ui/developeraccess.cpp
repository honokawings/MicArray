#include "ui/developeraccess.h"

#include <QAction>
#include <QCheckBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QLabel>
#include <QLineEdit>
#include <QLockFile>
#include <QPasswordDigestor>
#include <QPushButton>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

#include <array>

namespace MicArray {
namespace {

const QString credentialKey = QStringLiteral("developer/credential");

std::unique_ptr<QSettings> developerSettings(QSettings::Scope scope)
{
#ifdef Q_OS_WIN
    constexpr auto format = QSettings::Registry64Format;
#else
    constexpr auto format = QSettings::NativeFormat;
#endif
    // Keep the existing machine policy and keep the private credential outside resettable preferences.
    return std::make_unique<QSettings>(format, scope, QStringLiteral("MicArray"),
        scope == QSettings::SystemScope ? QStringLiteral("MicArray") : QStringLiteral("DeveloperAccess"));
}

QByteArray passwordHash(const QByteArray &password, const QByteArray &salt)
{
    return QPasswordDigestor::deriveKeyPbkdf2(QCryptographicHash::Sha256, password, salt, 600000, 32);
}

bool passwordMatches(const QByteArray &password, const QString &credential)
{
    if (credential.isEmpty()) {
        return password == "admin";
    }
    const QByteArray salt = QByteArray::fromHex(credential.section(':', 1, 1).toLatin1());
    const QByteArray expected = QByteArray::fromHex(credential.section(':', 2).toLatin1());
    const QByteArray derived = passwordHash(password, salt);
    if (derived.size() != expected.size()) {
        return false;
    }
    unsigned difference = 0;
    for (qsizetype index = 0; index < derived.size(); ++index) {
        difference |= static_cast<unsigned char>(derived[index] ^ expected[index]);
    }
    return difference == 0;
}

QString newCredential(const QByteArray &password)
{
    std::array<quint32, 4> random;
    QRandomGenerator::system()->fillRange(random.data(), random.size());
    const QByteArray salt(reinterpret_cast<const char *>(random.data()), sizeof(random));
    return QStringLiteral("v1:%1:%2").arg(QString::fromLatin1(salt.toHex()),
                                         QString::fromLatin1(passwordHash(password, salt).toHex()));
}

QLineEdit *addPasswordField(QFormLayout *form, const QString &label, const QString &name)
{
    auto *field = new QLineEdit;
    field->setObjectName(name);
    field->setEchoMode(QLineEdit::Password);
    field->setAccessibleName(label);
    form->addRow(label, field);
    return field;
}

struct PasswordResult {
    bool matched = false;
    QString replacement;
};

} // namespace

DeveloperAccess::DeveloperAccess(QWidget *window)
    : DeveloperAccess(window, developerSettings(QSettings::SystemScope), developerSettings(QSettings::UserScope))
{
}

DeveloperAccess::DeveloperAccess(QWidget *window, std::unique_ptr<QSettings> machineSettings,
                                 std::unique_ptr<QSettings> userSettings)
    : QObject(window)
    , m_window(window)
    , m_action(new QAction(tr("开发者模式…"), this))
    , m_changePassword(new QAction(tr("修改管理员密码…"), this))
    , m_machineSettings(std::move(machineSettings))
    , m_userSettings(std::move(userSettings))
{
    m_machineSettings->setFallbacksEnabled(false);
    m_userSettings->setFallbacksEnabled(false);
    m_action->setObjectName(QStringLiteral("developerModeAction"));
    m_changePassword->setObjectName(QStringLiteral("changeAdminPasswordAction"));
    m_changePassword->setVisible(false);
    connect(m_action, &QAction::triggered, this, [this] {
        if (m_unlocked) {
            setUnlocked(false);
        } else {
            openPasswordDialog(false);
        }
    });
    connect(m_changePassword, &QAction::triggered, this, [this] {
        if (m_unlocked) {
            openPasswordDialog(true);
        }
    });
}

QAction *DeveloperAccess::action() const
{
    return m_action;
}

QAction *DeveloperAccess::changePasswordAction() const
{
    return m_changePassword;
}

bool DeveloperAccess::isUnlocked() const
{
    return m_unlocked;
}

std::optional<DeveloperAccess::Credential> DeveloperAccess::readCredential() const
{
    static const QRegularExpression format(QStringLiteral("\\Av1:[0-9a-f]{32}:[0-9a-f]{64}\\z"));
    for (QSettings *store : {m_machineSettings.get(), m_userSettings.get()}) {
        QString encoded;
#ifdef Q_OS_WIN
        if (store->format() == QSettings::Registry64Format) {
            // QSettings reports a missing value for both an absent key and a denied registry read.
            // Only a genuinely absent credential may fall through to another scope or the factory password.
            const QString path = QStringLiteral("SOFTWARE\\%1\\%2\\developer")
                                     .arg(store->organizationName(), store->applicationName());
            const HKEY root = store->scope() == QSettings::SystemScope ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
            std::array<wchar_t, 102> value{};
            DWORD bytes = sizeof(value);
            HKEY handle = nullptr;
            LSTATUS status = RegOpenKeyExW(root, reinterpret_cast<LPCWSTR>(path.utf16()), 0,
                                          KEY_QUERY_VALUE | KEY_WOW64_64KEY, &handle);
            if (status == ERROR_SUCCESS) {
                status = RegGetValueW(handle, nullptr, L"credential", RRF_RT_REG_SZ | RRF_NOEXPAND,
                                      nullptr, value.data(), &bytes);
                RegCloseKey(handle);
            }
            if (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND) {
                continue;
            }
            if (status != ERROR_SUCCESS || bytes < sizeof(wchar_t) || bytes % sizeof(wchar_t) != 0) {
                return std::nullopt;
            }
            encoded = QString::fromWCharArray(value.data(), bytes / sizeof(wchar_t) - 1);
        } else
#endif
        {
            store->sync();
            const QVariant value = store->value(credentialKey);
            if (store->status() != QSettings::NoError) {
                return std::nullopt;
            }
            if (!store->contains(credentialKey)) {
                continue;
            }
            encoded = value.toString();
        }
        if (!format.match(encoded).hasMatch()) {
            return std::nullopt;
        }
        return Credential{store, encoded};
    }
    return Credential{};
}

QString DeveloperAccess::replaceCredential(const Credential &previous, const QString &replacement)
{
    QSettings *store = previous.store ? previous.store : m_userSettings.get();
    const QByteArray id = QCryptographicHash::hash(store->fileName().toUtf8(), QCryptographicHash::Sha256);
    QLockFile lock(QDir::temp().filePath(QStringLiteral("MicArray-password-%1.lock").arg(QString::fromLatin1(id.toHex()))));
    if (!lock.tryLock(0)) {
        return tr("其他窗口正在修改密码，请稍后重试。");
    }
    if (readCredential() != previous) {
        return tr("密码配置已更新，请关闭窗口后重试。");
    }
    store->setValue(credentialKey, replacement);
    store->sync();
    if (store->status() != QSettings::NoError || readCredential() != Credential{store, replacement}) {
        return tr("密码未保存，请检查密码配置的写入权限后重试。");
    }
    return {};
}

void DeveloperAccess::setUnlocked(bool unlocked)
{
    m_unlocked = unlocked;
    m_action->setText(unlocked ? tr("退出开发者模式") : tr("开发者模式…"));
    m_changePassword->setVisible(unlocked);
    emit unlockedChanged(unlocked);
}

void DeveloperAccess::openPasswordDialog(bool changing, const QString &notice)
{
    const auto credential = readCredential();
    auto *dialog = new QDialog(m_window);
    connect(this, &QObject::destroyed, dialog, &QWidget::close);
    dialog->setObjectName(changing ? QStringLiteral("changeAdminPasswordDialog") : QStringLiteral("developerLoginDialog"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(changing ? tr("修改管理员密码") : tr("开发者模式"));
    dialog->setMinimumWidth(350);
    auto *layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(20, 20, 20, 16);
    layout->setSpacing(12);
    auto *message = new QLabel(dialog);
    message->setObjectName(QStringLiteral("developerLoginFeedback"));
    message->setWordWrap(true);
    message->setTextFormat(Qt::PlainText);
    auto *buttons = new QDialogButtonBox(dialog);
    auto *cancel = buttons->addButton(tr("关闭"), QDialogButtonBox::RejectRole);

    if (!credential) {
        message->setText(tr("无法读取有效的管理员密码配置。请联系设备管理员恢复配置。"));
    } else if (changing && credential->store == m_machineSettings.get() && !m_machineSettings->isWritable()) {
        message->setText(tr("本机使用统一的管理员密码。请以系统管理员身份启动 MicArray 后修改。"));
    } else {
        auto *fields = new QWidget(dialog);
        auto *form = new QFormLayout(fields);
        form->setContentsMargins(0, 0, 0, 0);
        form->setRowWrapPolicy(QFormLayout::WrapLongRows);
        auto *current = addPasswordField(form, changing ? tr("当前密码") : tr("管理员密码"),
                                         QStringLiteral("developerPassword"));
        QLineEdit *next = nullptr;
        QLineEdit *confirmation = nullptr;
        if (changing) {
            next = addPasswordField(form, tr("新密码"), QStringLiteral("newAdminPassword"));
            confirmation = addPasswordField(form, tr("确认新密码"), QStringLiteral("confirmAdminPassword"));
        }
        auto *show = new QCheckBox(tr("显示密码"), fields);
        form->addRow(QString(), show);
        connect(show, &QCheckBox::toggled, fields, [=](bool visible) {
            for (QLineEdit *edit : {current, next, confirmation}) {
                if (edit) {
                    edit->setEchoMode(visible ? QLineEdit::Normal : QLineEdit::Password);
                }
            }
        });
        layout->addWidget(fields);
        if (!notice.isEmpty()) {
            message->setText(notice);
        } else if (!changing && !credential->store) {
            message->setText(tr("初始管理员密码为 admin。"));
        } else if (changing) {
            message->setText(credential->store == m_machineSettings.get()
                ? tr("更改将应用于这台设备的所有系统用户。") : tr("更改将应用于当前系统用户。"));
        } else {
            message->hide();
        }

        cancel->setText(tr("取消"));
        auto *submit = buttons->addButton(changing ? tr("保存") : tr("解锁"), QDialogButtonBox::AcceptRole);
        submit->setProperty("primaryAction", true);
        submit->setDefault(true);
        submit->setEnabled(false);
        const auto updateSubmit = [=] {
            submit->setEnabled(fields->isEnabled() && !current->text().isEmpty()
                               && (!changing || (!next->text().isEmpty() && !confirmation->text().isEmpty())));
        };
        for (QLineEdit *edit : {current, next, confirmation}) {
            if (edit) {
                connect(edit, &QLineEdit::textChanged, submit, updateSubmit);
            }
        }
        connect(submit, &QPushButton::clicked, dialog, [=, this] {
            const auto showError = [message](QLineEdit *field, const QString &text) {
                message->setText(text);
                message->show();
                field->setFocus();
                field->selectAll();
            };
            if (changing && next->text() != confirmation->text()) {
                showError(confirmation, tr("两次输入的新密码不一致。"));
                return;
            }
            if (changing && next->text() == current->text()) {
                showError(next, tr("新密码与当前密码相同。"));
                return;
            }
            fields->setEnabled(false);
            submit->setEnabled(false);
            message->setText(tr("正在验证密码…"));
            message->show();
            auto *watcher = new QFutureWatcher<PasswordResult>(dialog);
            connect(watcher, &QFutureWatcher<PasswordResult>::finished, dialog, [=, this] {
                const auto result = watcher->result();
                watcher->deleteLater();
                if (!dialog->isVisible()) {
                    return;
                }
                if (readCredential() != credential) {
                    dialog->reject();
                    if (m_unlocked) {
                        setUnlocked(false);
                    }
                    openPasswordDialog(false, tr("管理员密码已变更，请使用当前密码重新登录。"));
                    return;
                }
                if (!result.matched) {
                    fields->setEnabled(true);
                    current->clear();
                    showError(current, changing ? tr("当前密码错误，请重新输入。") : tr("密码错误，请重新输入。"));
                    return;
                }
                if (!changing) {
                    dialog->accept();
                    setUnlocked(true);
                    return;
                }
                const QString error = replaceCredential(*credential, result.replacement);
                if (!error.isEmpty()) {
                    fields->setEnabled(true);
                    showError(current, error);
                    updateSubmit();
                    return;
                }
                current->clear();
                next->clear();
                confirmation->clear();
                fields->hide();
                submit->hide();
                cancel->setText(tr("完成"));
                cancel->setDefault(true);
                cancel->setFocus();
                message->setText(tr("管理员密码已更新。"));
                dialog->adjustSize();
            });
            watcher->setFuture(QtConcurrent::run([encoded = credential->value, password = current->text().toUtf8(),
                                                   newPassword = changing ? next->text().toUtf8() : QByteArray()]() mutable {
                PasswordResult result;
                result.matched = passwordMatches(password, encoded);
                password.fill('\0');
                if (result.matched && !newPassword.isEmpty()) {
                    result.replacement = newCredential(newPassword);
                }
                newPassword.fill('\0');
                return result;
            }));
        });
        current->setFocus();
    }

    layout->addWidget(message);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    m_action->setEnabled(false);
    m_changePassword->setEnabled(false);
    connect(dialog, &QDialog::finished, this, [this] {
        m_action->setEnabled(true);
        m_changePassword->setEnabled(true);
    });
    dialog->open();
}

} // namespace MicArray
