#include "MailController.h"
#include "MessageListModel.h"
#include "mail/backend.h"
#include "mail/MailTransport.h"
#include "services/AccountSession.h"
#include "services/InboxSync.h"
#include "services/MailAlerts.h"
#include "services/AccountSetup.h"
#include "auth/GoogleOAuth.h"
#include "services/RemoteImageLoader.h"
#include <QTcpServer>
#include <QTcpSocket>
#include <QElapsedTimer>
#include "storage/CredentialStore.h"
#include "storage/MailDatabase.h"
#include <QDir>
#include <QFile>
#include <QMutex>
#include <QMutexLocker>
#include <QSemaphore>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <QtTest>
#include <atomic>
#include <functional>
#include <stdexcept>

using namespace nkmail;
namespace synthetic {
std::function<QList<Folder>(const Account &)> folders;
std::function<Page(const Account &, const QString &, int, int)> page;
std::function<Content(const Account &, const QString &, const QString &, const QString &)> content;
std::function<SendResult(const Account &, const Draft &)> send;
std::function<void(CredentialStore *, const QString &)> readCredential;
QMutex callsMutex;
QList<int> offsets;
QStringList contentUids;
std::atomic_int sentFolderCalls{0}, readResets{0};
std::atomic_int folderCalls{0}, pageCalls{0}, contentCalls{0}, sendCalls{0};
std::atomic_int credentialReads{0}, credentialWrites{0}, credentialDeletes{0};
QString lastPassword;
QStringList credentialReadKeys, credentialWriteKeys, credentialDeleteKeys;
void reset()
{
    sentFolderCalls = 0;
    folders = [](const Account &) { return QList<Folder>{{"INBOX", "Inbox", 120}, {"Archive", "Archive", 0}}; };
    page = [](const Account &, const QString &folder, int offset, int limit) {
        Page p;
        p.folder = folder;
        p.uidValidity = QStringLiteral("100");
        for (int i = offset; i < qMin(offset + limit, 120); ++i) {
            Summary s;
            s.folder = folder; s.uidValidity = p.uidValidity; s.uid = QString::number(120 - i);
            s.subject = i % 2 ? QStringLiteral("odd") : QStringLiteral("even");
            s.senderAddress = QStringLiteral("sender@example.invalid");
            p.messages.append(s);
        }
        p.nextOffset = offset + int(p.messages.size());
        p.hasMore = p.nextOffset < 120;
        return p;
    };
    content = [](const Account &, const QString &folder, const QString &validity, const QString &uid) {
        Content c;
        c.summary.folder = folder; c.summary.uidValidity = validity; c.summary.uid = uid;
        c.text = QStringLiteral("Synthetic body ") + uid;
        c.bodyFormatVersion = CurrentBodyFormatVersion;
        c.attachments.append({"fixture.txt", "text/plain", {}, 9, QByteArray("synthetic")});
        return c;
    };
    send = [](const Account &, const Draft &) { return SendResult{SendResult::Accepted, {}}; };
    readCredential = [](CredentialStore *store, const QString &id) {
        QTimer::singleShot(0, store, [store, id] { emit store->passwordReady(id, QStringLiteral("synthetic-password")); });
    };
    offsets.clear(); contentUids.clear(); lastPassword.clear();
    credentialReadKeys.clear(); credentialWriteKeys.clear(); credentialDeleteKeys.clear();
    folderCalls = 0; pageCalls = 0; contentCalls = 0; sendCalls = 0;
    credentialReads = 0; credentialWrites = 0; credentialDeletes = 0;
}
}
// Link-time synthetic boundaries; production backend/keychain translation units
// are deliberately not linked. All remaining code is the actual application.
namespace nkmail {
QList<Folder> MailioBackend::folders(const Account &a)
{
    ++synthetic::folderCalls;
    return synthetic::folders(a);
}
Page MailioBackend::page(const Account &a, const QString &folder, int offset, int limit, bool)
{
    ++synthetic::pageCalls;
    { QMutexLocker lock(&synthetic::callsMutex); synthetic::offsets.append(offset); }
    return synthetic::page(a, folder, offset, limit);
}
void MailioBackend::resetReadConnection() { ++synthetic::readResets; }
Content MailioBackend::content(const Account &a, const QString &folder, const QString &validity, const QString &uid, bool)
{
    ++synthetic::contentCalls;
    { QMutexLocker lock(&synthetic::callsMutex); synthetic::contentUids.append(uid); }
    return synthetic::content(a, folder, validity, uid);
}
SendResult MailioBackend::send(const Account &a, const Draft &d, QByteArray *)
{
    ++synthetic::sendCalls;
    return synthetic::send(a, d);
}
QString MailioBackend::sentFolder(const Account &)
{
    ++synthetic::sentFolderCalls;
    return QStringLiteral("Sent");
}
void MailioBackend::appendSent(const Account &, const QString &, const QByteArray &)
{
}
QList<QVariantMap> MailioBackend::search(const Account &, const QString &, const QString &, const QString &, int)
{
    return {};
}
void MailioBackend::removeOrMove(const Account &, const QString &, const QString &, const QStringList &, const QString &) {}
void MailioBackend::storeFlags(const Account &, const QString &, const QString &, const QString &, const QStringList &, bool)
{
}
void MailioBackend::copyTo(const Account &, const QString &, const QString &, const QString &, const QString &)
{
}
void MailioBackend::expunge(const Account &, const QString &, const QString &, const QString &, bool *)
{
}
void MailioBackend::storeFlagsMany(const Account &, const QString &, const QString &, const QStringList &, const QStringList &, bool)
{
}
void MailioBackend::copyMany(const Account &, const QString &, const QString &, const QStringList &, const QString &)
{
}
void MailioBackend::expungeMany(const Account &, const QString &, const QString &, const QStringList &, bool *)
{
}
void MailioBackend::verifySmtp(const Account &) {}
InboxStats MailioBackend::inboxStats(const Account &)
{
    return {};
}
CredentialStore::CredentialStore(QObject *parent) : CredentialStore(QStringLiteral("synthetic"), parent) {}
CredentialStore::CredentialStore(const QString &service, QObject *parent) : QObject(parent), m_service(service) {}
void CredentialStore::read(const QString &id)
{
    ++synthetic::credentialReads;
    synthetic::credentialReadKeys.append(id);
    synthetic::readCredential(this, id);
}
void CredentialStore::write(const QString &id, const QString &password)
{
    ++synthetic::credentialWrites;
    synthetic::credentialWriteKeys.append(id);
    synthetic::lastPassword = password;
    QTimer::singleShot(0, this, [this, id] { emit passwordSaved(id); });
}
void CredentialStore::remove(const QString &id)
{
    ++synthetic::credentialDeletes;
    synthetic::credentialDeleteKeys.append(id);
    QTimer::singleShot(0, this, [this, id] { emit passwordDeleted(id); });
}
}
namespace {
QString temporaryTemplate() { return QStringLiteral(NKMAIL_CONTROLLER_TMP_ROOT "/case-XXXXXX"); }
Account account()
{
    Account a;
    a.address = a.username = QStringLiteral("test@example.invalid");
    a.imapHost = QStringLiteral("imap.example.invalid");
    a.smtpHost = QStringLiteral("smtp.example.invalid");
    return a;
}
bool seed(const QString &root, int cachedCount = 0, bool restore = true)
{
    MailDatabase db;
    const QList<Folder> folders{{"INBOX", "Inbox", 120}, {"Archive", "Archive", 0}};
    if (!db.open(root) || !db.saveAccount(account()) || !db.saveFolders(folders))
        return false;
    if (cachedCount) {
        auto p = synthetic::page(account(), "INBOX", 0, cachedCount);
        if (!db.savePage(p))
            return false;
    }
    QSettings settings(QDir(root).filePath("credentials.ini"), QSettings::IniFormat);
    settings.setValue("restoreAllowed", restore);
    settings.sync();
    return settings.status() == QSettings::NoError;
}
MessageListModel *messages(MailController &controller)
{
    return qobject_cast<MessageListModel *>(controller.messages());
}
QList<int> offsets()
{
    QMutexLocker lock(&synthetic::callsMutex);
    return synthetic::offsets;
}
// Release blocked synthetic workers on every assertion exit, before controller
// destruction waits for the dedicated pool.
struct ReleaseOnExit {
    QSemaphore &semaphore;
    ~ReleaseOnExit() { semaphore.release(20); }
};
}
class ControllerTests : public QObject {
    Q_OBJECT
private slots:
    void backgroundInboxAlertsIgnoreVisibleFolder_data() {
        QTest::addColumn<QString>("protocol");
        QTest::newRow("imap") << QString("imap");
        QTest::newRow("pop") << QString("pop3");
    }
    void backgroundInboxAlertsIgnoreVisibleFolder() {
        QFETCH(QString, protocol);
        QTemporaryDir root(temporaryTemplate()); QVERIFY(seed(root.path(), 0));
        MailDatabase db; QVERIFY(db.open(root.path())); auto configured = account(); configured.incomingProtocol = protocol;
        QVERIFY(db.saveAccount(configured));
        std::atomic_int generation{0};
        synthetic::page = [&generation, protocol](const Account &, const QString &folder, int, int) {
            Page p; p.folder = folder; p.uidValidity = "epoch";
            Summary row; row.folder = folder; row.uidValidity = p.uidValidity;
            row.uid = protocol == "imap" ? QString::number(10 + generation.load()) : generation ? "A-new" : "Z-old";
            row.unread = true; row.subject = "Synthetic new mail"; p.messages = {row};
            if (protocol == "pop3") p.inboxIdentities = generation ? QStringList{"Z-old", "A-new"} : QStringList{"Z-old"};
            return p;
        };
        MailController controller(false, root.path());
        QTRY_VERIFY(controller.status().contains("restored"));
        controller.selectFolder("Archive"); QTRY_VERIFY(!controller.busy());
        QSignalSpy notices(&controller, &MailController::newMailNotification);
        auto *timer = controller.findChild<QTimer *>("mailRefreshTimer"); QVERIFY(timer);
        QVERIFY(QMetaObject::invokeMethod(timer, "timeout"));
        QTRY_COMPARE(controller.totalUnread(), 1); QCOMPARE(notices.count(), 0);
        QTest::qWait(30);
        generation = 1; QVERIFY(QMetaObject::invokeMethod(timer, "timeout"));
        QTRY_COMPARE(notices.count(), 1); QTRY_COMPARE(controller.totalUnread(), 2);
        QCOMPARE(controller.currentFolder(), "Archive");
        QCOMPARE(notices[0][2].toMap().value("accountId").toString(), "default");
        QTest::qWait(30); QVERIFY(QMetaObject::invokeMethod(timer, "timeout"));
        QTest::qWait(50); QCOMPARE(notices.count(), 1);
    }
    void notificationOpensExactCachedSourceAndRejectsRemovedAccount() {
        QTemporaryDir root(temporaryTemplate()); QVERIFY(seed(root.path(), 1));
        auto other = account(); other.id = "other"; other.address = other.username = "other@example.invalid";
        MailDatabase db; QVERIFY(db.open(root.path())); QVERIFY(db.saveAccount(other)); QVERIFY(db.open(root.path(), other.id));
        auto p = synthetic::page(other, "INBOX", 0, 120); QVERIFY(db.savePage(p));
        Content content; content.summary = p.messages.last(); content.summary.subject = "Other account oldest message";
        content.text = "Exact cached body"; content.bodyFormatVersion = CurrentBodyFormatVersion; QVERIFY(db.saveContent(content));
        MailController controller(false, root.path()); QTRY_VERIFY(controller.status().contains("restored"));
        QVariantMap target{{"accountId", other.id}, {"folder", "INBOX"}, {"uidValidity", "100"},
            {"uid", content.summary.uid}, {"identity", MailAlerts::identity(other)}};
        QSignalSpy opened(&controller, &MailController::notificationMessageOpened);
        controller.activateNotification(target);
        QTRY_COMPARE(opened.count(), 1); QCOMPARE(controller.currentAccountId(), other.id);
        QCOMPARE(controller.selectedUid(), content.summary.uid);
        QCOMPARE(controller.selectedMessage().value("text").toString(), content.text);
        QTRY_VERIFY(!controller.busy()); controller.removeAccount(other.id);
        const auto current = controller.currentAccountId(); controller.activateNotification(target);
        QCOMPARE(controller.currentAccountId(), current); QCOMPARE(opened.count(), 1);
        QVERIFY(controller.error().contains("no longer available"));
    }
    void trayUnreadTracksPopReadDeleteAndAccountRemoval() {
        QTemporaryDir root(temporaryTemplate()); QVERIFY(seed(root.path(), 0, false));
        auto pop = account(); pop.incomingProtocol = "pop3";
        MailDatabase db; QVERIFY(db.open(root.path())); QVERIFY(db.saveAccount(pop));
        Page p; p.folder = "INBOX"; p.uidValidity = "pop3-uidl-v1";
        Summary row; row.folder = p.folder; row.uidValidity = p.uidValidity; row.uid = "opaque-one"; row.unread = true;
        p.messages = {row}; row.uid = "opaque-two"; p.messages.append(row); QVERIFY(db.savePage(p));
        auto other = pop; other.id = "another"; QVERIFY(db.saveAccount(other)); QVERIFY(db.open(root.path(), other.id));
        p.messages = {row}; QVERIFY(db.savePage(p));
        MailController controller(false, root.path()); QTRY_COMPARE(controller.totalUnread(), 3);
        controller.setMessageRead(0, true); QCOMPARE(controller.totalUnread(), 2);
        controller.setMessageRead(0, false); QCOMPARE(controller.totalUnread(), 3);
        controller.deleteMessage(0); QCOMPARE(controller.totalUnread(), 2);
        controller.removeAccount(other.id); QCOMPARE(controller.totalUnread(), 1);
    }
    void controllerNotificationPreferencePersists() {
        QTemporaryDir root(temporaryTemplate()); QVERIFY(seed(root.path(), 0, false));
        { MailController controller(false, root.path()); controller.setNotifyEnabled(false); }
        { MailController controller(false, root.path()); QVERIFY(!controller.notifyEnabled()); controller.setNotifyEnabled(true); }
        MailController controller(false, root.path()); QVERIFY(controller.notifyEnabled());
    }
    void addingAccountFetchesMailAutomatically() {
        synthetic::reset();
        QTemporaryDir root(temporaryTemplate());
        MailController controller(false, root.path());
        QTRY_COMPARE(controller.status(), QString("Add your email account to get started"));
        auto firstConfiguration = accountMap(account()); firstConfiguration.insert("id", "");
        QVERIFY(controller.configureAccount(firstConfiguration, "synthetic-secret", false));
        QTRY_VERIFY(synthetic::pageCalls.load() > 0);
        QTRY_VERIFY(!controller.busy());
        auto *model = qobject_cast<MessageListModel *>(controller.messages());
        QVERIFY(model); QCOMPARE(model->rowCount(), 50);
        const auto original = controller.account().value("id").toString();
        auto other = account(); other.address = other.username = "new@example.invalid";
        const int previous = synthetic::pageCalls.load();
        auto otherConfiguration = accountMap(other); otherConfiguration.insert("id", "");
        QVERIFY(controller.configureAccount(otherConfiguration, "second-secret", false));
        QTRY_VERIFY(synthetic::pageCalls.load() > previous);
        QCOMPARE(controller.account().value("id").toString(), original);
        MailDatabase db; QVERIFY(db.open(root.path(), "new@example.invalid"));
        QTRY_COMPARE(db.cachedPage("INBOX", 0, 50).messages.size(), 50);
        QCOMPARE(synthetic::sendCalls.load(), 0);
    }
    void firstReceiptFailureCanRetryWithoutAddingAccountAgain_data() {
        QTest::addColumn<bool>("folderFailure");
        QTest::newRow("folder-list") << true; QTest::newRow("header-page") << false;
    }
    void firstReceiptFailureCanRetryWithoutAddingAccountAgain() {
        QFETCH(bool, folderFailure);
        QTemporaryDir root(temporaryTemplate()); MailController controller(false, root.path());
        QTRY_COMPARE(controller.status(), QString("Add your email account to get started"));
        std::atomic_bool fail{true}; auto folders = synthetic::folders; auto page = synthetic::page;
        synthetic::folders = [&](const Account &a) { if (folderFailure && fail) throw std::runtime_error("synthetic folders failed"); return folders(a); };
        synthetic::page = [&](const Account &a, const QString &f, int o, int n) { if (!folderFailure && fail) throw std::runtime_error("synthetic page failed"); return page(a,f,o,n); };
        auto configuration = accountMap(account()); configuration["id"] = "";
        configuration["name"] = configuration["address"];
        QVERIFY(controller.configureAccount(configuration, "synthetic-secret", false));
        QTRY_COMPARE(controller.initialReceipt().value("state").toString(), QString("failed"));
        QVERIFY(!controller.initialReceipt().value("error").toString().isEmpty()); QCOMPARE(controller.accounts().size(), 1);
        QVERIFY(!controller.initialReceipt().value("error").toString().contains(configuration.value("address").toString()));
        const auto id = controller.initialReceipt().value("accountId").toString();
        fail = false; controller.retryInitialReceipt(id); controller.retryInitialReceipt(id);
        QTRY_COMPARE(controller.initialReceipt().value("state").toString(), QString("ready"));
        QVERIFY(controller.initialReceipt().value("error").toString().isEmpty());
        controller.openAccountInbox(id); QCOMPARE(controller.currentAccountId(), id);
        QCOMPARE(messages(controller)->count(), 50); QVERIFY(!controller.folders().isEmpty());
        QCOMPARE(controller.accounts().size(), 1); QCOMPARE(synthetic::sendCalls.load(), 0);
    }
    void unifiedCommandsRouteByAccountAndReportPartialFailure_data() {
        QTest::addColumn<QString>("action"); QTest::addColumn<bool>("partial");
        for (const auto &action : {QString("read"), QString("flag"), QString("delete"), QString("archive")}) {
            QTest::newRow(qPrintable(action)) << action << false;
            QTest::newRow(qPrintable(action + "-partial")) << action << true;
        }
    }
    void unifiedCommandsRouteByAccountAndReportPartialFailure() {
        QFETCH(QString, action); QFETCH(bool, partial);
        QTemporaryDir root(temporaryTemplate()); QVERIFY(seed(root.path(), 1));
        MailDatabase db; QVERIFY(db.open(root.path()));
        auto other = account(); other.id = "other"; other.username = other.address = "other@example.invalid";
        QVERIFY(db.saveAccount(other)); QVERIFY(db.open(root.path(), "other"));
        QVERIFY(db.saveFolders({{"INBOX", "Inbox", 1, "inbox"}, {"OtherArchive", "Archive", 0, "archive"}}));
        QVERIFY(db.savePage(synthetic::page(other, "INBOX", 0, 1)));
        AccountSession keys(root.path()); QSettings settings(QDir(root.path()).filePath("credentials.ini"), QSettings::IniFormat);
        settings.setValue(keys.key(other) + "/restoreAllowed", true); settings.sync();
        synthetic::readCredential = [](CredentialStore *store, const QString &key) {
            QTimer::singleShot(0, store, [store, key] { emit store->passwordReady(key, "secret-" + key.section(":profile-",0,0)); });
        };
        class Recorder final : public MailTransport {
        public:
            QMutex mutex; QList<QVariantMap> calls; bool partial = false;
            void record(const Account &a, const QString &f, const QString &v, const QStringList &uids, const QString &dest) {
                { QMutexLocker lock(&mutex); calls.append({{"account",a.id},{"user",a.username},{"password",a.password},{"folder",f},{"validity",v},{"uids",uids},{"destination",dest}}); }
                if (partial && a.id == "other") throw std::runtime_error("synthetic failure");
            }
            void storeFlagsMany(const Account &a,const QString &f,const QString &v,const QStringList &uids,const QStringList &,bool) override { record(a,f,v,uids,{}); }
            void removeOrMove(const Account &a,const QString &f,const QString &v,const QStringList &uids,const QString &dest) override { record(a,f,v,uids,dest); }
        };
        auto transport = std::make_shared<Recorder>(); transport->partial = partial;
        MailController controller(false, root.path(), nullptr, transport); QTRY_VERIFY(controller.status().contains("restored"));
        controller.selectSmartMailbox("allInbox"); QCOMPARE(messages(controller)->count(), 2);
        if (action == "read") controller.setMessagesRead({0,1}, false);
        if (action == "flag") controller.setMessagesFlagged({0,1}, true);
        if (action == "delete") controller.deleteMessages({0,1});
        if (action == "archive") controller.archiveMessages({0,1});
        QTRY_VERIFY(!controller.busy()); QCOMPARE(controller.currentAccountId(), QString("default"));
        QCOMPARE(transport->calls.size(), 2); QCOMPARE(controller.error().isEmpty(), !partial);
        for (const auto &call : transport->calls) {
            const auto id = call.value("account").toString();
            QCOMPARE(call.value("password").toString(), "secret-" + id);
            QCOMPARE(call.value("folder").toString(), QString("INBOX")); QCOMPARE(call.value("validity").toString(), QString("100"));
            QCOMPARE(call.value("uids").toStringList(), QStringList{"120"});
            if (action == "archive") QCOMPARE(call.value("destination").toString(), id == "other" ? QString("OtherArchive") : QString("Archive"));
            QVERIFY(db.open(root.path(), id)); const auto cached = db.cachedPage("INBOX");
            const bool success = !partial || id != "other";
            if (action == "delete" || action == "archive") QCOMPARE(cached.messages.isEmpty(), success);
            if (action == "read") QCOMPARE(cached.messages.first().unread, success);
            if (action == "flag") QCOMPARE(cached.messages.first().flagged, success);
        }
    }
    void unifiedAutomaticReadDoesNotBlockBodyCredentialRestore() {
        QTemporaryDir root(temporaryTemplate()); QVERIFY(seed(root.path(), 1));
        MailDatabase db; QVERIFY(db.open(root.path())); auto other = account(); other.id = "other";
        QVERIFY(db.saveAccount(other)); QVERIFY(db.open(root.path(), "other"));
        auto page = synthetic::page(other,"INBOX",0,1); page.messages[0].unread = true; QVERIFY(db.savePage(page));
        AccountSession keys(root.path()); QSettings settings(QDir(root.path()).filePath("credentials.ini"), QSettings::IniFormat);
        settings.setValue(keys.key(other) + "/restoreAllowed", true); settings.sync();
        MailController controller(false, root.path()); QTRY_VERIFY(controller.status().contains("restored"));
        controller.selectSmartMailbox("allInbox"); controller.openMessage("120","100","INBOX","other");
        QVERIFY(controller.selectedMessage().value("bodyPending").toBool());
        const auto row = messages(controller)->indexOf("INBOX","100","120","other"); QVERIFY(row >= 0);
        controller.setMessageRead(row,true);
        QTRY_COMPARE(controller.selectedMessage().value("text").toString(), QString("Synthetic body 120"));
        QTRY_VERIFY(!controller.busy()); QVERIFY(!controller.selectedMessage().value("unread").toBool());
        QCOMPARE(synthetic::contentCalls.load(), 1);
    }
    void unifiedMoveUsesSourceFoldersAndPopDeleteStaysLocal() {
        QTemporaryDir root(temporaryTemplate()); QVERIFY(seed(root.path(), 1));
        MailDatabase db; QVERIFY(db.open(root.path())); auto other = account(); other.id = "other";
        QVERIFY(db.saveAccount(other)); QVERIFY(db.open(root.path(), "other"));
        QVERIFY(db.saveFolders({{"INBOX", "Inbox", 1, "inbox"}, {"OnlyOther", "OnlyOther", 0, ""}}));
        QVERIFY(db.savePage(synthetic::page(other,"INBOX",0,1)));
        auto pop = account(); pop.id = "pop"; pop.incomingProtocol = "pop3"; QVERIFY(db.saveAccount(pop)); QVERIFY(db.open(root.path(), "pop"));
        auto page = synthetic::page(pop,"INBOX",0,1); page.uidValidity = "pop3-uidl-v1"; page.messages[0].uidValidity = page.uidValidity;
        QVERIFY(db.savePage(page));
        AccountSession keys(root.path()); QSettings settings(QDir(root.path()).filePath("credentials.ini"), QSettings::IniFormat);
        settings.setValue(keys.key(other) + "/restoreAllowed", true); settings.sync();
        class Recorder final : public MailTransport {
        public:
            QString source, destination; std::atomic_int calls{0};
            void removeOrMove(const Account &a,const QString &,const QString &,const QStringList &,const QString &d) override { source=a.id; destination=d; ++calls; }
        };
        auto transport = std::make_shared<Recorder>(); MailController controller(false,root.path(),nullptr,transport);
        QTRY_VERIFY(controller.status().contains("restored")); controller.selectSmartMailbox("allInbox");
        auto rowFor = [&](const QString &id) { for(int i=0;i<messages(controller)->count();++i) if(messages(controller)->get(i).value("accountId")==id) return i; return -1; };
        auto otherRow=rowFor("other"), popRow=rowFor("pop"); QVERIFY(otherRow>=0 && popRow>=0);
        QVERIFY(controller.commandFolders({otherRow,popRow}).isEmpty()); QVERIFY(controller.commandFolders({popRow}).isEmpty());
        QCOMPARE(controller.commandFolders({otherRow}).first().toMap().value("id").toString(),QString("OnlyOther"));
        controller.moveMessages({otherRow,popRow},"OnlyOther"); QCOMPARE(transport->calls.load(),0);
        controller.moveMessages({otherRow},"OnlyOther"); QTRY_VERIFY(!controller.busy());
        QCOMPARE(transport->calls.load(),1); QCOMPARE(transport->source,QString("other")); QCOMPARE(transport->destination,QString("OnlyOther"));
        controller.deleteMessages({rowFor("pop")}); QTRY_VERIFY(!controller.busy()); QCOMPARE(transport->calls.load(),1);
        QVERIFY(db.cachedPage("INBOX").messages.isEmpty());
        QVERIFY(db.savePage(db.reconcilePopPage(page))); QVERIFY(db.cachedPage("INBOX").messages.isEmpty());
    }
    void imagePermissionsPersistAndRemainScoped() {
        QTemporaryDir root; const auto path = root.filePath("image-permissions.ini");
        Summary message; message.uid = "1"; message.uidValidity = "42"; message.folder = "INBOX"; message.senderAddress = "Notice@Example.invalid";
        {
            RemoteImageLoader loader; loader.configurePermissions(path);
            QVERIFY(!loader.allowed("account-a", message));
            loader.allowMessage("account-a", message);
        }
        RemoteImageLoader restored; restored.configurePermissions(path);
        QVERIFY(restored.allowed("account-a", message));
        QVERIFY(!restored.allowed("account-b", message));
        auto other = message; other.folder = "Archive"; QVERIFY(!restored.allowed("account-a", other));
        other = message; other.uidValidity = "43"; QVERIFY(!restored.allowed("account-a", other));
        other = message; other.uid = "2"; QVERIFY(!restored.allowed("account-a", other));
        restored.setSenderAllowed("account-a", "notice@example.invalid", true);
        QVERIFY(restored.allowed("account-a", other)); QVERIFY(!restored.allowed("account-b", other));
        restored.setSenderAllowed("account-a", other.senderAddress, false);
        QVERIFY(!restored.allowed("account-a", other));
        restored.setAlwaysAllow(true); QVERIFY(restored.allowed("account-b", other));
        restored.setAlwaysAllow(false); QVERIFY(!restored.allowed("account-b", other));
        restored.forgetAccount("account-a"); QVERIFY(!restored.allowed("account-a", message));
        restored.allowMessage("account-a", message); restored.setAlwaysAllow(true);
        restored.resetPermissions();
        RemoteImageLoader reset; reset.configurePermissions(path);
        QVERIFY(!reset.alwaysAllow()); QVERIFY(!reset.allowed("account-a", message));
    }
    void rememberedImageConsentLoadsOnReopenAndSenderTrustAppliesToNextMessage() {
        QTemporaryDir root(temporaryTemplate()); QVERIFY(seed(root.path(), 3));
        QTcpServer server; QVERIFY(server.listen(QHostAddress::LocalHost)); int requests = 0;
        connect(&server, &QTcpServer::newConnection, this, [&] {
            while (auto *socket = server.nextPendingConnection()) {
                connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
                connect(socket, &QTcpSocket::readyRead, socket, [&, socket] {
                    socket->readAll(); ++requests;
                    const auto image = QByteArray::fromBase64("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+aX2kAAAAASUVORK5CYII=");
                    socket->write(QByteArray("HTTP/1.1 200 OK\r\nContent-Type: image/png\r\nContent-Length: ") + QByteArray::number(image.size()) + "\r\nConnection: close\r\n\r\n" + image);
                    socket->disconnectFromHost();
                });
            }
        });
        {
            MailDatabase db; QVERIFY(db.open(root.path()));
            for (const auto &uid : {"120", "119", "118"}) {
                auto c = synthetic::content(account(), "INBOX", "100", uid);
                c.summary.senderAddress = QString(QString::fromLatin1(uid) == QLatin1String("118") ? "other@example.invalid" : "notice@example.invalid");
                c.displayHtml = QString("<img data-nkmail-src=\"http://127.0.0.1:%1/image\" alt=\"Fixture\">").arg(server.serverPort());
                QVERIFY(db.saveContent(c));
            }
        }
        {
            MailController controller(false, root.path()); QTRY_VERIFY(controller.status().contains("restored"));
            controller.openMessage("120", "100"); QTest::qWait(100); QCOMPARE(requests, 0);
            controller.loadRemoteImages(); QTRY_COMPARE(requests, 1); QTRY_COMPARE(controller.blockedImageCount(), 0);
        }
        MailController controller(false, root.path()); QTRY_VERIFY(controller.status().contains("restored"));
        controller.openMessage("120", "100"); QTRY_COMPARE(requests, 2); QTRY_COMPARE(controller.blockedImageCount(), 0);
        controller.openMessage("119", "100"); QTest::qWait(100); QCOMPARE(requests, 2);
        controller.setSenderImagesAllowed(true); QTRY_COMPARE(requests, 3); QTRY_COMPARE(controller.blockedImageCount(), 0);
        QVERIFY(controller.senderImagesAllowed());
        controller.openMessage("118", "100"); QTest::qWait(100); QCOMPARE(requests, 3);
        controller.setAlwaysShowRemoteImages(true); QTRY_COMPARE(requests, 4); QTRY_COMPARE(controller.blockedImageCount(), 0);
        controller.resetImagePermissions(); QVERIFY(!controller.alwaysShowRemoteImages()); QVERIFY(!controller.senderImagesAllowed());
    }

