// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/device_model.hpp"

#include "core/devices_parse.hpp"

#include <QDateTime>
#include <QGuiApplication>
#include <QPointer>
#include <QTimer>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <climits>
#include <map>

using namespace ring0;
using namespace Qt::StringLiterals;

namespace {

constexpr int kRecent = 40;
constexpr int kBackstopMs = 15000;

QString q(const std::wstring& w) { return QString::fromStdWString(w); }

QStringList qlist(const std::vector<std::wstring>& v)
{
    QStringList out;
    out.reserve(qsizetype(v.size()));
    for (const auto& s : v) out << q(s);
    return out;
}

QString start_word(std::uint32_t s)
{
    switch (s) {
    case 0: return u"boot"_s;
    case 1: return u"system"_s;
    case 2: return u"auto"_s;
    case 3: return u"manual"_s;
    case 4: return u"disabled"_s;
    default: return u"missing"_s;
    }
}

QString when(std::uint64_t ft)
{
    if (!ft) return {};
    const qint64 ms = qint64(ft / 10000ULL) - 11644473600000LL;
    return QDateTime::fromMSecsSinceEpoch(ms).toString(u"yyyy-MM-dd hh:mm"_s);
}

} // namespace

DeviceModel* DeviceModel::instance()
{
    static auto* self = new DeviceModel;
    return self;
}

DeviceModel* DeviceModel::create(QQmlEngine*, QJSEngine*)
{
    auto* self = instance();
    QJSEngine::setObjectOwnership(self, QJSEngine::CppOwnership);
    return self;
}

DeviceModel::DeviceModel(QObject* parent) : QAbstractListModel(parent)
{
    debounce_ = new QTimer(this);
    debounce_->setSingleShot(true);
    debounce_->setInterval(400);
    connect(debounce_, &QTimer::timeout, this, &DeviceModel::reload);

    auto* backstop = new QTimer(this);
    connect(backstop, &QTimer::timeout, this, &DeviceModel::reload);
    backstop->start(kBackstopMs);

    auto* trust = new QTimer(this);
    connect(trust, &QTimer::timeout, this, [this] {
        if (trust_pending_) composeDetail();
        if (!store_.isEmpty()) {
            for (const auto& v : std::as_const(store_))
                if (v.toMap().value(u"trust"_s).toString().isEmpty() && !v.toMap().value(u"catalog"_s).toString().isEmpty()) {
                    composeStore();
                    break;
                }
        }
    });
    trust->start(700);

    // The watcher calls back on a system thread; hop to ours before touching state.
    watcher_ = std::make_unique<dev::Watcher>([this](dev::Watcher::Kind k, std::wstring id) {
        QMetaObject::invokeMethod(this, [this, k, s = q(id)] { onEvent(k, s); }, Qt::QueuedConnection);
    });

    QTimer::singleShot(0, this, &DeviceModel::reload);
}

DeviceModel::~DeviceModel()
{
    watcher_.reset();
}

int DeviceModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : int(rows_.size());
}

QHash<int, QByteArray> DeviceModel::roleNames() const
{
    return {
        {KeyRole, "key"}, {DeviceIdRole, "deviceId"}, {NameRole, "name"}, {ClassRole, "cls"},
        {DepthRole, "depth"}, {HeaderRole, "header"}, {ChildrenRole, "children"}, {ExpandedRole, "expanded"},
        {PresentRole, "present"}, {HiddenRole, "hidden"}, {ProblemRole, "problem"},
        {ProblemTextRole, "problemText"}, {DisabledRole, "disabled"}, {ServiceRole, "service"}, {SubRole, "sub"}};
}

