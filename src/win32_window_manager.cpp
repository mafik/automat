// SPDX-FileCopyrightText: Copyright 2026 Automat Authors
// SPDX-License-Identifier: MIT

#undef NOGDI
// clang-format off
#include <windows.h>
// clang-format on

#include <DispatcherQueue.h>
#include <dwmapi.h>
#include <shobjidl.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.System.h>
#include <wrl/client.h>

#pragma comment(lib, "CoreMessaging.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "ole32.lib")

#include <latch>
#include <thread>
#include <unordered_map>

#include "automat.hpp"
#include "board.hpp"
#include "engine.hpp"
#include "keyboard.hpp"
#include "log.hpp"
#include "menu.hpp"
#include "pointer.hpp"
#include "thread_name.hpp"
#include "time.hpp"
#include "unique_ptr.hpp"
#include "win32.hpp"
#include "win32_capture.hpp"
#include "win32_window_manager.hpp"
#include "win_key.hpp"
#include "window_frame.hpp"

using namespace automat::library;

namespace automat::win32_wm {

using Microsoft::WRL::ComPtr;

constexpr auto kOffScreenPause = std::chrono::milliseconds(500);
constexpr auto kRepaintRetry = std::chrono::milliseconds(400);

static std::mutex tracked_mutex;
static std::unordered_map<HWND, WeakPtr<AppWindow>> tracked;

static std::mutex ui_mutex;
static ClientArrivals ui_arrivals;

static HWINEVENTHOOK object_hook = nullptr;
static HWINEVENTHOOK move_hook = nullptr;

static std::thread queue_thread;
static winrt::Windows::System::DispatcherQueueController queue{nullptr};

void Post(std::move_only_function<void()> task) {
  if (queue) queue.DispatcherQueue().TryEnqueue(std::move(task));
}

static Str WindowTitle(HWND hwnd) {
  int length = GetWindowTextLengthW(hwnd);
  if (length <= 0) return {};
  std::wstring wide((size_t)length + 1, L'\0');
  length = GetWindowTextW(hwnd, wide.data(), length + 1);
  wide.resize(std::max(0, length));
  return win32::WideToUtf8(wide);
}

static SkISize WindowSize(HWND hwnd) {
  RECT r = {};
  if (!GetWindowRect(hwnd, &r)) return {};
  return {r.right - r.left, r.bottom - r.top};
}

constexpr wchar_t kAutomatPID[] = L"AutomatPID";

static HWND hidden_owner = nullptr;

static bool Transient(HWND hwnd) {
  if (GetWindowLongW(hwnd, GWL_EXSTYLE) & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) return true;
  wchar_t class_name[16] = {};
  if (GetClassNameW(hwnd, class_name, 16) && wcscmp(class_name, L"#32768") == 0) return true;
  return false;
}

static void SetHiddenOwner(HWND hwnd) {
  SetWindowLongPtrW(hwnd, GWLP_HWNDPARENT, (LONG_PTR)hidden_owner);
  // Undo the input queue merge that Windows performs automatically.
  AttachThreadInput(GetWindowThreadProcessId(hidden_owner, nullptr),
                    GetWindowThreadProcessId(hwnd, nullptr), FALSE);
}

// Popups are cloaked by making sure they're attached to their top-level window.
//
// For some reason toolkins like Qt don't do this - they create popups as top-level windows.
//
// Attaching them to a cloaked parent cloakes them automatically.
static void CloakPopup(HWND hwnd, HWND owner) {
  if (IsWindow(GetWindow(hwnd, GW_OWNER))) return;
  SetWindowLongPtrW(hwnd, GWLP_HWNDPARENT, (LONG_PTR)owner);
}

static void Uncloak(HWND hwnd, HWND restored_owner) {
  HWND reveal = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP, 0, 0, 0, 0, nullptr,
                                nullptr, GetModuleHandleW(nullptr), nullptr);
  SetWindowLongPtrW(hwnd, GWLP_HWNDPARENT, (LONG_PTR)reveal);
  BOOL cloak = TRUE;
  DwmSetWindowAttribute(reveal, DWMWA_CLOAK, &cloak, sizeof(cloak));
  cloak = FALSE;
  DwmSetWindowAttribute(reveal, DWMWA_CLOAK, &cloak, sizeof(cloak));
  SetWindowLongPtrW(hwnd, GWLP_HWNDPARENT, (LONG_PTR)restored_owner);
  DestroyWindow(reveal);
}

static bool Cloaked(HWND hwnd) {
  DWORD cloaked = 0;
  return SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) &&
         cloaked != 0;
}

