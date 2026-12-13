// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/event_parse.hpp"

#include <atomic>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// Windows Event Log access over wevtapi. Every call here is blocking and meant
// for a worker thread. Records come back fully rendered: system values, a
// formatted message (template cached per provider/id/version) and event data.

namespace ring0::evt {

struct ChannelInfo {
    std::wstring name;
    bool enabled = false;
    int type = 0;                 // 0 admin, 1 operational, 2 analytic, 3 debug
    std::uint64_t records = 0;    // 0 when unknown or empty
};

// Stable storage for channel, provider and field names shared by every record.
std::wstring_view intern(std::wstring_view s);

std::expected<std::vector<ChannelInfo>, std::wstring> list_channels(bool with_counts);

// Last `window_ms` across the given channels, merged and sorted ascending by
// time, at most `max_events` (the newest are kept).
std::expected<std::vector<Record>, std::wstring> query_channels(const std::vector<std::wstring>& channels,
                                                                std::int64_t window_ms, std::size_t max_events,
                                                                const std::atomic<bool>* cancel = nullptr);

// Every event in an .evtx file (newest kept up to max_events), ascending.
// Providers not installed here fall back to the event data as the message.
std::expected<std::vector<Record>, std::wstring> query_file(const std::wstring& path, std::size_t max_events,
                                                            std::uint16_t source);

// One XPath query against a channel or a file. Ascending. Reusable by other
// views (service failure history, task run history).
std::expected<std::vector<Record>, std::wstring> query(const std::wstring& path, bool is_file, const std::wstring& xpath,
                                                       std::size_t max_events, std::uint16_t source = 0);

// Full XML of one record, fetched again by record id so the store does not
// have to keep XML for 200k events.
std::expected<std::wstring, std::wstring> event_xml(const std::wstring& path, bool is_file, std::uint64_t record_id);

// Writes an .evtx. With `file` empty the query spans `channels` (structured
// QueryList); otherwise it filters that one .evtx file.
std::expected<void, std::wstring> export_log(const std::vector<std::wstring>& channels, const std::wstring& file,
                                             const std::wstring& xpath, const std::wstring& target);

// Live tail of future events on the given channels. The wevtapi callback runs
// on a system thread and queues rendered records; `drain` hands them over.
class Subscription {
public:
    Subscription();
    ~Subscription();
    Subscription(const Subscription&) = delete;
    Subscription& operator=(const Subscription&) = delete;

    std::expected<void, std::wstring> start(const std::vector<std::wstring>& channels);
    void stop();
    bool running() const;
    std::vector<Record> drain();

    struct Impl;

private:
    std::unique_ptr<Impl> d_;
};

} // namespace ring0::evt
