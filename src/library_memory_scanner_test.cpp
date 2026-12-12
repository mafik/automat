// SPDX-FileCopyrightText: Copyright 2026 Automat Authors
// SPDX-License-Identifier: MIT

// Warning: coded with a stochastic parrot

#include "library_memory_scanner.hpp"

#include <include/core/SkPath.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <random>
#include <stop_token>
#include <thread>

#include "address_space.hpp"
#include "gtest.hpp"
#include "library_buffer_adapters.hpp"
#include "math.hpp"
#include "memory_landmarks.hpp"
#include "tasks.hpp"
#include "time.hpp"
#include "toy.hpp"
#include "units.hpp"

using namespace automat;
using library::BufferSlice;
using library::MemoryScanner;
using library::PictureAdapter;
using library::SamplesAdapter;
using library::TextAdapter;

namespace {

constexpr Size kBlock = 8192;
constexpr Size kTextOverhang = 40;
constexpr uint64_t kRegionA = 0x7f0000100000;
constexpr uint64_t kRegionB = 0x7f0000200000;
constexpr AddressRange kWithoutA = {kRegionA + 0x80000, UINT64_MAX};
constexpr AddressRange kEverything = {0, UINT64_MAX};

struct TestMemory : Object {
  Vec<char> bytes;
  std::atomic<uint32_t> changes = 0;

  DEF_INTERFACE(TestMemory, Buffer, buffer, "Buffer")
  Locked<Buffer> OnLock(Span<char>& bytes) {
    bytes = obj->bytes;
    return AcquireLocked(obj->buffer.Bind());
  }
  std::atomic<uint32_t>* OnMonitor() { return &obj->changes; }
  DEF_END(buffer);

  INTERFACES(buffer_tbl);

  Ptr<Object> OnClone() const override { return MAKE_PTR(TestMemory); }

  void Write(Size offset, const Vec<char>& data) {
    memcpy(bytes.data() + offset, data.data(), data.size());
  }
};

struct WindowedMemory : Object {
  struct Mapping {
    uint64_t address;
    Size offset;
    Size size;
    bool resident;
  };
  Vec<char> storage;
  Vec<Mapping> mappings;
  AddressRange window = {0, UINT64_MAX};

  DEF_INTERFACE(WindowedMemory, Buffer, buffer, "Buffer")
  static constexpr int AddressSpaceIdx() { return SlotOf(address_space_tbl); }
  Locked<Buffer> OnLock(Span<char>& bytes) {
    bytes = obj->storage;
    return AcquireLocked(obj->buffer.Bind());
  }
  DEF_END(buffer);

  DEF_INTERFACE(WindowedMemory, AddressSpace, address_space, "Address space")
  Region OnFindLowerBound(uint64_t address) {
    for (const Mapping& mapping : obj->mappings) {
      uint64_t begin = std::max({mapping.address, address, obj->window.begin});
      uint64_t end = std::min(mapping.address + mapping.size, obj->window.end);
      if (begin >= end) continue;
      char* data = mapping.resident
                       ? obj->storage.data() + mapping.offset + (begin - mapping.address)
                       : nullptr;
      return {.remote_address = begin, .data = data, .size = end - begin, .writable = true};
    }
    return {};
  }
  DEF_END(address_space);

  INTERFACES(buffer_tbl, address_space_tbl);

  Ptr<Object> OnClone() const override { return MAKE_PTR(WindowedMemory); }

  void Map(uint64_t address, const Vec<char>& data, bool resident = true) {
    mappings.push_back({address, storage.size(), data.size(), resident});
    storage.insert(storage.end(), data.begin(), data.end());
  }
};

Vec<char> Words(Size n, uint32_t seed) {
  const char* words[] = {"memory", "picture", "table",  "records", "the",    "of",
                         "and",    "scanner", "window", "probe",   "row",    "a",
                         "is",     "with",    "every",  "bytes",   "zażółć", "gęślą",
                         "jaźń",   "pamięć",  "żółw",   "źdźbło",  "found",  "address"};
  std::mt19937 random(seed);
  Vec<char> text;
  while (true) {
    StrView word = words[random() % std::size(words)];
    if (text.size() + word.size() + 1 > n) break;
    text.insert(text.end(), word.begin(), word.end());
    text.push_back(random() % 12 == 0 ? '\n' : ' ');
  }
  text.resize(n, ' ');
  return text;
}

Vec<char> Noise(Size n, uint64_t seed) {
  std::mt19937_64 random(seed);
  Vec<char> bytes(n);
  for (char& byte : bytes) byte = (char)random();
  return bytes;
}

Vec<char> PointerTable(Size n) {
  std::mt19937_64 random(7);
  Vec<char> bytes(n);
  for (Size i = 0; i + 8 <= n; i += 8) {
    uint64_t pointer = 0x7f3a00000000ull + (random() % 0x1000000) * 16;
    memcpy(bytes.data() + i, &pointer, 8);
  }
  return bytes;
}

uint8_t PictureValue(int x, int y, int channel, uint32_t seed) {
  double v = 128 +
             55 * std::sin(x * 0.045 + channel * 1.3 + seed) * std::cos(y * 0.037 + seed * 0.7) +
             35 * std::sin(x * 0.011 * (channel + 1) + seed) * std::sin(y * 0.023 + channel) +
             20 * std::sin(x * 0.21 + channel) * std::sin(y * 0.17);
  if ((((uint32_t)(x / 37) * 73856093u) ^ ((uint32_t)(y / 29) * 19349663u)) % 5 == 0)
    v = v * 0.6 + 40;
  v += (int)((((uint32_t)x * 2654435761u) ^ ((uint32_t)y * 2246822519u) ^
              ((uint32_t)channel * 3266489917u)) %
             5) -
       2;
  return (uint8_t)std::clamp(v, 0.0, 255.0);
}

Vec<char> GrayPicture(int width, int height, int stride, uint32_t seed) {
  Vec<char> bytes(Size(stride) * height, 0);
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) bytes[Size(y) * stride + x] = PictureValue(x, y, 0, seed);
  }
  return bytes;
}

Vec<char> BgrxPicture(int width, int height, int stride, uint32_t seed) {
  Vec<char> bytes(Size(stride) * height, 0);
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      char* pixel = &bytes[Size(y) * stride + 4 * x];
      for (int channel = 0; channel < 3; ++channel)
        pixel[channel] = PictureValue(x, y, channel, seed);
      pixel[3] = (char)255;
    }
  }
  return bytes;
}