static void SetEmbedded(AppWindow* window, HWND hwnd, bool embedded) {
  if (!IsWindow(hwnd)) return;
  HWND old_owner = (HWND)GetWindowLongPtrW(hwnd, GWLP_HWNDPARENT);
  if (embedded) {
    if (old_owner != hidden_owner) {
      if (window) window->prev_owner = IsWindow(old_owner) ? old_owner : nullptr;
      SetHiddenOwner(hwnd);
    }
  } else {
    HWND restored = window ? (HWND)window->prev_owner : nullptr;
    if (window) window->prev_owner = nullptr;
    if (old_owner == hidden_owner || Cloaked(hwnd)) Uncloak(hwnd, restored);
  }
  DWORD thread = GetWindowThreadProcessId(hwnd, nullptr);
  if (embedded) {
    EnumThreadWindows(
        thread,
        [](HWND popup, LPARAM owner) -> BOOL {
          if (Transient(popup)) CloakPopup(popup, (HWND)owner);
          return TRUE;
        },
        (LPARAM)hwnd);
  } else {
    EnumThreadWindows(
        thread,
        [](HWND popup, LPARAM owner) -> BOOL {
          if (Transient(popup) && GetWindow(popup, GW_OWNER) == (HWND)owner) {
            Uncloak(popup, nullptr);
          }
          return TRUE;
        },
        (LPARAM)hwnd);
  }
  ComPtr<ITaskbarList> taskbar;
  if (SUCCEEDED(
          CoCreateInstance(__uuidof(TaskbarList), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&taskbar))) &&
      SUCCEEDED(taskbar->HrInit())) {
    if (embedded) {
      taskbar->DeleteTab(hwnd);
    } else {
      taskbar->AddTab(hwnd);
    }
  }
}

