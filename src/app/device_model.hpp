// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/devices.hpp"
#include "core/trust.hpp"

#include <QAbstractListModel>
#include <QHash>
#include <QQmlEngine>
#include <QSet>
#include <QVariantList>
#include <QtQml/qqmlregistration.h>

#include <memory>
#include <vector>

// Every Plug and Play device as a flattened tree, by connection or by class, with
// phantoms and hidden devices on request. The list reloads on a worker when the
// configuration manager reports an arrival, start or removal, and every 15 s as a
// backstop. The selected device's detail (properties, resources, stack, files) is
// read on a worker when it is selected; file signatures fill in as they verify.
class DeviceModel : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(QString mode READ mode WRITE setMode NOTIFY modeChanged)
    Q_PROPERTY(QString filter READ filter WRITE setFilter NOTIFY filterChanged)
    Q_PROPERTY(bool showHidden READ showHidden WRITE setShowHidden NOTIFY showHiddenChanged)
    Q_PROPERTY(bool problemsOnly READ problemsOnly WRITE setProblemsOnly NOTIFY problemsOnlyChanged)
    Q_PROPERTY(QString selected READ selected WRITE setSelected NOTIFY selectedChanged)
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)
    Q_PROPERTY(int present READ presentCount NOTIFY refreshed)
    Q_PROPERTY(int phantoms READ phantomCount NOTIFY refreshed)
    Q_PROPERTY(int hiddenCount READ hiddenCount NOTIFY refreshed)
    Q_PROPERTY(QVariantList problems READ problems NOTIFY refreshed)
    Q_PROPERTY(bool loading READ loading NOTIFY loadingChanged)
    Q_PROPERTY(bool live READ live CONSTANT)
    Q_PROPERTY(QString error READ error NOTIFY refreshed)
    Q_PROPERTY(QVariantList recent READ recent NOTIFY recentChanged)
    Q_PROPERTY(QVariantMap detail READ detail NOTIFY detailChanged)
    Q_PROPERTY(bool detailLoading READ detailLoading NOTIFY detailChanged)
    Q_PROPERTY(QVariantList store READ store NOTIFY storeChanged)
    Q_PROPERTY(bool storeLoading READ storeLoading NOTIFY storeChanged)
    Q_PROPERTY(quint64 tick READ tick NOTIFY refreshed)

public:
    enum Role {
        KeyRole = Qt::UserRole + 1, DeviceIdRole, NameRole, ClassRole, DepthRole, HeaderRole, ChildrenRole,
        ExpandedRole, PresentRole, HiddenRole, ProblemRole, ProblemTextRole, DisabledRole, ServiceRole, SubRole
    };

    static DeviceModel* instance();
    static DeviceModel* create(QQmlEngine*, QJSEngine*);
    ~DeviceModel() override;

    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    QString mode() const { return mode_; }
    void setMode(const QString& m);
    QString filter() const { return filter_; }
    void setFilter(const QString& f);
    bool showHidden() const { return show_hidden_; }
    void setShowHidden(bool v);
    bool problemsOnly() const { return problems_only_; }
    void setProblemsOnly(bool v);
    QString selected() const { return selected_; }
    void setSelected(const QString& id);
    int presentCount() const;
    int phantomCount() const;
    int hiddenCount() const;
    QVariantList problems() const;
    bool loading() const { return loading_; }
    bool live() const { return watcher_ && watcher_->active(); }
    QString error() const { return error_; }
    QVariantList recent() const { return recent_; }
    QVariantMap detail() const { return detail_; }
    bool detailLoading() const { return detail_loading_; }
    QVariantList store() const { return store_; }
    bool storeLoading() const { return store_loading_; }
    quint64 tick() const { return tick_; }

    Q_INVOKABLE int indexOf(const QString& id) const;
    Q_INVOKABLE void toggle(const QString& key);
    Q_INVOKABLE void expandAll(bool expanded);
    Q_INVOKABLE QString displayName(const QString& id) const;
    Q_INVOKABLE void reload();
    Q_INVOKABLE void reloadStore();
    Q_INVOKABLE void reloadDetail();

signals:
    void modeChanged();
    void filterChanged();
    void showHiddenChanged();
    void problemsOnlyChanged();
    void selectedChanged();
    void countChanged();
    void refreshed();
    void loadingChanged();
    void recentChanged();
    void detailChanged();
    void storeChanged();

private:
    explicit DeviceModel(QObject* parent = nullptr);

    struct Row {
        QString key;
        int dev = -1;            // index into devs_, -1 for a class header
        int depth = 0;
        int children = 0;
        bool expanded = false;
        QString label;           // class headers only
        bool problem = false;    // class headers: some device in the class has one
    };
    struct Detail {
        std::vector<ring0::dev::Property> props;
        std::vector<ring0::dev::Resource> res;
        ring0::dev::Stack stack;
        ring0::dev::DriverInfo driver;
        QString props_error, res_error, stack_error, driver_error;
    };

    void apply(std::vector<ring0::dev::Device> devs, QString err);
    void rebuild();
    bool defaultExpanded(const QString& key, bool has_problem) const;
    bool visible(const ring0::dev::Device& d) const;
    bool matches(const ring0::dev::Device& d) const;
    void onEvent(ring0::dev::Watcher::Kind k, const QString& id);
    void composeDetail();
    QVariantMap general(const ring0::dev::Device& d) const;
    const ring0::dev::Device* find(const QString& id) const;
    QString trustWord(const QString& path, QString* signer) const;

    std::vector<ring0::dev::Device> devs_;
    QHash<QString, int> by_id_;          // lower-case instance id -> index into devs_
    std::vector<Row> rows_;
    QSet<QString> toggled_;              // keys whose expansion differs from the default
    QString mode_ = QStringLiteral("connection");
    QString filter_;
    bool show_hidden_ = false;
    bool problems_only_ = false;
    QString selected_;
    QString error_;
    bool loading_ = false;
    bool busy_ = false;
    bool again_ = false;
    quint64 tick_ = 0;
    QVariantList recent_;

    QVariantMap detail_;
    bool detail_loading_ = false;
    quint64 detail_gen_ = 0;
    std::shared_ptr<Detail> raw_;
    bool trust_pending_ = false;

    QVariantList store_;
    bool store_loading_ = false;
    std::vector<ring0::dev::Package> packages_;
    void composeStore();

    ring0::TrustCache trust_;
    std::unique_ptr<ring0::dev::Watcher> watcher_;
    class QTimer* debounce_ = nullptr;
};