Vec<char> YuvFrame(int width, int height, uint32_t seed) {
  Vec<char> bytes = GrayPicture(width, height, width, seed);
  for (int plane = 1; plane <= 2; ++plane) {
    for (int y = 0; y < height / 2; ++y) {
      for (int x = 0; x < width / 2; ++x) {
        bytes.push_back((char)(128 + (PictureValue(2 * x, 2 * y, plane, seed) - 128) / 3));
      }
    }
  }
  return bytes;
}

Vec<char> Gray16Picture(int width, int height, uint32_t seed) {
  Vec<char> bytes(Size(width) * height * 2);
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      uint16_t v = (uint16_t)(PictureValue(x, y, 0, seed) * 3);
      memcpy(&bytes[(Size(y) * width + x) * 2], &v, 2);
    }
  }
  return bytes;
}

Vec<char> Records(int count, uint32_t seed) {
  Vec<char> bytes;
  std::mt19937 random(seed);
  for (int i = 0; i < count; ++i) {
    char record[24];
    uint32_t id = (uint32_t)i * 3 + 100 + seed, flags = 0x11, tag = 0xcafe, noise = random();
    double value = i * 0.5 + 1 + seed;
    memcpy(record, &id, 4);
    memcpy(record + 4, &flags, 4);
    memcpy(record + 8, &value, 8);
    memcpy(record + 16, &tag, 4);
    memcpy(record + 20, &noise, 4);
    bytes.insert(bytes.end(), record, record + 24);
  }
  return bytes;
}

Vec<char> Latin1Text(Size n) {
  const char* words[] = {
      "gr\xf6\xdf"
      "e",
      "\xfc"
      "ber",
      "caf\xe9",
      "d\xe9j\xe0",
      "na\xefve",
      "stra\xdf"
      "e",
      "m\xe4"
      "dchen",
      "und",
      "der",
      "fran\xe7"
      "ais",
      "\xe9t\xe9",
      "speicher",
      "bild",
      "tabelle",
      "les",
      "m\xe9moire",
      "f\xfcr",
      "h\xf4tel"};
  std::mt19937 random(5);
  Vec<char> text;
  while (text.size() < n) {
    StrView word = words[random() % std::size(words)];
    text.insert(text.end(), word.begin(), word.end());
    text.push_back(random() % 12 == 0 ? '\n' : ' ');
  }
  text.resize(n);
  return text;
}

Vec<char> Utf16Text(Size n) {
  const char* words[] = {"memory",  "picture", "table",  "records", "the",    "of",  "and",
                         "scanner", "address", "window", "probe",   "stride", "row", "a",
                         "is",      "with",    "every",  "bytes",   "found"};
  std::mt19937 random(3);
  Vec<char> text;
  while (text.size() < n) {
    StrView word = words[random() % std::size(words)];
    for (char c : word) text.insert(text.end(), {c, 0});
    text.insert(text.end(), {random() % 12 == 0 ? '\n' : ' ', 0});
  }
  text.resize(n);
  return text;
}

Vec<char> StereoFloat(int frames, double left_hz, double right_hz) {
  Vec<char> bytes(Size(frames) * 8);
  for (int i = 0; i < frames; ++i) {
    float left = 0.5f * (float)std::sin(2 * M_PI * left_hz * i / 48000.0);
    float right = 0.3f * (float)std::sin(2 * M_PI * right_hz * i / 48000.0 + 1);
    memcpy(&bytes[Size(i) * 8], &left, 4);
    memcpy(&bytes[Size(i) * 8 + 4], &right, 4);
  }
  return bytes;
}

Vec<char> MonoInt16(int frames, double low_hz, double high_hz) {
  Vec<char> bytes(Size(frames) * 2);
  for (int i = 0; i < frames; ++i) {
    int16_t v = (int16_t)(8000 * std::sin(2 * M_PI * low_hz * i / 44100.0) +
                          2000 * std::sin(2 * M_PI * high_hz * i / 44100.0));
    memcpy(&bytes[Size(i) * 2], &v, 2);
  }
  return bytes;
}

Vec<char> Counters(int count) {
  Vec<char> bytes(Size(count) * 4);
  for (int i = 0; i < count; ++i) {
    int32_t v = (1 << 20) + i * 3;
    memcpy(&bytes[Size(i) * 4], &v, 4);
  }
  return bytes;
}

Vec<char> MachineCode(Size n) {
  const char* code = (const char*)(void*)&SelectMemoryLandmarks;
  Vec<char> bytes(code, code + n);
  std::fill_n(bytes.begin(), 16, 0);
  return bytes;
}

void AppendBlock(Vec<char>& bytes, const Vec<char>& block) {
  bytes.insert(bytes.end(), block.begin(), block.end());
}

Ptr<TestMemory> MakeMixedMemory() {
  auto memory = MAKE_PTR(TestMemory);
  AppendBlock(memory->bytes, Vec<char>(kBlock, 0));
  AppendBlock(memory->bytes, Words(kBlock + kTextOverhang, 1));
  AppendBlock(memory->bytes, MachineCode(kBlock - kTextOverhang));
  AppendBlock(memory->bytes, Noise(kBlock, 2));
  AppendBlock(memory->bytes, PointerTable(kBlock));
  AppendBlock(memory->bytes, Vec<char>(kBlock, 0));
  return memory;
}

struct NamedBlock {
  StrView name;
  AddressRange range;
};

struct MixedMemory {
  Ptr<TestMemory> memory = MAKE_PTR(TestMemory);
  Vec<NamedBlock> blocks;

  void Append(StrView name, const Vec<char>& bytes) {
    blocks.push_back({name, {memory->bytes.size(), memory->bytes.size() + bytes.size()}});
    AppendBlock(memory->bytes, bytes);
  }

  AddressRange Block(StrView name) const {
    for (const NamedBlock& block : blocks) {
      if (block.name == name) return block.range;
    }
    return {};
  }
};