static bool ProcessAlive(DWORD pid) {
  if (pid == GetCurrentProcessId()) return true;
  std::unique_ptr<void, DeleteWith<CloseHandle>> process(
      OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
  if (!process) return GetLastError() == ERROR_ACCESS_DENIED;
  DWORD exit_code = 0;
  return GetExitCodeProcess(process.get(), &exit_code) && exit_code == STILL_ACTIVE;
}

// The compositor only produces a new frame when the program paints, so a
// window that has not painted since it was embedded is asked to.
static void RequestRepaint(HWND hwnd) {
  RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
}

// The windows a user would see in the taskbar: on screen and not a helper
// window.
static bool CanEmbed(HWND hwnd) {
  if (!IsWindow(hwnd) || !IsWindowVisible(hwnd)) return false;
  if (GetAncestor(hwnd, GA_ROOT) != hwnd) return false;
  if (Transient(hwnd)) return false;
  SkISize size = WindowSize(hwnd);
  return size.width() > 1 && size.height() > 1;
}

static Ptr<AppWindow> Find(HWND hwnd) {
  auto lock = std::lock_guard(tracked_mutex);
  auto it = tracked.find(hwnd);
  if (it == tracked.end()) return nullptr;
  auto window = it->second.Lock();
  if (!window) tracked.erase(it);
  return window;
}

static Ptr<AppWindow> OwnerWindow(HWND hwnd) {
  for (HWND owner = GetWindow(hwnd, GW_OWNER); owner; owner = GetWindow(owner, GW_OWNER)) {
    if (auto window = Find(owner)) return window;
  }
  return nullptr;
}

static std::unordered_map<HWND, WeakPtr<AppWindow>> popup_index;

static void MirrorPopup(HWND hwnd) {
  if (popup_index.contains(hwnd) || tracked.contains(hwnd)) return;
  if (!IsWindow(hwnd) || !IsWindowVisible(hwnd)) return;
  if (GetAncestor(hwnd, GA_ROOT) != hwnd) return;
  if (!Transient(hwnd)) return;
  Ptr<AppWindow> window = OwnerWindow(hwnd);
  if (!window) {
    DWORD thread = GetWindowThreadProcessId(hwnd, nullptr);
    for (auto& [tracked_hwnd, weak] : tracked) {
      if (GetWindowThreadProcessId(tracked_hwnd, nullptr) != thread) continue;
      window = weak.Lock();
      if (window) break;
    }
  }
  if (!window) return;
  RECT rect = {};
  if (!GetWindowRect(hwnd, &rect)) return;
  // Win32 menus are born as placeholder 1x1 - there is nothing to capture at this point
  if (rect.right - rect.left < 2 || rect.bottom - rect.top < 2) return;
  Status status;
  auto capture = StartCapture(
      hwnd,
      [weak = window->AcquireWeakPtr(), hwnd](sk_sp<SkImage> image, SkISize size) {
        auto win = weak.Lock();
        if (!win) return;
        {
          auto lock = std::lock_guard(win->mutex);
          for (auto& popup : win->popups) {
            if (popup.hwnd == hwnd) {
              popup.image = std::move(image);
              popup.size = size;
            }
          }
        }
        win->WakeToys();
        engine.WakeToys();
      },
      status);
  if (!capture) {
    ERROR << "Could not mirror " << WindowTitle(hwnd) << ": " << status.ToStr();
    return;
  }
  if (window->mode.load(std::memory_order_relaxed) == AppWindow::Mode::Embedded) {
    CloakPopup(hwnd, window->hwnd.load(std::memory_order_relaxed));
  }
  {
    auto lock = std::lock_guard(window->mutex);
    window->popups.push_back({.hwnd = hwnd,
                              .capture = std::move(capture),
                              .screen_pos = SkIPoint::Make(rect.left, rect.top)});
  }
  popup_index[hwnd] = window->AcquireWeakPtr();
  window->WakeToys();
  engine.WakeToys();
}

static void PopupChanged(HWND hwnd) {
  auto it = popup_index.find(hwnd);
  if (it == popup_index.end()) return;
  auto window = it->second.Lock();
  if (!window) {
    popup_index.erase(it);
    return;
  }
  RECT rect = {};
  bool visible = IsWindowVisible(hwnd) && GetWindowRect(hwnd, &rect);
  {
    auto lock = std::lock_guard(window->mutex);
    for (auto& popup : window->popups) {
      if (popup.hwnd == hwnd) {
        popup.visible = visible;
        if (visible) popup.screen_pos = SkIPoint::Make(rect.left, rect.top);
      }
    }
  }
  window->WakeToys();
  engine.WakeToys();
}

static void DropPopup(HWND hwnd) {
  auto it = popup_index.find(hwnd);
  if (it == popup_index.end()) return;
  auto window = it->second.Lock();
  popup_index.erase(it);
  if (!window) return;
  std::unique_ptr<Capture> capture;
  {
    auto lock = std::lock_guard(window->mutex);
    for (size_t i = 0; i < window->popups.size(); ++i) {
      if (window->popups[i].hwnd == hwnd) {
        capture = std::move(window->popups[i].capture);
        window->popups.erase(window->popups.begin() + i);
        break;
      }
    }
  }
  window->WakeToys();
  engine.WakeToys();
}

static void StartCaptureFor(AppWindow& window) {
  Status status;
  auto capture = StartCapture(
      window.hwnd.load(),
      [weak = window.AcquireWeakPtr()](sk_sp<SkImage> image, SkISize size) {
        auto win = weak.Lock();
        if (!win) return;
        {
          auto lock = std::lock_guard(win->mutex);
          win->image = std::move(image);
          win->content_size = size;
        }
        win->WakeToys();
        engine.WakeToys();
      },
      status);
  if (!capture) {
    ERROR << "Could not capture " << window.title << ": " << status.ToStr();
    return;
  }
  window.capture = std::move(capture);
}

static void ApplyMode(AppWindow& window) {
  HWND hwnd = window.hwnd.load();
  if (hwnd == nullptr) return;
  bool embedded = window.mode.load(std::memory_order_relaxed) == AppWindow::Mode::Embedded;
  SetEmbedded(&window, hwnd, embedded);
  window.WakeToys();
}

static void Bind(const Ptr<AppWindow>& window, HWND hwnd, DWORD pid) {
  window->hwnd.store(hwnd);
  {
    auto lock = std::lock_guard(tracked_mutex);
    tracked[hwnd] = window->AcquireWeakPtr();
  }
  SetPropW(hwnd, kAutomatPID, (HANDLE)(UINT_PTR)GetCurrentProcessId());
  ApplyMode(*window);
  if (IsIconic(hwnd)) ShowWindow(hwnd, SW_SHOWNOACTIVATE);
  {
    auto lock = std::lock_guard(window->mutex);
    window->client_gone = false;
    window->client_pid = pid;
    window->title = WindowTitle(hwnd);
    window->client_decorated = (GetWindowLongW(hwnd, GWL_STYLE) & WS_CAPTION) != 0;
    window->content_size = WindowSize(hwnd);
  }
  StartCaptureFor(*window);
}

static void RecoverOrphans() {
  Vec<HWND> orphans;
  EnumWindows(
      [](HWND hwnd, LPARAM lparam) -> BOOL {
        HANDLE prop = GetPropW(hwnd, kAutomatPID);
        if (prop != nullptr && !ProcessAlive((DWORD)(UINT_PTR)prop)) {
          ((Vec<HWND>*)lparam)->push_back(hwnd);
        }
        return TRUE;
      },
      (LPARAM)&orphans);
  if (orphans.empty()) return;
  std::unordered_map<HWND, Ptr<AppWindow>> saved;
  {
    auto lock = std::lock_guard(engine.mutex);
    for (auto& board : engine.boards) {
      for (auto& loc : board->locations) {
        if (auto* window = dynamic_cast<AppWindow*>(loc->object.Get())) {
          if (window->prev_hwnd) saved[window->prev_hwnd] = window->AcquirePtr();
        }
      }
    }
  }
  for (HWND hwnd : orphans) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    auto it = saved.find(hwnd);
    if (it != saved.end() && pid != 0) {
      LOG << "Re-embedding orphaned " << WindowTitle(hwnd) << ".";
      Bind(it->second, hwnd, pid);
      saved.erase(it);
    } else {
      LOG << "Uncloaking orphaned " << WindowTitle(hwnd) << ".";
      SetEmbedded(nullptr, hwnd, false);
      RemovePropW(hwnd, kAutomatPID);
    }
  }
}

