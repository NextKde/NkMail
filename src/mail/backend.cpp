#include "backend.h"

#include "HtmlSanitizer.h"
#include "Pop3Session.h"
#include "auth/GoogleOAuth.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QBuffer>
#include <QImageReader>
#include <QFile>
#include <QFileInfo>
#include <QElapsedTimer>
#include <QCryptographicHash>
#include <memory>
#include <QRegularExpression>
#include <QStringConverter>
#include <QTextDocument>
#include <QThread>
#include <QUuid>
#include <mailio/imap.hpp>
#include <mailio/smtp.hpp>
#include <algorithm>
#include <functional>
#include <limits>
#include <iterator>
#include <set>

namespace nkmail {
namespace {
constexpr qint64 MaxMessage = 25 * 1024 * 1024;
constexpr qint64 MaxAttachment = 15 * 1024 * 1024;
constexpr qint64 MaxDecoded = 25 * 1024 * 1024;
constexpr auto Timeout = std::chrono::milliseconds(15000);
using Mime = mailio::mime;
using Imap = mailio::imap;
using Message = mailio::message;

// mailio decodes MIME only after consuming the tagged FETCH completion. A
// malformed message throws before it clears the completed response. Reset only
// for those two decoding errors, never for an incomplete command or TLS error.
class ReadImap final : public Imap {
public:
    using Imap::Imap;
    using Ranges = std::list<messages_range_t>;
    using Messages = std::map<unsigned long, Message>;