MixedMemory MakeEveryKindMemory() {
  MixedMemory m;
  m.Append("noise", Noise(65536, 11));
  m.Append("gray", GrayPicture(400, 300, 512, 1));
  m.Append("noise", Noise(65536, 12));
  m.Append("zeros", Vec<char>(65536, 0));
  m.Append("bgrx", BgrxPicture(320, 240, 1280, 2));
  m.Append("zeros", Vec<char>(65536, 0));
  m.Append("yuv", YuvFrame(640, 480, 3));
  m.Append("zeros", Vec<char>(65536, 0));
  m.Append("gray16", Gray16Picture(300, 200, 4));
  m.Append("zeros", Vec<char>(65536, 0));
  m.Append("utf8", Words(65536, 13));
  m.Append("records", Records(2000, 0));
  m.Append("random", Noise(65536, 14));
  m.Append("zeros", Vec<char>(32768, 0));
  m.Append("utf16", Utf16Text(65536));
  m.Append("zeros", Vec<char>(32768, 0));
  m.Append("latin1", Latin1Text(65536));
  m.Append("zeros", Vec<char>(32768, 0));
  m.Append("float", StereoFloat(8192, 440, 660));
  m.Append("zeros", Vec<char>(32768, 0));
  m.Append("int16", MonoInt16(16384, 300, 1250));
  m.Append("pattern", Vec<char>(16384, (char)0xab));
  m.Append("counters", Counters(4096));
  m.Append("zeros", Vec<char>(16384, 0));
  m.Append("code", MachineCode(65536));
  m.Append("zeros", Vec<char>(4096, 0));
  return m;
}

Ptr<MemoryScanner> MakeScanner(Buffer memory) {
  auto scanner = MAKE_PTR(MemoryScanner);
  scanner->memory->Connect(memory);
  return scanner;
}

Vec<Ptr<Object>> Results(MemoryScanner& scanner) {
  Vec<Ptr<Object>> results;
  scanner.results->Each([&](Object& result) {
    results.push_back(result.AcquirePtr());
    return LoopControl::Continue;
  });
  return results;
}

Vec<Object*> Objects(Span<const Ptr<Object>> ptrs) {
  Vec<Object*> objects;
  for (const Ptr<Object>& ptr : ptrs) objects.push_back(ptr.Get());
  return objects;
}

BufferSlice& SliceOf(Object& adapter) {
  if (auto* slice = dynamic_cast<BufferSlice*>(&adapter)) return *slice;
  Object* source = nullptr;
  if (auto* text = dynamic_cast<TextAdapter*>(&adapter)) {
    source = text->buffer->FindInterface().object_ptr;
  } else if (auto* picture = dynamic_cast<PictureAdapter*>(&adapter)) {
    source = picture->buffer->FindInterface().object_ptr;
  } else {
    source = dynamic_cast<SamplesAdapter&>(adapter).buffer->FindInterface().object_ptr;
  }
  return dynamic_cast<BufferSlice&>(*source);
}

bool ReadsBytes(Object& adapter, Span<const char> expected) {
  BufferGuard guard(SliceOf(adapter).buffer.Bind());
  return guard.bytes.size() == expected.size() &&
         std::equal(guard.bytes.begin(), guard.bytes.end(), expected.begin());
}

Span<const char> BytesOf(const TestMemory& memory, AddressRange range) {
  return Span<const char>(memory.bytes.data() + range.begin, range.end - range.begin);
}

uint64_t OverlapSize(AddressRange a, AddressRange b) {
  uint64_t begin = std::max(a.begin, b.begin), end = std::min(a.end, b.end);
  return end > begin ? end - begin : 0;
}

double Share(AddressRange range, AddressRange block) {
  return (double)OverlapSize(range, block) / (double)(block.end - block.begin);
}

template <typename T>
T* Covering(Span<const Ptr<Object>> results, AddressRange block) {
  T* covering = nullptr;
  uint64_t covered = 0;
  for (const Ptr<Object>& result : results) {
    auto* adapter = dynamic_cast<T*>(result.Get());
    if (adapter == nullptr) continue;
    uint64_t overlap = OverlapSize(SliceOf(*adapter).GetRange(), block);
    if (overlap > covered) {
      covering = adapter;
      covered = overlap;
    }
  }
  return covering;
}

template <typename Adapter>
Vec<Object*> ContentsOf(Adapter& adapter) {
  Vec<Object*> contents;
  adapter.contents->Each([&](Object& child) {
    contents.push_back(&child);
    return LoopControl::Continue;
  });
  return contents;
}

void ExpectOrdered(Span<const Ptr<Object>> results) {
  uint64_t previous_end = 0;
  for (const Ptr<Object>& result : results) {
    AddressRange range = SliceOf(*result).GetRange();
    EXPECT_LT(range.begin, range.end);
    EXPECT_LE(previous_end, range.begin);
    previous_end = range.end;
  }
}

void ExpectRange(AddressRange range, uint64_t begin, uint64_t end) {
  EXPECT_EQ(range.begin, begin);
  EXPECT_EQ(range.end, end);
}

Ptr<const MemoryScanner::Results> WaitForNewResults(MemoryScanner& scanner,
                                                    const MemoryScanner::Results* previous) {
  Ptr<const MemoryScanner::Results> results = scanner.PollResults();
  for (auto deadline = time::SteadyNow() + 10s;
       results.Get() == previous && time::SteadyNow() < deadline;) {
    std::this_thread::sleep_for(1ms);
    results = scanner.PollResults();
  }
  return results;
}

TEST(MemoryScannerTest, FindsBytesAndTextRegions) {
  auto memory = MakeMixedMemory();
  auto scanner = MakeScanner(memory->buffer.Bind());
  scanner->scan->Run();
  Vec<Ptr<Object>> results = Results(*scanner);
  ASSERT_EQ(results.size(), 4u);

  auto* text = dynamic_cast<TextAdapter*>(results[0].Get());
  ASSERT_NE(text, nullptr);
  EXPECT_EQ(text->format.encoding, TextFormat::Encoding::UTF8);
  EXPECT_EQ(ContentsOf(*text), Vec<Object*>{&SliceOf(*text)});
  ExpectRange(SliceOf(*text).GetRange(), kBlock, 2 * kBlock + kTextOverhang);

  const BufferHint::Kind kinds[] = {BufferHint::Kind::Code, BufferHint::Kind::Compressed,
                                    BufferHint::Kind::Pointers};
  for (int i = 1; i < 4; ++i) {
    auto* slice = dynamic_cast<BufferSlice*>(results[i].Get());
    ASSERT_NE(slice, nullptr) << i;
    EXPECT_EQ(slice->GetHint().kind, kinds[i - 1]) << i;
    ExpectRange(slice->GetRange(), (i + 1) * kBlock + (i == 1 ? kTextOverhang : 0),
                (i + 2) * kBlock);
  }

  for (Ptr<Object>& result : results) {
    EXPECT_TRUE(ReadsBytes(*result, BytesOf(*memory, SliceOf(*result).GetRange())));
  }
}

