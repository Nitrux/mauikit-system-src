/*
 * Copyright (C) 2021 CutefishOS Team.
 *
 * Author:     Reion Wong <reion@cutefishos.com>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "historymodel.h"
#include "datehelper.h"

#include <QSettings>
#include <QCoreApplication>
#include <QDebug>
#include <QtConcurrent>
#include <QDataStream>
#include <QMetaEnum>
#include <QIODevice>

HistoryModel::HistoryModel(QObject *parent)
    : QAbstractListModel(parent)
{
    m_saveTimer.setSingleShot(true);
    m_saveTimer.setInterval(400);
    connect(&m_saveTimer, &QTimer::timeout, this, &HistoryModel::startWrite);
    if (auto *app = QCoreApplication::instance())
        connect(app, &QCoreApplication::aboutToQuit, this, &HistoryModel::flush);
    initDatas();
}

QVariant HistoryModel::data(const QModelIndex &index, int role) const
{
    const Notification &notification = m_notifications.at(index.row());

    switch (role) {
    case HistoryModel::IdRole:
        return notification.id;
    case HistoryModel::SummaryRole:
        return notification.summary;
    case HistoryModel::ImageRole:
        return notification.image;
    case HistoryModel::CreatedRole:
        return DateHelper::friendlyTime(notification.created);
    case HistoryModel::UpdatedRole:
        return DateHelper::friendlyTime(notification.updated);
    case HistoryModel::BodyRole:
        return notification.body;
    case HistoryModel::IconNameRole:
        return notification.appIcon;
    case HistoryModel::TimeoutRole:
        return notification.timeout;
    case HistoryModel::AppNameRole:
        return notification.appName;
    case HistoryModel::PersistentRole:
        return notification.persistent;
    case HistoryModel::UrgencyRole:
        return notification.urgency;
    case HistoryModel::CategoryRole:
        return notification.category;
    case HistoryModel::HasDefaultActionRole:
        return notification.actions.contains(QStringLiteral("default"));
    default:
        break;
    }

    return QVariant();
}

int HistoryModel::rowCount(const QModelIndex &parent) const
{
    Q_UNUSED(parent);

    return m_notifications.size();
}

QHash<int, QByteArray> HistoryModel::roleNames() const
{
    static QHash<int, QByteArray> s_roles;

    if (s_roles.isEmpty()) {
        // This generates role names from the Roles enum in the form of: FooRole -> foo
        const QMetaEnum e = QMetaEnum::fromType<HistoryModel::Roles>();

        // Qt built-in roles we use
        s_roles.insert(Qt::DisplayRole, QByteArrayLiteral("display"));
        s_roles.insert(Qt::DecorationRole, QByteArrayLiteral("decoration"));

        for (int i = 0; i < e.keyCount(); ++i) {
            const int value = e.value(i);

            QByteArray key(e.key(i));
            key[0] = key[0] + 32; // lower case first letter
            key.chop(4); // strip "Role" suffix

            s_roles.insert(value, key);
        }

        s_roles.insert(HistoryModel::IdRole, QByteArrayLiteral("notificationId")); // id is QML-reserved
    }

    return s_roles;
}

void HistoryModel::add(const Notification &notification)
{
    beginInsertRows(QModelIndex(), 0, 0);
    m_notifications.prepend(std::move(notification));
    endInsertRows();
    save();
}

void HistoryModel::remove(int index)
{
    if (index > m_notifications.size() && index < 0)
        return;

    beginRemoveRows(QModelIndex(), index, index);
    m_notifications.removeAt(index);
    endRemoveRows();
    save();
}

void HistoryModel::clearAll()
{
    beginResetModel();
    m_notifications.clear();
    endResetModel();
    save();
}

HistoryModel::~HistoryModel()
{
    flush();
}

void HistoryModel::save()
{
    m_dirty = true;
    m_saveTimer.start();
}

void HistoryModel::startWrite()
{
    if (m_writeWatcher || !m_dirty)
        return;
    m_dirty = false;
    auto snapshot = m_notifications;
    // Image ownership stays on the GUI thread; history's existing disk format
    // contains only the notification fields serialized by operator<<.
    for (auto &notification : snapshot)
        notification.imageData.clear();
    auto *watcher = new QFutureWatcher<bool>(this);
    m_writeWatcher = watcher;
    connect(watcher, &QFutureWatcher<bool>::finished, this, [this, watcher]() { finishWrite(watcher); });
    watcher->setFuture(QtConcurrent::run([snapshot = std::move(snapshot)]() {
        QByteArray data;
        QDataStream stream(&data, QIODevice::WriteOnly);
        stream << snapshot;
        if (stream.status() != QDataStream::Ok)
            return false;
        QSettings settings(QSettings::UserScope, QStringLiteral("cutefishos"), QStringLiteral("notifications"));
        settings.setAtomicSyncRequired(true);
        if (settings.value(QStringLiteral("datas")).toByteArray() == data)
            return true;
        settings.clear();
        settings.setValue(QStringLiteral("datas"), data);
        settings.sync();
        return settings.status() == QSettings::NoError;
    }));
}

void HistoryModel::finishWrite(QFutureWatcher<bool> *watcher)
{
    if (m_writeWatcher != watcher)
        return;
    const bool saved = watcher->result();
    m_writeWatcher = nullptr;
    watcher->deleteLater();
    if (!saved)
        qWarning() << "Could not save notification history";
    if (m_dirty && !m_flushing && !m_saveTimer.isActive())
        m_saveTimer.start();
}

void HistoryModel::flush()
{
    m_saveTimer.stop();
    m_flushing = true;
    while (m_writeWatcher || m_dirty)
    {
        startWrite();
        auto *watcher = m_writeWatcher;
        watcher->future().waitForFinished();
        finishWrite(watcher);
    }
    m_flushing = false;
}

void HistoryModel::initDatas()
{
    QSettings settings(QSettings::UserScope, QStringLiteral("cutefishos"), QStringLiteral("notifications"));
    QByteArray listByteArray = settings.value("datas").toByteArray();
    QDataStream in(&listByteArray, QIODeviceBase::ReadOnly);
    in >> m_notifications;
}

void HistoryModel::updateTime()
{
    Q_EMIT layoutChanged();
}