    Messages fetchHeaders(const Ranges &ranges, fetch_options_t flags)
    {
        if (ranges.empty()) return {};
        try {
            return fetch(ranges, flags, mailio::codec::line_len_policy_t::NONE);
        } catch (const mailio::mime_error &) {
        } catch (const mailio::codec_error &) {
        }
        if (ranges.size() == 1) {
            const auto uid = ranges.front().first;
            Message placeholder;
            placeholder.flags(responseFlags(uid));
            reset_grammar_parser();
            return {{uid, std::move(placeholder)}};
        }
        reset_grammar_parser();
        // Split only the failed group, on the same read-only selection. The
        // original search bounds this recursion to at most 100 distinct UIDs.
        const auto mid = std::next(ranges.begin(), ranges.size() / 2);
        auto messages = fetchHeaders(Ranges(ranges.begin(), mid), flags);
        messages.merge(fetchHeaders(Ranges(mid, ranges.end()), flags));
        return messages;
    }

private:
    std::vector<std::string> responseFlags(unsigned long uid) const
    {
        // UID and FLAGS can appear in either order. Never invent a read state
        // for a vanished message or copy flags from an unsolicited update.
        for (const auto &token : mandatory_part_) {
            const auto &fields = token->parenthesized_list;
            bool matches = false, hasFlags = false;
            std::vector<std::string> flags;
            for (auto it = fields.begin(); it != fields.end(); ++it) {
                const auto value = std::next(it);
                if (value == fields.end()) break;
                const auto key = QByteArray::fromStdString((*it)->atom).toUpper();
                if (key == "UID") matches = (*value)->atom == std::to_string(uid);
                if (key == "FLAGS" && (*value)->token_type == grammar_token_t::token_type_t::LIST) {
                    hasFlags = true;
                    for (const auto &flag : (*value)->parenthesized_list) flags.push_back(flag->atom);
                }
            }
            if (matches && hasFlags) return flags;
        }
        throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Server returned an invalid page."));
    }
};

// The dedicated serial MailboxSync worker owns this session; no socket crosses
// threads or profiles. Direct backend callers remain one-shot unless opted in.
struct ReadConnection {
    std::unique_ptr<ReadImap> imap;
    QByteArray identity;
    QElapsedTimer idle;
};
thread_local ReadConnection readConnection;
QByteArray readIdentity(const Account &a) {
    QCryptographicHash hash(QCryptographicHash::Sha256);
    for (const auto &field : {a.id, a.address, a.username, a.password, a.authMethod,
                            a.imapHost, QString::number(a.imapPort),
                            QString::number(a.imapStartTls), a.caFile}) {
        hash.addData(field.toUtf8()); hash.addData(QByteArray(1, '\0'));
    }
    if (!a.caFile.isEmpty()) {
        QFile ca(a.caFile);
        if (ca.open(QIODevice::ReadOnly)) hash.addData(ca.readAll());
    }
    return hash.result();
}


std::string utf8(const QString &s) { return s.toUtf8().toStdString(); }
QString unicode(const std::string &s, const std::string &charset = "UTF-8")
{
    QStringDecoder decoder(charset.empty() ? "UTF-8" : charset.c_str());
    const QByteArray bytes(s.data(), qsizetype(s.size()));
    return decoder.isValid() ? decoder.decode(bytes) : QString::fromUtf8(bytes);
}
QString unicode(const mailio::string_t &s) { return unicode(s.buffer, s.charset); }

void workerOnly()
{
    if (QCoreApplication::instance() &&
        QThread::currentThread() == QCoreApplication::instance()->thread())
        throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Mail operations must run on a worker thread."));
}
void singleLine(const QString &s)
{
    for (const QChar c : s)
        if (c.unicode() < 32 || c.unicode() == 127)
            throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Invalid mail field."));
}
void accountValid(const Account &a, bool smtp)
{
    workerOnly();
    if ((a.incomingProtocol != "imap" && a.incomingProtocol != "pop3")
        || (a.incomingProtocol == "pop3" && a.authMethod != "password"))
        throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Unsupported incoming mail protocol or authentication."));
    if (a.authMethod != "password" && a.authMethod != "google_oauth")
        throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Unsupported account authentication method."));
    if (a.authMethod == "google_oauth" && (!a.caFile.isEmpty()
        || a.imapHost != "imap.gmail.com" || a.imapPort != 993 || a.imapStartTls
        || a.smtpHost != "smtp.gmail.com" || !((a.smtpPort == 465 && !a.smtpStartTls) || (a.smtpPort == 587 && a.smtpStartTls))))
        throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Google authorization requires the standard secure Gmail servers."));
    const QString host = smtp ? a.smtpHost : a.imapHost;
    const int port = smtp ? a.smtpPort : a.imapPort;
    singleLine(host); singleLine(a.username); singleLine(a.password);
    if (host.trimmed().isEmpty() || host.contains(u'/') || port < 1 || port > 65535 ||
        a.username.isEmpty() || a.password.isEmpty())
        throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Mail account configuration is incomplete."));
}
void folderValid(const QString &s)
{
    singleLine(s);
    if (s.isEmpty() || s.size() > 4096) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Invalid folder identity."));
}
unsigned long identity(const QString &s)
{
    static const QRegularExpression decimal(QStringLiteral("^[1-9][0-9]{0,9}$"));
    bool ok = false;
    const auto n = s.toULongLong(&ok);
    if (!ok || !decimal.match(s).hasMatch() || n > 0xffffffffULL)
        throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Invalid message identity."));
    return static_cast<unsigned long>(n);
}
std::list<std::string> flagList(const QStringList &flags)
{
    static const QRegularExpression atom(QStringLiteral("^[A-Za-z0-9._\\\\-]+$"));
    if (flags.isEmpty() || flags.size() > 16) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Invalid message flags."));
    std::list<std::string> wire;
    for (const auto &flag : flags) {
        if (flag.isEmpty() || flag.size() > 64 || !atom.match(flag).hasMatch())
            throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Invalid message flags."));
        wire.push_back(utf8(flag));
    }
    return wire;
}
std::string uidSet(const QStringList &uids)
{
    if (uids.size() > 500) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Too many messages selected."));
    std::string set;
    for (const auto &uid : uids) {
        if (!set.empty()) set += ',';
        set += std::to_string(identity(uid));
    }
    return set;
}
mailio::dialog_ssl::ssl_options_t tlsOptions(const Account &a)
{
    return {boost::asio::ssl::context::tls_client, boost::asio::ssl::verify_peer, utf8(a.caFile)};
}
enum class MailStage { Folders, Headers, Smtp };

// mailio details can contain entire protocol lines, including credentials or mail.
// Map only recognised failures to fixed advice, never interpolate the exception.
QString failureReason(const std::exception &error)
{
    const auto message = QByteArray(error.what()).left(128).toLower();
    if (message.contains("timed out"))
        return QCoreApplication::translate("MailErrors", "Connection timed out. Check the server, port and TLS mode.");
    if (message.startsWith("start tls"))
        return QCoreApplication::translate("MailErrors", "The server refused STARTTLS. Check the port and TLS mode.");
    if (message.startsWith("tls handshake") || message.startsWith("switching to ssl")) {
        if (const auto *dialog = dynamic_cast<const mailio::dialog_error *>(&error)) {
            const auto detail = QByteArray::fromStdString(dialog->details().substr(0, 256)).toLower();
            if (detail.contains("certificate verify failed"))
                return QCoreApplication::translate("MailErrors", "Certificate verification failed. Check the server name, certificate validity and trusted CA.");
        }
        return QCoreApplication::translate("MailErrors", "TLS handshake failed. Check the port, TLS mode and CA certificate file.");
    }
    if (message.startsWith("authentication ") || message == "username rejection." || message == "password rejection.")
        return QCoreApplication::translate("MailErrors", "Sign-in was rejected. Check the username and app password.");
    if (message.contains("connecting failed"))
        return QCoreApplication::translate("MailErrors", "Cannot reach the server. Check the host name, port and network.");
    if (message.startsWith("network "))
        return QCoreApplication::translate("MailErrors", "The connection was interrupted. Check the network and TLS mode.");
    if (message.startsWith("select or examine"))
        return QCoreApplication::translate("MailErrors", "The server refused to open the mailbox. Check folder access.");
    if (message.startsWith("fetching message"))
        return QCoreApplication::translate("MailErrors", "The server rejected the header request.");
    if (message.contains("parsing failure") || message.contains("parser failure"))
        return QCoreApplication::translate("MailErrors", "The server returned an invalid mail response.");
    return {};
}

BackendError connectionFailure(const Account &a, MailStage stage, const std::exception &error)
{
    const bool smtp = stage == MailStage::Smtp;
    const bool startTls = smtp ? a.smtpStartTls : a.imapStartTls;
    const auto operation = smtp ? QCoreApplication::translate("MailErrors", "Checking outgoing mail")
        : stage == MailStage::Headers ? QCoreApplication::translate("MailErrors", "Reading message headers")
                                    : QCoreApplication::translate("MailErrors", "Listing folders");
    const auto protocol = smtp ? QStringLiteral("SMTP") : a.incomingProtocol == "pop3" ? QStringLiteral("POP3") : QStringLiteral("IMAP");
    auto host = smtp ? a.smtpHost : a.imapHost;
    static const QRegularExpression safeHost(QStringLiteral("\\A[a-zA-Z0-9._:-]{1,253}\\z"));
    if (!safeHost.match(host).hasMatch()) host = QStringLiteral("…");
    else if (host.contains(u':')) host = QStringLiteral("[%1]").arg(host);
    auto reason = failureReason(error);
    if (reason.isEmpty()) {
        reason = stage == MailStage::Headers
            ? QCoreApplication::translate("MailErrors", "Unable to read message headers. Check account, connection and trusted TLS certificate.")
            : smtp ? QCoreApplication::translate("MailErrors", "Check the SMTP settings and app password.")
                   : QCoreApplication::translate("MailErrors", "Unable to list folders. Check account, connection and trusted TLS certificate.");
    }
    return BackendError(QCoreApplication::translate("MailErrors", "%1 (%2 %3:%4, %5, %6). %7")
        .arg(operation, protocol, host, QString::number(smtp ? a.smtpPort : a.imapPort),
             startTls ? QStringLiteral("STARTTLS") : QCoreApplication::translate("MailErrors", "implicit TLS"),
             a.caFile.isEmpty() ? QCoreApplication::translate("MailErrors", "system CA")
                                : QCoreApplication::translate("MailErrors", "custom CA"), reason));
}

void smtpLogin(mailio::smtp &smtp, const Account &a)
{
    if (a.authMethod == "google_oauth") {
        try { smtp.authenticate(utf8(a.username), utf8(GoogleTokens::accessToken(a.password, a.username)), mailio::smtp::auth_method_t::XOAUTH2); }
        catch (const GoogleOAuthError &) { throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Google authorization needs attention. Enter a Google app password in account settings to reconnect.")); }
        catch (const mailio::smtp_error &) { GoogleTokens::invalidateAccess(a.password); throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Google authorization needs attention. Enter a Google app password in account settings to reconnect.")); }
    } else smtp.authenticate(utf8(a.username), utf8(a.password), mailio::smtp::auth_method_t::LOGIN);
}
void login(Imap &imap, const Account &a)
{
    imap.ssl_options(tlsOptions(a));
    imap.start_tls(a.imapStartTls);
    if (a.authMethod == "google_oauth") {
        try { imap.authenticate(utf8(a.username), utf8(GoogleTokens::accessToken(a.password, a.username)), Imap::auth_method_t::XOAUTH2); }
        catch (const GoogleOAuthError &) { throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Google authorization needs attention. Enter a Google app password in account settings to reconnect.")); }
        catch (const mailio::imap_error &) { GoogleTokens::invalidateAccess(a.password); throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Google authorization needs attention. Enter a Google app password in account settings to reconnect.")); }
    } else imap.authenticate(utf8(a.username), utf8(a.password), Imap::auth_method_t::LOGIN);
    if (imap.capabilities().count("ID")) imap.client_id("NkMail");
}
ReadImap &readSession(const Account &a, bool reuseConnection, bool &reused)
{
    const auto key = readIdentity(a);
    if (!reuseConnection || readConnection.identity != key || !readConnection.idle.isValid()
        || readConnection.idle.elapsed() >= 60000) MailioBackend::resetReadConnection();
    reused = bool(readConnection.imap);
    if (!readConnection.imap) {
        auto connection = std::make_unique<ReadImap>(utf8(a.imapHost), a.imapPort, Timeout);
        login(*connection, a);
        readConnection.imap = std::move(connection);
        readConnection.identity = key;
    }
    return *readConnection.imap;
}
void finishReadSession(bool reuseConnection)
{
    if (reuseConnection) readConnection.idle.restart();
    else MailioBackend::resetReadConnection();
}
Imap::fetch_options_t options(bool headers)
{
    using O = Imap::fetch_options_t;
    return static_cast<O>(int(O::IS_UID) | int(O::FLAGS) | int(O::PEEK) | (headers ? int(O::HEADER_ONLY) : 0));
}
QString addressList(const mailio::mailboxes &boxes)
{
    QStringList result;
    auto add = [&](const mailio::mail_address &a) {
        QString name = unicode(a.name);
        const QString address = unicode(a.address);
        // A decoded display name is data, not an RFC 5322 phrase. Quote it so
        // commas cannot become extra recipients, escaping quoted-pair bytes.
        name.replace(u'\\', QStringLiteral("\\\\"));
        name.replace(u'"', QStringLiteral("\\\""));
        result << (name.isEmpty() ? address : u'"' + name + QStringLiteral("\" <") + address + u'>');
    };
    for (const auto &a : boxes.addresses) add(a);
    for (const auto &g : boxes.groups) for (const auto &a : g.members) add(a);
    return result.join(QStringLiteral(", "));
}
Summary summary(const Message &m, const QString &folder, const QString &validity, unsigned long uid)
{
    Summary s;
    s.folder = folder; s.uidValidity = validity; s.uid = QString::number(uid);
    const auto from = m.from();
    if (!from.addresses.empty()) {
        s.senderAddress = unicode(from.addresses.front().address);
        s.sender = unicode(from.addresses.front().name);
        if (s.sender.isEmpty()) s.sender = s.senderAddress;
    }
    s.recipients = addressList(m.recipients());
    s.subject = unicode(m.subject_raw());
    s.messageId = unicode(m.message_id());
    QStringList inReplyTo, references;
    for (const auto &id : m.in_reply_to()) inReplyTo << unicode(id);
    for (const auto &id : m.references()) references << unicode(id);
    s.inReplyTo = inReplyTo.join(QStringLiteral(" "));
    s.references = references.join(QStringLiteral(" "));
    if (!m.date_time().is_not_a_date_time())
        s.date = unicode(boost::posix_time::to_iso_extended_string(m.date_time().utc_time())) + u'Z';
    s.unread = true;
    for (const auto &f : m.flags()) {
        if (QString::fromStdString(f).compare(QStringLiteral("\\Seen"), Qt::CaseInsensitive) == 0) s.unread = false;
        if (QString::fromStdString(f).compare(QStringLiteral("\\Flagged"), Qt::CaseInsensitive) == 0) s.flagged = true;
    }
    return s;
}
QString folderTitle(const QString &raw)
{
    // RFC 3501 modified UTF-7; retain the exact wire name separately as Folder.id.
    QString result;
    for (qsizetype i = 0; i < raw.size();) {
        if (raw[i] != u'&') { result += raw[i++]; continue; }
        const auto end = raw.indexOf(u'-', i + 1);
        if (end < 0) return raw;
        if (end == i + 1) result += u'&';
        else {
            auto encoded = raw.mid(i + 1, end - i - 1).toLatin1();
            encoded.replace(',', '/');
            const auto bytes = QByteArray::fromBase64(encoded);
            if (bytes.size() % 2) return raw;
            for (qsizetype j = 0; j < bytes.size(); j += 2)
                result += QChar((quint16(quint8(bytes[j])) << 8) | quint8(bytes[j + 1]));
        }
        i = end + 1;
    }
    return result;
}
QString safeName(QString name)
{
    name.replace(u'\\', u'/');
    name = name.section(u'/', -1).trimmed();
    QString cleaned;
    for (const auto c : name)
        if (c.unicode() >= 32 && c.unicode() != 127 && !QStringLiteral(":*?\"<>|").contains(c)) cleaned += c;
    if (cleaned.isEmpty() || cleaned == QStringLiteral(".") || cleaned == QStringLiteral(".."))
        cleaned = QStringLiteral("attachment");
    return cleaned.left(200);
}
class NoResourcesDocument final : public QTextDocument {
    QVariant loadResource(int, const QUrl &) override { return {}; }
};
QString htmlText(const QString &html)
{
    // A detached document is never rendered and cannot load any URL/file resource.
    NoResourcesDocument document;
    document.setHtml(html);
    return document.toPlainText();
}
QString mimeType(Mime::content_type_t type)
{
    QString major;
    switch (type.media_type()) {
    case Mime::media_type_t::TEXT: major = QStringLiteral("text"); break;
    case Mime::media_type_t::IMAGE: major = QStringLiteral("image"); break;
    case Mime::media_type_t::AUDIO: major = QStringLiteral("audio"); break;
    case Mime::media_type_t::VIDEO: major = QStringLiteral("video"); break;
    case Mime::media_type_t::MESSAGE: major = QStringLiteral("message"); break;
    default: major = QStringLiteral("application"); break;
    }
    return major + u'/' + (type.media_subtype().empty() ? QStringLiteral("octet-stream") : unicode(type.media_subtype()));
}
QString rasterDataUrl(const std::string &data)
{
    if (data.empty() || data.size() > 2 * 1024 * 1024) return {};
    QByteArray bytes(data.data(), qsizetype(data.size()));
    QBuffer buffer(&bytes); buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);
    const auto format = reader.format().toLower();
    if (format != "png" && format != "jpeg" && format != "gif" && format != "webp") return {};
    const auto size = reader.size();
    if (!size.isValid() || qint64(size.width()) * size.height() > 16000000 || reader.read().isNull()) return {};
    return QStringLiteral("data:image/%1;base64,%2").arg(QString::fromLatin1(format), QString::fromLatin1(bytes.toBase64()));
}
struct Decoded { QHash<QString, QString> inlineImages; QStringList plain, html, rawHtml; QList<Attachment> attachments; qint64 bytes = 0; int nodes = 0; };
void decodePart(Mime part, Decoded &out, int depth = 0)
{
    if (depth > 24 || ++out.nodes > 500) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Message MIME structure exceeds safety limits."));
    const auto type = part.content_type();
    const auto data = part.content();
    out.bytes += qint64(data.size());
    if (out.bytes > MaxDecoded) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Message exceeds safety limits."));
    auto contentId = unicode(part.content_id()).trimmed();
    // mailio non-strict parsing retains the header's angle brackets.
    if (contentId.startsWith(u'<') && contentId.endsWith(u'>'))
        contentId = contentId.mid(1, contentId.size() - 2);
    const auto imageUrl = contentId.isEmpty() ? QString{} : rasterDataUrl(data);
    if (!imageUrl.isEmpty()) {
        // Duplicate IDs are ambiguous: never silently choose a different part.
        if (out.inlineImages.contains(contentId)) out.inlineImages[contentId].clear();
        else out.inlineImages.insert(contentId, imageUrl);
        if (part.content_disposition() != Mime::content_disposition_t::ATTACHMENT) return;
    }
    const bool attached = part.content_disposition() == Mime::content_disposition_t::ATTACHMENT || !part.name().empty();
    if (attached && type.media_type() != Mime::media_type_t::MULTIPART) {
        if (qint64(data.size()) > MaxAttachment || out.attachments.size() >= 100)
            throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Attachments exceed safety limits."));
        Attachment a;
        a.name = safeName(unicode(part.name())); a.mimeType = mimeType(type);
        a.bytes = QByteArray(data.data(), qsizetype(data.size())); a.size = a.bytes.size();
        out.attachments << std::move(a);
        return;
    }
    if (type.media_type() == Mime::media_type_t::TEXT || type.media_type() == Mime::media_type_t::NONE) {
        const auto text = unicode(data, type.charset().buffer);
        if (QString::fromStdString(type.media_subtype()).compare(QStringLiteral("html"), Qt::CaseInsensitive) == 0) {
            out.rawHtml << text;
            out.html << htmlText(text);
        }
        else if (type.media_subtype().empty() || QString::fromStdString(type.media_subtype()).compare(QStringLiteral("plain"), Qt::CaseInsensitive) == 0)
            out.plain << text;
    }
    for (const auto &child : part.parts()) decodePart(child, out, depth + 1);
}
std::vector<mailio::mail_address> recipients(const QString &field)
{
    singleLine(field);
    if (field.trimmed().isEmpty()) return {};
    if (field.size() > 16384) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Recipient list exceeds safety limits."));
    Message parsed;
    parsed.line_policy(mailio::codec::line_len_policy_t::NONE);
    parsed.parse("From: sender@fixture.invalid\r\nTo: " + utf8(field) + "\r\n\r\n");
    auto list = parsed.recipients().addresses;
    for (const auto &g : parsed.recipients().groups) list.insert(list.end(), g.members.begin(), g.members.end());
    static const QRegularExpression valid(QStringLiteral("^[A-Za-z0-9.!#$%&'*+/=?^_`{|}~-]+@[A-Za-z0-9](?:[A-Za-z0-9.-]*[A-Za-z0-9])?$"));
    if (list.empty() || list.size() > 100) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Invalid recipient list."));
    for (auto &a : list) {
        if (!valid.match(QString::fromStdString(a.address)).hasMatch() || a.address.size() > 254)
            throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Invalid recipient address."));
        a.name = mailio::string_t(utf8(unicode(a.name)), "UTF-8", mailio::codec::codec_t::BASE64);
    }
    return list;
}
Mime::content_type_t attachmentType(const QString &value)
{
    static const QRegularExpression valid(QStringLiteral("^([a-zA-Z0-9.+-]+)/([a-zA-Z0-9.+-]+)$"));
    const auto match = valid.match(value);
    if (!match.hasMatch()) return {Mime::media_type_t::APPLICATION, "octet-stream"};
    const auto major = match.captured(1).toLower();
    Mime::media_type_t type = Mime::media_type_t::APPLICATION;
    if (major == QStringLiteral("text")) type = Mime::media_type_t::TEXT;
    else if (major == QStringLiteral("image")) type = Mime::media_type_t::IMAGE;
    else if (major == QStringLiteral("audio")) type = Mime::media_type_t::AUDIO;
    else if (major == QStringLiteral("video")) type = Mime::media_type_t::VIDEO;
    return {type, utf8(match.captured(2))};
}
Content decodedContent(const Message &m, const QString &folder, const QString &validity, const QString &uid)
{
    Content c; c.summary = summary(m, folder, validity, 1); c.summary.uid = uid;
    c.messageId = unicode(m.message_id());
    c.replyTo = unicode(m.reply_address().address);
    c.to = addressList(m.recipients()); c.cc = addressList(m.cc_recipients());
    Decoded decoded; decodePart(m, decoded);
    c.text = (decoded.plain.isEmpty() ? decoded.html : decoded.plain).join(QStringLiteral("\n\n"));
    c.html = sanitizeMailHtml(decoded.rawHtml.join(QStringLiteral("\n")));
    c.displayHtml = sanitizeBrowserMailHtml(decoded.rawHtml.join(QStringLiteral("\n")), decoded.inlineImages);
    c.bodyFormatVersion = CurrentBodyFormatVersion;
    c.attachments = std::move(decoded.attachments);
    c.summary.hasAttachments = !c.attachments.isEmpty();
    c.summary.preview = c.text.simplified().left(160);
    return c;
}
constexpr auto PopValidity = "pop3-uidl-v1";
void popFolder(const QString &folder) {
    if (folder != "INBOX") throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "POP supports only the server inbox."));
}
Page popPage(const Account &a, const QString &folder, int offset, int limit) {
    popFolder(folder);
    Pop3Session session(a);
    const auto ids = session.identities();
    Page page; page.folder = folder; page.uidValidity = QLatin1String(PopValidity); page.nextOffset = offset;
    for (const auto &entry : ids) page.inboxIdentities.append(entry.second);
    int skipped = 0; qsizetype bytes = 0;
    for (auto it = ids.rbegin(); it != ids.rend(); ++it) {
        if (skipped++ < offset) continue;
        if (page.messages.size() == limit) { page.hasMore = true; break; }
        const auto raw = session.message(it->first, true);
        if ((bytes += raw.size()) > MaxMessage) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "POP page exceeds the download size limit."));
        Message message; message.line_policy(mailio::codec::line_len_policy_t::NONE); message.parse(raw.toStdString());
        auto item = summary(message, folder, page.uidValidity, it->first); item.uid = it->second;
        page.messages.append(item); ++page.nextOffset;
    }
    return page;
}
Content popContent(const Account &a, const QString &folder, const QString &validity, const QString &uid) {
    popFolder(folder);
    if (validity != QLatin1String(PopValidity)) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Folder identity changed. Refresh the message list."));
    Pop3Session session(a);
    const auto ids = session.identities();
    for (const auto &[number, identity] : ids) if (identity == uid) {
        const auto raw = session.message(number, false);
        Message message; message.line_policy(mailio::codec::line_len_policy_t::NONE); message.parse(raw.toStdString());
        return decodedContent(message, folder, validity, uid);
    }
    throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Message no longer exists."));
}
void requireImap(const Account &a) {
    if (a.incomingProtocol != "imap") throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "This operation is not supported by POP."));
}