TEST(MemoryScannerTest, ReusesCachedAdapterWhenUnchangedAndWhenSameTypeChanges) {
  auto memory = MakeMixedMemory();
  auto scanner = MakeScanner(memory->buffer.Bind());
  scanner->scan->Run();
  Vec<Ptr<Object>> first = Results(*scanner);
  ASSERT_EQ(first.size(), 4u);
  ASSERT_NE(dynamic_cast<TextAdapter*>(first[0].Get()), nullptr);

  scanner->scan->Run();
  EXPECT_EQ(Objects(Results(*scanner)), Objects(first));

  Vec<char> other_text = Words(kBlock + kTextOverhang, 9);
  memory->Write(kBlock, other_text);
  scanner->scan->Run();
  EXPECT_EQ(Objects(Results(*scanner)), Objects(first));
  EXPECT_TRUE(ReadsBytes(*first[0], other_text));

  memory->Write(kBlock, Noise(kBlock, 3));
  scanner->scan->Run();
  Vec<Ptr<Object>> after_noise = Results(*scanner);
  ASSERT_EQ(after_noise.size(), 4u);
  EXPECT_NE(after_noise[0].Get(), first[0].Get());
  auto* slice = dynamic_cast<BufferSlice*>(after_noise[0].Get());
  ASSERT_NE(slice, nullptr);
  EXPECT_EQ(slice->GetHint().kind, BufferHint::Kind::Compressed);
  ExpectRange(slice->GetRange(), kBlock, 2 * kBlock);
  for (int i = 1; i < 4; ++i) EXPECT_EQ(after_noise[i].Get(), first[i].Get()) << i;
}

TEST(MemoryScannerTest, CacheSurvivesWindowShift) {
  auto memory = MAKE_PTR(WindowedMemory);
  Vec<char> a = Noise(2 * kBlock, 4);
  memory->Map(kRegionA, a);
  memory->Map(kRegionB, Words(2 * kBlock, 5));
  auto scanner = MakeScanner(memory->buffer.Bind());

  scanner->scan->Run();
  Vec<Ptr<Object>> both = Results(*scanner);
  ASSERT_EQ(both.size(), 2u);
  auto* slice_a = dynamic_cast<BufferSlice*>(both[0].Get());
  ASSERT_NE(slice_a, nullptr);
  EXPECT_EQ(slice_a->GetHint().kind, BufferHint::Kind::Compressed);
  ExpectRange(slice_a->GetRange(), kRegionA, kRegionA + a.size());
  EXPECT_TRUE(ReadsBytes(*both[0], a));
  ASSERT_NE(dynamic_cast<TextAdapter*>(both[1].Get()), nullptr);
  ExpectRange(SliceOf(*both[1]).GetRange(), kRegionB, kRegionB + 2 * kBlock);

  memory->window = kWithoutA;
  scanner->scan->Run();
  EXPECT_EQ(Objects(Results(*scanner)), Vec<Object*>{both[1].Get()});

  memory->window = kEverything;
  scanner->scan->Run();
  EXPECT_EQ(Objects(Results(*scanner)), Objects(both));

  auto other = MAKE_PTR(WindowedMemory);
  other->Map(kRegionA, a);
  other->Map(kRegionB, Words(2 * kBlock, 5));
  scanner->memory->Connect(other->buffer.Bind());
  scanner->scan->Run();
  Vec<Ptr<Object>> switched = Results(*scanner);
  ASSERT_EQ(switched.size(), 2u);
  for (int i = 0; i < 2; ++i) {
    EXPECT_NE(switched[i].Get(), both[i].Get()) << i;
    EXPECT_TRUE(both[i]->Owners().empty()) << i;
    EXPECT_EQ(SliceOf(*switched[i]).source->FindInterface().object_ptr, other.Get()) << i;
  }
}

TEST(MemoryScannerTest, ExtractRemovesFromResultsAndAllowsExtractInsideEach) {
  auto memory = MakeMixedMemory();
  auto scanner = MakeScanner(memory->buffer.Bind());
  scanner->scan->Run();
  Vec<Ptr<Object>> before = Results(*scanner);
  ASSERT_EQ(before.size(), 4u);
  ASSERT_EQ(Objects(before[0]->Owners()), Vec<Object*>{scanner.Get()});

  Ptr<Object> extracted = scanner->results->Extract(*before[0]);
  EXPECT_EQ(extracted.Get(), before[0].Get());
  EXPECT_TRUE(extracted->Owners().empty());
  EXPECT_FALSE(scanner->results->Extract(*before[0]));
  Vec<Ptr<Object>> remaining = Results(*scanner);
  EXPECT_EQ(Objects(remaining), (Vec<Object*>{before[1].Get(), before[2].Get(), before[3].Get()}));

  Vec<Ptr<Object>> taken;
  scanner->results->Each([&](Object& result) {
    taken.push_back(scanner->results->Extract(result));
    return LoopControl::Continue;
  });
  EXPECT_EQ(Objects(taken), Objects(remaining));
  EXPECT_TRUE(Results(*scanner).empty());

  scanner->scan->Run();
  Vec<Ptr<Object>> rescanned = Results(*scanner);
  ASSERT_EQ(rescanned.size(), 4u);
  for (Ptr<Object>& result : rescanned) {
    EXPECT_FALSE(std::ranges::contains(Objects(before), result.Get()));
  }
}

