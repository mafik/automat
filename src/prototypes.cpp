// SPDX-FileCopyrightText: Copyright 2024 Automat Authors
// SPDX-License-Identifier: MIT
#include "prototypes.hpp"

#include "crop_tool.hpp"
#include "library_assembler.hpp"
#include "library_beta_shelf.hpp"
#include "library_buffer_adapters.hpp"
#include "library_data_offer.hpp"
#include "library_ffmpeg.hpp"
#include "library_file.hpp"
#include "library_gegl.hpp"
#include "library_gstreamer.hpp"
#include "library_hotkey.hpp"
#include "library_instruction_library.hpp"
#include "library_key_presser.hpp"
#include "library_macro_recorder.hpp"
#include "library_memory_scanner.hpp"
#include "library_mouse.hpp"
#include "library_number.hpp"
#include "library_primitive_adapter.hpp"
#include "library_process.hpp"
#include "library_program_launcher.hpp"
#include "library_sources.hpp"
#include "library_switch.hpp"
// TODO: re-enable TensorFlow once the embedded library stops costing ~400 MB
// #include "library_tensorflow.hpp"
#include "library_tesseract_ocr.hpp"
#include "library_timeline.hpp"
#include "library_timer.hpp"
#include "library_window.hpp"
#include "object.hpp"
#include "sync.hpp"
#include "x11.hpp"

#if defined(_WIN32)
#include "win32_window_manager.hpp"
#endif

// The libraries below are Linux-only. PipeWire has no Windows port and the
// Wayland compositor needs SCM_RIGHTS fd passing, which Windows AF_UNIX
// sockets lack.
#if defined(__linux__)
#include "library_mem_meld.hpp"
#include "library_pipewire.hpp"
#include "wayland.hpp"
#endif

using namespace automat::library;

namespace automat {

Optional<PrototypeLibrary> prototypes;

enum ToolbarVisibility {
  ShowInToolbar,
  HideInToolbar,
};

struct IndexHelper {
  PrototypeLibrary& lib;
  IndexHelper(PrototypeLibrary& lib) : lib(lib) {}
  template <typename T, ToolbarVisibility show_in_toolbar = ShowInToolbar, typename... Args>
  void Register(Args&&... args) {
    auto proto = MAKE_PTR(T, std::forward<Args>(args)...);
    lib.type_index[typeid(T)] = proto;
    lib.name_index[Str(proto->Name())] = proto;
    if (show_in_toolbar == ShowInToolbar) {
      lib.default_toolbar.push_back(proto);
    }
  }
};

PrototypeLibrary::PrototypeLibrary() {
  IndexHelper index(*this);

  index.Register<Switch>();
  index.Register<LinkedSwitch, HideInToolbar>(OnOff{});
  index.Register<PrimitiveAdapter, HideInToolbar>(Buffer{});
  index.Register<BufferSlice, HideInToolbar>();
  index.Register<PictureAdapter, HideInToolbar>(Buffer{}, PictureFormat{});
  index.Register<SamplesAdapter, HideInToolbar>(Buffer{}, SamplesFormat{});
  index.Register<TextAdapter, HideInToolbar>(Buffer{}, TextFormat{});
  index.Register<MemoryScanner, HideInToolbar>();
  index.Register<ProgramLauncher, HideInToolbar>();
  index.Register<Process, HideInToolbar>();
  index.Register<MacroRecorder>();
  index.Register<Timer>();
  index.Register<HotKey>();
  index.Register<KeyPresser>();
  index.Register<Mouse>();
  index.Register<MouseMove, HideInToolbar>();
  index.Register<MouseScrollY, HideInToolbar>();
  index.Register<MouseScrollX, HideInToolbar>();
  index.Register<MouseButtonEvent, HideInToolbar>(ui::PointerButton::Unknown, false);
  index.Register<MouseButtonPresser, HideInToolbar>();
  index.Register<Number>();
  index.Register<Timeline>();
  index.Register<OnOffTrack, HideInToolbar>(Str{});
  index.Register<Vec2Track, HideInToolbar>(Str{});
  index.Register<Float64Track, HideInToolbar>(Str{});
  index.Register<InstructionLibrary>();
  index.Register<Instruction, HideInToolbar>();
  index.Register<Register, HideInToolbar>(nullptr, 0);
  index.Register<Assembler>();
  index.Register<Window>();
  index.Register<TesseractOCR>();
  index.Register<Sources>();
#if defined(__linux__)
  index.Register<library::MemMeld, HideInToolbar>();
  index.Register<library::MemMeld::Cropped, HideInToolbar>();
#endif
  index.Register<Gear, HideInToolbar>();
  index.Register<BetaShelf>();
  index.Register<X11Window, HideInToolbar>();
  index.Register<File, HideInToolbar>();
  index.Register<File::Cropped, HideInToolbar>();
  index.Register<DataOffer, HideInToolbar>();
  index.Register<MediaFile, HideInToolbar>();
  index.Register<FfmpegDecoder, HideInToolbar>();
  // Every compiled-in GStreamer factory; the shelf presents them by klass.
  for (auto& factory : ListGstFactories()) {
    if (factory.name == "appsink") {
      index.Register<AppSinkBoundary, HideInToolbar>();
    } else if (factory.name == "appsrc") {
      index.Register<AppSrcBoundary, HideInToolbar>();
    } else {
      index.Register<GStreamerElement, HideInToolbar>(factory.name);
    }
  }
  index.Register<GStreamerShelf, HideInToolbar>();
  index.Register<MediaFile, HideInToolbar>();
  index.Register<FfmpegDecoder, HideInToolbar>();
  // Every registered GEGL operation; the shelf presents them by category.
  for (auto& op : ListGeglOperations()) {
    index.Register<GeglOperation, HideInToolbar>(op.name);
  }
  index.Register<GeglShelf, HideInToolbar>();
  // index.Register<TfTensor, HideInToolbar>();
  // index.Register<TfOp, HideInToolbar>("Square");
#if defined(__linux__)
  index.Register<WaylandWindow, HideInToolbar>();
  index.Register<PipeWireNode, HideInToolbar>();
  index.Register<PipeWireShelf, HideInToolbar>();
#endif
#if defined(_WIN32)
  index.Register<AppWindow, HideInToolbar>();
#endif
}

Object* PrototypeLibrary::Find(const std::type_info& type) {
  auto it = type_index.find(type);
  if (it != type_index.end()) {
    return it->second.get();
  }
  return nullptr;
}

Object* PrototypeLibrary::Find(StrView name) {
  auto it = name_index.find(name);
  if (it != name_index.end()) {
    return it->second.get();
  }
  return nullptr;
}

}  // namespace automat
