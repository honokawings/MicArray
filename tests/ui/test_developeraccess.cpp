#include "ui/developeraccess.h"

#include <QAction>
#include <QCheckBox>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThreadPool>
#include <QUuid>

using namespace MicArray;

namespace {

const QString key = QStringLiteral("developer/credential");

// PBKDF2-HMAC-SHA256 reference vector for the UTF-8 password "test-fixture".
const QString testCredential = QStringLiteral(
    "v1:000102030405060708090a0b0c0d0e0f:"
    "3252d50f7c430d58401798dc50e8bdd3f356220157155f2d44cd701612f98149");

std::unique_ptr<QSettings> settingsAt(const QTemporaryDir &directory, const QString &name = "machine.ini")
{
    return std::make_unique<QSettings>(directory.filePath(name), QSettings::IniFormat);
}

QDialog *activeDialog(QWidget &window)
{
    for (QDialog *dialog : window.findChildren<QDialog *>()) {
        if (dialog->isVisible()) {
            return dialog;
        }
    }
    return nullptr;
}

void submitLogin(DeveloperAccess &access, QWidget &window, const QString &password)
{
    if (!activeDialog(window)) {
        access.action()->trigger();
    }
    auto *dialog = activeDialog(window);
    QVERIFY(dialog);
    auto *current = dialog->findChild<QLineEdit *>(QStringLiteral("developerPassword"));
    QVERIFY(current);
    current->setText(password);
    QTest::keyClick(current, Qt::Key_Return);
}

void submitChange(QDialog *dialog, const QString &password, const QString &replacement, const QString &confirm)
{
    QVERIFY(dialog);
    auto *current = dialog->findChild<QLineEdit *>(QStringLiteral("developerPassword"));
    auto *next = dialog->findChild<QLineEdit *>(QStringLiteral("newAdminPassword"));
    auto *confirmation = dialog->findChild<QLineEdit *>(QStringLiteral("confirmAdminPassword"));
    QVERIFY(current && next && confirmation);
    current->setText(password);
    next->setText(replacement);
    confirmation->setText(confirm);
    QTest::keyClick(confirmation, Qt::Key_Return);
}

} // namespace

class DeveloperAccessTest : public QObject
{
    Q_OBJECT

private slots:
    void invalidCredential_data();
    void invalidCredential();
    void factoryPasswordCanBeChangedAndPersists();
#ifdef Q_OS_WIN
    void missingNativeRegistryPolicyAllowsFirstLogin();
#endif
    void machinePasswordOverridesUserAndCanBeRotated();
    void cancelPendingVerification();
    void cancelPendingChange();
    void rotatedPasswordCannotUnlockAnOpenPrompt();
    void concurrentChangeRequiresNewLogin();
};

void DeveloperAccessTest::invalidCredential_data()
{
    QTest::addColumn<QString>("scope");
    QTest::addColumn<QString>("value");
    QTest::newRow("malformed machine policy wins") << QStringLiteral("machine.ini") << QStringLiteral("v1:00:00");
    QTest::newRow("empty machine policy wins") << QStringLiteral("machine.ini") << QStringLiteral("");
    QTest::newRow("malformed user credential") << QStringLiteral("user.ini") << QStringLiteral("v1:broken");
    QTest::newRow("empty user credential") << QStringLiteral("user.ini") << QStringLiteral("");
}

void DeveloperAccessTest::invalidCredential()
{
    QFETCH(QString, scope);
    QFETCH(QString, value);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    if (scope == QStringLiteral("machine.ini")) {
        settingsAt(directory, "user.ini")->setValue(key, testCredential);
    }
    settingsAt(directory, scope)->setValue(key, value);
    QWidget window;
    DeveloperAccess access(&window, settingsAt(directory), settingsAt(directory, "user.ini"));
    access.action()->trigger();
    auto *dialog = activeDialog(window);
    QVERIFY(dialog);
    QVERIFY(!dialog->findChild<QLineEdit *>());
    auto *feedback = dialog->findChild<QLabel *>(QStringLiteral("developerLoginFeedback"));
    QVERIFY(feedback && feedback->text().contains(QStringLiteral("无法读取")));
    dialog->reject();
    QVERIFY(!access.isUnlocked());
}