TEST(MemoryScannerTest, HandlesMissingPagesAndShortBuffers) {
  auto memory = MAKE_PTR(WindowedMemory);
  memory->Map(0x10000, Noise(kBlock, 6), false);
  Vec<char> present = Noise(kBlock, 7);
  memory->Map(0x20000, present);
  auto scanner = MakeScanner(memory->buffer.Bind());
  scanner->scan->Run();
  Vec<Ptr<Object>> results = Results(*scanner);
  ASSERT_EQ(results.size(), 1u);
  ExpectRange(SliceOf(*results[0]).GetRange(), 0x20000, 0x20000 + kBlock);
  EXPECT_TRUE(ReadsBytes(*results[0], present));

  auto missing = MAKE_PTR(BufferSlice, memory->buffer.Bind(), AddressRange{0x10000, 0x12000});
  EXPECT_TRUE(ReadsBytes(*missing, {}));

  auto tiny = MAKE_PTR(TestMemory);
  for (int i = 0; i < 32; ++i) tiny->bytes.push_back((char)(i * 37 + 1));
  auto tiny_scanner = MakeScanner(tiny->buffer.Bind());
  tiny_scanner->scan->Run();
  Vec<Ptr<Object>> tiny_results = Results(*tiny_scanner);
  ASSERT_EQ(tiny_results.size(), 1u);
  auto* slice = dynamic_cast<BufferSlice*>(tiny_results[0].Get());
  ASSERT_NE(slice, nullptr);
  EXPECT_EQ(slice->GetHint().kind, BufferHint::Kind::Data);
  ExpectRange(slice->GetRange(), 0, 32);
  EXPECT_TRUE(ReadsBytes(*slice, tiny->bytes));
}

struct MemoryScannerWorkersTest : testing::Test {
  std::stop_source stop_source;

  void SetUp() override { StartWorkerThreads(stop_source.get_token()); }

  void TearDown() override {
    stop_source.request_stop();
    JoinWorkerThreads();
  }
};

TEST_F(MemoryScannerWorkersTest, PollResultsSchedulesAndCoalesces) {
  auto memory = MAKE_PTR(TestMemory);
  AppendBlock(memory->bytes, Vec<char>(kBlock, 0));
  AppendBlock(memory->bytes, Words(kBlock, 8));
  AppendBlock(memory->bytes, Vec<char>(kBlock, 0));
  auto scanner = MakeScanner(memory->buffer.Bind());

  Ptr<const MemoryScanner::Results> empty = scanner->PollResults();
  EXPECT_TRUE(empty->adapters.empty());
  std::this_thread::sleep_for(100ms);
  EXPECT_EQ(scanner->PollResults().Get(), empty.Get());

  EXPECT_EQ(scanner->PollResults(time::SteadyNow()).Get(), empty.Get());
  Ptr<const MemoryScanner::Results> found = WaitForNewResults(*scanner, empty.Get());
  ASSERT_EQ(found->adapters.size(), 1u);
  ASSERT_NE(dynamic_cast<TextAdapter*>(found->adapters[0].Get()), nullptr);

  memory->Write(kBlock, Noise(kBlock, 9));
  EXPECT_EQ(scanner->PollResults(time::SteadyPoint::max()).Get(), found.Get());
  std::this_thread::sleep_for(100ms);
  EXPECT_EQ(scanner->PollResults().Get(), found.Get());

  memory->changes.fetch_add(1, std::memory_order_relaxed);
  scanner->PollResults(time::SteadyNow());
  Ptr<const MemoryScanner::Results> updated = WaitForNewResults(*scanner, found.Get());
  ASSERT_EQ(updated->adapters.size(), 1u);
  auto* slice = dynamic_cast<BufferSlice*>(updated->adapters[0].Get());
  ASSERT_NE(slice, nullptr);
  EXPECT_EQ(slice->GetHint().kind, BufferHint::Kind::Compressed);

  Ptr<Object> extracted = scanner->results->Extract(*slice);
  EXPECT_EQ(extracted.Get(), slice);
  Ptr<const MemoryScanner::Results> after_extract = scanner->PollResults();
  EXPECT_NE(after_extract.Get(), updated.Get());
  EXPECT_TRUE(after_extract->adapters.empty());
  scanner->PollResults(time::SteadyNow());
  Ptr<const MemoryScanner::Results> replaced = WaitForNewResults(*scanner, after_extract.Get());
  ASSERT_EQ(replaced->adapters.size(), 1u);
  EXPECT_NE(replaced->adapters[0].Get(), extracted.Get());

  auto windowed = MAKE_PTR(WindowedMemory);
  windowed->Map(kRegionA, Noise(2 * kBlock, 4));
  windowed->Map(kRegionB, Words(2 * kBlock, 5));
  auto unmonitored_scanner = MakeScanner(windowed->buffer.Bind());
  const time::SteadyPoint before_scan = time::SteadyNow();
  Ptr<const MemoryScanner::Results> none = unmonitored_scanner->PollResults(before_scan);
  Ptr<const MemoryScanner::Results> both = WaitForNewResults(*unmonitored_scanner, none.Get());
  ASSERT_EQ(both->adapters.size(), 2u);

  windowed->window = kWithoutA;
  EXPECT_EQ(unmonitored_scanner->PollResults(before_scan).Get(), both.Get());
  std::this_thread::sleep_for(100ms);
  EXPECT_EQ(unmonitored_scanner->PollResults().Get(), both.Get());

  unmonitored_scanner->PollResults(time::SteadyNow());
  Ptr<const MemoryScanner::Results> without_a = WaitForNewResults(*unmonitored_scanner, both.Get());
  EXPECT_EQ(Objects(without_a->adapters), Vec<Object*>{both->adapters[1].Get()});
}

TEST(MemoryScannerTest, RespectsMaxResultsLimit) {
  auto memory = MAKE_PTR(TestMemory);
  for (uint32_t i = 0; i < 130; ++i) {
    AppendBlock(memory->bytes, Words(1024, i));
    AppendBlock(memory->bytes, Noise(1024, i));
  }
  auto scanner = MakeScanner(memory->buffer.Bind());
  scanner->scan->Run();
  Vec<Ptr<Object>> results = Results(*scanner);
  EXPECT_EQ(results.size(), (Size)MemoryScanner::kMaxResults);
  ExpectOrdered(results);
  for (Ptr<Object>& result : results) {
    EXPECT_TRUE(ReadsBytes(*result, BytesOf(*memory, SliceOf(*result).GetRange())));
  }
}