QVariant DeviceModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= int(rows_.size())) return {};
    const Row& r = rows_[std::size_t(index.row())];
    if (r.dev < 0) {
        switch (role) {
        case KeyRole: return r.key;
        case DeviceIdRole: return QString();
        case NameRole: return r.label;
        case ClassRole: return r.label;
        case DepthRole: return 0;
        case HeaderRole: return true;
        case ChildrenRole: return r.children;
        case ExpandedRole: return r.expanded;
        case PresentRole: return true;
        case HiddenRole: return false;
        case ProblemRole: return r.problem ? 1 : 0;
        case ProblemTextRole: return QString();
        case DisabledRole: return false;
        case ServiceRole: return QString();
        case SubRole: return QString::number(r.children) + (r.children == 1 ? u" device"_s : u" devices"_s);
        default: return {};
        }
    }
    const auto& d = devs_[std::size_t(r.dev)];
    switch (role) {
    case KeyRole: return r.key;
    case DeviceIdRole: return q(d.id);
    case NameRole: return q(d.name);
    case ClassRole: return q(d.class_name);
    case DepthRole: return r.depth;
    case HeaderRole: return false;
    case ChildrenRole: return r.children;
    case ExpandedRole: return r.expanded;
    case PresentRole: return d.present;
    case HiddenRole: return d.hidden;
    case ProblemRole: return int(d.problem);
    case ProblemTextRole: return d.present ? q(dev::problem_text(d.problem)) : u"not connected"_s;
    case DisabledRole: return d.problem == CM_PROB_DISABLED;
    case ServiceRole: return q(d.service);
    case SubRole: {
        QString s = q(d.class_name);
        if (!d.service.empty()) s += (s.isEmpty() ? u""_s : u"  ·  "_s) + q(d.service);
        if (!d.present && d.last_removal) s += u"  ·  last seen "_s + when(d.last_removal);
        return s;
    }
    default: return {};
    }
}

void DeviceModel::setMode(const QString& m)
{
    if (m == mode_ || (m != u"connection" && m != u"class")) return;
    mode_ = m;
    emit modeChanged();
    rebuild();
}

void DeviceModel::setFilter(const QString& f)
{
    if (f == filter_) return;
    filter_ = f;
    emit filterChanged();
    rebuild();
}

void DeviceModel::setShowHidden(bool v)
{
    if (v == show_hidden_) return;
    show_hidden_ = v;
    emit showHiddenChanged();
    rebuild();
}

void DeviceModel::setProblemsOnly(bool v)
{
    if (v == problems_only_) return;
    problems_only_ = v;
    emit problemsOnlyChanged();
    rebuild();
}

void DeviceModel::setSelected(const QString& id)
{
    if (id == selected_) return;
    selected_ = id;
    emit selectedChanged();
    reloadDetail();
}

int DeviceModel::presentCount() const
{
    return int(std::count_if(devs_.begin(), devs_.end(), [](const dev::Device& d) { return d.present; }));
}

int DeviceModel::phantomCount() const
{
    return int(std::count_if(devs_.begin(), devs_.end(), [](const dev::Device& d) { return !d.present; }));
}

int DeviceModel::hiddenCount() const
{
    return int(std::count_if(devs_.begin(), devs_.end(), [](const dev::Device& d) { return d.hidden; }));
}

QVariantList DeviceModel::problems() const
{
    QVariantList out;
    for (const auto& d : devs_)
        if (d.present && d.problem)
            out.push_back(QVariantMap{{u"id"_s, q(d.id)}, {u"name"_s, q(d.name)}, {u"code"_s, int(d.problem)},
                                      {u"text"_s, q(dev::problem_text(d.problem))}});
    return out;
}

const dev::Device* DeviceModel::find(const QString& id) const
{
    const int i = by_id_.value(id.toLower(), -1);
    return i < 0 ? nullptr : &devs_[std::size_t(i)];
}

QString DeviceModel::displayName(const QString& id) const
{
    const auto* d = find(id);
    return d ? q(d->name) : id;
}

int DeviceModel::indexOf(const QString& id) const
{
    for (int i = 0; i < int(rows_.size()); ++i) {
        const Row& r = rows_[std::size_t(i)];
        if (r.dev >= 0 && q(devs_[std::size_t(r.dev)].id).compare(id, Qt::CaseInsensitive) == 0) return i;
    }
    return -1;
}

void DeviceModel::toggle(const QString& key)
{
    if (toggled_.contains(key)) toggled_.remove(key);
    else toggled_.insert(key);
    rebuild();
}