void DeveloperAccessTest::factoryPasswordCanBeChangedAndPersists()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QWidget window;
    DeveloperAccess access(&window, settingsAt(directory), settingsAt(directory, "user.ini"));
    QVERIFY(!access.isUnlocked());
    QVERIFY(!access.changePasswordAction()->isVisible());
    submitLogin(access, window, QStringLiteral("wrong"));
    auto *dialog = activeDialog(window);
    auto *feedback = dialog->findChild<QLabel *>(QStringLiteral("developerLoginFeedback"));
    auto *current = dialog->findChild<QLineEdit *>();
    auto *show = dialog->findChild<QCheckBox *>();
    QVERIFY(feedback && current && show);
    QCOMPARE(current->echoMode(), QLineEdit::Password);
    QTRY_VERIFY_WITH_TIMEOUT(feedback->text().contains(QStringLiteral("密码错误")), 15000);
    QVERIFY(!access.isUnlocked());
    show->click();
    QCOMPARE(current->echoMode(), QLineEdit::Normal);
    show->click();
    QCOMPARE(current->echoMode(), QLineEdit::Password);
    submitLogin(access, window, QStringLiteral("admin"));
    QTRY_VERIFY_WITH_TIMEOUT(access.isUnlocked(), 15000);
    QVERIFY(access.changePasswordAction()->isVisible());

    access.changePasswordAction()->trigger();
    dialog = activeDialog(window);
    QVERIFY(dialog);
    feedback = dialog->findChild<QLabel *>(QStringLiteral("developerLoginFeedback"));
    const QString replacement = QStringLiteral("测试! 新密碼🔈");
    submitChange(dialog, "admin", replacement, "no match");
    QVERIFY(feedback->text().contains(QStringLiteral("不一致")));
    submitChange(dialog, "admin", "admin", "admin");
    QVERIFY(feedback->text().contains(QStringLiteral("相同")));
    submitChange(dialog, "wrong", replacement, replacement);
    QTRY_VERIFY_WITH_TIMEOUT(feedback->text().contains(QStringLiteral("当前密码错误")), 15000);
    QVERIFY(!settingsAt(directory, "user.ini")->contains(key));
    submitChange(dialog, "admin", replacement, replacement);
    QTRY_VERIFY_WITH_TIMEOUT(feedback->text().contains(QStringLiteral("已更新")), 15000);
    QVERIFY(access.isUnlocked());
    dialog->reject();
    QVERIFY(!settingsAt(directory)->contains(key));
    const QString saved = settingsAt(directory, "user.ini")->value(key).toString();
    QVERIFY(saved.startsWith("v1:"));
    QVERIFY(!saved.contains(replacement));

    access.action()->trigger();
    QVERIFY(!access.isUnlocked());
    QWidget secondWindow;
    DeveloperAccess restarted(&secondWindow, settingsAt(directory), settingsAt(directory, "user.ini"));
    QVERIFY(!restarted.isUnlocked());
    submitLogin(restarted, secondWindow, "admin");
    feedback = activeDialog(secondWindow)->findChild<QLabel *>(QStringLiteral("developerLoginFeedback"));
    QTRY_VERIFY_WITH_TIMEOUT(feedback->text().contains(QStringLiteral("密码错误")), 15000);
    submitLogin(restarted, secondWindow, replacement);
    QTRY_VERIFY_WITH_TIMEOUT(restarted.isUnlocked(), 15000);
}

void DeveloperAccessTest::machinePasswordOverridesUserAndCanBeRotated()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    settingsAt(directory)->setValue(key, testCredential);
    settingsAt(directory, "user.ini")->setValue(key, QStringLiteral("invalid"));
    QWidget window;
    DeveloperAccess access(&window, settingsAt(directory), settingsAt(directory, "user.ini"));
    submitLogin(access, window, "admin");
    auto *feedback = activeDialog(window)->findChild<QLabel *>(QStringLiteral("developerLoginFeedback"));
    QTRY_VERIFY_WITH_TIMEOUT(feedback->text().contains(QStringLiteral("密码错误")), 15000);
    submitLogin(access, window, "test-fixture");
    QTRY_VERIFY_WITH_TIMEOUT(access.isUnlocked(), 15000);
    access.changePasswordAction()->trigger();
    auto *dialog = activeDialog(window);
    submitChange(dialog, "test-fixture", "replacement", "replacement");
    feedback = dialog->findChild<QLabel *>(QStringLiteral("developerLoginFeedback"));
    QTRY_VERIFY_WITH_TIMEOUT(feedback->text().contains(QStringLiteral("已更新")), 15000);
    dialog->reject();
    QVERIFY(settingsAt(directory)->value(key).toString() != testCredential);
    QCOMPARE(settingsAt(directory, "user.ini")->value(key).toString(), QStringLiteral("invalid"));
    access.action()->trigger();
    submitLogin(access, window, "replacement");
    QTRY_VERIFY_WITH_TIMEOUT(access.isUnlocked(), 15000);
}