TEST(MemoryScannerTest, FindsPictures) {
  using enum PictureFormat::Pixel;
  MixedMemory m = MakeEveryKindMemory();
  auto scanner = MakeScanner(m.memory->buffer.Bind());
  scanner->scan->Run();
  Vec<Ptr<Object>> results = Results(*scanner);
  ExpectOrdered(results);
  struct ExpectedPicture {
    StrView block;
    PictureFormat format;
    uint64_t size;
  };
  const ExpectedPicture expected_pictures[] = {
      {"gray", {.pixel = Gray8, .row_stride = 512, .width = 400, .height = 300}, 512 * 300},
      {"bgrx", {.pixel = BGRX32, .row_stride = 1280, .width = 320, .height = 240}, 1280 * 240},
      {"yuv",
       {.pixel = YUV420,
        .row_stride = 640,
        .width = 640,
        .height = 480,
        .chroma_row_stride = 320,
        .u_plane_offset = 640 * 480,
        .v_plane_offset = 640 * 480 + 320 * 240},
       640 * 480 * 3 / 2},
      {"gray16", {.pixel = Gray16, .row_stride = 600, .width = 300, .height = 200}, 600 * 200},
  };
  for (const ExpectedPicture& expected : expected_pictures) {
    AddressRange block = m.Block(expected.block);
    auto* picture = Covering<PictureAdapter>(results, block);
    ASSERT_NE(picture, nullptr) << expected.block;
    EXPECT_EQ(picture->format, expected.format) << expected.block;
    AddressRange range = SliceOf(*picture).GetRange();
    EXPECT_NEAR((double)range.begin, (double)block.begin, expected.format.row_stride)
        << expected.block;
    EXPECT_EQ(range.end - range.begin, expected.size) << expected.block;
    EXPECT_EQ(ContentsOf(*picture), Vec<Object*>{&SliceOf(*picture)}) << expected.block;
    EXPECT_TRUE(ReadsBytes(*picture, BytesOf(*m.memory, range))) << expected.block;
  }
}

TEST(MemoryScannerTest, FindsTables) {
  MixedMemory m = MakeEveryKindMemory();
  auto scanner = MakeScanner(m.memory->buffer.Bind());
  scanner->scan->Run();
  Vec<Ptr<Object>> results = Results(*scanner);
  AddressRange block = m.Block("records");
  auto* table = Covering<BufferSlice>(results, block);
  ASSERT_NE(table, nullptr);
  EXPECT_EQ(table->GetHint(), (BufferHint{.kind = BufferHint::Kind::Data, .period = 24}));
  AddressRange range = table->GetRange();
  EXPECT_NEAR((double)range.begin, (double)block.begin, 24);
  EXPECT_NEAR((double)range.end, (double)block.end, 48);
  EXPECT_EQ((range.end - range.begin) % 24, 0u);
  EXPECT_TRUE(ReadsBytes(*table, BytesOf(*m.memory, range)));
}

TEST(MemoryScannerTest, FindsSamples) {
  using enum SamplesFormat::Kind;
  MixedMemory m = MakeEveryKindMemory();
  auto scanner = MakeScanner(m.memory->buffer.Bind());
  scanner->scan->Run();
  Vec<Ptr<Object>> results = Results(*scanner);
  struct ExpectedSamples {
    StrView block;
    SamplesFormat format;
    double share;
  };
  const ExpectedSamples expected_samples[] = {
      {"float", {.kind = Float32, .channels = 2}, 0.95},
      {"int16", {.kind = Int16, .channels = 1}, 0.95},
      {"counters", {.kind = Int32, .channels = 1}, 0.9},
  };
  for (const ExpectedSamples& expected : expected_samples) {
    AddressRange block = m.Block(expected.block);
    auto* samples = Covering<SamplesAdapter>(results, block);
    ASSERT_NE(samples, nullptr) << expected.block;
    EXPECT_EQ(samples->format, expected.format) << expected.block;
    AddressRange range = SliceOf(*samples).GetRange();
    EXPECT_GT(Share(range, block), expected.share) << expected.block;
    EXPECT_LE(block.begin, range.begin) << expected.block;
    EXPECT_LE(range.end, block.end) << expected.block;
    EXPECT_EQ(ContentsOf(*samples), Vec<Object*>{&SliceOf(*samples)}) << expected.block;
    EXPECT_TRUE(ReadsBytes(*samples, BytesOf(*m.memory, range))) << expected.block;
  }
}

TEST(MemoryScannerTest, FindsTextInEveryEncoding) {
  using enum TextFormat::Encoding;
  MixedMemory m = MakeEveryKindMemory();
  auto scanner = MakeScanner(m.memory->buffer.Bind());
  scanner->scan->Run();
  Vec<Ptr<Object>> results = Results(*scanner);
  struct ExpectedText {
    StrView block;
    TextFormat::Encoding encoding;
  };
  const ExpectedText expected_texts[] = {{"utf8", UTF8}, {"latin1", Latin1}, {"utf16", UTF16LE}};
  for (const ExpectedText& expected : expected_texts) {
    AddressRange block = m.Block(expected.block);
    auto* text = Covering<TextAdapter>(results, block);
    ASSERT_NE(text, nullptr) << expected.block;
    EXPECT_EQ(text->format.encoding, expected.encoding) << expected.block;
    AddressRange range = SliceOf(*text).GetRange();
    EXPECT_GT(Share(range, block), 0.95) << expected.block;
    EXPECT_LE(range.end, block.end + 4096) << expected.block;
    EXPECT_GE(range.begin + 4096, block.begin) << expected.block;
    EXPECT_EQ(ContentsOf(*text), Vec<Object*>{&SliceOf(*text)}) << expected.block;
    EXPECT_TRUE(ReadsBytes(*text, BytesOf(*m.memory, range))) << expected.block;
  }
}

