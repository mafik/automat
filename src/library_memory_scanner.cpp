// SPDX-FileCopyrightText: Copyright 2026 Automat Authors
// SPDX-License-Identifier: MIT

// Warning: coded with a stochastic parrot

#include "library_memory_scanner.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <mutex>
#include <utility>

#include "address_space.hpp"
#include "error_recovery.hpp"
#include "library_buffer_adapters.hpp"
#include "memory_formats.hpp"
#include "memory_landmarks.hpp"
#include "optional.hpp"

namespace automat::library {

namespace {

constexpr Size kProbeSize = 512;
constexpr Size kMinProbe = 64;
constexpr uint64_t kRefineResolution = 4096;
constexpr int kRefineSteps = 12;
constexpr uint32_t kShortRunProbes = 1;
constexpr uint64_t kEdgeSearch = 65536;
constexpr uint64_t kAnalysisBytesPerProbe = 24576;
constexpr uint64_t kMinAnalysisBytes = 96 * 1024 * 1024;
constexpr uint64_t kPictureAnalysisBytes = 1024 * 1024;
constexpr uint64_t kPictureFloorBytes = 64 * 1024;
constexpr uint64_t kRecordSizeBytes = 16 * 1024;
constexpr uint64_t kSampleRunBytes = 160 * 1024;
constexpr Size kScratchBytes = 512 * 1024;
constexpr Size kSecondScratch = 256 * 1024;

constexpr float kEmptyZero = 0.97f;
constexpr float kTextShare = 0.95f;
constexpr float kTextZero = 0.25f;
constexpr float kTextLetters = 0.1487f;
constexpr float kTextRough = 0.5f;
constexpr float kUtf8Valid = 0.9f;
constexpr float kSingleHigh = 0.01f;
constexpr float kU16Text = 0.95f;
constexpr float kU16Nul = 0.25f;
constexpr float kU16Alphabet = 96;
constexpr float kU16Cjk = 0.5f;
constexpr float kRoughIid = 0.5f;
constexpr float kRuns = 0.1615f;
constexpr float kRunSpaces = 0.05f;
constexpr float kRunLetters = 0.5f;
constexpr float kPointerShare = 0.2125f;
constexpr float kFloatShare = 0.9f;
constexpr float kNonZero = 0.5f;
constexpr float kSeriesMono = 0.9975f;
constexpr float kPictureSmooth = 0.5f;
constexpr float kPictureZero = 0.332f;
constexpr float kPictureColumn = 0.7f;
constexpr float kSeriesColumnMin = 0.1496f;
constexpr float kSeriesColumnMax = 0.8452f;
constexpr float kCodeShare = 0.1649f;
constexpr float kCodeDistinct = 0.0375f;
constexpr float kColumnEntropy = 2.0f;
constexpr float kColumnGap = 0.375f;
constexpr int kColumnNibbles = 5;
constexpr float kColumnRepeat = 2.0f;
constexpr float kCodeZero = 0.189f;
constexpr float kCodeRepeat = 0.405f;
constexpr int kSignatureHits = 3;
constexpr float kTexturedSmooth = 0.63f;
constexpr float kTexturedEntropy = 5.7f;
constexpr float kCompressedEntropy = 7.0f;
constexpr float kCompressedRepeat = 0.09922f;
constexpr float kTableRepeat = 0.05f;
constexpr float kIntegerExtension = 0.9f;
constexpr uint64_t kPointerLow = 1ull << 40;
constexpr uint64_t kPointerHigh = 1ull << 47;

constexpr int kFloatMinExponent = 40;
constexpr float kFloatMax = 1.5f;
constexpr int kMinStretch = 64;
constexpr int kMinNonZeroSamples = 32;
constexpr float kMinDistinct = 0.9f;
constexpr float kMaxUnitShare = 0.5f;
constexpr double kUnitTolerance = 0.05;
constexpr int kInt16MinDistinct = 8;
constexpr int kInt16DistinctCount = 16;
constexpr float kInt16MaxStep = 1.0f;
constexpr float kMaxPrintable = 0.6f;
constexpr float kMaxUtf8 = 0.25f;
constexpr int kMinHighValues = 32;
constexpr float kMinByteDifference = 0.3f;
constexpr float kInt16MaxRepeat = 0.5f;
constexpr float kInt16MaxZero = 0.25f;
constexpr float kChannelDip = 0.7f;
constexpr float kEqualPairs = 0.9f;
constexpr float kChannelRms = 4.0f;
constexpr float kStepLimitFactor = 4.0f;
constexpr int kFloat32ZeroFrames = 4;
constexpr int kInt16ZeroFrames = 64;
constexpr int kInt16ZeroRun = 3;
constexpr float kInt16QuietLevel = 64;
constexpr float kRunMinSign = 0.05f;
constexpr float kFloat32RunStep = 1.35f;
constexpr float kInt16RunStep = 1.0f;
constexpr uint64_t kInt16MinRunBytes = 1024;
constexpr uint64_t kSampleReach = 65536;
constexpr int kSampleBlock = 64;
constexpr int kSampleRunsPerGroup = 8;
constexpr uint64_t kSampleWindow = 8192;

constexpr int kBlock = 256;
constexpr float kRowMatch = 0.6f;
constexpr float kFarMatch = 0.75f;
constexpr float kMinTexture = 1.0f;
constexpr float kFlatBlock = 1.0f;
constexpr float kRowContinue = 0.4f;
constexpr float kEdgeLevel = 8.0f;
constexpr int kEdgeSide = 64;
constexpr uint64_t kEdgeWindow = 32768;
constexpr float kEdgeFactor = 3.0f;
constexpr float kEdgeUnrelated = 0.6f;
constexpr int kShiftRange = 8;
constexpr float kVoteContrast = 0.6f;
constexpr float kMinContrast = 0.5f;
constexpr float kBlockTexture = 0.25f;
constexpr float kDivisorSlack = 1.25f;
constexpr float kShorterPeriod = 0.8f;
constexpr uint32_t kMaxDivisor = 16;
constexpr int kMaxVerifyRows = 256;
constexpr int kMinVerifyRows = 8;
constexpr uint64_t kMinPictureRows = 16;
constexpr uint32_t kMaxAspect = 8;
constexpr int kMaxRowTests = 128;
constexpr int kPhaseRows = 16;
constexpr float kWrapFactor = 3.0f;
constexpr int kBorderPixels = 64;
constexpr int kBorderLevel = 2;
constexpr int kMaxFlatRows = 64;
constexpr uint32_t kMinStridePixels = 32;
constexpr uint32_t kMaxStridePixels = 8192;
constexpr uint64_t kChromaGap = 4096;

constexpr int kPeriodWindows = 8;
constexpr uint64_t kPeriodWindow = 512;
constexpr uint32_t kMinRecords = 8;
constexpr uint32_t kMaxRecord = 1024;
constexpr uint32_t kBackgroundLags = 64;
constexpr uint32_t kBackgroundSpan = 16;
constexpr float kPeriodAbove = 0.05f;
constexpr float kPeriodAboveShare = 0.2f;
constexpr float kPeriodMargin = 1.25f;
constexpr float kPeriodDivisor = 2.0f;
constexpr float kPeriodMultiple = 2.0f;
constexpr float kPeriodPart = 4.0f;
constexpr uint32_t kMaxParts = 16;
constexpr uint32_t kMaxMultiple = 3;
constexpr uint32_t kWord = 8;
constexpr float kPeriodFlat = 0.97f;
constexpr uint64_t kMinTableRecords = 16;
constexpr uint64_t kMinTableBytes = 8192;

using ByteVector = uint8_t __attribute__((ext_vector_type(16)));
using SumVector = uint16_t __attribute__((ext_vector_type(16)));
using WideSumVector = uint32_t __attribute__((ext_vector_type(16)));

constexpr int kStrides[5] = {1, 2, 3, 4, 8};
constexpr uint8_t kCodeBytes[16] = {0x48, 0x89, 0x8b, 0x0f, 0xe8, 0x4c, 0x8d, 0x85,
                                    0x83, 0x74, 0x75, 0x24, 0x44, 0xc3, 0xff, 0x41};

constexpr std::array<uint8_t, 256> kByteClass = [] {
  std::array<uint8_t, 256> c = {};
  for (int v = 0; v < 128; ++v) {
    bool printable = (v >= 0x20 && v < 0x7f) || v == 9 || v == 10 || v == 13;
    bool letter = (v | 0x20) >= 'a' && (v | 0x20) <= 'z';
    c[v] = (uint8_t)(printable | letter << 1);
  }
  return c;
}();

constexpr std::array<uint8_t, 256> kUtf8Class = [] {
  std::array<uint8_t, 256> c = {};
  for (int v = 0x80; v < 0xc0; ++v) c[v] = 4;
  c[0xc0] = c[0xc1] = 5;
  for (int v = 0xc2; v < 0xe0; ++v) c[v] = 1;
  for (int v = 0xe0; v < 0xf0; ++v) c[v] = 2;
  for (int v = 0xf0; v < 0xf5; ++v) c[v] = 3;
  for (int v = 0xf5; v < 0x100; ++v) c[v] = 5;
  return c;
}();

constexpr uint16_t kU16Ranges[][2] = {
    {9, 10},          {13, 13},         {0x20, 0x7e},     {0xa0, 0x06ff},   {0x0900, 0x0e7f},
    {0x10a0, 0x11ff}, {0x1e00, 0x20cf}, {0x2100, 0x21ff}, {0x3000, 0x30ff}, {0x3400, 0x4dbf},
    {0x4e00, 0x9fff}, {0xac00, 0xd7a3}, {0xff00, 0xffef}};

constexpr std::array<uint64_t, 1024> kU16TextUnits = [] {
  std::array<uint64_t, 1024> bits = {};
  for (auto& range : kU16Ranges) {
    for (int v = range[0]; v <= range[1]; ++v) bits[v >> 6] |= 1ull << (v & 63);
  }
  return bits;
}();

struct Signature32 {
  uint32_t mask, value;
  int set;
};
constexpr Signature32 kSignatures32[] = {
    {~0u, 0xd65f03c0u, 0},         {~0u, 0xd503201fu, 0},         {~0u, 0xd503233fu, 0},
    {~0u, 0xd503245fu, 0},         {~0u, 0x910003fdu, 0},         {0xffc07fffu, 0xa9807bfdu, 0},
    {0xffc07fffu, 0xa8c07bfdu, 0}, {~0u, 0xe12fff1eu, 1},         {0xffffc000u, 0xe92d4000u, 1},
    {0xffff8000u, 0xe8bd8000u, 1}, {~0u, 0xe320f000u, 1},         {~0u, 0xe1a00000u, 1},
    {~0u, 0x00008067u, 2},         {0x000fffffu, 0x00010113u, 2}, {0x01fff07fu, 0x00113023u, 2},
    {0x000fffffu, 0x00013083u, 2}, {~0u, 0x4e800020u, 3},         {~0u, 0x60000000u, 3},
    {~0u, 0x7c0802a6u, 3},         {~0u, 0x7c0803a6u, 3},         {~0u, 0xf8010010u, 3},
    {~0u, 0xe8410018u, 3}};
constexpr int kSignatureSets = 6;

enum class ProbeKind : uint8_t {
  Absent,
  Empty,
  Text,
  Code,
  Compressed,
  Table,
  Picture,
  Series,
  Pointers,
  Other
};

struct ProbeClass {
  ProbeKind kind;
  TextFormat::Encoding encoding;
  Optional<SamplesFormat::Kind> sample_kind;
  uint8_t pixel_size;
  Optional<uint8_t> constant_column;
  uint8_t spread;
  uint16_t best_lag;
  Optional<SamplesFormat> sample_format;
  uint16_t sample_first;
  uint16_t sample_last;
  float sample_step_limit;
  uint64_t empty_pattern;
};

struct Probe {
  uint64_t address;
  uint64_t hash;
  uint32_t size;
  uint32_t region;
  ProbeClass probe_class;
};

struct KnownProbe {
  uint64_t address;
  uint64_t hash;
  bool known;
  bool executable;
  ProbeClass probe_class;
};

struct Group {
  uint64_t begin;
  uint64_t end;
  uint32_t first_probe;
  uint32_t probe_count;
  uint32_t region;
  ProbeKind kind;
};

enum class FindKind : uint8_t { Bytes, Text, Table, Picture, Samples };

struct AdapterKey {
  FindKind kind;
  AddressRange addresses;
  union {
    BufferHint::Kind hint_kind;
    TextFormat::Encoding text_encoding;
    uint32_t period;
    PictureFormat picture = {};
    SamplesFormat samples;
  };
};

struct Piece {
  AdapterKey key;
  uint32_t region;
  int cached_index = -1;
};

struct Join {
  uint8_t rank;
  uint64_t size;
  uint64_t begin;
  uint32_t left;
  uint32_t left_stamp;
  uint32_t right_stamp;
};

struct CachedAdapter {
  AdapterKey key;
  Owned<Object> adapter;
  time::SteadyPoint last_seen;
  bool active;
};

struct CachedAdapterSnapshot {
  Object* id;
  AdapterKey key;
  bool expired;
  bool claimed;
};

uint64_t HashBytes(const uint8_t* p, Size n) {
  uint64_t h = 0x9E3779B97F4A7C15ull ^ (n * 0xFF51AFD7ED558CCDull);
  Size i = 0;
  for (; i + 8 <= n; i += 8) {
    uint64_t w;
    memcpy(&w, p + i, 8);
    h = std::rotl((h ^ w) * 0x9E3779B97F4A7C15ull, 29);
  }
  uint64_t tail = 0;
  memcpy(&tail, p + i, n - i);
  h = (h ^ tail) * 0xFF51AFD7ED558CCDull;
  return h ^ (h >> 29);
}

uint64_t MixHash(uint64_t h, uint64_t value) {
  h ^= value * 0xBF58476D1CE4E5B9ull;
  h *= 0x94D049BB133111EBull;
  return h ^ (h >> 31);
}

bool IsU16Text(uint32_t v) { return ((kU16TextUnits[v >> 6] >> (v & 63)) & 1) != 0; }

int CountUtf8Pairs(const uint8_t* bytes, int count) {
  int pairs = 0;
  for (int i = 0; i + 1 < count; ++i) {
    if (bytes[i] >= 0xc2 && bytes[i] <= 0xdf && (bytes[i + 1] & 0xc0) == 0x80) pairs += 2, ++i;
  }
  return pairs;
}

Size ReadFromRegion(const AddressSpace::Region& region, uint64_t address, Span<char> destination) {
  if (region.data == nullptr || address < region.remote_address) return 0;
  uint64_t offset = address - region.remote_address;
  if (offset >= region.size) return 0;
  Size count = std::min<Size>(destination.size(), region.size - offset);
  Size copied = 0;
  ERROR_RECOVERY_TRY {
    memcpy(destination.data(), region.data + offset, count);
    copied = count;
  }
  ERROR_RECOVERY_CATCH(error) {}
  return copied;
}

uint32_t BlockSad(const uint8_t* a, const uint8_t* b) {
  SumVector sum = 0;
  for (int i = 0; i < kBlock; i += 16) {
    ByteVector x, y;
    memcpy(&x, a + i, 16);
    memcpy(&y, b + i, 16);
    sum += __builtin_convertvector(
        __builtin_elementwise_max(x, y) - __builtin_elementwise_min(x, y), SumVector);
  }
  return __builtin_reduce_add(__builtin_convertvector(sum, WideSumVector));
}

uint64_t OverlapSize(AddressRange a, AddressRange b) {
  uint64_t begin = std::max(a.begin, b.begin), end = std::min(a.end, b.end);
  return end > begin ? end - begin : 0;
}

float RepeatLags(const uint8_t* bytes, int size, float chance_eq, uint16_t& best_lag) {
  int max_lag = std::min(256, size / 2);
  int w0 = size - max_lag;
  auto IsLagUsed = [](int k) { return k <= 64 || k % 4 == 0; };
  float eq[257];
  float best = -1;
  for (int k = 1; k <= max_lag; ++k) {
    if (!IsLagUsed(k)) continue;
    int from = std::max(w0, k), i = from;
    ByteVector equal = 0;
    for (; i + 16 <= size; i += 16) {
      ByteVector x, y;
      memcpy(&x, bytes + i, 16);
      memcpy(&y, bytes + i - k, 16);
      equal -= (x == y);
    }
    int count = __builtin_reduce_add(__builtin_convertvector(equal, SumVector));
    for (; i < size; ++i) count += bytes[i] == bytes[i - k];
    eq[k] = (float)count / (size - from);
    best = std::max(best, eq[k] - chance_eq);
  }
  best_lag = 1;
  for (int k = 1; k <= max_lag; ++k) {
    if (IsLagUsed(k) && eq[k] - chance_eq >= 0.9f * best) {
      best_lag = (uint16_t)k;
      break;
    }
  }
  return std::max(0.0f, best);
}

ProbeClass Classify(const uint8_t* probe_bytes, int probe_size, bool executable) {
  if (executable) return {.kind = ProbeKind::Code};
  static const std::array<double, kProbeSize + 1> count_log = [] {
    std::array<double, kProbeSize + 1> table = {};
    for (Size c = 1; c <= kProbeSize; ++c) table[c] = c * std::log2((double)c);
    return table;
  }();
  uint16_t h4[4][256] = {};
  for (int i = 0; i < probe_size; ++i) ++h4[i & 3][probe_bytes[i]];
  int histogram[256];
  for (int v = 0; v < 256; ++v) histogram[v] = h4[0][v] + h4[1][v] + h4[2][v] + h4[3][v];
  const float inv = 1.0f / probe_size;
  const float zero = histogram[0] * inv;
  bool constant = false;
  for (int k : {1, 2, 4, 8}) {
    bool same = probe_size > k;
    for (int i = k; same && i < probe_size; ++i) same = probe_bytes[i] == probe_bytes[i - k];
    constant |= same;
  }
  if (constant || zero >= kEmptyZero) {
    ProbeClass probe_class = {.kind = ProbeKind::Empty};
    if (constant) memcpy(&probe_class.empty_pattern, probe_bytes, std::min(probe_size, 8));
    return probe_class;
  }
  int high = 0, distinct = 0, code = 0, printable = 0;
  double clog = 0;
  int64_t square = 0, contrib = 0, below_count = 0, below_sum = 0;
  for (int v = 0; v < 256; ++v) {
    int count = histogram[v];
    distinct += count > 0;
    clog += count_log[count];
    square += count * count;
    contrib += count * (v * below_count - below_sum);
    below_count += count;
    below_sum += count * v;
    printable += (kByteClass[v] & 1) * count;
  }
  for (int v = 0x80; v < 256; ++v) high += histogram[v];
  for (uint8_t b : kCodeBytes) code += histogram[b];
  const float high_share = high * inv;
  const float distinct_share = distinct / 256.0f;
  const float entropy = (float)(std::log2((double)probe_size) - clog / probe_size);
  const float code_share = code * inv;
  const float spread = (float)(2.0 * (double)contrib / ((double)probe_size * probe_size));
  const float chance_eq = (float)((double)square / ((double)probe_size * probe_size));
  float smooth[5], column_min[3], column_max[3];
  for (int s = 0; s < 5; ++s) {
    int k = kStrides[s];
    int start = probe_size >= 128 ? 64 : k;
    uint32_t residues[16] = {};
    int i = start;
    if (start % 16 == 0) {
      SumVector sum = 0;
      for (; i + 16 <= probe_size; i += 16) {
        ByteVector x, y;
        memcpy(&x, probe_bytes + i, 16);
        memcpy(&y, probe_bytes + i - k, 16);
        sum += __builtin_convertvector(
            __builtin_elementwise_max(x, y) - __builtin_elementwise_min(x, y), SumVector);
      }
      for (int j = 0; j < 16; ++j) residues[j] = sum[j];
    }
    for (; i < probe_size; ++i)
      residues[i % 16] += (uint32_t)std::abs(probe_bytes[i] - probe_bytes[i - k]);
    double total = 0;
    for (int j = 0; j < 16; ++j) total += residues[j];
    double mad = probe_size > start ? total / (probe_size - start) : 0;
    smooth[s] = spread > 0 ? (float)(mad / spread) : 0.0f;
    int column_index = k == 2 ? 0 : k == 4 ? 1 : k == 8 ? 2 : -1;
    if (column_index < 0) continue;
    double column[8] = {};
    for (int j = 0; j < 16; ++j) column[j % k] += residues[j];
    double rows = std::max(1.0, (double)(probe_size - start) / k);
    double low = *std::min_element(column, column + k) / rows;
    double top = *std::max_element(column, column + k) / rows;
    column_min[column_index] = spread > 0 ? (float)(low / spread) : 0.0f;
    column_max[column_index] = spread > 0 ? (float)(top / spread) : 0.0f;
  }
  float column3_max;
  {  // Columns of 3 bytes
    int column[3] = {}, count[3] = {};
    int start = probe_size >= 128 ? 64 : 3;
    int col = start % 3;
    for (int i = start; i < probe_size; ++i) {
      column[col] += std::abs(probe_bytes[i] - probe_bytes[i - 3]);
      ++count[col];
      col = col == 2 ? 0 : col + 1;
    }
    double top = 0;
    for (int j = 0; j < 3; ++j) top = std::max(top, count[j] ? (double)column[j] / count[j] : 0);
    column3_max = spread > 0 ? (float)(top / spread) : 0.0f;
  }
  const int best = (int)(std::min_element(smooth, smooth + 4) - smooth);
  const float smin = smooth[best];
  const float columns[4] = {smooth[0], column_max[0], column3_max, column_max[1]};
  const float column_best = columns[best];
  const bool rough = smin >= kTextRough;
  auto CountLongRuns = [](const uint8_t* flags, int count, const uint8_t* letters,
                          const uint8_t* spaces, int& letters_in, int& spaces_in) {
    int covered = 0;
    letters_in = spaces_in = 0;
    for (int i = 0; i < count;) {
      if (!flags[i]) {
        ++i;
        continue;
      }
      int j = i;
      while (j < count && flags[j]) ++j;
      if (j - i >= 8) {
        covered += j - i;
        for (int k = i; k < j; ++k) {
          if (letters) letters_in += letters[k];
          spaces_in += spaces[k];
        }
      }
      i = j;
    }
    return covered;
  };
  {  // Text in byte encodings
    int cont = 0, need = 0, never = 0, from_a0 = 0, ascii_letters = 0, single_letters = 0;
    for (int v = 0; v < 256; ++v) {
      int count = histogram[v];
      uint8_t u = kUtf8Class[v];
      cont += (u == 4) * count;
      need += (u < 4) * u * count;
      never += (u == 5) * count;
      from_a0 += (v >= 0xa0) * count;
      int ascii_letter = kByteClass[v] >> 1;
      ascii_letters += ascii_letter * count;
      bool single_letter = v >= 0xc0 && v != 0xd7 && v != 0xf7;
      single_letters += (ascii_letter | single_letter) * count;
    }
    bool maybe_utf8 = high > 0 && 10 * never <= high && std::abs(cont - need) * 10 <= high + 30;
    int print_count = 0, alpha_count = 0, valid = 0, invalid = 0, start = 0, end = probe_size;
    int covered = 0, letters_in = 0, spaces_in = 0;
    if (maybe_utf8) {
      uint8_t text_flags[kProbeSize] = {}, letter_flags[kProbeSize] = {},
              space_flags[kProbeSize] = {};
      int i = 0;
      while (i < 3 && i < probe_size && (probe_bytes[i] & 0xc0) == 0x80) ++i;
      start = i;
      while (i < probe_size) {
        uint8_t b = probe_bytes[i];
        if (b < 0x80) {
          uint8_t cls = kByteClass[b];
          print_count += cls & 1;
          alpha_count += cls >> 1;
          text_flags[i] = cls & 1;
          letter_flags[i] = cls >> 1;
          space_flags[i] = b == 0x20;
          ++i;
          continue;
        }
        int len = kUtf8Class[b] <= 3 ? kUtf8Class[b] + 1 : 0;
        if (len && i + len > probe_size) break;
        bool ok = len > 0;
        for (int j = 1; ok && j < len; ++j) ok = (probe_bytes[i + j] & 0xc0) == 0x80;
        if (ok && len == 3)
          ok = !(b == 0xe0 && probe_bytes[i + 1] < 0xa0) &&
               !(b == 0xed && probe_bytes[i + 1] > 0x9f);
        if (ok && len == 4)
          ok = !(b == 0xf0 && probe_bytes[i + 1] < 0x90) &&
               !(b == 0xf4 && probe_bytes[i + 1] > 0x8f);
        if (ok) {
          valid += len;
          for (int j = 0; j < len; ++j) text_flags[i + j] = letter_flags[i + j] = 1;
          i += len;
        } else {
          ++invalid;
          ++i;
        }
      }
      end = i;
      covered =
          CountLongRuns(text_flags, probe_size, letter_flags, space_flags, letters_in, spaces_in);
    } else {
      print_count = printable;
      alpha_count = ascii_letters;
      invalid = high;
      if (histogram[0x20] > 0 && printable >= 8) {
        int run = 0, run_letters = 0, run_spaces = 0;
        for (int i = 0; i < probe_size; ++i) {
          uint8_t b = probe_bytes[i];
          uint8_t cls = kByteClass[b];
          if (cls & 1) {
            ++run;
            run_letters += cls >> 1;
            run_spaces += b == 0x20;
          } else {
            if (run >= 8) {
              covered += run;
              letters_in += run_letters;
              spaces_in += run_spaces;
            }
            run = run_letters = run_spaces = 0;
          }
        }
        if (run >= 8) {
          covered += run;
          letters_in += run_letters;
          spaces_in += run_spaces;
        }
      }
    }
    int counted = std::max(1, end - start);
    const float text8 = (float)(print_count + valid) / counted;
    const float letters8 = (float)(alpha_count + valid) / counted;
    const float utf8 = valid + invalid ? (float)valid / (valid + invalid) : 0.0f;
    const float text1 = (float)(printable + from_a0) / probe_size;
    const float letters1 = (float)single_letters / probe_size;
    const float runs = (float)covered / counted;
    const float run_letters = covered ? (float)letters_in / covered : 0.0f;
    const float run_spaces = covered ? (float)spaces_in / covered : 0.0f;
    if (text8 + zero >= kTextShare && zero <= kTextZero && letters8 >= kTextLetters &&
        (high == 0 ? rough : utf8 >= kUtf8Valid)) {
      return {.kind = ProbeKind::Text, .encoding = TextFormat::Encoding::UTF8};
    }
    if (text1 + zero >= kTextShare && zero <= kTextZero && letters1 >= kTextLetters &&
        high_share >= kSingleHigh && utf8 < kUtf8Valid && rough && run_spaces >= kRunSpaces) {
      return {.kind = ProbeKind::Text, .encoding = TextFormat::Encoding::Latin1};
    }
    if (runs >= kRuns && run_spaces >= kRunSpaces && run_letters + run_spaces >= kRunLetters) {
      return {.kind = ProbeKind::Text, .encoding = TextFormat::Encoding::UTF8};
    }
  }
  {  // Pointer share
    int words = probe_size / 8, at_word = 0;
    auto IsPointer = [](uint64_t w) { return w >= kPointerLow && w < kPointerHigh && w % 8 == 0; };
    for (int w = 0; w < words; ++w) {
      uint64_t x;
      memcpy(&x, probe_bytes + 8 * w, 8);
      at_word += IsPointer(x);
    }
    float pointers = words ? (float)at_word / words : 0.0f;
    if (pointers >= kPointerShare) return {.kind = ProbeKind::Pointers};
  }
  ProbeClass probe_class = {.kind = ProbeKind::Other};
  {  // Floats
    auto ClusterShare = [](const int* ex, int count, int nonzero) {
      if (!count || !nonzero) return 0.0f;
      int head[31];
      int taken = std::min(count, 31);
      std::copy(ex, ex + taken, head);
      std::nth_element(head, head + taken / 2, head + taken);
      int median = head[taken / 2];
      int good = 0;
      for (int k = 0; k < count; ++k) good += std::abs(ex[k] - median) <= 8;
      return (float)good / nonzero;
    };
    int ex[kProbeSize / 4], count = 0, nonzero = 0;
    int words8 = probe_size / 8, words4 = probe_size / 4;
    for (int k = 0; k < words8; ++k) {
      uint64_t w;
      memcpy(&w, probe_bytes + 8 * k, 8);
      int e = (int)((w >> 52) & 0x7ff);
      nonzero += w != 0;
      ex[count] = e;
      count += w != 0 && e != 0 && e != 0x7ff && std::abs(e - 1023) <= 64;
    }
    const float f64 = ClusterShare(ex, count, nonzero);
    const float nonzero8 = words8 ? (float)nonzero / words8 : 0.0f;
    count = nonzero = 0;
    for (int k = 0; k < words4; ++k) {
      uint32_t w;
      memcpy(&w, probe_bytes + 4 * k, 4);
      int e = (int)((w >> 23) & 0xff);
      nonzero += w != 0;
      ex[count] = e;
      count += w != 0 && e != 0 && e != 0xff && std::abs(e - 127) <= 32;
    }
    const float f32 = ClusterShare(ex, count, nonzero);
    const float nonzero4 = words4 ? (float)nonzero / words4 : 0.0f;
    if (f64 >= kFloatShare && nonzero8 >= kNonZero && smooth[0] >= kRoughIid) {
      probe_class.kind = ProbeKind::Series;
      probe_class.sample_kind = SamplesFormat::Kind::Float64;
    } else if (f32 >= kFloatShare && nonzero4 >= kNonZero && smooth[0] >= kRoughIid) {
      probe_class.kind = ProbeKind::Series;
      probe_class.sample_kind = SamplesFormat::Kind::Float32;
    }
  }
  if (probe_class.kind == ProbeKind::Other) {
    auto IsMonotone = [&]<typename T>() {
      int words = probe_size / (int)sizeof(T);
      if (words <= 1) return false;
      int steps = words - 1;
      int need = (int)std::ceil((double)kSeriesMono * steps);
      while (need > 0 && (float)(need - 1) / steps >= kSeriesMono) --need;
      while (need <= steps && (float)need / steps < kSeriesMono) ++need;
      int max_breaks = steps - need;
      T prev;
      memcpy(&prev, probe_bytes, sizeof(T));
      int up_breaks = 0, down_breaks = 0;
      for (int j = 1; j < words; ++j) {
        T cur;
        memcpy(&cur, probe_bytes + j * (int)sizeof(T), sizeof(T));
        up_breaks += cur <= prev;
        down_breaks += cur >= prev;
        if (up_breaks > max_breaks && down_breaks > max_breaks) return false;
        prev = cur;
      }
      return true;
    };
    if (IsMonotone.template operator()<uint16_t>() || IsMonotone.template operator()<uint32_t>() ||
        IsMonotone.template operator()<uint64_t>()) {
      probe_class.kind = ProbeKind::Series;
    }
  }
  if (probe_class.kind == ProbeKind::Other) {
    const bool may_have_space = ((h4[1][0] + h4[3][0] > 0 && h4[0][0x20] + h4[2][0x20] > 0) ||
                                 (h4[1][0x30] + h4[3][0x30] > 0 && h4[0][0] + h4[2][0] > 0) ||
                                 (h4[0][0] + h4[2][0] > 0 && h4[1][0x20] + h4[3][0x20] > 0) ||
                                 (h4[0][0x30] + h4[2][0x30] > 0 && h4[1][0] + h4[3][0] > 0));
    float u16[2] = {}, u16_nul[2] = {}, u16_runs[2] = {}, u16_run_spaces[2] = {},
          u16_hi_rough[2] = {}, u16_cjk[2] = {};
    int u16_lo_distinct[2] = {};
    const int units = probe_size / 2;
    for (int e = 0; e < 2; ++e) {
      uint8_t flags[kProbeSize / 2], spaces[kProbeSize / 2];
      int text = 0, nul = 0, cjk = 0;
      uint32_t previous = 0;
      for (int k = 0; k < units; ++k) {
        uint32_t v = e == 0 ? probe_bytes[2 * k] | probe_bytes[2 * k + 1] << 8
                            : probe_bytes[2 * k] << 8 | probe_bytes[2 * k + 1];
        bool is_text = IsU16Text(v);
        bool pair = (v & 0xfc00) == 0xdc00 && (previous & 0xfc00) == 0xd800;
        text += is_text + 2 * pair;
        if (may_have_space) {
          flags[k] = is_text | pair;
          if (pair) flags[k - 1] = 1;
          spaces[k] = v == 0x20 || v == 0x3000;
        }
        nul += v == 0;
        cjk += is_text && ((v >= 0x3000 && v <= 0xd7a3) || (v >= 0xff00 && v <= 0xffef));
        previous = v;
      }
      int nonnul = units - nul;
      u16[e] = nonnul ? (float)text / nonnul : 0.0f;
      u16_nul[e] = units ? (float)nul / units : 0.0f;
      u16_cjk[e] = nonnul ? (float)cjk / nonnul : 0.0f;
      if (may_have_space) {
        int letters_in, spaces_in;
        int covered = CountLongRuns(flags, units, nullptr, spaces, letters_in, spaces_in);
        u16_runs[e] = units ? (float)covered / units : 0.0f;
        u16_run_spaces[e] = covered ? (float)spaces_in / covered : 0.0f;
      }
      if (u16[e] < 0.9f) continue;
      int odd = e == 0 ? 1 : 0;
      int64_t hi_contrib = 0, hi_below_count = 0, hi_below_sum = 0;
      int lo_distinct = 0;
      for (int v = 0; v < 256; ++v) {
        int64_t count = h4[odd][v] + h4[odd + 2][v] - (v == 0 ? nul : 0);
        hi_contrib += count * (v * hi_below_count - hi_below_sum);
        hi_below_count += count;
        hi_below_sum += count * v;
        lo_distinct += h4[1 - odd][v] + h4[3 - odd][v] > 0;
      }
      if (u16_cjk[e] >= kU16Cjk) {
        int64_t hi_diff = 0;
        int hi_pairs = 0;
        uint32_t prev = 0;
        for (int k = 0; k < units; ++k) {
          uint32_t v = e == 0 ? probe_bytes[2 * k] | probe_bytes[2 * k + 1] << 8
                              : probe_bytes[2 * k] << 8 | probe_bytes[2 * k + 1];
          bool both = k > 0 && v != 0 && prev != 0;
          hi_diff += both * std::abs((int)(v >> 8) - (int)(prev >> 8));
          hi_pairs += both;
          prev = v;
        }
        double baseline = nonnul > 1 ? 2.0 * (double)hi_contrib / ((double)nonnul * nonnul) : 0;
        u16_hi_rough[e] =
            baseline > 0 && hi_pairs ? (float)((double)hi_diff / hi_pairs / baseline) : 0.0f;
      }
      u16_lo_distinct[e] = lo_distinct;
    }
    auto Utf16Encoding = [](int e) {
      return e ? TextFormat::Encoding::UTF16BE : TextFormat::Encoding::UTF16LE;
    };
    const int e16 = u16[1] > u16[0] ? 1 : 0;
    const int r16 = u16_runs[1] > u16_runs[0] ? 1 : 0;
    if (u16[e16] >= kU16Text && u16_nul[e16] <= kU16Nul &&
        ((u16_lo_distinct[e16] <= kU16Alphabet && column_max[0] >= kRoughIid &&
          u16_run_spaces[e16] >= kRunSpaces) ||
         (u16_cjk[e16] >= kU16Cjk && u16_hi_rough[e16] >= kRoughIid && smin >= kRoughIid))) {
      return {.kind = ProbeKind::Text, .encoding = Utf16Encoding(e16)};
    }
    if (u16_runs[r16] >= kRuns && u16_run_spaces[r16] >= kRunSpaces) {
      return {.kind = ProbeKind::Text, .encoding = Utf16Encoding(r16)};
    }
  }
  if (probe_class.kind == ProbeKind::Other && smin <= kPictureSmooth && zero <= kPictureZero &&
      column_best <= kPictureColumn) {
    probe_class.kind = ProbeKind::Picture;
  }
  if (probe_class.kind == ProbeKind::Other && zero <= kPictureZero) {
    for (int c = 0; c < 3 && !probe_class.sample_kind; ++c) {
      if (column_min[c] <= kSeriesColumnMin && column_max[c] >= kSeriesColumnMax) {
        probe_class.kind = ProbeKind::Series;
        probe_class.sample_kind = c == 0   ? SamplesFormat::Kind::Int16
                                  : c == 1 ? SamplesFormat::Kind::Int32
                                           : SamplesFormat::Kind::Int64;
      }
    }
  }
  if (probe_class.kind == ProbeKind::Other) {
    if (code_share >= kCodeShare && distinct_share >= kCodeDistinct) {
      return {.kind = ProbeKind::Code};
    }
    const float best_eq = RepeatLags(probe_bytes, probe_size, chance_eq, probe_class.best_lag);
    if (zero <= kCodeZero && best_eq <= kCodeRepeat) {  // Byte columns of code
      float column_h4[4] = {}, column_h2[2] = {}, rep4 = 0, rep2 = 0;
      int nib4 = 0, nib2 = 0;
      int sq4[4] = {}, sq2[2] = {}, m4[4] = {};
      for (int v = 0; v < 256; ++v) {
        int a = h4[0][v], b = h4[1][v], cc = h4[2][v], d = h4[3][v];
        sq4[0] += a * a;
        sq4[1] += b * b;
        sq4[2] += cc * cc;
        sq4[3] += d * d;
        sq2[0] += (a + cc) * (a + cc);
        sq2[1] += (b + d) * (b + d);
        m4[0] += a;
        m4[1] += b;
        m4[2] += cc;
        m4[3] += d;
      }
      double chance4[4], chance2[2];
      for (int j = 0; j < 4; ++j) {
        chance4[j] = m4[j] ? (double)sq4[j] / ((double)m4[j] * m4[j]) : 0;
        column_h4[j] = chance4[j] > 0 ? (float)-std::log2(chance4[j]) : 0.0f;
      }
      for (int j = 0; j < 2; ++j) {
        double m = m4[j] + m4[j + 2];
        chance2[j] = m ? sq2[j] / (m * m) : 0;
        column_h2[j] = chance2[j] > 0 ? (float)-std::log2(chance2[j]) : 0.0f;
      }
      int l4 = (int)(std::min_element(column_h4, column_h4 + 4) - column_h4);
      int l2 = column_h2[0] <= column_h2[1] ? 0 : 1;
      for (int a = 0; a < 16; ++a) {
        int s4 = 0, s2 = 0;
        for (int v = 16 * a; v < 16 * a + 16; ++v) {
          s4 += h4[l4][v];
          s2 += h4[l2][v] + h4[l2 + 2][v];
        }
        nib4 += s4 >= 2;
        nib2 += s2 >= 2;
      }
      int eq4 = 0, pairs4 = 0, eq2 = 0, pairs2 = 0;
      for (int i = l4 + 4; i < probe_size; i += 4, ++pairs4)
        eq4 += probe_bytes[i] == probe_bytes[i - 4];
      for (int i = l2 + 2; i < probe_size; i += 2, ++pairs2)
        eq2 += probe_bytes[i] == probe_bytes[i - 2];
      rep4 = pairs4 && chance4[l4] > 0 ? (float)((double)eq4 / pairs4 / chance4[l4]) : 0.0f;
      rep2 = pairs2 && chance2[l2] > 0 ? (float)((double)eq2 / pairs2 / chance2[l2]) : 0.0f;
      auto HasColumnRhythm = [&](const float* column_h, int count, float rep, int nib) {
        float low = column_h[0], sum = 0;
        for (int i = 0; i < count; ++i) {
          low = std::min(low, column_h[i]);
          sum += column_h[i];
        }
        return low >= kColumnEntropy && (sum - low) / (count - 1) - low >= kColumnGap &&
               nib >= kColumnNibbles && rep <= kColumnRepeat;
      };
      if (HasColumnRhythm(column_h4, 4, rep4, nib4) || HasColumnRhythm(column_h2, 2, rep2, nib2)) {
        return {.kind = ProbeKind::Code};
      }
    }
    {  // Signature instructions
      int signature_hits[kSignatureSets] = {};
      for (int i = 0; i + 4 <= probe_size; i += 4) {
        uint32_t w;
        memcpy(&w, probe_bytes + i, 4);
        uint32_t top = w >> 24, low = w & 0xff;
        if (!(top == 0xd6 || top == 0xd5 || top == 0x91 || top == 0xa9 || top == 0xa8 ||
              top == 0xe1 || top == 0xe9 || top == 0xe8 || top == 0xe3 || top == 0x4e ||
              top == 0x60 || top == 0x7c || top == 0xf8 || low == 0x67 || low == 0x13 ||
              low == 0x23 || low == 0x83)) {
          continue;
        }
        for (auto& s : kSignatures32) signature_hits[s.set] += (w & s.mask) == s.value;
      }
      for (int i = 0; i + 2 <= probe_size; i += 2) {
        uint32_t unit = probe_bytes[i] | probe_bytes[i + 1] << 8;
        switch (unit) {
          case 0x4770:
          case 0xe8bd:
            ++signature_hits[4];
            break;
          case 0x8082:
            ++signature_hits[2];
            break;
          case 0xfe07:
          case 0x04b9:
          case 0x6feb:
            ++signature_hits[5];
            break;
        }
      }
      if (*std::max_element(signature_hits, signature_hits + kSignatureSets) >= kSignatureHits) {
        return {.kind = ProbeKind::Code};
      }
    }
    if (smin <= kTexturedSmooth && entropy >= kTexturedEntropy && column_best <= kPictureColumn) {
      probe_class.kind = ProbeKind::Picture;
    } else if (entropy >= kCompressedEntropy && best_eq <= kCompressedRepeat) {
      probe_class.kind = ProbeKind::Compressed;
    } else if (best_eq >= kTableRepeat) {
      probe_class.kind = ProbeKind::Table;
    }
  }
  if ((probe_class.kind == ProbeKind::Series || probe_class.kind == ProbeKind::Table) &&
      !probe_class.sample_kind) {
    float ext[8];
    {  // Extension bytes
      int count[8] = {};
      for (int k = 0; k < probe_size; ++k)
        count[k & 7] += probe_bytes[k] == 0 || probe_bytes[k] == 0xff;
      for (int j = 0; j < 8; ++j) ext[j] = (float)count[j] / std::max(1, probe_size / 8);
    }
    const SamplesFormat::Kind widths[3] = {SamplesFormat::Kind::Int16, SamplesFormat::Kind::Int32,
                                           SamplesFormat::Kind::Int64};
    for (int i = 0, w = 2; i < 3 && !probe_class.sample_kind; ++i, w *= 2) {
      bool ok = ext[w - 1] >= kIntegerExtension && ext[0] <= 0.5f;
      for (int j = 0; ok && j < 8; ++j) ok = std::abs(ext[j] - ext[j % w]) <= 0.25f;
      if (ok) probe_class.sample_kind = widths[i];
    }
  }
  probe_class.pixel_size = (uint8_t)(best + 1);
  probe_class.spread = (uint8_t)std::min(255.0f, spread);
  if (probe_class.kind == ProbeKind::Picture) {
    for (int j = 0; j < 4; ++j) {
      if (h4[j][probe_bytes[j]] != (probe_size - j + 3) / 4) continue;
      if (!probe_class.constant_column || probe_bytes[j] == 0xff) {
        probe_class.constant_column = (uint8_t)j;
      }
    }
  }
  {  // Sample test
    auto IsPlausibleFloat = [](uint32_t w) {
      if ((w << 1) == 0) return true;
      int e = int(w >> 23 & 255) - 127;
      if (e < -kFloatMinExponent || e > 0) return false;
      return std::fabs(std::bit_cast<float>(w)) <= kFloatMax;
    };
    auto MeasureSteps = [](const float* x, int count, double centre, float* step) {
      double deviation = 0;
      for (int i = 0; i < count; ++i) deviation += std::fabs(double(x[i]) - centre);
      deviation /= std::max(1, count);
      for (int lag = 1; lag <= 9; ++lag) {
        double sum = 0;
        for (int i = lag; i < count; ++i) sum += std::fabs(double(x[i]) - double(x[i - lag]));
        step[lag] = deviation > 0 && count > lag ? float(sum / (count - lag) / deviation) : 0;
      }
    };
    auto CountChannels = [](const float* x, int count, const float* step) {
      for (int lag = 2; lag <= 8 && 4 * lag <= count; ++lag) {
        float beside = 0.5f * (step[lag - 1] + step[lag + 1]);
        if (step[lag] < kChannelDip * beside) return lag % 2 == 0 ? lag : 1;
      }
      int equal[2] = {0, 0}, nonzero = 0;
      for (int i = 1; i < count; ++i) {
        if (x[i] == 0) continue;
        ++nonzero;
        equal[i & 1] += x[i] == x[i - 1];
      }
      if (nonzero >= 16 && 2 * std::max(equal[0], equal[1]) >= int(kEqualPairs * float(nonzero))) {
        return 2;
      }
      double energy[2] = {0, 0};
      for (int i = 0; i < count; ++i) energy[i & 1] += double(x[i]) * double(x[i]);
      double low = std::min(energy[0], energy[1]), top = std::max(energy[0], energy[1]);
      if (top > 0 && (low == 0 || std::sqrt(top / low) > kChannelRms)) return 2;
      return 1;
    };
    auto HasConstantChannel = [](const float* x, int count) {
      for (int lag = 2; lag <= 8 && 4 * lag <= count; ++lag) {
        for (int q = 0; q < lag; ++q) {
          bool same = x[q] != 0;
          for (int i = q + lag; i < count && same; i += lag) same = x[i] == x[q];
          if (same) return true;
        }
      }
      return false;
    };
    bool has_float_stretch = false;
    for (int i = 0, stretch = 0, nonzero_in = 0; i < probe_size / 4 && !has_float_stretch; ++i) {
      uint32_t w;
      memcpy(&w, probe_bytes + 4 * i, 4);
      if (IsPlausibleFloat(w)) {
        ++stretch, nonzero_in += (w << 1) != 0;
        has_float_stretch = stretch >= kMinStretch && nonzero_in >= kMinNonZeroSamples;
      } else {
        stretch = nonzero_in = 0;
      }
    }
    if (has_float_stretch) {  // Float32 test
      int words = probe_size / 4;
      uint32_t w[kProbeSize / 4];
      memcpy(w, probe_bytes, size_t(words) * 4);
      int first = 0, length = 0;
      for (int i = 0; i < words;) {
        if (!IsPlausibleFloat(w[i])) {
          ++i;
          continue;
        }
        int j = i;
        while (j < words && IsPlausibleFloat(w[j])) ++j;
        if (j - i > length) first = i, length = j - i;
        i = j;
      }
      if (length >= kMinStretch) {
        float x[kProbeSize / 4], sorted[kProbeSize / 4];
        int nonzero = 0;
        for (int i = 0; i < length; ++i) {
          float v = x[i] = std::bit_cast<float>(w[first + i]);
          if (v != 0) sorted[nonzero++] = v;
        }
        std::sort(sorted, sorted + nonzero);
        int distinct_values = 0;
        for (int i = 0; i < nonzero; ++i) distinct_values += i == 0 || sorted[i] != sorted[i - 1];
        float step[10] = {};
        MeasureSteps(x, length, 0.0, step);
        auto CountUnitVectors = [&](int g) {
          int most = 0;
          for (int q = 0; q < g; ++q) {
            int units = 0;
            for (int i = q; i + g <= length; i += g) {
              double sum = 0;
              for (int k = 0; k < g; ++k) sum += double(x[i + k]) * double(x[i + k]);
              units += std::fabs(sum - 1) <= kUnitTolerance;
            }
            most = std::max(most, units);
          }
          return most;
        };
        bool varied = float(distinct_values) >= kMinDistinct * float(nonzero);
        bool units = float(CountUnitVectors(2)) > kMaxUnitShare * float(length / 2) ||
                     float(CountUnitVectors(3)) > kMaxUnitShare * float(length / 3) ||
                     float(CountUnitVectors(4)) > kMaxUnitShare * float(length / 4);
        if (nonzero >= kMinNonZeroSamples && varied && !units && !HasConstantChannel(x, length)) {
          int channels = CountChannels(x, length, step);
          float most = 0;
          for (int i = channels; i < length; ++i)
            most = std::max(most, std::fabs(x[i] - x[i - channels]));
          probe_class.sample_format = {.kind = SamplesFormat::Kind::Float32,
                                       .channels = (uint8_t)channels};
          probe_class.sample_first = (uint16_t)(first * 4);
          probe_class.sample_last = (uint16_t)((first + length) * 4);
          probe_class.sample_step_limit = kStepLimitFactor * most;
          return probe_class;
        }
      }
    }
    const int m = probe_size / 2;
    int16_t s[kProbeSize / 2];
    memcpy(s, probe_bytes, size_t(m) * 2);
    int nonzero = 0, sum = 0, level = 0;
    for (int i = 0; i < m; ++i) nonzero += s[i] != 0, sum += s[i], level += std::abs(int(s[i]));
    if (nonzero < kMinNonZeroSamples) return probe_class;
    const bool text_like =
        float(printable) > kMaxPrintable * float(probe_size) ||
        float(CountUtf8Pairs(probe_bytes, probe_size)) > kMaxUtf8 * float(probe_size);
    bool zero_channel = false;
    for (int lag : {2, 4, 8}) {
      for (int q = 0; q < lag && !zero_channel; ++q) {
        bool all_zero = true;
        for (int i = q; i < m && all_zero; i += lag) all_zero = s[i] == 0;
        zero_channel = all_zero;
      }
    }
    if (!has_float_stretch) {  // Cheap rejection
      if (text_like || zero_channel ||
          (float(m - nonzero) > kInt16MaxZero * float(m) &&
           float(level) >= kInt16QuietLevel * float(nonzero))) {
        return probe_class;
      }
      int mean = sum / m;
      int64_t deviation = 0;
      for (int i = 0; i < m; ++i) deviation += std::abs(int(s[i]) - mean);
      bool cannot = true;
      for (int lag : {1, 2, 4, 6, 8}) {
        bool wrap = false;
        int64_t step = 0;
        int repeat = 0;
        for (int i = lag; i < m; ++i) {
          int d = std::abs(int(s[i]) - int(s[i - lag]));
          wrap |= (s[i] < 0) != (s[i - lag] < 0) && d > 32768;
          step += d;
          repeat += d == 0 && s[i] != 0;
        }
        if (!wrap && double(step) * m <= kInt16MaxStep * double(deviation) * (m - lag) &&
            float(repeat) <= kInt16MaxRepeat * float(nonzero)) {
          cannot = false;
        }
      }
      if (cannot) return probe_class;
    }
    {  // Int16 test
      float x[kProbeSize / 2];
      for (int i = 0; i < m; ++i) x[i] = s[i];
      int high_values = 0, byte_difference = 0;
      for (int i = 0; i < m; ++i) {
        uint8_t low = probe_bytes[2 * i], top = probe_bytes[2 * i + 1];
        if (top == 0 || top == 255) continue;
        ++high_values;
        byte_difference += std::abs(int(low) - int(top));
      }
      float byte_spread = high_values ? float(byte_difference) / float(high_values) / 128.f : 1.f;
      float step[10] = {};
      MeasureSteps(x, m, double(sum) / m, step);
      int channels = CountChannels(x, m, step);
      int16_t seen[kInt16DistinctCount];
      int distinct_values = 0;
      for (int i = 0; i < m && distinct_values < kInt16DistinctCount; ++i) {
        bool known = false;
        for (int k = 0; k < distinct_values && !known; ++k) known = seen[k] == s[i];
        if (!known) seen[distinct_values++] = s[i];
      }
      int wraps = 0, repeats = 0;
      for (int i = channels; i < m; ++i) {
        int a = s[i - channels], b = s[i];
        if ((a < 0) != (b < 0) && std::abs(b - a) > 32768) ++wraps;
        repeats += s[i] != 0 && s[i] == s[i - channels];
      }
      const float mean_level = float(double(level) / nonzero);
      if (distinct_values >= kInt16MinDistinct && step[channels] <= kInt16MaxStep && wraps == 0 &&
          !text_like && (high_values < kMinHighValues || byte_spread >= kMinByteDifference) &&
          !HasConstantChannel(x, m) && !zero_channel &&
          float(repeats) <= kInt16MaxRepeat * float(nonzero) &&
          (float(m - nonzero) <= kInt16MaxZero * float(m) || mean_level < kInt16QuietLevel)) {
        int most = 0;
        for (int i = channels; i < m; ++i)
          most = std::max(most, std::abs(int(s[i]) - int(s[i - channels])));
        probe_class.sample_format = {.kind = SamplesFormat::Kind::Int16,
                                     .channels = (uint8_t)channels};
        probe_class.sample_first = 0;
        probe_class.sample_last = (uint16_t)(m * 2);
        probe_class.sample_step_limit = kStepLimitFactor * float(most);
      }
    }
  }
  return probe_class;
}

uint32_t ProbeKey(const ProbeClass& c) {
  uint32_t key = (uint32_t)c.kind;
  if (c.kind == ProbeKind::Text) key |= (1 + (uint32_t)c.encoding) << 8;
  if (c.kind == ProbeKind::Series && c.sample_kind) key |= (1 + (uint32_t)*c.sample_kind) << 16;
  return key;
}

uint64_t MostTrailingZeros(uint64_t low, uint64_t high) {
  if (low >= high) return high;
  int bit = std::bit_width(low ^ high) - 1;
  return high & ~((1ull << bit) - 1);
}

uint64_t ProbeEnd(const Probe& p) { return p.address + std::max<uint64_t>(p.size, kMinProbe); }

}  // namespace

struct MemoryScanner::State {
  std::mutex scan_mutex;
  Vec<KnownProbe> known_probes;
  Vec<uint64_t> empty_groups;

