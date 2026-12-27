// Copyright (c) 2026 Amin Mirzaee.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#ifndef ELECTRON_SHELL_BROWSER_UI_WIN_NATIVE_POPUP_MENU_H_
#define ELECTRON_SHELL_BROWSER_UI_WIN_NATIVE_POPUP_MENU_H_

#include <windows.h>

#include <vector>

#include "base/containers/flat_map.h"
#include "base/memory/weak_ptr.h"
#include "base/win/scoped_gdi_object.h"
#include "shell/browser/native_window_observer.h"

namespace gfx {
class Point;
}  // namespace gfx

namespace electron {

class ElectronMenuModel;
class NativeWindow;

// Shows an ElectronMenuModel as a Win32 popup menu, which Windows draws
// itself, instead of the menu that views::MenuRunner draws.
class NativePopupMenu : public NativeWindowObserver {
 public:
  explicit NativePopupMenu(ElectronMenuModel* model);
  ~NativePopupMenu() override;

  // disable copy
  NativePopupMenu(const NativePopupMenu&) = delete;
  NativePopupMenu& operator=(const NativePopupMenu&) = delete;

  // Shows the menu with its top left corner at |screen_point|, which is in
  // physical pixels, and |window| as its owner. This runs a nested message
  // loop and returns once the menu has closed and the chosen item, if any,
  // has been activated.
  void Run(NativeWindow* window, const gfx::Point& screen_point);

  // Closes the menu if it is open.
  void Cancel();

  bool is_running() const { return is_running_; }

 private:
  // NativeWindowObserver:
  void OnWindowMessage(UINT message, WPARAM w_param, LPARAM l_param) override;

  // Appends the visible items of |model| to |menu|, building the menus of any
  // submenu items as well.
  void Populate(HMENU menu, ElectronMenuModel* model);

  // Removes every item of |menu|, which destroys the submenus they opened.
  void Clear(HMENU menu);

  // Destroys |menu_| and everything that was built for it.
  void Reset();

  void OnSubmenuWillShow(HMENU menu);
  void OnSubmenuWillClose(HMENU menu);

  base::WeakPtr<ElectronMenuModel> model_;

  // The window that owns the menu while it is open.
  base::WeakPtr<NativeWindow> window_;

  // Destroying the menu destroys its submenus too.
  HMENU menu_ = nullptr;

  // The submenus that |menu_| owns, directly or through other submenus.
  struct Submenu {
    base::WeakPtr<ElectronMenuModel> model;
    // The menu that holds the item which opens this submenu.
    HMENU parent;
  };
  base::flat_map<HMENU, Submenu> submenus_;

  // The submenus that are showing, in the order they opened.
  std::vector<HMENU> open_submenus_;

  // The command ids of the items in |menu_| and its submenus. An item's menu
  // identifier is its index here plus one, since TrackPopupMenuEx() returns
  // zero when no item was chosen.
  std::vector<int> command_ids_;

  // Windows does not take ownership of the bitmaps of menu items.
  std::vector<base::win::ScopedGDIObject<HBITMAP>> bitmaps_;

  // The scale factor that item icons are drawn at.
  float scale_factor_ = 1.0f;

  bool is_running_ = false;

  base::WeakPtrFactory<NativePopupMenu> weak_factory_{this};
};

}  // namespace electron

#endif  // ELECTRON_SHELL_BROWSER_UI_WIN_NATIVE_POPUP_MENU_H_
