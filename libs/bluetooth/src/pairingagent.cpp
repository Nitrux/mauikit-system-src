// SPDX-License-Identifier: BSD-3-Clause
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusReply>
#include <memory>

#include <BluezQt/Agent>
#include <BluezQt/Device>
#include <BluezQt/InitManagerJob>
#include <BluezQt/Manager>
#include <BluezQt/PendingCall>
#include <BluezQt/Request>
#include <KLocalizedString>
#include <QDBusObjectPath>
#include <QDebug>
#include <QPointer>
#include <QTimer>
#include <QUuid>
#include <utility>

class BluetoothAgent final : public BluezQt::Agent
{
    Q_OBJECT

public:
    explicit BluetoothAgent(BluezQt::Manager &manager)
        : m_manager(manager)
    {
        auto bus = QDBusConnection::sessionBus();
        bus.connect(service, path, service, QStringLiteral("ActionInvoked"), this, SLOT(actionInvoked(uint,QString)));
        bus.connect(service, path, service, QStringLiteral("NotificationClosed"), this, SLOT(notificationClosed(uint,uint)));
        m_pairingTimeout.setSingleShot(true);
        connect(&m_pairingTimeout, &QTimer::timeout, this, [this] { m_approvedDevice.clear(); });
        connect(&manager, &BluezQt::Manager::deviceRemoved, this, [this](BluezQt::DevicePtr device) {
            if (device == m_approvedDevice)
                m_approvedDevice.clear();
        });
        connect(&manager, &BluezQt::Manager::deviceChanged, this, [this](BluezQt::DevicePtr device) {
            if (device && device == m_approvedDevice && device->isPaired()) {
                m_approvedDevice.clear();
                m_pairingTimeout.stop();
                m_trustingDevice = device;
                m_trustCall = device->setTrusted(true);
                connect(m_trustCall.data(), &BluezQt::PendingCall::finished, this, [this](BluezQt::PendingCall *call) {
                    if (call == m_trustCall) {
                        m_trustingDevice.clear();
                        m_trustCall = nullptr;
                    }
                });
            }
        });
        auto *registration = m_manager.registerAgent(this);
        connect(registration, &BluezQt::PendingCall::finished, this, [this](BluezQt::PendingCall *call) {
            if (call->error()) {
                qWarning() << "Bluetooth agent registration failed" << call->errorText();
                return;
            }
            auto *selection = m_manager.requestDefaultAgent(this);
            connect(selection, &BluezQt::PendingCall::finished, this, [](BluezQt::PendingCall *result) {
                if (result->error())
                    qWarning() << "Bluetooth default agent request failed" << result->errorText();
            });
        });
    }

    ~BluetoothAgent() override { cancel(); }

    QDBusObjectPath objectPath() const override
    {
        return QDBusObjectPath(QStringLiteral("/org/mauikit/system/bluetooth/pairingagent"));
    }

    void requestConfirmation(BluezQt::DevicePtr device, const QString &code, const BluezQt::Request<> &request) override
    {
        prompt(i18n("Pair with %1? Confirm that both devices show %2.", device->address(), code), request, device->ubi());
    }

    void requestAuthorization(BluezQt::DevicePtr device, const BluezQt::Request<> &request) override
    {
        prompt(i18n("Allow %1 to pair with this computer?", device->address()), request, device->ubi());
    }

    void authorizeService(BluezQt::DevicePtr device, const QString &uuid, const BluezQt::Request<> &request) override
    {
        if (device->isTrusted()) {
            request.accept();
        } else if (device == m_trustingDevice && m_trustCall) {
            m_serviceReply = connect(m_trustCall.data(), &BluezQt::PendingCall::finished, this, [this, device, uuid, request](BluezQt::PendingCall *call) {
                if (call->error())
                    authorizeService(device, uuid, request);
                else
                    request.accept();
            });
        } else
            prompt(i18n("Allow %1 to use Bluetooth service %2?", device->address(), uuid), request);
    }

    void cancel() override
    {
        disconnect(m_serviceReply);
        m_approvedDevice.clear();
        closePrompt();
    }

