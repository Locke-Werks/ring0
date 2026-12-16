// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/elevate.hpp"
#include "core/history.hpp"
#include "tui/app.hpp"

#include <ftxui/component/event.hpp>
#include <ftxui/component/screen_interactive.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

int main()
{
    SetConsoleOutputCP(CP_UTF8);

    ring0::History history;
    ring0::SamplerThread sampler(history, 1000);

    ring0::tui::AppState state{history};
    char ct[32] = {};
    if (const DWORD n = GetEnvironmentVariableA("COLORTERM", ct, sizeof ct); n > 0 && n < sizeof ct) {
        const std::string v = ct;
        state.truecolor = v == "truecolor" || v == "24bit";
    }
    // No elevation relaunch: over SSH there is no desktop to prompt on.
    if (!ring0::elevate::is_elevated())
        state.status = "not elevated: per-process disk/net, temperatures and service control unavailable";

    auto screen = ftxui::ScreenInteractive::Fullscreen();
    auto app = ring0::tui::make_app(state, screen.ExitLoopClosure());

    // The ticker waits on a condition variable so quitting wakes it at once
    // instead of after up to a second. It posts only under the lock, so once
    // `running` is cleared nothing touches the screen again; PostEvent itself
    // goes through FTXUI's thread-safe task queue.
    std::mutex m;
    std::condition_variable cv;
    bool running = true;
    std::thread ticker([&] {
        std::unique_lock lk(m);
        while (!cv.wait_for(lk, std::chrono::seconds(1), [&] { return !running; }))
            screen.PostEvent(ftxui::Event::Custom);
    });

    screen.Loop(app);

    {
        std::lock_guard lk(m);
        running = false;
    }
    cv.notify_all();
    ticker.join();
    return 0;
}