static void Adopt(HWND hwnd) {
  if (tracked.contains(hwnd)) return;
  if (!CanEmbed(hwnd)) return;
  DWORD pid = 0;
  GetWindowThreadProcessId(hwnd, &pid);
  if (pid == 0) return;
  Ptr<Launch> launch = Launch::Find(pid);
  Ptr<AppWindow> owner = OwnerWindow(hwnd);
  if (!launch && !owner) return;
  auto window = launch ? launch->LockRestoring<AppWindow>() : nullptr;
  bool restored = (bool)window;
  if (!window) window = MAKE_PTR(AppWindow);
  if (launch && !restored) {
    auto lock = std::lock_guard(window->mutex);
    window->recipe = launch->argv;
    window->launched_by = launch;
  }
  Bind(window, hwnd, pid);
  if (launch) launch->WindowAppeared();
  if (restored) {
    launch->RestoredInto(*window);
  } else {
    auto lock = std::lock_guard(ui_mutex);
    ui_arrivals.appeared.emplace_back(window, launch, owner);
  }
  window->WakeToys();
  engine.WakeToys();
}

static void Drop(HWND hwnd) {
  auto window = Find(hwnd);
  {
    auto lock = std::lock_guard(tracked_mutex);
    tracked.erase(hwnd);
  }
  if (!window) return;
  if (window->mode.load(std::memory_order_relaxed) == AppWindow::Mode::Embedded) {
    SetEmbedded(window.Get(), hwnd, false);
  }
  window->hwnd.store(nullptr);
  {
    auto lock = std::lock_guard(window->mutex);
    window->client_gone = true;
  }
  window->WakeToys();
  {
    auto lock = std::lock_guard(ui_mutex);
    ui_arrivals.disappeared.push_back(window);
  }
  engine.WakeToys();
}

static void TitleChanged(HWND hwnd) {
  auto window = Find(hwnd);
  if (!window) return;
  Str title = WindowTitle(hwnd);
  {
    auto lock = std::lock_guard(window->mutex);
    if (window->title == title) return;
    window->title = std::move(title);
  }
  window->WakeToys();
}

static void OnWindowEvent(DWORD event, HWND hwnd) {
  switch (event) {
    case EVENT_OBJECT_SHOW:
      Adopt(hwnd);
      MirrorPopup(hwnd);
      PopupChanged(hwnd);
      break;
    case EVENT_OBJECT_HIDE:
      Drop(hwnd);
      PopupChanged(hwnd);
      break;
    case EVENT_OBJECT_DESTROY:
      Drop(hwnd);
      DropPopup(hwnd);
      break;
    case EVENT_OBJECT_LOCATIONCHANGE:
      MirrorPopup(hwnd);
      PopupChanged(hwnd);
      break;
    case EVENT_OBJECT_NAMECHANGE:
      TitleChanged(hwnd);
      break;
    case EVENT_SYSTEM_MOVESIZESTART:
      if (auto window = Find(hwnd)) {
        {
          auto lock = std::lock_guard(ui_mutex);
          ui_arrivals.move_requests.push_back(window->AcquireWeakPtr());
        }
        engine.WakeToys();
      }
      break;
  }
}

static void CALLBACK PostWindowEvent(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG object_id,
                                     LONG child_id, DWORD, DWORD) {
  if (hwnd == nullptr || object_id != OBJID_WINDOW || child_id != CHILDID_SELF) return;
  Post([event, hwnd] { OnWindowEvent(event, hwnd); });
}

bool CloseWindowsOf(Launch& launch, bool keep_connected) {
  auto lock = std::lock_guard(tracked_mutex);
  bool any = false;
  for (auto& [hwnd, weak] : tracked) {
    auto window = weak.Lock();
    if (!window) continue;
    if (window->launched_by.Get() != &launch) continue;
    any = true;
    if (keep_connected &&
        window->mode.load(std::memory_order_relaxed) == AppWindow::Mode::Connected) {
      continue;
    }
    PostMessageW(hwnd, WM_CLOSE, 0, 0);
  }
  return any;
}

// ============================================================================
//  The board object
// ============================================================================

struct PopupDraw {
  sk_sp<SkImage> image;
  SkIRect rect_px;
};

static POINT MappingOrigin(HWND hwnd, SkISize content) {
  POINT origin = {};
  RECT window_rect = {};
  if (hwnd && GetWindowRect(hwnd, &window_rect)) {
    RECT extended = {};
    bool window_matches = window_rect.right - window_rect.left == content.width() &&
                          window_rect.bottom - window_rect.top == content.height();
    if (!window_matches &&
        SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &extended,
                                        sizeof(extended))) &&
        extended.right - extended.left == content.width() &&
        extended.bottom - extended.top == content.height()) {
      origin = {extended.left, extended.top};
    } else {
      origin = {window_rect.left, window_rect.top};
    }
  }
  return origin;
}