void DeviceModel::expandAll(bool expanded)
{
    toggled_.clear();
    // Store the exceptions to each key's default so the request holds across reloads.
    for (const auto& r : rows_)
        if (r.children > 0 && defaultExpanded(r.key, r.problem) != expanded) toggled_.insert(r.key);
    if (mode_ == u"connection") {
        for (const auto& d : devs_) {
            const QString k = q(d.id);
            if (defaultExpanded(k, false) != expanded) toggled_.insert(k);
        }
    }
    rebuild();
}

bool DeviceModel::defaultExpanded(const QString& key, bool has_problem) const
{
    // By connection the whole tree is the point; by class, Device Manager's habit of
    // opening only the classes with a problem device is the useful one.
    const bool def = mode_ == u"connection" ? true : has_problem;
    return toggled_.contains(key) ? !def : def;
}

bool DeviceModel::visible(const dev::Device& d) const
{
    if (!show_hidden_ && (!d.present || d.hidden)) return false;
    return true;
}

bool DeviceModel::matches(const dev::Device& d) const
{
    if (problems_only_ && !(d.present && d.problem)) return false;
    const auto terms = filter_.split(u' ', Qt::SkipEmptyParts);
    for (const auto& t : terms) {
        auto has = [&](const std::wstring& s) { return q(s).contains(t, Qt::CaseInsensitive); };
        bool hit = has(d.name) || has(d.id) || has(d.class_name) || has(d.service) || has(d.manufacturer)
                || has(d.inf) || has(d.driver_provider);
        for (const auto& h : d.hardware_ids) hit = hit || has(h);
        if (!hit) return false;
    }
    return true;
}

void DeviceModel::rebuild()
{
    std::vector<Row> next;
    const bool flat = !filter_.trimmed().isEmpty() || problems_only_;
    auto by_name = [this](int a, int b) {
        return QString::compare(q(devs_[std::size_t(a)].name), q(devs_[std::size_t(b)].name), Qt::CaseInsensitive) < 0;
    };

    if (flat) {
        std::vector<int> hit;
        for (int i = 0; i < int(devs_.size()); ++i)
            if (visible(devs_[std::size_t(i)]) && matches(devs_[std::size_t(i)])) hit.push_back(i);
        std::sort(hit.begin(), hit.end(), by_name);
        for (int i : hit) next.push_back({q(devs_[std::size_t(i)].id), i, 0, 0, false, {}, false});
    } else if (mode_ == u"class") {
        std::map<QString, std::vector<int>> groups;
        std::map<QString, QString> labels;
        for (int i = 0; i < int(devs_.size()); ++i) {
            const auto& d = devs_[std::size_t(i)];
            if (!visible(d)) continue;
            const QString label = d.class_name.empty() ? u"other devices"_s : q(d.class_name);
            groups[label.toLower()].push_back(i);
            labels[label.toLower()] = label;
        }
        for (auto& [k, members] : groups) {
            std::sort(members.begin(), members.end(), by_name);
            Row h;
            h.key = u"class:"_s + k;
            h.label = labels[k];
            h.children = int(members.size());
            h.problem = std::any_of(members.begin(), members.end(),
                                    [this](int i) { return devs_[std::size_t(i)].present && devs_[std::size_t(i)].problem; });
            h.expanded = defaultExpanded(h.key, h.problem);
            next.push_back(h);
            if (!h.expanded) continue;
            for (int i : members) next.push_back({q(devs_[std::size_t(i)].id), i, 1, 0, false, {}, false});
        }
    } else {
        std::vector<int> idx;
        std::vector<dev::TreeInput> in;
        for (int i = 0; i < int(devs_.size()); ++i) {
            const auto& d = devs_[std::size_t(i)];
            if (!visible(d)) continue;
            idx.push_back(i);
            in.push_back({d.id, d.parent, d.name});
        }
        int skip_below = INT_MAX;
        for (const auto& s : dev::tree_order(in)) {
            if (s.depth > skip_below) continue;
            skip_below = INT_MAX;
            const int i = idx[std::size_t(s.index)];
            Row r{q(devs_[std::size_t(i)].id), i, s.depth, s.children, false, {}, false};
            r.expanded = s.children > 0 && defaultExpanded(r.key, false);
            if (s.children > 0 && !r.expanded) skip_below = s.depth;
            next.push_back(r);
        }
    }

    // Replace only the stretch that changed, so expanding a node or a device
    // arriving does not throw the list back to the top.
    const int on = int(rows_.size()), nn = int(next.size());
    int pre = 0;
    while (pre < on && pre < nn && rows_[std::size_t(pre)].key == next[std::size_t(pre)].key) ++pre;
    int suf = 0;
    while (suf < on - pre && suf < nn - pre
           && rows_[std::size_t(on - 1 - suf)].key == next[std::size_t(nn - 1 - suf)].key)
        ++suf;
    if (on - pre - suf > 0) {
        beginRemoveRows({}, pre, on - suf - 1);
        rows_.erase(rows_.begin() + pre, rows_.begin() + (on - suf));
        endRemoveRows();
    }
    if (nn - pre - suf > 0) {
        beginInsertRows({}, pre, nn - suf - 1);
        rows_.insert(rows_.begin() + pre, next.begin() + pre, next.begin() + (nn - suf));
        endInsertRows();
    }
    rows_ = std::move(next);
    if (!rows_.empty()) emit dataChanged(index(0), index(int(rows_.size()) - 1));
    if (on != nn) emit countChanged();
}

