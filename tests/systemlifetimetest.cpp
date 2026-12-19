#include "mauikit_system_control.h"
#include "../libs/notifications/src/code/notificationimagesstorage.h"
#include "../libs/notifications/src/code/notification.h"

#include <QGuiApplication>
#include <QTimer>
#include <QThread>
#include <QTest>
#include <cstdio>
#include <memory>

class SystemLifetimeTest : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void imagesFollowNotificationCopies()
    {
        NotificationImagesStorage storage;
        Notification first;
        auto *image = new NotificationImage;
        image->image = QPixmap(32, 24);
        image->image.fill(Qt::red);
        first.imageData = storage.addShared(1, image);
        Notification history = first;
        first.imageData.clear();
        QVERIFY(storage.get(1));
        QVERIFY(storage.retainedImageBytes() > 0);
        history.imageData.clear();
        QVERIFY(!storage.get(1));
        QCOMPARE(storage.retainedImageBytes(), qint64(0));
    }

    void replacementsKeepExistingNotificationReferencesAlive()
    {
        NotificationImagesStorage storage;
        auto *first = new NotificationImage;
        first->image = QPixmap(32, 24);
        first->image.fill(Qt::red);
        auto retained = storage.addShared(1, first);
        auto *replacement = new NotificationImage;
        replacement->image = QPixmap(32, 24);
        replacement->image.fill(Qt::blue);
        auto updated = storage.addShared(1, replacement);
        QCOMPARE(retained.data(), updated.data());
        updated.clear();
        QCOMPARE(storage.get(1)->image.toImage().pixelColor(0, 0), QColor(Qt::blue));
    }

    void providerSnapshotsSurviveReplacementAndRelease()
    {
        NotificationImagesStorage storage;
        auto *first = new NotificationImage;
        first->image = QPixmap(32, 24);
        first->image.fill(Qt::red);
        auto owner = storage.addShared(1, first);
        const auto snapshot = storage.snapshot(1);
        QVERIFY(snapshot);
        auto *replacement = new NotificationImage;
        replacement->image = QPixmap(32, 24);
        replacement->image.fill(Qt::blue);
        storage.addShared(1, replacement);
        owner.clear();
        QVERIFY(!storage.snapshot(1));
        QCOMPARE(snapshot->image.toImage().pixelColor(0, 0), QColor(Qt::red));
        QCOMPARE(storage.retainedImageBytes(), qint64(0));
    }

    void processCompletionRunsOnTheContextThread()
    {
        QObject context;
        int completions = 0;
        bool ok = false;
        QString output;
        MauiKitSystem::runCommandTextAsync(QCoreApplication::applicationFilePath(), {QStringLiteral("helper-output")}, &context,
            [&](bool success, const QString &text) {
                QCOMPARE(QThread::currentThread(), context.thread());
                ok = success;
                output = text;
                ++completions;
            }, 2000);
        QCOMPARE(completions, 0);
        QTRY_COMPARE(completions, 1);
        QVERIFY(ok);
        QCOMPARE(output, QStringLiteral("ready\n"));
    }

    void timedOutProcessCompletesOnce()
    {
        QObject context;
        int completions = 0;
        bool ok = true;
        MauiKitSystem::runCommandTextAsync(QCoreApplication::applicationFilePath(), {QStringLiteral("helper-wait")}, &context,
            [&](bool success, const QString &) { ok = success; ++completions; }, 50);
        QTRY_COMPARE(completions, 1);
        QVERIFY(!ok);
        QTest::qWait(100);
        QCOMPARE(completions, 1);
    }

    void deletedContextDoesNotReceiveAQueuedRequest()
    {
        auto context = std::make_unique<QObject>();
        bool called = false;
        MauiKitSystem::runCommandTextAsync(QCoreApplication::applicationFilePath(), {QStringLiteral("helper-output")}, context.get(),
            [&](bool, const QString &) { called = true; });
        context.reset();
        QCoreApplication::processEvents();
        QVERIFY(!called);
    }
};

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    if (app.arguments().contains(QStringLiteral("helper-output")))
    {
        std::puts("ready");
        return 0;
    }
    if (app.arguments().contains(QStringLiteral("helper-wait")))
    {
        QTimer::singleShot(1000, &app, &QCoreApplication::quit);
        return app.exec();
    }
    SystemLifetimeTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "systemlifetimetest.moc"
