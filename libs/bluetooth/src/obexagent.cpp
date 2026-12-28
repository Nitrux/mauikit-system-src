/*
    SPDX-FileCopyrightText: 2026 Nitrux Latinoamericana S.C.

    SPDX-License-Identifier: LGPL-2.1-only OR LGPL-3.0-only OR LicenseRef-KDE-Accepted-LGPL
*/

#include "obexagent.h"

#include <BluezQt/InitObexManagerJob>
#include <BluezQt/ObexAgent>
#include <BluezQt/ObexManager>
#include <BluezQt/ObexSession>
#include <BluezQt/ObexTransfer>
#include <BluezQt/PendingCall>
#include <BluezQt/Request>

#include <KLocalizedString>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusReply>
#include <QDBusConnectionInterface>
#include <QDBusObjectPath>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QLocale>
#include <QLoggingCategory>
#include <QPointer>
#include <QStandardPaths>
#include <QUuid>
#include <functional>
#include <utility>

#ifdef Q_OS_LINUX
#include <signal.h>
#include <sys/prctl.h>
#include <unistd.h>
#endif

Q_LOGGING_CATEGORY(MAUI_OBEX_AGENT, "org.mauikit.system.bluetooth.obexagent")

namespace
{
constexpr auto AGENT_PATH = "/org/mauikit/system/bluetooth/obexagent";
constexpr auto OBEX_SERVICE = "org.bluez.obex";
constexpr auto OBEXD_FALLBACK_BIN = "obexd";
constexpr auto OBEXD_PRIMARY_BIN = "/usr/libexec/bluetooth/obexd";
constexpr auto REGISTER_RETRY_INTERVAL_MS = 1500;
}

class ObexReceiveAgent final : public BluezQt::ObexAgent
{
    Q_OBJECT

public:
    explicit ObexReceiveAgent(::ObexAgent *controller)
        : BluezQt::ObexAgent(controller)
        , m_controller(controller)
    {
        auto bus = QDBusConnection::sessionBus();
        bus.connect(service, path, service, QStringLiteral("ActionInvoked"), this, SLOT(actionInvoked(uint,QString)));
        bus.connect(service, path, service, QStringLiteral("NotificationClosed"), this, SLOT(notificationClosed(uint,uint)));
    }

    QDBusObjectPath objectPath() const override
    {
        return QDBusObjectPath(QString::fromLatin1(AGENT_PATH));
    }

    void authorizePush(BluezQt::ObexTransferPtr transfer, BluezQt::ObexSessionPtr session, const BluezQt::Request<QString> &request) override
    {
        if (!m_controller || !transfer || m_id) {
            request.reject();
            return;
        }

        QString name = QFileInfo(transfer->name()).fileName();
        if (name.isEmpty() || name == QStringLiteral(".") || name == QStringLiteral(".."))
            name = QStringLiteral("incoming-file");

        const QString sender = session && !session->destination().isEmpty() ? session->destination() : i18n("Unknown device");
        const QString size = transfer->size() ? QLocale().formattedDataSize(transfer->size()) : i18n("Unknown size");
        const QString key = QUuid::createUuid().toString(QUuid::WithoutBraces);
        auto call = notification(i18n("Incoming Bluetooth file"),
                                 i18n("Receive %1 (%2) from %3?", name.toHtmlEscaped(), size, sender.toHtmlEscaped()));
        call << QStringList{QStringLiteral("reject"), i18n("Reject"), key, i18n("Accept")}
             << QVariantMap{{QStringLiteral("urgency"), QVariant::fromValue(uchar(2))}} << 0;
        const QDBusReply<uint> reply = QDBusConnection::sessionBus().call(call, QDBus::Block, 3000);
        if (!reply.isValid() || !reply.value()) {
            qCWarning(MAUI_OBEX_AGENT) << "Cannot display Bluetooth transfer request:" << reply.error().message();
            request.reject();
            return;
        }

        m_id = reply.value();
        m_acceptKey = key;
        m_respond = [this, request, transfer, name](bool accepted) {
            if (!accepted || !m_controller) {
                request.reject();
                return;
            }

            const QString destination = m_controller->uniqueDestinationFor(name);
            auto *item = transfer.data();
            m_active.insert(item, transfer);
            connect(item, &BluezQt::ObexTransfer::statusChanged, this,
                    [this, item, destination](BluezQt::ObexTransfer::Status status) {
                if (status != BluezQt::ObexTransfer::Complete && status != BluezQt::ObexTransfer::Error)
                    return;
                if (m_active.remove(item))
                    reportResult(status == BluezQt::ObexTransfer::Complete, QFileInfo(destination).fileName());
            }, Qt::QueuedConnection);
            request.accept(destination);
        };
        QTimer::singleShot(55000, this, [this, key] {
            if (m_id && m_acceptKey == key)
                respond(false);
        });
    }

