// SPDX-License-Identifier: GPL-3.0-or-later
#include "tui/app.hpp"

#include <ftxui/component/event.hpp>
#include <ftxui/dom/elements.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#undef RGB  // wingdi macro shadows ftxui::Color::RGB

#include <cstdint>
#include <string>

#include "tui/model.hpp"

namespace ring0::tui {

using namespace ftxui;

Color accent(const AppState& s)
{
    return s.truecolor ? Color::RGB(0xd6, 0x26, 0x2a) : Color::Red;
}

namespace {

std::string hostname()
{
    wchar_t buf[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD n = MAX_COMPUTERNAME_LENGTH + 1;
    if (!GetComputerNameW(buf, &n)) return "?";
    return utf8(std::wstring_view(buf, n));
}

std::string uptime()
{
    const std::uint64_t s = GetTickCount64() / 1000;
    return "up " + std::to_string(s / 86400) + "d " + std::to_string(s / 3600 % 24) + "h";
}

class App : public ComponentBase {
public:
    App(AppState& st, std::function<void()> quit)
        : st_(st), quit_(std::move(quit)), host_(hostname())
    {
        views_ = Container::Tab({make_processes(st), make_memory(st), make_gpu(st), make_services(st)}, &st.tab);
        Add(views_);
    }

    Element OnRender() override
    {
        static constexpr const char* names[] = {"1 processes", "2 memory", "3 gpu", "4 services"};
        Elements tabs;
        for (int i = 0; i < 4; ++i) {
            Element t = text(std::string(" ") + names[i] + " ");
            if (i == st_.tab) t = t | bold | inverted | color(accent(st_));
            tabs.push_back(std::move(t));
        }
        tabs.push_back(filler());
        tabs.push_back(text("? help  q quit ") | dim);

        std::string age = "-";
        if (const auto snap = st_.history.latest()) {
            const std::uint64_t now = GetTickCount64();
            age = std::to_string(now > snap->tick_ms ? (now - snap->tick_ms) / 1000 : 0) + "s";
        }
        std::string line = host_ + "  " + uptime() + "  sample " + age + " ago";
        if (!st_.status.empty()) line += "  " + st_.status;

        Element body = vbox({
            hbox(std::move(tabs)),
            separator(),
            views_->Render() | flex | clear_under,
            separator(),
            text(std::move(line)) | dim | xflex,
        });
        if (st_.help) body = dbox({body, help_box() | center});
        if (st_.pending) body = dbox({body, prompt_box() | center});
        return body | size(WIDTH, GREATER_THAN, 0);
    }

    bool OnEvent(Event e) override
    {
        if (st_.pending) {
            if (e == Event::Custom) return false;
            // Mouse tracking is on, so over SSH a stray move, wheel tick or
            // terminal report must not dismiss the prompt. Only y, n and Esc count.
            if (e == Event::Character('y') || e == Event::Character('Y')) {
                auto act = std::move(*st_.pending);
                st_.pending.reset();
                st_.pending_prompt.clear();
                act();
            } else if (e == Event::Character('n') || e == Event::Character('N') || e == Event::Escape) {
                st_.pending.reset();
                st_.pending_prompt.clear();
            }
            return true;
        }
        // Views see the event first so a text field being edited keeps its keys.
        if (views_->OnEvent(e)) return true;
        if (e == Event::Character('q')) { quit_(); return true; }
        if (e == Event::Character('?')) { st_.help = !st_.help; return true; }
        if (st_.help && e == Event::Escape) { st_.help = false; return true; }
        if (e.is_character() && e.character().size() == 1) {
            const char c = e.character()[0];
            if (c >= '1' && c <= '4') { st_.tab = c - '1'; return true; }
        }
        return false;
    }

    bool Focusable() const override { return true; }

private:
    Element help_box() const
    {
        return vbox({
                   text("keys") | bold,
                   text("all views") | dim,
                   text("1-4     switch view"),
                   text("?       toggle this help (Esc closes)"),
                   text("q       quit"),
                   text("processes and services") | dim,
                   text("arrows  move, PgUp/PgDn/Home/End"),
                   text("/       filter, Esc or Enter to leave"),
                   text("processes") | dim,
                   text("s       next sort column"),
                   text("k       end selected process"),
                   text("services") | dim,
                   text("S       start selected service"),
                   text("T       stop selected service"),
                   text("R       restart selected service"),
                   text("prompts") | dim,
                   text("y       confirm, n or Esc cancels"),
               }) |
               border | clear_under;
    }

    Element prompt_box() const
    {
        return vbox({text(st_.pending_prompt) | bold, text("y to confirm, n or Esc to cancel") | dim}) |
               border | clear_under | color(accent(st_));
    }

    AppState& st_;
    std::function<void()> quit_;
    std::string host_;
    Component views_;
};

} // namespace

Component make_app(AppState& st, std::function<void()> quit)
{
    return std::make_shared<App>(st, std::move(quit));
}

} // namespace ring0::tui