struct AppWindowToy : ClientWindowToy, WindowPicker {
  AppWindow::Mode mode_ = AppWindow::Mode::Embedded;
  mutable time::SteadyPoint last_drawn_ = time::kZeroSteady;
  mutable bool capture_paused_ = false;
  time::SteadyPoint last_repaint_asked_ = time::kZeroSteady;
  WPARAM buttons_down_ = 0;
  HWND grab_ = nullptr;
  mutable HWND last_mouse_target_ = nullptr;
  Vec<PopupDraw> popups_;
  uint64_t popups_key_ = 0;
  bool popups_changed_ = false;
  std::unique_ptr<PickButton> pick_button_;

  AppWindowToy(ui::Widget* parent, Object& obj) : ClientWindowToy(parent, obj) {
    last_drawn_ = time::SteadyNow();
    PullState();
  }

  Ptr<AppWindow> LockWindow() const { return LockObject<AppWindow>(); }

  void PullMore(ClientWindow& window) override {
    auto& win = static_cast<AppWindow&>(window);
    mode_ = win.mode.load(std::memory_order_relaxed);
    if (win.hwnd.load(std::memory_order_relaxed)) {
      pick_button_.reset();
    } else if (!pick_button_) {
      pick_button_ = std::make_unique<PickButton>(this);
      pick_button_->target = Linked<>(win.AcquireWeakPtr(), &kPickWindow);
      Vec2 center = Rect(pick_button_->RRect().rect()).Center();
      pick_button_->local_to_parent = SkM44::Translate(-center.x, -center.y);
    }
    popups_.clear();
    uint64_t key = 0;
    if (!win.popups.empty()) {
      POINT origin = MappingOrigin((HWND)win.hwnd.load(), content_size_);
      for (auto& popup : win.popups) {
        if (!popup.visible || !popup.image) continue;
        SkIRect rect =
            SkIRect::MakeXYWH(popup.screen_pos.x() - origin.x, popup.screen_pos.y() - origin.y,
                              popup.size.width(), popup.size.height());
        key = key * 1000003 + (uint64_t)(uint32_t)rect.x() * 31 + (uint64_t)(uint32_t)rect.y() * 7 +
              (uint64_t)(uint32_t)rect.width() * 3 + (uint64_t)(uint32_t)rect.height() + 1;
        popups_.push_back({popup.image, rect});
      }
    }
    popups_changed_ = key != popups_key_;
    popups_key_ = key;
  }

  void PauseCapture(bool paused) const {
    if (capture_paused_ == paused) return;
    capture_paused_ = paused;
    if (auto win = LockWindow()) {
      Post([weak = win->AcquireWeakPtr(), paused] {
        auto window = weak.Lock();
        if (window && window->capture) window->capture->Pause(paused);
      });
    }
  }

  bool TickMore(time::Timer& timer) override {
    PauseCapture(timer.now - last_drawn_ > kOffScreenPause);
    if (auto win = LockWindow()) {
      HWND hwnd = win->hwnd.load();
      if (hwnd) {
        if (mode_ == AppWindow::Mode::Embedded && IsIconic(hwnd)) {
          ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        }
        if (!image_ && !capture_paused_ && timer.now - last_repaint_asked_ > kRepaintRetry) {
          last_repaint_asked_ = timer.now;
          RequestRepaint(hwnd);
        }
      }
    }
    return std::exchange(popups_changed_, false);
  }

  Rect PopupToyRect(const PopupDraw& popup) const {
    Vec2 sz = ContentSize();
    float left = popup.rect_px.x() * kPx - sz.x / 2;
    float top = sz.y / 2 - popup.rect_px.y() * kPx;
    return Rect{left, top - popup.rect_px.height() * kPx, left + popup.rect_px.width() * kPx, top};
  }

  Optional<Rect> DrawBounds() const override {
    SkRect bounds = Shape().getBounds();
    for (auto& popup : popups_) bounds.join(PopupToyRect(popup).sk);
    return bounds;
  }

  SkPath SubtreeShape() const override { return shape; }  // nothing escapes window bounds

  void Draw(SkCanvas& canvas) const override {
    last_drawn_ = time::SteadyNow();
    PauseCapture(false);
    ClientWindowToy::Draw(canvas);
    for (auto& popup : popups_) {
      Rect dst = PopupToyRect(popup);
      canvas.save();
      canvas.translate(dst.left, dst.top);
      canvas.scale(1, -1);
      canvas.drawImageRect(popup.image, SkRect::MakeWH(dst.Width(), dst.Height()),
                           SkSamplingOptions(SkFilterMode::kLinear));
      canvas.restore();
    }
  }