    void cancel() override
    {
        m_respond = {};
        closePrompt();
    }

    void release() override
    {
        cancel();
        if (m_controller)
            m_controller->handleAgentReleased();
    }

    void disconnected()
    {
        cancel();
        for (const auto &transfer : std::as_const(m_active))
            reportResult(false, QFileInfo(transfer->name()).fileName());
        m_active.clear();
    }

private Q_SLOTS:
    void actionInvoked(uint id, const QString &key)
    {
        if (m_id && m_id == id)
            respond(key == m_acceptKey);
    }

    void notificationClosed(uint id, uint)
    {
        if (m_id && m_id == id)
            respond(false);
    }

private:
    QDBusMessage notification(const QString &title, const QString &body) const
    {
        auto call = QDBusMessage::createMethodCall(service, path, service, QStringLiteral("Notify"));
        call << i18n("Bluetooth") << 0u << QStringLiteral("bluetooth") << title << body;
        return call;
    }

    void reportResult(bool success, const QString &name) const
    {
        auto call = notification(success ? i18n("Bluetooth file received") : i18n("Bluetooth transfer failed"), name.toHtmlEscaped());
        call << QStringList{} << QVariantMap{} << -1;
        QDBusConnection::sessionBus().send(call);
    }

    void closePrompt()
    {
        if (m_id) {
            auto call = QDBusMessage::createMethodCall(service, path, service, QStringLiteral("CloseNotification"));
            QDBusConnection::sessionBus().send(call << std::exchange(m_id, 0u));
        }
    }

    void respond(bool accepted)
    {
        closePrompt();
        auto reply = std::move(m_respond);
        reply(accepted);
    }

    const QString service = QStringLiteral("org.freedesktop.Notifications");
    const QString path = QStringLiteral("/org/freedesktop/Notifications");
    uint m_id = 0;
    QString m_acceptKey;
    std::function<void(bool)> m_respond;
    QHash<BluezQt::ObexTransfer *, BluezQt::ObexTransferPtr> m_active;
    QPointer<::ObexAgent> m_controller;
};

ObexAgent::ObexAgent(QObject *parent)
    : QObject(parent)
{
    m_retryTimer.setInterval(REGISTER_RETRY_INTERVAL_MS);
    m_retryTimer.setSingleShot(true);
    connect(&m_retryTimer, &QTimer::timeout, this, &ObexAgent::retryInitialization);

    connect(&m_obexdProcess, &QProcess::errorOccurred, this, &ObexAgent::handleObexdError);
    connect(&m_obexdProcess, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this, &ObexAgent::handleObexdFinished);
}

ObexAgent::~ObexAgent()
{
    // waitForFinished() can emit finished() and trigger another launch.
    m_obexdProcess.disconnect(this);
    if (m_startedObexd && m_obexdProcess.state() != QProcess::NotRunning) {
        m_obexdProcess.terminate();
        if (!m_obexdProcess.waitForFinished(3000)) {
            m_obexdProcess.kill();
            m_obexdProcess.waitForFinished(1000);
        }
    }
}

bool ObexAgent::initialize()
{
    if (!QDBusConnection::sessionBus().isConnected()) {
        qCWarning(MAUI_OBEX_AGENT) << "Session D-Bus is not available";
        return false;
    }

    retryInitialization();
    return true;
}

