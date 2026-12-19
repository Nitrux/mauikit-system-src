
#include <QGlobalStatic>
#include <QMutexLocker>

#include "notificationimagesstorage.h"

Q_GLOBAL_STATIC(NotificationImagesStorage, globalStorage)

NotificationImagesStorage::NotificationImagesStorage()
{
}

NotificationImagesStorage::~NotificationImagesStorage() = default;

NotificationImage *NotificationImagesStorage::get(uint id) const
{
    QMutexLocker locker(&m_mutex);
    if (const auto image = m_images.value(id))
        return image.data();
    return m_sharedImages.value(id).toStrongRef().data();
}

std::optional<NotificationImage> NotificationImagesStorage::snapshot(uint id) const
{
    QMutexLocker locker(&m_mutex);
    const auto image = m_images.contains(id) ? m_images.value(id) : m_sharedImages.value(id).toStrongRef();
    if (!image)
        return {};
    return *image;
}

void NotificationImagesStorage::add(uint id, NotificationImage *image)
{
    QMutexLocker locker(&m_mutex);
    remove(id);
    m_images[id].reset(image);
}

void NotificationImagesStorage::remove(uint id)
{
    QMutexLocker locker(&m_mutex);
    m_images.remove(id);
    m_sharedImages.remove(id);
}

QSharedPointer<NotificationImage> NotificationImagesStorage::addShared(uint id, NotificationImage *image)
{
    QMutexLocker locker(&m_mutex);
    if (auto retained = m_sharedImages.value(id).toStrongRef())
    {
        *retained = std::move(*image);
        delete image;
        return retained;
    }
    remove(id);
    for (auto it = m_sharedImages.begin(); it != m_sharedImages.end(); )
    {
        if (it.value().isNull())
            it = m_sharedImages.erase(it);
        else
            ++it;
    }
    QSharedPointer<NotificationImage> owned(image);
    m_sharedImages.insert(id, owned.toWeakRef());
    return owned;
}

qint64 NotificationImagesStorage::retainedImageBytes() const
{
    QMutexLocker locker(&m_mutex);
    qint64 bytes = 0;
    auto cost = [](const NotificationImage &image) -> qint64 {
        return qint64(image.image.width()) * image.image.height() * ((image.image.depth() + 7) / 8);
    };
    for (const auto &image : m_images)
        if (image)
            bytes += cost(*image);
    for (const auto &reference : m_sharedImages)
        if (const auto image = reference.toStrongRef())
            bytes += cost(*image);
    return bytes;
}

NotificationImagesStorage *NotificationImagesStorage::instance()
{
    return globalStorage;
}
