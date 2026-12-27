// Copyright (c) 2014 GitHub, Inc.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#ifndef ELECTRON_SHELL_BROWSER_API_ELECTRON_API_MENU_VIEWS_H_
#define ELECTRON_SHELL_BROWSER_API_ELECTRON_API_MENU_VIEWS_H_

#include <memory>

#include "base/containers/flat_map.h"
#include "build/build_config.h"
#include "gin/weak_cell.h"
#include "shell/browser/api/electron_api_menu.h"
#include "ui/views/controls/menu/menu_runner.h"

#if BUILDFLAG(IS_WIN)
#include "base/memory/weak_ptr.h"

namespace gfx {
class Point;
}  // namespace gfx

namespace electron {
class NativePopupMenu;
class NativeWindow;
}  // namespace electron
#endif

namespace electron::api {

class MenuViews : public Menu {
 public:
  explicit MenuViews(gin::Arguments* args);
  ~MenuViews() override;

  void Trace(cppgc::Visitor*) const override;

 protected:
  // Menu
  void PopupAt(BaseWindow* window,
               std::optional<WebFrameMain*> frame,
               int x,
               int y,
               int positioning_item,
               ui::mojom::MenuSourceType source_type,
               PopupStyle style,
               base::OnceClosure callback) override;
  void ClosePopupAt(int32_t window_id) override;

 private:
  void OnClosed(int32_t window_id, base::OnceClosure callback);

#if BUILDFLAG(IS_WIN)
  void PopupNativeOnUI(const base::WeakPtr<NativeWindow>& native_window,
                       int32_t window_id,
                       const gfx::Point& screen_point,
                       base::OnceClosure callback);
  void ClosePopupNativeOnUI(int32_t window_id);
#endif

  // window ID -> open context menu
  base::flat_map<int32_t, std::unique_ptr<views::MenuRunner>> menu_runners_;

#if BUILDFLAG(IS_WIN)
  // window ID -> open context menu drawn by Windows
  base::flat_map<int32_t, std::unique_ptr<NativePopupMenu>> native_popups_;

  // The number of menus drawn by Windows that are about to open.
  int pending_native_popups_ = 0;
#endif

  gin::WeakCellFactory<MenuViews> weak_cell_factory_{this};
};

}  // namespace electron::api

#endif  // ELECTRON_SHELL_BROWSER_API_ELECTRON_API_MENU_VIEWS_H_
