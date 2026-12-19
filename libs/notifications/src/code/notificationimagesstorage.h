
#pragma once

#include <QHash>
#include <QPixmap>
#include <QSharedPointer>
#include <QRecursiveMutex>
#include <optional>

struct NotificationImage {
    QPixmap image;
    QString iconName;
    QString entryIconName;
};

class NotificationImagesStorage
{
public:
    NotificationImagesStorage();
    ~NotificationImagesStorage();

    NotificationImage *get(uint id) const;
    std::optional<NotificationImage> snapshot(uint id) const;

    void add(uint id, NotificationImage *image);
    void remove(uint id);
    QSharedPointer<NotificationImage> addShared(uint id, NotificationImage *image);
    qint64 retainedImageBytes() const;

    static NotificationImagesStorage *instance();

private:
    mutable QRecursiveMutex m_mutex;
    QHash<uint, QSharedPointer<NotificationImage>> m_images;
    QHash<uint, QWeakPointer<NotificationImage>> m_sharedImages;
};
