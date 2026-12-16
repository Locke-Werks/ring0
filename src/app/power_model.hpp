// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/power.hpp"

#include <QHash>
#include <QObject>
#include <QQmlEngine>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include <vector>

// The power configuration as QML reads it. The setting tree of the scheme
// being browsed reloads on a worker when the scheme changes or after an edit;
// system state, wake sources and power requests reload every 10 s while the
// view is visible, because requests and the active plan change under us.
class PowerModel : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(QVariantList schemes READ schemes NOTIFY schemesChanged)
    Q_PROPERTY(QString activeScheme READ activeScheme NOTIFY schemesChanged)
    Q_PROPERTY(QString scheme READ scheme WRITE setScheme NOTIFY schemeChanged)
    Q_PROPERTY(QString filter READ filter WRITE setFilter NOTIFY filterChanged)
    Q_PROPERTY(bool hiddenOnly READ hiddenOnly WRITE setHiddenOnly NOTIFY filterChanged)
    Q_PROPERTY(QVariantList groups READ groups NOTIFY treeChanged)
    Q_PROPERTY(int settingCount READ settingCount NOTIFY treeChanged)
    Q_PROPERTY(int hiddenCount READ hiddenCount NOTIFY treeChanged)
    Q_PROPERTY(int shownCount READ shownCount NOTIFY treeChanged)
    Q_PROPERTY(bool loading READ loading NOTIFY loadingChanged)
    Q_PROPERTY(QVariantMap system READ system NOTIFY systemChanged)
    Q_PROPERTY(QVariantList buttons READ buttons NOTIFY systemChanged)
    Q_PROPERTY(QString overlay READ overlay NOTIFY systemChanged)
    Q_PROPERTY(bool overlaySupported READ overlaySupported NOTIFY systemChanged)
    Q_PROPERTY(QVariantList wakeDevices READ wakeDevices NOTIFY systemChanged)
    Q_PROPERTY(QVariantList wakeTimers READ wakeTimers NOTIFY systemChanged)
    Q_PROPERTY(QVariantList lastWake READ lastWake NOTIFY systemChanged)
    Q_PROPERTY(QVariantList requests READ requests NOTIFY systemChanged)
    Q_PROPERTY(QVariantList batteries READ batteries NOTIFY systemChanged)
    Q_PROPERTY(QString reportError READ reportError NOTIFY systemChanged)
    Q_PROPERTY(bool live READ live WRITE setLive NOTIFY liveChanged)

public:
    static PowerModel* instance();
    static PowerModel* create(QQmlEngine*, QJSEngine*);

    QVariantList schemes() const { return schemes_; }
    QString activeScheme() const { return active_; }
    QString scheme() const { return scheme_; }
    void setScheme(const QString& id);
    QString filter() const { return filter_; }
    void setFilter(const QString& f);
    bool hiddenOnly() const { return hidden_only_; }
    void setHiddenOnly(bool on);
    QVariantList groups() const { return groups_; }
    int settingCount() const { return setting_count_; }
    int hiddenCount() const { return hidden_count_; }
    int shownCount() const { return shown_count_; }
    bool loading() const { return loading_; }
    QVariantMap system() const { return system_; }
    QVariantList buttons() const { return buttons_; }
    QString overlay() const { return overlay_; }
    bool overlaySupported() const { return overlay_supported_; }
    QVariantList wakeDevices() const { return wake_devices_; }
    QVariantList wakeTimers() const { return wake_timers_; }
    QVariantList lastWake() const { return last_wake_; }
    QVariantList requests() const { return requests_; }
    QVariantList batteries() const { return batteries_; }
    QString reportError() const { return report_error_; }
    bool live() const { return live_; }
    void setLive(bool on);

    Q_INVOKABLE void reload();
    Q_INVOKABLE void reloadSystem();
    Q_INVOKABLE QString schemeName(const QString& id) const;
    // A requested value snapped onto what the setting accepts.
    Q_INVOKABLE double snap(const QString& subgroup, const QString& setting, double value) const;
    Q_INVOKABLE QString format(const QString& subgroup, const QString& setting, double value) const;

signals:
    void schemesChanged();
    void schemeChanged();
    void filterChanged();
    void treeChanged();
    void loadingChanged();
    void systemChanged();
    void liveChanged();

private:
    explicit PowerModel(QObject* parent = nullptr);

    void applyTree(const QString& scheme, std::vector<ring0::power::Subgroup> tree);
    void rebuild();

    QVariantList schemes_;
    QString active_;
    QString scheme_;
    QString filter_;
    bool hidden_only_ = false;
    std::vector<ring0::power::Subgroup> tree_;
    QHash<QString, ring0::power::ValueShape> shapes_;   // "subgroup/setting"
    QVariantList groups_;
    int setting_count_ = 0;
    int hidden_count_ = 0;
    int shown_count_ = 0;
    bool loading_ = false;
    bool reload_queued_ = false;
    bool system_busy_ = false;
    bool live_ = false;
    QVariantMap system_;
    QVariantList buttons_;
    QString overlay_;
    bool overlay_supported_ = false;
    QVariantList wake_devices_;
    QVariantList wake_timers_;
    QVariantList last_wake_;
    QVariantList requests_;
    QVariantList batteries_;
    QString report_error_;
};
