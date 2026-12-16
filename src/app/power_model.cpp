// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/power_model.hpp"

#include <QGuiApplication>
#include <QPointer>
#include <QTimer>
#include <QtConcurrent/QtConcurrentRun>

#include <cmath>

using namespace ring0;
using namespace Qt::StringLiterals;

namespace {

QString qs(const std::wstring& s) { return QString::fromStdWString(s); }
QString qs(std::wstring_view s) { return QString::fromWCharArray(s.data(), qsizetype(s.size())); }
QString gtext(const power::Guid& g) { return qs(power::guid_text(g)); }

QVariantMap setting_map(const power::Setting& s)
{
    QVariantList options;
    for (const auto& o : s.shape.options)
        options << QVariantMap{{u"value"_s, double(o.value)}, {u"name"_s, qs(power::lower(o.name))},
                               {u"description"_s, qs(o.description)}};
    return {
        {u"sub"_s, gtext(s.subgroup)},
        {u"id"_s, gtext(s.id)},
        {u"name"_s, qs(power::lower(s.name))},
        {u"description"_s, qs(s.description)},
        {u"hidden"_s, s.hidden},
        {u"range"_s, s.shape.range},
        {u"min"_s, double(s.shape.min)},
        {u"max"_s, double(s.shape.max)},
        {u"inc"_s, double(s.shape.increment)},
        {u"units"_s, qs(power::lower(s.shape.units))},
        {u"options"_s, options},
        {u"hasValue"_s, s.has_value},
        {u"ac"_s, double(s.ac)},
        {u"dc"_s, double(s.dc)},
        {u"acText"_s, qs(power::format_value(s.shape, s.ac))},
        {u"dcText"_s, qs(power::format_value(s.shape, s.dc))},
    };
}

struct SystemLoad {
    std::vector<power::Scheme> schemes;
    std::optional<power::Guid> active;
    power::Overlay overlay = power::Overlay::Unknown;
    bool overlay_supported = false;
    power::System system;
    std::vector<power::Setting> buttons;
    std::vector<power::WakeDevice> wake_devices;
    std::vector<power::WakeTimer> wake_timers;
    std::vector<power::KeyValue> last_wake;
    std::vector<power::Request> requests;
    std::vector<power::Battery> batteries;
    QString error;
};

// Lid, power button, sleep button and the start menu power button, in the
// order the stock panel lists them.
constexpr std::wstring_view kButtonsGroup = L"4f971e89-eebd-4455-a8de-9e59040e7347";
constexpr std::wstring_view kButtons[] = {
    L"5ca83367-6e45-459f-a27b-476b1d01c936",
    L"7648efa3-dd9c-4e3e-b566-50f929386280",
    L"96996bc0-ad50-47ec-923b-6f41874dd9eb",
    L"a7066653-8d6c-40a8-910e-a1f54b84c7e5",
};

SystemLoad load_system()
{
    SystemLoad l;
    l.schemes = power::schemes();
    l.active = power::active_scheme();
    l.overlay_supported = power::overlay_supported();
    l.overlay = power::overlay();
    l.system = power::system_state();
    if (l.active) {
        for (auto& g : power::tree(*l.active)) {
            if (power::guid_text(g.id) != kButtonsGroup) continue;
            for (auto id : kButtons)
                for (auto& s : g.settings)
                    if (power::guid_text(s.id) == id) l.buttons.push_back(s);
        }
    }
    l.wake_devices = power::wake_devices();
    QStringList errors;
    if (auto t = power::wake_timers()) l.wake_timers = std::move(*t);
    else errors << u"wake timers: "_s + qs(t.error());
    if (auto w = power::last_wake()) l.last_wake = std::move(*w);
    else errors << u"last wake: "_s + qs(w.error());
    if (auto r = power::requests()) l.requests = std::move(*r);
    else errors << u"requests: "_s + qs(r.error());
    l.batteries = power::batteries();
    l.error = errors.join(u"; "_s);
    return l;
}

} // namespace

PowerModel* PowerModel::instance()
{
    static auto* self = new PowerModel;
    return self;
}

PowerModel* PowerModel::create(QQmlEngine*, QJSEngine*)
{
    auto* self = instance();
    QJSEngine::setObjectOwnership(self, QJSEngine::CppOwnership);
    return self;
}

PowerModel::PowerModel(QObject* parent) : QObject(parent)
{
    auto* t = new QTimer(this);
    connect(t, &QTimer::timeout, this, [this] { if (live_) reloadSystem(); });
    t->start(10000);
}

