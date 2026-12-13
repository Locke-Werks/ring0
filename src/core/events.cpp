// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/events.hpp"

#include <windows.h>
#include <objbase.h>
#include <sddl.h>
#include <winevt.h>

#include <algorithm>
#include <format>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <unordered_set>

namespace ring0::evt {
namespace {

std::wstring system_message(DWORD code)
{
    wchar_t* buf = nullptr;
    const DWORD n = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, 0, reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
    std::wstring msg;
    if (n && buf) {
        msg.assign(buf, n);
        while (!msg.empty() && (msg.back() == L'\r' || msg.back() == L'\n' || msg.back() == L' ')) msg.pop_back();
    }
    if (buf) LocalFree(buf);
    if (msg.empty()) msg = std::format(L"error {}", code);
    return msg;
}

std::unexpected<std::wstring> fail(std::wstring_view what, DWORD code)
{
    return std::unexpected(std::format(L"{}: {}", what, system_message(code)));
}

struct EvtCloser {
    void operator()(EVT_HANDLE h) const noexcept { if (h) EvtClose(h); }
};
using UniqueEvt = std::unique_ptr<std::remove_pointer_t<EVT_HANDLE>, EvtCloser>;

std::int64_t filetime_ms(ULONGLONG ft)
{
    return std::int64_t((ft - 116444736000000000ull) / 10000ull);
}

std::wstring hex_bytes(const BYTE* p, DWORD n)
{
    static constexpr wchar_t d[] = L"0123456789abcdef";
    std::wstring s;
    const DWORD cap = std::min<DWORD>(n, 256);
    s.reserve(cap * 2);
    for (DWORD i = 0; i < cap; ++i) {
        s += d[p[i] >> 4];
        s += d[p[i] & 0xf];
    }
    if (n > cap) s += L"...";
    return s;
}

std::wstring variant_text(const EVT_VARIANT& v)
{
    if (v.Type & EVT_VARIANT_TYPE_ARRAY) return std::format(L"[{} values]", v.Count);
    switch (v.Type & EVT_VARIANT_TYPE_MASK) {
    case EvtVarTypeNull: return {};
    case EvtVarTypeString: return v.StringVal ? std::wstring(v.StringVal) : std::wstring();
    case EvtVarTypeAnsiString: {
        if (!v.AnsiStringVal) return {};
        const int n = MultiByteToWideChar(CP_ACP, 0, v.AnsiStringVal, -1, nullptr, 0);
        std::wstring s(std::size_t(std::max(0, n)), L'\0');
        if (n > 0) MultiByteToWideChar(CP_ACP, 0, v.AnsiStringVal, -1, s.data(), n);
        while (!s.empty() && s.back() == L'\0') s.pop_back();
        return s;
    }
    case EvtVarTypeSByte: return std::to_wstring(int(v.SByteVal));
    case EvtVarTypeByte: return std::to_wstring(unsigned(v.ByteVal));
    case EvtVarTypeInt16: return std::to_wstring(int(v.Int16Val));
    case EvtVarTypeUInt16: return std::to_wstring(unsigned(v.UInt16Val));
    case EvtVarTypeInt32: return std::to_wstring(v.Int32Val);
    case EvtVarTypeUInt32: return std::to_wstring(v.UInt32Val);
    case EvtVarTypeInt64: return std::to_wstring(v.Int64Val);
    case EvtVarTypeUInt64: return std::to_wstring(v.UInt64Val);
    case EvtVarTypeSingle: return std::format(L"{}", v.SingleVal);
    case EvtVarTypeDouble: return std::format(L"{}", v.DoubleVal);
    case EvtVarTypeBoolean: return v.BooleanVal ? L"true" : L"false";
    case EvtVarTypeBinary: return v.BinaryVal ? hex_bytes(v.BinaryVal, v.Count) : std::wstring();
    case EvtVarTypeGuid: {
        if (!v.GuidVal) return {};
        wchar_t buf[64] = {};
        StringFromGUID2(*v.GuidVal, buf, 64);
        return buf;
    }
    case EvtVarTypeSizeT: return std::to_wstring(v.SizeTVal);
    case EvtVarTypeFileTime: return std::to_wstring(filetime_ms(v.FileTimeVal));
    case EvtVarTypeSysTime: {
        if (!v.SysTimeVal) return {};
        const SYSTEMTIME& t = *v.SysTimeVal;
        return std::format(L"{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:03}Z", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    }
    case EvtVarTypeSid: {
        if (!v.SidVal) return {};
        wchar_t* s = nullptr;
        std::wstring out;
        if (ConvertSidToStringSidW(v.SidVal, &s) && s) {
            out = s;
            LocalFree(s);
        }
        return out;
    }
    case EvtVarTypeHexInt32: return std::format(L"0x{:x}", v.UInt32Val);
    case EvtVarTypeHexInt64: return std::format(L"0x{:x}", v.UInt64Val);
    case EvtVarTypeEvtXml: return v.XmlVal ? std::wstring(v.XmlVal) : std::wstring();
    default: return {};
    }
}

// Render contexts are created once per thread: the subscription callback runs
// on pool threads and the initial query on a QtConcurrent worker.
struct Contexts {
    EVT_HANDLE sys = EvtCreateRenderContext(0, nullptr, EvtRenderContextSystem);
    EVT_HANDLE user = EvtCreateRenderContext(0, nullptr, EvtRenderContextUser);
    std::vector<BYTE> buf = std::vector<BYTE>(8192);
    std::vector<wchar_t> text = std::vector<wchar_t>(4096);
    ~Contexts()
    {
        if (sys) EvtClose(sys);
        if (user) EvtClose(user);
    }
};
Contexts& contexts()
{
    thread_local Contexts c;
    return c;
}

bool render_values(EVT_HANDLE ctx, EVT_HANDLE ev, std::vector<BYTE>& buf, DWORD& count)
{
    DWORD used = 0;
    count = 0;
    if (EvtRender(ctx, ev, EvtRenderEventValues, DWORD(buf.size()), buf.data(), &used, &count)) return true;
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) return false;
    buf.resize(used + 64);
    return EvtRender(ctx, ev, EvtRenderEventValues, DWORD(buf.size()), buf.data(), &used, &count) != FALSE;
}

std::optional<std::wstring> render_xml(EVT_HANDLE ev)
{
    DWORD used = 0, count = 0;
    std::vector<wchar_t> buf(4096);
    if (!EvtRender(nullptr, ev, EvtRenderEventXml, DWORD(buf.size() * sizeof(wchar_t)), buf.data(), &used, &count)) {
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) return std::nullopt;
        buf.resize(used / sizeof(wchar_t) + 16);
        if (!EvtRender(nullptr, ev, EvtRenderEventXml, DWORD(buf.size() * sizeof(wchar_t)), buf.data(), &used, &count))
            return std::nullopt;
    }
    return std::wstring(buf.data());
}

// Formats a message into `out`. Unresolved inserts still yield usable text, so
// those codes count as success.
bool format_message(EVT_HANDLE pub, EVT_HANDLE ev, DWORD msgid, DWORD flags, std::wstring& out)
{
    std::vector<wchar_t> buf(2048);
    DWORD used = 0;
    const auto ok_code = [](DWORD e) {
        return e == ERROR_EVT_UNRESOLVED_VALUE_INSERT || e == ERROR_EVT_UNRESOLVED_PARAMETER_INSERT ||
               e == ERROR_EVT_MAX_INSERTS_REACHED;
    };
    BOOL r = EvtFormatMessage(pub, ev, msgid, 0, nullptr, flags, DWORD(buf.size()), buf.data(), &used);
    DWORD e = r ? 0 : GetLastError();
    if (!r && e == ERROR_INSUFFICIENT_BUFFER) {
        buf.resize(used + 16);
        r = EvtFormatMessage(pub, ev, msgid, 0, nullptr, flags, DWORD(buf.size()), buf.data(), &used);
        e = r ? 0 : GetLastError();
    }
    if (!r && !ok_code(e)) return false;
    out.assign(buf.data());
    while (!out.empty() && std::iswspace(out.back())) out.pop_back();
    return true;
}

bool same_ignoring_space(std::wstring_view a, std::wstring_view b)
{
    std::size_t i = 0, j = 0;
    for (;;) {
        while (i < a.size() && std::iswspace(a[i])) ++i;
        while (j < b.size() && std::iswspace(b[j])) ++j;
        if (i == a.size() || j == b.size()) return i == a.size() && j == b.size();
        if (a[i++] != b[j++]) return false;
    }
}

// EvtFormatMessage is the slow part of reading a log. A message template is
// fetched once per (provider, id, version) and expanded against each event's
// values; the first instance is also formatted the slow way and compared, so
// a template that does not round-trip (parameter inserts, odd specs) is
// detected and that key keeps using the slow path.
class MessageCache {
public:
    std::wstring message(EVT_HANDLE ev, std::wstring_view provider, std::uint16_t id, std::uint8_t version,
                         std::uint16_t qualifiers, const std::vector<std::wstring>& values)
    {
        std::lock_guard lk(m_);
        EVT_HANDLE pub = publisher(provider);
        if (!pub) return {};
        std::wstring key(provider);
        key += std::format(L"|{}|{}", id, version);
        auto it = templates_.find(key);
        if (it == templates_.end()) {
            Entry e;
            std::wstring full;
            const bool have_full = format_message(pub, ev, 0, EvtFormatMessageEvent, full);
            const DWORD msgid = message_id(pub, provider, id, version, qualifiers);
            std::wstring tmpl;
            if (msgid != 0xFFFFFFFFu && format_message(pub, nullptr, msgid, EvtFormatMessageId, tmpl)) {
                e.tmpl = tmpl;
                e.trusted = have_full && same_ignoring_space(expand_template(tmpl, values), full);
            }
            e.formats = have_full;
            it = templates_.emplace(std::move(key), std::move(e)).first;
            if (have_full) return full;
            return it->second.tmpl ? expand_template(*it->second.tmpl, values) : std::wstring();
        }
        const Entry& e = it->second;
        if (e.trusted) return expand_template(*e.tmpl, values);
        if (e.formats) {
            std::wstring full;
            if (format_message(pub, ev, 0, EvtFormatMessageEvent, full)) return full;
        }
        return e.tmpl ? expand_template(*e.tmpl, values) : std::wstring();
    }