void addIds(const QString &field, const std::function<void(const std::string &)> &add)
{
    singleLine(field);
    static const QRegularExpression ids(QStringLiteral("<?([^<>\\s]+@[^<>\\s]+)>?"));
    auto matches = ids.globalMatch(field);
    int count = 0;
    while (matches.hasNext()) {
        if (++count > 100) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Reply references exceed safety limits."));
        add(utf8(matches.next().captured(1)));
    }
    if (!field.isEmpty() && !count) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Invalid reply reference."));
}
Message compose(const Account &a, const Draft &d)
{
    singleLine(a.address); singleLine(a.name); singleLine(d.subject);
    if (d.subject.size() > 16384 || d.body.toUtf8().size() + d.html.toUtf8().size() > MaxDecoded || d.attachments.size() > 100)
        throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Draft exceeds safety limits."));
    Message m;
    m.line_policy(mailio::codec::line_len_policy_t::RECOMMENDED);
    const auto sender = recipients(a.address);
    if (sender.size() != 1) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Invalid sender address."));
    m.from(mailio::mail_address(mailio::string_t(utf8(a.name), "UTF-8", mailio::codec::codec_t::BASE64), sender.front().address));
    const auto to = recipients(d.to), cc = recipients(d.cc), bcc = recipients(d.bcc);
    if (to.size() + cc.size() + bcc.size() == 0 || to.size() + cc.size() + bcc.size() > 100)
        throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "At least one recipient is required (maximum 100)."));
    for (const auto &r : to) m.add_recipient(r);
    for (const auto &r : cc) m.add_cc_recipient(r);
    for (const auto &r : bcc) m.add_bcc_recipient(r);
    m.subject(utf8(d.subject), mailio::codec::codec_t::BASE64);
    m.message_id(utf8(QUuid::createUuid().toString(QUuid::WithoutBraces) + QStringLiteral("@nkmail.invalid")));
    m.date_time(boost::local_time::local_date_time(boost::posix_time::second_clock::universal_time(), boost::local_time::time_zone_ptr()));
    addIds(d.inReplyTo, [&](const std::string &id) { m.add_in_reply_to(id); });
    addIds(d.references, [&](const std::string &id) { m.add_references(id); });
    Mime body;
    body.content_type(Mime::media_type_t::TEXT, "plain", "UTF-8");
    body.content_transfer_encoding(Mime::content_transfer_encoding_t::BASE_64);
    body.content(utf8(d.body));
    Mime htmlPart;
    if (!d.html.isEmpty()) {
        htmlPart.content_type(Mime::media_type_t::TEXT, "html", "UTF-8");
        htmlPart.content_transfer_encoding(Mime::content_transfer_encoding_t::BASE_64);
        htmlPart.content(utf8(d.html));
    }
    if (d.html.isEmpty()) {
        if (d.attachments.empty()) {
            m.content_type(Mime::media_type_t::TEXT, "plain", "UTF-8");
            m.content_transfer_encoding(Mime::content_transfer_encoding_t::BASE_64);
            m.content(utf8(d.body));
        } else {
            m.content_type(Mime::media_type_t::MULTIPART, "mixed");
            m.content_type().boundary(m.content_type().make_boundary());
            m.add_part(body);
        }
    } else if (d.attachments.empty()) {
        m.content_type(Mime::media_type_t::MULTIPART, "alternative");
        m.content_type().boundary(m.content_type().make_boundary());
        m.add_part(body);
        m.add_part(htmlPart);
    } else {
        Mime alternative;
        alternative.content_type(Mime::media_type_t::MULTIPART, "alternative");
        alternative.content_type().boundary(alternative.content_type().make_boundary());
        alternative.add_part(body);
        alternative.add_part(htmlPart);
        m.content_type(Mime::media_type_t::MULTIPART, "mixed");
        m.content_type().boundary(m.content_type().make_boundary());
        m.add_part(alternative);
    }
    if (!d.attachments.empty()) {
        qint64 total = d.body.toUtf8().size() + d.html.toUtf8().size();
        for (const auto &a : d.attachments) {
            QByteArray bytes = a.bytes;
            if (bytes.isEmpty() && !a.path.isEmpty()) {
                QFile file(a.path);
                if (!QFileInfo(a.path).isFile() || !file.open(QIODevice::ReadOnly) || file.size() > MaxAttachment)
                    throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Cannot read attachment or attachment is too large."));
                bytes = file.read(MaxAttachment + 1);
                if (file.error() != QFileDevice::NoError) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Cannot read attachment."));
            }
            total += bytes.size();
            if (bytes.size() > MaxAttachment || total > MaxDecoded) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Attachments exceed safety limits."));
            Mime part;
            part.content_type(attachmentType(a.mimeType));
            part.content_disposition(Mime::content_disposition_t::ATTACHMENT);
            part.name(mailio::string_t(utf8(safeName(a.name.isEmpty() ? QFileInfo(a.path).fileName() : a.name)), "UTF-8", mailio::codec::codec_t::BASE64));
            part.content_transfer_encoding(Mime::content_transfer_encoding_t::BASE_64);
            part.content(std::string(bytes.constData(), size_t(bytes.size())));
            m.add_part(part);
        }
    }
    std::string wire;
    m.format(wire, {true, false}); // Never serialize Bcc into DATA.
    if (qint64(wire.size()) > MaxMessage) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Encoded message exceeds safety limits."));
    return m;
}
} // namespace