  std::atomic<bool> scan_scheduled = false;

  std::mutex results_mutex;
  Vec<CachedAdapter> adapter_cache;
  Ptr<const Results> latest_results = MAKE_PTR(Results);
  Linked<Buffer> last_target;
  uint32_t last_monitor = 0;
  uint32_t extract_generation = 0;
  uint32_t scanned_extract_generation = 0;
  time::SteadyPoint last_scan_at = time::kZeroSteady;
  bool has_last_scan = false;
};

static Ptr<const MemoryScanner::Results> PublishActiveAdapters(MemoryScanner::State& s) {
  auto results = MAKE_PTR(MemoryScanner::Results);
  for (const CachedAdapter& entry : s.adapter_cache) {
    if (entry.active) results->adapters.push_back(entry.adapter.ptr);
  }
  return std::exchange(s.latest_results, std::move(results));
}

MemoryScanner::MemoryScanner() : state(std::make_unique<State>()) {}

MemoryScanner::~MemoryScanner() = default;

Ptr<Object> MemoryScanner::OnClone() const {
  auto clone = MAKE_PTR(MemoryScanner);
  clone->memory->Connect(memory->FindInterface());
  return clone;
}

LoopControl MemoryScanner::results_Impl::OnEach(FnRef<LoopControl(Object&)> cb) const {
  Ptr<const Results> snapshot = obj->PollResults();
  for (const Ptr<Object>& item : snapshot->adapters) {
    RETURN_ON_BREAK(cb(*item));
  }
  return LoopControl::Continue;
}

Ptr<Object> MemoryScanner::results_Impl::OnExtract(Object& child) {
  MemoryScanner::State& s = *obj->state;
  Ptr<Object> extracted;
  Ptr<const Results> old_results;
  {
    auto lock = std::lock_guard(s.results_mutex);
    auto it = std::ranges::find_if(s.adapter_cache, [&](const CachedAdapter& entry) {
      return entry.active && entry.adapter.Get() == &child;
    });
    if (it == s.adapter_cache.end()) return nullptr;
    extracted = it->adapter.Release();
    s.adapter_cache.erase(it);
    ++s.extract_generation;
    old_results = PublishActiveAdapters(s);
  }
  obj->WakeToys();
  return extracted;
}

Ptr<const MemoryScanner::Results> MemoryScanner::PollResults(time::SteadyPoint min_freshness) {
  State& s = *state;
  if (min_freshness <= time::kZeroSteady) {
    auto lock = std::lock_guard(s.results_mutex);
    return s.latest_results;
  }
  Locked<Buffer> target = memory->FindInterface();
  Linked<Buffer> target_link(target);
  const bool monitored = target && target.table->monitor != nullptr;
  const uint32_t current_monitor =
      monitored ? target.table->monitor(target)->load(std::memory_order_relaxed) : 0;
  Ptr<const Results> current;
  bool needs_scan;
  {
    auto lock = std::lock_guard(s.results_mutex);
    current = s.latest_results;
    if (!target) {
      needs_scan = !current->adapters.empty();
    } else {
      bool same_target = s.last_target == target_link;
      bool extracted = s.extract_generation != s.scanned_extract_generation;
      if (!same_target || !s.has_last_scan || extracted) {
        needs_scan = true;
      } else if (monitored) {
        needs_scan = current_monitor != s.last_monitor;
      } else {
        needs_scan = s.last_scan_at < min_freshness;
      }
    }
  }
  if (needs_scan && !s.scan_scheduled.exchange(true, std::memory_order_acq_rel)) {
    scan.Bind().ScheduleRun();
  }
  return current;
}

void MemoryScanner::scan_Impl::OnRun() {
  MemoryScanner::State& s = *obj->state;
  auto scan_lock = std::lock_guard(s.scan_mutex);
  const time::SteadyPoint started_at = time::SteadyNow();
  bool active_set_changed = false;
  Vec<CachedAdapter> dropped;
  Ptr<const Results> old_results;
  struct ClearScanScheduledAndWakeToys {
    MemoryScanner& scanner;
    const bool& active_set_changed;
    ~ClearScanScheduledAndWakeToys() {
      scanner.state->scan_scheduled.store(false, std::memory_order_release);
      if (active_set_changed) scanner.WakeToys();
    }
  } clear_scan_scheduled_and_wake_toys{*obj, active_set_changed};
  auto DeactivateUnclaimedAndDropExpired = [&](const Vec<bool>& claimed) {
    for (Size i = 0; i < s.adapter_cache.size(); ++i) {
      CachedAdapter& entry = s.adapter_cache[i];
      if (!claimed[i] && entry.active) {
        entry.active = false;
        active_set_changed = true;
      }
      if (!entry.active && started_at - entry.last_seen > kCacheTTL) {
        dropped.push_back(std::move(entry));
      }
    }
    std::erase_if(s.adapter_cache, [](const CachedAdapter& entry) { return !entry.adapter.ptr; });
  };

  Locked<Buffer> target = obj->memory->FindInterface();
  if (!target) {
    auto lock = std::lock_guard(s.results_mutex);
    DeactivateUnclaimedAndDropExpired(Vec<bool>(s.adapter_cache.size(), false));
    if (active_set_changed) old_results = PublishActiveAdapters(s);
    s.has_last_scan = false;
    s.last_scan_at = started_at;
    return;
  }

  Linked<Buffer> target_link(target);
  const uint32_t current_monitor =
      target.table->monitor ? target.table->monitor(target)->load(std::memory_order_relaxed) : 0;
  uint32_t start_extract_generation;
  bool target_changed;
  Vec<CachedAdapterSnapshot> snapshot;
  {  // Snapshot adapter_cache
    auto lock = std::lock_guard(s.results_mutex);
    start_extract_generation = s.extract_generation;
    target_changed = s.last_target != target_link;
    if (!target_changed) {
      for (const CachedAdapter& entry : s.adapter_cache) {
        snapshot.push_back({.id = entry.adapter.Get(),
                            .key = entry.key,
                            .expired = !entry.active && started_at - entry.last_seen > kCacheTTL});
      }
    }
  }

  Vec<AddressSpace::Region> regions;
  Ptr<Object> owner;
  {  // Collect the regions of the target
    BufferGuard guard(target);
    if (guard.buffer) owner = guard.buffer.object_ptr->AcquirePtr();
    if (AddressSpace space = AddressSpaceOf(target)) {
      uint64_t address = 0;
      while (true) {
        AddressSpace::Region region = space.table->find_lower_bound(space, address);
        if (region.size == 0) break;
        uint64_t begin = std::max(region.remote_address, address);
        uint64_t end = region.remote_address + region.size;
        if (end <= begin) break;
        if (region.data) region.data += begin - region.remote_address;
        region.remote_address = begin;
        region.size = end - begin;
        regions.push_back(region);
        address = end;
      }
    } else if (!guard.bytes.empty()) {
      regions.push_back({.remote_address = 0,
                         .data = guard.bytes.data(),
                         .size = guard.bytes.size(),
                         .writable = guard.buffer && guard.buffer.table->writable,
                         .executable = false});
    }
  }

  auto RegionBegin = [&regions](uint32_t r) { return regions[r].remote_address; };
  auto RegionEnd = [&regions](uint32_t r) { return regions[r].remote_address + regions[r].size; };

  constexpr Size kProbeSlots = std::bit_ceil(kProbeBudget) * 4;
  constexpr Size kEmptyGroupSlots = 2048;
  if (s.known_probes.empty()) s.known_probes.resize(kProbeSlots);
  if (s.empty_groups.empty()) {
    s.empty_groups.resize(kEmptyGroupSlots);
  } else if (target_changed) {
    std::ranges::fill(s.empty_groups, 0);
  }

  auto ReadProbe = [&](uint64_t address, Size size, uint32_t region) {
    uint8_t bytes[kProbeSize];
    Probe probe = {};
    probe.address = address;
    probe.region = region;
    probe.size = (uint32_t)ReadFromRegion(regions[region], address, Span<char>((char*)bytes, size));
    if (probe.size == 0) {
      probe.probe_class.kind = ProbeKind::Absent;
      return probe;
    }
    probe.hash = HashBytes(bytes, probe.size);
    if (probe.size < kMinProbe) {
      probe.probe_class.kind = ProbeKind::Other;
      return probe;
    }
    bool executable = regions[region].executable;
    Size set_base = MixHash(address, probe.size) & (kProbeSlots - 8);
    for (Size slot = set_base; slot < set_base + 8; ++slot) {
      KnownProbe& known = s.known_probes[slot];
      if (known.known && known.address == address && known.hash == probe.hash &&
          known.executable == executable) {
        probe.probe_class = known.probe_class;
        return probe;
      }
    }
    probe.probe_class = Classify(bytes, (int)probe.size, executable);
    Size victim = set_base + (probe.hash & 7);
    for (Size slot = set_base; slot < set_base + 8; ++slot) {
      if (!s.known_probes[slot].known || s.known_probes[slot].address == address) {
        victim = slot;
        break;
      }
    }
    s.known_probes[victim] = {address, probe.hash, true, executable, probe.probe_class};
    return probe;
  };

  Vec<Probe> probes;
  {  // Survey probes
    uint64_t total = 0;
    for (const AddressSpace::Region& region : regions) total += region.size;
    if (total <= kProbeBudget * kProbeSize) {
      for (uint32_t r = 0; r < regions.size(); ++r) {
        for (uint64_t a = RegionBegin(r); a < RegionEnd(r); a += kProbeSize) {
          probes.push_back(ReadProbe(a, std::min<uint64_t>(kProbeSize, RegionEnd(r) - a), r));
        }
      }
    } else {
      Vec<AddressRange> address_ranges;
      for (const AddressSpace::Region& region : regions) {
        address_ranges.push_back({region.remote_address, region.remote_address + region.size});
      }
      Vec<uint64_t> landmarks(kProbeBudget);
      Size count = SelectMemoryLandmarks(address_ranges, landmarks);
      uint32_t r = 0;
      for (Size i = 0; i < count; ++i) {
        uint64_t a = landmarks[i];
        while (RegionEnd(r) <= a) ++r;
        probes.push_back(ReadProbe(a, std::min<uint64_t>(kProbeSize, RegionEnd(r) - a), r));
      }
    }
  }
  {  // Refine the boundaries between probes of different classes
    Size survey = probes.size();
    Size refine_left = kProbeBudget;
    for (Size i = 0; i + 1 < survey && refine_left > 0; ++i) {
      if (probes[i].region != probes[i + 1].region) continue;
      uint32_t key_low = ProbeKey(probes[i].probe_class);
      uint32_t key_high = ProbeKey(probes[i + 1].probe_class);
      if (key_low == key_high) continue;
      uint64_t low = ProbeEnd(probes[i]);
      uint64_t high = probes[i + 1].address;
      for (int step = 0; step < kRefineSteps && refine_left > 0; ++step) {
        if (high < low + kRefineResolution || high < low + kProbeSize) break;
        uint64_t mid =
            MostTrailingZeros(low + (high - low) / 4, high - kProbeSize - (high - low) / 4);
        mid = std::max(mid, low);
        Probe probe = ReadProbe(mid, kProbeSize, probes[i].region);
        --refine_left;
        probes.push_back(probe);
        uint32_t key = ProbeKey(probe.probe_class);
        if (key == key_low) {
          low = ProbeEnd(probe);
        } else if (key == key_high) {
          high = probe.address;
        } else {
          break;
        }
      }
    }
    std::sort(probes.begin(), probes.end(),
              [](const Probe& a, const Probe& b) { return a.address < b.address; });
  }

  Vec<Group> groups;
  {  // Group neighbouring probes of one class
    for (uint32_t i = 0; i < probes.size(); ++i) {
      const Probe& p = probes[i];
      if (!groups.empty()) {
        Group& last = groups.back();
        const Probe& before = probes[last.first_probe + last.probe_count - 1];
        if (last.region == p.region && ProbeKey(before.probe_class) == ProbeKey(p.probe_class)) {
          ++last.probe_count;
          continue;
        }
      }
      groups.push_back(
          {.first_probe = i, .probe_count = 1, .region = p.region, .kind = p.probe_class.kind});
    }
    {  // Join short runs with the groups of one kind around them
      auto GroupKey = [&](const Group& g) { return ProbeKey(probes[g.first_probe].probe_class); };
      Size out = 0;
      for (Size i = 0; i < groups.size(); ++i) {
        const Group& group = groups[i];
        Size end = i;
        uint32_t short_probes = 0;
        bool joined = false;
        while (out > 0 && groups[out - 1].kind != ProbeKind::Empty &&
               groups[out - 1].region == group.region && end < groups.size() &&
               groups[end].region == group.region && groups[end].kind != ProbeKind::Absent &&
               short_probes + groups[end].probe_count <= kShortRunProbes) {
          short_probes += groups[end].probe_count;
          ++end;
          if (end < groups.size() && groups[end].region == group.region &&
              GroupKey(groups[out - 1]) == GroupKey(groups[end])) {
            groups[out - 1].probe_count += short_probes + groups[end].probe_count;
            i = end;
            joined = true;
            break;
          }
        }
        if (!joined) groups[out++] = group;
      }
      groups.resize(out);
    }
    for (Size i = 0; i < groups.size(); ++i) {
      Group& group = groups[i];
      group.begin = RegionBegin(group.region);
      if (i > 0 && groups[i - 1].region == group.region) {
        const Probe& before = probes[group.first_probe - 1];
        group.begin = MostTrailingZeros(ProbeEnd(before), probes[group.first_probe].address);
        groups[i - 1].end = group.begin;
      }
      group.end = RegionEnd(group.region);
    }
  }
  {  // Refine the edges of empty memory
    for (Size i = 0; i + 1 < groups.size(); ++i) {
      Group& low = groups[i];
      Group& high = groups[i + 1];
      if (low.region != high.region) continue;
      bool low_empty = low.kind == ProbeKind::Empty;
      bool high_empty = high.kind == ProbeKind::Empty;
      if (low_empty == high_empty) continue;
      if (low.kind == ProbeKind::Absent || high.kind == ProbeKind::Absent) continue;
      const Probe& last = probes[low.first_probe + low.probe_count - 1];
      const Probe& first = probes[high.first_probe];
      uint64_t pattern =
          low_empty ? last.probe_class.empty_pattern : first.probe_class.empty_pattern;
      uint64_t from = (low_empty ? ProbeEnd(last) + 7 : last.address + 7) & ~7ull;
      uint64_t to = (low_empty ? ProbeEnd(first) : first.address) & ~7ull;
      if (to <= from) continue;
      if (low_empty)
        to = std::min(to, from + kEdgeSearch);
      else
        from = std::max(from, to - kEdgeSearch);
      uint64_t words[512];
      uint64_t edge = low_empty ? from : to;
      bool readable = true, pattern_ended = false;
      while (readable && !pattern_ended && edge != (low_empty ? to : from)) {
        Size count =
            std::min<uint64_t>(std::size(words), (low_empty ? to - edge : edge - from) / 8);
        uint64_t chunk = low_empty ? edge : edge - 8 * count;
        readable = ReadFromRegion(regions[low.region], chunk,
                                  Span<char>((char*)words, 8 * count)) == 8 * count;
        Size run = 0;
        while (readable && run < count && words[low_empty ? run : count - 1 - run] == pattern) {
          ++run;
        }
        edge = low_empty ? edge + 8 * run : edge - 8 * run;
        pattern_ended = run < count;
      }
      if (readable) low.end = high.begin = edge;
    }
  }

  Vec<uint8_t> scratch;
  Vec<uint32_t> scan;
  Vec<uint16_t> columns;
  auto Scratch = [&scratch] {
    if (scratch.empty()) scratch.resize(kScratchBytes);
    return scratch.data();
  };
  auto FindCachedAdapter = [&](const AdapterKey& key) {
    auto HasSameSubtype = [&](const AdapterKey& cached) {
      if (cached.kind != key.kind) return false;
      using enum FindKind;
      switch (key.kind) {
        case Bytes:
          return cached.hint_kind == key.hint_kind;
        case Text:
          return cached.text_encoding == key.text_encoding;
        case Table:
          return true;
        case Picture:
          return cached.picture.pixel == key.picture.pixel;
        case Samples:
          return cached.samples.kind == key.samples.kind;
      }
      return false;
    };
    const AddressRange range = key.addresses;
    auto first = std::ranges::lower_bound(probes, range.begin, {}, &Probe::address);
    const bool single_probe = first != probes.end() && first->address < range.end &&
                              (first + 1 == probes.end() || (first + 1)->address >= range.end);
    int found = -1;
    uint64_t found_overlap = 0, found_difference = 0;
    for (int i = 0; i < (int)snapshot.size(); ++i) {
      const CachedAdapterSnapshot& entry = snapshot[i];
      if (entry.claimed || entry.expired || !HasSameSubtype(entry.key)) continue;
      const AddressRange cached = entry.key.addresses;
      uint64_t cached_size = cached.end - cached.begin;
      uint64_t size = range.end - range.begin;
      uint64_t overlap = OverlapSize(cached, range);
      bool significant =
          overlap >= std::max(cached_size, size) - overlap ||
          (single_probe && cached.begin <= first->address && first->address < cached.end);
      if (!significant) continue;
      uint64_t difference = cached_size + size - 2 * overlap;
      if (found < 0 || overlap > found_overlap ||
          (overlap == found_overlap && difference < found_difference)) {
        found = i;
        found_overlap = overlap;
        found_difference = difference;
      }
    }
    return found;
  };
  auto Unclaim = [&](Piece& piece) {
    if (piece.cached_index >= 0) snapshot[piece.cached_index].claimed = false;
    piece.cached_index = -1;
  };

  Vec<Piece> structured;
  {  // Analyse the groups
    auto AnalysedRange = [&](const Group& group) -> AddressRange {
      Size after = group.first_probe + group.probe_count;
      bool probe_before =
          group.first_probe > 0 && probes[group.first_probe - 1].region == group.region;
      bool probe_after = after < probes.size() && probes[after].region == group.region;
      return {probe_before ? probes[group.first_probe - 1].address : RegionBegin(group.region),
              probe_after ? ProbeEnd(probes[after]) : RegionEnd(group.region)};
    };
    auto AnalysisAllowance = [&](const Group& group) {
      Size after = group.first_probe + group.probe_count;
      const Probe& first = probes[group.first_probe];
      const Probe& last = probes[after - 1];
      uint64_t edges = 0;
      if (group.first_probe > 0 && probes[group.first_probe - 1].region == group.region) {
        uint64_t interval = ProbeEnd(first) - probes[group.first_probe - 1].address;
        if (interval <= kEdgeSearch) edges += interval + kMaxRecord;
      }
      if (after < probes.size() && probes[after].region == group.region) {
        uint64_t interval = ProbeEnd(probes[after]) - last.address;
        if (interval <= kEdgeSearch) edges += interval + kMaxRecord;
      }
      AddressRange analysed = AnalysedRange(group);
      uint64_t allowance = 0;
      if (group.kind == ProbeKind::Picture) {
        allowance = std::min(kPictureAnalysisBytes,
                             2 * (analysed.end - analysed.begin) + kPictureFloorBytes) +
                    kRecordSizeBytes + edges;
      } else if (group.kind == ProbeKind::Table) {
        allowance = kRecordSizeBytes + edges;
      } else if (group.kind == ProbeKind::Text) {
        allowance = edges;
      } else if (group.kind == ProbeKind::Series) {
        allowance = kProbeSize;
      }
      if (group.kind != ProbeKind::Text) {
        uint64_t candidates = 0;
        for (uint32_t k = 0; k < group.probe_count; ++k) {
          candidates += probes[group.first_probe + k].probe_class.sample_format.has_value();
        }
        allowance += kSampleRunBytes * std::min<uint64_t>(candidates, kSampleRunsPerGroup);
      }
      return allowance;
    };
    Vec<uint32_t> order;
    for (uint32_t i = 0; i < groups.size(); ++i) {
      ProbeKind kind = groups[i].kind;
      if (groups[i].end <= groups[i].begin) continue;
      if (kind == ProbeKind::Picture || kind == ProbeKind::Table || kind == ProbeKind::Series ||
          kind == ProbeKind::Text) {
        order.push_back(i);
      } else if (kind == ProbeKind::Other || kind == ProbeKind::Compressed) {
        for (uint32_t k = 0; k < groups[i].probe_count; ++k) {
          if (probes[groups[i].first_probe + k].probe_class.sample_format.has_value()) {
            order.push_back(i);
            break;
          }
        }
      }
    }
    std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
      uint64_t size_a = groups[a].end - groups[a].begin, size_b = groups[b].end - groups[b].begin;
      if (size_a != size_b) return size_a > size_b;
      return groups[a].begin < groups[b].begin;
    });
    {  // Groups within the analysis budget
      const uint64_t budget =
          std::max<uint64_t>(kProbeBudget * kAnalysisBytesPerProbe, kMinAnalysisBytes);
      uint64_t allowed = 0;
      Size analysed = 0;
      while (analysed < order.size()) {
        uint64_t allowance = AnalysisAllowance(groups[order[analysed]]);
        if (allowed + allowance > budget) break;
        allowed += allowance;
        ++analysed;
      }
      order.resize(analysed);
    }
    auto ClaimCachedAdapter = [&](int index, uint32_t region) {
      snapshot[index].claimed = true;
      structured.push_back({.key = snapshot[index].key, .region = region, .cached_index = index});
    };
    auto OverlapsFind = [&](const Probe& probe) {
      return std::ranges::any_of(structured, [&](const Piece& find) {
        return OverlapSize(find.key.addresses, {probe.address, ProbeEnd(probe)}) > 0;
      });
    };
    auto InsideFind = [&](const Group& group, auto&& matches) {
      return std::ranges::any_of(structured, [&](const Piece& find) {
        return matches(find.key.kind) && find.key.addresses.begin <= group.begin &&
               group.end <= find.key.addresses.end;
      });
    };
    for (uint32_t index : order) {
      const Group& group = groups[index];
      if (InsideFind(group, [](FindKind k) { return k == FindKind::Picture; })) continue;
      const uint64_t region_begin = RegionBegin(group.region);
      const uint64_t region_end = RegionEnd(group.region);
      uint64_t group_key = 0x9E3779B97F4A7C15ull;
      group_key = MixHash(group_key, group.begin);
      group_key = MixHash(group_key, group.end);
      group_key = MixHash(group_key, region_begin);
      group_key = MixHash(group_key, region_end);
      group_key = MixHash(group_key, (uint64_t)group.kind);
      group_key = MixHash(group_key, group.probe_count);
      {  // Skip unchanged groups whose last analysis found nothing
        auto MixProbe = [&](const Probe& probe) {
          group_key = MixHash(group_key, probe.address);
          group_key = MixHash(group_key, probe.size);
          group_key = MixHash(group_key, probe.hash);
        };
        if (group.first_probe > 0 && probes[group.first_probe - 1].region == group.region) {
          MixProbe(probes[group.first_probe - 1]);
        }
        for (uint32_t k = 0; k < group.probe_count; ++k) MixProbe(probes[group.first_probe + k]);
        Size after = group.first_probe + group.probe_count;
        if (after < probes.size() && probes[after].region == group.region) MixProbe(probes[after]);
      }
      const Size empty_base = group_key & (kEmptyGroupSlots - 4);
      if (!target_changed && group_key != 0) {
        bool empty = false;
        for (Size slot = empty_base; slot < empty_base + 4 && !empty; ++slot) {
          empty = s.empty_groups[slot] == group_key;
        }
        if (empty) continue;
      }
      const Size structured_before = structured.size();
      const uint64_t allowance = AnalysisAllowance(group);
      uint64_t group_bytes = 0;
      auto Fetch = [&](uint64_t address, Size size, uint8_t* out) {
        if (group_bytes + size > allowance) return false;
        Size got = ReadFromRegion(regions[group.region], address, Span<char>((char*)out, size));
        group_bytes += got;
        return got == size;
      };
      auto BlockDifference = [&](uint64_t address, uint64_t other_address) {
        uint8_t block[kBlock], other_block[kBlock];
        if (!Fetch(address, kBlock, block) || !Fetch(other_address, kBlock, other_block)) {
          return 1e30f;
        }
        return (float)BlockSad(block, other_block);
      };
      auto GroupProbe = [&](uint32_t k) -> const Probe& { return probes[group.first_probe + k]; };

      bool picture_found = false;
      {  // Pictures
        if (group.kind == ProbeKind::Picture) {
          {  // Cached pictures
            auto PixelSize = [](PictureFormat::Pixel pixel) {
              using enum PictureFormat::Pixel;
              switch (pixel) {
                case Gray8:
                case YUV420:
                  return 1;
                case Gray16:
                  return 2;
                case RGB24:
                case BGR24:
                  return 3;
                case RGBX32:
                case BGRX32:
                  return 4;
              }
              return 0;
            };
            for (int i = 0; i < (int)snapshot.size(); ++i) {
              const CachedAdapterSnapshot& entry = snapshot[i];
              if (entry.claimed || entry.expired || entry.key.kind != FindKind::Picture) continue;
              const AddressRange cached = entry.key.addresses;
              if (cached.end <= group.begin || group.end <= cached.begin) continue;
              const int pixel_size = PixelSize(entry.key.picture.pixel);
              bool overlaps_probe = false;
              for (uint32_t k = 0; k < group.probe_count && !overlaps_probe; ++k) {
                const Probe& probe = GroupProbe(k);
                overlaps_probe = probe.probe_class.kind == ProbeKind::Picture &&
                                 probe.probe_class.pixel_size == pixel_size &&
                                 OverlapSize(cached, {probe.address, ProbeEnd(probe)}) > 0;
              }
              if (!overlaps_probe) continue;
              ClaimCachedAdapter(i, group.region);
              picture_found = true;
            }
          }
          uint32_t anchors[4];
          int anchor_count = 0;
          {  // Anchors
            uint32_t candidates[1024];
            int count = 0;
            for (uint32_t k = 0; k < group.probe_count && count < 1024; ++k) {
              if (GroupProbe(k).probe_class.kind == ProbeKind::Picture) candidates[count++] = k;
            }
            std::sort(candidates, candidates + count, [&](uint32_t a, uint32_t b) {
              uint8_t spread_a = GroupProbe(a).probe_class.spread;
              uint8_t spread_b = GroupProbe(b).probe_class.spread;
              return spread_a != spread_b ? spread_a < spread_b : a < b;
            });
            for (int q : {75, 50, 90, 25}) {
              if (count == 0) break;
              uint32_t k = candidates[q * (count - 1) / 100];
              bool seen = false;
              for (int j = 0; j < anchor_count; ++j) seen |= anchors[j] == k;
              if (!seen) anchors[anchor_count++] = k;
            }
          }

          auto FindEdge = [&](uint64_t row, uint32_t stride, int inward, float unrelated,
                              uint64_t& edge) {
            uint64_t reach = std::min<uint64_t>(2ull * stride, kEdgeWindow - stride / 2);
            uint64_t w0, w1;
            if (inward > 0) {
              w0 = row - region_begin >= reach ? row - reach : region_begin;
              if (region_end < region_begin + stride) return false;
              w1 = std::min<uint64_t>(row + stride / 2, region_end - stride);
            } else {
              w0 = std::max<uint64_t>(row >= stride / 2 ? row - stride / 2 : 0,
                                      region_begin + stride);
              w1 = std::min<uint64_t>(row + reach, region_end);
            }
            if (w1 <= w0 + 2 * kEdgeSide) return false;
            int window_size = (int)(w1 - w0);
            uint8_t* window_bytes = Scratch();
            uint8_t* row_bytes = window_bytes + window_size;
            uint8_t* differences = window_bytes + kSecondScratch;
            if (!Fetch(w0, window_size, window_bytes)) return false;
            if (!Fetch(inward > 0 ? w0 + stride : w0 - stride, window_size, row_bytes)) {
              return false;
            }
            uint64_t total = 0;
            for (int i = 0; i < window_size; ++i) {
              differences[i] = (uint8_t)std::abs(window_bytes[i] - row_bytes[i]);
              total += differences[i];
            }
            int64_t best = 0, prefix = 0;
            int split = 0;
            for (int i = 0; i < window_size; ++i) {
              prefix += int64_t(differences[i]) * window_size - int64_t(total);
              int64_t score = inward > 0 ? prefix : -prefix;
              if (score > best) best = score, split = i + 1;
            }
            if (split < kEdgeSide || split + kEdgeSide > window_size) return false;
            int before = 0, after = 0;
            for (int i = 0; i < kEdgeSide; ++i) {
              before += differences[split - 1 - i];
              after += differences[split + i];
            }
            float outside = float(inward > 0 ? before : after) / kEdgeSide;
            float inside = float(inward > 0 ? after : before) / kEdgeSide;
            if (outside < std::max(kEdgeLevel, kEdgeUnrelated * unrelated) ||
                outside < kEdgeFactor * inside) {
              return false;
            }
            edge = w0 + uint64_t(split);
            return true;
          };

          auto PlaneRowsMatch = [&](uint64_t start, uint32_t stride, uint64_t rows) {
            int passed = 0, tested = 0;
            for (uint64_t r : {uint64_t(1), rows / 4, rows / 2, rows - 3}) {
              if (r + 2 >= rows) continue;
              uint64_t block = start + r * stride + stride / 4;
              ++tested;
              float row_difference = BlockDifference(block, block + stride);
              float half_difference = BlockDifference(block, block + stride / 2);
              passed += half_difference >= kMinContrast * kBlock &&
                        row_difference <= kRowContinue * half_difference;
            }
            return tested > 0 && 2 * passed > tested;
          };

          for (int attempt = 0; attempt < anchor_count; ++attempt) {
            const Probe& anchor_probe = GroupProbe(anchors[attempt]);
            if (OverlapsFind(anchor_probe)) continue;
            if (scan.empty()) {
              scan.resize(kMaxStridePixels + 1);
              columns.resize(kMaxStridePixels * 4 + 128);
            }
            uint8_t* const second = Scratch() + kSecondScratch;
            const int pixel_size = anchor_probe.probe_class.pixel_size;
            int grid = -1;
            if (pixel_size == 4 && anchor_probe.probe_class.constant_column) {
              grid =
                  (int)((anchor_probe.address + *anchor_probe.probe_class.constant_column + 1) % 4);
            }
            if (pixel_size <= 2) grid = 0;
            if (region_end - region_begin < 4 * uint64_t(kBlock) + uint64_t(pixel_size)) continue;
            uint64_t anchor = std::clamp<uint64_t>(anchor_probe.address, region_begin,
                                                   region_end - kBlock - uint64_t(pixel_size));
            if (grid >= 0) {
              anchor += (uint64_t(grid) + uint64_t(pixel_size) - anchor % uint64_t(pixel_size)) %
                        uint64_t(pixel_size);
            }
            if (anchor + kBlock > region_end) continue;
            const AddressRange own = AnalysedRange(group);
            uint64_t forward = own.end > anchor + kBlock ? own.end - (anchor + kBlock) : 0;
            uint64_t back = anchor > own.begin ? anchor - own.begin : 0;
            int dir = forward >= back ? 1 : -1;
            uint64_t room = std::max(forward, back);
            uint32_t lmin = kMinStridePixels * uint32_t(pixel_size);
            uint32_t lmax =
                uint32_t(std::min<uint64_t>(uint64_t(kMaxStridePixels) * pixel_size, room / 3) /
                         pixel_size * pixel_size);
            if (lmax < lmin) continue;
            uint32_t stride = 0;
            float mean = 0;
            {  // Row stride
              int count = int((lmax - lmin) / uint32_t(pixel_size)) + 1;
              auto LagAddress = [&](uint64_t lag) { return dir > 0 ? anchor + lag : anchor - lag; };
              uint8_t* ref = Scratch();
              uint8_t* span = ref + kBlock;
              uint64_t span_begin = dir > 0 ? anchor + lmin : anchor - lmax;
              Size span_size = lmax - lmin + kBlock;
              if (!Fetch(anchor, kBlock, ref) || !Fetch(span_begin, span_size, span)) continue;
              for (int k = 0; k < count; ++k) {
                uint64_t lag = lmin + uint64_t(k) * pixel_size;
                scan[k] = BlockSad(ref, span + (dir > 0 ? lag - lmin : lmax - lag));
              }
              uint64_t sum = 0;
              int kmin = 0;
              for (int k = 0; k < count; ++k) {
                sum += scan[k];
                if (scan[k] < scan[kmin]) kmin = k;
              }
              mean = float(sum) / float(count);
              uint32_t lstar = lmin + uint32_t(kmin) * uint32_t(pixel_size);
              if (mean < kMinTexture * kBlock) continue;
              if (float(scan[kmin]) > kRowMatch * mean) continue;
              auto LagDifference = [&](uint64_t lag) {
                if (lag <= lmax && lag >= lmin && (lag - lmin) % uint32_t(pixel_size) == 0) {
                  return float(scan[(lag - lmin) / uint32_t(pixel_size)]);
                }
                return BlockDifference(anchor, LagAddress(lag));
              };
              bool whole_pixels = pixel_size != 3;
              for (uint32_t k = 8; k >= 1; --k) {
                if (lstar % k) continue;
                uint32_t candidate = lstar / k;
                if ((whole_pixels && candidate % uint32_t(pixel_size)) || candidate < lmin)
                  continue;
                float d1 = LagDifference(candidate), d2 = LagDifference(2ull * candidate),
                      d3 = LagDifference(3ull * candidate);
                if (d1 <= kRowMatch * mean && d2 <= kFarMatch * mean && d3 <= kFarMatch * mean &&
                    d1 <= kDivisorSlack * float(scan[kmin]) + kFlatBlock * kBlock) {
                  stride = candidate;
                  break;
                }
              }
              if (!stride) continue;
              {  // Vote of blocks
                int votes[2 * kShiftRange + 1] = {};
                int voters = 0;
                int64_t hop = 4 * int64_t(stride) +
                              int64_t(stride / 8 / uint32_t(pixel_size) * uint32_t(pixel_size));
                int64_t reach = int64_t(stride) + int64_t(kShiftRange * pixel_size) + kBlock;
                for (int j = -4; j < 4; ++j) {
                  int64_t block_address = int64_t(anchor) + j * hop;
                  if (block_address < int64_t(region_begin) ||
                      block_address + kBlock > int64_t(region_end)) {
                    continue;
                  }
                  if (dir > 0 ? block_address + reach > int64_t(region_end)
                              : block_address - reach + kBlock < int64_t(region_begin)) {
                    continue;
                  }
                  uint8_t* block = second;
                  uint8_t* shifted_block = second + kBlock;
                  int64_t y_begin =
                      block_address + dir * (int64_t(stride) - kShiftRange * pixel_size);
                  int64_t y_low = std::min(
                      y_begin, block_address + dir * (int64_t(stride) + kShiftRange * pixel_size));
                  Size y_size = 2 * kShiftRange * pixel_size + kBlock;
                  if (!Fetch(uint64_t(block_address), kBlock, block) ||
                      !Fetch(uint64_t(y_low), y_size, shifted_block)) {
                    continue;
                  }
                  uint32_t lowest = ~0u, highest = 0;
                  int arg = 0;
                  for (int d = -kShiftRange; d <= kShiftRange; ++d) {
                    int64_t v_at = block_address + dir * (int64_t(stride) + d * pixel_size);
                    uint32_t difference = BlockSad(block, shifted_block + (v_at - y_low));
                    if (difference < lowest) lowest = difference, arg = d;
                    highest = std::max(highest, difference);
                  }
                  if (float(lowest) > kVoteContrast * float(highest)) continue;
                  ++votes[arg + kShiftRange];
                  ++voters;
                }
                int winner = kShiftRange;
                for (int d = 0; d <= 2 * kShiftRange; ++d) {
                  if (votes[d] > votes[winner]) winner = d;
                }
                if (voters < 2 || 2 * votes[winner] <= voters) continue;
                int64_t corrected = int64_t(stride) + int64_t(winner - kShiftRange) * pixel_size;
                if (corrected < int64_t(lmin)) continue;
                stride = uint32_t(corrected);
              }
              int verified = 1;
              for (int rows = 2; rows <= kMaxVerifyRows; rows *= 2) {
                uint64_t lag = uint64_t(rows) * stride;
                if (lag > room) break;
                if (BlockDifference(anchor, LagAddress(lag)) > kFarMatch * mean) break;
                verified = rows;
              }
              if (verified < kMinVerifyRows) continue;
            }

            uint64_t lo = region_begin, hi = region_end;
            bool start_found = false, end_found = false;
            {  // Extent
              uint32_t half = (stride / 2) / uint32_t(pixel_size) * uint32_t(pixel_size);
              uint64_t tail = uint64_t(kBlock) + 2ull * stride;
              if (region_end - region_begin >= tail + stride) {
                uint64_t origin =
                    anchor + tail <= region_end
                        ? anchor
                        : anchor - ((anchor + tail - region_end + stride - 1) / stride) * stride;
                int tests = 0;
                auto BlockAddress = [&](int64_t k, uint32_t j) {
                  return uint64_t(int64_t(origin) + k * int64_t(stride)) +
                         (j * stride / 4) / uint32_t(pixel_size) * uint32_t(pixel_size);
                };
                auto RowContinues = [&](int64_t k) {
                  if (++tests > kMaxRowTests) return false;
                  float row_difference = 0, half_difference = 0;
                  int informative = 0;
                  for (uint32_t j = 0; j < 4; ++j) {
                    uint64_t block = BlockAddress(k, j);
                    if (BlockDifference(block, block + pixel_size) < kBlockTexture * kBlock) {
                      continue;
                    }
                    ++informative;
                    row_difference += BlockDifference(block, block + stride);
                    half_difference += BlockDifference(block, block + half);
                  }
                  return informative >= 2 &&
                         half_difference >= kMinContrast * float(informative) * kBlock &&
                         row_difference <= kRowContinue * half_difference;
                };
                auto HasShorterPeriod = [&](int64_t k) {
                  for (uint32_t j = 0; j < 4; ++j) {
                    uint64_t block = BlockAddress(k, j);
                    if (BlockDifference(block, block + pixel_size) < kBlockTexture * kBlock) {
                      continue;
                    }
                    float own_difference = BlockDifference(block, block + stride);
                    for (uint32_t d = 2; d <= kMaxDivisor; ++d) {
                      if (stride % d || stride / d < lmin) continue;
                      if (BlockDifference(block, block + stride / d) <=
                          kShorterPeriod * own_difference) {
                        return true;
                      }
                    }
                    return false;
                  }
                  return false;
                };
                int64_t kpos = int64_t((region_end - origin - tail) / stride);
                int64_t kneg = -int64_t((origin - region_begin) / stride);
                auto RowBelongs = [&](int64_t k, int sign, int64_t limit) {
                  if (RowContinues(sign * k)) return true;
                  return k + 2 <= limit && RowContinues(sign * (k + 1)) &&
                         RowContinues(sign * (k + 2));
                };
                auto FindLastRow = [&](int64_t limit, int sign) -> int64_t {
                  if (limit < 1) return 0;
                  int64_t good = 0, bad = -1;
                  bool go = true;
                  for (int64_t k = 1; go && k <= limit; k *= 2) {
                    if (k > 1 && HasShorterPeriod(sign * k)) {
                      bad = k;
                      break;
                    }
                    if (RowBelongs(k, sign, limit)) {
                      good = k;
                    } else {
                      bad = k;
                      go = false;
                    }
                  }
                  if (bad < 0 && good < limit) {
                    if (RowBelongs(limit, sign, limit))
                      good = limit;
                    else
                      bad = limit;
                  }
                  if (bad < 0) return good;
                  while (bad - good > 1) {
                    int64_t mid = (good + bad) / 2;
                    if (RowBelongs(mid, sign, limit))
                      good = mid;
                    else
                      bad = mid;
                  }
                  for (int step = 0; step < 3 && good > 0 && !RowContinues(sign * good); ++step) {
                    --good;
                  }
                  return good;
                };
                auto ExtendFlatRows = [&](int64_t k, int sign, int64_t limit) {
                  for (int step = 0; step < kMaxFlatRows && k < limit; ++step) {
                    float row_difference = 0;
                    for (uint32_t j = 0; j < 4; ++j) {
                      uint64_t block = BlockAddress(sign * (k + 1), j);
                      row_difference +=
                          BlockDifference(block, sign > 0 ? block - stride : block + stride);
                    }
                    if (row_difference > kFlatBlock * 4 * kBlock) break;
                    ++k;
                  }
                  return k;
                };
                int64_t khi = FindLastRow(kpos, 1), klo = -FindLastRow(-kneg, -1);
                if (-klo < -kneg && klo > kneg + 1) klo = -ExtendFlatRows(-klo, -1, -kneg - 1);
                if (khi < kpos - 1) khi = ExtendFlatRows(khi, 1, kpos - 1);
                if (klo != kneg) {
                  uint64_t inner_row = uint64_t(int64_t(origin) + klo * int64_t(stride));
                  lo = inner_row;
                  start_found = FindEdge(inner_row, stride, 1, mean / kBlock, lo);
                }
                if (khi < kpos) {
                  uint64_t inner_row = uint64_t(int64_t(origin) + (khi + 1) * int64_t(stride));
                  hi = std::min<uint64_t>(region_end, inner_row + stride);
                  end_found = FindEdge(inner_row, stride, -1, mean / kBlock, hi);
                }
              }
              if (hi < lo + 3ull * stride) continue;
            }
            uint64_t first = 0, rows = 0;
            {  // First row and row count
              auto SnapToPixel = [&](uint64_t address) {
                if (grid < 0) return address;
                uint64_t remainder =
                    (address + uint64_t(pixel_size) - uint64_t(grid)) % uint64_t(pixel_size);
                return remainder * 2 <= uint64_t(pixel_size)
                           ? address - remainder
                           : address + (uint64_t(pixel_size) - remainder);
              };
              if (start_found) {
                first = SnapToPixel(lo);
                uint64_t aligned = MostTrailingZeros(first > region_begin + 8ull * pixel_size
                                                         ? first - 8ull * pixel_size
                                                         : region_begin,
                                                     first + 8ull * pixel_size);
                if (std::countr_zero(aligned) >= 4 && aligned % pixel_size == first % pixel_size)
                  first = aligned;
              } else if (lo == region_begin) {
                first = region_begin;
              } else {
                uint64_t base = SnapToPixel(lo + uint64_t(pixel_size) - 1);
                uint64_t phase = base;
                bool wrap_found = false;
                uint64_t nrows = hi > base ? (hi - base) / stride : 0;
                {  // Row phase
                  if (nrows >= 3 && stride + 64 <= columns.size()) {
                    int phase_rows = int(std::min<uint64_t>(kPhaseRows, nrows - 1));
                    uint16_t* jump = columns.data();
                    memset(jump, 0, (size_t(stride) + 64) * sizeof(uint16_t));
                    uint64_t u0 = base + uint64_t(pixel_size);
                    bool complete = true;
                    for (int r = 0; r < phase_rows && complete; ++r) {
                      uint64_t row_address = u0 + uint64_t(r) * (nrows - 2) /
                                                      uint64_t(std::max(1, phase_rows - 1)) *
                                                      stride;
                      complete = Fetch(row_address - pixel_size, stride + pixel_size, second);
                      for (uint32_t i = 0; i < stride && complete; ++i) {
                        jump[i] += (uint16_t)std::abs(second[i + pixel_size] - second[i]);
                      }
                    }
                    if (complete) {
                      uint32_t step = grid >= 0 ? uint32_t(pixel_size) : 1;
                      uint32_t best_sum = 0, best_i = 0, candidates = 0;
                      uint64_t total = 0;
                      for (uint32_t i = 0; i < stride; i += step) {
                        uint32_t column_sum = 0;
                        for (int k = 0; k < pixel_size; ++k) {
                          uint32_t j =
                              i + uint32_t(k) < stride ? i + uint32_t(k) : i + uint32_t(k) - stride;
                          column_sum += jump[j];
                        }
                        if (column_sum > best_sum) best_sum = column_sum, best_i = i;
                        total += column_sum;
                        ++candidates;
                      }
                      float column_mean = float(total) / float(candidates);
                      if (float(best_sum) >= kWrapFactor * column_mean &&
                          best_sum >= uint32_t(phase_rows * pixel_size * 2)) {
                        wrap_found = true;
                        uint32_t i = best_i + uint32_t(pixel_size), flat = 0;
                        uint16_t border = uint16_t(kBorderLevel * phase_rows);
                        while (flat < stride / 2 && jump[i % stride] <= border) ++i, ++flat;
                        uint32_t start = best_i;
                        if (flat >= uint32_t(2 * pixel_size))
                          start = grid >= 0
                                      ? (i / uint32_t(pixel_size) * uint32_t(pixel_size)) % stride
                                      : i % stride;
                        uint32_t snapped = start;
                        int snapped_rank = 0;
                        for (uint32_t back_columns = uint32_t(pixel_size);
                             back_columns <= uint32_t(kBorderPixels * pixel_size) &&
                             back_columns < stride;
                             back_columns += uint32_t(pixel_size)) {
                          uint32_t j = (start + stride - back_columns) % stride;
                          bool flat_column = true;
                          for (int k = 0; k < pixel_size; ++k)
                            flat_column &= jump[(j + uint32_t(k)) % stride] <= border;
                          if (!flat_column) break;
                          uint64_t at_address = u0 + j;
                          int rank = at_address % 4096 == 0 ? 3
                                     : at_address % 64 == 0 ? 2
                                     : at_address % 16 == 0 ? 1
                                                            : 0;
                          if (rank > snapped_rank) snapped_rank = rank, snapped = j;
                        }
                        phase = u0 + snapped;
                      }
                    }
                  }
                }
                if (!wrap_found && end_found) phase = SnapToPixel(hi);
                first = lo + (phase >= lo ? (phase - lo) % stride
                                          : (stride - (lo - phase) % stride) % stride);
              }
              uint64_t extra = end_found ? stride / 2 : 0;
              rows = hi + extra > first ? (hi + extra - first) / stride : 0;
              while (rows > 0 && first + rows * stride > region_end) --rows;
              if (rows < kMinPictureRows || first < region_begin ||
                  first + rows * stride > region_end)
                continue;
              if (stride / uint32_t(pixel_size) > kMaxAspect * rows) continue;
            }

            using enum PictureFormat::Pixel;
            const PictureFormat::Pixel pixels[4] = {Gray8, Gray16, RGB24, BGRX32};
            AddressRange addresses = {first, first + rows * stride};
            PictureFormat format = {.pixel = pixels[pixel_size - 1],
                                    .row_stride = stride,
                                    .width = stride / uint32_t(pixel_size),
                                    .height = (uint32_t)rows};
            {  // Padding of rows
              uint32_t padding = 0;
              int rows_read = (int)std::min<uint64_t>(kPhaseRows, rows);
              uint16_t* constant = columns.data();
              bool complete = stride <= columns.size();
              if (complete) {
                for (uint32_t i = 0; i < stride; ++i) constant[i] = 1;
              }
              uint8_t* first_row = second;
              uint8_t* row = second + stride;
              for (int r = 0; r < rows_read && complete; ++r) {
                uint64_t at_row =
                    first +
                    (1 + uint64_t(r) * (rows - 2) / uint64_t(std::max(1, rows_read - 1))) * stride;
                complete = Fetch(at_row, stride, r == 0 ? first_row : row);
                if (r == 0 || !complete) continue;
                for (uint32_t i = 0; i < stride; ++i) constant[i] &= row[i] == first_row[i];
              }
              if (complete) {
                while (padding < stride && constant[stride - 1 - padding]) ++padding;
                uint32_t leading = 0;
                while (leading < stride - padding && constant[leading] &&
                       first_row[leading] == first_row[stride - 1]) {
                  ++leading;
                }
                leading = leading / uint32_t(pixel_size) * uint32_t(pixel_size);
                uint32_t width_bytes = stride - padding - leading;
                if (padding + leading >= uint32_t(pixel_size) && padding > 0 &&
                    width_bytes >= stride / 2) {
                  format.width = (width_bytes + pixel_size - 1) / uint32_t(pixel_size);
                  if (leading > 0 && first + leading + rows * stride <= region_end) {
                    first += leading;
                    addresses = {first, first + rows * stride};
                  }
                }
              }
            }
            {  // Planes
              if (pixel_size == 1 && stride % 2 == 0) {
                uint32_t half_stride = stride / 2;
                uint64_t candidates[2] = {rows % 2 == 0 ? rows : rows + 1,
                                          rows % 2 == 0 ? 0 : rows - 1};
                for (uint64_t luma_rows : candidates) {
                  if (luma_rows < kMinPictureRows || first + luma_rows * stride > region_end)
                    continue;
                  uint64_t plane_bytes = luma_rows / 2 * half_stride;
                  auto FindPlane = [&](uint64_t from, uint64_t& start) {
                    if (from + half_stride + plane_bytes > region_end) return false;
                    uint64_t edge = 0;
                    if (!FindEdge(from + half_stride, half_stride, 1, 0, edge)) return false;
                    if (edge < from || edge > from + kChromaGap) return false;
                    if (edge + plane_bytes > region_end) return false;
                    if (!PlaneRowsMatch(edge, half_stride, luma_rows / 2)) return false;
                    start = edge;
                    return true;
                  };
                  uint64_t u_plane = 0, v_plane = 0;
                  if (!FindPlane(first + luma_rows * stride, u_plane) ||
                      !FindPlane(u_plane + plane_bytes, v_plane))
                    continue;
                  format.pixel = YUV420;
                  format.height = (uint32_t)luma_rows;
                  format.chroma_row_stride = half_stride;
                  format.u_plane_offset = (int64_t)(u_plane - first);
                  format.v_plane_offset = (int64_t)(v_plane - first);
                  addresses.end = v_plane + plane_bytes;
                  break;
                }
              }
            }
            structured.push_back(
                {.key = {.kind = FindKind::Picture, .addresses = addresses, .picture = format},
                 .region = group.region});
            picture_found = true;
          }
        }
      }

      {  // Sample runs
        if (group.kind != ProbeKind::Text) {
          int runs_tried = 0;
          for (uint32_t k = 0; k < group.probe_count && runs_tried < kSampleRunsPerGroup; ++k) {
            const Probe& probe = GroupProbe(k);
            const ProbeClass& probe_class = probe.probe_class;
            if (!probe_class.sample_format || OverlapsFind(probe)) continue;
            ++runs_tried;
            const SamplesFormat format = *probe_class.sample_format;
            int cached = -1;
            for (int i = 0; i < (int)snapshot.size() && cached < 0; ++i) {
              const CachedAdapterSnapshot& entry = snapshot[i];
              const AddressRange range = entry.key.addresses;
              if (!entry.claimed && !entry.expired && entry.key.kind == FindKind::Samples &&
                  entry.key.samples.kind == format.kind &&
                  OverlapSize(range, {probe.address, ProbeEnd(probe)}) > 0 &&
                  region_begin <= range.begin && range.end <= region_end) {
                cached = i;
              }
            }
            if (cached >= 0) {
              ClaimCachedAdapter(cached, group.region);
              continue;
            }
            const bool is_float = format.kind == SamplesFormat::Kind::Float32;
            const int channels = format.channels;
            const uint64_t frame = uint64_t(channels) * SampleSize(format.kind);
            uint64_t stretch_begin = probe.address + probe_class.sample_first;
            uint64_t stretch_end =
                stretch_begin +
                (probe_class.sample_last - probe_class.sample_first) / frame * frame;
            if (stretch_end <= stretch_begin) continue;
            uint64_t far_lo = std::max(
                region_begin, probe.address > kSampleReach ? probe.address - kSampleReach : 0);
            uint64_t far_hi = std::min(region_end, probe.address + kProbeSize + kSampleReach);
            if (stretch_begin < far_lo || stretch_end > far_hi) continue;
            const AddressRange analysed = AnalysedRange(group);
            bool whole_reach = false;
            uint64_t begin = 0, end = 0;
            bool accepted = false;
            while (true) {
              uint64_t w_lo = far_lo, w_hi = far_hi;
              if (!whole_reach) {
                w_lo = std::max(far_lo, std::min(stretch_begin, analysed.begin > kSampleWindow
                                                                    ? analysed.begin - kSampleWindow
                                                                    : 0));
                w_hi = std::min(far_hi, std::max(stretch_end, analysed.end + kSampleWindow));
              }
              uint8_t* const data = Scratch();
              if (!Fetch(w_lo, w_hi - w_lo, data)) break;
              bool edge_hit = false;
              double step_sum = 0, step2_sum = 0, magnitude = 0;
              uint64_t step_count = 0, step2_count = 0, values = 0;
              uint64_t positive[8] = {}, negative[8] = {};
              struct Walk {
                float previous[8] = {}, previous2[8] = {};
                float level = 0;
                int zeros = 0;
                bool have_previous = false, have_previous2 = false;
              };
              auto TakeFrame = [&](Walk& walk, uint64_t at_address, float limit, bool count_it,
                                   bool& zero) {
                const uint8_t* frame_bytes = data + (at_address - w_lo);
                float values_now[8];
                bool all_zero = true;
                for (int channel = 0; channel < channels; ++channel) {
                  if (is_float) {
                    uint32_t word;
                    memcpy(&word, frame_bytes + 4 * channel, 4);
                    if (int(word >> 23 & 255) - 127 > 0) return false;
                    float value = std::bit_cast<float>(word);
                    if (std::fabs(value) > kFloatMax) return false;
                    values_now[channel] = value;
                  } else {
                    int16_t sample;
                    memcpy(&sample, frame_bytes + 2 * channel, 2);
                    values_now[channel] = float(sample);
                  }
                  if (walk.have_previous &&
                      std::fabs(values_now[channel] - walk.previous[channel]) > limit) {
                    return false;
                  }
                  all_zero &= values_now[channel] == 0;
                }
                if (all_zero) {
                  ++walk.zeros;
                  if (walk.zeros > (is_float ? kFloat32ZeroFrames : kInt16ZeroFrames)) return false;
                  if (!is_float && walk.zeros >= kInt16ZeroRun && walk.level >= kInt16QuietLevel)
                    return false;
                } else {
                  walk.zeros = 0;
                }
                zero = all_zero;
                for (int channel = 0; channel < channels; ++channel) {
                  float magnitude_now = std::fabs(values_now[channel]);
                  if (count_it) {
                    if (walk.have_previous) {
                      step_sum += std::fabs(values_now[channel] - walk.previous[channel]);
                      ++step_count;
                    }
                    if (walk.have_previous2) {
                      step2_sum += std::fabs(values_now[channel] - walk.previous2[channel]);
                      ++step2_count;
                    }
                    magnitude += magnitude_now;
                    positive[channel] += values_now[channel] > 0;
                    negative[channel] += values_now[channel] < 0;
                  }
                  walk.previous2[channel] = walk.previous[channel];
                  walk.level += (magnitude_now - walk.level) * (1.f / 16);
                  walk.previous[channel] = values_now[channel];
                }
                if (count_it) ++values;
                walk.have_previous2 = walk.have_previous;
                walk.have_previous = true;
                return true;
              };
              auto BlockFits = [&](uint64_t at_address) {
                const uint8_t* frame_bytes = data + (at_address - w_lo);
                if (is_float) {
                  uint32_t word[kSampleBlock / 4];
                  memcpy(word, frame_bytes, kSampleBlock);
                  int repeat = 0;
                  for (int i = channels; i < kSampleBlock / 4; ++i)
                    repeat += (word[i] << 1) != 0 && word[i] == word[i - channels];
                  return 2 * repeat <= kSampleBlock / 4;
                }
                constexpr int kCount = kSampleBlock / 2;
                int16_t sample[kCount];
                memcpy(sample, frame_bytes, kSampleBlock);
                int repeat = 0, printable = 0;
                for (int i = channels; i < kCount; ++i)
                  repeat += sample[i] != 0 && sample[i] == sample[i - channels];
                for (int i = 0; i < kSampleBlock; ++i)
                  printable += frame_bytes[i] >= 32 && frame_bytes[i] < 127;
                if (2 * repeat > kCount || printable * 5 >= kSampleBlock * 4 ||
                    2 * CountUtf8Pairs(frame_bytes, kSampleBlock) >= kSampleBlock) {
                  return false;
                }
                for (int lag : {2, 4}) {
                  for (int q = 0; q < lag; ++q) {
                    bool same = true;
                    for (int i = q + lag; i < kCount && same; i += lag)
                      same = sample[i] == sample[q];
                    if (same && (sample[q] != 0 || lag != channels)) return false;
                  }
                }
                return true;
              };
              Walk forward;
              uint64_t run_end = stretch_begin, first_nonzero = stretch_end;
              uint64_t at_address = stretch_begin;
              bool zero;
              for (; at_address + frame <= far_hi; at_address += frame) {
                if (at_address + frame > w_hi) {
                  edge_hit = true;
                  break;
                }
                float limit = at_address >= stretch_end ? probe_class.sample_step_limit : INFINITY;
                if (at_address < stretch_end) forward.zeros = 0;
                if (at_address >= stretch_end && (at_address - stretch_end) % kSampleBlock == 0 &&
                    at_address + kSampleBlock <= far_hi) {
                  if (at_address + kSampleBlock > w_hi) {
                    edge_hit = true;
                    break;
                  }
                  if (!BlockFits(at_address)) break;
                }
                if (!TakeFrame(forward, at_address, limit, true, zero)) break;
                if (!zero) {
                  run_end = at_address + frame;
                  first_nonzero = std::min(first_nonzero, at_address);
                }
              }
              if (run_end <= stretch_begin && !edge_hit) break;
              Walk backward;
              TakeFrame(backward, stretch_begin, INFINITY, false, zero);
              backward.zeros = 0;
              uint64_t run_begin = first_nonzero;
              for (at_address = stretch_begin; at_address >= far_lo + frame && !edge_hit;) {
                if ((stretch_begin - at_address) % kSampleBlock == 0 &&
                    at_address >= far_lo + kSampleBlock) {
                  if (at_address - kSampleBlock < w_lo) {
                    edge_hit = true;
                    break;
                  }
                  if (!BlockFits(at_address - kSampleBlock)) break;
                }
                if (at_address - frame < w_lo) {
                  edge_hit = true;
                  break;
                }
                at_address -= frame;
                if (!TakeFrame(backward, at_address, probe_class.sample_step_limit, true, zero)) {
                  break;
                }
                if (!zero) run_begin = at_address;
              }
              if (edge_hit && (w_lo > far_lo || w_hi < far_hi)) {
                whole_reach = true;
                continue;
              }
              double mean = magnitude / double(std::max<uint64_t>(1, values * uint64_t(channels)));
              double step = step_count ? step_sum / double(step_count) : 0;
              if (step2_count) step = std::min(step, step2_sum / double(step2_count));
              float step_ratio = mean > 0 ? float(step / mean) : 0;
              float sign = 1;
              bool sounding = false;
              for (int channel = 0; channel < channels; ++channel) {
                uint64_t nonzero = positive[channel] + negative[channel];
                if (nonzero == 0) continue;
                sounding = true;
                sign = std::min(
                    sign, float(std::min(positive[channel], negative[channel])) / float(nonzero));
              }
              if (!sounding) sign = 0;
              begin = run_begin;
              end = run_end;
              accepted = run_end > run_begin && sign >= kRunMinSign &&
                         step_ratio <= (is_float ? kFloat32RunStep : kInt16RunStep) &&
                         (is_float || end - begin >= kInt16MinRunBytes);
              break;
            }
            if (accepted) {
              structured.push_back(
                  {.key = {.kind = FindKind::Samples, .addresses = {begin, end}, .samples = format},
                   .region = group.region});
            }
          }
        }
      }

      {  // Number series
        auto OverlapsGroup = [&](const Piece& find) {
          return OverlapSize(find.key.addresses, {group.begin, group.end}) > 0;
        };
        const ProbeClass& probe_class = GroupProbe(0).probe_class;
        if (group.kind == ProbeKind::Series && probe_class.sample_kind &&
            !std::ranges::any_of(structured, OverlapsGroup)) {
          const SamplesFormat::Kind kind = *probe_class.sample_kind;
          if (int cached = FindCachedAdapter({.kind = FindKind::Samples,
                                              .addresses = {group.begin, group.end},
                                              .samples = {.kind = kind}});
              cached >= 0) {
            ClaimCachedAdapter(cached, group.region);
          } else {
            const int size = (int)SampleSize(kind);
            uint64_t middle = (group.begin + group.end) / 2 / 8 * 8;
            int channels = 1;
            uint8_t middle_bytes[kProbeSize];
            if (middle + kProbeSize <= group.end && Fetch(middle, kProbeSize, middle_bytes)) {
              auto ValueAt = [&](int k) -> double {
                const uint8_t* sample_bytes = middle_bytes + k * size;
                using enum SamplesFormat::Kind;
                switch (kind) {
                  case Int16: {
                    int16_t value;
                    memcpy(&value, sample_bytes, 2);
                    return value;
                  }
                  case Int32: {
                    int32_t value;
                    memcpy(&value, sample_bytes, 4);
                    return value;
                  }
                  case Int64: {
                    int64_t value;
                    memcpy(&value, sample_bytes, 8);
                    return (double)value;
                  }
                  case Float32: {
                    float value;
                    memcpy(&value, sample_bytes, 4);
                    return std::isfinite(value) ? value : 0;
                  }
                  case Float64: {
                    double value;
                    memcpy(&value, sample_bytes, 8);
                    return std::isfinite(value) ? value : 0;
                  }
                }
                return 0;
              };
              int count = (int)kProbeSize / size;
              double one = 0, two = 0;
              for (int k = 0; k + 2 < count; ++k) {
                one += std::fabs(ValueAt(k + 1) - ValueAt(k));
                two += std::fabs(ValueAt(k + 2) - ValueAt(k));
              }
              if (one > 2 * two) channels = 2;
            }
            uint64_t frame = uint64_t(size) * channels;
            uint64_t begin = (group.begin + frame - 1) / frame * frame;
            uint64_t end = begin + (group.end > begin ? (group.end - begin) / frame * frame : 0);
            if (end > begin) {
              structured.push_back(
                  {.key = {.kind = FindKind::Samples,
                           .addresses = {begin, end},
                           .samples = {.kind = kind, .channels = (uint8_t)channels}},
                   .region = group.region});
            }
          }
        }
      }

      {  // Tables
        if ((group.kind == ProbeKind::Table ||
             (group.kind == ProbeKind::Picture && !picture_found)) &&
            group.end - group.begin >= kMinTableBytes &&
            !InsideFind(group, [](FindKind k) { return k != FindKind::Text; })) {
          if (int cached = FindCachedAdapter(
                  {.kind = FindKind::Table, .addresses = {group.begin, group.end}});
              cached >= 0) {
            ClaimCachedAdapter(cached, group.region);
          } else {
            uint16_t named = 0;
            {  // Named record size
              uint16_t lags[64];
              int lag_counts[64];
              int distinct_lags = 0;
              for (uint32_t k = 0; k < group.probe_count; ++k) {
                const Probe& probe = GroupProbe(k);
                if (probe.probe_class.kind != group.kind) continue;
                uint16_t best_lag = probe.probe_class.best_lag;
                if (best_lag == 0) {
                  uint8_t probe_bytes[kProbeSize];
                  if (!Fetch(probe.address, probe.size, probe_bytes)) continue;
                  int histogram[256] = {};
                  for (uint32_t i = 0; i < probe.size; ++i) ++histogram[probe_bytes[i]];
                  int64_t square = 0;
                  for (int count : histogram) square += count * count;
                  float chance_eq = (float)((double)square / ((double)probe.size * probe.size));
                  RepeatLags(probe_bytes, (int)probe.size, chance_eq, best_lag);
                }
                int j = 0;
                while (j < distinct_lags && lags[j] != best_lag) ++j;
                if (j == distinct_lags) {
                  if (distinct_lags == 64) continue;
                  lags[distinct_lags] = best_lag;
                  lag_counts[distinct_lags++] = 0;
                }
                ++lag_counts[j];
              }
              int named_count = 0;
              for (int j = 0; j < distinct_lags; ++j) {
                if (lag_counts[j] > named_count ||
                    (lag_counts[j] == named_count && lags[j] < named)) {
                  named = lags[j], named_count = lag_counts[j];
                }
              }
            }
            uint32_t period = 0;
            uint64_t begin = group.begin, end = group.end;
            {  // Record size
              if (named >= 2 && named <= kMaxRecord &&
                  end - begin >= uint64_t(kMinRecords) * named) {
                uint64_t length = end - begin;
                uint32_t reach =
                    uint32_t(std::min<uint64_t>(kMaxRecord + kBackgroundSpan, length / 2));
                bool usable =
                    reach >= std::max<uint32_t>(named, kBackgroundLags) + kBackgroundSpan &&
                    length >= uint64_t(reach) + 128;
                uint32_t compared =
                    usable ? uint32_t(std::min<uint64_t>(kPeriodWindow, (length - reach) & ~63ull))
                           : 0;
                uint64_t need = uint64_t(compared) + reach;
                int windows =
                    usable ? int(std::clamp<uint64_t>(length / need, 1, kPeriodWindows)) : 0;
                const uint8_t* windows_at[kPeriodWindows];
                for (int w = 0; w < windows && usable; ++w) {
                  uint64_t window =
                      begin + (length - need) * uint64_t(2 * w + 1) / uint64_t(2 * windows);
                  uint8_t* out = Scratch() + w * need;
                  usable = Fetch(window, need, out);
                  windows_at[w] = out;
                }
                auto CountEqual = [&](int w, uint32_t lag) {
                  const uint8_t* window_bytes = windows_at[w];
                  uint32_t i = 0;
                  ByteVector equal = 0;
                  for (; i + 16 <= compared; i += 16) {
                    ByteVector x, y;
                    memcpy(&x, window_bytes + i, 16);
                    memcpy(&y, window_bytes + i + lag, 16);
                    equal -= (x == y);
                  }
                  uint64_t count = __builtin_reduce_add(__builtin_convertvector(equal, SumVector));
                  for (; i < compared; ++i) count += window_bytes[i] == window_bytes[i + lag];
                  return count;
                };
                auto MatchRate = [&](uint32_t lag) {
                  uint64_t count = 0;
                  for (int w = 0; w < windows; ++w) count += CountEqual(w, lag);
                  return float(count) / float(uint64_t(windows) * compared);
                };
                if (usable) {
                  float named_rate = MatchRate(named);
                  usable = named_rate - std::max(MatchRate(named - 1), MatchRate(named + 1)) >=
                           kPeriodAbove;
                }
                float low[kBackgroundLags];
                if (usable) {
                  for (uint32_t lag = 1; lag <= kBackgroundLags; ++lag) {
                    low[lag - 1] = MatchRate(lag);
                  }
                  usable = low[0] < kPeriodFlat;
                }
                if (usable) {
                  auto RateAt = [&](uint32_t lag) {
                    return lag <= kBackgroundLags ? low[lag - 1] : MatchRate(lag);
                  };
                  auto ExactAbove = [&](uint32_t candidate, float divisor) -> float {
                    if (candidate < 2 || candidate + kBackgroundSpan > reach) return 0;
                    float rates[kBackgroundLags + 2 * kBackgroundSpan + 2];
                    int count = 0;
                    for (uint32_t lag = 1; lag <= kBackgroundLags; ++lag) {
                      if (lag != candidate) rates[count++] = low[lag - 1];
                    }
                    for (uint32_t lag = candidate > kBackgroundSpan ? candidate - kBackgroundSpan
                                                                    : 1;
                         lag <= candidate + kBackgroundSpan; ++lag) {
                      if (lag != candidate && lag > kBackgroundLags)
                        rates[count++] = MatchRate(lag);
                    }
                    std::nth_element(rates, rates + count / 2, rates + count);
                    float background = rates[count / 2];
                    float rate = RateAt(candidate), above = rate - background;
                    if (above < kPeriodMargin *
                                    std::max(kPeriodAbove, kPeriodAboveShare * (1 - background))) {
                      return 0;
                    }
                    for (uint32_t d = 1; d * 2 <= candidate; ++d) {
                      if (candidate % d == 0 && RateAt(d) >= rate - above / divisor) return 0;
                    }
                    return above;
                  };
                  uint32_t longer = 0;
                  for (uint32_t d = 2; d <= named && !period; ++d) {
                    if (named % d ||
                        RateAt(d) - std::max(RateAt(d - 1), RateAt(d + 1)) < kPeriodAbove) {
                      continue;
                    }
                    float above = ExactAbove(d, kPeriodDivisor);
                    if (above <= 0) continue;
                    float rate = RateAt(d);
                    uint32_t parts = d <= kWord ? kMaxParts : kMaxMultiple;
                    longer = 0;
                    for (uint32_t multiple = 2 * d;
                         multiple + kBackgroundSpan <= reach && multiple <= parts * d && !longer;
                         multiple += d) {
                      if (MatchRate(multiple) > rate + above / kPeriodMultiple) longer = multiple;
                    }
                    if (!longer) period = d;
                  }
                  if (!period && longer && ExactAbove(longer, kPeriodPart) > 0) period = longer;
                  if (period) {
                    int missing = 0;
                    for (int w = 0; w < windows; ++w) {
                      float flat = kPeriodFlat * float(compared);
                      float beside =
                          float(std::max(CountEqual(w, period - 1), CountEqual(w, period + 1)));
                      bool shows =
                          float(CountEqual(w, period)) - beside >= kPeriodAbove * float(compared) ||
                          beside >= flat;
                      missing += !shows;
                    }
                    if (missing * 8 > windows) period = 0;
                  }
                }
              }
            }
            {  // Ends of the table
              if (period) {
                uint32_t align = std::min<uint32_t>(8, period & (~period + 1));
                auto FindTableEdge = [&](bool start, uint64_t& edge) {
                  Size neighbour =
                      start ? group.first_probe - 1 : group.first_probe + group.probe_count;
                  if (start ? group.first_probe == 0 : neighbour >= probes.size()) return;
                  const Probe& other = probes[neighbour];
                  if (other.region != group.region) return;
                  if (other.probe_class.kind == ProbeKind::Empty) return;
                  const Probe& own = start ? GroupProbe(0) : GroupProbe(group.probe_count - 1);
                  uint64_t from = start ? other.address : own.address;
                  uint64_t to = start ? ProbeEnd(own) : ProbeEnd(other);
                  if (to <= from || to - from > kEdgeSearch) return;
                  if (start ? to + period > region_end : from < region_begin + period) return;
                  int window_size = (int)(to - from);
                  uint8_t* window_bytes = Scratch();
                  if (!Fetch(start ? from : from - period, window_size + period, window_bytes)) {
                    return;
                  }
                  uint8_t* equal_flags = window_bytes + kSecondScratch;
                  uint64_t total = 0;
                  for (int i = 0; i < window_size; ++i) {
                    equal_flags[i] = window_bytes[i] == window_bytes[i + period];
                    total += equal_flags[i];
                  }
                  int64_t best = 0, prefix = 0;
                  int split = 0;
                  for (int i = 0; i < window_size; ++i) {
                    prefix += int64_t(equal_flags[i]) * window_size - int64_t(total);
                    int64_t score = start ? -prefix : prefix;
                    if (score > best) best = score, split = i + 1;
                  }
                  edge = from + uint64_t(split);
                };
                FindTableEdge(true, begin);
                FindTableEdge(false, end);
                begin = std::max(begin / align * align, region_begin);
                uint64_t count = end > begin ? (end - begin + period / 2) / period : 0;
                while (count > 0 && begin + count * period > region_end) --count;
                if (count >= kMinTableRecords) {
                  structured.push_back({.key = {.kind = FindKind::Table,
                                                .addresses = {begin, begin + count * period},
                                                .period = period},
                                        .region = group.region});
                }
              }
            }
          }
        }
      }

      {  // Text
        if (group.kind == ProbeKind::Text && !InsideFind(group, [](FindKind) { return true; })) {
          const TextFormat::Encoding encoding = GroupProbe(0).probe_class.encoding;
          const AdapterKey key = {.kind = FindKind::Text,
                                  .addresses = {group.begin, group.end},
                                  .text_encoding = encoding};
          if (int cached = FindCachedAdapter(key); cached >= 0) {
            ClaimCachedAdapter(cached, group.region);
          } else {
            const bool wide = encoding == TextFormat::Encoding::UTF16LE ||
                              encoding == TextFormat::Encoding::UTF16BE;
            const Size unit_size = wide ? 2 : 1;
            auto IsTextAt = [&](const uint8_t* unit_bytes) {
              if (!wide) return (kByteClass[unit_bytes[0]] & 1) || unit_bytes[0] >= 0x80;
              uint32_t unit = encoding == TextFormat::Encoding::UTF16LE
                                  ? unit_bytes[0] | unit_bytes[1] << 8
                                  : unit_bytes[0] << 8 | unit_bytes[1];
              return IsU16Text(unit) || (unit & 0xf800) == 0xd800;
            };
            auto FindTextEdge = [&](bool start, uint64_t& edge) {
              Size neighbour =
                  start ? group.first_probe - 1 : group.first_probe + group.probe_count;
              if (start ? group.first_probe == 0 : neighbour >= probes.size()) return;
              const Probe& other = probes[neighbour];
              if (other.region != group.region || other.probe_class.kind == ProbeKind::Empty ||
                  other.probe_class.kind == ProbeKind::Text)
                return;
              const Probe& own = start ? GroupProbe(0) : GroupProbe(group.probe_count - 1);
              uint64_t from = start ? other.address : ProbeEnd(own);
              uint64_t to = start ? own.address : ProbeEnd(other);
              from = (from + unit_size - 1) / unit_size * unit_size;
              if (to <= from || to - from > kEdgeSearch) return;
              Size window_size = (to - from) / unit_size * unit_size;
              uint8_t* window_bytes = Scratch();
              if (!Fetch(from, window_size, window_bytes)) return;
              Size i = 0;
              if (start) {
                i = window_size;
                while (i >= unit_size && IsTextAt(window_bytes + i - unit_size)) i -= unit_size;
              } else {
                while (i + unit_size <= window_size && IsTextAt(window_bytes + i)) i += unit_size;
              }
              edge = from + i;
            };
            AddressRange addresses = key.addresses;
            FindTextEdge(true, addresses.begin);
            FindTextEdge(false, addresses.end);
            if (addresses.end > addresses.begin) {
              structured.push_back({.key = {.kind = FindKind::Text,
                                            .addresses = addresses,
                                            .text_encoding = encoding},
                                    .region = group.region});
            }
          }
        }
      }
      if (structured.size() == structured_before && group_bytes > 0 && group_key != 0) {
        AddressRange analysed = AnalysedRange(group);
        bool overlapped = std::ranges::any_of(structured, [&](const Piece& find) {
          return OverlapSize(find.key.addresses, analysed) > 0;
        });
        if (!overlapped) {
          Size victim = empty_base + ((group_key >> 16) & 3);
          for (Size slot = empty_base; slot < empty_base + 4; ++slot) {
            if (s.empty_groups[slot] == 0 || s.empty_groups[slot] == group_key) {
              victim = slot;
              break;
            }
          }
          s.empty_groups[victim] = group_key;
        }
      }
    }
  }

  {  // Resolve the overlaps of the finds
    auto ByAddress = [](const Piece& a, const Piece& b) {
      return a.key.addresses.begin < b.key.addresses.begin;
    };
    std::sort(structured.begin(), structured.end(), ByAddress);
    {  // Join sample runs that touch
      Size out = 0;
      for (Size i = 0; i < structured.size(); ++i) {
        Piece& find = structured[i];
        if (out > 0) {
          Piece& last = structured[out - 1];
          if (last.key.kind == FindKind::Samples && find.key.kind == FindKind::Samples &&
              last.key.samples == find.key.samples &&
              find.key.addresses.begin <= last.key.addresses.end) {
            Unclaim(last);
            Unclaim(find);
            last.key.addresses.end = std::max(last.key.addresses.end, find.key.addresses.end);
            continue;
          }
        }
        structured[out++] = find;
      }
      structured.resize(out);
    }
    auto Rank = [](const Piece& find) {
      using enum FindKind;
      switch (find.key.kind) {
        case Picture:
          return 3;
        case Samples:
          return 2;
        case Table:
          return 1;
        case Text:
        case Bytes:
          return 0;
      }
      return 0;
    };
    std::stable_sort(structured.begin(), structured.end(), [&](const Piece& a, const Piece& b) {
      if (Rank(a) != Rank(b)) return Rank(a) > Rank(b);
      uint64_t size_a = a.key.addresses.end - a.key.addresses.begin;
      uint64_t size_b = b.key.addresses.end - b.key.addresses.begin;
      if (size_a != size_b) return size_a > size_b;
      return a.key.addresses.begin < b.key.addresses.begin;
    });
    Size accepted = 0;
    for (Size i = 0; i < structured.size(); ++i) {
      Piece find = structured[i];
      AddressRange& range = find.key.addresses;
      bool dropped = false;
      for (Size j = 0; j < accepted && !dropped; ++j) {
        const AddressRange other = structured[j].key.addresses;
        if (range.begin >= other.end || other.begin >= range.end) continue;
        if (find.key.kind != FindKind::Text) {
          dropped = true;
          continue;
        }
        if (other.begin <= range.begin) {
          range.begin = other.end;
        } else if (other.end >= range.end) {
          range.end = other.begin;
        } else if (other.begin - range.begin >= range.end - other.end) {
          range.end = other.begin;
        } else {
          range.begin = other.end;
        }
        dropped = range.end <= range.begin || range.end - range.begin < kMinProbe;
      }
      if (dropped) {
        Unclaim(find);
        continue;
      }
      if (find.cached_index >= 0) {
        const AddressRange cached = snapshot[find.cached_index].key.addresses;
        if (2 * OverlapSize(range, cached) < cached.end - cached.begin) Unclaim(find);
      }
      structured[accepted++] = find;
    }
    structured.resize(accepted);
    std::sort(structured.begin(), structured.end(), ByAddress);
  }

  Vec<Piece> pieces;
  {  // Make pieces in address order
    auto HintKindOf = [](ProbeKind kind) {
      if (kind == ProbeKind::Code) return BufferHint::Kind::Code;
      if (kind == ProbeKind::Compressed) return BufferHint::Kind::Compressed;
      if (kind == ProbeKind::Pointers) return BufferHint::Kind::Pointers;
      return BufferHint::Kind::Data;
    };
    auto PushBytes = [&](const Group& group, uint64_t begin, uint64_t end) {
      const BufferHint::Kind hint_kind = HintKindOf(group.kind);
      if (!pieces.empty()) {
        Piece& last = pieces.back();
        if (last.key.kind == FindKind::Bytes && last.key.hint_kind == hint_kind &&
            last.region == group.region && last.key.addresses.end == begin) {
          last.key.addresses.end = end;
          return;
        }
      }
      pieces.push_back(
          {.key = {.kind = FindKind::Bytes, .addresses = {begin, end}, .hint_kind = hint_kind},
           .region = group.region});
    };
    Size next_find = 0;
    for (const Group& group : groups) {
      if (group.kind == ProbeKind::Empty || group.kind == ProbeKind::Absent) continue;
      uint64_t at = group.begin;
      bool after_find = false;
      while (at < group.end) {
        while (next_find < structured.size() && structured[next_find].key.addresses.end <= at) {
          pieces.push_back(structured[next_find++]);
        }
        if (next_find < structured.size() && structured[next_find].key.addresses.begin <= at) {
          at = structured[next_find].key.addresses.end;
          after_find = true;
          continue;
        }
        uint64_t stop = group.end;
        const bool before_find =
            next_find < structured.size() && structured[next_find].key.addresses.begin < stop;
        if (before_find) stop = structured[next_find].key.addresses.begin;
        if (stop - at >= kMinProbe || !(after_find || before_find)) PushBytes(group, at, stop);
        at = stop;
      }
    }
    while (next_find < structured.size()) pieces.push_back(structured[next_find++]);
    std::stable_sort(pieces.begin(), pieces.end(), [](const Piece& a, const Piece& b) {
      return a.key.addresses.begin < b.key.addresses.begin;
    });
  }
  if (Size count = pieces.size(); count > kMaxResults) {
    auto Rank = [](const Piece& piece) -> uint8_t {
      using enum FindKind;
      switch (piece.key.kind) {
        case Bytes:
          return 0;
        case Text:
          return 1;
        case Table:
        case Samples:
          return 2;
        case Picture:
          return 3;
      }
      return 0;
    };
    Vec<uint32_t> next(count);
    Vec<uint32_t> previous(count);
    Vec<uint32_t> stamps(count);
    Vec<Join> joins;
    for (uint32_t i = 0; i < count; ++i) {
      next[i] = i + 1;
      previous[i] = i == 0 ? UINT32_MAX : i - 1;
    }
    auto JoinsLater = [](const Join& a, const Join& b) {
      if (a.rank != b.rank) return a.rank > b.rank;
      if (a.size != b.size) return a.size > b.size;
      return a.begin > b.begin;
    };
    auto PushJoin = [&](uint32_t left) {
      uint32_t right = next[left];
      if (right >= count) return;
      joins.push_back({.rank = std::max(Rank(pieces[left]), Rank(pieces[right])),
                       .size = pieces[right].key.addresses.end - pieces[left].key.addresses.begin,
                       .begin = pieces[left].key.addresses.begin,
                       .left = left,
                       .left_stamp = stamps[left],
                       .right_stamp = stamps[right]});
      std::push_heap(joins.begin(), joins.end(), JoinsLater);
    };
    for (uint32_t i = 0; i + 1 < count; ++i) PushJoin(i);
    Size alive = count;
    while (alive > kMaxResults && !joins.empty()) {
      std::pop_heap(joins.begin(), joins.end(), JoinsLater);
      Join join = joins.back();
      joins.pop_back();
      uint32_t left = join.left, right = next[left];
      if (stamps[left] != join.left_stamp || right >= count || stamps[right] != join.right_stamp) {
        continue;
      }
      Piece& a = pieces[left];
      Piece& b = pieces[right];
      Unclaim(a);
      Unclaim(b);
      uint64_t size_a = a.key.addresses.end - a.key.addresses.begin,
               size_b = b.key.addresses.end - b.key.addresses.begin;
      const Piece& larger = size_a >= size_b ? a : b;
      BufferHint::Kind hint_kind =
          larger.key.kind == FindKind::Bytes ? larger.key.hint_kind : BufferHint::Kind::Data;
      a = {.key = {.kind = FindKind::Bytes,
                   .addresses = {a.key.addresses.begin, b.key.addresses.end},
                   .hint_kind = hint_kind},
           .region = a.region};
      stamps[left] += 1;
      stamps[right] = UINT32_MAX;
      next[left] = next[right];
      if (next[right] < count) previous[next[right]] = left;
      --alive;
      if (previous[left] != UINT32_MAX) PushJoin(previous[left]);
      PushJoin(left);
    }
    Size out = 0;
    for (uint32_t i = 0; i < count; i = next[i]) pieces[out++] = pieces[i];
    pieces.resize(out);
  }

  Vec<std::pair<AdapterKey, Ptr<Object>>> new_entries;
  {  // Match the new pieces with the snapshot and make adapters for the others
    for (const Piece& piece : pieces) {
      if (piece.cached_index >= 0) continue;
      if (int index = FindCachedAdapter(piece.key); index >= 0) {
        snapshot[index].claimed = true;
        continue;
      }
      const AdapterKey& key = piece.key;
      Ptr<Object> adapter;
      using enum FindKind;
      switch (key.kind) {
        case Bytes:
          adapter = MAKE_PTR(BufferSlice, target, key.addresses,
                             BufferHint{.kind = key.hint_kind, .period = 0});
          break;
        case Table:
          adapter = MAKE_PTR(BufferSlice, target, key.addresses,
                             BufferHint{.kind = BufferHint::Kind::Data, .period = key.period});
          break;
        case Text: {
          auto slice = MAKE_PTR(BufferSlice, target, key.addresses);
          auto text = MAKE_PTR(TextAdapter, slice->buffer.Bind(),
                               TextFormat{.encoding = key.text_encoding});
          text->contents->Insert(slice);
          adapter = std::move(text);
          break;
        }
        case Picture: {
          auto slice = MAKE_PTR(BufferSlice, target, key.addresses);
          auto picture = MAKE_PTR(PictureAdapter, slice->buffer.Bind(), key.picture);
          picture->contents->Insert(slice);
          adapter = std::move(picture);
          break;
        }
        case Samples: {
          auto slice = MAKE_PTR(BufferSlice, target, key.addresses);
          auto samples = MAKE_PTR(SamplesAdapter, slice->buffer.Bind(), key.samples);
          samples->contents->Insert(slice);
          adapter = std::move(samples);
          break;
        }
      }
      new_entries.push_back({key, std::move(adapter)});
    }
  }

  {  // Commit the claimed entries and new_entries to adapter_cache
    auto lock = std::lock_guard(s.results_mutex);
    Vec<CachedAdapter>& cache = s.adapter_cache;
    if (target_changed) {
      for (const CachedAdapter& entry : cache) active_set_changed |= entry.active;
      dropped.swap(cache);
      s.scanned_extract_generation = s.extract_generation;
    } else {
      Vec<bool> claimed(cache.size(), false);
      for (const CachedAdapterSnapshot& entry : snapshot) {
        if (!entry.claimed) continue;
        auto it = std::ranges::find_if(
            cache, [&](const CachedAdapter& cached) { return cached.adapter.Get() == entry.id; });
        if (it == cache.end()) continue;
        claimed[it - cache.begin()] = true;
        active_set_changed |= !it->active;
        it->active = true;
        it->last_seen = started_at;
      }
      DeactivateUnclaimedAndDropExpired(claimed);
      s.scanned_extract_generation = start_extract_generation;
    }
    for (auto& [key, adapter] : new_entries) {
      cache.push_back({.key = key,
                       .adapter = Owned<Object>(*obj, std::move(adapter)),
                       .last_seen = started_at,
                       .active = true});
      active_set_changed = true;
    }
    std::ranges::sort(cache, {},
                      [](const CachedAdapter& entry) { return entry.key.addresses.begin; });
    if (active_set_changed) old_results = PublishActiveAdapters(s);
    s.last_target = target_link;
    s.last_monitor = current_monitor;
    s.last_scan_at = started_at;
    s.has_last_scan = true;
  }
}

}  // namespace automat::library
