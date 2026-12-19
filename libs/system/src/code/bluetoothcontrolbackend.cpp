#include "bluetoothcontrolbackend.h"

#include <BluezQt/Adapter>
#include <BluezQt/Device>
#include <BluezQt/InitManagerJob>
#include <BluezQt/Manager>
#include <BluezQt/PendingCall>

#include <QCoreApplication>
#include <QLoggingCategory>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QSet>
#include <QThread>
#include <QPointer>
#include <memory>

#include <type_traits>
#include <utility>

Q_LOGGING_CATEGORY(MAUI_BT_CONTROL, "org.mauikit.system.control.bluetooth")

namespace MauiKitSystem
{
namespace
{
template<typename Func>
auto invokeOnBackendThread(BluetoothControlBackend *backend, Func &&func)
    -> std::invoke_result_t<Func>
{
    using ReturnType = std::invoke_result_t<Func>;

    if (QThread::currentThread() == backend->thread())
    {
        if constexpr (std::is_void_v<ReturnType>)
        {
            func();
            return;
        }
        else
        {
            return func();
        }
    }

    if constexpr (std::is_void_v<ReturnType>)
    {
        QMetaObject::invokeMethod(backend, std::forward<Func>(func), Qt::BlockingQueuedConnection);
    }
    else
    {
        ReturnType result{};
        QMetaObject::invokeMethod(backend, [&, func = std::forward<Func>(func)]() mutable {
            result = func();
        }, Qt::BlockingQueuedConnection);
        return result;
    }
}
}

BluetoothControlBackend::BluetoothControlBackend(QObject *parent)
    : QObject(parent)
{
}

BluetoothControlBackend *BluetoothControlBackend::instance()
{
    static QMutex mutex;
    static BluetoothControlBackend *backend = nullptr;

    QMutexLocker locker(&mutex);
    if (backend)
        return backend;

    QCoreApplication *app = QCoreApplication::instance();
    if (!app)
    {
        backend = new BluetoothControlBackend();
        return backend;
    }

    if (QThread::currentThread() == app->thread())
    {
        backend = new BluetoothControlBackend(app);
    }
    else
    {
        QMetaObject::invokeMethod(app, [&]() {
            backend = new BluetoothControlBackend(app);
        }, Qt::BlockingQueuedConnection);
    }

    return backend;
}

void BluetoothControlBackend::ensureInitialized()
{
    if (!m_manager) {
        m_manager = new BluezQt::Manager(this);
    }

    if (m_manager->isInitialized()) {
        return;
    }

    BluezQt::InitManagerJob *job = m_manager->init();
    if (!job->exec()) {
        qCWarning(MAUI_BT_CONTROL) << "Failed to initialize BluezQt manager";
    }
}

void BluetoothControlBackend::ensureInitializedAsync(std::function<void(bool)> callback)
{
    if (!m_manager)
        m_manager = new BluezQt::Manager(this);
    if (m_manager->isInitialized())
    {
        callback(true);
        return;
    }
    if (m_initializationCallbacks.size() >= 512)
    {
        callback(false);
        return;
    }
    m_initializationCallbacks.append(std::move(callback));
    if (m_initializing)
        return;
    m_initializing = true;
    auto *job = m_manager->init();
    connect(job, &BluezQt::InitManagerJob::result, this, [this](BluezQt::InitManagerJob *job) {
        m_initializing = false;
        const auto callbacks = std::exchange(m_initializationCallbacks, {});
        for (const auto &callback : callbacks)
            callback(job->error() == BluezQt::Job::NoError);
    });
    job->start();
}

void BluetoothControlBackend::requestState(quint64 requestId)
{
    ensureInitializedAsync([this, requestId](bool ok) {
        QVariantMap state{{QStringLiteral("available"), false},
                          {QStringLiteral("enabled"), false},
                          {QStringLiteral("connectedDevices"), 0},
                          {QStringLiteral("valid"), ok}};
        if (ok)
        {
            state[QStringLiteral("available")] = !m_manager->adapters().isEmpty();
            for (const auto &adapter : m_manager->adapters())
                if (adapter && adapter->isPowered())
                    state[QStringLiteral("enabled")] = true;
            QSet<QString> devices;
            for (const auto &device : m_manager->devices())
                if (device && device->isConnected())
                    devices.insert(device->ubi());
            state[QStringLiteral("connectedDevices")] = static_cast<int>(devices.size());
        }
        Q_EMIT stateRequestFinished(requestId, state);
    });
}

void BluetoothControlBackend::requestEnabled(quint64 requestId, bool enabled)
{
    ensureInitializedAsync([this, requestId, enabled](bool ok) {
        if (!ok)
        {
            Q_EMIT enabledRequestFinished(requestId, false);
            return;
        }
        const auto adapters = m_manager->adapters();
        struct Batch { int remaining = 0; bool ok = true; };
        const auto batch = std::make_shared<Batch>();
        for (const auto &adapter : adapters)
            if (adapter)
                ++batch->remaining;
        if (batch->remaining == 0)
        {
            Q_EMIT enabledRequestFinished(requestId, false);
            return;
        }
        for (const auto &adapter : adapters)
        {
            if (!adapter)
                continue;
            const QPointer<BluezQt::PendingCall> call = adapter->setPowered(enabled);
            const auto completed = std::make_shared<bool>(false);
            const auto finish = [this, batch, completed, call, requestId]() {
                if (std::exchange(*completed, true))
                    return;
                batch->ok = batch->ok && call && call->error() == BluezQt::PendingCall::NoError;
                if (--batch->remaining == 0)
                    Q_EMIT enabledRequestFinished(requestId, batch->ok);
            };
            if (!call)
            {
                finish();
                continue;
            }
            connect(call, &BluezQt::PendingCall::finished, this, [finish](BluezQt::PendingCall *) { finish(); });
            connect(call, &QObject::destroyed, this, finish);
            if (call->isFinished())
                finish();
        }
    });
}

bool BluetoothControlBackend::isAvailable()
{
    return invokeOnBackendThread(this, [this]() {
        ensureInitialized();
        return m_manager && !m_manager->adapters().isEmpty();
    });
}

bool BluetoothControlBackend::isEnabled()
{
    return invokeOnBackendThread(this, [this]() {
        ensureInitialized();
        if (!m_manager) {
            return false;
        }

        const auto adapters = m_manager->adapters();
        for (const BluezQt::AdapterPtr &adapter : adapters) {
            if (!adapter) {
                continue;
            }

            bool powered = false;
            if (QThread::currentThread() == adapter->thread()) {
                powered = adapter->isPowered();
            } else {
                QMetaObject::invokeMethod(adapter.data(), [adapter, &powered]() {
                    powered = adapter->isPowered();
                }, Qt::BlockingQueuedConnection);
            }

            if (powered) {
                return true;
            }
        }

        return false;
    });
}

int BluetoothControlBackend::connectedDeviceCount()
{
    return invokeOnBackendThread(this, [this]() {
        ensureInitialized();
        if (!m_manager) {
            return 0;
        }

        QSet<QString> connectedDevices;
        const auto devices = m_manager->devices();
        for (const BluezQt::DevicePtr &device : devices) {
            if (!device) {
                continue;
            }

            bool connected = false;
            if (QThread::currentThread() == device->thread()) {
                connected = device->isConnected();
            } else {
                QMetaObject::invokeMethod(device.data(), [device, &connected]() {
                    connected = device->isConnected();
                }, Qt::BlockingQueuedConnection);
            }

            if (!connected) {
                continue;
            }

            QString key;
            if (QThread::currentThread() == device->thread()) {
                const QString address = device->address();
                key = address.isEmpty() ? device->ubi() : address;
            } else {
                QMetaObject::invokeMethod(device.data(), [device, &key]() {
                    const QString address = device->address();
                    key = address.isEmpty() ? device->ubi() : address;
                }, Qt::BlockingQueuedConnection);
            }

            connectedDevices.insert(key);
        }

        return static_cast<int>(connectedDevices.size());
    });
}

bool BluetoothControlBackend::setEnabled(bool enabled)
{
    return invokeOnBackendThread(this, [this, enabled]() {
        ensureInitialized();
        if (!m_manager) {
            return false;
        }

        const auto adapters = m_manager->adapters();
        bool anyAdapter = false;
        bool allSucceeded = true;

        for (const BluezQt::AdapterPtr &adapter : adapters) {
            if (!adapter) {
                continue;
            }

            anyAdapter = true;
            bool adapterSucceeded = false;
            if (QThread::currentThread() == adapter->thread()) {
                BluezQt::PendingCall *call = adapter->setPowered(enabled);
                if (call) {
                    call->waitForFinished();
                    if (call->error() != BluezQt::PendingCall::NoError) {
                        qCWarning(MAUI_BT_CONTROL) << "Failed to set adapter powered state:" << call->errorText();
                    } else {
                        adapterSucceeded = true;
                    }
                }
            } else {
                QMetaObject::invokeMethod(adapter.data(), [adapter, enabled, &adapterSucceeded]() {
                    BluezQt::PendingCall *call = adapter->setPowered(enabled);
                    if (!call) {
                        return;
                    }

                    call->waitForFinished();
                    if (call->error() != BluezQt::PendingCall::NoError) {
                        qCWarning(MAUI_BT_CONTROL) << "Failed to set adapter powered state:" << call->errorText();
                        return;
                    }

                    adapterSucceeded = true;
                }, Qt::BlockingQueuedConnection);
            }

            if (!adapterSucceeded) {
                allSucceeded = false;
            }
        }

        return anyAdapter && allSucceeded;
    });
}
}