QString ObexAgent::uniqueDestinationFor(const QString &fileName) const
{
    const QDir downloadDir(obexRootPath());
    const QFileInfo fileInfo(fileName);
    const QString resolvedName = fileInfo.fileName().isEmpty() ? QStringLiteral("incoming-file") : fileInfo.fileName();
    const QString baseName = QFileInfo(resolvedName).completeBaseName().isEmpty() ? resolvedName : QFileInfo(resolvedName).completeBaseName();
    const QString suffix = QFileInfo(resolvedName).suffix();

    QString candidate = downloadDir.filePath(resolvedName);
    if (!QFileInfo::exists(candidate)) {
        return candidate;
    }

    for (int counter = 1; counter < 10000; ++counter) {
        const QString numberedName = suffix.isEmpty()
            ? QStringLiteral("%1-%2").arg(baseName).arg(counter)
            : QStringLiteral("%1-%2.%3").arg(baseName).arg(counter).arg(suffix);
        candidate = downloadDir.filePath(numberedName);
        if (!QFileInfo::exists(candidate)) {
            return candidate;
        }
    }

    return downloadDir.filePath(QStringLiteral("%1-%2").arg(resolvedName, QString::number(QDateTime::currentMSecsSinceEpoch())));
}

void ObexAgent::handleAgentReleased()
{
    m_agentRegistered = false;
    m_registerPending = nullptr;
    retryInitialization();
}

void ObexAgent::handleObexdError(QProcess::ProcessError error)
{
    qCWarning(MAUI_OBEX_AGENT) << "obexd process error:" << error << m_obexdProcess.errorString();
    m_startedObexd = false;
    retryInitialization();
}

void ObexAgent::handleObexdFinished(int exitCode, QProcess::ExitStatus exitStatus)
{
    qCWarning(MAUI_OBEX_AGENT) << "obexd exited" << exitCode << exitStatus;
    m_startedObexd = false;
    retryInitialization();
}

void ObexAgent::handleManagerInitResult(BluezQt::InitObexManagerJob *job)
{
    m_managerInitStarted = false;

    if (job->error() != 0) {
        qCWarning(MAUI_OBEX_AGENT) << "Failed to initialize BluezQt OBEX manager:" << job->errorText();
        if (!m_retryTimer.isActive()) {
            m_retryTimer.start();
        }
        return;
    }

    if (m_obexManager && m_obexManager->isOperational()) {
        registerAgent();
    } else if (!m_retryTimer.isActive()) {
        m_retryTimer.start();
    }
}

void ObexAgent::handleOperationalChanged(bool operational)
{
    if (operational) {
        registerAgent();
        return;
    }

    if (m_receiveAgent)
        m_receiveAgent->disconnected();
    m_agentRegistered = false;
    m_registerPending = nullptr;
    if (!m_retryTimer.isActive()) {
        m_retryTimer.start();
    }
}

void ObexAgent::handleRegisterAgentFinished(BluezQt::PendingCall *call)
{
    if (call != m_registerPending)
        return;
    m_registerPending = nullptr;

    if (!call) {
        if (!m_retryTimer.isActive()) {
            m_retryTimer.start();
        }
        return;
    }

    if (call->error() == BluezQt::PendingCall::NoError) {
        m_agentRegistered = true;
        qCInfo(MAUI_OBEX_AGENT) << "Registered OBEX receive agent";
        return;
    }

    // AlreadyExists means obexd has an agent, which may belong to another process.
    // BluezQt exports a new adaptor on each registration attempt.
    if (m_receiveAgent) {
        m_receiveAgent->deleteLater();
        m_receiveAgent = nullptr;
    }
    qCWarning(MAUI_OBEX_AGENT) << "Failed to register OBEX agent:" << call->errorText();
    if (!m_retryTimer.isActive()) {
        m_retryTimer.start();
    }
}

