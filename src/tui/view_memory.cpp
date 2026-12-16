// SPDX-License-Identifier: GPL-3.0-or-later
#include "tui/app.hpp"

#include <ftxui/dom/elements.hpp>

namespace ring0::tui {

ftxui::Component make_memory(AppState&)
{
    return ftxui::Renderer([] { return ftxui::text("memory") | ftxui::center | ftxui::flex; });
}

} // namespace ring0::tui