    ~MessageCache()
    {
        for (auto& [k, h] : pubs_)
            if (h) EvtClose(h);
    }

private:
    struct Entry {
        std::optional<std::wstring> tmpl;
        bool trusted = false;
        bool formats = false;
    };

    EVT_HANDLE publisher(std::wstring_view provider)
    {
        std::wstring key(provider);
        if (auto it = pubs_.find(key); it != pubs_.end()) return it->second;
        EVT_HANDLE h = EvtOpenPublisherMetadata(nullptr, key.c_str(), nullptr, 0, 0);
        pubs_.emplace(std::move(key), h);
        return h;
    }

    DWORD message_id(EVT_HANDLE pub, std::wstring_view provider, std::uint16_t id, std::uint8_t version, std::uint16_t qualifiers)
    {
        std::wstring key(provider);
        auto it = meta_.find(key);
        if (it == meta_.end()) {
            std::unordered_map<std::uint32_t, DWORD> map;
            if (UniqueEvt en{EvtOpenEventMetadataEnum(pub, 0)}) {
                std::vector<BYTE> buf(512);
                const auto prop = [&](EVT_HANDLE em, EVT_EVENT_METADATA_PROPERTY_ID pid) -> std::optional<DWORD> {
                    DWORD used = 0;
                    if (!EvtGetEventMetadataProperty(em, pid, 0, DWORD(buf.size()), reinterpret_cast<PEVT_VARIANT>(buf.data()), &used)) {
                        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) return std::nullopt;
                        buf.resize(used);
                        if (!EvtGetEventMetadataProperty(em, pid, 0, DWORD(buf.size()), reinterpret_cast<PEVT_VARIANT>(buf.data()), &used))
                            return std::nullopt;
                    }
                    return reinterpret_cast<PEVT_VARIANT>(buf.data())->UInt32Val;
                };
                while (EVT_HANDLE em = EvtNextEventMetadata(en.get(), 0)) {
                    const auto eid = prop(em, EventMetadataEventID);
                    const auto ver = prop(em, EventMetadataEventVersion);
                    const auto mid = prop(em, EventMetadataEventMessageID);
                    if (eid && ver && mid) map[((*eid & 0xFFFFu) << 8) | (*ver & 0xFFu)] = *mid;
                    EvtClose(em);
                }
            }
            it = meta_.emplace(std::move(key), std::move(map)).first;
        }
        if (auto m = it->second.find((std::uint32_t(id) << 8) | version); m != it->second.end()) return m->second;
        // Classic providers have no event metadata; their message id is the
        // full event id with qualifiers.
        return it->second.empty() ? ((DWORD(qualifiers) << 16) | id) : 0xFFFFFFFFu;
    }