    void release() override { cancel(); }

private:
    void closePrompt()
    {
        if (!m_pairingPath.isEmpty())
            reportPairing(std::exchange(m_pairingPath, QString()), false);
        if (m_id)
            QDBusConnection::sessionBus().send(message(QStringLiteral("CloseNotification")) << std::exchange(m_id, 0u));
    }

private Q_SLOTS:
    void actionInvoked(uint id, const QString &key)
    {
        if (m_id && id == m_id)
            respond(key == m_allowKey);
    }

    void notificationClosed(uint id, uint)
    {
        if (m_id && id == m_id)
            respond(false);
    }

private:
    const QString service = QStringLiteral("org.freedesktop.Notifications");
    const QString path = QStringLiteral("/org/freedesktop/Notifications");

    QDBusMessage message(const QString &method) const
    {
        return QDBusMessage::createMethodCall(service, path, service, method);
    }

    void reportPairing(const QString &devicePath, bool active)
    {
        auto signal = QDBusMessage::createSignal(objectPath().path(), QStringLiteral("org.mauikit.system.bluetooth.PairingAgent"),
                                                 QStringLiteral("PairingChanged"));
        QDBusConnection::sessionBus().send(signal << devicePath << active);
    }

    void prompt(const QString &text, const BluezQt::Request<> &request, const QString &devicePath = {})
    {
        if (m_id) {
            request.reject();
            return;
        }
        if (m_approvedDevice && m_approvedDevice->ubi() == devicePath)
            m_approvedDevice.clear();
        m_request = request;
        m_allowKey = QUuid::createUuid().toString(QUuid::WithoutBraces);
        auto call = message(QStringLiteral("Notify"));
        call << i18n("Bluetooth") << 0u << QStringLiteral("bluetooth") << i18n("Bluetooth") << text
             << QStringList{QStringLiteral("deny"), i18n("Deny"), m_allowKey, i18n("Allow")}
             << QVariantMap{{QStringLiteral("urgency"), QVariant::fromValue(uchar(2))}} << 0;
        const QDBusReply<uint> reply = QDBusConnection::sessionBus().call(call, QDBus::Block, 3000);
        if (!reply.isValid() || !reply.value()) {
            request.reject();
            return;
        }
        m_id = reply.value();
        m_pairingPath = devicePath;
        if (!m_pairingPath.isEmpty())
            reportPairing(m_pairingPath, true);
        QTimer::singleShot(55000, this, [this, key = m_allowKey] {
            if (m_id && m_allowKey == key)
                respond(false);
        });
    }

    void respond(bool allowed)
    {
        // After approval, BlueZ reports completion through the device's paired state.
        if (allowed && !m_pairingPath.isEmpty()) {
            m_approvedDevice = m_manager.deviceForUbi(m_pairingPath);
            if (m_approvedDevice && m_approvedDevice->isPaired())
                m_approvedDevice.clear();
            m_pairingTimeout.start(120000);
            m_pairingPath.clear();
        }
        closePrompt();
        if (allowed)
            m_request.accept();
        else
            m_request.reject();
    }

    BluezQt::Manager &m_manager;
    BluezQt::Request<> m_request;
    QMetaObject::Connection m_serviceReply;
    QTimer m_pairingTimeout;
    BluezQt::DevicePtr m_approvedDevice;
    BluezQt::DevicePtr m_trustingDevice;
    QPointer<BluezQt::PendingCall> m_trustCall;
    QString m_pairingPath;
    QString m_allowKey;
    uint m_id = 0;
};

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    KLocalizedString::setApplicationDomain("mauikitsystem-bluetooth");

    auto bus = QDBusConnection::sessionBus();
    if (!bus.registerService(QStringLiteral("org.mauikit.system.bluetooth.PairingAgent"))) {
        qWarning() << "Could not acquire the Bluetooth pairing agent service" << bus.lastError();
        return 1;
    }

    BluezQt::Manager manager;
    std::unique_ptr<BluetoothAgent> agent;
    QObject::connect(&manager, &BluezQt::Manager::operationalChanged, &manager, [&](bool operational) {
        if (operational)
            agent = std::make_unique<BluetoothAgent>(manager);
        else
            agent.reset();
    });
    manager.init()->start();
    return app.exec();
}

#include "pairingagent.moc"