void DeviceModel::reload()
{
    if (busy_) { again_ = true; return; }
    busy_ = true;
    if (devs_.empty() && !loading_) { loading_ = true; emit loadingChanged(); }
    QPointer<DeviceModel> self(this);
    (void)QtConcurrent::run([self] {
        auto r = dev::enumerate(true);
        QString err = r ? QString() : q(r.error());
        std::vector<dev::Device> v = r ? std::move(*r) : std::vector<dev::Device>{};
        QMetaObject::invokeMethod(qApp, [self, v = std::move(v), err]() mutable {
            if (self) self->apply(std::move(v), err);
        });
    });
}

void DeviceModel::apply(std::vector<dev::Device> devs, QString err)
{
    busy_ = false;
    error_ = err;
    if (!devs.empty() || err.isEmpty()) {
        devs_ = std::move(devs);
        by_id_.clear();
        for (int i = 0; i < int(devs_.size()); ++i) by_id_.insert(q(devs_[std::size_t(i)].id).toLower(), i);
        rebuild();
        if (!selected_.isEmpty()) composeDetail();
        if (!packages_.empty()) composeStore();
    }
    if (loading_) { loading_ = false; emit loadingChanged(); }
    ++tick_;
    emit refreshed();
    if (again_) { again_ = false; reload(); }
}

void DeviceModel::onEvent(dev::Watcher::Kind k, const QString& id)
{
    if (k != dev::Watcher::Kind::Started) {
        const auto* d = find(id);
        recent_.prepend(QVariantMap{{u"t"_s, double(QDateTime::currentMSecsSinceEpoch())},
                                    {u"kind"_s, k == dev::Watcher::Kind::Arrived ? u"arrived"_s : u"removed"_s},
                                    {u"id"_s, id},
                                    {u"name"_s, d ? q(d->name) : QString()}});
        while (recent_.size() > kRecent) recent_.removeLast();
        emit recentChanged();
    }
    debounce_->start();
    if (id.compare(selected_, Qt::CaseInsensitive) == 0) QTimer::singleShot(600, this, &DeviceModel::reloadDetail);
}

QString DeviceModel::trustWord(const QString& path, QString* signer) const
{
    if (path.isEmpty()) return {};
    const auto t = trust_.lookup(path.toStdWString());
    if (signer) *signer = q(t.signer);
    switch (t.state) {
    case TrustState::Signed: return u"signed"_s;
    case TrustState::Unsigned: return u"unsigned"_s;
    case TrustState::Invalid: return u"invalid"_s;
    case TrustState::Unknown: break;
    }
    return {};
}