    std::mutex m_;
    std::unordered_map<std::wstring, EVT_HANDLE> pubs_;
    std::unordered_map<std::wstring, std::unordered_map<std::uint32_t, DWORD>> meta_;
    std::unordered_map<std::wstring, Entry> templates_;
};

MessageCache& message_cache()
{
    static MessageCache c;
    return c;
}

Record render(EVT_HANDLE ev, std::uint16_t source, bool local_messages)
{
    Record r;
    r.source = source;
    Contexts& cx = contexts();
    DWORD count = 0;
    std::uint16_t qualifiers = 0;
    if (cx.sys && render_values(cx.sys, ev, cx.buf, count)) {
        const auto* v = reinterpret_cast<const EVT_VARIANT*>(cx.buf.data());
        const auto str = [&](int i) -> std::wstring_view {
            return (i < int(count) && (v[i].Type & EVT_VARIANT_TYPE_MASK) == EvtVarTypeString && v[i].StringVal) ? v[i].StringVal : L"";
        };
        const auto has = [&](int i) { return i < int(count) && v[i].Type != EvtVarTypeNull; };
        r.provider = intern(str(EvtSystemProviderName));
        r.channel = intern(str(EvtSystemChannel));
        if (has(EvtSystemEventID)) r.id = v[EvtSystemEventID].UInt16Val;
        if (has(EvtSystemQualifiers)) qualifiers = v[EvtSystemQualifiers].UInt16Val;
        if (has(EvtSystemLevel)) r.level = v[EvtSystemLevel].ByteVal;
        if (has(EvtSystemVersion)) r.version = v[EvtSystemVersion].ByteVal;
        if (has(EvtSystemTimeCreated)) r.t_ms = filetime_ms(v[EvtSystemTimeCreated].FileTimeVal);
        if (has(EvtSystemEventRecordId)) r.record_id = v[EvtSystemEventRecordId].UInt64Val;
        if (has(EvtSystemProcessID)) r.pid = v[EvtSystemProcessID].UInt32Val;
    }
    r.tag = classify(r.provider, r.id);

    std::vector<std::wstring> values;
    if (cx.user && render_values(cx.user, ev, cx.buf, count)) {
        const auto* v = reinterpret_cast<const EVT_VARIANT*>(cx.buf.data());
        values.reserve(count);
        for (DWORD i = 0; i < count; ++i) values.push_back(variant_text(v[i]));
    }

    // Names only come from the XML, which costs a second render, so it is paid
    // only for the events the crash and boot logic read by name.
    if (r.tag != Tag::None) {
        if (const auto xml = render_xml(ev)) {
            auto parsed = parse_event_xml(*xml);
            for (auto& [n, val] : parsed.data) r.data.push_back(Field{intern(n), std::move(val)});
        }
    }
    if (r.data.empty()) {
        r.data.reserve(values.size());
        for (const auto& val : values) r.data.push_back(Field{{}, val});
    }

    if (local_messages) r.message = message_cache().message(ev, r.provider, r.id, r.version, qualifiers, values);
    if (r.message.empty()) {
        // Provider not installed here (foreign .evtx) or no message: the data is the message.
        for (const auto& f : r.data) {
            if (f.value.empty()) continue;
            if (!r.message.empty()) r.message += L"; ";
            if (!f.name.empty()) {
                r.message += f.name;
                r.message += L": ";
            }
            r.message += f.value;
            if (r.message.size() > 600) break;
        }
    }
    r.fold = storm_key(r.provider, r.id, r.message);
    return r;
}

