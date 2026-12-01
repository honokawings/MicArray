#include "ui/developeraccess.h"

#include <QAction>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThreadPool>

using namespace MicArray;

namespace {

// PBKDF2-HMAC-SHA256 reference vector for the UTF-8 password "test-fixture".
const QString testCredential = QStringLiteral(
    "v1:000102030405060708090a0b0c0d0e0f:"
    "3252d50f7c430d58401798dc50e8bdd3f356220157155f2d44cd701612f98149");

std::unique_ptr<QSettings> settingsAt(const QTemporaryDir &directory)
{
    return std::make_unique<QSettings>(directory.filePath("machine.ini"), QSettings::IniFormat);
}

} // namespace

class DeveloperAccessTest : public QObject
{
    Q_OBJECT

private slots:
    void missingOrInvalidCredential_data();
    void missingOrInvalidCredential();
    void unlockAndLock();
    void cancelPendingVerification();
    void revokedPasswordCannotUnlockAnOpenPrompt();
};

void DeveloperAccessTest::missingOrInvalidCredential_data()
{
    QTest::addColumn<QString>("value");
    QTest::newRow("missing") << QString();
    QTest::newRow("malformed") << QStringLiteral("v1:00:00");
}

void DeveloperAccessTest::missingOrInvalidCredential()
{
    QFETCH(QString, value);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    auto policy = settingsAt(directory);
    if (!value.isNull()) {
        policy->setValue(QStringLiteral("developer/credential"), value);
    }
    QWidget window;
    DeveloperAccess access(&window, std::move(policy));
    access.action()->trigger();
    auto *dialog = window.findChild<QDialog *>();
    QVERIFY(dialog);
    QVERIFY(!dialog->findChild<QLineEdit *>());
    dialog->reject();
    QVERIFY(!access.isUnlocked());
}

void DeveloperAccessTest::unlockAndLock()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    auto policy = settingsAt(directory);
    policy->setValue(QStringLiteral("developer/credential"), testCredential);
    QWidget window;
    DeveloperAccess access(&window, std::move(policy));
    QSignalSpy changes(&access, &DeveloperAccess::unlockedChanged);
    QVERIFY(!access.isUnlocked());
    access.action()->trigger();
    auto *field = window.findChild<QLineEdit *>();
    auto *message = window.findChild<QLabel *>(QStringLiteral("developerLoginFeedback"));
    QVERIFY(field);
    QVERIFY(message);
    QCOMPARE(field->echoMode(), QLineEdit::Password);
    field->setText(QStringLiteral("incorrect"));
    QTest::keyClick(field, Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(message->text().contains(QStringLiteral("密码错误")), 15000);
    QVERIFY(!access.isUnlocked());
    QCOMPARE(changes.size(), 0);
    field->setText(QStringLiteral("test-fixture"));
    QTest::keyClick(field, Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(access.isUnlocked(), 15000);
    QCOMPARE(changes.size(), 1);
    QVERIFY(changes.last().first().toBool());

    QWidget secondWindow;
    DeveloperAccess newSession(&secondWindow, settingsAt(directory));
    QVERIFY(!newSession.isUnlocked());
    access.action()->trigger();
    QVERIFY(!access.isUnlocked());
    QCOMPARE(changes.size(), 2);
    QVERIFY(!changes.last().first().toBool());
}

void DeveloperAccessTest::cancelPendingVerification()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    auto policy = settingsAt(directory);
    policy->setValue(QStringLiteral("developer/credential"), testCredential);
    QWidget window;
    DeveloperAccess access(&window, std::move(policy));
    QSignalSpy changes(&access, &DeveloperAccess::unlockedChanged);
    access.action()->trigger();
    auto *dialog = window.findChild<QDialog *>();
    auto *field = window.findChild<QLineEdit *>();
    QVERIFY(dialog);
    QVERIFY(field);
    field->setText(QStringLiteral("test-fixture"));
    QTest::keyClick(field, Qt::Key_Return);
    QVERIFY(!field->isEnabled());
    dialog->reject();
    QTRY_VERIFY(!window.findChild<QDialog *>());
    QVERIFY(QThreadPool::globalInstance()->waitForDone(15000));
    QCoreApplication::processEvents();
    QCOMPARE(changes.size(), 0);
    QVERIFY(!access.isUnlocked());
}

void DeveloperAccessTest::revokedPasswordCannotUnlockAnOpenPrompt()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    auto admin = settingsAt(directory);
    admin->setValue(QStringLiteral("developer/credential"), testCredential);
    admin->sync();
    QWidget window;
    DeveloperAccess access(&window, settingsAt(directory));
    QSignalSpy changes(&access, &DeveloperAccess::unlockedChanged);
    access.action()->trigger();
    QPointer<QDialog> oldPrompt = window.findChild<QDialog *>();
    auto *field = window.findChild<QLineEdit *>();
    QVERIFY(oldPrompt);
    QVERIFY(field);
    admin->remove(QStringLiteral("developer/credential"));
    admin->sync();
    field->setText(QStringLiteral("test-fixture"));
    QTest::keyClick(field, Qt::Key_Return);
    QTRY_VERIFY_WITH_TIMEOUT(!oldPrompt, 15000);
    QVERIFY(!window.findChild<QLineEdit *>());
    QVERIFY(!access.isUnlocked());
    QCOMPARE(changes.size(), 0);
}

QTEST_MAIN(DeveloperAccessTest)
#include "test_developeraccess.moc"
