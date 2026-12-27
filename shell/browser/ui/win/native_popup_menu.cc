// Copyright (c) 2026 Amin Mirzaee.
// Use of this source code is governed by the MIT license that can be
// found in the LICENSE file.

#include "shell/browser/ui/win/native_popup_menu.h"

#include <algorithm>
#include <string>
#include <utility>

#include "base/containers/flat_set.h"
#include "base/i18n/rtl.h"
#include "base/strings/string_util.h"
#include "base/strings/string_util_win.h"
#include "base/task/current_thread.h"
#include "shell/browser/native_window.h"
#include "shell/browser/ui/electron_menu_model.h"
#include "skia/ext/image_operations.h"
#include "skia/ext/skia_utils_win.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/base/accelerators/accelerator.h"
#include "ui/base/models/image_model.h"
#include "ui/display/win/screen_win.h"
#include "ui/events/event_utils.h"
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/geometry/size_conversions.h"
#include "ui/gfx/image/image.h"
#include "ui/gfx/image/image_skia.h"
#include "ui/gfx/image/image_skia_rep.h"

namespace electron {

namespace {

// Returns |icon| as a bitmap that Windows can draw in a menu item, sized for
// |scale_factor|. Windows blends menu item bitmaps that are 32 bits per pixel
// with premultiplied alpha, which is what N32 SkBitmaps hold.
base::win::ScopedGDIObject<HBITMAP> CreateMenuItemBitmap(
    const ui::ImageModel& icon,
    float scale_factor) {
  if (!icon.IsImage())
    return {};
  const gfx::ImageSkia image = icon.GetImage().AsImageSkia();
  if (image.isNull())
    return {};

  SkBitmap bitmap = image.GetRepresentation(scale_factor).GetBitmap();
  if (bitmap.drawsNothing() || bitmap.colorType() != kN32_SkColorType)
    return {};
  // The image may not have a representation at |scale_factor|.
  const gfx::Size size = gfx::ScaleToCeiledSize(image.size(), scale_factor);
  if (bitmap.width() != size.width() || bitmap.height() != size.height()) {
    bitmap = skia::ImageOperations::Resize(bitmap,
                                           skia::ImageOperations::RESIZE_BEST,
                                           size.width(), size.height());
    if (bitmap.drawsNothing())
      return {};
  }
  return skia::CreateHBitmapFromN32SkBitmap(bitmap);
}

// Returns true if a menu is already open on this thread. Windows shows one
// menu at a time.
bool IsMenuActive() {
  GUITHREADINFO info = {};
  info.cbSize = sizeof(info);
  return ::GetGUIThreadInfo(::GetCurrentThreadId(), &info) &&
         (info.flags & GUI_INMENUMODE);
}

// Returns the text of the item at |index|. Windows draws what follows a tab
// as the item's shortcut, in a column of its own.
std::u16string GetItemText(const ElectronMenuModel& model, size_t index) {
  std::u16string text = model.GetLabelAt(index);
  base::ReplaceSubstringsAfterOffset(&text, 0, u"\t", u" ");
  ui::Accelerator accelerator;
  if (model.GetTypeAt(index) != ui::MenuModel::TYPE_SUBMENU &&
      model.GetAcceleratorAtWithParams(index, true, &accelerator)) {
    text += u"\t";
    text += accelerator.GetShortcutText();
  }
  return text;
}

}  // namespace

NativePopupMenu::NativePopupMenu(ElectronMenuModel* model)
    : model_(model->GetWeakPtr()) {}

NativePopupMenu::~NativePopupMenu() {
  if (window_)
    window_->RemoveObserver(this);
  Reset();
}

void NativePopupMenu::Run(NativeWindow* window,
                          const gfx::Point& screen_point) {
  if (is_running_ || !model_)
    return;

  // Emitting the events below runs JavaScript, which can do anything,
  // including closing |window| or dropping the last reference to the menu.
  base::WeakPtr<NativePopupMenu> weak_this = weak_factory_.GetWeakPtr();
  window_ = window->GetWeakPtr();
  const HWND owner = window->GetAcceleratedWidget();

  model_->MenuWillShow();
  if (!weak_this)
    return;

  int command = 0;
  if (model_ && window_ && ::IsWindow(owner) && !IsMenuActive()) {
    scale_factor_ = display::win::GetScreenWin()->GetScaleFactorForHWND(owner);
    menu_ = ::CreatePopupMenu();
    Populate(menu_, model_.get());

    UINT flags = TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON | TPM_RETURNCMD;
    if (base::i18n::IsRTL())
      flags |= TPM_RIGHTALIGN;

    // |owner| receives the messages that Windows sends about the menu.
    window_->AddObserver(this);
    is_running_ = true;
    {
      // Make sure events can be pumped while the menu is up.
      base::CurrentThread::ScopedAllowApplicationTasksInNativeNestedLoop allow;
      command = ::TrackPopupMenuEx(menu_, flags, screen_point.x(),
                                   screen_point.y(), owner, nullptr);
    }
    if (!weak_this)
      return;
    is_running_ = false;
    if (window_)
      window_->RemoveObserver(this);
  }
  window_.reset();

  // Windows reports that a submenu has closed while the menu is still up, but
  // not if the owner window was destroyed first.
  while (!open_submenus_.empty()) {
    OnSubmenuWillClose(open_submenus_.back());
    if (!weak_this)
      return;
  }

  const int command_id =
      command > 0 && static_cast<size_t>(command) <= command_ids_.size()
          ? command_ids_[command - 1]
          : -1;
  Reset();

  if (model_)
    model_->MenuWillClose();
  if (!weak_this || !model_ || command_id == -1)
    return;

  // The items may have changed while the menu was open, so look the chosen
  // one up again.
  ui::MenuModel* model = model_.get();
  size_t index = 0;
  if (ui::MenuModel::GetModelAndIndexForCommandId(command_id, &model, &index))
    model->ActivatedAt(index, ui::GetModifiersFromKeyState());
}

void NativePopupMenu::Cancel() {
  // EndMenu() closes whichever menu is active on this thread.
  if (is_running_)
    ::EndMenu();
}

void NativePopupMenu::OnWindowMessage(UINT message,
                                      WPARAM w_param,
                                      LPARAM l_param) {
  if (!is_running_)
    return;
  switch (message) {
    case WM_INITMENUPOPUP:
      OnSubmenuWillShow(reinterpret_cast<HMENU>(w_param));
      break;
    case WM_UNINITMENUPOPUP:
      OnSubmenuWillClose(reinterpret_cast<HMENU>(w_param));
      break;
  }
}

void NativePopupMenu::Populate(HMENU menu, ElectronMenuModel* model) {
  UINT position = 0;
  for (size_t index = 0; index < model->GetItemCount(); ++index) {
    if (!model->IsVisibleAt(index))
      continue;

    MENUITEMINFO info = {};
    info.cbSize = sizeof(info);

    const ui::MenuModel::ItemType type = model->GetTypeAt(index);
    if (type == ui::MenuModel::TYPE_SEPARATOR) {
      info.fMask = MIIM_FTYPE;
      info.fType = MFT_SEPARATOR;
      ::InsertMenuItem(menu, position++, TRUE, &info);
      continue;
    }

    info.fMask = MIIM_FTYPE | MIIM_ID | MIIM_STATE | MIIM_STRING;
    info.fType = MFT_STRING;
    if (type == ui::MenuModel::TYPE_RADIO)
      info.fType |= MFT_RADIOCHECK;

    command_ids_.push_back(model->GetCommandIdAt(index));
    info.wID = static_cast<UINT>(command_ids_.size());

    info.fState = model->IsEnabledAt(index) ? MFS_ENABLED : MFS_DISABLED;
    if (model->IsItemCheckedAt(index))
      info.fState |= MFS_CHECKED;

    // Windows copies the text.
    std::u16string text = GetItemText(*model, index);
    info.dwTypeData = base::as_writable_wcstr(text);

    if (base::win::ScopedGDIObject<HBITMAP> bitmap =
            CreateMenuItemBitmap(model->GetIconAt(index), scale_factor_);
        bitmap.is_valid()) {
      info.fMask |= MIIM_BITMAP;
      info.hbmpItem = bitmap.get();
      bitmaps_.push_back(std::move(bitmap));
    }

    if (ElectronMenuModel* submenu_model = model->GetSubmenuModelAt(index)) {
      HMENU submenu = ::CreatePopupMenu();
      submenus_[submenu] = {submenu_model->GetWeakPtr(), menu};
      Populate(submenu, submenu_model);
      info.fMask |= MIIM_SUBMENU;
      info.hSubMenu = submenu;
    }

    ::InsertMenuItem(menu, position++, TRUE, &info);
  }
}

void NativePopupMenu::Clear(HMENU menu) {
  // DeleteMenu() destroys the submenu that an item opens, and with it the
  // submenus below that one.
  base::flat_set<HMENU> destroyed = {menu};
  bool found = true;
  while (found) {
    found = false;
    for (const auto& [submenu, data] : submenus_) {
      if (destroyed.contains(data.parent) && !destroyed.contains(submenu)) {
        destroyed.insert(submenu);
        found = true;
      }
    }
  }
  destroyed.erase(menu);
  base::EraseIf(submenus_, [&destroyed](const auto& entry) {
    return destroyed.contains(entry.first);
  });

  while (::GetMenuItemCount(menu) > 0)
    ::DeleteMenu(menu, 0, MF_BYPOSITION);
}

void NativePopupMenu::Reset() {
  if (menu_)
    ::DestroyMenu(menu_);
  menu_ = nullptr;
  submenus_.clear();
  open_submenus_.clear();
  command_ids_.clear();
  bitmaps_.clear();
}

void NativePopupMenu::OnSubmenuWillShow(HMENU menu) {
  auto iter = submenus_.find(menu);
  if (iter == submenus_.end() || !iter->second.model)
    return;
  base::WeakPtr<ElectronMenuModel> model = iter->second.model;

  base::WeakPtr<NativePopupMenu> weak_this = weak_factory_.GetWeakPtr();
  if (!std::ranges::contains(open_submenus_, menu))
    open_submenus_.push_back(menu);
  model->MenuWillShow();
  if (!weak_this || !model || !is_running_ || !submenus_.contains(menu))
    return;

  // Show what the items are now. They may have changed since the menu was
  // built, for example in a 'menu-will-show' listener.
  Clear(menu);
  Populate(menu, model.get());
}

void NativePopupMenu::OnSubmenuWillClose(HMENU menu) {
  if (!std::erase(open_submenus_, menu))
    return;
  auto iter = submenus_.find(menu);
  if (iter != submenus_.end() && iter->second.model)
    iter->second.model->MenuWillClose();
}

}  // namespace electron