std::expected<void, std::wstring> run_query(EVT_HANDLE q, std::size_t max_events, std::uint16_t source,
                                            std::vector<Record>& out, const std::atomic<bool>* cancel)
{
    EVT_HANDLE evs[64];
    std::size_t taken = 0;
    for (;;) {
        DWORD ret = 0;
        if (!EvtNext(q, 64, evs, INFINITE, 0, &ret)) {
            const DWORD e = GetLastError();
            if (e == ERROR_NO_MORE_ITEMS) return {};
            return fail(L"read events", e);
        }
        for (DWORD i = 0; i < ret; ++i) {
            if (taken < max_events && !(cancel && cancel->load())) {
                out.push_back(render(evs[i], source, true));
                ++taken;
            }
            EvtClose(evs[i]);
        }
        if (taken >= max_events || (cancel && cancel->load())) return {};
    }
}

void sort_and_trim(std::vector<Record>& v, std::size_t max_events)
{
    std::stable_sort(v.begin(), v.end(), [](const Record& a, const Record& b) { return a.t_ms < b.t_ms; });
    if (v.size() > max_events) v.erase(v.begin(), v.end() - std::ptrdiff_t(max_events));
}

} // namespace

std::wstring_view intern(std::wstring_view s)
{
    static std::mutex m;
    static std::unordered_set<std::wstring> pool;
    if (s.empty()) return {};
    std::lock_guard lk(m);
    return *pool.emplace(s).first;
}

