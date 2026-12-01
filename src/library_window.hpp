#pragma once
// SPDX-FileCopyrightText: Copyright 2025 Automat Authors
// SPDX-License-Identifier: MIT

#include "base.hpp"
#include "image_provider.hpp"
#include "keyboard.hpp"
#include "object_source.hpp"
#include "on_off.hpp"
#include "os_window.hpp"
#include "pointer.hpp"
#include "str.hpp"
#include "syncable.hpp"
#include "theme_xp.hpp"
#include "time.hpp"
#include "window_watch.hpp"

namespace automat::library {

extern constinit Interface::Table kPickWindow;

struct PickButton : theme::xp::TitleButton {
  PickButton(ui::Widget* parent);
  // float Height() const override { return kTitleButtonSize; }
  SkRRect RRect() const override;
};

struct WindowPicker : ui::PointerGrabber, ui::KeyGrabber {
  ui::PointerGrab* pointer_grab = nullptr;
  ui::KeyGrab* key_grab = nullptr;

  void ReleaseGrabs() {
    if (pointer_grab) pointer_grab->Release();
    if (key_grab) key_grab->Release();
  }
  void ReleaseGrab(ui::PointerGrab&) override { pointer_grab = nullptr; }
  void ReleaseKeyGrab(ui::KeyGrab&) override { key_grab = nullptr; }
  void KeyGrabberKeyDown(ui::KeyGrab&) override { ReleaseGrabs(); }
  void PointerGrabberButtonDown(ui::PointerGrab& grab, ui::PointerButton) override;
  virtual void OnWindowPicked(os::WindowHandle) = 0;
};

struct Window : public Object, ui::WindowWatcher {
  std::mutex mutex;
  os::WindowHandle handle = os::kNoWindow;
  bool active = false;  // Whether the tracked window is currently active (focused)
  Str title = "";
  sk_sp<SkImage> captured_image;  // Captured window image

  DEF_INTERFACE(Window, Command, capture, "Capture")
  static constexpr int NextIdx() { return SlotOf(next_tbl); }
  void OnRun() { obj->Capture(); }
  DEF_END(capture);

  DEF_INTERFACE(Window, NextArg, next, "Next")
  DEF_END(next);

  DEF_INTERFACE(Window, ImageProvider, image_provider, "Captured Image")
  sk_sp<SkImage> GetImage() {
    auto lock = std::lock_guard(obj->mutex);
    return obj->captured_image;
  }
  DEF_END(image_provider);

  DEF_INTERFACE(Window, OnOff, on_off, "Active")
  bool IsOn() const { return obj->active; }
  static constexpr int TurnOnIdx() { return SlotOf(activate_tbl); }
  static constexpr int TurnOffIdx() { return SlotOf(deactivate_tbl); }
  static constexpr int SyncableIdx() { return SlotOf(syncable_tbl); }
  DEF_END(on_off);

  DEF_INTERFACE(Window, Syncable, syncable, "Syncable")
  void OnSync();
  void OnUnsync() {
    if (obj->window_watching) {
      obj->window_watching->Release();
    }
  }
  DEF_END(syncable);

  DEF_INTERFACE(Window, Command, activate, "Activate")
  void OnRun() {
    if (obj->suspended) return;
    os::WindowHandle tracked = os::kNoWindow;
    {
      auto lock = std::lock_guard(obj->mutex);
      tracked = obj->handle;
      obj->last_activated_time = time::SteadyNow();
    }
    obj->active = true;
    os::ActivateWindow(tracked);
    obj->WakeToys();
  }
  DEF_END(activate);

  DEF_INTERFACE(Window, Command, deactivate, "Deactivate")
  void OnRun() {
    if (obj->suspended) return;
    // Note that we're not turning off the active window here!
    // OS-es don't really offer a great way to deactivate a window :(
    obj->active = false;
    obj->WakeToys();
  }
  DEF_END(deactivate);

  DEF_INTERFACE(Window, ObjectSource, process, "Process")
  static constexpr ui::Cursor kCursor = ui::Cursor::Copy;
  Ptr<Object> OnTake();
  std::unique_ptr<Action> OnActivate(ui::Pointer&, automat::Toy*);
  std::unique_ptr<ui::Widget> OnMakeIcon(ui::Widget* parent);
  DEF_END(process);

  struct Impl;
  // Private implementation to avoid polluting header with platform-specific defines.
  std::unique_ptr<Impl> impl;

  time::SteadyPoint capture_time = time::kZeroSteady;
  time::SteadyPoint last_activated_time = time::kZeroSteady;

  // Receiving a "OnTurnOn" notification causes the window to be activated. After some time the OS
  // is going to deliver a "window got activated" event, which will cause the same information to be
  // "reflected" back. To prevent this we're using an inhibitory period, just as described in
  // sync.hpp.
  static constexpr time::Duration kActivationInhibitDuration = 50ms;

  Window();
  ~Window() override;

  std::string_view Name() const override;
  Ptr<Object> OnClone() const override;
  std::unique_ptr<Toy> MakeToy(ui::Widget* parent) override;

  INTERFACES(capture_tbl, on_off_tbl, activate_tbl, deactivate_tbl, next_tbl, image_provider_tbl,
             kPickWindow, syncable_tbl, process_tbl);

  // Called after deserialization. Makes the window object attach its native handle to the window
  // with the current title.
  void Capture();
  void AttachToTitle();

  ui::WindowWatching* window_watching = nullptr;

  // WindowWatcher interface
  void WindowWatcherForegroundChanged(ui::WindowWatching&, os::WindowHandle window) override;
  void WindowWatcherOnRelease(const ui::WindowWatching&) override { window_watching = nullptr; }

  void SerializeState(ObjectSerializer& writer) const override;
  bool DeserializeKey(ObjectDeserializer& d, StrView key) override;
};

}  // namespace automat::library
