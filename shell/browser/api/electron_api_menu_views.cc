// Copyright (c) 2014 GitHub, Inc.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#include "shell/browser/api/electron_api_menu_views.h"

#include <memory>
#include <utility>
#include <vector>

#include "gin/persistent.h"
#include "shell/browser/api/electron_api_base_window.h"
#include "shell/browser/api/electron_api_web_frame_main.h"
#include "shell/browser/native_window_views.h"
#include "shell/common/callback_util.h"
#include "ui/display/screen.h"
#include "v8/include/cppgc/allocation.h"
#include "v8/include/v8-cppgc.h"

#if BUILDFLAG(IS_WIN)
#include "base/task/sequenced_task_runner.h"
#include "shell/browser/ui/win/native_popup_menu.h"
#include "ui/display/win/screen_win.h"
#endif

using views::MenuRunner;

namespace electron::api {

MenuViews::MenuViews(gin::Arguments* args) : Menu(args) {}

MenuViews::~MenuViews() = default;

void MenuViews::Trace(cppgc::Visitor* visitor) const {
  Menu::Trace(visitor);
  visitor->Trace(weak_cell_factory_);
}

void MenuViews::PopupAt(BaseWindow* window,
                        std::optional<WebFrameMain*> frame,
                        int x,
                        int y,
                        int positioning_item,
                        ui::mojom::MenuSourceType source_type,
                        PopupStyle style,
                        base::OnceClosure callback) {
  NativeWindow* native_window = window->window();
  if (!native_window)
    return;

  // (-1, -1) means showing on mouse location.
  gfx::Point location;
  if (x == -1 || y == -1) {
    location = display::Screen::Get()->GetCursorScreenPoint();
  } else {
    gfx::Point origin = native_window->GetContentBounds().origin();
    location = gfx::Point(origin.x() + x, origin.y() + y);
  }

  int flags = MenuRunner::CONTEXT_MENU | MenuRunner::HAS_MNEMONICS;

  // Make sure the Menu object would not be garbage-collected until the callback
  // has run.
  base::OnceClosure callback_with_ref = BindSelfToClosure(std::move(callback));

  int32_t window_id = window->weak_map_id();
  v8::Isolate* isolate = v8::Isolate::GetCurrent();

#if BUILDFLAG(IS_WIN)
  if (style == PopupStyle::kNative) {
    // A Win32 popup menu runs a nested message loop until it closes, so show
    // it from a task of its own, as the macOS implementation does.
    ++pending_native_popups_;
    auto popup =
        base::BindOnce(&MenuViews::PopupNativeOnUI,
                       gin::WrapPersistent(weak_cell_factory_.GetWeakCell(
                           isolate->GetCppHeap()->GetAllocationHandle())),
                       native_window->GetWeakPtr(), window_id,
                       display::win::GetScreenWin()->DIPToScreenPoint(location),
                       std::move(callback_with_ref));
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(FROM_HERE,
                                                             std::move(popup));
    return;
  }
#endif

  // Show the menu.
  //
  // Note that while views::MenuRunner accepts RepeatingCallback as close
  // callback, it is fine passing OnceCallback to it because we reset the
  // menu runner immediately when the menu is closed.
  auto close_callback = electron::AdaptCallbackForRepeating(
      base::BindOnce(&MenuViews::OnClosed,
                     gin::WrapPersistent(weak_cell_factory_.GetWeakCell(
                         isolate->GetCppHeap()->GetAllocationHandle())),
                     window_id, std::move(callback_with_ref)));
  auto runner = std::make_unique<MenuRunner>(model(), flags, close_callback);
  auto* const runner_ptr = runner.get();
  menu_runners_[window_id] = std::move(runner);
  runner_ptr->RunMenuAt(native_window->widget(), nullptr,
                        gfx::Rect{location, gfx::Size{}},
                        views::MenuAnchorPosition::kTopLeft, source_type);

  // MenuRunner silently no-ops if another menu is active and never runs the
  // close callback; treat that as an immediate close so nothing leaks.
  if (auto iter = menu_runners_.find(window_id);
      iter != menu_runners_.end() && iter->second.get() == runner_ptr &&
      !runner_ptr->IsRunning()) {
    close_callback.Run();
  }
}

void MenuViews::ClosePopupAt(int32_t window_id) {
#if BUILDFLAG(IS_WIN)
  // A native menu opens from a task, so close it from one too; the task runs
  // in the menu's nested message loop.
  if (pending_native_popups_ > 0 || !native_popups_.empty()) {
    v8::Isolate* isolate = v8::Isolate::GetCurrent();
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(&MenuViews::ClosePopupNativeOnUI,
                       gin::WrapPersistent(weak_cell_factory_.GetWeakCell(
                           isolate->GetCppHeap()->GetAllocationHandle())),
                       window_id));
  }
#endif