std::expected<std::vector<ChannelInfo>, std::wstring> list_channels(bool with_counts)
{
    UniqueEvt en{EvtOpenChannelEnum(nullptr, 0)};
    if (!en) return fail(L"enumerate channels", GetLastError());
    std::vector<ChannelInfo> out;
    std::vector<wchar_t> name(512);
    std::vector<BYTE> buf(256);
    for (;;) {
        DWORD used = 0;
        if (!EvtNextChannelPath(en.get(), DWORD(name.size()), name.data(), &used)) {
            const DWORD e = GetLastError();
            if (e == ERROR_NO_MORE_ITEMS) break;
            if (e == ERROR_INSUFFICIENT_BUFFER) {
                name.resize(used + 1);
                continue;
            }
            return fail(L"enumerate channels", e);
        }
        ChannelInfo ci;
        ci.name = name.data();
        if (UniqueEvt cfg{EvtOpenChannelConfig(nullptr, ci.name.c_str(), 0)}) {
            auto* v = reinterpret_cast<PEVT_VARIANT>(buf.data());
            if (EvtGetChannelConfigProperty(cfg.get(), EvtChannelConfigEnabled, 0, DWORD(buf.size()), v, &used))
                ci.enabled = v->BooleanVal != FALSE;
            if (EvtGetChannelConfigProperty(cfg.get(), EvtChannelConfigType, 0, DWORD(buf.size()), v, &used))
                ci.type = int(v->UInt32Val);
        }
        if (with_counts && ci.enabled && ci.type < 2) {
            if (UniqueEvt log{EvtOpenLog(nullptr, ci.name.c_str(), EvtOpenChannelPath)}) {
                auto* v = reinterpret_cast<PEVT_VARIANT>(buf.data());
                if (EvtGetLogInfo(log.get(), EvtLogNumberOfLogRecords, DWORD(buf.size()), v, &used) && v->Type != EvtVarTypeNull)
                    ci.records = v->UInt64Val;
            }
        }
        out.push_back(std::move(ci));
    }
    return out;
}

std::expected<std::vector<Record>, std::wstring> query_channels(const std::vector<std::wstring>& channels,
                                                                std::int64_t window_ms, std::size_t max_events,
                                                                const std::atomic<bool>* cancel)
{
    std::vector<Record> out;
    const std::wstring xpath = std::format(L"*[System[TimeCreated[timediff(@SystemTime) <= {}]]]", window_ms);
    std::wstring first_error;
    std::size_t ok = 0;
    for (const auto& ch : channels) {
        if (cancel && cancel->load()) break;
        UniqueEvt q{EvtQuery(nullptr, ch.c_str(), xpath.c_str(), EvtQueryChannelPath | EvtQueryReverseDirection | EvtQueryTolerateQueryErrors)};
        if (!q) {
            if (first_error.empty()) first_error = ch + L": " + system_message(GetLastError());
            continue;
        }
        if (auto r = run_query(q.get(), max_events, 0, out, cancel); !r) {
            if (first_error.empty()) first_error = ch + L": " + r.error();
            continue;
        }
        ++ok;
        // Keep the working set bounded while many channels are merged.
        if (out.size() > max_events * 2) sort_and_trim(out, max_events);
    }
    if (ok == 0 && !channels.empty() && !first_error.empty()) return std::unexpected(first_error);
    sort_and_trim(out, max_events);
    return out;
}

std::expected<std::vector<Record>, std::wstring> query_file(const std::wstring& path, std::size_t max_events, std::uint16_t source)
{
    return query(path, true, L"*", max_events, source);
}

std::expected<std::vector<Record>, std::wstring> query(const std::wstring& path, bool is_file, const std::wstring& xpath,
                                                       std::size_t max_events, std::uint16_t source)
{
    const DWORD flags = (is_file ? EvtQueryFilePath : EvtQueryChannelPath) | EvtQueryReverseDirection | EvtQueryTolerateQueryErrors;
    UniqueEvt q{EvtQuery(nullptr, path.c_str(), xpath.empty() ? L"*" : xpath.c_str(), flags)};
    if (!q) return fail(is_file ? L"open log file" : L"query channel", GetLastError());
    std::vector<Record> out;
    if (auto r = run_query(q.get(), max_events, source, out, nullptr); !r) return std::unexpected(r.error());
    sort_and_trim(out, max_events);
    return out;
}