InboxStats MailioBackend::inboxStats(const Account &a)
{
    try {
        accountValid(a, false);
        if (a.incomingProtocol == "pop3") {
            Pop3Session session(a); const auto ids = session.identities();
            return {QLatin1String(PopValidity), int(ids.size()), -1, {}};
        }
        Imap imap(utf8(a.imapHost), a.imapPort, Timeout); login(imap, a);
        // Read-only SELECT plus one STATUS: no message bodies or headers are fetched.
        imap.select(std::string("INBOX"), true);
        const auto stat = imap.statistics(std::string("INBOX"),
            Imap::mailbox_stat_t::DEFAULT | Imap::mailbox_stat_t::UNSEEN
            | Imap::mailbox_stat_t::UID_VALIDITY | Imap::mailbox_stat_t::UID_NEXT);
        InboxStats result;
        result.uidValidity = stat.uid_validity ? QString::number(stat.uid_validity) : QString{};
        result.messages = int(std::min<unsigned long>(stat.messages_no, std::numeric_limits<int>::max()));
        result.unseen = int(std::min<unsigned long>(stat.messages_unseen, std::numeric_limits<int>::max()));
        result.maxUid = QString::number(stat.uid_next > 0 ? stat.uid_next - 1 : 0);
        return result;
    } catch (const BackendError &) { throw; }
      catch (...) { throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Unable to read inbox statistics. Check account, connection and trusted TLS certificate.")); }
}
QList<Folder> MailioBackend::folders(const Account &a)
{
    try {
        accountValid(a, false);
        if (a.incomingProtocol == "pop3") {
            Pop3Session session(a); const auto ids = session.identities();
            return {{"INBOX", "Inbox", int(ids.size()), "inbox"}, {"Sent", "Sent", 0, "sent"}};
        }
        Imap imap(utf8(a.imapHost), a.imapPort, Timeout); login(imap, a);
        const auto tree = imap.list_folders(std::string());
        const auto delimiter = unicode(imap.folder_delimiter());
        QList<Folder> result;
        int nodes = 0;
        std::function<void(const Imap::mailbox_folder_t &, const QString &, int)> visit;
        visit = [&](const auto &node, const QString &prefix, int depth) {
            if (depth > 24) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Folder hierarchy exceeds safety limits."));
            for (const auto &[name, child] : node.folders) {
                if (++nodes > 1000) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Folder list exceeds safety limits."));
                const auto id = prefix.isEmpty() ? unicode(name) : prefix + delimiter + unicode(name);
                if (child.selectable) {
                    const auto stat = imap.statistics(utf8(id));
                    QString role;
                    if (id.compare("INBOX", Qt::CaseInsensitive) == 0) role = "inbox";
                    for (const auto &attribute : child.attributes) {
                        const auto flag = unicode(attribute).toLower();
                        for (const auto &name : {"sent", "drafts", "archive", "trash", "junk", "all"})
                            if (flag == QStringLiteral("\\") + QLatin1String(name)) role = QLatin1String(name);
                    }
                    result << Folder{id, folderTitle(id), int(std::min<unsigned long>(stat.messages_no, std::numeric_limits<int>::max())), role};
                }
                visit(child, id, depth + 1);
            }
        };
        visit(tree, {}, 0);
        return result;
    } catch (const BackendError &) { throw; }
      catch (const std::exception &e) { throw connectionFailure(a, MailStage::Folders, e); }
      catch (...) { throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Unable to list folders. Check account, connection and trusted TLS certificate.")); }
}
Page MailioBackend::page(const Account &a, const QString &folder, int offset, int limit, bool reuseConnection)
{
    bool retryReusedConnection = false;
    try {
        accountValid(a, false); folderValid(folder);
        if (offset < 0 || limit < 1 || limit > 100) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Invalid page bounds."));
        if (a.incomingProtocol == "pop3") return popPage(a, folder, offset, limit);
        bool reused = false;
        auto &imap = readSession(a, reuseConnection, reused);
        retryReusedConnection = reused && reuseConnection;
        const auto stat = imap.select(utf8(folder), true);
        if (!stat.uid_validity) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Server did not provide UIDVALIDITY."));
        Page p; p.folder = folder; p.uidValidity = QString::number(stat.uid_validity); p.nextOffset = offset;
        if (static_cast<unsigned long>(offset) >= stat.messages_no) { finishReadSession(reuseConnection); return p; }
        const auto end = stat.messages_no - static_cast<unsigned long>(offset);
        const auto begin = end >= static_cast<unsigned long>(limit) ? end - limit + 1 : 1;
        std::list<unsigned long> uids;
        // Search only this bounded sequence window, then fetch by stable UID.
        imap.search({Imap::search_condition_t(Imap::search_condition_t::SID_LIST,
                     std::list<Imap::messages_range_t>{{begin, end}})}, uids, true);
        if (uids.size() > static_cast<size_t>(limit)) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Server returned an invalid page."));
        imap.literal_limit(256 * 1024);
        std::list<Imap::messages_range_t> ranges;
        for (const auto uid : uids) ranges.emplace_back(uid, uid);
        // The normal path still uses a single bounded UID request.
        const auto messages = imap.fetchHeaders(ranges, options(true));
        for (auto it = uids.rbegin(); it != uids.rend(); ++it) {
            const auto found = messages.find(*it);
            if (found == messages.end()) continue;
            auto item = summary(found->second, folder, p.uidValidity, *it);
            if (found->second.from().addresses.empty())
                item.subject = QCoreApplication::translate("MailErrors", "Message headers could not be decoded");
            p.messages << item;
        }
        p.nextOffset = offset + int(end - begin + 1); p.hasMore = begin > 1;
        finishReadSession(reuseConnection);
        return p;
    } catch (const mailio::dialog_error &e) {
        resetReadConnection();
        if (retryReusedConnection) return page(a, folder, offset, limit, true);
        throw connectionFailure(a, MailStage::Headers, e);
    } catch (const BackendError &) { resetReadConnection(); throw; }
      catch (const std::exception &e) { resetReadConnection(); throw connectionFailure(a, MailStage::Headers, e); }
      catch (...) { resetReadConnection(); throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Unable to read message headers. Check account, connection and trusted TLS certificate.")); }
}
QList<QVariantMap> MailioBackend::search(const Account &a, const QString &folder, const QString &validity,
                                        const QString &query, int limit)
{
    requireImap(a);
    try {
        accountValid(a, false); folderValid(folder);
        if (query.isEmpty() || query.size() > 4096) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Invalid search query."));
        if (limit < 1 || limit > 200) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Invalid search bounds."));
        const auto expected = identity(validity);
        Imap imap(utf8(a.imapHost), a.imapPort, Timeout); login(imap, a);
        const auto stat = imap.select(utf8(folder), true);
        if (stat.uid_validity != expected) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Folder identity changed. Refresh the message list."));
        // A condition list is AND-combined and there is no OR combinator, so
        // search each field separately and union the UIDs.
        std::set<unsigned long> uidSet;
        int failures = 0;
        for (const auto key : {Imap::search_condition_t::SUBJECT,
                               Imap::search_condition_t::BODY,
                               Imap::search_condition_t::FROM}) {
            try {
                std::list<unsigned long> hits;
                imap.search({Imap::search_condition_t(key, utf8(query))}, hits, true);
                uidSet.insert(hits.begin(), hits.end());
            } catch (...) { ++failures; }
        }
        if (failures == 3) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Unable to search messages on the mail server."));
        std::list<unsigned long> uids(uidSet.begin(), uidSet.end());
        // UIDs ascend with arrival order, so walk backwards for the newest hits.
        QList<QVariantMap> result;
        int count = 0;
        imap.literal_limit(256 * 1024);
        for (auto it = uids.rbegin(); it != uids.rend() && count < limit; ++it, ++count) {
            const auto messages = imap.fetch({{*it, *it}}, options(true), mailio::codec::line_len_policy_t::NONE);
            const auto found = messages.find(*it);
            if (found != messages.end()) result << summaryMap(summary(found->second, folder, validity, *it));
        }
        return result;
    } catch (const BackendError &) { throw; }
      catch (...) { throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Unable to search messages. Check account, connection and trusted TLS certificate.")); }
}
void MailioBackend::resetReadConnection()
{
    workerOnly();
    readConnection.imap.reset();
    readConnection.identity.clear();
    readConnection.idle.invalidate();
}

Content MailioBackend::content(const Account &a, const QString &folder, const QString &validity, const QString &uid, bool reuseConnection)
{
    bool retryReusedConnection = false;
    try {
        accountValid(a, false); folderValid(folder);
        if (a.incomingProtocol == "pop3") return popContent(a, folder, validity, uid);
        const auto expected = identity(validity), id = identity(uid);
        bool reused = false;
        auto &imap = readSession(a, reuseConnection, reused);
        retryReusedConnection = reused && reuseConnection;
        const auto stat = imap.select(utf8(folder), true);
        if (stat.uid_validity != expected) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Folder identity changed. Refresh the message list."));
        imap.literal_limit(MaxMessage);
        const auto messages = imap.fetch({{id, id}}, options(false), mailio::codec::line_len_policy_t::NONE);
        const auto found = messages.find(id);
        if (found == messages.end()) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Message no longer exists."));
        const auto &m = found->second;
        Content c = decodedContent(m, folder, validity, uid);
        finishReadSession(reuseConnection);
        return c;
    } catch (const mailio::dialog_error &) {
        resetReadConnection();
        if (retryReusedConnection) {
            return content(a, folder, validity, uid, true);
        }
        throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Unable to read message. Check account, connection and trusted TLS certificate."));
    } catch (const BackendError &) { resetReadConnection(); throw; }
      catch (...) { resetReadConnection(); throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Unable to read message. Check account, connection and trusted TLS certificate.")); }
}
void MailioBackend::verifySmtp(const Account &a)
{
    accountValid(a, true);
    try {
        mailio::smtp smtp(utf8(a.smtpHost), a.smtpPort, Timeout);
        smtp.ssl_options(tlsOptions(a)); smtp.start_tls(a.smtpStartTls);
        smtp.source_hostname("nkmail.invalid");
        smtpLogin(smtp, a);
    } catch (const BackendError &) { throw; }
      catch (const std::exception &e) { throw connectionFailure(a, MailStage::Smtp, e); }
}
SendResult MailioBackend::send(const Account &a, const Draft &d, QByteArray *raw)
{
    bool submitting = false;
    try {
        accountValid(a, true);
        const auto m = compose(a, d);
        // Format once and reuse the exact bytes for both submission and the Sent
        // copy, so the Date and Message-ID match what the recipient receives.
        std::string str;
        m.format(str, {true, false});
        if (raw) *raw = QByteArray::fromStdString(str);
        mailio::smtp smtp(utf8(a.smtpHost), a.smtpPort, Timeout);
        smtp.ssl_options(tlsOptions(a)); smtp.start_tls(a.smtpStartTls);
        smtp.source_hostname("nkmail.invalid");
        smtpLogin(smtp, a);
        submitting = true;
        smtp.submit(m);
        return {SendResult::Accepted, QCoreApplication::translate("MailErrors", "SMTP server accepted the message; delivery is not confirmed.")};
    } catch (const BackendError &e) {
        return {SendResult::Rejected, QString::fromLatin1(e.what())};
    } catch (const mailio::smtp_error &e) {
        // Only known, explicit SMTP negative responses prove rejection. Parser or
        // transport failures after submission are ambiguous, never auto-retried.
        if (submitting && !e.is_rejection())
            return {SendResult::Unknown, QCoreApplication::translate("MailErrors", "Submission outcome is unknown. Check Sent mail before retrying manually.")};
        return {SendResult::Rejected, QCoreApplication::translate("MailErrors", "SMTP server rejected the operation. The draft has been preserved.")};
    } catch (...) {
        return submitting
            ? SendResult{SendResult::Unknown, QCoreApplication::translate("MailErrors", "Submission outcome is unknown. Check Sent mail before retrying manually.")}
            : SendResult{SendResult::Rejected, QCoreApplication::translate("MailErrors", "Message was not submitted. Check account, connection and trusted TLS certificate.")};
    }
}
QString MailioBackend::sentFolder(const Account &a)
{
    requireImap(a);
    try {
        accountValid(a, false);
        Imap imap(utf8(a.imapHost), a.imapPort, Timeout); login(imap, a);
        const auto tree = imap.list_folders(std::string());
        const auto delimiter = unicode(imap.folder_delimiter());
        QStringList ids, lasts;
        QString specialSent;
        int nodes = 0;
        std::function<void(const Imap::mailbox_folder_t &, const QString &, int)> visit;
        visit = [&](const auto &node, const QString &prefix, int depth) {
            if (depth > 24 || nodes > 1000) return;
            for (const auto &[name, child] : node.folders) {
                if (++nodes > 1000) return;
                const auto id = prefix.isEmpty() ? unicode(name) : prefix + delimiter + unicode(name);
                if (child.selectable) {
                    if (specialSent.isEmpty()) {
                        for (const auto &attribute : child.attributes)
                            if (QString::fromStdString(attribute).compare(QStringLiteral("\\Sent"), Qt::CaseInsensitive) == 0)
                                specialSent = id;
                    }
                    ids << id;
                    lasts << (delimiter.isEmpty() ? id : id.section(delimiter, -1));
                }
                visit(child, id, depth + 1);
            }
        };
        visit(tree, {}, 0);
        if (!specialSent.isEmpty()) return specialSent;
        static const QStringList candidates{
            QStringLiteral("sent"), QStringLiteral("sent items"), QStringLiteral("sent messages"),
            QStringLiteral("sent mail"), QStringLiteral("sent-mail"),
            QStringLiteral("已发送"), QStringLiteral("已发送邮件"),
            QStringLiteral("寄件備份"), QStringLiteral("寄件备份")};
        for (const auto &candidate : candidates)
            for (int i = 0; i < lasts.size(); ++i)
                if (lasts[i].compare(candidate, Qt::CaseInsensitive) == 0) return ids[i];
        for (int i = 0; i < lasts.size(); ++i)
            if (lasts[i] == QStringLiteral("Sent")) return ids[i];
        return {};
    } catch (...) { return {}; }
}
void MailioBackend::appendSent(const Account &a, const QString &folder, const QByteArray &raw)
{
    requireImap(a);
    try {
        accountValid(a, false); folderValid(folder);
        Imap imap(utf8(a.imapHost), a.imapPort, Timeout); login(imap, a);
        imap.append(utf8(folder), std::string(raw.constData(), size_t(raw.size())), {"\\Seen"});
    } catch (const BackendError &) { throw; }
      catch (...) { throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Unable to save a copy to the Sent folder. Check account, connection and trusted TLS certificate.")); }
}
void MailioBackend::removeOrMove(const Account &a, const QString &folder,
                               const QString &validity, const QStringList &uids,
                               const QString &destination)
{
    requireImap(a);
    if (uids.isEmpty()) return;
    bool writeStarted = false;
    try {
        accountValid(a, false); folderValid(folder);
        if (!destination.isEmpty()) {
            folderValid(destination);
            if (destination == folder) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Choose a different destination folder."));
        }
        const auto expected = identity(validity);
        const auto set = uidSet(uids);
        Imap imap(utf8(a.imapHost), a.imapPort, Timeout); login(imap, a);
        const auto stat = imap.select(utf8(folder), false);
        if (stat.uid_validity != expected) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Folder identity changed. Refresh the message list."));
        if (!imap.capabilities().count("UIDPLUS"))
            throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Safe deletion/move requires UIDPLUS. No messages were changed."));
        writeStarted = true;
        if (!destination.isEmpty()) imap.copy(set, utf8(destination));
        imap.store_flags(set, flagList({QStringLiteral("\\Deleted")}), true);
        imap.expunge(set);
    } catch (const BackendError &) { throw; }
      catch (...) {
        if (writeStarted) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Operation may be partially complete. Refresh both folders before retrying; no automatic retry was made."));
        throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Unable to prepare mailbox operation. No messages were changed."));
      }
}
void MailioBackend::storeFlags(const Account &a, const QString &folder, const QString &validity,
                               const QString &uid, const QStringList &flags, bool add)
{
    requireImap(a);
    try {
        accountValid(a, false); folderValid(folder);
        const auto expected = identity(validity), id = identity(uid);
        const auto wire = flagList(flags);
        Imap imap(utf8(a.imapHost), a.imapPort, Timeout); login(imap, a);
        const auto stat = imap.select(utf8(folder), false);
        if (stat.uid_validity != expected) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Folder identity changed. Refresh the message list."));
        imap.store_flags(id, wire, add, true);
    } catch (const BackendError &) { throw; }
      catch (...) { throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Unable to update message flags. Check account, connection and trusted TLS certificate.")); }
}
void MailioBackend::copyTo(const Account &a, const QString &folder, const QString &validity,
                           const QString &uid, const QString &destination)
{
    requireImap(a);
    try {
        accountValid(a, false); folderValid(folder); folderValid(destination);
        const auto expected = identity(validity), id = identity(uid);
        Imap imap(utf8(a.imapHost), a.imapPort, Timeout); login(imap, a);
        const auto stat = imap.select(utf8(folder), false);
        if (stat.uid_validity != expected) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Folder identity changed. Refresh the message list."));
        imap.copy(id, utf8(destination), true);
    } catch (const BackendError &) { throw; }
      catch (...) { throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Unable to copy message. Check account, connection and trusted TLS certificate.")); }
}
void MailioBackend::expunge(const Account &a, const QString &folder, const QString &validity,
                            const QString &uid, bool *usedFullExpunge)
{
    requireImap(a);
    if (usedFullExpunge) *usedFullExpunge = false;
    try {
        accountValid(a, false); folderValid(folder);
        const auto expected = identity(validity);
        Imap imap(utf8(a.imapHost), a.imapPort, Timeout); login(imap, a);
        const auto stat = imap.select(utf8(folder), false);
        if (stat.uid_validity != expected) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Folder identity changed. Refresh the message list."));
        if (!uid.isEmpty()) {
            const auto id = identity(uid);
            if (imap.capabilities().count("UIDPLUS")) {
                imap.expunge(id, true);
                return;
            }
            throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Safe deletion requires UIDPLUS; no mailbox-wide expunge was performed."));
        }
        throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Safe deletion requires explicit UIDs and UIDPLUS."));
    } catch (const BackendError &) { throw; }
      catch (...) { throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Unable to expunge deleted messages. Check account, connection and trusted TLS certificate.")); }
}
void MailioBackend::storeFlagsMany(const Account &a, const QString &folder, const QString &validity,
                                   const QStringList &uids, const QStringList &flags, bool add)
{
    requireImap(a);
    if (uids.isEmpty()) return;
    try {
        accountValid(a, false); folderValid(folder);
        const auto expected = identity(validity);
        const auto wire = flagList(flags);
        const auto set = uidSet(uids);
        Imap imap(utf8(a.imapHost), a.imapPort, Timeout); login(imap, a);
        const auto stat = imap.select(utf8(folder), false);
        if (stat.uid_validity != expected) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Folder identity changed. Refresh the message list."));
        imap.store_flags(set, wire, add);
    } catch (const BackendError &) { throw; }
      catch (...) { throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Unable to update message flags. Check account, connection and trusted TLS certificate.")); }
}
void MailioBackend::copyMany(const Account &a, const QString &folder, const QString &validity,
                             const QStringList &uids, const QString &destination)
{
    requireImap(a);
    if (uids.isEmpty()) return;
    try {
        accountValid(a, false); folderValid(folder); folderValid(destination);
        const auto expected = identity(validity);
        const auto set = uidSet(uids);
        Imap imap(utf8(a.imapHost), a.imapPort, Timeout); login(imap, a);
        const auto stat = imap.select(utf8(folder), false);
        if (stat.uid_validity != expected) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Folder identity changed. Refresh the message list."));
        imap.copy(set, utf8(destination));
    } catch (const BackendError &) { throw; }
      catch (...) { throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Unable to copy message. Check account, connection and trusted TLS certificate.")); }
}
void MailioBackend::expungeMany(const Account &a, const QString &folder, const QString &validity,
                                const QStringList &uids, bool *usedFullExpunge)
{
    requireImap(a);
    if (usedFullExpunge) *usedFullExpunge = false;
    if (uids.isEmpty()) return;
    try {
        accountValid(a, false); folderValid(folder);
        const auto expected = identity(validity);
        const auto set = uidSet(uids);
        Imap imap(utf8(a.imapHost), a.imapPort, Timeout); login(imap, a);
        const auto stat = imap.select(utf8(folder), false);
        if (stat.uid_validity != expected) throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Folder identity changed. Refresh the message list."));
        if (imap.capabilities().count("UIDPLUS")) {
            imap.expunge(set);
            return;
        }
        throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Safe deletion requires UIDPLUS; no mailbox-wide expunge was performed."));
        throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Safe deletion requires explicit UIDs and UIDPLUS."));
    } catch (const BackendError &) { throw; }
      catch (...) { throw BackendError(QT_TRANSLATE_NOOP("MailErrors", "Unable to expunge deleted messages. Check account, connection and trusted TLS certificate.")); }
}
} // namespace nkmail