  void OnWindowPicked(HWND hwnd) override {
    if (auto win = LockWindow()) {
      Post([weak = win->AcquireWeakPtr(), hwnd] {
        auto window = weak.Lock();
        if (!window || win32_wm::Find(hwnd) || !CanEmbed(hwnd)) return;
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid == GetCurrentProcessId()) return;
        win32_wm::Bind(window, hwnd, pid);
        window->WakeToys();
        engine.WakeToys();
      });
    }
  }

  // ---- input pass-through ----

  POINT SurfaceToScreen(Vec2 px) const {
    POINT result = {(LONG)lroundf(px.x), (LONG)lroundf(px.y)};
    if (auto win = LockWindow()) {
      POINT origin = MappingOrigin((HWND)win->hwnd.load(), content_size_);
      result.x += origin.x;
      result.y += origin.y;
    }
    return result;
  }

  POINT ScreenAt(ui::Pointer& p) const {
    return SurfaceToScreen(ToSurfacePx(p.PositionWithin(*this)));
  }

  HWND DeepestChildAt(POINT screen) const {
    auto win = LockWindow();
    if (!win) return nullptr;
    HWND target = win->hwnd.load();
    if (target == nullptr) return nullptr;
    for (int depth = 0; depth < 8; ++depth) {
      POINT local = screen;
      ScreenToClient(target, &local);
      HWND child = RealChildWindowFromPoint(target, local);
      if (child == nullptr || child == target) break;
      target = child;
    }
    return target;
  }

  void PostMouse(UINT message, WPARAM wparam, POINT screen) const {
    HWND target = grab_ ? grab_ : DeepestChildAt(screen);
    if (target == nullptr) return;
    last_mouse_target_ = target;
    POINT client = screen;
    ScreenToClient(target, &client);
    PostMessageW(target, message, wparam, MAKELPARAM((short)client.x, (short)client.y));
  }

  LRESULT HitTest(POINT screen) const {
    for (HWND hwnd = DeepestChildAt(screen); hwnd != nullptr; hwnd = GetAncestor(hwnd, GA_PARENT)) {
      DWORD_PTR result = HTCLIENT;
      if (!SendMessageTimeoutW(hwnd, WM_NCHITTEST, 0, MAKELPARAM((short)screen.x, (short)screen.y),
                               SMTO_ABORTIFHUNG | SMTO_BLOCK, 100, &result)) {
        return HTCLIENT;
      }
      if ((LRESULT)result != HTTRANSPARENT || GetAncestor(hwnd, GA_ROOT) == hwnd) {
        return (LRESULT)result;
      }
    }
    return HTCLIENT;
  }

  void SendMotion(Vec2 px) override { PostMouse(WM_MOUSEMOVE, buttons_down_, SurfaceToScreen(px)); }

  void SendCrossing(bool enter, Vec2) override {
    if (enter) return;
    if (last_mouse_target_ != nullptr) {
      PostMessageW(last_mouse_target_, WM_MOUSELEAVE, 0, 0);
      last_mouse_target_ = nullptr;
    }
  }

  void SendFocus(bool in) override {
    auto win = LockWindow();
    if (!win) return;
    HWND hwnd = win->hwnd.load();
    if (hwnd == nullptr) return;
    PostMessageW(hwnd, WM_ACTIVATE, MAKEWPARAM(in ? WA_ACTIVE : WA_INACTIVE, 0), 0);
  }

  HWND KeyboardTarget() const {
    auto win = LockWindow();
    if (!win) return nullptr;
    HWND hwnd = win->hwnd.load();
    if (hwnd == nullptr) return nullptr;
    GUITHREADINFO info = {.cbSize = sizeof(GUITHREADINFO)};
    DWORD thread = GetWindowThreadProcessId(hwnd, nullptr);
    if (GetGUIThreadInfo(thread, &info) && info.hwndFocus) return info.hwndFocus;
    return hwnd;
  }

  void SendKey(ui::Key key, bool pressed) override {
    HWND target = KeyboardTarget();
    if (target == nullptr) return;
    UINT virtual_key = KeyToVirtualKey(key.physical);
    if (virtual_key == 0) return;
    UINT scan_code = MapVirtualKeyW(virtual_key, MAPVK_VK_TO_VSC_EX);
    LPARAM lparam = 1 | ((LPARAM)(scan_code & 0xFF) << 16);
    if ((scan_code >> 8) == 0xE0) lparam |= (LPARAM)1 << 24;
    if (pressed) {
      PostMessageW(target, WM_KEYDOWN, virtual_key, lparam);
    } else {
      PostMessageW(target, WM_KEYUP, virtual_key, lparam | (LPARAM)0xC0000000);
    }
  }

  bool AllowClientPress(ui::Pointer& p) override;
  std::unique_ptr<Action> BeginClientPress(ui::Pointer& p) override;

  void FillMenu(ui::Pointer&, Menu&) override;
};

