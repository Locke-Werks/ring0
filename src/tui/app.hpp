// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/history.hpp"

#include <ftxui/component/component.hpp>

#include <functional>
#include <optional>
#include <string>

namespace ring0::tui {

struct AppState {
    History& history;
    int tab = 0;                                  // 0 processes, 1 memory, 2 gpu, 3 services
    std::string status;
    bool help = false;
    std::optional<std::function<void()>> pending; // runs on y
    std::string pending_prompt;
    bool truecolor = false;
};

ftxui::Component make_processes(AppState&);
ftxui::Component make_memory(AppState&);
ftxui::Component make_gpu(AppState&);
ftxui::Component make_services(AppState&);

// Accent colour: 24-bit #d6262a when the terminal advertises it, else 16-colour red.
ftxui::Color accent(const AppState&);

ftxui::Component make_app(AppState&, std::function<void()> quit);

} // namespace ring0::tui