void PowerModel::setLive(bool on)
{
    if (live_ == on) return;
    live_ = on;
    emit liveChanged();
    if (on) {
        reloadSystem();
        if (tree_.empty()) reload();
    }
}

void PowerModel::setScheme(const QString& id)
{
    if (id == scheme_) return;
    scheme_ = id;
    emit schemeChanged();
    reload();
}

void PowerModel::setFilter(const QString& f)
{
    if (f == filter_) return;
    filter_ = f;
    emit filterChanged();
    rebuild();
}

void PowerModel::setHiddenOnly(bool on)
{
    if (on == hidden_only_) return;
    hidden_only_ = on;
    emit filterChanged();
    rebuild();
}

void PowerModel::reload()
{
    if (loading_) { reload_queued_ = true; return; }
    QString want = scheme_;
    if (want.isEmpty()) {
        if (const auto a = power::active_scheme()) want = gtext(*a);
        if (want.isEmpty()) return;
        scheme_ = want;
        emit schemeChanged();
    }
    const auto id = power::parse_guid(want.toStdWString());
    if (!id) return;
    loading_ = true;
    emit loadingChanged();
    QPointer<PowerModel> self(this);
    (void)QtConcurrent::run([self, want, g = *id] {
        auto t = power::tree(g);
        QMetaObject::invokeMethod(qApp, [self, want, t = std::move(t)]() mutable {
            if (!self) return;
            self->loading_ = false;
            emit self->loadingChanged();
            self->applyTree(want, std::move(t));
            if (self->reload_queued_) { self->reload_queued_ = false; self->reload(); }
        });
    });
}

void PowerModel::applyTree(const QString& scheme, std::vector<power::Subgroup> tree)
{
    if (scheme != scheme_) return;   // the user moved on while this loaded
    tree_ = std::move(tree);
    shapes_.clear();
    setting_count_ = hidden_count_ = 0;
    for (const auto& g : tree_)
        for (const auto& s : g.settings) {
            shapes_.insert(gtext(s.subgroup) + u'/' + gtext(s.id), s.shape);
            ++setting_count_;
            hidden_count_ += s.hidden;
        }
    rebuild();
}

void PowerModel::rebuild()
{
    const QString f = filter_.trimmed().toLower();
    groups_.clear();
    shown_count_ = 0;
    for (const auto& g : tree_) {
        const QString gname = qs(power::lower(g.name));
        const bool group_hit = !f.isEmpty() && gname.contains(f);
        QVariantList settings;
        for (const auto& s : g.settings) {
            if (hidden_only_ && !s.hidden) continue;
            if (!f.isEmpty() && !group_hit) {
                const QString hay = qs(s.name).toLower() + u' ' + qs(s.description).toLower() + u' ' + gtext(s.id);
                if (!hay.contains(f)) continue;
            }
            settings << setting_map(s);
        }
        if (settings.isEmpty()) continue;
        shown_count_ += int(settings.size());
        groups_ << QVariantMap{{u"id"_s, gtext(g.id)}, {u"name"_s, gname}, {u"description"_s, qs(g.description)},
                               {u"hidden"_s, g.hidden}, {u"settings"_s, settings}};
    }
    emit treeChanged();
}