TEST(MemoryScannerTest, ReusesAdaptersWhileContentsChange) {
  MixedMemory m;
  m.Append("noise", Noise(65536, 21));
  m.Append("bgrx", BgrxPicture(320, 240, 1280, 2));
  m.Append("zeros", Vec<char>(65536, 0));
  m.Append("records", Records(2000, 0));
  m.Append("noise", Noise(65536, 22));
  m.Append("zeros", Vec<char>(32768, 0));
  m.Append("float", StereoFloat(8192, 440, 660));
  m.Append("zeros", Vec<char>(32768, 0));
  auto scanner = MakeScanner(m.memory->buffer.Bind());
  scanner->scan->Run();
  Vec<Ptr<Object>> first = Results(*scanner);
  auto* picture = Covering<PictureAdapter>(first, m.Block("bgrx"));
  auto* table = Covering<BufferSlice>(first, m.Block("records"));
  auto* samples = Covering<SamplesAdapter>(first, m.Block("float"));
  ASSERT_NE(picture, nullptr);
  ASSERT_NE(table, nullptr);
  ASSERT_NE(samples, nullptr);
  ASSERT_EQ(table->GetHint().period, 24u);

  Vec<char> other_picture = BgrxPicture(320, 240, 1280, 5);
  Vec<char> other_records = Records(2000, 9);
  Vec<char> other_sound = StereoFloat(8192, 523, 784);
  m.memory->Write(m.Block("bgrx").begin, other_picture);
  m.memory->Write(m.Block("records").begin, other_records);
  m.memory->Write(m.Block("float").begin, other_sound);
  scanner->scan->Run();
  EXPECT_EQ(Objects(Results(*scanner)), Objects(first));
  for (Object* adapter : Vec<Object*>{picture, table, samples}) {
    AddressRange range = SliceOf(*adapter).GetRange();
    EXPECT_TRUE(ReadsBytes(*adapter, BytesOf(*m.memory, range))) << adapter->Name();
  }
  EXPECT_TRUE(ReadsBytes(*picture, other_picture));

  m.memory->Write(m.Block("bgrx").begin, Noise(other_picture.size(), 23));
  scanner->scan->Run();
  Vec<Ptr<Object>> after_noise = Results(*scanner);
  EXPECT_FALSE(std::ranges::contains(Objects(after_noise), picture));
  auto* noise = Covering<BufferSlice>(after_noise, m.Block("bgrx"));
  ASSERT_NE(noise, nullptr);
  EXPECT_EQ(noise->GetHint().kind, BufferHint::Kind::Compressed);
  EXPECT_GT(Share(noise->GetRange(), m.Block("bgrx")), 0.99);
  EXPECT_TRUE(std::ranges::contains(Objects(after_noise), table));
  EXPECT_TRUE(std::ranges::contains(Objects(after_noise), samples));
}

TEST(MemoryScannerTest, TrimsTextAtPicture) {
  MixedMemory m;
  m.Append("noise", Noise(65536, 31));
  m.Append("utf8", Words(16384, 32));
  m.Append("bgrx", BgrxPicture(320, 240, 1280, 2));
  m.Append("zeros", Vec<char>(65536, 0));
  auto scanner = MakeScanner(m.memory->buffer.Bind());
  scanner->scan->Run();
  Vec<Ptr<Object>> results = Results(*scanner);
  ExpectOrdered(results);
  auto* text = Covering<TextAdapter>(results, m.Block("utf8"));
  auto* picture = Covering<PictureAdapter>(results, m.Block("bgrx"));
  ASSERT_NE(text, nullptr);
  ASSERT_NE(picture, nullptr);
  AddressRange text_range = SliceOf(*text).GetRange();
  AddressRange picture_range = SliceOf(*picture).GetRange();
  EXPECT_LE(text_range.end, picture_range.begin);
  EXPECT_GT(Share(text_range, m.Block("utf8")), 0.95);
  EXPECT_NEAR((double)picture_range.begin, (double)m.Block("bgrx").begin, 1280);
  EXPECT_EQ(picture->format.height, 240u);
}

TEST(MemoryScannerTest, JoinsPicturesLast) {
  MixedMemory m;
  for (uint32_t i = 0; i < 130; ++i) {
    if (i == 65) {
      m.Append("zeros", Vec<char>(65536, 0));
      m.Append("bgrx", BgrxPicture(320, 240, 1280, 2));
      m.Append("zeros", Vec<char>(65536, 0));
    }
    m.Append("utf8", Words(1024, i));
    m.Append("noise", Noise(1024, i));
  }
  auto scanner = MakeScanner(m.memory->buffer.Bind());
  scanner->scan->Run();
  Vec<Ptr<Object>> results = Results(*scanner);
  EXPECT_EQ(results.size(), (Size)MemoryScanner::kMaxResults);
  ExpectOrdered(results);
  auto* picture = Covering<PictureAdapter>(results, m.Block("bgrx"));
  ASSERT_NE(picture, nullptr);
  EXPECT_EQ(
      picture->format,
      (PictureFormat{
          .pixel = PictureFormat::Pixel::BGRX32, .row_stride = 1280, .width = 320, .height = 240}));
  for (Ptr<Object>& result : results) {
    AddressRange range = SliceOf(*result).GetRange();
    EXPECT_TRUE(ReadsBytes(*result, BytesOf(*m.memory, range)));
  }
}

TEST(MemoryScannerTest, ReanalysesEmptyGroupAfterMutation) {
  MixedMemory m;
  m.Append("zeros", Vec<char>(32768, 0));
  Vec<char> fake_table(48000, 0);
  for (Size i = 0; i < fake_table.size(); ++i) {
    uint32_t x = (uint32_t)(i / 24) * 2654435761u + (uint32_t)(i % 24) * 2246822519u;
    fake_table[i] = (char)((i % 24 == 0 && i < 12000) ? 0x55 : ((x >> 16) & 0xff));
  }
  m.Append("slot", fake_table);
  m.Append("zeros", Vec<char>(32768, 0));
  auto scanner = MakeScanner(m.memory->buffer.Bind());
  scanner->scan->Run();
  scanner->scan->Run();
  auto* before = Covering<BufferSlice>(Results(*scanner), m.Block("slot"));
  ASSERT_NE(before, nullptr);
  EXPECT_EQ(before->GetHint().period, 0u);

  m.memory->Write(m.Block("slot").begin, Records(2000, 3));
  scanner->scan->Run();
  Vec<Ptr<Object>> after = Results(*scanner);
  auto* table = Covering<BufferSlice>(after, m.Block("slot"));
  ASSERT_NE(table, nullptr);
  EXPECT_EQ(table->GetHint().period, 24u);

  scanner->scan->Run();
  EXPECT_EQ(Objects(Results(*scanner)), Objects(after));
}

struct TestParent : ui::Widget {
  using Widget::Widget;
  SkPath Shape() const override { return SkPath(); }
};

void TickFrames(ObjectToy& toy, time::Timer& timer, int frames) {
  for (int i = 0; i < frames; ++i) {
    timer.last = timer.now;
    timer.now += time::FromSeconds(1.0 / 60);
    timer.d = 1.0 / 60;
    toy.Tick(timer);
  }
}

Vec<Toy*> LensToys(ObjectToy& toy) {
  Vec<Toy*> lenses;
  for (ui::Widget* child : toy.layers) {
    if (auto* lens = dynamic_cast<Toy*>(child)) lenses.push_back(lens);
  }
  return lenses;
}