  if (auto iter = menu_runners_.find(window_id); iter != menu_runners_.end()) {
    // Close the runner for the window.
    iter->second->Cancel();
    return;
  }

  if (window_id == -1) {
    // When -1 is passed in, close all opened runners.
    // Note: `Cancel()` invalidaes iters, so move() to a temp before looping
    auto tmp = std::move(menu_runners_);
    for (auto& [id, runner] : tmp)
      runner->Cancel();
  }
}

void MenuViews::OnClosed(int32_t window_id, base::OnceClosure callback) {
  menu_runners_.erase(window_id);
  std::move(callback).Run();
}

#if BUILDFLAG(IS_WIN)
void MenuViews::PopupNativeOnUI(
    const base::WeakPtr<NativeWindow>& native_window,
    int32_t window_id,
    const gfx::Point& screen_point,
    base::OnceClosure callback) {
  if (auto iter = native_popups_.find(window_id);
      iter != native_popups_.end()) {
    // The window's previous menu is still open, and this task is running in
    // its nested message loop. Close it and show this menu once it has gone,
    // as showing a menu with the default style replaces the one before it.
    iter->second->Cancel();
    v8::Isolate* isolate = v8::Isolate::GetCurrent();
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(&MenuViews::PopupNativeOnUI,
                       gin::WrapPersistent(weak_cell_factory_.GetWeakCell(
                           isolate->GetCppHeap()->GetAllocationHandle())),
                       native_window, window_id, screen_point,
                       std::move(callback)));
    return;
  }

  --pending_native_popups_;
  if (native_window) {
    // |callback| keeps this object alive while the menu is open.
    auto popup = std::make_unique<NativePopupMenu>(model());
    auto* const popup_ptr = popup.get();
    native_popups_[window_id] = std::move(popup);
    popup_ptr->Run(native_window.get(), screen_point);

    // Forget the menu before telling the app that it has closed, so that the
    // app can show another one from a listener or a click handler.
    if (auto closed = native_popups_.find(window_id);
        closed != native_popups_.end() && closed->second.get() == popup_ptr) {
      popup = std::move(closed->second);
      native_popups_.erase(closed);
      popup->NotifyClosed();
    }
  }
  std::move(callback).Run();
}

void MenuViews::ClosePopupNativeOnUI(int32_t window_id) {
  if (auto iter = native_popups_.find(window_id);
      iter != native_popups_.end()) {
    // Close the menu for the window.
    iter->second->Cancel();
  } else if (window_id == -1) {
    // When -1 is passed in, close all opened menus. Closing a menu can run
    // JavaScript that opens another, so do not iterate |native_popups_|.
    std::vector<NativePopupMenu*> popups;
    for (const auto& [id, popup] : native_popups_)
      popups.push_back(popup.get());
    for (NativePopupMenu* popup : popups)
      popup->Cancel();
  }
}
#endif

// static
Menu* Menu::Create(v8::Isolate* isolate, gin::Arguments* args) {
  Menu* menu = cppgc::MakeGarbageCollected<MenuViews>(
      isolate->GetCppHeap()->GetAllocationHandle(), args);
  return menu;
}

}  // namespace electron::api