// Held while a button pressed over the window is down: routes the press and
// the release to the program instead of dragging the board object.
struct AppInputAction : ClientInputActionBase {
  AppWindowToy& toy;
  UINT down_message;
  UINT up_message;
  WPARAM button_flag;

  AppInputAction(ui::Pointer& p, AppWindowToy& toy, UINT down_message, UINT up_message,
                 WPARAM button_flag)
      : ClientInputActionBase(p),
        toy(toy),
        down_message(down_message),
        up_message(up_message),
        button_flag(button_flag) {
    toy.FocusClient(p);
    if (auto win = toy.LockWindow()) LinkWindow(*win);
    toy.grab_ = toy.DeepestChildAt(toy.ScreenAt(p));
    // Detaching the input queues triggers WM_MOUSELEAVE and some frameworks (Qt) might then ignore
    // mouse events. Extra WM_MOUSEMOVE helps with that.
    toy.PostMouse(WM_MOUSEMOVE, toy.buttons_down_, toy.ScreenAt(p));
    toy.buttons_down_ |= button_flag;
    toy.PostMouse(down_message, toy.buttons_down_, toy.ScreenAt(p));
  }
  void Update() override {}
  ui::Widget& InitiatingWidget() override { return toy; }
  ~AppInputAction() override {
    toy.buttons_down_ &= ~button_flag;
    toy.PostMouse(up_message, toy.buttons_down_, toy.ScreenAt(pointer));
    toy.grab_ = nullptr;
  }
};

bool AppWindowToy::AllowClientPress(ui::Pointer& p) {
  LRESULT where = HitTest(ScreenAt(p));
  bool on_frame = where == HTCAPTION || where == HTSYSMENU || where == HTMINBUTTON ||
                  where == HTMAXBUTTON || where == HTZOOM;
  return !on_frame;
}

std::unique_ptr<Action> AppWindowToy::BeginClientPress(ui::Pointer& p) {
  return std::make_unique<AppInputAction>(p, *this, WM_LBUTTONDOWN, WM_LBUTTONUP, MK_LBUTTON);
}

static void PostApplyMode(const WeakPtr<AppWindow>& weak) {
  Post([weak = weak.Copy()] {
    auto window = weak.Lock();
    if (!window) return;
    ApplyMode(*window);
    if (window->mode.load(std::memory_order_relaxed) == AppWindow::Mode::Connected) {
      if (HWND hwnd = window->hwnd.load()) {
        SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetForegroundWindow(hwnd);
      }
    }
  });
}

static void SetMode(Command self, AppWindow::Mode mode) {
  auto& window = static_cast<AppWindow&>(*self.object_ptr);
  window.mode.store(mode, std::memory_order_relaxed);
  PostApplyMode(window.AcquireWeakPtr());
}

constinit Command::Table kPopOut = [] {
  Command::Table t("Pop Out");
  t.on_run = [](Command self, Command::Table&) -> Locked<Command> {
    SetMode(self, AppWindow::Mode::Connected);
    return {};
  };
  return t;
}();

constinit Command::Table kEmbed = [] {
  Command::Table t("Embed");
  t.on_run = [](Command self, Command::Table&) -> Locked<Command> {
    SetMode(self, AppWindow::Mode::Embedded);
    return {};
  };
  return t;
}();

void AppWindowToy::FillMenu(ui::Pointer& pointer, Menu& menu) {
  ClientWindowToy::FillMenu(pointer, menu);
  if (auto window = LockOwner()) {
    menu.Place(ui::Dir::E,
               Interface(*window, mode_ == AppWindow::Mode::Embedded ? kPopOut : kEmbed));
  }
}

// ============================================================================
//  Module lifecycle
// ============================================================================

void Start(Status& status) {
  if (!CaptureSupported()) {
    AppendErrorMessage(status) += "This system cannot capture windows.";
    return;
  }
  hidden_owner = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP, 0, 0, 0, 0, nullptr,
                                 nullptr, GetModuleHandleW(nullptr), nullptr);
  BOOL cloak = TRUE;
  if (FAILED(DwmSetWindowAttribute(hidden_owner, DWMWA_CLOAK, &cloak, sizeof(cloak)))) {
    AppendErrorMessage(status) += "Could not cloak the hidden owner window.";
  }
  std::latch recovered(1);
  queue_thread = std::thread([&recovered] {
    SetThreadName("Window Manager");
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    CreateDispatcherQueueController(
        {sizeof(DispatcherQueueOptions), DQTYPE_THREAD_CURRENT, DQTAT_COM_NONE},
        (ABI::Windows::System::IDispatcherQueueController**)winrt::put_abi(queue));
    RecoverOrphans();
    recovered.count_down();
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) DispatchMessageW(&msg);
  });
  recovered.wait();
  object_hook =
      SetWinEventHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_NAMECHANGE, nullptr, PostWindowEvent, 0, 0,
                      WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
  move_hook =
      SetWinEventHook(EVENT_SYSTEM_MOVESIZESTART, EVENT_SYSTEM_MOVESIZEEND, nullptr,
                      PostWindowEvent, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
  if (object_hook == nullptr || move_hook == nullptr) {
    AppendErrorMessage(status) += "Could not watch for new windows.";
  }
}