QVariantMap DeviceModel::general(const dev::Device& d) const
{
    QVariantList children;
    for (const auto& c : devs_)
        if (!c.parent.empty() && QString::compare(q(c.parent), q(d.id), Qt::CaseInsensitive) == 0)
            children.push_back(QVariantMap{{u"id"_s, q(c.id)}, {u"name"_s, q(c.name)}, {u"present"_s, c.present}});
    QStringList words;
    for (const auto& w : dev::status_words(d.status)) words << q(w);
    const auto* parent = d.parent.empty() ? nullptr : find(q(d.parent));
    return {
        {u"id"_s, q(d.id)},
        {u"name"_s, q(d.name)},
        {u"description"_s, q(d.description)},
        {u"cls"_s, q(d.class_name)},
        {u"classGuid"_s, q(d.class_guid)},
        {u"manufacturer"_s, q(d.manufacturer)},
        {u"location"_s, q(d.location)},
        {u"enumerator"_s, q(d.enumerator)},
        {u"service"_s, q(d.service)},
        {u"present"_s, d.present},
        {u"hidden"_s, d.hidden},
        {u"problem"_s, int(d.problem)},
        {u"problemText"_s, d.present ? q(dev::problem_text(d.problem)) : u"not connected"_s},
        {u"problemStatus"_s, d.problem_status ? u"0x"_s + QString::number(d.problem_status, 16).rightJustified(8, u'0') : QString()},
        {u"statusWords"_s, words},
        {u"disabled"_s, d.problem == CM_PROB_DISABLED},
        {u"canDisable"_s, (d.status & DN_DISABLEABLE) != 0},
        {u"driverVersion"_s, q(d.driver_version)},
        {u"driverDate"_s, q(d.driver_date)},
        {u"driverProvider"_s, q(d.driver_provider)},
        {u"inf"_s, q(d.inf)},
        {u"oem"_s, dev::is_oem_inf(d.inf)},
        {u"hardwareIds"_s, qlist(d.hardware_ids)},
        {u"lastArrival"_s, when(d.last_arrival)},
        {u"lastRemoval"_s, when(d.last_removal)},
        {u"parent"_s, q(d.parent)},
        {u"parentName"_s, parent ? q(parent->name) : QString()},
        {u"children"_s, children},
    };
}

void DeviceModel::reloadDetail()
{
    const quint64 gen = ++detail_gen_;
    raw_.reset();
    if (selected_.isEmpty()) {
        detail_.clear();
        detail_loading_ = false;
        emit detailChanged();
        return;
    }
    detail_loading_ = true;
    composeDetail();
    QPointer<DeviceModel> self(this);
    (void)QtConcurrent::run([self, gen, id = selected_.toStdWString()] {
        auto out = std::make_shared<Detail>();
        if (auto p = dev::properties(id)) out->props = std::move(*p); else out->props_error = q(p.error());
        if (auto r = dev::resources(id)) out->res = std::move(*r); else out->res_error = q(r.error());
        if (auto s = dev::driver_stack(id)) out->stack = std::move(*s); else out->stack_error = q(s.error());
        if (auto d = dev::installed_driver(id)) out->driver = std::move(*d); else out->driver_error = q(d.error());
        QMetaObject::invokeMethod(qApp, [self, gen, out] {
            if (!self || gen != self->detail_gen_) return;
            self->raw_ = out;
            self->detail_loading_ = false;
            for (const auto& e : out->stack.drivers) self->trust_.request(e.image);
            for (const auto& f : out->driver.files) self->trust_.request(f);
            self->composeDetail();
        });
    });
}

