// SPDX-License-Identifier: GPL-3.0-or-later
#include "tui/app.hpp"

#include <ftxui/dom/elements.hpp>

namespace ring0::tui {

ftxui::Component make_services(AppState&)
{
    return ftxui::Renderer([] { return ftxui::text("services") | ftxui::center | ftxui::flex; });
}

} // namespace ring0::tui
