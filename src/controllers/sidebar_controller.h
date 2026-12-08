#pragma once

#include "app-window.h"
#include "core/settings/sidebar_preferences.h"

#include <functional>

namespace slidal
{

class SidebarController
{
  public:
    using Save = std::function<void(const SidebarPreferences &)>;
    SidebarController(slint::ComponentHandle<AppWindow> window, SidebarPreferences preferences, Save save);

  private:
    void move(const SidebarEntry &source, const SidebarEntry &target, bool after);
    void changed();

    slint::ComponentHandle<AppWindow> window_;
    SidebarPreferences preferences_;
    Save save_;
};

} // namespace slidal
