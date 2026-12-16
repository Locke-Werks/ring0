// SPDX-License-Identifier: GPL-3.0-or-later
#include "tui/app.hpp"

#include "tui/model.hpp"
#include "tui/model_svc.hpp"

#include <ftxui/component/event.hpp>
#include <ftxui/dom/elements.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace ring0::tui {

using namespace ftxui;

namespace {

// Everything the worker and the render thread both touch. The worker is the only
// caller of the SCM; the view only reads copies taken under the lock.
struct Shared {
    std::mutex m;
    std::condition_variable_any cv;
    std::vector<svc::Info> cfg;
    std::vector<svc::Status> live;
    std::uint64_t version = 0;
    bool loaded = false;
    std::string error;
    std::string message;
    bool message_new = false;
    // Dependents for a pending Stop prompt, looked up by the worker. ask_id
    // names the prompt they belong to, so a stale answer is never shown.
    std::uint64_t deps_id = 0;
    bool deps_ready = false;
    std::vector<std::wstring> deps;
    std::deque<std::function<void()>> tasks;
};

void work(std::stop_token stop, std::shared_ptr<Shared> sh)
{
    {
        auto r = svc::enumerate();
        std::lock_guard lk(sh->m);
        if (r) sh->cfg = std::move(*r);
        else sh->error = utf8(r.error());
        sh->loaded = true;
        ++sh->version;
    }
    while (!stop.stop_requested()) {
        std::deque<std::function<void()>> todo;
        {
            std::unique_lock lk(sh->m);
            sh->cv.wait_for(lk, stop, std::chrono::seconds(2), [&] { return !sh->tasks.empty(); });
            todo.swap(sh->tasks);
        }
        if (stop.stop_requested()) break;
        for (auto& t : todo) t();
        auto r = svc::enumerate_status();
        if (!r) continue;
        std::lock_guard lk(sh->m);
        sh->live = std::move(*r);
        ++sh->version;
    }
}

const char* op_name(SvcOp op)
{
    return op == SvcOp::Start ? "Start" : op == SvcOp::Stop ? "Stop" : "Restart";
}

class Services : public ComponentBase {
public:
    explicit Services(AppState& st) : st_(st), sh_(std::make_shared<Shared>()) {}

    Element OnRender() override
    {
        // The SCM is not touched until the view is first shown.
        if (!worker_.joinable()) worker_ = std::jthread(work, sh_);

        bool loaded;
        std::string error;
        refresh_rows(&loaded, &error);
        if (!loaded) return text("loading\xe2\x80\xa6") | center | flex;
        if (!error.empty()) return text("cannot read services: " + error) | center | flex;

        resolve_selection();

        const std::size_t height = view_height();
        if (sel_ < top_) top_ = sel_;
        if (sel_ >= top_ + height) top_ = sel_ + 1 - height;
        if (top_ + height > rows_.size()) top_ = rows_.size() > height ? rows_.size() - height : 0;

        Elements lines;
        lines.push_back(header());
        const std::size_t end = std::min(rows_.size(), top_ + height);
        for (std::size_t i = top_; i < end; ++i) lines.push_back(row(rows_[i], i == sel_));
        if (rows_.empty()) lines.push_back(text("no services match") | dim);

        std::string info = std::to_string(rows_.size()) + " services";
        if (editing_ || !filter_.empty()) info += "   filter: " + filter_ + (editing_ ? "_" : "");
        info += "   S start  T stop  R restart  / filter";

        return vbox({
            vbox(std::move(lines)) | flex | reflect(box_),
            text(std::move(info)) | dim,
        });
    }

    bool OnEvent(Event e) override
    {
        // Keys can arrive in a burst before the next render, so the rows an
        // action acts on must reflect the filter as it stands now.
        refresh_rows(nullptr, nullptr);
        resolve_selection();
        if (editing_) {
            if (e == Event::Return || e == Event::Escape) editing_ = false;
            else if (e == Event::Backspace) { if (!filter_.empty()) pop_utf8(filter_); }
            else if (e.is_character()) filter_ += e.character();
            else return false;
            sel_ = 0;
            top_ = 0;
            sel_key_.clear();
            return true;
        }

        const std::size_t page = std::max<std::size_t>(1, view_height() - 1);
        if (e == Event::ArrowDown) move(1);
        else if (e == Event::ArrowUp) move(-1);
        else if (e == Event::PageDown) move(static_cast<long>(page));
        else if (e == Event::PageUp) move(-static_cast<long>(page));
        else if (e == Event::Home) move(-static_cast<long>(rows_.size()));
        else if (e == Event::End) move(static_cast<long>(rows_.size()));
        else if (e == Event::Character('/')) editing_ = true;
        else if (e == Event::Character('S')) ask(SvcOp::Start);
        else if (e == Event::Character('T')) ask(SvcOp::Stop);
        else if (e == Event::Character('R')) ask(SvcOp::Restart);
        else return false;
        return true;
    }