    void remoteImagesLoadConcurrentlyAndFailedUrlsRemainRetryable() {
        QTcpServer server; QVERIFY(server.listen(QHostAddress::LocalHost));
        int requests = 0; bool failing = true;
        QList<QTcpSocket *> waiting;
        const auto respond = [&](QTcpSocket *socket, bool fail) {
            const auto image = QByteArray::fromBase64("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+aX2kAAAAASUVORK5CYII=");
            socket->write(fail ? QByteArray("HTTP/1.1 503 Retry\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
                : QByteArray("HTTP/1.1 200 OK\r\nContent-Type: image/png\r\nContent-Length: ") + QByteArray::number(image.size()) + "\r\nConnection: close\r\n\r\n" + image);
            socket->disconnectFromHost();
        };
        connect(&server, &QTcpServer::newConnection, this, [&] {
            while (auto *socket = server.nextPendingConnection()) {
                connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
                connect(socket, &QTcpSocket::readyRead, socket, [&, socket] {
                    const auto request = socket->readAll();
                    QVERIFY(!request.contains("Cookie:")); QVERIFY(!request.contains("Referer:"));
                    disconnect(socket, &QTcpSocket::readyRead, socket, nullptr);
                    ++requests;
                    if (requests <= 4) {
                        waiting.append(socket);
                        if (waiting.size() == 4) {
                            const auto batch = waiting; waiting.clear();
                            for (int i = 0; i < batch.size(); ++i) respond(batch[i], failing && i == 0);
                        }
                    } else respond(socket, false);
                });
            }
        });
        RemoteImageLoader loader;
        QSignalSpy loaded(&loader, &RemoteImageLoader::loaded);
        QString html;
        for (int i = 0; i < 4; ++i) html += QString("<img data-nkmail-src=\"http://127.0.0.1:%1/%2\" data-nkmail-layout=\"1\" width=\"80\">").arg(server.serverPort()).arg(i);
        QCOMPARE(requests, 0);
        loader.load("retryable", html); QVERIFY(loader.loading("retryable"));
        QTRY_COMPARE(loaded.count(), 1); QVERIFY(!loader.loading("retryable"));
        QCOMPARE(requests, 4);
        const auto partial = loader.cached("retryable", html);
        QCOMPARE(partial.count("data:image/png;base64,"), 3);
        QCOMPARE(partial.count("data-nkmail-src="), 1);
        QVERIFY(partial.contains("data-nkmail-failed=\"1\""));
        failing = false; loader.load("retryable", partial);
        QTRY_COMPARE(loaded.count(), 2); QCOMPARE(requests, 5);
        const auto complete = loader.cached("retryable", html);
        QCOMPARE(complete.count("data:image/png;base64,"), 4);
        QVERIFY(!complete.contains("data-nkmail-src="));
        QVERIFY(!complete.contains("data-nkmail-failed="));
    }

    void qqMissingCredentialExplainsAuthorizationCodeWithoutConnecting() {
        QTemporaryDir root(temporaryTemplate()); QVERIFY(seed(root.path(), 1, false));
        {
            MailDatabase db; QVERIFY(db.open(root.path()));
            auto qq = db.account(); qq.imapHost = "imap.qq.com"; QVERIFY(db.saveAccount(qq));
            QVERIFY(db.savePage(synthetic::page(qq, "INBOX", 0, 1)));
        }
        MailController controller(false, root.path());
        QTRY_COMPARE(messages(controller)->count(), 1);
        controller.setMessagesFlagged({0}, true);
        QVERIFY(controller.error().contains("QQ Mail authorization code"));
        QVERIFY(controller.error().contains("Remember password"));
        QCOMPARE(synthetic::folderCalls.load(), 0);
        QCOMPARE(synthetic::pageCalls.load(), 0);
        QCOMPARE(synthetic::sendCalls.load(), 0);
    }

    void flagsDuringBodyDownload_data() {
        QTest::addColumn<bool>("flagsFirst");
        QTest::addColumn<bool>("markRead");
        QTest::newRow("read-before-body") << true << true;
        QTest::newRow("read-after-body") << false << true;
        QTest::newRow("flag-before-body") << true << false;
        QTest::newRow("flag-after-body") << false << false;
    }
    void flagsDuringBodyDownload() {
        QFETCH(bool, flagsFirst); QFETCH(bool, markRead);
        QTemporaryDir root(temporaryTemplate()); QVERIFY(seed(root.path(), 1));
        QSemaphore bodyRelease, flagsRelease;
        class DelayedFlags final : public MailTransport {
        public:
            QSemaphore *release;
            void storeFlagsMany(const Account &, const QString &, const QString &, const QStringList &, const QStringList &, bool) override { release->acquire(); }
        };
        auto transport = std::make_shared<DelayedFlags>(); transport->release = &flagsRelease;
        const auto normal = synthetic::content;
        synthetic::content = [&bodyRelease, normal](const Account &a, const QString &folder, const QString &validity, const QString &uid) {
            bodyRelease.acquire(); auto c = normal(a, folder, validity, uid);
            c.summary.unread = true;
            c.displayHtml = QStringLiteral("<p>Synthetic HTML body</p>").repeated(1100);
            return c;
        };
        MailController controller(false, root.path(), nullptr, transport);
        ReleaseOnExit bodyCleanup{bodyRelease}, flagsCleanup{flagsRelease};
        QTRY_VERIFY(controller.status().contains("restored"));
        controller.openMessage("120", "100");
        if (markRead) controller.setMessageRead(0, true);
        else controller.setMessagesFlagged({0}, true);
        if (flagsFirst) {
            flagsRelease.release();
            QTRY_VERIFY(controller.status().contains("Messages updated"));
            QVERIFY(controller.selectedMessage().value("bodyPending").toBool());
            QVERIFY(controller.selectedMessage().value("bodyLoading").toBool());
        }
        bodyRelease.release();
        QTRY_COMPARE(controller.selectedMessage().value("text").toString(), QString("Synthetic body 120"));
        if (!flagsFirst) { flagsRelease.release(); QTRY_VERIFY(controller.status().contains("Messages updated")); }
        QCOMPARE(controller.selectedMessage().value("displayHtml").toString(), QStringLiteral("<p>Synthetic HTML body</p>").repeated(1100));
        QCOMPARE(controller.selectedMessage().value(markRead ? "unread" : "flagged").toBool(), !markRead);
        QVERIFY(!controller.selectedMessage().value("bodyPending").toBool());
        QVERIFY(!controller.selectedMessage().value("bodyLoading").toBool());
        MailDatabase db; QVERIFY(db.open(root.path())); const auto cached = db.content("INBOX", "100", "120");
        QVERIFY(cached); QCOMPARE(markRead ? cached->summary.unread : cached->summary.flagged, !markRead);
    }

    void uncachedHtmlBodySurvivesAsyncDeliveryAndCache() {
        QTemporaryDir root(temporaryTemplate()); QVERIFY(seed(root.path(), 1));
        QSemaphore release;
        const QString html = QStringLiteral("<p>Synthetic HTML body</p>").repeated(1100);
        const auto normal = synthetic::content;
        synthetic::content = [&release, normal, html](const Account &a, const QString &folder, const QString &validity, const QString &uid) {
            release.acquire();
            auto result = normal(a, folder, validity, uid);
            result.html = html; result.displayHtml = html;
            return result;
        };
        MailController controller(false, root.path()); ReleaseOnExit cleanup{release};
        QTRY_VERIFY(controller.status().contains("restored"));
        controller.openMessage("120", "100");
        QVERIFY(controller.selectedMessage().value("bodyPending").toBool());
        release.release();
        QTRY_COMPARE(controller.selectedMessage().value("displayHtml").toString(), html);
        QCOMPARE(controller.selectedMessage().value("text").toString(), QString("Synthetic body 120"));
        QVERIFY(!controller.selectedMessage().value("bodyLoading").toBool());
        MailDatabase db; QVERIFY(db.open(root.path()));
        const auto cached = db.content("INBOX", "100", "120");
        QVERIFY(cached); QCOMPARE(cached->displayHtml, html);
        controller.openMessage("120", "100");
        QCOMPARE(controller.selectedMessage().value("displayHtml").toString(), html);
    }

    void bodyLoadingPreservesHeaderAndOffersRetryAfterFailure() {
        QTemporaryDir root(temporaryTemplate()); QVERIFY(seed(root.path(), 1));
        QSemaphore release;
        const auto normal = synthetic::content;
        synthetic::content = [&release](const Account &, const QString &, const QString &, const QString &) -> Content {
            release.acquire(); throw std::runtime_error("Synthetic body failure");
        };
        MailController controller(false, root.path()); ReleaseOnExit cleanup{release};
        QTRY_VERIFY(controller.status().contains("restored"));
        controller.openMessage("120", "100");
        QVERIFY(controller.selectedMessage().value("bodyLoading").toBool());
        QVERIFY(controller.selectedMessage().value("bodyPending").toBool());
        QCOMPARE(controller.selectedMessage().value("subject").toString(), QString("even"));
        QCOMPARE(controller.selectedMessage().value("senderAddress").toString(), QString("sender@example.invalid"));
        QVERIFY(controller.selectedMessage().value("text").toString().isEmpty());
        release.release();
        QTRY_VERIFY(!controller.selectedMessage().value("bodyLoading").toBool());
        QVERIFY(!controller.selectedMessage().value("bodyError").toString().isEmpty());
        QCOMPARE(controller.selectedMessage().value("subject").toString(), QString("even"));
        synthetic::content = normal;
        controller.openMessage("120", "100");
        QTRY_COMPARE(controller.selectedMessage().value("text").toString(), QString("Synthetic body 120"));
        QVERIFY(!controller.selectedMessage().value("bodyPending").toBool());
        QVERIFY(!controller.selectedMessage().value("bodyLoading").toBool());
        QVERIFY(controller.selectedMessage().value("bodyError").toString().isEmpty());
    }

    void inboxSyncIsolatesAccountsFailuresAndPopState() {
        QTemporaryDir root(temporaryTemplate()); QVERIFY(seed(root.path(), 0, false));
        auto first = account(); first.password = "first-secret";
        auto bad = first; bad.id = "bad"; bad.name = "Broken";
        auto pop = first; pop.id = "pop"; pop.incomingProtocol = "pop3"; pop.password = "pop-secret";
        MailDatabase db; QVERIFY(db.open(root.path())); QVERIFY(db.saveAccount(bad)); QVERIFY(db.saveAccount(pop));
        QVERIFY(db.open(root.path(), pop.id));
        Page prior; prior.folder = "INBOX"; prior.uidValidity = "pop3-uidl-v1";
        Summary kept; kept.folder = prior.folder; kept.uidValidity = prior.uidValidity; kept.uid = "opaque-kept"; kept.flagged = true;
        Summary hidden = kept; hidden.uid = "opaque-hidden"; prior.messages = {kept, hidden};
        QVERIFY(db.savePage(prior)); QVERIFY(db.removePopMessages({hidden}));
        std::atomic_bool identitiesCorrect{true};
        synthetic::page = [&identitiesCorrect](const Account &a, const QString &folder, int offset, int limit) {
            if (folder != "INBOX" || offset != 0 || limit != 50) identitiesCorrect = false;
            if (a.id == "bad") throw std::runtime_error("synthetic unavailable");
            if (a.password != (a.id == "pop" ? "pop-secret" : "first-secret")) identitiesCorrect = false;
            Page p; p.folder = folder; p.uidValidity = a.id == "pop" ? "pop3-uidl-v1" : "100";
            for (const auto &uid : {QString("opaque-kept"), QString("opaque-hidden")}) {
                Summary row; row.folder = folder; row.uidValidity = p.uidValidity; row.uid = uid; row.unread = true; p.messages.append(row);
            }
            return p;
        };
        AccountSession credentials(root.path()); InboxSync sync(root.path(), &credentials, std::make_shared<MailTransport>());
        QSignalSpy done(&sync, &InboxSync::finished); QSignalSpy updated(&sync, &InboxSync::updated);
        sync.start({first, bad, pop}); sync.start({first}); // Coalesce overlapping refreshes.
        QTRY_COMPARE(done.count(), 1); QCOMPARE(updated.count(), 2); QVERIFY(identitiesCorrect);
        QCOMPARE(done.first().first().toStringList().size(), 1); QCOMPARE(synthetic::pageCalls.load(), 3);
        QCOMPARE(db.cachedPage("INBOX").messages.size(), 1);
        QVERIFY(db.cachedPage("INBOX").messages.first().flagged); QVERIFY(!db.cachedPage("INBOX").messages.first().unread);
        QVERIFY(db.open(root.path())); QCOMPARE(db.cachedPage("INBOX").messages.size(), 2);
    }
    void inboxSyncSkipsMissingCredentialsAndContinues() {
        QTemporaryDir root(temporaryTemplate()); QVERIFY(seed(root.path(), 0, false));
        auto missing = account(); auto ready = missing; ready.id = "ready"; ready.password = "synthetic-secret";
        MailDatabase db; QVERIFY(db.open(root.path())); QVERIFY(db.saveAccount(ready));
        AccountSession credentials(root.path()); InboxSync sync(root.path(), &credentials, std::make_shared<MailTransport>());
        QSignalSpy done(&sync, &InboxSync::finished); QSignalSpy updated(&sync, &InboxSync::updated);
        sync.start({missing, ready}); QTRY_COMPARE(done.count(), 1);
        QCOMPARE(done.first().first().toStringList().size(), 1); QCOMPARE(updated.count(), 1);
        QCOMPARE(updated.first().first().toString(), QString("ready")); QCOMPARE(synthetic::pageCalls.load(), 1);
    }
    void unifiedInboxSyncSurvivesSourceSwitchWhileHeadersArePending() {
        QTemporaryDir root(temporaryTemplate()); QVERIFY(seed(root.path(), 1));
        MailDatabase db; QVERIFY(db.open(root.path())); auto other = account(); other.id = "other";
        other.address = other.username = "other@example.invalid"; QVERIFY(db.saveAccount(other));
        QVERIFY(db.open(root.path(), other.id));
        QVERIFY(db.savePage(synthetic::page(other, "INBOX", 0, 1)));
        auto body = synthetic::content(other, "INBOX", "100", "120"); body.text = "Other body"; QVERIFY(db.saveContent(body));
        AccountSession keys(root.path()); QSettings settings(QDir(root.path()).filePath("credentials.ini"), QSettings::IniFormat);
        settings.setValue(keys.key(other) + "/restoreAllowed", true); settings.sync();
        QSemaphore entered, release; auto original = synthetic::page;
        synthetic::page = [&](const Account &a, const QString &f, int o, int n) {
            if (a.id == "default") { entered.release(); release.acquire(); }
            auto p = original(a, f, o, n); for (auto &row : p.messages) row.subject = a.id; return p;
        };
        MailController controller(false, root.path()); ReleaseOnExit cleanup{release};
        QTRY_VERIFY(controller.status().contains("restored")); controller.selectSmartMailbox("allInbox"); controller.refresh();
        QTRY_VERIFY(entered.available()); entered.acquire(); QVERIFY(controller.busy());
        controller.openMessage("120", "100", "INBOX", "other");
        QCOMPARE(controller.currentAccountId(), QString("other"));
        QCOMPARE(controller.selectedMessage().value("text").toString(), QString("Other body"));
        release.release(); QTRY_COMPARE(controller.status(), QString("All inboxes updated")); QVERIFY(!controller.busy());
        QCOMPARE(controller.currentAccountId(), QString("other")); QCOMPARE(controller.selectedMessage().value("text").toString(), QString("Other body"));
        QCOMPARE(db.cachedPage("INBOX").messages.first().subject, QString("other"));
        QVERIFY(db.open(root.path())); QCOMPARE(db.cachedPage("INBOX").messages.first().subject, QString("default"));
    }
    void inboxSyncDiscardsRemovedEditedAndCancelledResults_data() {
        QTest::addColumn<int>("mode");
        QTest::newRow("removed") << 0; QTest::newRow("edited") << 1; QTest::newRow("cancelled") << 2;
    }
    void inboxSyncDiscardsRemovedEditedAndCancelledResults() {
        QFETCH(int, mode);
        QTemporaryDir root(temporaryTemplate()); QVERIFY(seed(root.path(), 0, false));
        auto a = account(); a.password = "synthetic-secret";
        QSemaphore entered, release; const auto original = synthetic::page;
        synthetic::page = [&](const Account &account, const QString &f, int o, int n) { entered.release(); release.acquire(); return original(account, f, o, n); };
        AccountSession credentials(root.path()); InboxSync sync(root.path(), &credentials, std::make_shared<MailTransport>());
        ReleaseOnExit cleanup{release}; QSignalSpy updated(&sync, &InboxSync::updated); QSignalSpy done(&sync, &InboxSync::finished);
        sync.start({a}); QTRY_VERIFY(entered.available()); entered.acquire();
        MailDatabase db; QVERIFY(db.open(root.path()));
        if (mode == 0) QVERIFY(db.removeAccount(a.id));
        if (mode == 1) { a.imapHost = "changed.example.invalid"; QVERIFY(db.saveAccount(a)); }
        if (mode == 2) sync.cancel();
        release.release();
        if (mode != 2) QTRY_COMPARE(done.count(), 1);
        else { QTest::qWait(50); QVERIFY(!sync.running()); }
        QCOMPARE(updated.count(), 0); QVERIFY(db.cachedPage("INBOX").messages.isEmpty());
    }
    void unifiedInboxRefreshDownloadsOtherAccountsAndKeepsBodyAndPagination() {
        QTemporaryDir root(temporaryTemplate()); QVERIFY(seed(root.path(), 80));
        MailDatabase db; QVERIFY(db.open(root.path()));
        Content content = synthetic::content(account(), "INBOX", "100", "41"); QVERIFY(db.saveContent(content));
        auto other = account(); other.id = "other"; other.address = other.username = "other@example.invalid"; QVERIFY(db.saveAccount(other));
        AccountSession keys(root.path());
        QSettings settings(QDir(root.path()).filePath("credentials.ini"), QSettings::IniFormat);
        settings.setValue(keys.key(other) + "/restoreAllowed", true); settings.sync();
        MailController controller(false, root.path()); QTRY_VERIFY(controller.status().contains("restored"));
        controller.selectSmartMailbox("allInbox"); controller.loadMore(); QCOMPARE(messages(controller)->count(), 80);
        controller.openMessage("41", "100", "INBOX", "default");
        QCOMPARE(controller.selectedMessage().value("text").toString(), content.text);
        controller.refresh(); controller.refresh();
        QTRY_COMPARE(controller.status(), QString("All inboxes updated"));
        QCOMPARE(synthetic::pageCalls.load(), 2); QCOMPARE(controller.currentAccountId(), QString("default"));
        QCOMPARE(messages(controller)->count(), 80); QVERIFY(controller.hasMore());
        QCOMPARE(controller.selectedMessage().value("text").toString(), content.text);
        controller.loadMore(); QCOMPARE(messages(controller)->count(), 130);
        QVERIFY(db.open(root.path(), "other")); QCOMPARE(db.cachedPage("INBOX").messages.size(), 50);
    }
    void unifiedInboxReadsSameUidFromCorrectAccountWithoutWrites() {
        QTemporaryDir root(temporaryTemplate()); QVERIFY(seed(root.path(), 1));
        {
            MailDatabase db; QVERIFY(db.open(root.path()));
            auto first = synthetic::content(account(), "INBOX", "100", "120"); first.text = "First account body"; QVERIFY(db.saveContent(first));
            QVERIFY(db.open(root.path(), "other")); auto other = account(); other.id = "other";
            other.address = other.username = "other@example.invalid"; QVERIFY(db.saveAccount(other));
            QVERIFY(db.savePage(synthetic::page(other, "INBOX", 0, 1)));
        }
        int writes = 0;
        class NoWrites final : public MailTransport {
        public:
            int *writes;
            void storeFlagsMany(const Account &, const QString &, const QString &, const QStringList &, const QStringList &, bool) override { ++*writes; }
            void removeOrMove(const Account &, const QString &, const QString &, const QStringList &, const QString &) override { ++*writes; }
        };
        auto transport = std::make_shared<NoWrites>(); transport->writes = &writes;
        const auto normal = synthetic::content;
        synthetic::content = [normal](const Account &a, const QString &f, const QString &v, const QString &u) {
            auto c = normal(a, f, v, u); c.text = "Downloaded for " + a.id; return c;
        };
        MailController controller(false, root.path(), nullptr, transport);
        QTRY_VERIFY(controller.status().contains("restored"));
        controller.selectSmartMailbox("allInbox"); QCOMPARE(messages(controller)->count(), 2);
        controller.openMessage("120", "100", "INBOX", "other");
        QCOMPARE(controller.currentAccountId(), QString("other"));
        QCOMPARE(controller.smartMailbox(), QString("allInbox"));
        QTRY_COMPARE(controller.selectedMessage().value("text").toString(), QString("Downloaded for other"));
        QCOMPARE(messages(controller)->count(), 2);
        QCOMPARE(writes, 0); // Opening through the controller alone remains read-only.
        controller.openMessage("120", "100", "INBOX", "default");
        QCOMPARE(controller.selectedMessage().value("text").toString(), QString("First account body"));
        QCOMPARE(controller.currentAccountId(), QString("default"));
        QCOMPARE(controller.smartMailbox(), QString("allInbox"));
        controller.openMessage("120", "100", "INBOX", "missing-account");
        QCOMPARE(controller.currentAccountId(), QString("default"));
        controller.selectFolder("INBOX"); QVERIFY(controller.smartMailbox().isEmpty());
    }
    void unifiedInboxKeepsLoadedPagesWhenChangingSourceAccount() {
        QTemporaryDir root(temporaryTemplate()); QVERIFY(seed(root.path(), 80));
        {
            MailDatabase db; QVERIFY(db.open(root.path(), "other"));
            auto other = account(); other.id = "other";
            other.address = other.username = "other@example.invalid";
            QVERIFY(db.saveAccount(other));
            auto page = synthetic::page(other, "INBOX", 0, 1);
            page.messages[0].date = "2030-01-01T00:00:00Z";
            QVERIFY(db.savePage(page));
        }
        MailController controller(false, root.path());
        QTRY_VERIFY(controller.status().contains("restored"));
        controller.selectSmartMailbox("allInbox");
        while (controller.hasMore()) controller.loadMore();
        QCOMPARE(messages(controller)->count(), 81);
        controller.openMessage("120", "100", "INBOX", "other");
        QCOMPARE(controller.currentAccountId(), QString("other"));
        QCOMPARE(messages(controller)->count(), 81);
        QVERIFY(!controller.hasMore());
        controller.openMessage("41", "100", "INBOX", "default");
        QCOMPARE(controller.currentAccountId(), QString("default"));
        QTRY_COMPARE(controller.selectedMessage().value("text").toString(), QString("Synthetic body 41"));
        QCOMPARE(messages(controller)->count(), 81);
    }
    void smartMailboxOpensDuplicateUidFromSourceFolder() {
        QTemporaryDir root(temporaryTemplate());
        QVERIFY(seed(root.path(), 0, false));
        {
            MailDatabase db; QVERIFY(db.open(root.path()));
            for (const auto &folder : {QString("INBOX"), QString("Archive")}) {
                Summary summary; summary.folder = folder; summary.uid = "1";
                summary.uidValidity = folder == "INBOX" ? "100" : "200";
                summary.flagged = true;
                Page page; page.folder = folder; page.uidValidity = summary.uidValidity; page.messages = {summary};
                QVERIFY(db.savePage(page));
                Content content; content.summary = summary; content.text = folder;
                QVERIFY(db.saveContent(content));
            }
        }
        MailController controller(false, root.path());
        QTRY_VERIFY(controller.configured());
        controller.selectSmartMailbox("flagged");
        QCOMPARE(messages(controller)->count(), 2);
        controller.openMessage("1", "200", "Archive");
        QCOMPARE(controller.selectedMessage().value("text").toString(), QString("Archive"));
        controller.openMessage("1", "100", "INBOX");
        QCOMPARE(controller.selectedMessage().value("text").toString(), QString("INBOX"));
        QCOMPARE(synthetic::contentCalls.load(), 0);
        controller.selectFolder("INBOX");
        QVERIFY(controller.smartMailbox().isEmpty());
        QCOMPARE(messages(controller)->count(), 1);
    }
    void popRetainsAndPaginatesCachedMailAfterServerRemoval() {
        QTemporaryDir root(temporaryTemplate()); QVERIFY(seed(root.path()));
        {
            MailDatabase db; QVERIFY(db.open(root.path())); auto a = db.account(); a.incomingProtocol = "pop3";
            QVERIFY(db.saveAccount(a)); QVERIFY(db.saveFolders({{"INBOX", "Inbox", 70, "inbox"}}));
            QVERIFY(db.savePage(synthetic::page(a, "INBOX", 0, 70)));
        }
        const auto original = synthetic::page;
        synthetic::page = [original](const Account &a, const QString &folder, int, int) {
            auto page = original(a, folder, 0, 1); page.hasMore = false; return page;
        };
        MailController controller(false, root.path()); QTRY_VERIFY(controller.status().contains("restored"));
        controller.refresh(); QTRY_COMPARE(synthetic::pageCalls.load(), 1); QTRY_VERIFY(!controller.busy());
        QCOMPARE(messages(controller)->count(), 50); QVERIFY(controller.hasMore());
        controller.loadMore(); QCOMPARE(messages(controller)->count(), 70); QVERIFY(!controller.hasMore());
        QCOMPARE(synthetic::pageCalls.load(), 1); // Remaining local mail needs no POP connection.
    }
    void popUsesLocalFlagsDeletionAndSentWithoutImapWrites() {
        QTemporaryDir root(temporaryTemplate()); QVERIFY(seed(root.path()));
        {
            MailDatabase db; QVERIFY(db.open(root.path())); auto a = db.account(); a.incomingProtocol = "pop3";
            QVERIFY(db.saveAccount(a)); QVERIFY(db.saveFolders({{"INBOX", "Inbox", 1, "inbox"}, {"Sent", "Sent", 0, "sent"}}));
            auto p = synthetic::page(a, "INBOX", 0, 1); p.uidValidity = "pop3-uidl-v1";
            p.messages[0].uidValidity = p.uidValidity; p.messages[0].uid = "opaque-B"; p.messages[0].unread = true;
            QVERIFY(db.savePage(p));
        }
        class NoRemoteWrites final : public MailTransport {
        public:
            int writes = 0;
            void storeFlagsMany(const Account &, const QString &, const QString &, const QStringList &, const QStringList &, bool) override { ++writes; }
            void removeOrMove(const Account &, const QString &, const QString &, const QStringList &, const QString &) override { ++writes; }
        };
        auto transport = std::make_shared<NoRemoteWrites>();
        MailController controller(false, root.path(), nullptr, transport);
        QTRY_VERIFY(controller.status().contains("restored")); QCOMPARE(messages(controller)->count(), 1);
        controller.setMessagesRead({0}, true); QVERIFY(!messages(controller)->get(0).value("unread").toBool());
        controller.setMessagesFlagged({0}, true); QVERIFY(messages(controller)->get(0).value("flagged").toBool());
        controller.moveMessages({0}, "Sent"); QCOMPARE(messages(controller)->count(), 1);
        controller.deleteMessages({0}); QCOMPARE(messages(controller)->count(), 0); QCOMPARE(transport->writes, 0);
        auto draft = controller.newDraft(); draft.insert("to", "nobody@example.invalid"); draft.insert("body", "POP sent fixture");
        controller.sendDraft(draft); QTRY_COMPARE(synthetic::sendCalls.load(), 1); QTRY_VERIFY(!controller.sending());
        QCOMPARE(synthetic::sentFolderCalls.load(), 0);
        controller.selectFolder("Sent"); QCOMPARE(messages(controller)->count(), 1);
        controller.openMessage(draft.value("id").toString(), "pop-local-v1", "Sent");
        QCOMPARE(controller.selectedMessage().value("text").toString(), QString("POP sent fixture"));
        const auto reads = synthetic::pageCalls.load(); controller.refresh(); QCOMPARE(synthetic::pageCalls.load(), reads);
        controller.sendDraft(draft); QCOMPARE(synthetic::sendCalls.load(), 1);
    }
    void serverManagedSentCopyDoesNotAppendOrResend() {
        QTemporaryDir root(temporaryTemplate()); QVERIFY(seed(root.path()));
        { MailDatabase db; QVERIFY(db.open(root.path())); auto a = db.account(); a.serverSavesSent = true; QVERIFY(db.saveAccount(a)); }
        MailController controller(false, root.path());
        QTRY_VERIFY(controller.status().contains("restored"));
        auto draft = controller.newDraft(); draft.insert("to", "nobody@example.invalid");
        controller.sendDraft(draft);
        QTRY_COMPARE(synthetic::sendCalls.load(), 1);
        QTRY_VERIFY(!controller.sending());
        QCOMPARE(synthetic::sentFolderCalls.load(), 0);
        QCOMPARE(controller.loadDraft(draft.value("id").toString()).value("state").toString(), QString("accepted"));
        controller.sendDraft(draft);
        QCOMPARE(synthetic::sendCalls.load(), 1);
    }
    void setupChecksBothServersWithoutSending() {
        class Probe final : public MailTransport {
        public:
            std::atomic_int imap{0}, smtp{0};
            bool fail = false, failIncoming = false;
            QList<Folder> folders(const Account &) override {
                ++imap;
                if (failIncoming) throw BackendError("Listing folders (IMAP mail.example.invalid:1143, STARTTLS, custom CA). Certificate verification failed.");
                return {};
            }
            void verifySmtp(const Account &) override { ++smtp; if (fail) throw std::runtime_error("private-server-error"); }
        };
        auto transport = std::make_shared<Probe>();
        AccountSetup setup(transport, true);
        QSignalSpy finished(&setup, &AccountSetup::finished);
        setup.verify({}, "synthetic-password");
        setup.verify({}, "duplicate");
        QTRY_COMPARE(finished.count(), 1);
        QVERIFY(finished.at(0).at(0).toBool());
        QCOMPARE(transport->imap.load(), 1); QCOMPARE(transport->smtp.load(), 1);
        QCOMPARE(synthetic::sendCalls.load(), 0);
        QCOMPARE(synthetic::credentialWrites.load(), 0);
        transport->fail = true;
        setup.verify({}, "retry");
        QTRY_COMPARE(finished.count(), 2);
        QVERIFY(!finished.at(1).at(0).toBool());
        QVERIFY(!finished.at(1).at(1).toString().contains("private-server-error"));
        QCOMPARE(setup.stage(), QString("failed"));
        transport->failIncoming = true;
        setup.verify({}, "synthetic-password");
        QTRY_COMPARE(finished.count(), 3);
        QVERIFY(!finished.at(2).at(0).toBool());
        const auto error = finished.at(2).at(1).toString();
        QVERIFY(error.contains("mail.example.invalid:1143"));
        QVERIFY(error.contains("STARTTLS") && error.contains("custom CA"));
        QVERIFY(error.contains("Certificate verification failed"));
        QVERIFY(!error.contains("synthetic-password"));
        QCOMPARE(transport->smtp.load(), 2);
    }

    void googleAuthorizationUsesSharedSetupAndKeychainWithoutSerializingTokens() {
        QTemporaryDir root(temporaryTemplate());
        MailController controller(false, root.path());
        QTRY_COMPARE(controller.status(), QString("Add your email account to get started"));
        auto *setup = qobject_cast<AccountSetup *>(controller.accountSetup()); QVERIFY(setup);
        auto *flow = setup->findChild<GoogleOAuthFlow *>(); QVERIFY(flow);
        const auto credential = GoogleTokens::credential("oauth-user@example.invalid", "SYNTHETIC-REFRESH-NOT-IN-DATABASE", "fixture.apps.googleusercontent.com");
        flow->granted("oauth-user@example.invalid", credential);
        QVERIFY(setup->googleAuthorized());
        QCOMPARE(synthetic::folderCalls.load(), 0); QCOMPARE(synthetic::sendCalls.load(), 0);
        QVERIFY(controller.configureGoogleAccount());
        QCOMPARE(controller.accounts().size(), 1);
        const auto metadata = controller.accounts().first().toMap();
        QCOMPARE(metadata.value("authMethod").toString(), QString("google_oauth"));
        QVERIFY(!QJsonDocument::fromVariant(metadata).toJson().contains("SYNTHETIC-REFRESH"));
        QTRY_COMPARE(synthetic::credentialWrites.load(), 1);
        QVERIFY(synthetic::credentialWriteKeys.last().contains(":google-oauth:profile-"));
        QVERIFY(!setup->googleAuthorized());
        QCOMPARE(synthetic::sendCalls.load(), 0);
        MailDatabase db; QVERIFY(db.open(root.path(), "oauth-user@example.invalid"));
        const auto saved = db.account(); QCOMPARE(saved.authMethod, QString("google_oauth"));
        QVERIFY(saved.password.isEmpty());

        // Switching credentials keeps the account identity and cached body intact.
        Content cached; cached.summary = synthetic::page(saved, "INBOX", 0, 1).messages.first();
        cached.text = "Synthetic cached body before password migration";
        QVERIFY(db.saveContent(cached));
        QTRY_VERIFY(!controller.busy());
        QVERIFY(controller.configureAccount(metadata, "synthetic-app-password", true));
        QCOMPARE(controller.accounts().size(), 1);
        const auto migrated = controller.accounts().first().toMap();
        QCOMPARE(migrated.value("id"), metadata.value("id"));
        QCOMPARE(migrated.value("authMethod").toString(), QString("password"));
        const auto retained = db.content("INBOX", cached.summary.uidValidity, cached.summary.uid);
        QVERIFY(retained); QCOMPARE(retained->text, cached.text);
        QCOMPARE(synthetic::sendCalls.load(), 0);
    }
    void selectedLegacyCacheUpgradesOnceWithoutDiscardingFallback_data() {
        QTest::addColumn<int>("formatVersion");
        QTest::newRow("legacy-layout") << 0;
        QTest::newRow("before-cid-support") << 1;
    }
    void selectedLegacyCacheUpgradesOnceWithoutDiscardingFallback() {
        QFETCH(int, formatVersion);
        QTemporaryDir root(temporaryTemplate()); QVERIFY(seed(root.path(), 1));
        {
            MailDatabase db; QVERIFY(db.open(root.path()));
            Content c; c.summary = synthetic::page(account(), "INBOX", 0, 1).messages.first();
            c.text = "Legacy cached text"; c.html = "<p>Legacy cached text</p>"; c.bodyFormatVersion = formatVersion;
            QVERIFY(db.saveContent(c));
        }
        const auto normal = synthetic::content;
        synthetic::content = [normal](const Account &a, const QString &f, const QString &v, const QString &u) {
            auto c = normal(a, f, v, u);
            c.displayHtml = "<table><tr><td style=\"padding:24px\">Restored layout</td></tr></table>";
            return c;
        };
        MailController controller(false, root.path());
        QTRY_VERIFY(controller.status().contains("restored"));
        controller.openMessage("120", "100");
        QCOMPARE(controller.selectedMessage().value("text").toString(), QString("Legacy cached text"));
        QTRY_VERIFY(!controller.selectedMessage().value("displayHtml").toString().isEmpty());
        QCOMPARE(synthetic::contentCalls.load(), 1);
        controller.openMessage("120", "100");
        QCOMPARE(synthetic::contentCalls.load(), 1);
        MailDatabase db; QVERIFY(db.open(root.path()));
        const auto cached = db.content("INBOX", "100", "120");
        QVERIFY(cached); QCOMPARE(cached->bodyFormatVersion, CurrentBodyFormatVersion);
        QVERIFY(!cached->displayHtml.isEmpty());
    }
    void initTestCase() { QVERIFY(QDir().mkpath(QStringLiteral(NKMAIL_CONTROLLER_TMP_ROOT))); }
    void init() { synthetic::reset(); }
    void demoNeverUsesExternalBoundaries();
    void refreshAndPagination();
    void batchCommandsUseFreshValidityAndPersist();
    void failedCommandPreservesCache();
    void commandServiceRejectsInvalidMove();
    void backgroundCredentialsResolvePerAccount();
    void disconnectPermissionSurvivesRestart();
    void imagesCacheRenderedContentPerAccount();
    void closingImageLoaderCancelsStalledRequest();
    void cachedSearchNeverFetches();
    void refreshFailureStillPaginatesCache();
    void failedNetworkAppendUsesCachedTail();
    void latePageIgnoredDuringCachedSearch();
    void newerSelectionWinsOverLateBody();
    void draftAttachmentsSurviveControllerRestart();
    void uidValidityChangeRestartsPagination();
    void staleBodySelectionCannotExportPreviousAttachment();
    void lateResultsIgnoredAfterFolderChange();
    void lateCredentialCannotUndoDisconnect();
    void credentialKeysAreProfileScoped();
    void lateCredentialCompletionPreservesDisconnectTombstone();
    void accountTransportChangeClearsVisibleCache();
    void staleDraftMapNeverResends();
    void liveSendSurvivesSidebarProbes();
    void pendingSendCanBeCancelled();
    void draftsStayWithTheirAccount();
    void interruptedSendRestoresUnknown();
    void composeReplyAndForward();
    void replyAllQuotedNamesAndExactSelfExclusion();
    void unsupportedReplyRecipientsFailClosed();
    void attachmentExportAndDraftDiscard();
};
void ControllerTests::demoNeverUsesExternalBoundaries()
{
    QTemporaryDir root(temporaryTemplate());
    MailController controller(true, root.path());
    QTRY_COMPARE(messages(controller)->count(), 8);
    QVERIFY(!controller.selectedMessage().isEmpty());
    controller.refresh();
    controller.setSearch("design");
    QVERIFY(messages(controller)->count() > 0);
    auto draft = controller.newDraft();
    draft.insert("to", "nobody@example.invalid");
    controller.sendDraft(draft);
    QCOMPARE(controller.loadDraft(draft.value("id").toString()).value("state").toString(), QStringLiteral("draft"));
    QCOMPARE(synthetic::folderCalls.load(), 0);
    QCOMPARE(synthetic::pageCalls.load(), 0);
    QCOMPARE(synthetic::contentCalls.load(), 0);
    QCOMPARE(synthetic::sendCalls.load(), 0);
    QCOMPARE(synthetic::credentialReads.load(), 0);
    QCOMPARE(synthetic::credentialWrites.load(), 0);
    QCOMPARE(synthetic::credentialDeletes.load(), 0);
}
namespace {
class RecordingTransport final : public MailTransport {
public:
    std::atomic_int flagCalls{0}, removeCalls{0};
    void removeOrMove(const Account &, const QString &, const QString &, const QStringList &, const QString &) override { ++removeCalls; }
    bool fail = false;
    void storeFlagsMany(const Account &, const QString &, const QString &validity,
                        const QStringList &uids, const QStringList &, bool) override {
        if (validity != "100" || uids.size() != 2) throw BackendError("Wrong command identity");
        ++flagCalls;
        if (fail) throw BackendError("Synthetic command failure");
    }
};
}
void ControllerTests::commandServiceRejectsInvalidMove()
{
    QTemporaryDir root(temporaryTemplate()); MailDatabase db; QVERIFY(db.open(root.path()));
    auto backend = std::make_shared<RecordingTransport>();
    MailboxCommands commands(db, backend);
    QSignalSpy done(&commands, &MailboxCommands::completed);
    Summary message; message.folder = "INBOX"; message.uidValidity = "100"; message.uid = "1";
    commands.execute(account(), {message}, MailboxCommands::Action::Move);
    QCOMPARE(done.count(), 1); QVERIFY(!done.last().at(2).toString().isEmpty());
    auto other = account(); other.id = "other";
    commands.execute(other, {message}, MailboxCommands::Action::Remove);
    QCOMPARE(done.count(), 2); QVERIFY(!done.last().at(2).toString().isEmpty());
    auto archived = message; archived.folder = "Archive";
    commands.execute(account(), {message, archived}, MailboxCommands::Action::Remove);
    QCOMPARE(done.count(), 3); QVERIFY(!done.last().at(2).toString().isEmpty());
    QCOMPARE(backend->removeCalls.load(), 0);
}
void ControllerTests::batchCommandsUseFreshValidityAndPersist()
{
    QTemporaryDir root(temporaryTemplate());
    QVERIFY(seed(root.path())); // No cached UIDVALIDITY before network refresh.
    auto backend = std::make_shared<RecordingTransport>();
    MailController controller(false, root.path(), nullptr, backend);
    QTRY_VERIFY(controller.status().contains("restored"));
    controller.refresh(); QTRY_VERIFY(!controller.busy());
    controller.setMessagesRead({0, 1}, false);
    QTRY_COMPARE(backend->flagCalls.load(), 1);
    QTRY_VERIFY(controller.status().contains("updated"));
    MailDatabase probe; QVERIFY(probe.open(root.path()));
    QCOMPARE(probe.unreadCounts().value("INBOX"), 2);
    controller.setMessagesFlagged({0, 1}, true);
    QTRY_COMPARE(backend->flagCalls.load(), 2);
    QTRY_VERIFY(messages(controller)->get(0).value("flagged").toBool());
    controller.setSearch("even"); controller.setSearch("");
    QVERIFY(messages(controller)->get(0).value("flagged").toBool());
}
void ControllerTests::failedCommandPreservesCache()
{
    QTemporaryDir root(temporaryTemplate()); QVERIFY(seed(root.path()));
    auto backend = std::make_shared<RecordingTransport>(); backend->fail = true;
    MailController controller(false, root.path(), nullptr, backend);
    QTRY_VERIFY(controller.status().contains("restored"));
    controller.refresh(); QTRY_VERIFY(!controller.busy());
    controller.setMessagesRead({0, 1}, false);
    QTRY_VERIFY(!controller.error().isEmpty());
    QVERIFY(!messages(controller)->get(0).value("unread").toBool());
    MailDatabase probe; QVERIFY(probe.open(root.path()));
    QCOMPARE(probe.unreadCounts().value("INBOX"), 0);
}
void ControllerTests::backgroundCredentialsResolvePerAccount()
{
    QTemporaryDir root(temporaryTemplate());
    AccountSession session(root.path());
    auto a = account(); a.id = "second"; a.password = "synthetic-session";
    session.write(session.key(a), a.password);
    session.clear(); a.password.clear();
    bool resolved = false;
    session.resolve(a, [&](const Account &ready) { resolved = ready.id == "second" && !ready.password.isEmpty(); });
    QTRY_VERIFY(resolved);
    QCOMPARE(synthetic::credentialReadKeys.last(), session.key(a));
    auto other = a; other.id = "third";
    QVERIFY(session.key(a) != session.key(other));
}
void ControllerTests::disconnectPermissionSurvivesRestart()
{
    QTemporaryDir root(temporaryTemplate()); QVERIFY(seed(root.path()));
    {
        MailController controller(false, root.path());
        QTRY_VERIFY(controller.status().contains("restored"));
        controller.configureAccount(controller.account(), "synthetic-session", true);
        QTest::qWait(50);
        const auto resets = synthetic::readResets.load();
        controller.disconnectAccount();
        QTRY_VERIFY(synthetic::readResets.load() > resets);
    }
    const auto before = synthetic::credentialReads.load();
    MailController restarted(false, root.path());
    QTRY_VERIFY(restarted.configured());
    QTest::qWait(50);
    QCOMPARE(synthetic::credentialReads.load(), before);
    restarted.refresh(); QCOMPARE(synthetic::folderCalls.load(), 0);
}
void ControllerTests::imagesCacheRenderedContentPerAccount()
{
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    int requests = 0;
    connect(&server, &QTcpServer::newConnection, this, [&] {
        auto socket = server.nextPendingConnection();
        connect(socket, &QTcpSocket::readyRead, socket, [&, socket] {
            socket->readAll(); ++requests;
            const auto image = QByteArray::fromBase64("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+aX2kAAAAASUVORK5CYII=");
            socket->write("HTTP/1.1 200 OK\r\nContent-Type: image/png\r\nContent-Length: " + QByteArray::number(image.size()) + "\r\nConnection: close\r\n\r\n" + image);
            socket->disconnectFromHost();
        });
        connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    });
    RemoteImageLoader loader;
    QSignalSpy loaded(&loader, &RemoteImageLoader::loaded);
    Summary message; message.folder = "INBOX"; message.uidValidity = "100"; message.uid = "1";
    const auto key = RemoteImageLoader::key("first", message);
    const auto second = RemoteImageLoader::key("second", message);
    const QString html = QString("<img data-nkmail-src=\"http://127.0.0.1:%1/image\">").arg(server.serverPort());
    loader.load(key, html);
    QTRY_COMPARE(loaded.count(), 1);
    QVERIFY(loader.cached(key, html).contains("data:image/png;base64,"));
    QVERIFY(loader.cached(key, html).contains("width=\"1\" height=\"1\""));
    loader.load(key, html);
    QCOMPARE(loaded.count(), 2); QCOMPARE(requests, 1);
    QVERIFY(second != key);
    QCOMPARE(loader.cached(second, html), html);
    loader.load(second, html);
    QTRY_COMPARE(loaded.count(), 3); QCOMPARE(requests, 2);
    const auto layoutKey = RemoteImageLoader::key("first", message, 1);
    const QString layout = QString("<img data-nkmail-src=\"http://127.0.0.1:%1/image\" data-nkmail-layout=\"1\" width=\"80\" style=\"width:80px\">").arg(server.serverPort());
    loader.load(layoutKey, layout);
    QTRY_COMPARE(loaded.count(), 4); QCOMPARE(requests, 3);
    const auto rendered = loader.cached(layoutKey, layout);
    QVERIFY(rendered.contains(QStringLiteral("src=\"data:image/png;base64,")));
    QVERIFY(rendered.contains(QStringLiteral("width=\"80\"")));
    QVERIFY(rendered.contains(QStringLiteral("style=\"width:80px\"")));
    QVERIFY(!rendered.contains(QStringLiteral("data-nkmail-src=")));
}
void ControllerTests::closingImageLoaderCancelsStalledRequest()
{
    QTcpServer server; QVERIFY(server.listen(QHostAddress::LocalHost));
    bool requested = false;
    connect(&server, &QTcpServer::newConnection, this, [&] {
        auto socket = server.nextPendingConnection();
        connect(socket, &QTcpSocket::readyRead, socket, [&, socket] { socket->readAll(); requested = true; });
    });
    auto *loader = new RemoteImageLoader;
    loader->load("stalled", QString("<img data-nkmail-src=\"http://127.0.0.1:%1/stall\">").arg(server.serverPort()));
    QTRY_VERIFY(requested);
    QElapsedTimer elapsed; elapsed.start();
    delete loader;
    QVERIFY(elapsed.elapsed() < 1500);
}
void ControllerTests::refreshAndPagination()
{
    QTemporaryDir root(temporaryTemplate());
    QVERIFY(seed(root.path()));
    MailController controller(false, root.path());
    QTRY_COMPARE(synthetic::credentialReads.load(), 1);
    QTRY_VERIFY(controller.status().contains("restored"));
    controller.refresh();
    QTRY_VERIFY(!controller.busy());
    QCOMPARE(messages(controller)->count(), 50);
    QVERIFY(controller.hasMore());
    controller.loadMore();
    QTRY_VERIFY(!controller.busy());
    QCOMPARE(messages(controller)->count(), 100);
    controller.loadMore();
    QTRY_VERIFY(!controller.busy());
    QCOMPARE(messages(controller)->count(), 120);
    QVERIFY(!controller.hasMore());
    QCOMPARE(offsets(), QList<int>({0, 50, 100}));
    controller.loadMore();
    QCOMPARE(synthetic::pageCalls.load(), 3);
}
void ControllerTests::cachedSearchNeverFetches()
{
    QTemporaryDir root(temporaryTemplate());
    QVERIFY(seed(root.path(), 120));
    MailController controller(false, root.path());
    QTRY_VERIFY(controller.status().contains("restored"));
    controller.setSearch("EVEN");
    QCOMPARE(messages(controller)->count(), 50);
    QVERIFY(controller.hasMore());
    controller.loadMore();
    QCOMPARE(messages(controller)->count(), 60);
    QVERIFY(!controller.hasMore());
    controller.refresh();
    QTRY_VERIFY(!controller.busy());
    QCOMPARE(synthetic::pageCalls.load(), 0);
    controller.setSearch("' OR 1=1 --");
    QCOMPARE(messages(controller)->count(), 0);
    QCOMPARE(synthetic::contentCalls.load(), 0);
}
void ControllerTests::refreshFailureStillPaginatesCache()
{
    QTemporaryDir root(temporaryTemplate());
    QVERIFY(seed(root.path(), 120));
    synthetic::folders = [](const Account &) -> QList<Folder> { throw BackendError("Synthetic offline failure"); };
    synthetic::page = [](const Account &, const QString &, int, int) -> Page { throw BackendError("Synthetic offline failure"); };
    MailController controller(false, root.path());
    QTRY_VERIFY(controller.status().contains("restored"));
    QCOMPARE(messages(controller)->count(), 50);
    controller.refresh();
    QTRY_VERIFY(!controller.busy());
    QVERIFY(!controller.error().isEmpty());
    controller.loadMore();
    QTRY_VERIFY(!controller.busy());
    QCOMPARE(messages(controller)->count(), 100);
    controller.loadMore();
    QTRY_VERIFY(!controller.busy());
    QCOMPARE(messages(controller)->count(), 120);
}
void ControllerTests::failedNetworkAppendUsesCachedTail()
{
    QTemporaryDir root(temporaryTemplate());
    QVERIFY(seed(root.path(), 120));
    const auto normal = synthetic::page;
    synthetic::page = [normal](const Account &a, const QString &folder, int offset, int limit) {
        if (offset > 0) throw BackendError("Synthetic network lost after first page");
        return normal(a, folder, offset, limit);
    };
    MailController controller(false, root.path());
    QTRY_VERIFY(controller.status().contains("restored"));
    controller.refresh();
    QTRY_VERIFY(!controller.busy());
    QCOMPARE(messages(controller)->count(), 50);
    controller.loadMore();
    QTRY_VERIFY(!controller.busy());
    QCOMPARE(messages(controller)->count(), 100);
    QVERIFY(!controller.error().isEmpty());
    controller.loadMore();
    QCOMPARE(messages(controller)->count(), 120);
    QCOMPARE(offsets(), QList<int>({0, 50}));
}
void ControllerTests::latePageIgnoredDuringCachedSearch()
{
    QTemporaryDir root(temporaryTemplate());
    QVERIFY(seed(root.path(), 120));
    QSemaphore release;
    const auto normal = synthetic::page;
    synthetic::page = [&release, normal](const Account &a, const QString &folder, int offset, int limit) {
        release.acquire();
        return normal(a, folder, offset, limit);
    };
    MailController controller(false, root.path());
    ReleaseOnExit cleanup{release};
    QTRY_VERIFY(controller.status().contains("restored"));
    controller.refresh();
    QTRY_COMPARE(synthetic::pageCalls.load(), 1);
    controller.setSearch("even");
    QCOMPARE(messages(controller)->count(), 50);
    release.release();
    // Drain the queued completion through another task in the same pool.
    controller.openMessage("120", "100");
    QTRY_VERIFY(!controller.selectedMessage().isEmpty() && !controller.selectedMessage().value("bodyPending").toBool());
    QCOMPARE(controller.search(), QStringLiteral("even"));
    for (int row = 0; row < messages(controller)->count(); ++row)
        QCOMPARE(messages(controller)->get(row).value("subject").toString(), QStringLiteral("even"));
    controller.loadMore();
    QCOMPARE(messages(controller)->count(), 60);
    QCOMPARE(synthetic::pageCalls.load(), 1);
}
void ControllerTests::newerSelectionWinsOverLateBody()
{
    QTemporaryDir root(temporaryTemplate());
    QVERIFY(seed(root.path()));
    QSemaphore release;
    const auto normal = synthetic::content;
    synthetic::content = [&release, normal](const Account &a, const QString &folder, const QString &validity, const QString &uid) {
        if (uid == QLatin1String("120")) release.acquire();
        return normal(a, folder, validity, uid);
    };
    MailController controller(false, root.path());
    ReleaseOnExit cleanup{release};
    QTRY_VERIFY(controller.status().contains("restored"));
    controller.openMessage("120", "100");
    QTRY_COMPARE(synthetic::contentCalls.load(), 1);
    controller.openMessage("119", "100");
    release.release();
    QTRY_COMPARE(controller.selectedMessage().value("text").toString(), QStringLiteral("Synthetic body 119"));
    QCOMPARE(controller.selectedUid(), QStringLiteral("119"));
    QCOMPARE(synthetic::contentCalls.load(), 2);
}
void ControllerTests::draftAttachmentsSurviveControllerRestart()
{
    QTemporaryDir root(temporaryTemplate());
    QVERIFY(seed(root.path(), 0, false));
    const QString source = root.filePath("synthetic-source.txt");
    QFile file(source);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write("synthetic attachment fixture"), 28);
    file.close();
    QString id, copy;
    {
        MailController controller(false, root.path());
        QTRY_VERIFY(controller.configured());
        auto draft = controller.newDraft();
        id = draft.value("id").toString();
        const auto attachment = controller.addAttachment(QUrl::fromLocalFile(source).toString());
        QVERIFY(!attachment.isEmpty());
        copy = attachment.value("path").toString();
        QVERIFY(copy != source);
        draft.insert("attachments", QVariantList{attachment});
        draft.insert("body", QStringLiteral("durable body"));
        QVERIFY(!controller.saveDraft(draft).isEmpty());
    }
    QVERIFY(QFile::remove(source));
    MailController restarted(false, root.path());
    QTRY_VERIFY(restarted.configured());
    const auto recovered = restarted.loadDraft(id);
    QCOMPARE(recovered.value("body").toString(), QStringLiteral("durable body"));
    const auto attachments = recovered.value("attachments").toList();
    QCOMPARE(attachments.size(), 1);
    QCOMPARE(attachments.first().toMap().value("path").toString(), copy);
    QVERIFY(!attachments.first().toMap().contains("bytes"));
    QFile recoveredFile(copy);
    QVERIFY(recoveredFile.open(QIODevice::ReadOnly));
    QCOMPARE(recoveredFile.readAll(), QByteArray("synthetic attachment fixture"));
    QCOMPARE(synthetic::credentialReads.load(), 0);
}
void ControllerTests::uidValidityChangeRestartsPagination()
{
    QTemporaryDir root(temporaryTemplate());
    QVERIFY(seed(root.path()));
    const auto normalPage = synthetic::page;
    synthetic::page = [normalPage](const Account &a, const QString &folder, int offset, int limit) {
        auto p = normalPage(a, folder, offset, limit);
        if (offset > 0 || synthetic::pageCalls.load() > 2) {
            p.uidValidity = "101";
            for (auto &s : p.messages) s.uidValidity = p.uidValidity;
        }
        return p;
    };
    MailController controller(false, root.path());
    QTRY_VERIFY(controller.status().contains("restored"));
    controller.refresh();
    QTRY_VERIFY(!controller.busy());
    controller.openMessage("120", "100");
    QTRY_VERIFY(!controller.selectedMessage().isEmpty() && !controller.selectedMessage().value("bodyPending").toBool());
    controller.loadMore();
    QTRY_VERIFY(!controller.busy());
    QCOMPARE(offsets(), QList<int>({0, 50, 0}));
    QCOMPARE(messages(controller)->count(), 50);
    QCOMPARE(messages(controller)->get(0).value("uid").toString(), QStringLiteral("120"));
    QCOMPARE(messages(controller)->get(0).value("uidValidity").toString(), QStringLiteral("101"));
    QVERIFY(controller.selectedMessage().isEmpty());
    QVERIFY(controller.selectedUid().isEmpty());
}
void ControllerTests::staleBodySelectionCannotExportPreviousAttachment()
{
    QTemporaryDir root(temporaryTemplate());
    QVERIFY(seed(root.path()));
    MailController controller(false, root.path());
    QTRY_VERIFY(controller.status().contains("restored"));
    controller.openMessage("120", "100");
    QTRY_VERIFY(!controller.selectedMessage().isEmpty() && !controller.selectedMessage().value("bodyPending").toBool());
    controller.disconnectAccount();
    controller.openMessage("119", "100");
    QVERIFY(controller.selectedMessage().value("bodyPending").toBool());
    QVERIFY(controller.selectedMessage().value("text").toString().isEmpty());
    const auto target = root.filePath("must-not-export-previous-message.txt");
    controller.saveAttachment(0, QUrl::fromLocalFile(target).toString());
    QVERIFY(!QFile::exists(target));
}
void ControllerTests::lateResultsIgnoredAfterFolderChange()
{
    QTemporaryDir root(temporaryTemplate());
    QVERIFY(seed(root.path()));
    QSemaphore release;
    const auto normal = synthetic::content;
    synthetic::content = [&release, normal](const Account &a, const QString &folder, const QString &validity, const QString &uid) {
        release.acquire();
        return normal(a, folder, validity, uid);
    };
    MailController controller(false, root.path());
    ReleaseOnExit cleanup{release};
    QTRY_VERIFY(controller.status().contains("restored"));
    controller.openMessage("120", "100");
    QTRY_COMPARE(synthetic::contentCalls.load(), 1);
    controller.selectFolder("Archive");
    release.release();
    QTRY_VERIFY(!controller.busy());
    QCOMPARE(controller.currentFolder(), QStringLiteral("Archive"));
    QVERIFY(controller.selectedMessage().isEmpty());
    QVERIFY(controller.selectedUid().isEmpty());
    QCOMPARE(messages(controller)->get(0).value("folder").toString(), QStringLiteral("Archive"));
}
void ControllerTests::lateCredentialCannotUndoDisconnect()
{
    QTemporaryDir root(temporaryTemplate());
    QVERIFY(seed(root.path()));
    CredentialStore *pending = nullptr;
    QString id;
    synthetic::readCredential = [&pending, &id](CredentialStore *store, const QString &accountId) { pending = store; id = accountId; };
    MailController controller(false, root.path());
    QTRY_VERIFY(pending != nullptr);
    controller.disconnectAccount();
    emit pending->passwordReady(id, QStringLiteral("late-old-password"));
    controller.refresh();
    QCOMPARE(synthetic::folderCalls.load(), 0);
    QVERIFY(controller.error().contains("password"));
    QSettings settings(root.filePath("credentials.ini"), QSettings::IniFormat);
    QVERIFY(!settings.value("restoreAllowed").toBool());
}
void ControllerTests::credentialKeysAreProfileScoped()
{
    QTemporaryDir first(temporaryTemplate()), second(temporaryTemplate());
    QVERIFY(seed(first.path()));
    QVERIFY(seed(second.path()));
    MailController one(false, first.path()), two(false, second.path());
    QTRY_COMPARE(synthetic::credentialReadKeys.size(), 2);
    QTRY_VERIFY(one.status().contains("restored"));
    QTRY_VERIFY(two.status().contains("restored"));
    const QString keyOne = synthetic::credentialReadKeys.at(0);
    const QString keyTwo = synthetic::credentialReadKeys.at(1);
    QVERIFY(keyOne != keyTwo);
    QVERIFY(keyOne != QLatin1String("default"));
    QVERIFY(keyTwo != QLatin1String("default"));
    one.configureAccount(one.account(), QStringLiteral("first-secret"), true);
    two.configureAccount(two.account(), QStringLiteral("second-secret"), true);
    QCOMPARE(synthetic::credentialWriteKeys, QStringList({keyOne, keyTwo}));
    one.configureAccount(one.account(), {}, false);
    two.configureAccount(two.account(), {}, false);
    QCOMPARE(synthetic::credentialDeleteKeys, QStringList({keyOne, keyTwo}));
    // Canonical spelling of one profile must resolve to its original key.
    MailController same(false, first.path() + QStringLiteral("/./"));
    QTRY_VERIFY(same.configured());
    same.configureAccount(same.account(), QStringLiteral("same-profile"), true);
    QCOMPARE(synthetic::credentialWriteKeys.last(), keyOne);
}
void ControllerTests::lateCredentialCompletionPreservesDisconnectTombstone()
{
    QTemporaryDir root(temporaryTemplate());
    QVERIFY(seed(root.path()));
    MailController controller(false, root.path());
    QTRY_VERIFY(controller.status().contains("restored"));
    controller.configureAccount(controller.account(), QStringLiteral("session-secret"), true);
    controller.disconnectAccount();
    const QString disconnected = controller.status();
    auto *store = controller.findChild<CredentialStore *>();
    QVERIFY(store != nullptr);
    const QString key = synthetic::credentialWriteKeys.last();
    emit store->passwordSaved(key);
    emit store->passwordDeleted(key);
    emit store->passwordReady(key, QStringLiteral("stale-password"));
    QCoreApplication::processEvents(); // includes queued write completion
    QCOMPARE(controller.status(), disconnected);
    QSettings settings(root.filePath("credentials.ini"), QSettings::IniFormat);
    QVERIFY(!settings.value("restoreAllowed").toBool());
    controller.refresh();
    QCOMPARE(synthetic::folderCalls.load(), 0);
}
void ControllerTests::accountTransportChangeClearsVisibleCache()
{
    QTemporaryDir root(temporaryTemplate());
    QVERIFY(seed(root.path(), 120));
    MailController controller(false, root.path());
    QTRY_VERIFY(controller.status().contains("restored"));
    controller.openMessage("120", "100");
    QTRY_VERIFY(!controller.selectedMessage().isEmpty() && !controller.selectedMessage().value("bodyPending").toBool());
    auto configuration = controller.account();
    configuration.insert("imapPort", 1993);
    controller.configureAccount(configuration, QStringLiteral("new-session-password"), false);
    QCOMPARE(messages(controller)->count(), 0);
    QVERIFY(controller.selectedMessage().isEmpty());
    QVERIFY(controller.selectedUid().isEmpty());
    QVERIFY(controller.folders().isEmpty());
}
void ControllerTests::liveSendSurvivesSidebarProbes()
{
    QTemporaryDir root(temporaryTemplate()); QVERIFY(seed(root.path()));
    QSemaphore release;
    synthetic::send = [&release](const Account &, const Draft &) {
        release.acquire(); return SendResult{SendResult::Accepted, {}};
    };
    MailController controller(false, root.path()); ReleaseOnExit cleanup{release};
    QTRY_VERIFY(controller.status().contains("restored"));
    auto draft = controller.newDraft(); draft["to"] = "nobody@example.invalid";
    controller.sendDraft(draft);
    QTRY_COMPARE(synthetic::sendCalls.load(), 1);
    controller.accountUnread(controller.currentAccountId()); controller.foldersFor(controller.currentAccountId());
    QCOMPARE(controller.loadDraft(draft["id"].toString())["state"].toString(), QString("sending"));
    release.release(); QTRY_VERIFY(!controller.sending());
    QCOMPARE(controller.loadDraft(draft["id"].toString())["state"].toString(), QString("accepted"));
}
void ControllerTests::pendingSendCanBeCancelled()
{
    QTemporaryDir root(temporaryTemplate()); QVERIFY(seed(root.path()));
    MailController controller(false, root.path());
    QTRY_VERIFY(controller.status().contains("restored"));
    auto draft = controller.newDraft(); draft["to"] = "nobody@example.invalid";
    controller.setSendDelay(1); controller.sendDraft(draft);
    QVERIFY(controller.sendPending());
    controller.cancelSend(); QVERIFY(!controller.sendPending());
    QTest::qWait(1100);
    QCOMPARE(synthetic::sendCalls.load(), 0);
    QCOMPARE(controller.loadDraft(draft["id"].toString())["state"].toString(), QString("draft"));
}
void ControllerTests::draftsStayWithTheirAccount()
{
    QTemporaryDir root(temporaryTemplate()); QVERIFY(seed(root.path()));
    MailDatabase db; QVERIFY(db.open(root.path())); auto other = account(); other.id = "second";
    QVERIFY(db.saveAccount(other));
    MailController controller(false, root.path());
    QTRY_VERIFY(controller.status().contains("restored"));
    auto draft = controller.newDraft(); draft["body"] = "original"; draft = controller.saveDraft(draft);
    const auto resets = synthetic::readResets.load();
    controller.switchAccount("second");
    QTRY_VERIFY(synthetic::readResets.load() > resets);
    draft["body"] = "wrong account"; QVERIFY(controller.saveDraft(draft).isEmpty());
    controller.switchAccount("default");
    QCOMPARE(controller.loadDraft(draft["id"].toString())["body"].toString(), QString("original"));
}
void ControllerTests::staleDraftMapNeverResends()
{
    QTemporaryDir root(temporaryTemplate());
    QVERIFY(seed(root.path()));
    QSemaphore release;
    synthetic::send = [&release](const Account &, const Draft &) {
        release.acquire();
        return SendResult{SendResult::Unknown, QStringLiteral("Synthetic ambiguous outcome")};
    };
    MailController controller(false, root.path());
    ReleaseOnExit cleanup{release};
    QTRY_VERIFY(controller.status().contains("restored"));
    auto draft = controller.newDraft();
    const auto id = draft.value("id").toString();
    draft.insert("to", "nobody@example.invalid");
    controller.sendDraft(draft);
    QTRY_COMPARE(synthetic::sendCalls.load(), 1);
    QCOMPARE(controller.saveDraft(draft).value("state").toString(), QStringLiteral("sending"));
    controller.sendDraft(draft);
    QCOMPARE(synthetic::sendCalls.load(), 1);
    release.release();
    QTRY_VERIFY(!controller.sending());
    QCOMPARE(controller.loadDraft(id).value("state").toString(), QStringLiteral("unknown"));
    QCOMPARE(controller.saveDraft(draft).value("state").toString(), QStringLiteral("unknown"));
    controller.sendDraft(draft);
    QCOMPARE(synthetic::sendCalls.load(), 1);
}
void ControllerTests::interruptedSendRestoresUnknown()
{
    QTemporaryDir root(temporaryTemplate());
    QVERIFY(seed(root.path()));
    QString id;
    {
        MailDatabase db;
        QVERIFY(db.open(root.path()));
        Draft draft;
        draft.id = id = QStringLiteral("interrupted");
        draft.to = QStringLiteral("nobody@example.invalid");
        QVERIFY(db.saveDraft(draft));
        QVERIFY(db.markDraftState(id, "sending"));
    }
    MailController controller(false, root.path());
    QTRY_VERIFY(controller.status().contains("restored"));
    const auto draft = controller.loadDraft(id);
    QCOMPARE(draft.value("state").toString(), QStringLiteral("unknown"));
    controller.sendDraft(draft);
    QCOMPARE(synthetic::sendCalls.load(), 0);
}
void ControllerTests::composeReplyAndForward()
{
    QTemporaryDir root(temporaryTemplate());
    MailController controller(true, root.path());
    QTRY_VERIFY(!controller.selectedMessage().isEmpty() && !controller.selectedMessage().value("bodyPending").toBool());
    QSignalSpy changed(&controller, &MailController::draftsChanged);
    const auto fresh = controller.newDraft("new");
    QVERIFY(!fresh.value("id").toString().isEmpty());
    QVERIFY(fresh.value("to").toString().isEmpty());
    QVERIFY(fresh.value("subject").toString().isEmpty());
    QVERIFY(fresh.value("body").toString().isEmpty());
    QCOMPARE(fresh.value("state").toString(), QStringLiteral("draft"));
    const auto reply = controller.newDraft("reply");
    QCOMPARE(reply.value("to").toString(), QStringLiteral("hello1@example.invalid"));
    QCOMPARE(reply.value("subject").toString(), QStringLiteral("Re: A quieter place for your inbox"));
    QCOMPARE(reply.value("inReplyTo").toString(), QStringLiteral("<demo-0@example.invalid>"));
    QCOMPARE(reply.value("references"), reply.value("inReplyTo"));
    QVERIFY(reply.value("body").toString().contains("\n> Hi there,\n> \n"));
    QVERIFY(reply.value("attachments").toList().isEmpty());
    const auto all = controller.newDraft("replyAll");
    QCOMPARE(all.value("to"), reply.value("to"));
    QVERIFY(all.value("cc").toString().isEmpty());
    const auto forward = controller.newDraft("forward");
    QVERIFY(forward.value("to").toString().isEmpty());
    QCOMPARE(forward.value("subject").toString(), QStringLiteral("Fwd: A quieter place for your inbox"));
    QVERIFY(forward.value("inReplyTo").toString().isEmpty());
    QVERIFY(forward.value("references").toString().isEmpty());
    const auto attachments = forward.value("attachments").toList();
    QCOMPARE(attachments.size(), 1);
    const auto metadata = attachments.first().toMap();
    QCOMPARE(metadata.value("name").toString(), QStringLiteral("Design direction.txt"));
    QVERIFY(!metadata.contains("bytes"));
    QFile copied(metadata.value("path").toString());
    QVERIFY(copied.open(QIODevice::ReadOnly));
    QCOMPARE(copied.readAll(), QByteArray("A calmer inbox. Clear hierarchy. Familiar interactions.\n"));
    QCOMPARE(controller.loadDraft(forward.value("id").toString()), forward);
    QCOMPARE(changed.count(), 4);
    // Subject prefixes are not repeatedly added.
    controller.openMessage("95", "20261029");
    const auto prefixed = controller.newDraft("reply");
    QCOMPARE(prefixed.value("subject").toString(), QStringLiteral("Re: The little things"));
}
void ControllerTests::replyAllQuotedNamesAndExactSelfExclusion()
{
    QTemporaryDir root(temporaryTemplate());
    QVERIFY(seed(root.path()));
    const auto normal = synthetic::content;
    synthetic::content = [normal](const Account &a, const QString &folder, const QString &validity, const QString &uid) {
        auto c = normal(a, folder, validity, uid);
        c.summary.senderAddress = QStringLiteral("sender@example.invalid");
        c.replyTo = QStringLiteral("\"Sender, Team\" <sender@example.invalid>");
        c.to = QStringLiteral("\"Test, User\" <TEST@example.invalid>, \"Doe, Jane\" <jane@example.invalid>, nottest@example.invalid");
        c.cc = QStringLiteral("Jane again <JANE@example.invalid>, Sender <sender@example.invalid>, other@example.invalid");
        return c;
    };
    MailController controller(false, root.path());
    QTRY_VERIFY(controller.status().contains("restored"));
    controller.openMessage("120", "100");
    QTRY_VERIFY(!controller.selectedMessage().isEmpty() && !controller.selectedMessage().value("bodyPending").toBool());
    const auto reply = controller.newDraft("replyAll");
    QVERIFY(!reply.isEmpty());
    QCOMPARE(reply.value("cc").toString(), QStringLiteral("jane@example.invalid, nottest@example.invalid, other@example.invalid"));
    QCOMPARE(reply.value("to").toString(), QStringLiteral("sender@example.invalid"));
    QCOMPARE(synthetic::sendCalls.load(), 0);
}
void ControllerTests::unsupportedReplyRecipientsFailClosed()
{
    QTemporaryDir root(temporaryTemplate());
    QVERIFY(seed(root.path()));
    const auto normal = synthetic::content;
    synthetic::content = [normal](const Account &a, const QString &folder, const QString &validity, const QString &uid) {
        auto c = normal(a, folder, validity, uid);
        c.summary.senderAddress = QStringLiteral("sender@example.invalid");
        c.replyTo = QStringLiteral("sender@example.invalid");
        c.to = QStringLiteral("Friends: jane@example.invalid, bob@example.invalid;");
        return c;
    };
    MailController controller(false, root.path());
    QTRY_VERIFY(controller.status().contains("restored"));
    controller.openMessage("120", "100");
    QTRY_VERIFY(!controller.selectedMessage().isEmpty() && !controller.selectedMessage().value("bodyPending").toBool());
    const auto before = controller.drafts().size();
    QVERIFY(controller.newDraft("replyAll").isEmpty());
    QVERIFY(!controller.error().isEmpty());
    QCOMPARE(controller.drafts().size(), before);
    // Reply uses only Reply-To; an unsupported To group does not block it.
    QVERIFY(!controller.newDraft("reply").isEmpty());
    QVERIFY(controller.newDraft("unsupported-mode").isEmpty());
}
void ControllerTests::attachmentExportAndDraftDiscard()
{
    QTemporaryDir root(temporaryTemplate());
    MailController controller(true, root.path());
    QTRY_VERIFY(!controller.selectedMessage().isEmpty() && !controller.selectedMessage().value("bodyPending").toBool());
    const auto exported = root.filePath("exported.txt");
    controller.saveAttachment(0, QUrl::fromLocalFile(exported).toString());
    QFile file(exported);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const auto original = file.readAll();
    file.close();
    QCOMPARE(original, QByteArray("A calmer inbox. Clear hierarchy. Familiar interactions.\n"));
    controller.saveAttachment(0, QUrl::fromLocalFile(exported).toString());
    QVERIFY(!controller.error().isEmpty());
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), original);
    file.close();
    controller.saveAttachment(-1, QUrl::fromLocalFile(root.filePath("invalid-index.txt")).toString());
    QVERIFY(!QFile::exists(root.filePath("invalid-index.txt")));
    QVERIFY(controller.addAttachment("https://example.invalid/fixture.txt").isEmpty());
    QVERIFY(controller.addAttachment(QUrl::fromLocalFile(root.filePath("missing")).toString()).isEmpty());
    QFile large(root.filePath("oversized.bin"));
    QVERIFY(large.open(QIODevice::WriteOnly));
    QVERIFY(large.resize(15 * 1024 * 1024 + 1));
    large.close();
    QVERIFY(controller.addAttachment(QUrl::fromLocalFile(large.fileName()).toString()).isEmpty());
    const auto attached = controller.addAttachment(QUrl::fromLocalFile(exported).toString());
    QVERIFY(!attached.isEmpty());
    auto draft = controller.newDraft();
    draft.insert("attachments", QVariantList{attached});
    QVERIFY(!controller.saveDraft(draft).isEmpty());
    const QString id = draft.value("id").toString();
    QSignalSpy changed(&controller, &MailController::draftsChanged);
    controller.discardDraft(id);
    QVERIFY(controller.loadDraft(id).isEmpty());
    QCOMPARE(changed.count(), 1);
    QVERIFY(QFile::exists(exported));
    QVERIFY(QFile::exists(attached.value("path").toString()));
    QCOMPARE(synthetic::sendCalls.load(), 0);
    QCOMPARE(synthetic::credentialReads.load(), 0);
}
QTEST_GUILESS_MAIN(ControllerTests)
#include "tst_controller.moc"