#ifdef Q_OS_WIN
void DeveloperAccessTest::missingNativeRegistryPolicyAllowsFirstLogin()
{
    // Probe missing values without creating any credentials in the real registry.
    const QString org = QStringLiteral("MicArrayTest-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
    QWidget window;
    DeveloperAccess access(&window,
        std::make_unique<QSettings>(QSettings::Registry64Format, QSettings::SystemScope, org, "MicArray"),
        std::make_unique<QSettings>(QSettings::Registry64Format, QSettings::UserScope, org, "DeveloperAccess"));
    submitLogin(access, window, "admin");
    QTRY_VERIFY_WITH_TIMEOUT(access.isUnlocked(), 15000);
}
#endif

void DeveloperAccessTest::cancelPendingVerification()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    settingsAt(directory)->setValue(key, testCredential);
    QWidget window;
    DeveloperAccess access(&window, settingsAt(directory), settingsAt(directory, "user.ini"));
    QSignalSpy changes(&access, &DeveloperAccess::unlockedChanged);
    submitLogin(access, window, "test-fixture");
    auto *dialog = activeDialog(window);
    QVERIFY(dialog);
    auto *field = dialog->findChild<QLineEdit *>();
    QVERIFY(field && !field->isEnabled());
    dialog->reject();
    QTRY_VERIFY(!window.findChild<QDialog *>());
    QVERIFY(QThreadPool::globalInstance()->waitForDone(15000));
    QCoreApplication::processEvents();
    QCOMPARE(changes.size(), 0);
    QVERIFY(!access.isUnlocked());
}

void DeveloperAccessTest::cancelPendingChange()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QWidget window;
    DeveloperAccess access(&window, settingsAt(directory), settingsAt(directory, "user.ini"));
    submitLogin(access, window, "admin");
    QTRY_VERIFY_WITH_TIMEOUT(access.isUnlocked(), 15000);
    access.changePasswordAction()->trigger();
    auto *dialog = activeDialog(window);
    submitChange(dialog, "admin", "replacement", "replacement");
    dialog->reject();
    QTRY_VERIFY(!window.findChild<QDialog *>());
    QVERIFY(QThreadPool::globalInstance()->waitForDone(15000));
    QCoreApplication::processEvents();
    QVERIFY(!settingsAt(directory, "user.ini")->contains(key));
}

void DeveloperAccessTest::rotatedPasswordCannotUnlockAnOpenPrompt()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QWidget window;
    DeveloperAccess access(&window, settingsAt(directory), settingsAt(directory, "user.ini"));
    access.action()->trigger();
    QPointer<QDialog> oldPrompt = activeDialog(window);
    QVERIFY(oldPrompt);
    settingsAt(directory)->setValue(key, testCredential);
    QSignalSpy changes(&access, &DeveloperAccess::unlockedChanged);
    submitLogin(access, window, "admin");
    QTRY_VERIFY_WITH_TIMEOUT(!oldPrompt, 15000);
    QVERIFY(activeDialog(window));
    QVERIFY(!access.isUnlocked());
    QCOMPARE(changes.size(), 0);
    submitLogin(access, window, "test-fixture");
    QTRY_VERIFY_WITH_TIMEOUT(access.isUnlocked(), 15000);
}

void DeveloperAccessTest::concurrentChangeRequiresNewLogin()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QWidget window;
    DeveloperAccess access(&window, settingsAt(directory), settingsAt(directory, "user.ini"));
    submitLogin(access, window, "admin");
    QTRY_VERIFY_WITH_TIMEOUT(access.isUnlocked(), 15000);
    access.changePasswordAction()->trigger();
    QPointer<QDialog> oldDialog = activeDialog(window);
    QVERIFY(oldDialog);
    settingsAt(directory, "user.ini")->setValue(key, testCredential);
    submitChange(oldDialog, "admin", "obsolete-change", "obsolete-change");
    QTRY_VERIFY_WITH_TIMEOUT(!oldDialog, 15000);
    QVERIFY(!access.isUnlocked());
    QVERIFY(!access.changePasswordAction()->isVisible());
    QCOMPARE(settingsAt(directory, "user.ini")->value(key).toString(), testCredential);
    auto *message = activeDialog(window)->findChild<QLabel *>(QStringLiteral("developerLoginFeedback"));
    QVERIFY(message && message->text().contains(QStringLiteral("重新登录")));
    submitLogin(access, window, "test-fixture");
    QTRY_VERIFY_WITH_TIMEOUT(access.isUnlocked(), 15000);
}

QTEST_MAIN(DeveloperAccessTest)
#include "test_developeraccess.moc"
