// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QObject>
#include <QQmlEngine>
#include <QString>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

// QML front for disk writes. One operation at a time: two storage writes racing
// on the same disk is exactly the state no one wants to debug. Each call carries
// the disk's UniqueId so a renumbered disk fails instead of being hit, and
// `typed` must equal the disk number when the disk holds the system, boot or
// pagefile volume; the view asks for it, and this refuses without it.
class DiskActions : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QString job READ job NOTIFY busyChanged)
    Q_PROPERTY(int progress READ progress NOTIFY progressChanged)

public:
    explicit DiskActions(QObject* parent = nullptr);

    bool busy() const { return !job_.isEmpty(); }
    QString job() const { return job_; }
    int progress() const { return progress_; }

    // style: "gpt" or "mbr".
    Q_INVOKABLE void initialize(int disk, const QString& uid, const QString& style, const QString& typed);
    Q_INVOKABLE void convert(int disk, const QString& uid, const QString& style, const QString& typed);
    Q_INVOKABLE void clean(int disk, const QString& uid, bool removeOem, const QString& typed);
    Q_INVOKABLE void setOnline(int disk, const QString& uid, bool online, const QString& typed);
    Q_INVOKABLE void setReadOnly(int disk, const QString& uid, bool readOnly, const QString& typed);

    // size 0 takes the largest free extent; fs empty leaves it unformatted; letter "" picks the next free one.
    Q_INVOKABLE void createPartition(int disk, const QString& uid, double size, const QString& letter, const QString& fs,
                                     const QString& label, int cluster, bool full, const QString& typed);
    Q_INVOKABLE void format(int disk, const QString& uid, double offset, const QString& fs, const QString& label,
                            int cluster, bool full, const QString& typed);
    Q_INVOKABLE void deletePartition(int disk, const QString& uid, double offset, const QString& typed);
    // Answers through sizeRange; read-only, so no confirmation.
    Q_INVOKABLE void querySize(int disk, const QString& uid, double offset);
    Q_INVOKABLE void resize(int disk, const QString& uid, double offset, double newSize, const QString& typed);
    Q_INVOKABLE void setLabel(int disk, const QString& uid, double offset, const QString& label, const QString& typed);
    // letter "" removes it.
    Q_INVOKABLE void setLetter(int disk, const QString& uid, double offset, const QString& letter, const QString& typed);
    Q_INVOKABLE void addMount(int disk, const QString& uid, double offset, const QString& path, const QString& typed);
    Q_INVOKABLE void removeMount(int disk, const QString& uid, double offset, const QString& path, const QString& typed);
    // attrs: any of readOnly, hidden, active, noDefaultLetter (bool), gptType (string), mbrType (int).
    Q_INVOKABLE void setAttributes(int disk, const QString& uid, double offset, const QVariantMap& attrs, const QString& typed);

    Q_INVOKABLE void vhdCreate(const QString& path, double size, bool dynamic, bool attach);
    Q_INVOKABLE void vhdAttach(const QString& path, bool readOnly);
    Q_INVOKABLE void vhdDetach(int disk, const QString& uid, const QString& path, const QString& typed);

signals:
    void busyChanged();
    void progressChanged();
    void failed(const QString& action, const QString& message);
    void succeeded(const QString& action);
    void sizeRange(int disk, double offset, double min, double max);

private:
    bool admit(const QString& action, int disk, const QString& typed);
    template <class F> void run(const QString& action, F&& work);

    QString job_;
    int progress_ = -1;
};
