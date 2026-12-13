// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/events.hpp"

#include <QObject>
#include <QQmlEngine>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include <atomic>
#include <map>
#include <memory>
#include <unordered_map>
#include <vector>

// QML front for the event log: one merged, bounded store of the last N hours
// across every enabled channel, a live tail, opened .evtx files as alternate
// sources, and the derived views (folded rows, timeline marks, crash stories,
// boot ledger). Filtering and folding run on the UI thread over the in-memory
// store; everything that touches wevtapi runs on a worker.
class EventLog : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(bool loading READ loading NOTIFY stateChanged)
    Q_PROPERTY(bool started READ started NOTIFY stateChanged)
    Q_PROPERTY(bool live READ live NOTIFY stateChanged)
    Q_PROPERTY(QString status READ status NOTIFY stateChanged)
    Q_PROPERTY(QString source READ source NOTIFY stateChanged)
    Q_PROPERTY(QVariantList sources READ sources NOTIFY stateChanged)
    Q_PROPERTY(int total READ total NOTIFY rowsChanged)
    Q_PROPERTY(int shown READ shown NOTIFY rowsChanged)
    Q_PROPERTY(QVariantList rows READ rows NOTIFY rowsChanged)
    Q_PROPERTY(QVariantList marks READ marks NOTIFY rowsChanged)
    Q_PROPERTY(QStringList lanes READ lanes NOTIFY rowsChanged)
    Q_PROPERTY(double spanFrom READ spanFrom NOTIFY rowsChanged)
    Q_PROPERTY(double spanTo READ spanTo NOTIFY rowsChanged)
    Q_PROPERTY(QVariantList channels READ channels NOTIFY rowsChanged)
    Q_PROPERTY(QVariantList providers READ providers NOTIFY rowsChanged)
    Q_PROPERTY(QVariantList crashes READ crashes NOTIFY storiesChanged)
    Q_PROPERTY(QVariantList boots READ boots NOTIFY storiesChanged)
    Q_PROPERTY(QVariantMap filter READ filter WRITE setFilter NOTIFY filterChanged)
    Q_PROPERTY(bool fold READ fold WRITE setFold NOTIFY optionsChanged)
    Q_PROPERTY(bool hideNoise READ hideNoise WRITE setHideNoise NOTIFY optionsChanged)
    Q_PROPERTY(int laneMode READ laneMode WRITE setLaneMode NOTIFY optionsChanged)     // 0 level, 1 channel
    Q_PROPERTY(int windowHours READ windowHours WRITE setWindowHours NOTIFY optionsChanged)
    Q_PROPERTY(int maxEvents READ maxEvents WRITE setMaxEvents NOTIFY optionsChanged)

public:
    explicit EventLog(QObject* parent = nullptr);
    ~EventLog() override;

    bool loading() const { return loading_; }
    bool started() const { return started_; }
    bool live() const { return sub_.running(); }
    QString status() const { return status_; }
    QString source() const { return source_; }
    QVariantList sources() const;
    int total() const;
    int shown() const { return shown_; }
    QVariantList rows() const { return rows_; }
    QVariantList marks() const { return marks_; }
    QStringList lanes() const { return lanes_; }
    double spanFrom() const { return span_from_; }
    double spanTo() const { return span_to_; }
    QVariantList channels() const { return channels_; }
    QVariantList providers() const { return providers_; }
    QVariantList crashes() const { return crashes_; }
    QVariantList boots() const { return boots_; }
    QVariantMap filter() const { return filter_; }
    void setFilter(const QVariantMap& f);
    bool fold() const { return fold_; }
    void setFold(bool v);
    bool hideNoise() const { return hide_noise_; }
    void setHideNoise(bool v);
    int laneMode() const { return lane_mode_; }
    void setLaneMode(int v);
    int windowHours() const { return window_hours_; }
    void setWindowHours(int v);
    int maxEvents() const { return max_events_; }
    void setMaxEvents(int v);

    // (Re)loads the live window and (re)starts the live tail.
    Q_INVOKABLE void reload();
    Q_INVOKABLE void clearFilter();

    // Offline .evtx: path or file:// url. Becomes the current source once read.
    Q_INVOKABLE void openFile(const QString& pathOrUrl);
    Q_INVOKABLE void openFileDialog();
    Q_INVOKABLE void setSource(const QString& key);   // "live" or an opened file path
    Q_INVOKABLE void closeSource(const QString& key);

    // Full detail for one record; arrives in `detailReady`.
    Q_INVOKABLE void detail(const QString& src, const QString& channel, double recordId);

    Q_INVOKABLE void exportEvtx();
    Q_INVOKABLE void exportJson();

    Q_INVOKABLE void markNoise(const QString& provider, int id, const QString& reason);
    Q_INVOKABLE void unmarkNoise(const QString& provider, int id);
    Q_INVOKABLE QString noiseReason(const QString& provider, int id) const;
    Q_INVOKABLE bool userNoise(const QString& provider, int id) const;
    Q_INVOKABLE void copyText(const QString& text);

    // Reusable by other views. `find` searches the loaded live window with the
    // same filter shape as `filter` and returns newest-first event maps.
    // `queryAsync` runs one XPath query against a channel or .evtx path and
    // answers through `queried(tag, events)`.
    Q_INVOKABLE QVariantList find(const QVariantMap& filter, int limit) const;
    Q_INVOKABLE void queryAsync(const QString& tag, const QString& path, bool isFile, const QString& xpath, int max);

signals:
    void stateChanged();
    void rowsChanged();
    void storiesChanged();
    void filterChanged();
    void optionsChanged();
    void detailReady(const QVariantMap& detail);
    void queried(const QString& tag, const QVariantList& events);
    void failed(const QString& action, const QString& message);
    void succeeded(const QString& action, const QString& message);

private:
    struct Store {
        std::vector<ring0::evt::Record> ev;   // ascending by time
        QString label;
        QString path;                          // empty for live
        std::uint16_t index = 0;
    };
    struct Match;

    Store& current();
    const Store& current() const;
    Match compile(const QVariantMap& f) const;
    bool matches(const Match& m, const ring0::evt::Record& r) const;
    std::vector<std::size_t> filtered(const Store& s, const Match& m) const;
    QString noise_for(const ring0::evt::Record& r) const;
    QVariantMap to_map(const ring0::evt::Record& r, const Store& s) const;
    void schedule(bool data_changed);
    void recompute();
    void rebuild_stories();
    void drain();
    void trim_live();
    void set_status(const QString& s);
    void load_noise();
    void save_noise() const;

    std::map<QString, Store> stores_;
    QString source_ = QStringLiteral("live");
    std::uint16_t next_index_ = 1;
    ring0::evt::Subscription sub_;
    std::shared_ptr<std::atomic<bool>> cancel_;
    QTimer drain_timer_;
    QTimer debounce_;
    bool stories_dirty_ = true;
    bool loading_ = false;
    bool started_ = false;
    QString status_;

    QVariantMap filter_;
    bool fold_ = true;
    bool hide_noise_ = false;
    int lane_mode_ = 0;
    int window_hours_ = 24;
    int max_events_ = 200000;

    int shown_ = 0;
    QVariantList rows_, marks_, channels_, providers_, crashes_, boots_;
    QStringList lanes_;
    double span_from_ = 0, span_to_ = 0;

    std::unordered_map<std::wstring, std::wstring> user_noise_;   // "provider|id" lowercased -> reason
};
