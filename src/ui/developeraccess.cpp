#include "ui/developeraccess.h"

#include <QAction>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFutureWatcher>
#include <QLabel>
#include <QLineEdit>
#include <QPasswordDigestor>
#include <QPushButton>
#include <QRegularExpression>
#include <QVBoxLayout>
#include <QtConcurrentRun>

namespace MicArray {
namespace {

std::unique_ptr<QSettings> systemDeveloperSettings()
{
#ifdef Q_OS_WIN
    constexpr auto format = QSettings::Registry64Format;
#else
    constexpr auto format = QSettings::NativeFormat;
#endif
    return std::make_unique<QSettings>(
        format, QSettings::SystemScope, QStringLiteral("MicArray"), QStringLiteral("MicArray"));
}

bool passwordMatches(QByteArray password, const QByteArray &salt, const QByteArray &expected)
{
    const QByteArray derived = QPasswordDigestor::deriveKeyPbkdf2(
        QCryptographicHash::Sha256, password, salt, 600000, 32);
    password.fill('\0');
    if (derived.size() != expected.size()) {
        return false;
    }
    unsigned difference = 0;
    for (qsizetype index = 0; index < derived.size(); ++index) {
        difference |= static_cast<unsigned char>(derived[index] ^ expected[index]);
    }
    return difference == 0;
}

} // namespace

DeveloperAccess::DeveloperAccess(QWidget *window)
    : DeveloperAccess(window, systemDeveloperSettings())
{
}

DeveloperAccess::DeveloperAccess(QWidget *window, std::unique_ptr<QSettings> machineSettings)
    : QObject(window)
    , m_window(window)
    , m_action(new QAction(tr("开发者模式…"), this))
    , m_machineSettings(std::move(machineSettings))
{
    m_machineSettings->setFallbacksEnabled(false);
    m_action->setObjectName(QStringLiteral("developerModeAction"));
    connect(m_action, &QAction::triggered, this, &DeveloperAccess::toggleAccess);
}

QAction *DeveloperAccess::action() const
{
    return m_action;
}

bool DeveloperAccess::isUnlocked() const
{
    return m_unlocked;
}

QString DeveloperAccess::readCredential() const
{
    m_machineSettings->sync();
    return m_machineSettings->value(QStringLiteral("developer/credential")).toString();
}

void DeveloperAccess::setUnlocked(bool unlocked)
{
    m_unlocked = unlocked;
    m_action->setText(unlocked ? tr("退出开发者模式") : tr("开发者模式…"));
    emit unlockedChanged(unlocked);
}

void DeveloperAccess::toggleAccess()
{
    if (m_unlocked) {
        setUnlocked(false);
        return;
    }

    static const QRegularExpression credentialFormat(
        QStringLiteral("\\Av1:([0-9a-f]{32}):([0-9a-f]{64})\\z"));
    const QString policy = readCredential();
    const auto credential = credentialFormat.match(policy);
    auto *dialog = new QDialog(m_window);
    connect(this, &QObject::destroyed, dialog, &QWidget::close);
    dialog->setObjectName(QStringLiteral("developerLoginDialog"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("开发者模式"));
    dialog->setMinimumWidth(320);
    auto *layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(20, 20, 20, 16);
    layout->setSpacing(10);
    auto *buttons = new QDialogButtonBox(dialog);

    if (credential.hasMatch()) {
        auto *label = new QLabel(tr("开发者密码"), dialog);
        auto *field = new QLineEdit(dialog);
        field->setObjectName(QStringLiteral("developerPassword"));
        field->setEchoMode(QLineEdit::Password);
        field->setAccessibleName(label->text());
        label->setBuddy(field);
        auto *message = new QLabel(dialog);
        message->setObjectName(QStringLiteral("developerLoginFeedback"));
        message->setWordWrap(true);
        message->hide();
        layout->addWidget(label);
        layout->addWidget(field);
        layout->addWidget(message);
        auto *unlock = buttons->addButton(tr("解锁"), QDialogButtonBox::AcceptRole);
        unlock->setProperty("primaryAction", true);
        unlock->setDefault(true);
        unlock->setEnabled(false);
        buttons->addButton(tr("取消"), QDialogButtonBox::RejectRole);
        connect(field, &QLineEdit::textChanged, unlock, [unlock](const QString &text) {
            unlock->setEnabled(!text.isEmpty());
        });

        const QByteArray salt = QByteArray::fromHex(credential.captured(1).toLatin1());
        const QByteArray expected = QByteArray::fromHex(credential.captured(2).toLatin1());
        connect(unlock, &QPushButton::clicked, dialog, [=, this] {
            QByteArray password = field->text().toUtf8();
            field->clear();
            field->setEnabled(false);
            message->setText(tr("正在验证密码…"));
            message->show();
            auto *watcher = new QFutureWatcher<bool>(dialog);
            connect(watcher, &QFutureWatcher<bool>::finished, dialog, [=, this] {
                const bool matched = watcher->result();
                watcher->deleteLater();
                if (!dialog->isVisible()) {
                    return;
                }
                if (readCredential() != policy) {
                    // The administrator replaced or revoked the password while the prompt was open.
                    dialog->reject();
                    toggleAccess();
                    return;
                }
                if (matched) {
                    dialog->accept();
                    setUnlocked(true);
                    return;
                }
                message->setText(tr("密码错误，请重新输入。"));
                field->setEnabled(true);
                field->setFocus();
            });
            watcher->setFuture(QtConcurrent::run(passwordMatches, std::move(password), salt, expected));
        });
        field->setFocus();
    } else {
        auto *message = new QLabel(tr("本机尚未配置有效的开发者密码，请联系管理员。"), dialog);
        message->setWordWrap(true);
        layout->addWidget(message);
        buttons->addButton(tr("关闭"), QDialogButtonBox::RejectRole);
    }

    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    m_action->setEnabled(false);
    connect(dialog, &QDialog::finished, this, [this] {
        m_action->setEnabled(true);
    });
    dialog->open();
}

} // namespace MicArray