Rect LensRect(const Toy& lens) {
  return lens.local_to_parent.asM33().mapRect(lens.CoarseBounds().rect);
}

float LensArea(ObjectToy& toy) {
  float area = 0;
  for (Toy* lens : LensToys(toy)) area += LensRect(*lens).Area();
  return area;
}

void ExpectCircle(Rect bounds, float radius) {
  EXPECT_FLOAT_EQ(bounds.left, -radius);
  EXPECT_FLOAT_EQ(bounds.bottom, -radius);
  EXPECT_FLOAT_EQ(bounds.right, radius);
  EXPECT_FLOAT_EQ(bounds.top, radius);
}

void ExpectLensesInsideTheWater(ObjectToy& toy, const MemoryScanner::Results& results,
                                float radius) {
  constexpr float kWaterShare = 0.853f;
  Vec<Toy*> lenses = LensToys(toy);
  ASSERT_EQ(lenses.size(), results.adapters.size());
  Vec<std::pair<uint64_t, float>> heights;
  for (Toy* lens : lenses) {
    auto adapter = lens->owner.Lock();
    ASSERT_NE(adapter, nullptr);
    EXPECT_TRUE(
        std::ranges::any_of(results.adapters, [&](const Ptr<Object>& a) { return a == adapter; }));
    Rect rect = LensRect(*lens);
    EXPECT_GT(rect.Width(), 0);
    for (Vec2 corner : {Vec2(rect.left, rect.bottom), Vec2(rect.left, rect.top),
                        Vec2(rect.right, rect.bottom), Vec2(rect.right, rect.top)}) {
      EXPECT_LT(Length(corner), kWaterShare * radius);
    }
    heights.push_back({SliceOf(*adapter).GetRange().begin, rect.CenterY()});
  }
  std::ranges::sort(heights);
  for (Size i = 1; i < heights.size(); ++i) {
    EXPECT_LE(heights[i - 1].second, heights[i].second + 0.1_mm) << i;
  }
}

TEST(MemoryScannerTest, ToyLaysOutTheResultsInTheWaterAndDisconnects) {
  MixedMemory m = MakeEveryKindMemory();
  auto scanner = MakeScanner(m.memory->buffer.Bind());
  scanner->scan->Run();
  Ptr<const MemoryScanner::Results> results = scanner->PollResults();
  ASSERT_GE(results->adapters.size(), 8u);

  TestParent parent(nullptr);
  std::unique_ptr<ObjectToy> toy = scanner->MakeToy(&parent);
  ExpectCircle(toy->Shape().getBounds(), 5_cm);
  ExpectCircle(toy->CoarseBounds().rect, 5_cm);
  Vec2AndDir start = toy->ArgStart(MemoryScanner::memory_tbl);
  EXPECT_FLOAT_EQ(start.pos.x, 0);
  EXPECT_FLOAT_EQ(start.pos.y, -5_cm);
  EXPECT_NEAR(start.dir.ToDegrees(), -90, 1e-3);

  time::Timer timer;
  TickFrames(*toy, timer, 1);
  ASSERT_EQ(LensToys(*toy).size(), results->adapters.size());
  EXPECT_FLOAT_EQ(LensArea(*toy), 0);
  TickFrames(*toy, timer, 5);
  EXPECT_GT(LensArea(*toy), 0);
  TickFrames(*toy, timer, 600);
  ExpectLensesInsideTheWater(*toy, *results, 5_cm);
  for (Toy* lens : LensToys(*toy)) EXPECT_GT(lens->shadow_elevation, 0);

  scanner->memory->Disconnect();
  scanner->scan->Run();
  ASSERT_TRUE(scanner->PollResults()->adapters.empty());
  TickFrames(*toy, timer, 1);
  EXPECT_EQ(LensToys(*toy).size(), results->adapters.size());
  float area = LensArea(*toy);
  TickFrames(*toy, timer, 3);
  EXPECT_LT(LensArea(*toy), area);
  TickFrames(*toy, timer, 600);
  EXPECT_TRUE(LensToys(*toy).empty());
}

TEST(MemoryScannerTest, ToyShiftsLayoutWhenAddressWindowMoves) {
  auto memory = MAKE_PTR(WindowedMemory);
  Vec<char> text = Words(kBlock, 7);
  Vec<char> noise = Noise(kBlock, 8);
  memory->storage.resize(4 * kBlock, 0);
  memcpy(memory->storage.data(), text.data(), kBlock);
  memcpy(memory->storage.data() + kBlock, noise.data(), kBlock);
  memcpy(memory->storage.data() + 2 * kBlock, text.data(), kBlock);
  memcpy(memory->storage.data() + 3 * kBlock, noise.data(), kBlock);
  memory->mappings = {
      {.address = kRegionA, .offset = 0, .size = 2 * kBlock, .resident = true},
      {.address = kRegionB, .offset = 2 * kBlock, .size = 2 * kBlock, .resident = true},
  };
  memory->window = {kRegionA, kRegionB + 2 * kBlock};

  auto scanner = MakeScanner(memory->buffer.Bind());
  scanner->scan->Run();

  TestParent parent(nullptr);
  std::unique_ptr<ObjectToy> toy = scanner->MakeToy(&parent);
  time::Timer timer;
  TickFrames(*toy, timer, 200);
  Vec<Toy*> lenses = LensToys(*toy);
  ASSERT_GE(lenses.size(), 2u);
  float top_before = -INFINITY;
  Object* upper_adapter = nullptr;
  for (Toy* lens : lenses) {
    float y = LensRect(*lens).CenterY();
    if (y > top_before) {
      top_before = y;
      upper_adapter = lens->owner.GetUnsafe();
    }
  }
  ASSERT_NE(upper_adapter, nullptr);
  EXPECT_GT(top_before, 0);

  memory->mappings.push_back(
      {.address = kRegionB + 0x100000, .offset = 2 * kBlock, .size = 2 * kBlock, .resident = true});
  memory->window = {kRegionB, kRegionB + 0x100000 + 2 * kBlock};
  timer.last = timer.now;
  timer.now += 200ms;
  timer.d = 0;
  toy->Tick(timer);
  float shifted_y = 0;
  for (Toy* lens : LensToys(*toy)) {
    if (lens->owner.GetUnsafe() == upper_adapter) shifted_y = LensRect(*lens).CenterY();
  }
  EXPECT_LT(shifted_y, top_before - 1_cm);
}

}  // namespace