std::expected<std::wstring, std::wstring> event_xml(const std::wstring& path, bool is_file, std::uint64_t record_id)
{
    const std::wstring xpath = std::format(L"*[System[EventRecordID={}]]", record_id);
    UniqueEvt q{EvtQuery(nullptr, path.c_str(), xpath.c_str(), is_file ? EvtQueryFilePath : EvtQueryChannelPath)};
    if (!q) return fail(L"query event", GetLastError());
    EVT_HANDLE ev = nullptr;
    DWORD ret = 0;
    if (!EvtNext(q.get(), 1, &ev, INFINITE, 0, &ret) || ret == 0) {
        const DWORD e = GetLastError();
        return fail(L"read event", e == ERROR_SUCCESS ? ERROR_NOT_FOUND : e);
    }
    UniqueEvt hold{ev};
    auto xml = render_xml(ev);
    if (!xml) return fail(L"render event", GetLastError());
    return *xml;
}

std::expected<void, std::wstring> export_log(const std::vector<std::wstring>& channels, const std::wstring& file,
                                             const std::wstring& xpath, const std::wstring& target)
{
    // EvtExportLog refuses to overwrite; the save dialog already confirmed.
    DeleteFileW(target.c_str());
    BOOL ok;
    if (file.empty()) {
        const std::wstring q = build_query_list(channels, xpath);
        ok = EvtExportLog(nullptr, nullptr, q.c_str(), target.c_str(), EvtExportLogChannelPath | EvtExportLogTolerateQueryErrors);
    } else {
        ok = EvtExportLog(nullptr, file.c_str(), xpath.c_str(), target.c_str(), EvtExportLogFilePath | EvtExportLogTolerateQueryErrors);
    }
    if (!ok) return fail(L"export", GetLastError());
    return {};
}

// ---------------------------------------------------------------------------

struct Subscription::Impl {
    std::mutex m;
    std::vector<Record> queue;
    std::vector<EVT_HANDLE> subs;

    static DWORD WINAPI callback(EVT_SUBSCRIBE_NOTIFY_ACTION action, PVOID ctx, EVT_HANDLE ev)
    {
        auto* self = static_cast<Impl*>(ctx);
        if (action != EvtSubscribeActionDeliver || !ev) return 0;
        Record r = render(ev, 0, true);
        std::lock_guard lk(self->m);
        // If nobody drains (view hidden for hours), drop rather than grow without bound.
        if (self->queue.size() < 100000) self->queue.push_back(std::move(r));
        return 0;
    }
};

Subscription::Subscription() : d_(std::make_unique<Impl>()) {}
Subscription::~Subscription() { stop(); }

std::expected<void, std::wstring> Subscription::start(const std::vector<std::wstring>& channels)
{
    stop();
    // A QueryList with hundreds of Select elements is rejected, so subscribe in chunks.
    constexpr std::size_t chunk = 128;
    std::wstring first_error;
    for (std::size_t i = 0; i < channels.size(); i += chunk) {
        const std::span<const std::wstring> part(channels.data() + i, std::min(chunk, channels.size() - i));
        const std::wstring q = build_query_list(part, L"*");
        EVT_HANDLE h = EvtSubscribe(nullptr, nullptr, nullptr, q.c_str(), nullptr, d_.get(), &Impl::callback,
                                    EvtSubscribeToFutureEvents | EvtSubscribeTolerateQueryErrors);
        if (h) d_->subs.push_back(h);
        else if (first_error.empty()) first_error = system_message(GetLastError());
    }
    if (d_->subs.empty() && !channels.empty()) return std::unexpected(L"subscribe: " + first_error);
    return {};
}

void Subscription::stop()
{
    // EvtClose on a subscription waits for in-flight callbacks.
    for (EVT_HANDLE h : d_->subs) EvtClose(h);
    d_->subs.clear();
}

bool Subscription::running() const { return !d_->subs.empty(); }

std::vector<Record> Subscription::drain()
{
    std::lock_guard lk(d_->m);
    std::vector<Record> out;
    out.swap(d_->queue);
    return out;
}

} // namespace ring0::evt
