// SPDX-License-Identifier: LGPL-2.1-only OR LGPL-3.0-only OR LicenseRef-KDE-Accepted-LGPL

#include "secretsbackend.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusServiceWatcher>
#include <memory>

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QString identifier = QStringLiteral("org.mauikit.system.network.session");
    auto bus = QDBusConnection::sessionBus();
    if (!bus.registerService(identifier)) {
        return bus.isConnected() ? 0 : 1;
    }

    KeychainBackend backend;
    std::unique_ptr<KeychainSecretAgent> agent;
    QDBusServiceWatcher watcher(QStringLiteral("org.freedesktop.secrets"), bus,
                                QDBusServiceWatcher::WatchForRegistration);
    const auto registerAgent = [&] {
        if (!agent && backend.available()) {
            agent = std::make_unique<KeychainSecretAgent>(&backend, nullptr, identifier);
        }
    };
    QObject::connect(&watcher, &QDBusServiceWatcher::serviceRegistered, &app, registerAgent);
    registerAgent();
    return app.exec();
}
