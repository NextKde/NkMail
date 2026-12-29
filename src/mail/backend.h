#pragma once

#include "../MailTypes.h"
#include <stdexcept>

namespace nkmail {

// Only credential-free diagnostics cross the protocol boundary. Never pass raw server replies.
class BackendError final : public std::runtime_error {
public:
    explicit BackendError(const char *message) : std::runtime_error(message) {}
    explicit BackendError(const QString &message) : std::runtime_error(message.toStdString()) {}
};

struct InboxStats {
    QString uidValidity;
    int messages = 0;
    int unseen = 0;
    QString maxUid;
};

// Blocking operations: invoke on a dedicated caller-owned worker thread, never
// the GUI thread. TLS verification is mandatory; no plaintext fallback/retry.
class MailioBackend final {
public:
    static void verifySmtp(const Account &account);
    static InboxStats inboxStats(const Account &account);
    static QList<Folder> folders(const Account &account);
    // Opt-in connection reuse is thread-local and requires a dedicated serial
    // owner. Reset on account/credential lifecycle changes; idle reuse is 60s.
    static Page page(const Account &account, const QString &folder,
                     int offset, int limit = 50, bool reuseConnection = false);
    static Content content(const Account &account, const QString &folder,
                           const QString &uidValidity, const QString &uid, bool reuseConnection = false);
    static void resetReadConnection();
    static QList<QVariantMap> search(const Account &account, const QString &folder,
                                     const QString &uidValidity, const QString &query, int limit);
    static SendResult send(const Account &account, const Draft &draft, QByteArray *raw = nullptr);
    static QString sentFolder(const Account &account);
    static void appendSent(const Account &account, const QString &folder,
                           const QByteArray &raw);
    // Checks capabilities before any write, and performs all steps on one session.
    static void removeOrMove(const Account &account, const QString &folder,
                             const QString &uidValidity, const QStringList &uids,
                             const QString &destination = {});
    static void storeFlags(const Account &account, const QString &folder,
                           const QString &uidValidity, const QString &uid,
                           const QStringList &flags, bool add);
    static void copyTo(const Account &account, const QString &folder,
                       const QString &uidValidity, const QString &uid,
                       const QString &destination);
    static void expunge(const Account &account, const QString &folder,
                        const QString &uidValidity, const QString &uid = {},
                        bool *usedFullExpunge = nullptr);
    static void storeFlagsMany(const Account &account, const QString &folder,
                               const QString &uidValidity, const QStringList &uids,
                               const QStringList &flags, bool add);
    static void copyMany(const Account &account, const QString &folder,
                         const QString &uidValidity, const QStringList &uids,
                         const QString &destination);
    static void expungeMany(const Account &account, const QString &folder,
                            const QString &uidValidity, const QStringList &uids,
                            bool *usedFullExpunge = nullptr);
};

} // namespace nkmail