void PowerModel::reloadSystem()
{
    if (system_busy_) return;
    system_busy_ = true;
    QPointer<PowerModel> self(this);
    (void)QtConcurrent::run([self] {
        auto l = load_system();
        QMetaObject::invokeMethod(qApp, [self, l = std::move(l)]() mutable {
            if (!self) return;
            auto* m = self.data();
            m->system_busy_ = false;

            QVariantList schemes;
            for (const auto& s : l.schemes)
                schemes << QVariantMap{{u"id"_s, gtext(s.id)}, {u"name"_s, qs(power::lower(s.name))},
                                       {u"description"_s, qs(s.description)}, {u"active"_s, s.active},
                                       {u"builtin"_s, !power::known_name(power::guid_text(s.id)).empty()}};
            const QString active = l.active ? gtext(*l.active) : QString();
            if (schemes != m->schemes_ || active != m->active_) {
                const bool active_moved = active != m->active_;
                m->schemes_ = schemes;
                m->active_ = active;
                emit m->schemesChanged();
                // The browsed plan was deleted elsewhere: fall back to the active one.
                bool exists = false;
                for (const auto& s : l.schemes) if (gtext(s.id) == m->scheme_) exists = true;
                if (!exists && !active.isEmpty()) m->setScheme(active);
                else if (active_moved && m->scheme_ == active) m->reload();
            }

            const auto& s = l.system;
            QVariantList states;
            for (const auto& st : s.sleep_states)
                states << QVariantMap{{u"name"_s, qs(power::lower(st.name))}, {u"available"_s, st.available},
                                      {u"reason"_s, qs(st.reason)}};
            m->system_ = {
                {u"hibernate"_s, s.hibernate_enabled},
                {u"hiberType"_s, qs(s.hiberfile_type)},
                {u"fastStartup"_s, s.fast_startup},
                {u"modernStandby"_s, s.modern_standby},
                {u"lid"_s, s.lid_present},
                {u"onAc"_s, s.on_ac},
                {u"sleepStates"_s, states},
            };
            m->buttons_.clear();
            for (const auto& b : l.buttons) m->buttons_ << setting_map(b);
            for (const auto& b : l.buttons) m->shapes_.insert(gtext(b.subgroup) + u'/' + gtext(b.id), b.shape);
            m->overlay_ = qs(power::overlay_key(l.overlay));
            m->overlay_supported_ = l.overlay_supported;
            m->wake_devices_.clear();
            for (const auto& d : l.wake_devices)
                m->wake_devices_ << QVariantMap{{u"name"_s, qs(d.name)}, {u"armed"_s, d.armed}};
            m->wake_timers_.clear();
            for (const auto& t : l.wake_timers)
                m->wake_timers_ << QVariantMap{{u"owner"_s, qs(t.owner)}, {u"expires"_s, qs(t.expires)},
                                               {u"reason"_s, qs(t.reason)}};
            m->last_wake_.clear();
            for (const auto& kv : l.last_wake)
                m->last_wake_ << QVariantMap{{u"key"_s, qs(kv.key)}, {u"value"_s, qs(kv.value)}};
            m->requests_.clear();
            for (const auto& r : l.requests)
                m->requests_ << QVariantMap{{u"category"_s, qs(r.category)}, {u"kind"_s, qs(r.kind)},
                                            {u"name"_s, qs(r.name)}, {u"reason"_s, qs(r.reason)}};
            m->batteries_.clear();
            for (const auto& b : l.batteries) {
                const auto h = power::battery_health(b.design_mwh, b.full_mwh, b.relative);
                const auto left = power::minutes_left(b.remaining_mwh, b.rate_mw);
                m->batteries_ << QVariantMap{
                    {u"name"_s, qs(b.name)}, {u"manufacturer"_s, qs(b.manufacturer)}, {u"chemistry"_s, qs(b.chemistry)},
                    {u"design"_s, qs(power::energy_text(b.design_mwh))}, {u"full"_s, qs(power::energy_text(b.full_mwh))},
                    {u"remaining"_s, qs(power::energy_text(b.remaining_mwh))},
                    {u"health"_s, h.percent}, {u"wear"_s, h.wear}, {u"verdict"_s, qs(h.verdict)},
                    {u"cycles"_s, double(b.cycles)}, {u"rateW"_s, double(b.rate_mw) / 1000.0},
                    {u"voltage"_s, double(b.voltage_mv) / 1000.0}, {u"charging"_s, b.charging},
                    {u"online"_s, b.on_line}, {u"minutesLeft"_s, left ? double(*left) : -1.0}};
            }
            m->report_error_ = l.error;
            emit m->systemChanged();
        });
    });
}

QString PowerModel::schemeName(const QString& id) const
{
    for (const auto& v : schemes_) {
        const auto m = v.toMap();
        if (m.value(u"id"_s).toString() == id) return m.value(u"name"_s).toString();
    }
    return id;
}

double PowerModel::snap(const QString& subgroup, const QString& setting, double value) const
{
    const auto it = shapes_.constFind(subgroup + u'/' + setting);
    if (it == shapes_.cend() || !std::isfinite(value)) return value;
    return double(power::snap(*it, std::int64_t(std::llround(value))));
}

QString PowerModel::format(const QString& subgroup, const QString& setting, double value) const
{
    const auto it = shapes_.constFind(subgroup + u'/' + setting);
    if (it == shapes_.cend() || value < 0) return QString::number(value);
    return qs(power::format_value(*it, std::uint32_t(value)));
}