void DeviceModel::composeDetail()
{
    const auto* d = find(selected_);
    QVariantMap m = d ? general(*d) : QVariantMap{{u"id"_s, selected_}, {u"name"_s, selected_}, {u"gone"_s, true}};
    bool pending = false;
    if (raw_) {
        QVariantList props;
        for (const auto& p : raw_->props)
            props.push_back(QVariantMap{{u"name"_s, q(p.name)}, {u"category"_s, q(p.category)}, {u"value"_s, q(p.value)}});
        m.insert(u"properties"_s, props);
        QVariantList res;
        for (const auto& r : raw_->res)
            res.push_back(QVariantMap{{u"kind"_s, q(r.kind)}, {u"text"_s, q(r.text)}, {u"boot"_s, r.boot}});
        m.insert(u"resources"_s, res);
        QVariantList stack;
        for (const auto& e : raw_->stack.drivers) {
            QString signer;
            const QString img = q(e.image);
            const QString t = trustWord(img, &signer);
            if (t.isEmpty()) pending = true;
            stack.push_back(QVariantMap{{u"service"_s, q(e.service)}, {u"role"_s, q(e.role)}, {u"image"_s, img},
                                        {u"start"_s, start_word(e.start)}, {u"trust"_s, t}, {u"signer"_s, signer}});
        }
        m.insert(u"stack"_s, stack);
        m.insert(u"liveStack"_s, qlist(raw_->stack.live));
        const auto& dv = raw_->driver;
        m.insert(u"driver"_s, QVariantMap{{u"description"_s, q(dv.description)}, {u"provider"_s, q(dv.provider)},
                                          {u"manufacturer"_s, q(dv.manufacturer)}, {u"version"_s, q(dv.version)},
                                          {u"date"_s, q(dv.date)}, {u"infPath"_s, q(dv.inf_path)},
                                          {u"section"_s, q(dv.section)}});
        QVariantList files;
        int unsigned_files = 0;
        for (const auto& f : dv.files) {
            QString signer;
            const QString path = q(f);
            const QString t = trustWord(path, &signer);
            if (t.isEmpty()) pending = true;
            if (t == u"unsigned" || t == u"invalid") ++unsigned_files;
            files.push_back(QVariantMap{{u"path"_s, path}, {u"trust"_s, t}, {u"signer"_s, signer}});
        }
        m.insert(u"files"_s, files);
        m.insert(u"unsignedFiles"_s, unsigned_files);
        m.insert(u"propsError"_s, raw_->props_error);
        m.insert(u"resError"_s, raw_->res_error);
        m.insert(u"stackError"_s, raw_->stack_error);
        m.insert(u"driverError"_s, raw_->driver_error);
    }
    trust_pending_ = pending;
    detail_ = m;
    emit detailChanged();
}

void DeviceModel::reloadStore()
{
    if (store_loading_) return;
    store_loading_ = true;
    emit storeChanged();
    QPointer<DeviceModel> self(this);
    (void)QtConcurrent::run([self] {
        auto r = dev::driver_store();
        std::vector<dev::Package> v = r ? std::move(*r) : std::vector<dev::Package>{};
        QMetaObject::invokeMethod(qApp, [self, v = std::move(v)]() mutable {
            if (!self) return;
            self->packages_ = std::move(v);
            self->store_loading_ = false;
            for (const auto& p : self->packages_) if (!p.catalog.empty()) self->trust_.request(p.catalog);
            self->composeStore();
        });
    });
}

void DeviceModel::composeStore()
{
    QHash<QString, QVariantList> users;
    for (const auto& d : devs_)
        if (!d.inf.empty())
            users[q(d.inf).toLower()].push_back(QVariantMap{{u"id"_s, q(d.id)}, {u"name"_s, q(d.name)}, {u"present"_s, d.present}});
    QVariantList out;
    for (const auto& p : packages_) {
        QString signer;
        const QString cat = q(p.catalog);
        const auto u = users.value(q(p.inf));
        int live = 0;
        for (const auto& x : u) if (x.toMap().value(u"present"_s).toBool()) ++live;
        out.push_back(QVariantMap{
            {u"inf"_s, q(p.inf)}, {u"original"_s, q(p.original)}, {u"provider"_s, q(p.provider)},
            {u"cls"_s, q(p.class_name)}, {u"version"_s, q(p.version)}, {u"date"_s, q(p.date)},
            {u"catalog"_s, cat}, {u"storePath"_s, q(p.store_path)},
            {u"trust"_s, trustWord(cat, &signer)}, {u"signer"_s, signer},
            {u"users"_s, u}, {u"inUse"_s, live}, {u"used"_s, int(u.size())}});
    }
    store_ = out;
    emit storeChanged();
}