void Stop() {
  if (object_hook) UnhookWinEvent(object_hook);
  if (move_hook) UnhookWinEvent(move_hook);
  object_hook = nullptr;
  move_hook = nullptr;
  if (queue_thread.joinable()) {
    if (queue) queue.ShutdownQueueAsync().get();
    PostThreadMessageW(GetThreadId(queue_thread.native_handle()), WM_QUIT, 0, 0);
    queue_thread.join();
    queue = nullptr;
  }
  for (auto& [hwnd, weak] : tracked) {
    auto window = weak.Lock();
    if (!window) continue;
    window->capture.reset();
    window->hwnd.store(nullptr);
    Vec<AppWindow::PopupMirror> popups;
    {
      auto lock = std::lock_guard(window->mutex);
      popups.swap(window->popups);
    }
    popups.clear();
    if (!restarting.load(std::memory_order_relaxed) &&
        window->mode.load(std::memory_order_relaxed) == AppWindow::Mode::Embedded) {
      SetEmbedded(window.Get(), hwnd, false);
      PostMessageW(hwnd, WM_CLOSE, 0, 0);
    }
  }
  tracked.clear();
  popup_index.clear();
  if (hidden_owner) {
    DestroyWindow(hidden_owner);
    hidden_owner = nullptr;
  }
  {
    auto lock = std::lock_guard(ui_mutex);
    ui_arrivals.appeared.clear();
    ui_arrivals.disappeared.clear();
    ui_arrivals.move_requests.clear();
  }
  ReleaseCaptureDevice();
}

void Tick() {
  if (object_hook == nullptr) return;
  ClientArrivals arrivals;
  {
    auto lock = std::lock_guard(ui_mutex);
    arrivals.appeared.swap(ui_arrivals.appeared);
    arrivals.disappeared.swap(ui_arrivals.disappeared);
    arrivals.move_requests.swap(ui_arrivals.move_requests);
  }
  for (auto& weak : arrivals.move_requests) {
    auto window = cast_if_present<AppWindow>(weak.Lock());
    if (window && window->input_action) PostMessageW(window->hwnd.load(), WM_CANCELMODE, 0, 0);
  }
  arrivals.Process();
}

}  // namespace automat::win32_wm

namespace automat::library {

AppWindow::AppWindow() = default;

AppWindow::AppWindow(const AppWindow& o) : ClientWindow(o) {
  mode.store(o.mode.load(std::memory_order_relaxed), std::memory_order_relaxed);
}

AppWindow::~AppWindow() {
  capture.reset();
  if (HWND hwnd = this->hwnd.load(); hwnd && !restarting.load(std::memory_order_relaxed)) {
    if (mode.load(std::memory_order_relaxed) == Mode::Embedded) {
      win32_wm::SetEmbedded(this, hwnd, false);
      PostMessageW(hwnd, WM_CLOSE, 0, 0);
    } else {
      RemovePropW(hwnd, win32_wm::kAutomatPID);
    }
  }
}

void AppWindow::DecorationPreferenceChanged() { WakeToys(); }

Ptr<Object> AppWindow::OnClone() const {
  auto window = MAKE_PTR(AppWindow, *this);
  LaunchClone(*this, *window);
  return window;
}

std::unique_ptr<ObjectToy> AppWindow::MakeToy(ui::Widget* parent) {
  return std::make_unique<win32_wm::AppWindowToy>(parent, *this);
}

void AppWindow::SerializeState(ObjectSerializer& writer) const {
  ClientWindow::SerializeState(writer);
  if (mode.load(std::memory_order_relaxed) == Mode::Connected) {
    StrView v = "connected";
    writer.Key("mode");
    writer.String(v.data(), v.size());
  }
  if (HWND hwnd = this->hwnd.load()) {
    writer.Key("hwnd");
    writer.Uint64((uint64_t)(uintptr_t)hwnd);
  }
}

bool AppWindow::DeserializeKey(ObjectDeserializer& d, StrView key) {
  if (key == "mode") {
    Status status;
    Str v;
    d.Get(v, status);
    mode.store(v == "connected" ? Mode::Connected : Mode::Embedded, std::memory_order_relaxed);
    return true;
  }
  if (key == "hwnd") {
    Status status;
    uint64_t v = 0;
    d.Get(v, status);
    prev_hwnd = (os::WindowHandle)(uintptr_t)v;
    return true;
  }
  return ClientWindow::DeserializeKey(d, key);
}

}  // namespace automat::library
