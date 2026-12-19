#include "../libs/notifications/src/code/historymodel.h"

#include <QDataStream>
#include <QFileInfo>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <memory>

class HistoryModelTest : public QObject
{
    Q_OBJECT
    std::unique_ptr<QTemporaryDir> directory;
    QByteArray oldConfig;
    static QByteArray stored()
    {
        QSettings settings(QSettings::UserScope, QStringLiteral("cutefishos"), QStringLiteral("notifications"));
        settings.sync();
        return settings.value(QStringLiteral("datas")).toByteArray();
    }
private Q_SLOTS:
    void init()
    {
        directory = std::make_unique<QTemporaryDir>();
        QVERIFY(directory->isValid());
        oldConfig = qgetenv("XDG_CONFIG_HOME");
        qputenv("XDG_CONFIG_HOME", directory->path().toUtf8());
        QSettings::setDefaultFormat(QSettings::IniFormat);
    }
    void cleanup()
    {
        if (oldConfig.isNull()) qunsetenv("XDG_CONFIG_HOME");
        else qputenv("XDG_CONFIG_HOME", oldConfig);
        directory.reset();
    }
    void burstIsDeferredAndFlushPersistsTheLatestSnapshot()
    {
        HistoryModel model;
        for (int i = 0; i < 100; ++i)
        {
            Notification notification;
            notification.summary = QString::number(i);
            model.add(notification);
        }
        QVERIFY(stored().isEmpty());
        model.flush();
        QVector<Notification> records;
        QDataStream stream(stored());
        stream >> records;
        QCOMPARE(records.size(), 100);
        QCOMPARE(records.first().summary, QStringLiteral("99"));
        model.clearAll();
        model.flush();
        HistoryModel reloaded;
        QCOMPARE(reloaded.rowCount(), 0);
    }
    void unchangedSnapshotDoesNotReplaceTheFile()
    {
        HistoryModel model;
        Notification notification;
        notification.summary = QStringLiteral("retained");
        model.add(notification);
        model.flush();
        QSettings settings(QSettings::UserScope, QStringLiteral("cutefishos"), QStringLiteral("notifications"));
        const auto path = settings.fileName();
        const auto originalTime = QFileInfo(path).lastModified();
        QTest::qWait(25);
        model.save();
        model.flush();
        QCOMPARE(QFileInfo(path).lastModified(), originalTime);
    }
    void flushIncludesChangesMadeDuringAnActiveWrite()
    {
        HistoryModel model;
        Notification first;
        first.summary = QStringLiteral("first");
        model.add(first);
        // Deliver only the debounce timeout; the worker completion is still queued.
        QTest::qSleep(450);
        QCoreApplication::processEvents();
        Notification second;
        second.summary = QStringLiteral("second");
        model.add(second);
        model.flush();
        HistoryModel reloaded;
        QCOMPARE(reloaded.rowCount(), 2);
        QCOMPARE(reloaded.data(reloaded.index(0, 0), HistoryModel::SummaryRole).toString(), QStringLiteral("second"));
    }

    void destructionFlushesPendingChanges()
    {
        {
            HistoryModel model;
            Notification notification;
            notification.summary = QStringLiteral("saved on close");
            model.add(notification);
        }
        HistoryModel reloaded;
        QCOMPARE(reloaded.rowCount(), 1);
        QCOMPARE(reloaded.data(reloaded.index(0, 0), HistoryModel::SummaryRole).toString(), QStringLiteral("saved on close"));
    }
};
QTEST_GUILESS_MAIN(HistoryModelTest)
#include "historymodeltest.moc"