void ObexAgent::retryInitialization()
{
    if (m_agentRegistered || m_registerPending) {
        return;
    }

    if (!isObexServiceRegistered() && !ensureObexdRunning()) {
        if (!m_retryTimer.isActive()) {
            m_retryTimer.start();
        }
        return;
    }

    if (!m_obexManager) {
        initializeManager();
        return;
    }

    if (m_obexManager->isOperational()) {
        registerAgent();
        return;
    }

    if (!m_obexManager->isInitialized() && !m_managerInitStarted) {
        initializeManager();
        return;
    }

    if (!m_retryTimer.isActive()) {
        m_retryTimer.start();
    }
}

QString ObexAgent::obexRootPath()
{
    QString downloadDir = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    const QString homeDir = QDir::homePath();

    if (downloadDir.isEmpty() || QDir::cleanPath(downloadDir) == QDir::cleanPath(homeDir)) {
        downloadDir = homeDir + QStringLiteral("/Downloads");
    }

    QDir().mkpath(downloadDir);
    return QFileInfo(downloadDir).absoluteFilePath();
}

QString ObexAgent::obexdBinary()
{
    if (QFileInfo::exists(QString::fromLatin1(OBEXD_PRIMARY_BIN))) {
        return QString::fromLatin1(OBEXD_PRIMARY_BIN);
    }

    return QStandardPaths::findExecutable(QString::fromLatin1(OBEXD_FALLBACK_BIN));
}

bool ObexAgent::ensureObexdRunning()
{
    if (m_obexdProcess.state() != QProcess::NotRunning) {
        return true;
    }

    const QString binary = obexdBinary();
    if (binary.isEmpty()) {
        qCWarning(MAUI_OBEX_AGENT) << "Could not find obexd binary";
        return false;
    }

    const QString rootPath = obexRootPath();
    const QStringList arguments = {
        QStringLiteral("-n"),
        QStringLiteral("--symlinks"),
        QStringLiteral("--noplugin=pbap,mas,irmc"),
        QStringLiteral("--root=%1").arg(rootPath),
    };

    m_obexdProcess.setProgram(binary);
    m_obexdProcess.setArguments(arguments);
    m_obexdProcess.setProcessChannelMode(QProcess::ForwardedChannels);
#ifdef Q_OS_LINUX
    // Stop our daemon even when the agent exits without running its destructor.
    m_obexdProcess.setChildProcessModifier([parentPid = getpid()] {
        if (prctl(PR_SET_PDEATHSIG, SIGTERM) == -1 || getppid() != parentPid)
            _exit(1);
    });
#endif
    m_obexdProcess.start();

    if (!m_obexdProcess.waitForStarted(3000)) {
        qCWarning(MAUI_OBEX_AGENT) << "Failed to start obexd:" << m_obexdProcess.errorString();
        return false;
    }

    m_startedObexd = true;
    qCInfo(MAUI_OBEX_AGENT) << "Started obexd with root path" << rootPath;
    return true;
}

bool ObexAgent::isObexServiceRegistered() const
{
    auto *iface = QDBusConnection::sessionBus().interface();
    return iface && iface->isServiceRegistered(QString::fromLatin1(OBEX_SERVICE));
}

void ObexAgent::initializeManager()
{
    if (!m_obexManager) {
        m_obexManager = new BluezQt::ObexManager(this);
        connect(m_obexManager, &BluezQt::ObexManager::operationalChanged, this, &ObexAgent::handleOperationalChanged);
    }

    if (m_managerInitStarted) {
        return;
    }

    m_managerInitStarted = true;
    BluezQt::InitObexManagerJob *job = m_obexManager->init();
    connect(job, &BluezQt::InitObexManagerJob::result, this, &ObexAgent::handleManagerInitResult);
    job->start();
}

void ObexAgent::registerAgent()
{
    if (!m_obexManager || !m_obexManager->isOperational() || m_agentRegistered || m_registerPending) {
        return;
    }

    if (!m_receiveAgent) {
        m_receiveAgent = new ObexReceiveAgent(this);
    }

    m_registerPending = m_obexManager->registerAgent(m_receiveAgent);
    connect(m_registerPending, &BluezQt::PendingCall::finished, this, &ObexAgent::handleRegisterAgentFinished);
}

#include "obexagent.moc"
