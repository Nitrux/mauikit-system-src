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
        prompt(i18n("Pair with %1? Confirm that both devices show %2.", device->address(), code), request);
    }

    void requestAuthorization(BluezQt::DevicePtr device, const BluezQt::Request<> &request) override
    {
        prompt(i18n("Allow %1 to pair with this computer?", device->address()), request);
    }

    void authorizeService(BluezQt::DevicePtr device, const QString &uuid, const BluezQt::Request<> &request) override
    {
        if (device->isTrusted())
            request.accept();
        else
            prompt(i18n("Allow %1 to use Bluetooth service %2?", device->address(), uuid), request);
    }

    void cancel() override
    {
        if (m_id)
            QDBusConnection::sessionBus().send(message(QStringLiteral("CloseNotification")) << std::exchange(m_id, 0u));
    }

    void release() override { cancel(); }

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

    void prompt(const QString &text, const BluezQt::Request<> &request)
    {
        if (m_id) {
            request.reject();
            return;
        }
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
        QTimer::singleShot(55000, this, [this, key = m_allowKey] {
            if (m_id && m_allowKey == key)
                respond(false);
        });
    }

    void respond(bool allowed)
    {
        cancel();
        if (allowed)
            m_request.accept();
        else
            m_request.reject();
    }

    BluezQt::Manager &m_manager;
    BluezQt::Request<> m_request;
    QString m_allowKey;
    uint m_id = 0;
};

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    KLocalizedString::setApplicationDomain("mauikitsystem-bluetooth");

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