    bool Focusable() const override { return true; }

private:
    void refresh_rows(bool* loaded_out, std::string* error_out)
    {
        std::lock_guard lk(sh_->m);
        if (loaded_out) *loaded_out = sh_->loaded;
        if (error_out) *error_out = sh_->error;
        if (sh_->message_new) {
            st_.status = sh_->message;
            sh_->message_new = false;
        }
        if (sh_->deps_ready && sh_->deps_id == ask_id_) {
            sh_->deps_ready = false;
            if (st_.pending && st_.pending_prompt == waiting_prompt_)
                st_.pending_prompt = svc_prompt(SvcOp::Stop, asked_, sh_->deps);
        }
        if (sh_->loaded && (version_ != sh_->version || filter_ != built_filter_)) {
            rows_ = svc_rows(sh_->cfg, sh_->live, filter_);
            version_ = sh_->version;
            built_filter_ = filter_;
        }
    }

    static void pop_utf8(std::string& s)
    {
        while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80) s.pop_back();
        if (!s.empty()) s.pop_back();
    }

    std::size_t view_height() const
    {
        const int h = box_.y_max - box_.y_min + 1 - 1; // minus the header line
        return h > 1 ? static_cast<std::size_t>(h) : 20;
    }

    // The selection follows the service, not the index, so a refresh that
    // reorders nothing visible never moves the cursor.
    void resolve_selection()
    {
        if (rows_.empty()) { sel_ = 0; return; }
        if (!sel_key_.empty()) {
            for (std::size_t i = 0; i < rows_.size(); ++i)
                if (rows_[i].key == sel_key_) { sel_ = i; return; }
        }
        sel_ = std::min(sel_, rows_.size() - 1);
        sel_key_ = rows_[sel_].key;
    }

    void move(long delta)
    {
        if (rows_.empty()) return;
        const long last = static_cast<long>(rows_.size()) - 1;
        const long next = std::clamp(static_cast<long>(sel_) + delta, 0L, last);
        sel_ = static_cast<std::size_t>(next);
        sel_key_ = rows_[sel_].key;
    }

    void ask(SvcOp op)
    {
        if (rows_.empty() || sel_ >= rows_.size()) return;
        const SvcRow r = rows_[sel_];
        std::shared_ptr<Shared> sh = sh_;
        st_.pending_prompt = svc_prompt(op, r, {});
        if (op == SvcOp::Stop) {
            // Listing dependents is an SCM call, so it runs on the worker and
            // the prompt is filled in when the answer comes back.
            st_.pending_prompt += " (checking dependents)";
            waiting_prompt_ = st_.pending_prompt;
            asked_ = r;
            const std::uint64_t id = ++ask_id_;
            {
                std::lock_guard lk(sh->m);
                sh->tasks.push_back([sh, id, key = r.key] {
                    auto deps = svc::dependents(key, true);
                    std::lock_guard lk2(sh->m);
                    sh->deps = std::move(deps);
                    sh->deps_id = id;
                    sh->deps_ready = true;
                });
            }
            sh->cv.notify_all();
        }
        st_.pending = [sh, op, r] {
            auto task = [sh, op, r] {
                svc::Result res;
                switch (op) {
                case SvcOp::Start: res = svc::start(r.key); break;
                case SvcOp::Stop: res = svc::stop(r.key, true, nullptr); break;
                case SvcOp::Restart: res = svc::restart(r.key); break;
                }
                std::string msg = std::string(op_name(op)) + " " + r.display + ": " +
                                  (res ? std::string("ok") : utf8(res.error()));
                std::lock_guard lk(sh->m);
                sh->message = std::move(msg);
                sh->message_new = true;
            };
            {
                std::lock_guard lk(sh->m);
                sh->tasks.push_back(std::move(task));
            }
            sh->cv.notify_all();
        };
    }

    Element header() const
    {
        return hbox({
                   text("service") | flex,
                   text("name") | size(WIDTH, EQUAL, 26),
                   text("state") | size(WIDTH, EQUAL, 10),
                   text("start") | size(WIDTH, EQUAL, 15),
                   text("pid") | size(WIDTH, EQUAL, 8),
               }) |
               bold | color(accent(st_));
    }

    Element row(const SvcRow& r, bool selected) const
    {
        Element state = text(fit(r.state, 9));
        if (r.state == "running") state = state | color(Color::Green);
        else if (r.state == "stopped") state = state | dim;
        Element e = hbox({
            text(fit(r.display, 200)) | flex,
            text(fit(r.name, 25)) | size(WIDTH, EQUAL, 26),
            std::move(state) | size(WIDTH, EQUAL, 10),
            text(fit(r.start, 14)) | size(WIDTH, EQUAL, 15),
            text(r.pid ? std::to_string(r.pid) : "-") | size(WIDTH, EQUAL, 8),
        });
        return selected ? e | inverted | bold : e;
    }

    AppState& st_;
    std::shared_ptr<Shared> sh_;
    std::jthread worker_;

    std::vector<SvcRow> rows_;
    std::uint64_t version_ = ~std::uint64_t{0};
    std::string filter_, built_filter_ = "\x01";
    bool editing_ = false;
    std::size_t sel_ = 0, top_ = 0;
    std::wstring sel_key_;
    Box box_;
    std::uint64_t ask_id_ = 0;
    SvcRow asked_;
    std::string waiting_prompt_;
};

} // namespace

Component make_services(AppState& st)
{
    return std::make_shared<Services>(st);
}

} // namespace ring0::tui
