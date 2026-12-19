#pragma once

#include <QObject>
#include <QVariantMap>
#include <QVector>
#include <functional>

namespace BluezQt
{
class Manager;
}

namespace MauiKitSystem
{
class BluetoothControlBackend final : public QObject
{
    Q_OBJECT

public:
    static BluetoothControlBackend *instance();

    bool isAvailable();
    bool isEnabled();
    int connectedDeviceCount();
    bool setEnabled(bool enabled);
    void requestState(quint64 requestId);
    void requestEnabled(quint64 requestId, bool enabled);

Q_SIGNALS:
    void stateRequestFinished(quint64 requestId, const QVariantMap &state);
    void enabledRequestFinished(quint64 requestId, bool ok);

private:
    explicit BluetoothControlBackend(QObject *parent = nullptr);

    void ensureInitialized();
    void ensureInitializedAsync(std::function<void(bool)> callback);
    bool m_initializing = false;
    QVector<std::function<void(bool)>> m_initializationCallbacks;

    BluezQt::Manager *m_manager = nullptr;
};
}
