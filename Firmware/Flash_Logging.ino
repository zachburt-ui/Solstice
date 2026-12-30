/*
 * Bounded removable-card event, trend, and daily-history logging for the Waveshare
 * ESP32-S3-POE-ETH-8DI-8RO.
 *
 * The UI remains compiled into firmware; microSD is the primary durable store
 * and LittleFS is a bounded fallback. One-minute trend cadence, strict per-file
 * caps, and one previous generation bound storage use. Logging failure never blocks
 * BLE, Wi-Fi, control, or the in-memory event ring.
 */

#include <freertos/ringbuf.h> // Queue complete event payloads independently of the SD writer.
#include <esp_random.h> // Distinguish retained-event cursors from a previous boot.
#include <cJSON.h>
#include <atomic>
#include <stdlib.h>
#include <utility>
#include <new>
#include <memory>
#include <ff.h> // Use the installed FatFs formatter with the board's verified volume map.
#include <diskio.h> // Validate the registered physical SDMMC drive before destructive formatting.
#include <esp_heap_caps.h> // Allocate the FatFs work sector from DMA-capable internal memory.
#include <miniz.h> // Use the installed ESP32-S3 ROM encoder for independently compressed History frames.
#include <freertos/idf_additions.h> // Create and delete the temporary settings worker with an explicitly internal stack.
#include <mbedtls/platform_util.h> // Erase private settings buffers before releasing PSRAM.
#include <mbedtls/sha256.h> // Compare complete settings snapshots without exposing their contents.
#include <esp_memory_utils.h> // Verify the embedded reader's DMA capability before fallback.
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <dirent.h> // Inspect the mounted card directory with explicit end-of-directory errors.
#include <nvs.h> // Target only the explicitly requested legacy checkpoint key.
#include <esp_partition.h> // Report installed storage boundaries without changing them.
#include <sdkconfig.h> // Use the installed ESP32 allocator threshold when preparing the registry.
#include <type_traits> // Verify that a registry allocation can be wiped safely.

// Arduino's sketch preprocessor emits function prototypes before later type
// definitions. Forward-declare the History index types so those prototypes
// remain valid in the generated translation unit.
struct TrendHistoryPath;
struct TrendHistoryIndexEntry;
struct TrendArchiveRange;
enum class TrendHistoryIndexStatus : uint8_t;

/* Both the current and one previous generation coexist. Their combined hard
 * caps are 152 KiB, leaving filesystem metadata/reserve inside 192 KiB. */
static constexpr size_t EVENT_FILE_LIMIT = 16 * 1024;
static constexpr size_t TREND_FILE_LIMIT = 56 * 1024;
static constexpr size_t DAILY_FILE_LIMIT = 4 * 1024;
static constexpr size_t SD_EVENT_SEGMENT_LIMIT = 4 * 1024 * 1024; // Keep card event segments large enough for long retention.
static constexpr size_t SD_TREND_SEGMENT_LIMIT = 16 * 1024 * 1024; // Keep high-resolution card segments bounded without tiny LittleFS rotation.
static constexpr size_t SD_DAILY_SEGMENT_LIMIT = 1024 * 1024; // Retain compact daily summaries in efficient card segments.
static constexpr uint16_t TREND_IDENTITY_FRAME_MAGIC = 0x4849U; // Identify the little-endian identity-grouped History frame.
static constexpr uint16_t TREND_IDENTITY_FRAME_VERSION = 1U; // Reject future or incompatible frame layouts.
static constexpr size_t TREND_IDENTITY_FRAME_HEADER_BYTES = 24U; // Reserve two 16-bit identity fields and five 32-bit fields in the envelope.
static constexpr size_t TREND_IDENTITY_MAX_DEVICE_BYTES = 32U; // Match the configured device identity bound without truncation.
static constexpr size_t TREND_IDENTITY_MAX_METRIC_BYTES = 48U; // Match the configured metric identity bound without truncation.
static constexpr size_t TREND_IDENTITY_MAX_RAW_BYTES = 4U * 1024U; // Match Amber's per-identity raw frame bound.
static constexpr size_t TREND_IDENTITY_MAX_COMPRESSED_BYTES = 6U * 1024U; // Match Amber's bounded zlib expansion allowance.
static constexpr size_t TREND_IDENTITY_MAX_BATCH_BYTES = 64U * 1024U; // Cap one binary HTTP batch before the next cooperative request.
static constexpr uint16_t TREND_IDENTITY_DIRECTORY_MAGIC = 0x4449U; // Identify the serialized identity directory.
static constexpr uint16_t TREND_IDENTITY_DIRECTORY_VERSION = 2U; // Reject unknown directory layouts.
static constexpr size_t TREND_IDENTITY_DIRECTORY_HEADER_BYTES = 16U; // Reserve magic, version, count, payload length and checksum fields.
static constexpr size_t TREND_IDENTITY_DIRECTORY_MAX_BYTES = 512U * 1024U; // Bound directory memory by the available PSRAM budget while covering partial-frame overhead.

struct TrendIdentityFrameView { // Borrow one validated frame without copying its identity or zlib payload.
  const uint8_t *device = nullptr; // Point at the exact encoded device bytes.
  const uint8_t *metric = nullptr; // Point at the exact encoded metric bytes.
  const uint8_t *compressed = nullptr; // Point at the independently framed zlib bytes.
  uint16_t deviceBytes = 0; // Retain the checked device length.
  uint16_t metricBytes = 0; // Retain the checked metric length.
  uint32_t rawBytes = 0; // Retain the checked decompressed length.
  uint32_t compressedBytes = 0; // Retain the checked zlib length.
  uint32_t rawChecksum = 0; // Retain the producer's exact raw-byte checksum.
  uint32_t compressedChecksum = 0; // Retain the producer's exact compressed-byte checksum.
  size_t frameBytes = 0; // Retain the complete envelope size for bounded copying.
};

struct TrendIdentityRequest { // Describe one exact device/metric pair permitted in a batch.
  const char *device = nullptr; // Borrow the caller's device identity bytes without normalization.
  size_t deviceBytes = 0; // Retain the exact device byte length.
  const char *metric = nullptr; // Borrow the caller's metric identity bytes without normalization.
  size_t metricBytes = 0; // Retain the exact metric byte length.
};

static bool trendIdentityUtf8(const uint8_t *bytes, size_t length, size_t maximum) { // Validate UTF-8 while preserving every accepted byte exactly.
  if (!bytes || !length || length > maximum || memchr(bytes, 0, length)) return false; // Reject absent, empty, oversized or NUL-containing identities.
  for (size_t index = 0; index < length;) { // Walk each complete Unicode code point without allocating.
    const uint8_t first = bytes[index++]; // Read the leading byte once.
    if (first <= 0x7FU) continue; // Preserve ordinary ASCII identity bytes.
    size_t continuation = 0; // Count the required continuation bytes.
    uint8_t minimum = 0x80U, maximumByte = 0xBFU; // Bound continuation bytes by default.
    if (first >= 0xC2U && first <= 0xDFU) continuation = 1; // Accept only non-overlong two-byte sequences.
    else if (first == 0xE0U) { continuation = 2; minimum = 0xA0U; } // Reject overlong three-byte sequences.
    else if (first >= 0xE1U && first <= 0xECU) continuation = 2; // Accept ordinary three-byte sequences.
    else if (first == 0xEDU) { continuation = 2; maximumByte = 0x9FU; } // Reject UTF-16 surrogate code points.
    else if (first >= 0xEEU && first <= 0xEFU) continuation = 2; // Accept the remaining three-byte range.
    else if (first == 0xF0U) { continuation = 3; minimum = 0x90U; } // Reject overlong four-byte sequences.
    else if (first >= 0xF1U && first <= 0xF3U) continuation = 3; // Accept ordinary four-byte sequences.
    else if (first == 0xF4U) { continuation = 3; maximumByte = 0x8FU; } // Keep code points within Unicode's upper bound.
    else return false; // Reject continuation bytes and unsupported leading bytes.
    if (index + continuation > length || bytes[index] < minimum || bytes[index] > maximumByte) return false; // Validate the first continuation and remaining length.
    for (size_t offset = 0; offset < continuation; ++offset) if (bytes[index + offset] < 0x80U || bytes[index + offset] > 0xBFU) return false; // Require every remaining continuation byte.
    index += continuation; // Advance only after the complete code point passes validation.
  }
  return true; // Preserve the original identity bytes as a valid UTF-8 key.
}

static uint32_t trendIdentityChecksum(const uint8_t *bytes, size_t length) { // Compute the bounded FNV checksum used by frame producers and clients.
  uint32_t checksum = 2166136261UL; // Start with the established FNV-1a seed.
  for (size_t index = 0; index < length; ++index) { checksum ^= bytes[index]; checksum *= 16777619UL; } // Hash every raw byte in source order.
  return checksum; // Return only the complete bounded checksum.
}

static void writeTrendIdentityLe16(uint8_t *destination, uint16_t value) { // Write a 16-bit envelope field in little-endian order.
  destination[0] = static_cast<uint8_t>(value); destination[1] = static_cast<uint8_t>(value >> 8U); // Emit both bytes without alignment assumptions.
}

static void writeTrendIdentityLe32(uint8_t *destination, uint32_t value) { // Write a 32-bit envelope field in little-endian order.
  for (uint8_t offset = 0; offset < 4U; ++offset) destination[offset] = static_cast<uint8_t>(value >> (offset * 8U)); // Emit each byte explicitly for portable storage.
}

static uint16_t readTrendIdentityLe16(const uint8_t *source) { // Read a 16-bit little-endian envelope field without unaligned access.
  return static_cast<uint16_t>(source[0]) | static_cast<uint16_t>(source[1]) << 8U; // Reconstruct the exact field value.
}

static uint32_t readTrendIdentityLe32(const uint8_t *source) { // Read a 32-bit little-endian envelope field without unaligned access.
  uint32_t value = 0; // Accumulate the checked field bytes in host-independent order.
  for (uint8_t offset = 0; offset < 4U; ++offset) value |= static_cast<uint32_t>(source[offset]) << (offset * 8U); // Reconstruct one byte at a time.
  return value; // Return the complete field value.
}

static bool encodeTrendIdentityFrame(const char *device, size_t deviceBytes, const char *metric, size_t metricBytes, const uint8_t *raw, size_t rawBytes, const uint8_t *compressed, size_t compressedBytes, uint8_t *output, size_t outputCapacity, size_t &written) { // Encode one exact identity and its independently framed zlib payload.
  written = 0; // Publish no output until every field and capacity check succeeds.
  if (!trendIdentityUtf8(reinterpret_cast<const uint8_t *>(device), deviceBytes, TREND_IDENTITY_MAX_DEVICE_BYTES) || !trendIdentityUtf8(reinterpret_cast<const uint8_t *>(metric), metricBytes, TREND_IDENTITY_MAX_METRIC_BYTES) || !raw || !rawBytes || rawBytes > TREND_IDENTITY_MAX_RAW_BYTES || !compressed || compressedBytes < 6U || compressedBytes > TREND_IDENTITY_MAX_COMPRESSED_BYTES || !output) return false; // Reject malformed identities, bounds and absent buffers.
  if ((compressed[0] & 0x0FU) != 8U || ((static_cast<uint16_t>(compressed[0]) << 8U) | compressed[1]) % 31U) return false; // Require a zlib header rather than raw DEFLATE bytes.
  const uint64_t total = TREND_IDENTITY_FRAME_HEADER_BYTES + deviceBytes + metricBytes + compressedBytes; // Compute the complete envelope size without overflow.
  if (total > outputCapacity || total > TREND_IDENTITY_MAX_BATCH_BYTES || deviceBytes > UINT16_MAX || metricBytes > UINT16_MAX) return false; // Refuse truncation or a frame that exceeds the binary delivery bound.
  writeTrendIdentityLe16(output, TREND_IDENTITY_FRAME_MAGIC); // Store the envelope magic.
  writeTrendIdentityLe16(output + 2U, TREND_IDENTITY_FRAME_VERSION); // Store the envelope version.
  writeTrendIdentityLe16(output + 4U, static_cast<uint16_t>(deviceBytes)); // Store the exact device byte length.
  writeTrendIdentityLe16(output + 6U, static_cast<uint16_t>(metricBytes)); // Store the exact metric byte length.
  writeTrendIdentityLe32(output + 8U, static_cast<uint32_t>(rawBytes)); // Store the exact decompressed byte length.
  writeTrendIdentityLe32(output + 12U, static_cast<uint32_t>(compressedBytes)); // Store the exact zlib byte length.
  writeTrendIdentityLe32(output + 16U, trendIdentityChecksum(raw, rawBytes)); // Store the checksum of the exact uncompressed bytes.
  writeTrendIdentityLe32(output + 20U, trendIdentityChecksum(compressed, compressedBytes)); // Store the checksum of the exact compressed bytes.
  memcpy(output + TREND_IDENTITY_FRAME_HEADER_BYTES, device, deviceBytes); // Copy the device identity without transcoding or truncating.
  memcpy(output + TREND_IDENTITY_FRAME_HEADER_BYTES + deviceBytes, metric, metricBytes); // Copy the metric identity immediately after the device bytes.
  memcpy(output + TREND_IDENTITY_FRAME_HEADER_BYTES + deviceBytes + metricBytes, compressed, compressedBytes); // Copy the complete independently framed zlib payload.
  written = static_cast<size_t>(total); // Publish the complete frame only after all bytes are copied.
  return true; // Report a fully encoded frame.
}

static bool parseTrendIdentityFrame(const uint8_t *input, size_t inputBytes, TrendIdentityFrameView &view) { // Parse one complete binary frame and fail closed on every malformed boundary.
  view = TrendIdentityFrameView{}; // Clear borrowed pointers before validation begins.
  if (!input || inputBytes < TREND_IDENTITY_FRAME_HEADER_BYTES || readTrendIdentityLe16(input) != TREND_IDENTITY_FRAME_MAGIC || readTrendIdentityLe16(input + 2U) != TREND_IDENTITY_FRAME_VERSION) return false; // Require the exact current envelope prefix.
  const uint32_t deviceBytes = readTrendIdentityLe16(input + 4U); // Read the encoded device length.
  const uint32_t metricBytes = readTrendIdentityLe16(input + 6U); // Read the encoded metric length.
  const uint32_t rawBytes = readTrendIdentityLe32(input + 8U); // Read the encoded raw length.
  const uint32_t compressedBytes = readTrendIdentityLe32(input + 12U); // Read the encoded zlib length.
  const uint32_t rawChecksum = readTrendIdentityLe32(input + 16U); // Read the encoded raw checksum.
  const uint32_t compressedChecksum = readTrendIdentityLe32(input + 20U); // Read the encoded compressed checksum.
  if (!deviceBytes || deviceBytes > TREND_IDENTITY_MAX_DEVICE_BYTES || !metricBytes || metricBytes > TREND_IDENTITY_MAX_METRIC_BYTES || !rawBytes || rawBytes > TREND_IDENTITY_MAX_RAW_BYTES || compressedBytes < 6U || compressedBytes > TREND_IDENTITY_MAX_COMPRESSED_BYTES) return false; // Reject empty or oversized fields before pointer arithmetic.
  const uint64_t total = TREND_IDENTITY_FRAME_HEADER_BYTES + static_cast<uint64_t>(deviceBytes) + metricBytes + compressedBytes; // Compute the complete frame length with wide arithmetic.
  if (total > inputBytes || total > TREND_IDENTITY_MAX_BATCH_BYTES || !trendIdentityUtf8(input + TREND_IDENTITY_FRAME_HEADER_BYTES, deviceBytes, TREND_IDENTITY_MAX_DEVICE_BYTES) || !trendIdentityUtf8(input + TREND_IDENTITY_FRAME_HEADER_BYTES + deviceBytes, metricBytes, TREND_IDENTITY_MAX_METRIC_BYTES)) return false; // Reject truncated frames and invalid exact identity bytes.
  const uint8_t *compressed = input + TREND_IDENTITY_FRAME_HEADER_BYTES + deviceBytes + metricBytes; // Locate the bounded zlib payload after both identities.
  if ((compressed[0] & 0x0FU) != 8U || ((static_cast<uint16_t>(compressed[0]) << 8U) | compressed[1]) % 31U || trendIdentityChecksum(compressed, compressedBytes) != compressedChecksum) return false; // Require a browser-compatible and checksum-matching zlib payload.
  view.device = input + TREND_IDENTITY_FRAME_HEADER_BYTES; // Borrow the validated device bytes.
  view.metric = view.device + deviceBytes; // Borrow the validated metric bytes.
  view.compressed = compressed; // Borrow the validated zlib bytes.
  view.deviceBytes = static_cast<uint16_t>(deviceBytes); // Publish the checked device length.
  view.metricBytes = static_cast<uint16_t>(metricBytes); // Publish the checked metric length.
  view.rawBytes = rawBytes; // Publish the checked raw length.
  view.compressedBytes = compressedBytes; // Publish the checked compressed length.
  view.rawChecksum = rawChecksum; // Publish the checked raw checksum.
  view.compressedChecksum = compressedChecksum; // Publish the checked compressed checksum.
  view.frameBytes = static_cast<size_t>(total); // Publish the exact frame span for the batch cursor.
  return true; // Report only a complete validated frame.
}

static bool trendIdentityRequestMatches(const TrendIdentityFrameView &frame, const TrendIdentityRequest &request) { // Match device and metric bytes exactly without wildcard or case folding.
  return request.device && request.metric && request.deviceBytes == frame.deviceBytes && request.metricBytes == frame.metricBytes && !memcmp(frame.device, request.device, frame.deviceBytes) && !memcmp(frame.metric, request.metric, frame.metricBytes); // Accept only the requested identity pair.
}

static bool verifyTrendIdentityRawPayload(const TrendIdentityFrameView &frame, const uint8_t *raw, size_t rawBytes) { // Verify the decompressed bytes against the frame's raw length and checksum.
  return raw && rawBytes == frame.rawBytes && trendIdentityChecksum(raw, rawBytes) == frame.rawChecksum; // Accept only the exact decompressed payload promised by the envelope.
}

static bool selectTrendIdentityFramesContinue(const uint8_t *frames, size_t frameBytes, size_t startOffset, const TrendIdentityRequest *requests, size_t requestCount, uint8_t *output, size_t outputCapacity, size_t &written, size_t &matched, size_t &nextOffset) { // Copy exact requested frames and return a complete-frame continuation cursor.
  written = 0; matched = 0; nextOffset = startOffset; // Publish no batch or cursor until the input boundary is validated.
  if (!frames || !frameBytes || startOffset > frameBytes || !requests || !requestCount || requestCount > 16U || !output || !outputCapacity || outputCapacity > TREND_IDENTITY_MAX_BATCH_BYTES) return false; // Reject absent inputs and unbounded selection requests.
  size_t cursor = startOffset;
  while (cursor < frameBytes) { // Validate every concatenated frame before returning any selection.
    TrendIdentityFrameView frame; // Keep each parsed frame borrowed and bounded.
    if (!parseTrendIdentityFrame(frames + cursor, frameBytes - cursor, frame)) return false; // Fail closed on truncation, malformed lengths or invalid zlib headers.
    bool selected = false; // Track whether this exact identity was requested.
    for (size_t index = 0; index < requestCount; ++index) if (trendIdentityRequestMatches(frame, requests[index])) { selected = true; break; } // Select only exact device/metric pairs.
    if (selected) { // Copy the complete original frame without recompression or mutation.
      if (frame.frameBytes > outputCapacity || written > outputCapacity - frame.frameBytes || written + frame.frameBytes > TREND_IDENTITY_MAX_BATCH_BYTES) { if (!written) return false; nextOffset = cursor; return true; } // Return a continuation before a frame that cannot fit rather than truncating or dropping it.
      memcpy(output + written, frames + cursor, frame.frameBytes); written += frame.frameBytes; ++matched; // Append one complete frame and count it once.
    }
    cursor += frame.frameBytes; // Advance only over a complete validated frame.
  }
  nextOffset = cursor; return true; // Publish the end cursor after validating the complete supplied buffer.
}

static bool selectTrendIdentityFrames(const uint8_t *frames, size_t frameBytes, const TrendIdentityRequest *requests, size_t requestCount, uint8_t *output, size_t outputCapacity, size_t &written, size_t &matched) { // Preserve the simple complete-buffer selector for existing isolated callers.
  size_t nextOffset = 0; // Retain the compatibility wrapper's original whole-buffer behavior.
  return selectTrendIdentityFramesContinue(frames, frameBytes, 0, requests, requestCount, output, outputCapacity, written, matched, nextOffset) && matched != 0; // Keep the established empty-selection result while using the bounded parser.
}

struct TrendIdentityDirectory { // Own one caller-budgeted PSRAM directory containing exact identity records.
  uint8_t *storage = nullptr; // Retain the serialized entry payload in external memory.
  size_t capacity = 0; // Retain the caller's allocation budget.
  size_t used = 0; // Retain the complete payload bytes currently occupied.
  uint32_t entries = 0; // Retain the source-order entry count.
};

struct TrendIdentityDirectoryView { // Borrow a validated serialized directory without copying it.
  const uint8_t *payload = nullptr; // Point at the checked entry payload.
  size_t payloadBytes = 0; // Retain the checked payload length.
  uint32_t entries = 0; // Retain the checked entry count.
};

static void releaseTrendIdentityDirectory(TrendIdentityDirectory &directory) { // Release directory ownership without retaining stale identities.
  if (directory.storage) heap_caps_free(directory.storage); // Return only the caller-budgeted PSRAM allocation.
  directory = TrendIdentityDirectory{}; // Clear every cursor and ownership field after release.
}

static bool beginTrendIdentityDirectory(TrendIdentityDirectory &directory, size_t budgetBytes) { // Allocate a bounded PSRAM directory for one source segment.
  releaseTrendIdentityDirectory(directory); // Retire any prior generation before accepting a replacement.
  if (!budgetBytes || budgetBytes > TREND_IDENTITY_DIRECTORY_MAX_BYTES) return false; // Preserve raw fallback for unbounded or empty budgets.
  if (heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) < budgetBytes) return false; // Avoid attempting a directory allocation larger than the current external-memory block.
  directory.storage = static_cast<uint8_t *>(heap_caps_malloc(budgetBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); // Request the caller's exact external-memory budget.
  if (!directory.storage) return false; // Leave the directory empty when PSRAM allocation fails.
  directory.capacity = budgetBytes; // Publish the allocation bound only after success.
  return true; // Report a usable empty directory.
}

static bool appendTrendIdentityDirectoryEntry(TrendIdentityDirectory &directory, uint32_t sequence, uint32_t frameOffset, uint32_t frameBytes, const char *device, size_t deviceBytes, const char *metric, size_t metricBytes, uint32_t earliest, uint32_t latest) { // Append one exact source-order identity record.
  if (!directory.storage || sequence != directory.entries || !frameBytes || !trendIdentityUtf8(reinterpret_cast<const uint8_t *>(device), deviceBytes, TREND_IDENTITY_MAX_DEVICE_BYTES) || !trendIdentityUtf8(reinterpret_cast<const uint8_t *>(metric), metricBytes, TREND_IDENTITY_MAX_METRIC_BYTES)) return false; // Reject gaps, empty frames and invalid identities before changing the directory.
  const uint64_t recordBytes = 24U + deviceBytes + metricBytes; // Include four metadata fields and both exact identity byte spans.
  if (directory.used > directory.capacity || recordBytes > directory.capacity - directory.used || recordBytes > UINT32_MAX) return false; // Preserve the existing directory on overflow or exhaustion.
  uint8_t *record = directory.storage + directory.used; // Point at the next unoccupied record boundary.
  writeTrendIdentityLe32(record, sequence); // Store source-order sequence in little-endian form.
  writeTrendIdentityLe32(record + 4U, frameOffset); // Store the exact sidecar frame offset.
  writeTrendIdentityLe32(record + 8U, frameBytes); // Store the complete frame length.
  writeTrendIdentityLe16(record + 12U, static_cast<uint16_t>(deviceBytes)); // Store the exact device byte length.
  writeTrendIdentityLe16(record + 14U, static_cast<uint16_t>(metricBytes)); // Store the exact metric byte length.
  writeTrendIdentityLe32(record + 16U, earliest); writeTrendIdentityLe32(record + 20U, latest); // Store inclusive bounds or two zeroes for an unknown interval.
  memcpy(record + 24U, device, deviceBytes); // Preserve device identity bytes without normalization.
  memcpy(record + 24U + deviceBytes, metric, metricBytes); // Preserve metric identity bytes without normalization.
  directory.used += static_cast<size_t>(recordBytes); ++directory.entries; // Publish the complete record only after every byte is copied.
  return true; // Report one complete appended directory entry.
}

static bool serializeTrendIdentityDirectory(const TrendIdentityDirectory &directory, uint8_t *output, size_t outputCapacity, size_t &written) { // Serialize a checked versioned directory for sidecar publication.
  written = 0; // Publish no bytes until capacity and ownership checks pass.
  if (!directory.storage || !directory.entries || !output || directory.used > TREND_IDENTITY_DIRECTORY_MAX_BYTES) return false; // Keep absent or empty directories on raw fallback.
  const uint64_t total = TREND_IDENTITY_DIRECTORY_HEADER_BYTES + directory.used; // Compute complete serialized size without overflow.
  if (total > outputCapacity || total > TREND_IDENTITY_DIRECTORY_MAX_BYTES) return false; // Refuse truncation or oversized directory publication.
  writeTrendIdentityLe16(output, TREND_IDENTITY_DIRECTORY_MAGIC); // Store the directory magic.
  writeTrendIdentityLe16(output + 2U, TREND_IDENTITY_DIRECTORY_VERSION); // Store the directory version.
  writeTrendIdentityLe32(output + 4U, directory.entries); // Store the complete source-order entry count.
  writeTrendIdentityLe32(output + 8U, static_cast<uint32_t>(directory.used)); // Store the exact entry payload length.
  writeTrendIdentityLe32(output + 12U, trendIdentityChecksum(directory.storage, directory.used)); // Store the checksum of every serialized entry byte.
  memcpy(output + TREND_IDENTITY_DIRECTORY_HEADER_BYTES, directory.storage, directory.used); // Copy the complete identity directory without changing records.
  written = static_cast<size_t>(total); // Publish the complete serialized directory length.
  return true; // Report a valid versioned directory image.
}

static bool parseTrendIdentityDirectory(const uint8_t *input, size_t inputBytes, TrendIdentityDirectoryView &view) { // Parse and validate every serialized directory record.
  view = TrendIdentityDirectoryView{}; // Clear borrowed pointers before accepting a new image.
  if (!input || inputBytes < TREND_IDENTITY_DIRECTORY_HEADER_BYTES || readTrendIdentityLe16(input) != TREND_IDENTITY_DIRECTORY_MAGIC || readTrendIdentityLe16(input + 2U) != TREND_IDENTITY_DIRECTORY_VERSION) return false; // Require the exact current directory prefix.
  const uint32_t entries = readTrendIdentityLe32(input + 4U); // Read the declared entry count.
  const uint32_t payloadBytes = readTrendIdentityLe32(input + 8U); // Read the declared entry payload length.
  const uint32_t checksum = readTrendIdentityLe32(input + 12U); // Read the declared payload checksum.
  if (!entries || !payloadBytes || payloadBytes > TREND_IDENTITY_DIRECTORY_MAX_BYTES || static_cast<uint64_t>(TREND_IDENTITY_DIRECTORY_HEADER_BYTES) + payloadBytes != inputBytes || trendIdentityChecksum(input + TREND_IDENTITY_DIRECTORY_HEADER_BYTES, payloadBytes) != checksum) return false; // Reject truncated or trailing directory bytes before walking records.
  size_t cursor = TREND_IDENTITY_DIRECTORY_HEADER_BYTES; // Start at the first serialized entry.
  uint32_t expectedSequence = 0; // Require contiguous source-order sequence numbers.
  for (uint32_t index = 0; index < entries; ++index) { // Validate every record boundary and identity span.
    if (cursor > inputBytes || inputBytes - cursor < 24U) return false; // Reject truncated metadata before reading fields.
    const uint8_t *record = input + cursor; // Borrow the current entry metadata.
    const uint32_t sequence = readTrendIdentityLe32(record); // Read the source-order sequence.
    const uint32_t frameBytes = readTrendIdentityLe32(record + 8U); // Read the complete frame length.
    const uint16_t deviceBytes = readTrendIdentityLe16(record + 12U); // Read the exact device byte length.
    const uint16_t metricBytes = readTrendIdentityLe16(record + 14U); // Read the exact metric byte length.
    const uint64_t recordBytes = 24U + deviceBytes + metricBytes; // Compute the exact record span with wide arithmetic.
    if (sequence != expectedSequence++ || !frameBytes || !deviceBytes || deviceBytes > TREND_IDENTITY_MAX_DEVICE_BYTES || !metricBytes || metricBytes > TREND_IDENTITY_MAX_METRIC_BYTES || recordBytes > inputBytes - cursor || !trendIdentityUtf8(record + 24U, deviceBytes, TREND_IDENTITY_MAX_DEVICE_BYTES) || !trendIdentityUtf8(record + 24U + deviceBytes, metricBytes, TREND_IDENTITY_MAX_METRIC_BYTES)) return false; // Fail closed on gaps, overflow, truncation or malformed identities.
    cursor += static_cast<size_t>(recordBytes); // Advance only over one complete validated record.
  }
  if (cursor != TREND_IDENTITY_DIRECTORY_HEADER_BYTES + payloadBytes) return false; // Reject trailing or omitted bytes outside the declared payload.
  view.payload = input + TREND_IDENTITY_DIRECTORY_HEADER_BYTES; // Borrow the complete validated entry payload.
  view.payloadBytes = payloadBytes; // Publish the checked payload length.
  view.entries = entries; // Publish the checked source-order entry count.
  return true; // Report a complete usable directory view.
}

static bool trendIdentityDirectoryReady(const uint8_t *input, size_t inputBytes) { // Provide a cheap fail-closed readiness check for health or snapshot producers.
  TrendIdentityDirectoryView view; // Keep the validation view local and allocation-free.
  return parseTrendIdentityDirectory(input, inputBytes, view); // Report readiness only for a complete checked directory image.
}

static bool nextTrendIdentityDirectoryMatch(const TrendIdentityDirectoryView &directory, const TrendIdentityRequest &request, uint32_t sourceBytes, size_t startCursor, size_t &nextCursor, bool &found, uint32_t &frameOffset, uint32_t &frameBytes, uint32_t &sequence) { // Iterate every exact identity occurrence while validating offsets against the sealed source length.
  found = false; frameOffset = 0; frameBytes = 0; sequence = 0; nextCursor = startCursor; // Publish no match until one complete record passes every check.
  if (!directory.payload || !directory.payloadBytes || !sourceBytes || startCursor > directory.payloadBytes) return false; // Reject an absent directory, source or invalid continuation cursor.
  size_t cursor = startCursor;
  while (cursor < directory.payloadBytes) { // Walk records in their original source order.
    if (directory.payloadBytes - cursor < 24U) return false; // Reject truncated metadata before reading any field.
    const uint8_t *record = directory.payload + cursor; // Borrow the current record without allocating.
    const uint32_t candidateSequence = readTrendIdentityLe32(record); // Read the source-order sequence.
    const uint32_t candidateOffset = readTrendIdentityLe32(record + 4U); // Read the sidecar frame offset.
    const uint32_t candidateBytes = readTrendIdentityLe32(record + 8U); // Read the complete sidecar frame length.
    const uint16_t deviceBytes = readTrendIdentityLe16(record + 12U); // Read the exact device identity length.
    const uint16_t metricBytes = readTrendIdentityLe16(record + 14U); // Read the exact metric identity length.
    const size_t recordBytes = 24U + deviceBytes + metricBytes; // Compute the complete record boundary.
    if (!candidateBytes || candidateOffset > sourceBytes || candidateBytes > sourceBytes - candidateOffset || !deviceBytes || deviceBytes > TREND_IDENTITY_MAX_DEVICE_BYTES || !metricBytes || metricBytes > TREND_IDENTITY_MAX_METRIC_BYTES || recordBytes > directory.payloadBytes - cursor || !trendIdentityUtf8(record + 24U, deviceBytes, TREND_IDENTITY_MAX_DEVICE_BYTES) || !trendIdentityUtf8(record + 24U + deviceBytes, metricBytes, TREND_IDENTITY_MAX_METRIC_BYTES)) return false; // Fail closed on source-range overflow, truncation or malformed identity bytes.
    cursor += recordBytes; // Advance only past this complete validated record.
    if (request.device && request.metric && request.deviceBytes == deviceBytes && request.metricBytes == metricBytes && !memcmp(record + 24U, request.device, deviceBytes) && !memcmp(record + 24U + deviceBytes, request.metric, metricBytes)) { found = true; frameOffset = candidateOffset; frameBytes = candidateBytes; sequence = candidateSequence; nextCursor = cursor; return true; } // Return each exact matching occurrence without collapsing duplicate identities.
  }
  nextCursor = cursor; return true; // Permit a valid directory with no matching identity occurrences.
}

static uint64_t configuredLogReserve() { return static_cast<uint64_t>(controllerConfig.loggingReserveMiB)*1024ULL*1024ULL; } // Leave room for filesystem operation and future OTA staging.
static uint32_t logArchiveSequence = 0; // Order every rotated card segment across event, trend, and daily streams.
static std::vector<uint32_t> retainedPolicyArchives; // The directory scan retains only event sequence numbers.
static uint32_t policyLogRevision=0; // Advance after a saved decision or event-file rotation.
static uint32_t eventRotationGeneration = 0; // Expire active-file paging cursors when event storage rotates.
using EventRing = std::array<AlarmRecord, 64>;
static std::array<AlarmRecord, 8> emergencyEventRing{};
static AlarmRecord *eventRing = emergencyEventRing.data();
static size_t eventRingCapacity = emergencyEventRing.size();
static size_t eventWriteIndex = 0, eventCount = 0;
static uint32_t eventSequence = 0, lastLogMs = 0, currentDay = UINT32_MAX;

static RingbufHandle_t eventDiskQueue = nullptr; // Store full event lines in publication order while the writer owns the card.
static StaticRingbuffer_t eventQueueControl; // Use internal memory for FreeRTOS bookkeeping.
static StaticSemaphore_t eventProducerControl; // Serialize numbering and ordering across producers without taking the storage mutex.
static SemaphoreHandle_t eventProducerMutex = nullptr; // Created before any log producers start.
static portMUX_TYPE eventRecordsMux = portMUX_INITIALIZER_UNLOCKED; // Protect the short public RAM record copy on either core.
static std::atomic<uint32_t> eventQueued{0}, eventSaved{0}, eventDropped{0}, eventRetries{0}; // Expose backlog, overflow and confirmed media progress.
enum class RecorderClear : uint8_t { Idle, Queued, Finishing, Done, Failed }; // Report one manual request through its storage and state commits.
static std::atomic<RecorderClear> recorderClear{RecorderClear::Idle}; // Only the logging worker performs file operations.
static std::atomic<uint32_t> clearRemoved{0}; // Let the page follow real file removal progress.
static uint32_t clearStartedMs=0, clearRecording=0, clearEpoch=0, clearDay=0; // Bind a single request to one mounted recording.
static uint32_t clearBankGeneration=0; // Publish the last verified empty daily checkpoint to the control task.
static int clearBank=-1; // A failure before checkpoint replacement must leave the existing day alone.
static bool clearFailurePreservedOld=false; // Keep RAM and the last verified bank together when an empty replacement cannot commit.
static const char *clearFailure=nullptr; // Publish only fixed messages, never card paths or credentials.
static bool historyClearActive() { // Keep control, lifetime accounting and new event sampling independent of the recorder reset.
  const auto stage=recorderClear.load(std::memory_order_acquire); // Observe the most recent worker transition.
  return stage==RecorderClear::Queued || stage==RecorderClear::Finishing; // Resume normal capture after an explicit terminal result.
} // End of recording boundary check.
static uint32_t dailyRecordingStart=0; // Do not count intentionally discarded hours as missing readings.
static uint8_t emergencyEventQueue[1024]; // Allow a small durable backlog when external RAM is exhausted.
void prepareEventLogMemory() {
  if (!eventProducerMutex) { // Initialize the producer lock and queue once, before callbacks can publish.
    eventProducerMutex = xSemaphoreCreateMutexStatic(&eventProducerControl); // Use an internal statically owned mutex.
    constexpr size_t capacity = 32768; // Bound pending event data independently of message length and internal RAM.
    auto *bytes = static_cast<uint8_t *>(heap_caps_malloc(capacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); // Place the backlog outside networking RAM.
    eventDiskQueue = xRingbufferCreateStatic(bytes ? capacity : sizeof(emergencyEventQueue), RINGBUF_TYPE_NOSPLIT, bytes ? bytes : emergencyEventQueue, &eventQueueControl); // Each receive returns one intact JSON line.
  }
  // Called once before log producers start. Event records are application data.
  if (eventRing != emergencyEventRing.data()) return;
  void *storage = heap_caps_malloc_prefer(sizeof(EventRing), 2,
      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!storage) return;
  auto *fullRing = new (storage) EventRing{};
  eventRing = fullRing->data();
  eventRingCapacity = fullRing->size();
}

String eventLogMemoryJson() {
  return String("{\"capacity\":") + eventRingCapacity + ",\"bytes\":" + eventRingCapacity * sizeof(AlarmRecord) +
      ",\"events_queued\":" + eventQueued.load() + ",\"events_saved\":" + eventSaved.load() + ",\"events_dropped\":" + eventDropped.load() + ",\"event_write_retries\":" + eventRetries.load() + ",\"storage\":\"" + (esp_ptr_external_ram(eventRing) ? "psram" : "internal") + "\"}";
}

enum class CardMaintenanceState : uint8_t { NORMAL = 0, PAUSED = 1, FORMAT_PENDING = 2, RESTORING = 3, FAILED = 4 };
struct CardMaintenanceRecord { uint8_t schema = 1, state = 0, formatAttempted = 0, reserved = 0; };
static constexpr uint64_t CARD_MAINTENANCE_EXPECTED_RAW_BYTES = 63281561600ULL;
static constexpr size_t CARD_RESTORE_FILE_CAPACITY = 64;
static constexpr size_t CARD_RESTORE_CHUNK_LIMIT = 16 * 1024;
static CardMaintenanceState cardMaintenanceState = CardMaintenanceState::FAILED; // Fail closed until persisted maintenance state is read.
static bool cardMaintenanceStateLoaded = false, cardMaintenanceFormatAttempted = false;
static uint32_t cardMaintenanceRebootAtMs = 0;
static bool clearCardRestoreRecords();
static const char *cardMaintenanceStateText(CardMaintenanceState state) {
  switch (state) {
    case CardMaintenanceState::NORMAL: return "normal";
    case CardMaintenanceState::PAUSED: return "paused";
    case CardMaintenanceState::FORMAT_PENDING: return "format_pending";
    case CardMaintenanceState::RESTORING: return "restoring";
    default: return "failed";
  }
}
static bool persistCardMaintenanceState(CardMaintenanceState state, bool attempted) {
  CardMaintenanceRecord wanted;
  wanted.state = static_cast<uint8_t>(state); wanted.formatAttempted = attempted ? 1 : 0;
  Preferences store;
  if (!store.begin("solstice", false)) return false;
  const bool written = store.putBytes("card_maint", &wanted, sizeof(wanted)) == sizeof(wanted);
  CardMaintenanceRecord readback;
  const bool verified = written && store.getBytes("card_maint", &readback, sizeof(readback)) == sizeof(readback) &&
      readback.schema == wanted.schema && readback.state == wanted.state && readback.formatAttempted == wanted.formatAttempted;
  store.end();
  return verified;
}
void loadCardMaintenanceState() {
  cardMaintenanceStateLoaded = false;
  cardMaintenanceState = CardMaintenanceState::FAILED; cardMaintenanceFormatAttempted = true;
  Preferences store;
  if (!store.begin("solstice", true)) return; // Keep every destructive path disabled when the saved state cannot be read.
  const size_t length = store.getBytesLength("card_maint");
  if (!length) {
    cardMaintenanceState = CardMaintenanceState::NORMAL; cardMaintenanceFormatAttempted = false;
    cardMaintenanceStateLoaded = true; store.end(); return;
  }
  CardMaintenanceRecord saved;
  const bool valid = length == sizeof(saved) && store.getBytes("card_maint", &saved, sizeof(saved)) == sizeof(saved) &&
      saved.schema == 1 && saved.state <= static_cast<uint8_t>(CardMaintenanceState::FAILED) && saved.formatAttempted <= 1;
  store.end();
  if (valid) {
    cardMaintenanceState = static_cast<CardMaintenanceState>(saved.state);
    cardMaintenanceFormatAttempted = saved.formatAttempted != 0;
    cardMaintenanceStateLoaded = true;
    if (cardMaintenanceState == CardMaintenanceState::NORMAL && !clearCardRestoreRecords())
      logEvent("warning", "configuration", "Completed restore progress could not be retired; startup will retry");
    return;
  }
  // A corrupt maintenance marker must never turn an interrupted erase into an automatic retry.
  persistCardMaintenanceState(CardMaintenanceState::FAILED, true);
  cardMaintenanceStateLoaded = true;
}
bool cardMaintenanceBlocksLegacyFormat() {
  return !cardMaintenanceStateLoaded || cardMaintenanceState != CardMaintenanceState::NORMAL;
}
bool cardMaintenanceBlocksWrites() {
  return !cardMaintenanceStateLoaded || cardMaintenanceState != CardMaintenanceState::NORMAL;
}
static bool storeCardMaintenanceState(CardMaintenanceState state, bool attempted) {
  if (!persistCardMaintenanceState(state, attempted)) return false;
  cardMaintenanceState = state; cardMaintenanceFormatAttempted = attempted; cardMaintenanceStateLoaded = true;
  return true;
}

// Daily energy is calculated at the charger output, independently of native day counters.
static constexpr uint32_t REPORTING_OFFSET_SECONDS = 6 * 3600; // Alberta Time is UTC minus six hours year-round.
static uint32_t previousDailyEpoch = 0, previousDailyMs = 0;
static bool dailyCheckpointOk = true, dailyArchiveOk = true;
static const char *dailyCheckpointFailure = "not_attempted";
static uint32_t dailyCheckpointEpoch = 0;

static uint32_t reportingDayStart(uint32_t epoch) {
  return epoch < REPORTING_OFFSET_SECONDS ? 0 :
      ((epoch - REPORTING_OFFSET_SECONDS) / 86400UL) * 86400UL + REPORTING_OFFSET_SECONDS;
}

struct DailyAccumulator {
  char id[24] = {};
  double energyWh = 0, chargeAh = 0;
  float maximumPowerW = NAN, minimumBatteryV = NAN, maximumBatteryV = NAN, maximumPvVoltageV = NAN;
  float nativeYieldKwh = NAN, previousPowerW = NAN, previousCurrentA = NAN;
  uint32_t coveredSeconds = 0, currentCoveredSeconds = 0;
  uint32_t bulkSeconds = 0, absorptionSeconds = 0, floatSeconds = 0;
  uint32_t faults = 0, previousFaultBits = 0, nativeResets = 0;
  ChargeStage previousStage = ChargeStage::UNKNOWN;

  void integrate(uint32_t seconds, float powerStart, float powerEnd,
                 float currentStart, float currentEnd, ChargeStage stage, bool signedMeter = false) { // Preserve direction only for a metered bidirectional circuit.
    if (!seconds || !isfinite(powerStart) || !isfinite(powerEnd)) return;
    const bool signedEnergy = signedMeter || !strcmp(id, "_net_solar"); // Both net solar and directional meters can record deficits.
    const double endpoints = signedEnergy ? double(powerStart) + powerEnd : double(max(0.0f, powerStart)) + max(0.0f, powerEnd); // Preserve existing one-way meter behavior.
    energyWh += endpoints * 0.5 * seconds / 3600.0; // Integrate both observations over their actual overlap.
    coveredSeconds += seconds;
    const float peak = max(powerStart, powerEnd);
    maximumPowerW = isfinite(maximumPowerW) ? max(maximumPowerW, peak) : peak;
    if (isfinite(currentStart) && isfinite(currentEnd)) {
      const double currentSum = signedMeter ? double(currentStart) + currentEnd : double(max(0.0f, currentStart)) + max(0.0f, currentEnd); // Keep the direction of a measured bank or branch.
      chargeAh += currentSum * 0.5 * seconds / 3600.0; // Use only the interval with fresh endpoints.
      currentCoveredSeconds += seconds;
    }
    if (stage == ChargeStage::BULK) bulkSeconds += seconds;
    else if (stage == ChargeStage::ABSORPTION) absorptionSeconds += seconds;
    else if (stage == ChargeStage::FLOAT) floatSeconds += seconds;
  }
  void observeNative(float value) {
    if (!isfinite(value)) return;
    if (isfinite(nativeYieldKwh) && value < nativeYieldKwh) ++nativeResets;
    nativeYieldKwh = value; // A native reset never modifies common-day energy.
  }
  void nextDay() {
    const DailyAccumulator previous = *this;
    *this = DailyAccumulator{};
    memcpy(id, previous.id, sizeof(id));
    previousPowerW = previous.previousPowerW;
    previousCurrentA = previous.previousCurrentA;
    previousStage = previous.previousStage;
    previousFaultBits = previous.previousFaultBits;
    nativeYieldKwh = previous.nativeYieldKwh;
  }
};
static std::vector<DailyAccumulator> daily;
static std::vector<DailyAccumulator> closedDaily; // One frozen day; no extra file format or storage task.
static uint32_t closedDailyDay = UINT32_MAX;
static bool flushClosedDaily(); // Publish the closed day before any later checkpoint may replace it.
static bool netSolarIntervalMeasured = false; // Qualify trend samples by the latest integrated interval.
static std::atomic<uint32_t> historyStorageLockFailures{0}; // Count contention even when the caller could not take the card mutex.

/* Keep the existing history endpoints stable while selecting removable SD as
 * the primary store. A card write failure marks SD offline and uses LittleFS. */
static void closeTrendHistoryFileForStorageChange();
#include "SettingsValues.h" // Bounded settings memory, durable writes, checksums and controller value validation.
#include "SettingsDocument.h" // Network and device codecs, live runtime plans and the format-1 configuration document.
class HistoryStorageGuard {
 public:
  explicit HistoryStorageGuard(uint32_t waitMs = 50) { // HTTP readers can wait for storage after releasing control state.
    acquired_ = historyStorageMutex && xSemaphoreTakeRecursive(historyStorageMutex, pdMS_TO_TICKS(waitMs)) == pdTRUE;
  }
  ~HistoryStorageGuard() { if (acquired_) xSemaphoreGiveRecursive(historyStorageMutex); }
  bool acquired() const { return acquired_; }
 private:
  bool acquired_ = false;
};
static bool copyUnifiedWifiProfile(WifiProfileJournal::Profile &profile); // Read only a stable verified unified generation after migration.
#include "SettingsJournal.h" // Capture a migration candidate, commit checked generations and recover interrupted saves.
static SettingsPsramAllocator settingsPsramAllocator; // Keep one allocator alive for all settings documents.
static SettingsJournal settingsJournal(settingsPsramAllocator); // Own the current verified settings generation.
static std::atomic<uint32_t> settingsUnifiedActiveGeneration{0}; // Distinguish the exact applied generation from a newer verified file awaiting live application.
uint32_t settingsActiveGeneration() { return settingsUnifiedActiveGeneration.load(std::memory_order_acquire); } // Read the applied generation without taking the storage lock.
bool settingsHasUnifiedGeneration() { return settingsActiveGeneration() != 0; } // Keep legacy owners retired even while a later generation is being applied.
bool activateUnifiedSettingsGeneration(uint32_t generation) { if (!stateMutex || xSemaphoreGetMutexHolder(stateMutex) != xTaskGetCurrentTaskHandle() || !generation || settingsJournal.reportedGeneration() != generation) return false; settingsUnifiedActiveGeneration.store(generation, std::memory_order_release); return true; } // Publish activation only for the verified generation while the caller owns the state boundary.
static bool copyUnifiedWifiProfile(WifiProfileJournal::Profile &profile) { // Return Wi-Fi values only from one stable verified settings generation.
  const uint32_t generation = settingsJournal.reportedGeneration(); if (!generation || settingsActiveGeneration() != generation) return false; // Require the same generation to be verified and applied.
  WifiProfileJournal::Profile candidate{}; // Isolate partially decoded values until both groups pass validation.
  const bool valid = settingsJournal.readWifiProfile(generation, candidate); // Read directly from the verified in-memory generation.
  if (valid) profile = candidate; // Never expose a partial or displaced profile.
  mbedtls_platform_zeroize(&candidate, sizeof(candidate)); // Clear temporary credentials on success and failure.
  if (settingsJournal.reportedGeneration() != generation || settingsActiveGeneration() != generation) { mbedtls_platform_zeroize(&profile, sizeof(profile)); return false; } // Discard credentials displaced before the result was ready.
  return valid; // An invalid or incomplete generation is never replaced with legacy values.
}
class SettingsBootPlan { // Prepare one verified startup generation without changing physical outputs or live settings.
 public:
  enum class Result : uint8_t { READY, RECOVERY_ONLY, LEGACY, UNAVAILABLE, INVALID }; // Keep ordinary startup, recovery and uncertain storage distinct.
  SettingsBootPlan() = default; // Start with no owned private snapshot or detached runtime.
  SettingsBootPlan(const SettingsBootPlan &) = delete; SettingsBootPlan &operator=(const SettingsBootPlan &) = delete; // Keep startup credentials and prepared runtime under one owner.
  ~SettingsBootPlan() { SettingsSnapshot::destroy(snapshot_); SettingsRuntimePlan::destroy(runtime_); mbedtls_platform_zeroize(reconciledDigest_, sizeof(reconciledDigest_)); } // Erase and release any unconsumed startup candidate and fingerprint.
  Result prepare() { // Reconcile committed files and preallocate the runtime without touching controls.
    if (snapshot_ || runtime_) return Result::INVALID; // Never reuse a plan that already owns a startup candidate.
    if (!settingsStoragePreparationStarted || !sdCardOnline || cardMaintenanceBlocksWrites()) return Result::UNAVAILABLE; // Require the commissioned SD card without depending on an absent internal filesystem.
    if (!settingsJournal.reportedGeneration() && !settingsJournal.load(SettingsDocumentCodec::validate)) return Result::INVALID; // A missing or invalid settings file requires an explicit migration or recovery, never an automatic stale NVS fallback.
    const uint32_t generation = settingsJournal.reportedGeneration(); SettingsPsramAllocator allocator; JsonDocument document(&allocator); // Keep the startup document and its credentials in PSRAM.
    if (!generation || !settingsJournal.copyCandidate(document) || document["Generation"].as<uint32_t>() != generation) return Result::UNAVAILABLE; // Refuse a busy or changed verified generation.
    snapshot_ = SettingsSnapshot::create(); runtime_ = SettingsRuntimePlan::create(); // Allocate isolated configuration and device owners before applying anything.
    if (!snapshot_ || !runtime_ || !SettingsDocumentCodec::read(document["Settings"], *snapshot_) || !runtime_->prepare(snapshot_->devices) || settingsJournal.reportedGeneration() != generation) return Result::UNAVAILABLE; // Leave all live state untouched on decode, allocation or generation failure.
    preparedGeneration_ = generation; return settingsJournal.recoveryOnly() ? Result::RECOVERY_ONLY : Result::READY; // Bind this detached snapshot to the verified generation and retain the separate recovery hold.
  }
  bool reconcileStartupAuto(String &error) { // Persist the owner's startup Auto policy before the detached snapshot can become active.
    if (!settingsStorageBootstrapOpen || configurationLoadCompleted || !snapshot_ || !runtime_ || !preparedGeneration_ || settingsJournal.reportedGeneration() != preparedGeneration_ || settingsJournal.recoveryOnly() || settingsRecoveryFilesystemQuarantined.load(std::memory_order_acquire) || !sdCardOnline) { error = "Startup settings cannot be synchronized safely."; return false; } // Restrict reconciliation to the same verified early-bootstrap generation.
    autoReconciled_ = false; // Do not retain approval from an earlier unsuccessful or superseded attempt.
    auto &config = snapshot_->controller; // Work on the decoded settings before any control mode becomes active.
    constexpr uint32_t positionSwap[] = {0, 0, 0, 0}; // Only an explicit installation build supplies a generation, checksum and original A and B channels.
    bool exchange = false; // Normal builds and subsequent saves always keep the registry assignments.
    if (positionSwap[0] && preparedGeneration_ == positionSwap[0] && config.transfer.dual() && config.transfer.keepOffOnRestart && // Require the reviewed stopped installation.
        config.atsPositionAInputChannel == positionSwap[2] && config.atsPositionBInputChannel == positionSwap[3]) { // Never reverse an already corrected pair.
      uint32_t checksum = 0; // Compare with the verified journal identity, not just the generation number.
      if (!settingsJournal.copyBaseIdentity(preparedGeneration_, checksum)) { error = "Startup settings could not be checked."; return false; } // Leave the private copy unchanged on a busy journal.
      exchange = checksum == positionSwap[1]; // Ignore other controllers or edits that happen to share this generation.
    } // No hardware is touched during startup reconciliation.
    struct RestoreModes { // Revert all detached changes together if staging, publication or readback fails.
      ControllerConfiguration &configuration; // Keep the original object owned by the boot plan.
      int8_t camper, inverter, generator; // Save the prior manual selections.
      bool inverterAuto, generatorAuto; // Remember the original automatic start preferences.
      uint8_t positionA, positionB; // Save both position channels before changing either.
      bool keep = false; // Retain only a verified snapshot.
      ~RestoreModes() { // Roll back every early return without changing the live controller.
        if (keep) return; // A completed journal transaction owns the replacement.
        configuration.camperDcMode = camper; // Restore the prior camper mode.
        configuration.inverterManualMode = inverter; // Restore the prior inverter selection.
        configuration.generatorManualMode = generator; // Restore the prior generator selection.
        configuration.inverterRemote.automaticSocEnabled = inverterAuto; // Preserve inverter startup settings on failure.
        configuration.generatorAutomaticEnabled = generatorAuto; // Preserve generator startup settings on failure.
        configuration.atsPositionAInputChannel = positionA; // Never leave a half-corrected inverter assignment.
        configuration.atsPositionBInputChannel = positionB; // Restore the matching Line Power assignment.
      } // The journal manages durable rollback separately.
    } restore{config, config.camperDcMode, config.inverterManualMode, config.generatorManualMode, config.inverterRemote.automaticSocEnabled, // Capture existing mode settings first.
              config.generatorAutomaticEnabled, config.atsPositionAInputChannel, config.atsPositionBInputChannel}; // Pair both contacts with this same generation.
    if (exchange) { // Apply the reviewed two-key correction to the same candidate as the startup policy.
      config.atsPositionAInputChannel = restore.positionB; // Assign the measured inverter position.
      config.atsPositionBInputChannel = restore.positionA; // Assign the measured Line Power position.
    } // Leave voltage inputs, polarities and relay outputs unchanged.
    initializeControlModesFor(config); // Apply the normal startup policy without touching live controls.
    const bool changed = exchange || restore.camper != config.camperDcMode || restore.inverter != config.inverterManualMode || restore.generator != config.generatorManualMode || // Save one generation for all startup changes.
                         restore.inverterAuto != config.inverterRemote.automaticSocEnabled || restore.generatorAuto != config.generatorAutomaticEnabled; // Avoid a write when startup made no changes.
    if (!changed) { if (!SettingsMigrationSource::fingerprint(*snapshot_, reconciledDigest_)) { error = "Startup settings could not be checked."; return false; } restore.keep = true; autoReconciled_ = true; return true; } // Bind the unchanged snapshot without writing a redundant generation.
    const uint32_t generation = settingsJournal.reportedGeneration(); SettingsPsramAllocator allocator; JsonDocument base(&allocator), next(&allocator); // Keep both complete private documents in PSRAM.
    if (!settingsJournal.copyCandidate(base) || base["Generation"].as<uint32_t>() != generation || !base["Checksum"].is<uint32_t>()) { error = "Saved settings changed during startup."; return false; } // Refuse a busy or replaced committed generation.
    next["Format"] = 1; next["Generation"] = generation; next["Checksum"] = base["Checksum"].as<uint32_t>(); // Bind the reconciled document to the exact previous generation.
    if (!SettingsDocumentCodec::write(next["Settings"].to<JsonObject>(), *snapshot_) || next.overflowed()) { error = "Startup settings could not be prepared."; return false; } // Preserve every other value in the complete validated snapshot.
    if (!settingsJournal.prepare(next, SettingsDocumentCodec::validate)) { error = "Startup settings could not be staged."; return false; } // Keep the prior committed settings intact when either staged copy fails.
    if (!settingsJournal.publish(SettingsDocumentCodec::validate) || settingsJournal.reportedGeneration() != generation + 1U || settingsJournal.recoveryOnly()) { error = "Startup settings could not be verified; recovery is required."; return false; } // Retain staged evidence if publication is interrupted or readback fails.
    if (!SettingsMigrationSource::fingerprint(*snapshot_, reconciledDigest_)) { error = "Startup settings could not be checked after saving."; return false; } // Refuse activation if the complete reconciled snapshot cannot be fingerprinted.
    preparedGeneration_ = generation + 1U; autoReconciled_ = true; restore.keep = true; return true; // Keep normalized modes and bind the plan to the newly verified generation.
  }
  bool applyStartup(String &error) { // Apply a verified ordinary startup snapshot without commanding physical outputs.
    if (!settingsStorageBootstrapOpen || configurationLoadCompleted || !stateMutex || xSemaphoreGetMutexHolder(stateMutex) != xTaskGetCurrentTaskHandle() || !snapshot_ || !runtime_ || !autoReconciled_ || !preparedGeneration_ || settingsJournal.reportedGeneration() != preparedGeneration_ || !sdCardOnline || settingsJournal.recoveryOnly() || settingsRecoveryFilesystemQuarantined.load(std::memory_order_acquire) || settingsHasUnifiedGeneration()) { error = "Startup settings are not ready to apply."; return false; } // Require the bootstrap owner, online card, verified generation and completed Auto reconciliation.
    uint8_t digest[32]{}; const bool unchanged = SettingsMigrationSource::fingerprint(*snapshot_, digest) && memcmp(digest, reconciledDigest_, sizeof(digest)) == 0; mbedtls_platform_zeroize(digest, sizeof(digest)); if (!unchanged) { error = "Startup settings changed before they could be applied."; return false; } // Refuse a changed or uncheckable snapshot before replacing live state.
    if (!modularDevices.empty() || !controllers.empty() || !pzemAcMeters.empty()) { error = "Startup equipment state is already initialized."; return false; } // Never overwrite an existing live inventory through the early startup path.
    if (!runtime_->swapIntoLive()) { error = "Startup equipment state could not be prepared."; return false; } // Exchange only complete detached inventories before the non-failing value assignments.
    controllerConfig = snapshot_->controller; savedEthernetProfile = snapshot_->ethernet; savedHotspot = snapshot_->wifi.ap; pendingHotspot = snapshot_->wifi.ap; settingsUsbHostStartPending.store(snapshot_->usbHostStartPending, std::memory_order_release); settingsUsbHostMarkerPresent.store(snapshot_->usbHostMarkerPresent, std::memory_order_release); // Apply the verified controller, network and marker state before their owners start.
    registryPersistenceSafe = true; chargeCurrentLimitRecordShapeValid = true; // Mark the validated unified schema usable without rewriting legacy NVS data.
    if (!activateUnifiedSettingsGeneration(preparedGeneration_)) { error = "Startup settings activation was interrupted."; return false; } // Publish activation only after the state and registry have been applied under the same mutex.
    iphonePairingSettings.swapExtended(snapshot_->pairing); // Publish the verified pairing identity only after the generation becomes active.
    configurationLoadCompleted = true; return true; // Permit normal startup only after the applied generation is explicitly active.
  }
  bool applyRecoveryNetwork() { // Restore only the verified management network while controls remain stopped.
    if (!snapshot_ || !preparedGeneration_ || !settingsJournal.recoveryOnly() || !stateMutex || xSemaphoreGetMutexHolder(stateMutex) != xTaskGetCurrentTaskHandle() || settingsJournal.reportedGeneration() != preparedGeneration_) return false; // Require the exact verified recovery snapshot and the control boundary.
    savedEthernetProfile = snapshot_->ethernet; savedHotspot = snapshot_->wifi.ap; pendingHotspot = snapshot_->wifi.ap; // Restore the saved wired and hotspot management settings only.
    strlcpy(controllerConfig.wifiSsid, snapshot_->wifi.name, sizeof(controllerConfig.wifiSsid)); strlcpy(controllerConfig.wifiPassword, snapshot_->wifi.password, sizeof(controllerConfig.wifiPassword)); // Restore the phone connection needed for private recovery.
    const bool activated = activateUnifiedSettingsGeneration(preparedGeneration_); if (activated) { settingsUsbHostStartPending.store(snapshot_->usbHostStartPending, std::memory_order_release); settingsUsbHostMarkerPresent.store(snapshot_->usbHostMarkerPresent, std::memory_order_release); iphonePairingSettings.swapExtended(snapshot_->pairing); } return activated; // Publish the verified recovery marker and pairing identity only after activation succeeds.
  }
  void retainManagementNetwork() const { // Keep a known-good management path across an unrelated startup failure.
    if (!snapshot_ || !preparedGeneration_ || settingsJournal.reportedGeneration() != preparedGeneration_) return; // Only copy fields from the same verified card generation.
    savedEthernetProfile = snapshot_->ethernet; // Start wired management with the validated address, gateway and DNS.
    savedHotspot = pendingHotspot = snapshot_->wifi.ap; // Retain the saved radio role without replaying an old trial.
    strlcpy(controllerConfig.wifiSsid, snapshot_->wifi.name, sizeof(controllerConfig.wifiSsid)); // Retain the saved station name for fallback.
    strlcpy(controllerConfig.wifiPassword, snapshot_->wifi.password, sizeof(controllerConfig.wifiPassword)); // Copy only station credentials; leave device and control settings inactive.
  } // The setup task owns the network fields before starting either interface.
  const SettingsSnapshot *snapshot() const { return snapshot_; } const SettingsRuntimePlan *runtime() const { return runtime_; } // Let the startup coordinator inspect prepared state without mutating it outside the guarded apply.
 private:
  SettingsSnapshot *snapshot_ = nullptr; SettingsRuntimePlan *runtime_ = nullptr; uint32_t preparedGeneration_ = 0; bool autoReconciled_ = false; uint8_t reconciledDigest_[32]{}; // Keep the detached candidate bound to its verified, reconciled contents and generation.
};
int loadCardSettingsAtBoot(String &error) { // Load the committed settings file before any device or control owner starts.
  SettingsBootPlan plan; const SettingsBootPlan::Result result = plan.prepare(); // Read and validate one complete card-backed startup snapshot.
  if (result == SettingsBootPlan::Result::LEGACY) return 0; // Preserve the installed legacy values for the initial migration only.
  if (result == SettingsBootPlan::Result::RECOVERY_ONLY && stateMutex && xSemaphoreTakeRecursive(stateMutex, pdMS_TO_TICKS(25)) == pdTRUE) { const bool networkReady = plan.applyRecoveryNetwork(); xSemaphoreGiveRecursive(stateMutex); if (!networkReady) error = "Saved network settings could not be restored."; } // Restore only private access from a verified recovery copy while holding controls.
  if (result != SettingsBootPlan::Result::READY) { error = "The settings file is unavailable or requires recovery."; return -1; } // Never silently substitute old values for a missing or interrupted file.
  plan.retainManagementNetwork(); // Startup is still single-threaded; preserve this verified route even if later control preparation fails.
  if (!plan.reconcileStartupAuto(error)) return -1; // Keep all controls held when the saved operating modes cannot be reconciled.
  if (!stateMutex || xSemaphoreTakeRecursive(stateMutex, pdMS_TO_TICKS(25)) != pdTRUE) { error = "Settings could not obtain the control state."; return -1; } // Keep startup from applying a partial configuration.
  const bool applied = plan.applyStartup(error); xSemaphoreGiveRecursive(stateMutex); // Activate the verified file and registry under the control boundary.
  if (applied && !settingsJournal.confirmPublished(settingsActiveGeneration(), SettingsDocumentCodec::validate)) { error = "Startup settings could not be confirmed."; return -1; } // Retire temporary old settings only after the exact new generation is active.
  return applied ? 1 : -1; // Distinguish a verified file from legacy migration and an actual startup failure.
}
class SettingsInitialMigration { // Prepare the first card generation without changing the running installation.
 public:
  ChargerSelection selection; // Empty except during an explicit charger permission save.
  SettingsInitialMigration() : document_(&allocator_) {} // Keep the migration document in private PSRAM.
  SettingsInitialMigration(const SettingsInitialMigration &) = delete; // Keep one owner for staged credentials and files.
  SettingsInitialMigration &operator=(const SettingsInitialMigration &) = delete; // Prevent duplicate ownership of an initial migration.
  ~SettingsInitialMigration() { SettingsSnapshot::destroy(snapshot_); } // Clear the captured network and pairing identities.
  static SettingsInitialMigration *create() { void *memory = heap_caps_malloc(sizeof(SettingsInitialMigration), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); return memory ? new (memory) SettingsInitialMigration() : nullptr; } // Allocate the migration owner without using internal network memory.
  static bool destroy(SettingsInitialMigration *migration) { if (!migration) return true; if (migration->staged_) return false; migration->~SettingsInitialMigration(); mbedtls_platform_zeroize(migration, sizeof(SettingsInitialMigration)); heap_caps_free(migration); return true; } // Retain the owner while a staged generation still needs reconciliation.
  bool prepare(String &error, bool confirmedWifiChange = false, const IPhonePairingSettingsRecord *replacementPairing = nullptr, uint32_t lockWaitMs = 25) { // Stage the complete running installation or one complete pairing replacement.
    if (staged_ || snapshot_) { error = "A settings save is already active."; return false; } // Keep each snapshot owned by one transaction.
    const uint32_t baseGeneration = settingsJournal.reportedGeneration(); // Bind this save to the current card generation, or zero for the initial migration.
    if (baseGeneration && settingsActiveGeneration() != baseGeneration) { error = "Saved settings are not active."; return false; } // Do not replace a generation that has not been applied.
    if (baseGeneration == UINT32_MAX) { error = "Settings generation is full."; return false; } // Avoid wrapping the document generation.
    expectedGeneration_ = baseGeneration + 1U; // Remember the exact generation that this transaction will publish.
    snapshot_ = SettingsSnapshot::create(); if (!snapshot_) { error = "Not enough memory to prepare settings."; return false; } // Preserve all existing sources when a complete snapshot cannot be allocated.
    wifiTrialConfirmed_ = confirmedWifiChange; pairingReplacement_ = replacementPairing != nullptr; controlLockWaitMs_ = lockWaitMs; // Retain the transaction's confirmation, pairing ownership and bounded lock wait.
    if (controlLockWaitMs_ == 2000) markCommissioningAction("usb-marker-capture"); // Retain the exact background save phase without exposing settings.
    bool lockUnavailable = false; String captureFailure; // Identify contention separately from the exact unavailable prerequisite.
    if (!SettingsMigrationSource::captureLive(*snapshot_, controlLockWaitMs_, &lockUnavailable, &captureFailure)) { error = lockUnavailable ? "Control state is busy. Try again." : captureFailure.length() ? captureFailure : "Current settings are not ready to save."; return false; } // Retry explicit contention and retain other capture failures.
    if (!selection.stage(snapshot_->devices)) { error = "Charger settings changed. Refresh and try again."; return false; } // Apply only to the detached capture.
    if ((pairingReplacement_ && !snapshot_->pairing.copyFrom(*replacementPairing)) || (!wifiTrialConfirmed_ && !SettingsMigrationSource::verifyWifiSnapshot(*snapshot_))) { error = "Network or pairing identity is not ready to save."; return false; } // Require complete private identity data before staging.
    JsonObject root = document_.to<JsonObject>(); // Create an isolated envelope for the complete settings file.
    if (baseGeneration) { uint32_t previousChecksum = 0; if (!settingsJournal.copyBaseIdentity(baseGeneration, previousChecksum)) { error = "Saved settings changed. Try again."; return false; } root["Generation"] = baseGeneration; root["Checksum"] = previousChecksum; } // Base an ordinary save on the exact currently committed document.
    if (root.isNull() || !SettingsDocumentCodec::write(root["Settings"].to<JsonObject>(), *snapshot_) || document_.overflowed()) { error = "Current settings could not be represented safely."; return false; } // Reject incomplete conversion without writing existing configuration.
    SettingsSnapshot *verification = SettingsSnapshot::create(); if (!verification) { error = "Not enough memory to validate the current settings."; return false; } // Allocate an independent decoder before staging any file.
    String reason; const bool valid = SettingsDocumentCodec::read(root["Settings"], *verification, &reason); // Decode every group into an independent snapshot.
    uint8_t capturedDigest[32]{}, decodedDigest[32]{}; const bool compared = valid && SettingsMigrationSource::fingerprint(*snapshot_, capturedDigest) && SettingsMigrationSource::fingerprint(*verification, decodedDigest); const bool unchanged = compared && memcmp(capturedDigest, decodedDigest, sizeof(capturedDigest)) == 0; const char *projectionProblem = nullptr; const bool projectionMatches = unchanged && SettingsMigrationSource::sameRuntimeProjection(*snapshot_, *verification, &projectionProblem); // Distinguish lost serialized settings from changed derived runtime wiring.
    mbedtls_platform_zeroize(capturedDigest, sizeof(capturedDigest)); mbedtls_platform_zeroize(decodedDigest, sizeof(decodedDigest)); SettingsSnapshot::destroy(verification); // Erase temporary fingerprints and decoded credentials.
    if (!valid) { error = reason.length() ? reason : "Current settings could not be validated."; return false; } // Identify the affected section without exposing credentials.
    if (!unchanged) { error = compared ? "Current settings changed during conversion. Migration was not started." : "Current settings could not be compared. Migration was not started."; return false; } // Preserve every legacy source when round-trip verification fails.
    if (!projectionMatches) { error = String("Mismatch in ") + (projectionProblem ? projectionProblem : "equipment settings") + "; migration was not started."; return false; } // Report the affected derived-runtime category without exposing private identities.
    if (!SettingsMigrationSource::stillMatchesLive(*snapshot_, wifiTrialConfirmed_, pairingReplacement_, controlLockWaitMs_, &selection)) { error = "Settings changed while migration was prepared. Try again."; return false; } // Do not stage a snapshot that was already overtaken by a live change.
    if (controlLockWaitMs_ == 2000) markCommissioningAction("usb-marker-stage"); // Identify a reset during SD staging separately from snapshot capture.
    if (!settingsJournal.prepare(document_, SettingsDocumentCodec::validate)) { error = "Settings migration could not be staged and verified."; return false; } // Prepare both checked copies while retaining every legacy source.
    staged_ = true; return true; // The caller must reserve and recheck live state before publication.
  }
  bool recheck(String &error) const { if (!staged_ || !snapshot_ || !SettingsMigrationSource::stillMatchesLive(*snapshot_, wifiTrialConfirmed_, pairingReplacement_, controlLockWaitMs_, &selection)) { error = "Settings changed while migration was staged. Try again."; return false; } return true; } // Reject changes since capture before the caller's commit reservation.
  bool commit(String &error) { // Publish the captured running installation as its first verified card-backed generation.
    if (controlLockWaitMs_ == 2000) markCommissioningAction("usb-marker-commit"); // Preserve the publication phase before its checked SD transaction.
    if (!staged_ || !snapshot_ || !recheck(error)) return false; // Keep legacy settings untouched when the staged snapshot is no longer current.
    if (!stateMutex || xSemaphoreTakeRecursive(stateMutex, pdMS_TO_TICKS(controlLockWaitMs_)) != pdTRUE) { error = "Control state is busy. Try again."; return false; } // Reserve the control boundary within this transaction's bounded wait.
    const bool same = currentMatchesLocked(); const bool claimed = same && settingsJournal.beginLiveExchange(expectedGeneration_); const bool marked = claimed && settingsJournal.finishLiveExchange(expectedGeneration_); // Bind the live snapshot to this exact settings generation.
    if (claimed && !marked) settingsJournal.abortUnchangedLiveExchange(expectedGeneration_); xSemaphoreGiveRecursive(stateMutex); // Release only an unchanged failed claim and never hold the control lock over storage writes.
    if (!marked) { error = same ? "Settings migration could not reserve the current state." : "Current settings changed during migration. Try again."; return false; } // Never publish an unconfirmed live snapshot.
    if (!settingsJournal.publishLiveCard(SettingsDocumentCodec::validate) || !settingsJournal.finishLivePublication(SettingsDocumentCodec::validate)) { settingsJournal.reportUnconfirmedLiveExchange(); error = "Settings migration was interrupted; recovery is required."; return false; } // Preserve legacy data and staging evidence after an incomplete publication.
    if (!stateMutex || xSemaphoreTakeRecursive(stateMutex, pdMS_TO_TICKS(controlLockWaitMs_)) != pdTRUE) { settingsJournal.reportUnconfirmedLiveExchange(); error = "Migrated settings could not be confirmed; recovery is required."; return false; } // Keep the stage if current state cannot be rechecked within the transaction's bounded wait.
    const bool activated = currentMatchesLocked() && activateUnifiedSettingsGeneration(expectedGeneration_); xSemaphoreGiveRecursive(stateMutex); // Activate the exact generation while keeping the old pairing identity until durable confirmation.
    if (!activated) { settingsJournal.reportUnconfirmedLiveExchange(); error = "Current settings changed before migration completed; recovery is required."; return false; } // Do not claim migration when live state differs from the saved file.
    if (!settingsJournal.confirmLivePublication(expectedGeneration_, SettingsDocumentCodec::validate)) { settingsJournal.reportUnconfirmedLiveExchange(); error = "Saved settings need storage recovery."; return false; } // Keep the interruption marker and old live pairing until the saved generation is confirmed.
    if (pairingReplacement_) { if (!stateMutex || xSemaphoreTakeRecursive(stateMutex, pdMS_TO_TICKS(25)) != pdTRUE) { settingsJournal.reportUnconfirmedLiveExchange(); error = "Pairing identity could not obtain the control state; recovery is required."; return false; } const bool generationStillActive = settingsActiveGeneration() == expectedGeneration_ && settingsJournal.reportedGeneration() == expectedGeneration_ && !settingsJournal.recoveryOnly(); if (!generationStillActive) { xSemaphoreGiveRecursive(stateMutex); settingsJournal.reportUnconfirmedLiveExchange(); error = "Pairing identity activation changed; recovery is required."; return false; } iphonePairingSettings.swapExtended(snapshot_->pairing); xSemaphoreGiveRecursive(stateMutex); } // Publish pairing only under the same state boundary used by readers and only for the confirmed generation.
    if (!markPublished()) { settingsJournal.reportUnconfirmedLiveExchange(); error = "Saved settings could not retire their transaction owner; recovery is required."; return false; } // Keep the unresolved owner and recovery gate if final retirement cannot be confirmed.
    return true; // Report success only after the complete generation and pairing identity are live.
  }
  bool markPublished() { if (!staged_ || settingsJournal.preparationActive() || settingsJournal.reportedGeneration() != expectedGeneration_ || settingsJournal.recoveryOnly()) return false; staged_ = false; return true; } // Release the owner only after the intended generation is published.
  bool cancel() { if (!staged_) return true; if (!settingsJournal.discardPrepared(SettingsDocumentCodec::validate)) return false; staged_ = false; return true; } // Remove only uncommitted staging files while the old sources remain intact.
 private:
  bool currentMatchesLocked() const { // Compare the captured migration with current control state without filesystem I/O.
    if (!stateMutex || xSemaphoreGetMutexHolder(stateMutex) != xTaskGetCurrentTaskHandle() || !snapshot_) return false; // Require the caller to own the live-state boundary.
    SettingsSnapshot *current = SettingsSnapshot::create(); if (!current) return false; // Leave live settings untouched when a complete comparison cannot be allocated.
    uint8_t before[32]{}, after[32]{}; const bool checked = SettingsMigrationSource::captureLiveLocked(*current) && selection.stage(current->devices) && (!pairingReplacement_ || current->pairing.copyFrom(snapshot_->pairing)) && SettingsMigrationSource::fingerprint(*snapshot_, before) && SettingsMigrationSource::fingerprint(*current, after) && SettingsMigrationSource::sameRuntimeProjection(*snapshot_, *current, nullptr); // Compare complete settings while substituting only the explicitly staged pairing record.
    const bool matches = checked && memcmp(before, after, sizeof(before)) == 0; mbedtls_platform_zeroize(before, sizeof(before)); mbedtls_platform_zeroize(after, sizeof(after)); SettingsSnapshot::destroy(current); return matches; // Clear private comparison data and reject changed or unavailable state.
  }
  SettingsPsramAllocator allocator_; JsonDocument document_; SettingsSnapshot *snapshot_ = nullptr; uint32_t expectedGeneration_ = 0, controlLockWaitMs_ = 25; bool staged_ = false, wifiTrialConfirmed_ = false, pairingReplacement_ = false; // Retain the candidate, generation and per-transaction lock wait until publication or cancellation.
};
static std::atomic<bool> settingsFullSaveBusy{false}; // Serialize ordinary and pairing-record saves through one transaction owner.
class SettingsSaveSlot { // Own the existing save admission bit exactly once for every ordinary, control or USB save.
  bool owned_ = false; // Only this instance may release a slot it acquired.
  uint32_t startedMs_ = 0; // Start at admission, excluding retries waiting for the slot.
 public:
  static std::atomic<uint32_t> completed, lastMs, longestMs; // Publish successful save timings without touching the card in Health.
  SettingsSaveSlot() = default; // Construct without acquiring so a background caller can wait without holding storage.
  SettingsSaveSlot(const SettingsSaveSlot &) = delete; // Never duplicate ownership of the atomic save slot.
  SettingsSaveSlot &operator=(const SettingsSaveSlot &) = delete; // Keep the original owner's lifetime explicit.
  ~SettingsSaveSlot() { release(); } // Release on every normal or early return.
  bool acquire() { // Claim the existing serialization bit without blocking the control task.
    if (owned_) return true; // Keep repeated admission by the same owner harmless.
    bool expected = false; owned_ = settingsFullSaveBusy.compare_exchange_strong(expected, true, std::memory_order_acq_rel); // Preserve the existing nonblocking admission.
    if (owned_) startedMs_ = millis(); // Repeated acquire by the same owner does not restart the clock.
    return owned_; // Keep the existing busy result.
  }
  bool measured(bool saved) const { // Include capture, validation, both verified writes and live confirmation.
    if (saved && owned_) { // Leave the most recent verified duration untouched on rejection or failed storage.
      const uint32_t elapsed = static_cast<uint32_t>(millis()) - startedMs_; // Remain valid across uptime rollover.
      lastMs.store(elapsed, std::memory_order_relaxed); // The shared save slot allows only one writer.
      if (elapsed > longestMs.load(std::memory_order_relaxed)) longestMs.store(elapsed, std::memory_order_relaxed); // Keep a per-boot high-water mark.
      completed.fetch_add(1, std::memory_order_release); // Publish after the first real durations exist.
    } // No additional file, control lock or timer task.
    return saved; // Forward the original result unchanged.
  }
  void release() { if (owned_) { settingsFullSaveBusy.store(false, std::memory_order_release); owned_ = false; } } // Never clear another owner's transaction.
};
std::atomic<uint32_t> SettingsSaveSlot::completed{0}, SettingsSaveSlot::lastMs{0}, SettingsSaveSlot::longestMs{0}; // Retain only three counters for this boot.
bool settingsStoragePriority() { // Cross-task read; no blocking lock or mutable journal access.
  return webSettingsWritePending.load(std::memory_order_acquire) || settingsFullSaveBusy.load(std::memory_order_acquire);
}
static SettingsInitialMigration *settingsInterruptedSave = nullptr; // Retain one unresolved transaction owner shared by ordinary and pairing saves.
static bool settingsSaveJournalReady(String &error) { // Preserve incomplete stages across all callers of the same journal.
  if (settingsInterruptedSave || settingsJournal.recoveryOnly() || settingsJournal.preparationActive()) { error = "The previous settings save needs recovery or is still active."; return false; } // Never replace unresolved evidence.
  if (settingsPrivateEditPending()) { error = "Another settings change is in progress."; return false; } // Leave a network-tested private candidate intact.
  return true; // The caller still owns admission and the appropriate control boundary.
}
class SettingsSnapshotSave { // One complete snapshot transaction for ordinary and pairing updates; prepared policy edits retain their existing safety exchange.
 public:
  static bool run(String &error, bool confirmedWifiChange, uint32_t lockWaitMs, const IPhonePairingSettingsRecord *record, const ChargerSelection *choice=nullptr) { // Caller holds SettingsSaveSlot and no control lock.
    if (!settingsSaveJournalReady(error)) return false; // Preserve pending or interrupted transactions.
    if (!settingsHasUnifiedGeneration() || (stateMutex && xSemaphoreGetMutexHolder(stateMutex) == xTaskGetCurrentTaskHandle())) { error = "Settings storage is not ready to save."; return false; } // Keep SD I/O outside the control owner.
    SettingsInitialMigration *save = SettingsInitialMigration::create(); if (!save) { error = record ? "Not enough memory to save the iPhone pairing record." : "Not enough memory to save settings."; return false; } // Use the existing external-memory snapshot owner.
    if(choice)save->selection=*choice; // Retain a value copy for every commit-time live comparison.
    const bool saved = save->prepare(error, confirmedWifiChange, record, lockWaitMs) && save->commit(error); // Stage and verify the same authoritative settings file.
    if (!saved && !save->cancel()) { settingsInterruptedSave = save; if (record) error = "The pairing record save was interrupted; recovery is required."; return false; } // Preserve staged evidence rather than erase an interrupted save.
    if (!SettingsInitialMigration::destroy(save)) { settingsInterruptedSave = save; error = record ? "The pairing record save needs recovery." : "The settings save needs recovery."; return false; } // Retain an unresolved transaction owner.
    return saved; // A completed readback is the only success result.
  }
};
static bool saveCurrentSettingsWithOwnership(String &error, bool confirmedWifiChange, uint32_t lockWaitMs = 5000) { // Preserve the existing bounded caller-specific control wait.
  return SettingsSnapshotSave::run(error, confirmedWifiChange, lockWaitMs, nullptr); // Ordinary and marker saves use the same snapshot path as pairing.
}

bool saveCurrentSettingsToCard(String &error, bool confirmedWifiChange) { // Acquire one common save slot before capturing settings.
  SettingsSaveSlot slot; if (!slot.acquire()) { error = "Another settings save is in progress."; return false; } // Keep the existing busy result used by the network retry path.
  return slot.measured(saveCurrentSettingsWithOwnership(error, confirmedWifiChange)); // Release the slot after publication or failure.
}

enum class SettingsUsbHostMarkerSaveStatus : uint8_t { IDLE = 0, PENDING = 1, SUCCESS = 2, FAILED = 3, BUSY = 4 }; // Expose nonblocking marker persistence without confusing queue acceptance with SD durability.
static std::atomic<uint8_t> settingsUsbHostMarkerSaveState{static_cast<uint8_t>(SettingsUsbHostMarkerSaveStatus::IDLE)}; // Allow one marker transaction and reject duplicate writes while it is pending.
static std::atomic<bool> settingsUsbHostMarkerWorkerStarted{false}; // Serialize lazy worker creation.
static std::atomic<uint32_t> settingsUsbHostMarkerStackFree{0}; // Retain the worker's measured minimum free stack after it finishes.
static std::atomic<uint8_t> settingsUsbHostMarkerPhase{0}; // Publish the bounded progress phase without blocking control or HTTP.
static constexpr size_t SETTINGS_USB_MARKER_STACK_BYTES = 8192; // Keep admission checks and the external SD worker stack size identical.
static TaskHandle_t settingsUsbHostMarkerWorkerHandle = nullptr; // Retain the task that performs the existing complete settings transaction.
static bool settingsUsbHostMarkerPrevious = false; // Retain the prior live marker for rollback after a failed transaction.
static bool settingsUsbHostMarkerDesired = false; // Retain the one queued marker value owned by the worker.
static char settingsUsbHostMarkerError[160]{}; // Retain bounded non-secret failure text for polling.

static void settingsUsbHostMarkerSetError(const char *error) { // Publish only a bounded storage failure description.
  strlcpy(settingsUsbHostMarkerError, error ? error : "USB host recovery marker save failed.", sizeof(settingsUsbHostMarkerError)); // Replace stale text without exposing settings credentials.
}

static void settingsUsbHostMarkerRestorePrevious() { // Roll back the live projection only when the failed worker still owns the queued value.
  bool expected = settingsUsbHostMarkerDesired; settingsUsbHostStartPending.compare_exchange_strong(expected, settingsUsbHostMarkerPrevious, std::memory_order_acq_rel); // Restore the prior atomic value while this worker exclusively owns the save slot.
}

static void settingsUsbHostMarkerWorker(void *) { // Perform the complete SD settings transaction outside the USB/state owner.
  ulTaskNotifyTake(pdTRUE, portMAX_DELAY); // Wait until the caller has published the complete marker request.
  markCommissioningAction("usb-marker-worker-start"); settingsUsbHostMarkerPhase.store(1, std::memory_order_release); // Retain the first worker phase across a watchdog reset.
  uint8_t expected = static_cast<uint8_t>(SettingsUsbHostMarkerSaveStatus::PENDING); if (settingsUsbHostMarkerSaveState.compare_exchange_strong(expected, static_cast<uint8_t>(SettingsUsbHostMarkerSaveStatus::BUSY), std::memory_order_acq_rel)) { // Claim only the one accepted job.
    SettingsSaveSlot slot; // Reuse the same admission and cleanup as the HTTP and ordinary save callers.
    for (;;) { // Preserve the marker worker's existing wait without owning the control or SD lock.
      if (!settingsPrivateEditPending() && slot.acquire()) { if (!settingsPrivateEditPending()) break; slot.release(); } // Recheck the private edit after claiming the shared slot.
      vTaskDelay(pdMS_TO_TICKS(250)); // Wait for the active save or network trial without spinning.
    }
    markCommissioningAction("usb-marker-save-start"); settingsUsbHostMarkerPhase.store(2, std::memory_order_release); // Separate job admission from the full settings transaction.
    String error; bool saved = false, markerApplied = false; if (stateMutex && xSemaphoreTakeRecursive(stateMutex, pdMS_TO_TICKS(2000)) == pdTRUE) { settingsUsbHostMarkerPrevious = settingsUsbHostStartPending.load(std::memory_order_acquire); settingsUsbHostStartPending.store(settingsUsbHostMarkerDesired, std::memory_order_release); markerApplied = true; xSemaphoreGiveRecursive(stateMutex); saved = saveCurrentSettingsWithOwnership(error, false, 2000); } else error = "Control state is busy; USB host startup remains held."; // Allow normal control passes to finish throughout this bounded background save.
    if (!saved && markerApplied) settingsUsbHostMarkerRestorePrevious(); else if (saved) settingsUsbHostMarkerPresent.store(true, std::memory_order_release); // Roll back only a candidate actually applied by this worker and remember a confirmed SD marker.
    slot.measured(saved); // Exclude queue time from the verified marker-save duration.
    slot.release(); // Publish completion only after releasing the shared save admission.
    if (!saved) settingsUsbHostMarkerSetError(error.c_str()); else settingsUsbHostMarkerError[0] = 0; // Preserve a bounded result without exposing settings values.
    settingsUsbHostMarkerStackFree.store(uxTaskGetStackHighWaterMark(nullptr), std::memory_order_release); settingsUsbHostMarkerPhase.store(3, std::memory_order_release); markCommissioningAction(saved ? "usb-marker-saved" : "usb-marker-save-failed"); // Capture actual stack margin and terminal phase before releasing this task.
    settingsUsbHostMarkerSaveState.store(static_cast<uint8_t>(saved ? SettingsUsbHostMarkerSaveStatus::SUCCESS : SettingsUsbHostMarkerSaveStatus::FAILED), std::memory_order_release); // Publish completion only after the transaction and rollback finish.
  } else { settingsUsbHostMarkerSetError("USB marker job was not pending."); settingsUsbHostMarkerSaveState.store(static_cast<uint8_t>(SettingsUsbHostMarkerSaveStatus::FAILED), std::memory_order_release); } // Report an impossible stale wakeup rather than leaving a permanent pending state.
  vTaskSuspend(nullptr); // Let the USB owner delete this finished task and reclaim its internal stack safely.
}

static bool settingsUsbHostMarkerEnsureWorker() { // Create one worker lazily without requiring a new startup module.
  if (settingsUsbHostMarkerWorkerStarted.load(std::memory_order_acquire)) return settingsUsbHostMarkerWorkerHandle != nullptr; // Reuse the existing task when already created.
  bool expected = false; if (!settingsUsbHostMarkerWorkerStarted.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) return settingsUsbHostMarkerWorkerHandle != nullptr; // Allow only one creator through the race.
  settingsUsbHostMarkerStackFree.store(0, std::memory_order_release); settingsUsbHostMarkerPhase.store(0, std::memory_order_release); // Reset only measurements for the newly requested job.
  const BaseType_t created = xTaskCreatePinnedToCoreWithCaps(settingsUsbHostMarkerWorker, "usb_marker", SETTINGS_USB_MARKER_STACK_BYTES, nullptr, 1, &settingsUsbHostMarkerWorkerHandle, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); if (created != pdPASS) { settingsUsbHostMarkerWorkerHandle = nullptr; settingsUsbHostMarkerWorkerStarted.store(false, std::memory_order_release); return false; } // The unified settings transaction uses SD and explicitly internal DMA sector buffers, not SPI flash writes.
  return true; // The task now waits for an explicit marker submission.
}

bool usbHostStartupMarkerPending() { return settingsUsbHostStartPending.load(std::memory_order_acquire); } // Return the marker loaded with the active SD settings generation.
bool usbHostStartupMarkerPresent() { return settingsUsbHostMarkerPresent.load(std::memory_order_acquire); } // Permit the host owner to migrate an older read-only NVS hold only when the SD key was absent.
uint32_t usbHostMarkerWorkerStackFree() { return settingsUsbHostMarkerStackFree.load(std::memory_order_acquire); } // Report measured minimum spare worker stack without exposing settings.
uint8_t usbHostMarkerWorkerPhase() { return settingsUsbHostMarkerPhase.load(std::memory_order_acquire); } // Report only bounded recovery-worker progress.
bool usbHostMarkerWorkerMemoryAvailable() { return heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) >= SETTINGS_USB_MARKER_STACK_BYTES; } // Avoid a known-doomed external worker-stack allocation without consuming internal DMA memory.
bool usbHostMarkerRecoveryBlocked() { return settingsJournal.recoveryOnly(); } // Refuse repeated marker transactions while an interrupted settings publication needs recovery.

bool submitUsbHostStartupMarkerSave(bool pending) { // Queue one marker replacement while preserving the caller's nonblocking USB path.
  if (!stateMutex) return false; // Require the established control boundary to exist before changing the live projection.
  bool tookMutex = false; if (xSemaphoreGetMutexHolder(stateMutex) != xTaskGetCurrentTaskHandle()) { if (xSemaphoreTakeRecursive(stateMutex, pdMS_TO_TICKS(25)) != pdTRUE) return false; tookMutex = true; } // Accept both the state owner and a bounded external diagnostic caller.
  uint8_t expected = static_cast<uint8_t>(SettingsUsbHostMarkerSaveStatus::IDLE); if (!settingsUsbHostMarkerSaveState.compare_exchange_strong(expected, static_cast<uint8_t>(SettingsUsbHostMarkerSaveStatus::PENDING), std::memory_order_acq_rel)) { if (tookMutex) xSemaphoreGiveRecursive(stateMutex); return false; } // Reject duplicate submissions and unconsumed terminal results.
  settingsUsbHostMarkerDesired = pending; // Retain the requested value without changing live settings while another save owns them.
  const bool workerReady = settingsUsbHostMarkerEnsureWorker(); if (!workerReady) { settingsUsbHostMarkerSetError("USB host recovery marker worker is unavailable."); settingsUsbHostMarkerSaveState.store(static_cast<uint8_t>(SettingsUsbHostMarkerSaveStatus::FAILED), std::memory_order_release); } else xTaskNotifyGive(settingsUsbHostMarkerWorkerHandle); // Wake the worker only after the complete desired value is owned.
  if (tookMutex) xSemaphoreGiveRecursive(stateMutex); // Release an externally acquired state boundary before returning.
  return workerReady; // Report queue acceptance separately from durable success, which the caller must poll.
}

SettingsUsbHostMarkerSaveStatus pollUsbHostStartupMarkerSave(String *error) { // Return marker persistence progress without blocking the USB owner.
  const auto raw = static_cast<SettingsUsbHostMarkerSaveStatus>(settingsUsbHostMarkerSaveState.load(std::memory_order_acquire)); const auto result = raw == SettingsUsbHostMarkerSaveStatus::BUSY ? SettingsUsbHostMarkerSaveStatus::PENDING : raw; if ((result == SettingsUsbHostMarkerSaveStatus::SUCCESS || result == SettingsUsbHostMarkerSaveStatus::FAILED) && settingsUsbHostMarkerWorkerHandle && eTaskGetState(settingsUsbHostMarkerWorkerHandle) != eSuspended) return SettingsUsbHostMarkerSaveStatus::PENDING; // Do not delete a worker until it has suspended after publishing its result.
  if ((result == SettingsUsbHostMarkerSaveStatus::SUCCESS || result == SettingsUsbHostMarkerSaveStatus::FAILED) && settingsUsbHostMarkerWorkerHandle) { vTaskDeleteWithCaps(settingsUsbHostMarkerWorkerHandle); settingsUsbHostMarkerWorkerHandle = nullptr; settingsUsbHostMarkerWorkerStarted.store(false, std::memory_order_release); } // Reclaim the internal stack before another settings or USB operation starts.
  if (error) *error = result == SettingsUsbHostMarkerSaveStatus::FAILED ? settingsUsbHostMarkerError : ""; // Read worker text only after its release-published terminal result.
  if (result == SettingsUsbHostMarkerSaveStatus::SUCCESS || result == SettingsUsbHostMarkerSaveStatus::FAILED) settingsUsbHostMarkerSaveState.store(static_cast<uint8_t>(SettingsUsbHostMarkerSaveStatus::IDLE), std::memory_order_release); // Consume one terminal result before permitting another marker save.
  return result; // Keep the USB owner in its existing recovery state until SUCCESS or FAILED is observed.
}

bool saveIPhonePairingRecordToSettings(const IPhonePairingSettingsRecord &record, String &error) { // Replace or remove one pairing record through the common transaction.
  SettingsSaveSlot slot; if (!slot.acquire()) { error = "Another settings save is in progress."; return false; } // Share the ordinary and marker admission boundary.
  return slot.measured(SettingsSnapshotSave::run(error, false, 25, &record)); // Preserve the pairing caller's original bounded control-state wait.
}

bool iphonePairingRecordMatchesUsbUdid(const char *udid, size_t udidBytes) { // Permit pairing use only when the live USB identity matches the saved record under the state boundary.
  if (!udid || !udidBytes || udidBytes >= IPhonePairingSettingsRecord::IDENTITY_MAX || !stateMutex || xSemaphoreGetMutexHolder(stateMutex) != xTaskGetCurrentTaskHandle()) return false; // Require a caller-owned bounded USB identity and the existing control mutex.
  return iphonePairingSettings.present && strlen(iphonePairingSettings.deviceUdid) == udidBytes && memcmp(iphonePairingSettings.deviceUdid, udid, udidBytes) == 0; // Reject absent or different-phone records without logging or fallback.
}
bool migrateLegacySettingsToCard(String &error) { // Publish one explicit first generation from the already running legacy installation.
  static SettingsInitialMigration *interrupted = nullptr; // Retain one staged owner when publication needs recovery.
  if (settingsHasUnifiedGeneration()) { error = "Settings already use the card generation."; return false; } // Reject a repeated initial migration.
  if (interrupted) { error = "Settings migration needs recovery."; return false; } // Never replace unresolved staged bytes with a later request.
  if (!settingsStartupRecoveryHold || !sdCardOnline || !wifiOnline) { error = "Legacy settings migration is not available outside settings recovery."; return false; } // Keep absence from selecting legacy settings except through the deliberate recovery hold and both required paths.
  if (!configurationLoadCompleted) { // Load legacy NVS only for this authenticated recovery action.
    WifiProfileJournal::Profile confirmed{}; bool present = false; const bool profileRead = WifiProfileJournal::readStableForMigration(confirmed, present); // Read the newer committed phone profile before taking the control lock.
    if (!profileRead) { mbedtls_platform_zeroize(&confirmed, sizeof(confirmed)); error = "Saved Wi-Fi settings are unavailable."; return false; } // Preserve the current connection when the card profile cannot be checked.
    if (!stateMutex || xSemaphoreTakeRecursive(stateMutex, pdMS_TO_TICKS(25)) != pdTRUE) { mbedtls_platform_zeroize(&confirmed, sizeof(confirmed)); error = "Control state is busy. Try again."; return false; } // Bound the recovery request's wait and erase the temporary profile on failure.
    loadConfiguration(); // Decode legacy settings into memory without starting control modes, transports or physical outputs.
    if (present) { savedHotspot = confirmed.ap; pendingHotspot = confirmed.ap; strlcpy(controllerConfig.wifiSsid, confirmed.name, sizeof(controllerConfig.wifiSsid)); strlcpy(controllerConfig.wifiPassword, confirmed.password, sizeof(controllerConfig.wifiPassword)); } // Preserve the card's confirmed radio role and phone credentials over older NVS values.
    const bool loaded = configurationLoadCompleted; // Accept the legacy source only when its existing loader completed successfully.
    xSemaphoreGiveRecursive(stateMutex); // Release the state boundary before the established capture and publication machinery runs.
    mbedtls_platform_zeroize(&confirmed, sizeof(confirmed)); // Erase the temporary phone credentials after copying them into the running configuration.
    if (!loaded) { error = "Legacy settings could not be loaded."; return false; } // Keep controls held when the legacy source is unavailable or invalid.
  }
  SettingsInitialMigration *migration = SettingsInitialMigration::create(); // Allocate the established migration owner in external memory.
  if (!migration) { error = "Not enough memory to migrate settings."; return false; } // Leave the legacy installation untouched when allocation fails.
  const bool saved = migration->prepare(error) && migration->commit(error); // Reuse capture, validation, guarded publication and live activation.
  if (!saved && !migration->cancel()) { interrupted = migration; error = "Settings migration was interrupted; recovery is required."; return false; } // Preserve staged recovery data if publication cannot be cancelled.
  if (!SettingsInitialMigration::destroy(migration)) { interrupted = migration; error = "Settings migration needs recovery."; return false; } // Retain any unresolved owner rather than discarding staged bytes.
  if (!saved) return false; // Report the measured migration failure without claiming persistence.
  return true; // The card generation and live activation were both confirmed by the existing machinery.
}
void serviceInitialSettingsMigration() { // Keep first migration explicit; network readiness alone must never publish legacy settings.
  return; // The authenticated private endpoint invokes migrateLegacySettingsToCard after owner confirmation.
}
String settingsStorageHealthJson() { // Explain the current settings source without exposing its contents.
  const uint32_t saves = SettingsSaveSlot::completed.load(std::memory_order_acquire); // No save since boot is different from a zero-millisecond save.
  const uint32_t generation = settingsJournal.reportedGeneration(); // Read the last verified generation without blocking on storage.
  const SettingsJournal::RecoveryState recovery = settingsJournal.recoveryState(); // Read the current recovery status atomically.
  const bool quarantined = settingsRecoveryFilesystemQuarantined.load(std::memory_order_acquire), active = generation && settingsActiveGeneration() == generation && !settingsStartupRecoveryHold; // Do not report controls active when only the recovery network was restored.
  const char *state = recovery == SettingsJournal::RecoveryState::INCONSISTENT || quarantined ? "Settings save interrupted; recovery required" : "Internal storage"; // Report partial publication or a quarantined recovery mount without claiming a loaded copy.
  if (generation) { // Report card or recovery state only after a generation has actually loaded.
    switch (recovery) { // Translate diagnostic state into concise human-readable text.
      case SettingsJournal::RecoveryState::CARD_MISSING: state = "Memory card unavailable; using recovery settings"; break; // Only the internal copy is available.
      case SettingsJournal::RecoveryState::CARD_INVALID: state = "Memory card settings unreadable; using recovery settings"; break; // Preserve the invalid card file for diagnosis.
      case SettingsJournal::RecoveryState::INCONSISTENT: state = "Settings save interrupted; recovery required"; break; // Avoid presenting an unresolved mismatch as a successful save.
      default: state = "Memory card"; break; // A verified card generation is active.
    }
  }
  if (settingsStartupRecoveryHold && !generation) state = "Settings file unavailable; explicit migration or recovery required"; // Expose an empty startup hold without claiming that legacy settings were loaded.
  if (generation && !active && recovery != SettingsJournal::RecoveryState::INCONSISTENT) state = settingsJournal.recoveryOnly() ? "Recovery settings not active" : "Saved settings not active"; if (quarantined) state = "Recovery storage unavailable; restart required"; // Distinguish loaded but unapplied settings from a failed recovery mount.
  return String("{\"state\":\"") + state + "\",\"generation\":" + (generation ? String(generation) : String("null")) + ",\"settings_active\":" + (active ? "true" : "false") + ",\"recovery_mounted\":" + (settingsStoragePreparationStarted ? (settingsRecoveryFilesystemOnline && !quarantined ? "true" : "false") : "null") + ",\"recovery_quarantined\":" + (quarantined ? "true" : "false") + ",\"recovery_only\":" + (settingsJournal.recoveryOnly() ? "true" : "false") + ",\"change_prepared\":" + (settingsJournal.preparationActive() ? "true" : "false") +
      ",\"verified_save_count\":" + saves + ",\"last_verified_save_ms\":" + (saves ? String(SettingsSaveSlot::lastMs.load()) : String("null")) + // Avoid inventing a measurement after reboot.
      ",\"max_verified_save_ms\":" + (saves ? String(SettingsSaveSlot::longestMs.load()) : String("null")) + // Keep the prior shared-save outcome independent of this timing.
      ",\"last_shared_save_ok\":" + (configurationSaveAttempted ? (registryLastWriteOk ? "true" : "false") : "null") + ",\"last_shared_save_error\":\"" + jsonEscape(configurationSaveFailure) + "\"}"; // Return bounded source and recovery availability without exposing settings.
}
class SolsticeLogStorage {
 public:
  bool fallbackMounted = false;
  uint32_t historyGeneration() const { return historyGeneration_; }
  void noteHistoryChange() { if (++historyGeneration_ == 0) ++historyGeneration_; }
  void markSdCardOffline() { // Marshal SD teardown to the loop; callbacks must not close the loop-owned History handle.
    sdFailurePending_.store(true, std::memory_order_release);
  }
  bool servicePendingSdFailure() { // End SDMMC only from the serialized controller loop after its active History slice has returned.
    if (!sdFailurePending_.load(std::memory_order_acquire)) return false;
    if (!sdCardOnline) { sdFailurePending_.store(false, std::memory_order_release); return false; }
    closeTrendHistoryFileForStorageChange(); // Close the scanner's handle before SDMMC is ended; keep its prefetched reader state for the generation restart.
    noteHistoryChange(); // Invalidate a scanner whose removable medium failed during a slice.
    sdCardOnline = false; // Stop publishing the card as active storage after the measured operation failure.
    sdCardBytes = 0; // Do not expose capacity from a card that is no longer mounted.
    nextSdRetryMs = millis() + SD_RETRY_MS; // Let the board service retry after the current file operation has unwound.
    SD_MMC.end(); // Release the failed SDMMC session before the next mount attempt.
    sdFailurePending_.store(false, std::memory_order_release);
    return true;
  }
  bool fallbackAvailable() const { return fallbackMounted && !settingsRecoveryFilesystemQuarantined.load(std::memory_order_acquire); } // Suppress fallback access after an ambiguous internal storage failure.
  bool begin(bool) { if (settingsRecoveryFilesystemQuarantined.load(std::memory_order_acquire)) { fallbackMounted = false; return isMicroSd(); } fallbackMounted = settingsStoragePreparationStarted && settingsRecoveryFilesystemOnline ? true : ::LittleFS.begin(false); if (settingsStoragePreparationStarted) settingsRecoveryFilesystemOnline = fallbackMounted; return isMicroSd() || fallbackAvailable(); } // Always mount without formatting, reuse early recovery and keep an available card working during quarantine.
  File openCheckpoint(const char *path, const char *mode) {
    return fallbackAvailable() ? ::LittleFS.open(path, mode) : File(); // Never open a quarantined internal checkpoint.
  }
  bool commitCheckpoint(const char *temporary, const char *committed) {
    return fallbackAvailable() && ::LittleFS.rename(temporary, committed); // Never mutate a quarantined internal checkpoint.
  }
  size_t checkpointTotalBytes() { return fallbackAvailable() ? ::LittleFS.totalBytes() : 0; } // Hide capacity when the internal mount is quarantined.
  size_t checkpointUsedBytes() { return fallbackAvailable() ? ::LittleFS.usedBytes() : 0; } // Hide usage when the internal mount is quarantined.
  File open(const char *path, const char *mode) {
    if (isMicroSd()) {
      const bool createMissing = strcmp(mode, FILE_READ) != 0; // Allow append and write paths to create the first log file on a fresh card.
      File file = SD_MMC.open(path, mode, createMissing); // Preserve read-only history access while making new event files durable.
      if (file) return file;
      /* A first-run history read is allowed to miss because the bounded log
       * file does not exist yet. Only demote the card when a write/create
       * fails, or when an existing card file cannot be reopened. */
      if (strcmp(mode, FILE_READ) != 0 || SD_MMC.exists(path)) markSdCardOffline(); // Demote only a failed write or an existing file that could not be reopened.
    }
    return fallbackAvailable() ? ::LittleFS.open(path, mode) : File(); // Never fall back to a quarantined internal mount.
  }
  bool exists(const char *path) {
    if (isMicroSd() && SD_MMC.exists(path)) return true;
    return fallbackAvailable() && ::LittleFS.exists(path); // Do not inspect a quarantined fallback mount.
  }
  bool remove(const char *path) {
    HistoryStorageGuard storageGuard;
    if (!storageGuard.acquired()) { ++historyStorageLockFailures; return false; } // Leave every file untouched if the scanner currently owns its bounded slice.
    closeTrendHistoryFileForStorageChange(); // FAT file removal must not race an open History handle.
    if (isMicroSd() && SD_MMC.remove(path)) { noteHistoryChange(); return true; }
    if (fallbackAvailable() && ::LittleFS.remove(path)) { noteHistoryChange(); return true; } // Never delete from a quarantined fallback mount.
    return false;
  }
  bool rename(const char *from, const char *to) {
    HistoryStorageGuard storageGuard;
    if (!storageGuard.acquired()) { ++historyStorageLockFailures; return false; } // Leave every file untouched if the scanner currently owns its bounded slice.
    closeTrendHistoryFileForStorageChange(); // Close before an active current/archive path can change identity.
    if (isMicroSd() && SD_MMC.rename(from, to)) { noteHistoryChange(); return true; }
    if (fallbackAvailable() && ::LittleFS.rename(from, to)) { noteHistoryChange(); return true; } // Never rename within a quarantined fallback mount.
    return false;
  }
  uint64_t totalBytes() const { return isMicroSd() ? SD_MMC.totalBytes() : (fallbackAvailable() ? ::LittleFS.totalBytes() : 0); } // Report only usable storage capacity.
  uint64_t usedBytes() const { return isMicroSd() ? SD_MMC.usedBytes() : (fallbackAvailable() ? ::LittleFS.usedBytes() : 0); } // Report only usable storage consumption.
  bool isMicroSd() const { return sdCardOnline && !sdFailurePending_.load(std::memory_order_acquire); }
  // History must not silently substitute a same-named fallback file for a missing card file.
  File openCurrentReadOnly(const char *path) { return isMicroSd() ? SD_MMC.open(path, FILE_READ) : (fallbackAvailable() ? ::LittleFS.open(path, FILE_READ) : File()); } // Read only an available current storage source.
  bool currentExists(const char *path) { return isMicroSd() ? SD_MMC.exists(path) : (fallbackAvailable() && ::LittleFS.exists(path)); } // Avoid consulting a quarantined fallback.
  fs::FS *historyVolume(bool card) { // Select only an already mounted volume for a scoped recording reset.
    if (card) return isMicroSd() ? static_cast<fs::FS *>(&SD_MMC) : nullptr; // Require the active SD recording medium.
    return fallbackAvailable() ? static_cast<fs::FS *>(&::LittleFS) : nullptr; // Respect internal recovery quarantine.
  } // End of recording volume lookup.
  File openRoot() { return isMicroSd() ? SD_MMC.open("/") : (fallbackAvailable() ? ::LittleFS.open("/") : File()); } // Avoid opening a quarantined fallback directory.
  // Derived History metadata must not invalidate an active data-file snapshot.
  bool metadataExists(const char *path) { return isMicroSd() ? SD_MMC.exists(path) : (fallbackAvailable() && ::LittleFS.exists(path)); } // Do not inspect metadata on a quarantined fallback.
  bool metadataRemove(const char *path) { return isMicroSd() ? SD_MMC.remove(path) : (fallbackAvailable() && ::LittleFS.remove(path)); } // Do not mutate metadata on a quarantined fallback.
  bool metadataRename(const char *from, const char *to) { return isMicroSd() ? SD_MMC.rename(from, to) : (fallbackAvailable() && ::LittleFS.rename(from, to)); } // Do not rename metadata on a quarantined fallback.
  File metadataOpen(const char *path, const char *mode, bool createMissing = true) {
    return isMicroSd() ? SD_MMC.open(path, mode, createMissing) : (fallbackAvailable() ? ::LittleFS.open(path, mode) : File()); // Keep metadata off a quarantined fallback.
  }
  const char *type() const { return isMicroSd() ? "microSD" : (fallbackAvailable() ? "LittleFS fallback" : "unavailable"); } // Report only a usable active storage source.
 private:
  std::atomic<uint32_t> historyGeneration_{1}; // A request may compare its captured generation after releasing the control lock.
  std::atomic<bool> sdFailurePending_{false};
};
static SolsticeLogStorage solsticeLogStorage;
#define LittleFS solsticeLogStorage

// Recovery snapshot for the owner-approved device-record compaction. It holds
// private settings, so it stays on the owner's card, outside History exports.
static uint32_t configurationBackupHash(uint32_t hash,const uint8_t *bytes,size_t length) {
  for (size_t i=0;i<length;++i) { hash^=bytes[i]; hash*=16777619UL; }
  return hash;
}

static const char *chargerPresetBackupPath(uint8_t slot) {
  if (slot == 1) return "/.solstice-private/charger-preset-a.bin";
  if (slot == 2) return "/.solstice-private/charger-preset-b.bin";
  return nullptr;
}

bool readChargerPresetBackup(uint8_t slot, void *data, size_t size, uint32_t &hash) {
  const char *path = chargerPresetBackupPath(slot);
  HistoryStorageGuard guard;
  if (!path || !data || !size || !guard.acquired() || !sdCardOnline || cardMaintenanceBlocksWrites()) return false;
  File file = SD_MMC.open(path, FILE_READ);
  if (!file || file.size() != size || file.read(static_cast<uint8_t *>(data), size) != size) return false;
  hash = configurationBackupHash(2166136261UL, static_cast<const uint8_t *>(data), size);
  return true;
}

bool writeChargerPresetBackup(uint8_t slot, const void *data, size_t size, uint32_t &hash) {
  const char *path = chargerPresetBackupPath(slot);
  uint8_t verified[128];
  HistoryStorageGuard guard;
  if (!path || !data || !size || size > sizeof(verified) || !guard.acquired() ||
      !sdCardOnline || cardMaintenanceBlocksWrites()) return false;
  const char *directory = "/.solstice-private";
  if (!SD_MMC.exists(directory) && !SD_MMC.mkdir(directory)) return false;
  File file = SD_MMC.open(path, FILE_WRITE);
  if (!file || file.write(static_cast<const uint8_t *>(data), size) != size) return false;
  file.flush();
  file.close();
  return readChargerPresetBackup(slot, verified, size, hash) && !memcmp(verified, data, size);
}

bool backupConfigurationBeforeCompactMigration(String &error) {
  if (!sdCardOnline || cardMaintenanceBlocksWrites()) { error="Memory card is unavailable for configuration backup"; return false; }
  HistoryStorageGuard guard;
  if (!guard.acquired()) { error="Configuration backup storage is busy"; return false; }
  const esp_partition_t *partition=esp_partition_find_first(ESP_PARTITION_TYPE_DATA,ESP_PARTITION_SUBTYPE_DATA_NVS,"nvs");
  if (!partition) { error="NVS partition not found"; return false; }
  // Diagnostics intentionally permits root files only; keep private NVS bytes
  // in a directory so that API cannot export credentials without authentication.
  static constexpr const char *directory="/.solstice-private";
  if (!SD_MMC.exists(directory) && !SD_MMC.mkdir(directory)) { error="Cannot create private configuration backup directory"; return false; }
  static constexpr const char *path="/.solstice-private/nvs-before-compact-v3.bin";
  static constexpr const char *temporary="/.solstice-private/nvs-before-compact-v3.tmp";
  // Four little-endian uint32 values: magic, flash offset, byte length, FNV-1a.
  const uint32_t magic=0x33564e53UL;
  auto verify=[&](const char *filename,bool compareFlash) {
    File file=SD_MMC.open(filename,FILE_READ);
    uint32_t header[4]{};
    if (!file || file.read(reinterpret_cast<uint8_t *>(header),sizeof(header))!=sizeof(header) ||
        header[0]!=magic || header[1]!=partition->address || header[2]!=partition->size ||
        file.size()!=sizeof(header)+header[2]) { if(file)file.close(); return false; }
    uint8_t bytes[512],original[512]; uint32_t hash=2166136261UL;
    for(size_t offset=0;offset<header[2];) {
      const size_t count=min(sizeof(bytes),static_cast<size_t>(header[2])-offset);
      if(file.read(bytes,count)!=count || (compareFlash &&
          (esp_partition_read(partition,offset,original,count)!=ESP_OK || memcmp(bytes,original,count)))) { file.close(); return false; }
      hash=configurationBackupHash(hash,bytes,count); offset+=count;
    }
    file.close(); return hash==header[3];
  };
  if (SD_MMC.exists(path)) {
    if (verify(path,false)) return true; // Never overwrite the original recovery copy.
    error="Existing configuration backup failed verification; original retained"; return false;
  }
  File file=SD_MMC.open(temporary,FILE_WRITE);
  if (!file) { error="Cannot create configuration backup"; return false; }
  uint32_t header[4]={magic,partition->address,partition->size,2166136261UL};
  bool ok=file.write(reinterpret_cast<const uint8_t *>(header),sizeof(header))==sizeof(header);
  uint8_t bytes[512];
  for(size_t offset=0;ok && offset<partition->size;) {
    const size_t count=min(sizeof(bytes),static_cast<size_t>(partition->size)-offset);
    ok=esp_partition_read(partition,offset,bytes,count)==ESP_OK && file.write(bytes,count)==count;
    if(ok)header[3]=configurationBackupHash(header[3],bytes,count);
    offset+=count;
  }
  ok=ok && file.seek(0) && file.write(reinterpret_cast<const uint8_t *>(header),sizeof(header))==sizeof(header);
  file.flush(); file.close();
  if (!ok || !verify(temporary,true)) { error="Configuration backup write/readback failed; NVS unchanged"; return false; }
  if (!SD_MMC.rename(temporary,path) || !verify(path,false)) { error="Configuration backup commit failed; NVS unchanged"; return false; }
  logEvent("info","configuration","Verified pre-compaction NVS backup retained on memory card");
  return true;
}

// History indexes are derived metadata.  Keep their names paired with the
// trend CSV that owns them without exposing them to the retained-data
// enumerator or changing the storage generation when only metadata changes.
static bool trendHistoryIndexPathForData(const char *dataPath, char *indexPath, size_t capacity) {
  if (!dataPath || !indexPath || capacity < 2) return false;
  String path(dataPath);
  if (path == "/trends.csv") path = "/trends.idx";
  else if (path == "/trends.1.csv") path = "/trends.1.idx";
  else if (path.startsWith("/archive-") && path.endsWith("-trends.csv")) {
    path.remove(path.length() - 4);
    path += ".idx";
  } else return false;
  if (path.length() + 1 > capacity) return false;
  strlcpy(indexPath, path.c_str(), capacity);
  return true;
}

static uint32_t verifiedTrendDataEnd=0, verifiedTrendIndexEnd=0, verifiedTrendGeneration=0; // Only the storage owner may reuse a checked active-index prefix.
static std::atomic<uint32_t> trendIndexScans{0}, trendIndexReuses{0}; // Distinguish full validation and constant-cost consecutive appends.
static void invalidateActiveTrendIndex(const char *path) { if (path && !strcmp(path,"/trends.idx")) verifiedTrendIndexEnd=0; } // All active-index replacements invalidate the prior proof.
static bool rawTrendHistoryMetadataExists(const char *path) {
  if (!path) return false;
  return solsticeLogStorage.metadataExists(path);
}

static bool rawTrendHistoryMetadataRemove(const char *path) {
  if (!path) return false;
  invalidateActiveTrendIndex(path); return solsticeLogStorage.metadataRemove(path); // A removal ends the cached active-file identity.
}

static bool rawTrendHistoryMetadataRename(const char *from, const char *to) {
  if (!from || !to) return false;
  invalidateActiveTrendIndex(from); invalidateActiveTrendIndex(to); return solsticeLogStorage.metadataRename(from,to); // Either rename endpoint may replace the active index.
}

static File openTrendHistoryMetadataForWrite(const char *path, const char *mode) {
  if (!path || !mode) return File();
  if (strcmp(mode,FILE_APPEND)) invalidateActiveTrendIndex(path); // Truncation or replacement invalidates previous contents.
  return solsticeLogStorage.metadataOpen(path, mode, true);
}

static void removeTrendFastHistoryForDataPath(const char *dataPath) { // Remove only derived compressed files paired with one verified History CSV.
  char indexPath[64]; if (!trendHistoryIndexPathForData(dataPath, indexPath, sizeof(indexPath))) return; // Reject paths outside the existing History naming rules.
  String stem(indexPath); stem.remove(stem.length() - 4); // Derive the common base from the validated index name.
  for (const char *suffix : {".plot", ".plot.tmp", ".cblk", ".cdir", ".cseal", ".cblk.tmp", ".cdir.tmp", ".cseal.tmp"}) { const String path = stem + suffix; rawTrendHistoryMetadataRemove(path.c_str()); } // Remove only this segment's advisory files and unfinished temporary files.
}

static void removeTrendHistoryIndexForDataPath(const char *dataPath) {
  char indexPath[64];
  if (trendHistoryIndexPathForData(dataPath, indexPath, sizeof(indexPath))) {
    rawTrendHistoryMetadataRemove(indexPath);
    if (!strncmp(dataPath,"/archive-",9)) {
      strcpy(strrchr(indexPath,'.'),".rng");
      rawTrendHistoryMetadataRemove(indexPath);
    }
    removeTrendFastHistoryForDataPath(dataPath); // Keep compressed-derived files paired with the segment being removed.
  }
}

static bool moveTrendHistoryIndexForRotation(const char *dataPath, const char *rotatedDataPath) {
  char sourceIndex[64], targetIndex[64];
  if (!trendHistoryIndexPathForData(dataPath, sourceIndex, sizeof(sourceIndex)) ||
      !trendHistoryIndexPathForData(rotatedDataPath, targetIndex, sizeof(targetIndex)) ||
      !rawTrendHistoryMetadataExists(sourceIndex)) return false;
  rawTrendHistoryMetadataRemove(targetIndex);
  if (rawTrendHistoryMetadataRename(sourceIndex, targetIndex)) return true;
  // A current index pointing at a file that is about to change is unsafe.
  rawTrendHistoryMetadataRemove(sourceIndex);
  return false;
}

static void restoreTrendHistoryIndexAfterFailedRotation(const char *dataPath, const char *rotatedDataPath) {
  char sourceIndex[64], targetIndex[64];
  if (!trendHistoryIndexPathForData(dataPath, sourceIndex, sizeof(sourceIndex)) ||
      !trendHistoryIndexPathForData(rotatedDataPath, targetIndex, sizeof(targetIndex))) return;
  if (!rawTrendHistoryMetadataExists(targetIndex)) return;
  rawTrendHistoryMetadataRemove(sourceIndex);
  rawTrendHistoryMetadataRename(targetIndex, sourceIndex);
}

static std::vector<String> retainedDailyPaths; // Use the startup inventory for daily charts without opening every unrelated card file again.
static uint32_t retainedDailyGeneration = 0; // Drop the saved names after rotation, restore or card replacement.
static std::vector<String> retainedTrendPaths; // Reuse only a checked startup traversal for the first History request.
static uint32_t retainedTrendGeneration = 0; // Bind the retained paths to the storage generation that was scanned.
static std::vector<String> archivedLogPaths(const char *stream = nullptr,bool *listed=nullptr) { // Enumerate retained card segments in their global creation order.
  std::vector<String> paths;
  if (listed) *listed=false;
  if (!solsticeLogStorage.isMicroSd()) return paths;
  File root = solsticeLogStorage.openRoot(); if (!root) return paths;
  for (File entry = root.openNextFile(); entry; entry = root.openNextFile()) {
    if (!entry.isDirectory()) {
      String path = entry.name(); if (!path.startsWith("/")) path = "/" + path;
      const bool archive = path.startsWith("/archive-") && (path.endsWith(".csv") || path.endsWith(".jsonl"));
      if (archive && (!stream || path.endsWith(String("-") + stream + (!strcmp(stream, "events") ? ".jsonl" : ".csv")))) paths.push_back(path);
    }
    entry.close();
  }
  root.close();
  if (listed) *listed=true;
  std::sort(paths.begin(), paths.end()); // Zero-padded global sequence makes lexical order chronological.
  return paths;
}

static void invalidateTrendHistoryIndexes() {
  std::vector<String> indexes;
  indexes.push_back("/trends.idx");
  indexes.push_back("/trends.1.idx");
  removeTrendFastHistoryForDataPath("/trends.csv"); removeTrendFastHistoryForDataPath("/trends.1.csv"); // Retire active and fallback compressed indexes after a restore.
  if (solsticeLogStorage.isMicroSd()) {
    File root = solsticeLogStorage.openRoot();
    if (root) {
      for (File entry = root.openNextFile(); entry; entry = root.openNextFile()) {
        if (!entry.isDirectory()) {
          String path = entry.name(); if (!path.startsWith("/")) path = "/" + path;
          if (path.startsWith("/archive-") && (path.endsWith("-trends.idx") || path.endsWith("-trends.rng") || path.endsWith("-trends.plot") || path.endsWith("-trends.cblk") || path.endsWith("-trends.cdir") || path.endsWith("-trends.cseal") || path.endsWith("-trends.cblk.tmp") || path.endsWith("-trends.cdir.tmp") || path.endsWith("-trends.cseal.tmp"))) indexes.push_back(path); // Invalidate all derived archive data and temporary files after a restore.
        }
        entry.close();
      }
      root.close();
    }
  }
  for (const String &path : indexes) rawTrendHistoryMetadataRemove(path.c_str());
}

static bool recoverArchiveSequenceAndTrendPaths() { // Collect archive IDs and trend names in one checked card traversal.
  if (!solsticeLogStorage.isMicroSd()) return false; // Do not publish removable-card paths when the card is unavailable.
  const uint32_t generation = solsticeLogStorage.historyGeneration(); // Reject the complete result if storage changes during this pass.
  DIR *root = opendir("/sdcard"); if (!root) return false; // Use the actual commissioned SDMMC mount and fall back when it cannot open.
  std::vector<uint32_t> eventIds; // Capture event segments without another directory walk.
  uint32_t highestSequence = logArchiveSequence; std::vector<String> paths, dailyPaths; bool complete = true; // Keep candidates private until the directory is fully read.
  for (;;) { // Distinguish the end of this directory from a FAT/VFS read error.
    errno = 0; struct dirent *entry = readdir(root); // Reset the error immediately before the next directory operation.
    if (!entry) { if (errno) complete = false; break; } // Accept end of directory only when the VFS reports no error.
    if (entry->d_type != DT_REG) continue; // Match the original scan's regular-file selection.
    const char *name = entry->d_name; if (strncmp(name, "archive-", 8)) continue; // Ignore non-archive files without opening them.
    const size_t length = strlen(name); const char *extension = strrchr(name, '.'); // Inspect the existing name without allocating per entry.
    if (length > 18 && name[18] == '-' && extension && (!strcmp(extension, ".csv") || !strcmp(extension, ".jsonl"))) { // Preserve the existing global archive sequence rules.
      bool digitsValid = true; for (uint8_t index = 8; index < 18; ++index) if (name[index] < '0' || name[index] > '9') digitsValid = false; // Reject malformed sequence digits.
      if (digitsValid && !strcmp(name+18,"-events.jsonl")) eventIds.push_back(strtoul(name+8,nullptr,10)); // Save validated event sequence numbers.
      if (digitsValid) highestSequence = max(highestSequence, static_cast<uint32_t>(strtoul(name + 8, nullptr, 10))); // Keep the largest valid sequence across every stream.
    }
    const bool isTrend = length >= 11 && !strcmp(name + length - 11, "-trends.csv"); // Match the existing trend archive suffix exactly.
    const bool isDaily = length >= 10 && !strcmp(name + length - 10, "-daily.csv"); // Collect daily files during this same directory traversal.
    if (isTrend || isDaily) { // Ignore the other root entries without opening them.
      String path; if (!path.reserve(length + 2) || !path.concat('/') || !path.concat(name)) { complete = false; break; } // Never publish an incomplete inventory.
      (isTrend ? paths : dailyPaths).push_back(std::move(path)); // Keep the two ordered streams independent.
    }
  }
  if (closedir(root) != 0) complete = false; // A failed close cannot establish a verified complete traversal.
  if (!complete || !solsticeLogStorage.isMicroSd() || solsticeLogStorage.historyGeneration() != generation) return false; // Never publish a partial or changed card listing.
  std::sort(eventIds.begin(),eventIds.end()); retainedPolicyArchives=std::move(eventIds); ++policyLogRevision; // Publish only a complete mounted sequence.
  std::sort(paths.begin(), paths.end()); // Preserve History's existing lexical archive order.
  std::sort(dailyPaths.begin(), dailyPaths.end()); // Preserve the chronological archive order for the daily chart.
  retainedDailyPaths = std::move(dailyPaths); retainedDailyGeneration = generation; // Publish only after the complete traversal passed validation.
  logArchiveSequence = highestSequence; retainedTrendPaths = std::move(paths); retainedTrendGeneration = generation; // Publish both results only after complete validation.
  return true; // Let the caller avoid repeating the same traversal.
}

static void recoverArchiveSequence() { // Continue numbering after reboot without overwriting retained history.
  retainedDailyPaths.clear(); retainedDailyGeneration = 0; // Retire any names from the previous mount.
  retainedTrendPaths.clear(); retainedTrendGeneration = 0; // Retire old names before inspecting the mounted card.
  if (recoverArchiveSequenceAndTrendPaths()) return; // Reuse the checked traversal when it succeeded completely.
  if (!solsticeLogStorage.isMicroSd()) return;
  File root = solsticeLogStorage.openRoot(); if (!root) return;
  uint32_t highestSequence = logArchiveSequence;
  for (File entry = root.openNextFile(); entry; entry = root.openNextFile()) {
    if (!entry.isDirectory()) {
      const char *name = entry.name();
      while (name && *name == '/') ++name;
      if (name && !strncmp(name, "archive-", 8)) {
        const char *digits = name + 8; bool validSequence = strlen(name) > 18;
        for (uint8_t index = 0; index < 10; ++index)
          if (digits[index] < '0' || digits[index] > '9') { validSequence = false; break; }
        const char *extension = strrchr(name, '.');
        if (validSequence && digits[10] == '-' && extension &&
            (!strcmp(extension, ".csv") || !strcmp(extension, ".jsonl"))) {
          const uint32_t sequence = static_cast<uint32_t>(strtoul(digits, nullptr, 10));
          highestSequence = max(highestSequence, sequence);
        }
      }
    }
    entry.close();
  }
  root.close(); logArchiveSequence = highestSequence;
}

void recoverMountedLogArchiveSequence() {
  if (cardMaintenanceBlocksWrites()) return; // A remount during backup or restore must not revive telemetry writes or archive rotation.
  solsticeLogStorage.noteHistoryChange(); // Invalidate requests that captured a different mounted volume.
  recoverArchiveSequence();
  if (!flashLoggingOnline) flashLoggingOnline = solsticeLogStorage.begin(false); // Resume logging without formatting the settings recovery filesystem.
}

static uint32_t plotWriteBudget=0,plotBudgetGeneration=0; // Reuse the card space check rather than scanning the volume for every chart.
static void setPlotWriteBudget(uint64_t available){ // Limit disposable plot records to capacity above the configured reserve.
  const uint64_t floor=configuredLogReserve()+32ULL*1024ULL*1024ULL; // Leave space for two more ordinary log segments.
  plotWriteBudget=available>floor?static_cast<uint32_t>(std::min<uint64_t>(available-floor,64ULL*1024ULL*1024ULL)):0; // Recheck at the next storage maintenance pass.
  plotBudgetGeneration=solsticeLogStorage.historyGeneration(); // Never use a different card's observed capacity.
} // End plot budget update.
static void enforceSdReserve() { // Remove the oldest complete segment only after the configured card reserve is crossed.
  if (!solsticeLogStorage.isMicroSd()) return;
  const uint64_t total = solsticeLogStorage.totalBytes(), used = solsticeLogStorage.usedBytes();
  uint64_t freeBytes = total > used ? total - used : 0;
  setPlotWriteBudget(freeBytes); // Share this verified free-space observation with chart maintenance.
  if (freeBytes >= configuredLogReserve()) return;
  const std::vector<String> paths = archivedLogPaths();
  for (const String &path : paths) {
    if (!LittleFS.remove(path.c_str())) continue;
    removeTrendHistoryIndexForDataPath(path.c_str());
    const uint64_t nextUsed = solsticeLogStorage.usedBytes(); freeBytes = total > nextUsed ? total - nextUsed : 0;
    if (freeBytes >= configuredLogReserve()) break;
  }
}

static void sealRecordedPlot(const char *archive,uint32_t generation,uint32_t size); // Hand off only a complete, successfully renamed prefix.
static bool recordedPlotBoundaryReached(uint32_t epoch); // Rotate a trend source before it exceeds the bounded recording window.
static void rotateIfNeeded(const char *path, const char *previousPath, size_t limit, bool timeBoundary) { // Use the same archive transaction for byte and time boundaries.
  File current = LittleFS.open(path, FILE_READ); // Access the bounded onboard log storage.
  const size_t size = current ? current.size() : 0;
  if (current) current.close(); // Release this open file or connection.
  const size_t activeLimit = solsticeLogStorage.isMicroSd() ? (!strcmp(path, "/events.jsonl") ? SD_EVENT_SEGMENT_LIMIT : !strcmp(path, "/daily.csv") ? SD_DAILY_SEGMENT_LIMIT : SD_TREND_SEGMENT_LIMIT) : limit;
  if (!size || (size < activeLimit && !timeBoundary)) return; // Empty files stay put; a measured time boundary can seal a sparse trend source.
  if (solsticeLogStorage.isMicroSd()) {
    const char *stream = !strcmp(path, "/events.jsonl") ? "events" : !strcmp(path, "/daily.csv") ? "daily" : "trends";
    char archivePath[48]; snprintf(archivePath, sizeof(archivePath), "/archive-%010lu-%s.%s", static_cast<unsigned long>(++logArchiveSequence), stream, !strcmp(stream, "events") ? "jsonl" : "csv");
    const bool hadTrendIndex = !strcmp(stream, "trends") && [&]() {
      char indexPath[64]; return trendHistoryIndexPathForData(path, indexPath, sizeof(indexPath)) && rawTrendHistoryMetadataExists(indexPath);
    }();
    const uint32_t beforeRename=solsticeLogStorage.historyGeneration(); // Capture the original card identity.
    const bool movedTrendIndex = hadTrendIndex && moveTrendHistoryIndexForRotation(path, archivePath);
    if (!LittleFS.rename(path, archivePath)) {
      if (movedTrendIndex) restoreTrendHistoryIndexAfterFailedRotation(path, archivePath);
      flashLoggingOnline = false; return;
    }
    if (!strcmp(stream, "trends")) { // Keep the new active log separate from the completed segment.
      removeTrendFastHistoryForDataPath(path);removeTrendFastHistoryForDataPath(archivePath); // Expire old derived names after successful rotation.
      sealRecordedPlot(archivePath,beforeRename,static_cast<uint32_t>(size)); // No disk write on the logger's critical path.
    } // End trend rotation. // Retire stale active or orphaned derived files after the raw segment moves successfully.
    if (!strcmp(path, "/events.jsonl")) { ++eventRotationGeneration; retainedPolicyArchives.push_back(logArchiveSequence); ++policyLogRevision; } // Rebind after rotation.
    enforceSdReserve();
    return;
  }
  LittleFS.remove(previousPath); // Access the bounded onboard log storage.
  if (!strcmp(path, "/trends.csv")) removeTrendHistoryIndexForDataPath(previousPath);
  const bool hadTrendIndex = !strcmp(path, "/trends.csv") && [&]() {
    char indexPath[64]; return trendHistoryIndexPathForData(path, indexPath, sizeof(indexPath)) && rawTrendHistoryMetadataExists(indexPath);
  }();
  const bool movedTrendIndex = hadTrendIndex && moveTrendHistoryIndexForRotation(path, previousPath);
  if (!LittleFS.rename(path, previousPath)) {
    if (movedTrendIndex) restoreTrendHistoryIndexAfterFailedRotation(path, previousPath);
    flashLoggingOnline = false;
  } else { if (!strcmp(path, "/events.jsonl")) ++eventRotationGeneration; if (!strcmp(path, "/trends.csv")) removeTrendFastHistoryForDataPath(path); } // Keep event cursors and compressed indexes aligned with a successful rotation.
}

static std::atomic<uint32_t> dailyFileRevision{0}; // Detect appends and rollovers while the browser parses copied rows.
class LogAppendPosition { // Resume a short append at exactly the confirmed byte offset.
 public: // Only the serial storage owner touches these fields.
  uint32_t start = UINT32_MAX, done = 0; bool onCard = false; // Record the originally selected destination and append extent.
  bool append(const char *path, const char *previousPath, size_t limit, const uint8_t *bytes, size_t count, const char *header = "", bool timeBoundary=false) { // Persist a complete immutable sample or event through its original archive owner.
    if (!flashLoggingOnline || cardMaintenanceBlocksWrites()) return false; // Respect explicit maintenance and unavailable media.
    if (start == UINT32_MAX) rotateIfNeeded(path, previousPath, limit, timeBoundary); // Rotate once before the first byte, never during a short-write retry.
    if (!flashLoggingOnline) return false; // A failed rotation leaves the original segment untouched.
    const bool card = solsticeLogStorage.isMicroSd(); // Use the selected medium exclusively for this append.
    File file = solsticeLogStorage.metadataOpen(path, FILE_APPEND, true); // Never redirect some bytes of a row to another volume.
    if (!file) { if (card) solsticeLogStorage.markSdCardOffline(); return false; } // Allow the normal storage owner to handle a failed card.
    const uint32_t size = file.size(); // Determine the actual append offset, including a prior short write.
    if (start == UINT32_MAX || onCard != card) { start = size; done = 0; onCard = card; } // A different medium needs the complete sample.
    if (size != start + done) return false; // Refuse to splice bytes into a segment changed by another owner.
    const size_t headerSize = start == 0 ? strlen(header) : 0; // Only an empty CSV segment needs its column names.
    if (done < headerSize) done += file.write(reinterpret_cast<const uint8_t *>(header) + done, headerSize - done); // Retry any uncommitted header suffix first.
    if (done >= headerSize && done - headerSize < count) { const size_t offset = done - headerSize; done += file.write(bytes + offset, count - offset); } // One contiguous payload write on the healthy path.
    file.close(); // Flush the append before publishing a new index entry or consuming the event.
    return done == headerSize + count; // Short writes retain the remaining suffix for the next storage pass.
  }
};
static void serviceQueuedEventsLocked(size_t limit) { // The storage guard gives the queue exactly one consumer, including during explicit drains.
  static uint8_t *line = nullptr; static size_t length = 0; static LogAppendPosition position; static uint32_t retryAfter = 0; // Retain the oldest item until fully written.
  if (!eventDiskQueue || !flashLoggingOnline || cardMaintenanceBlocksWrites() || (retryAfter && static_cast<int32_t>(millis()-retryAfter)<0)) return; // Leave queued lines intact across busy or unavailable storage.
  for (size_t i = 0; i < limit; ++i) { // Bound ordinary worker latency while allowing explicit drains.
    if (!line) line = static_cast<uint8_t *>(xRingbufferReceive(eventDiskQueue, &length, 0)); // Peek ownership of the oldest outstanding bytes.
    if (!line) return; // Nothing to persist.
    if (!position.append("/events.jsonl", "/events.1.jsonl", EVENT_FILE_LIMIT, line, length)) { ++eventRetries; retryAfter=millis()+1000U; return; } // Keep a short or failed write at the head of the queue.
    static constexpr char key[]="\"source\":\"solar_policy\""; // A saved decision closes the previous policy interval.
    if (std::search(line,line+length,key,key+sizeof(key)-1)!=line+length) ++policyLogRevision; // Ignore unrelated events.
    retryAfter = 0; ++eventSaved; vRingbufferReturnItem(eventDiskQueue,line); line=nullptr; position=LogAppendPosition{}; // Retire only a fully appended event.
  } // Yield between ordinary batches.
}

// The card contains the only live settings and dashboard. Recovery can resume logging, never format media.
static uint32_t previousTrendEpoch=0; // Last complete timestamp already stored when this boot mounted the card.
static bool resumeTrendSchedule=false; // Consume the saved schedule once, after the clock is available.
static uint32_t lastTrendTimestamp(const char *tail,size_t length,bool clipped) { // Read a complete, synchronized CSV row, never a partial write.
  while(length) { // A partial final row can follow the last successful append after power loss.
    const size_t end=length; // Preserve the row boundary before stepping backwards.
    --length;while(length && tail[length-1]!='\n')--length; // Locate the full timestamp at the start of the row.
    if((!length&&clipped)||tail[end-1]!='\n'||end-length<24U)continue; // Ignore a cut prefix, incomplete suffix or empty row.
    const char *p=tail+length,*stop=tail+end-1;uint32_t epoch=0; // Limit every field read to the current row.
    while(p<stop&&*p>='0'&&*p<='9'){ // Reject a corrupt timestamp instead of wrapping into a plausible one.
      const uint32_t digit=static_cast<uint32_t>(*p++-'0'); // Parse only the stored epoch, never an adjacent value.
      if(epoch>(UINT32_MAX-digit)/10U){epoch=0;break;} // Reject overflow before multiplication.
      epoch=epoch*10U+digit; // Assemble the UTC seconds saved by the recorder.
    } // The second field must be a nonempty uptime.
    if(!epoch||p>=stop||*p++!=','||p>=stop||*p<'0'||*p>'9')continue; // Skip the header and unsynchronized samples.
    while(p<stop&&*p>='0'&&*p<='9')++p; // Move past the previous boot's monotonic timer.
    if(stop-p>=8&&!memcmp(p,",synced,",8)&&std::count(p+8,stop,',')==4)return epoch; // Require the five measurement fields.
  } // No timestamp can be inferred from header-only or damaged data.
  return 0; // Keep the normal first-installation interval.
}
static uint32_t readTrendTimestamp() { // One bounded read at mount, without touching the control loop or scanning archives.
  File input=solsticeLogStorage.openCurrentReadOnly("/trends.csv"); // Use the active log on the selected volume.
  if(!input)return 0; // A new installation has no previous recording.
  char tail[512];const size_t size=input.size(),bytes=std::min(size,sizeof(tail)); // One sector contains multiple complete rows.
  if(!bytes||!input.seek(size-bytes)||input.read(reinterpret_cast<uint8_t *>(tail),bytes)!=bytes)return 0; // Do not trust a short read.
  return lastTrendTimestamp(tail,bytes,size>bytes); // A partial first row cannot establish the original timestamp.
}
static void restoreDailyCheckpoint(); // DailyAccounting loads the saved reporting day after the card is mounted.
void beginLogging() {
  const bool storageMounted = solsticeLogStorage.begin(false); // Reuse a successful early recovery mount and initialize the fallback owner without formatting.
  if (cardMaintenanceState == CardMaintenanceState::FORMAT_PENDING && !cardMaintenanceFormatAttempted) storeCardMaintenanceState(CardMaintenanceState::PAUSED, false); // Cancel old unstarted requests without touching files.
  flashLoggingOnline = storageMounted && !cardMaintenanceBlocksWrites();
  if (flashLoggingOnline) recoverArchiveSequence();
  previousTrendEpoch=flashLoggingOnline?readTrendTimestamp():0; // Keep the preceding sample as the first deadline anchor across a restart.
  resumeTrendSchedule=previousTrendEpoch!=0; // Wait for valid UTC before converting to the live monotonic timer.
  restoreDailyCheckpoint(); // Continue the ordered card archive after reboot.
  Serial.printf("Log storage: %s\n", solsticeLogStorage.type());
}

static String escapedJson(String value) {
  String result; if (!result.reserve(value.length())) return result; // Encode every JSON control character and keep UTF-8 intact.
  for (size_t i = 0; i < value.length(); ++i) { const uint8_t c=value[i]; // Inspect each original byte exactly once.
    if (c < 32) { char escaped[7]; snprintf(escaped,sizeof(escaped),"\\u%04x",static_cast<unsigned>(c)); result+=escaped; } // Escape C0 controls including tabs and newlines.
    else { if (c=='\\' || c=='"') result+='\\'; result+=static_cast<char>(c); } // Preserve complete multibyte text.
  }
  return result; // Return valid JSON string contents.
}
static bool copyRecentEvent(size_t offset, AlarmRecord &record) { // Never expose a partially published in-memory event.
  portENTER_CRITICAL(&eventRecordsMux); const bool found = offset < eventCount; // Resolve and copy one record under the publisher's lock.
  if (found) record = eventRing[(eventWriteIndex + eventRingCapacity - 1 - offset) % eventRingCapacity]; // Retrieve newest first.
  portEXIT_CRITICAL(&eventRecordsMux); return found; // Perform formatting outside the critical section.
}
void logEvent(const char *severity, const char *source, const String &message) { // Record a boot event and retain its full text for the card.
  if (!eventProducerMutex || xSemaphoreTake(eventProducerMutex, portMAX_DELAY) != pdTRUE) return; // Serialize sequence assignment and queue insertion across producers.
  AlarmRecord record{}; record.sequence=++eventSequence; record.epoch=systemEpoch(); record.monotonicMs=millis(); // Timestamp at publication.
  strlcpy(record.severity,severity,sizeof(record.severity)); strlcpy(record.source,source,sizeof(record.source)); strlcpy(record.message,message.c_str(),sizeof(record.message)); // Keep the existing bounded live event view.
  portENTER_CRITICAL(&eventRecordsMux); eventRing[eventWriteIndex]=record; eventWriteIndex=(eventWriteIndex+1)%eventRingCapacity; eventCount=min(eventCount+1,eventRingCapacity); portEXIT_CRITICAL(&eventRecordsMux); // Publish one complete live record.
  if (!cardMaintenanceBlocksWrites()) { // A paused card intentionally receives no new events.
    const String line=String("{\"sequence\":")+record.sequence+",\"epoch\":"+record.epoch+",\"monotonic_ms\":"+record.monotonicMs+",\"severity\":\""+escapedJson(severity)+"\",\"source\":\""+escapedJson(source)+"\",\"message\":\""+escapedJson(message)+"\"}\n"; // Queue the full text, including the record boundary.
    if (eventDiskQueue && line.endsWith("\"}\n") && xRingbufferSend(eventDiskQueue,line.c_str(),line.length(),0)==pdTRUE) ++eventQueued; else ++eventDropped; // Count capacity failures explicitly without ever waiting for SD.
  }
  xSemaphoreGive(eventProducerMutex); // Release other event producers before serial output.
  Serial.printf("[%s] [%s] %s\n",severity,source,message.c_str()); // Keep the existing recovery serial output.
}

static void appendMetric(Print &file, const String &prefix, const char *device,
                         const char *metric, const TimedValue &value, const char *unit) {
  if (value.valid) file.printf("%s,%s,%s,%.4f,%s,%s\n", prefix.c_str(), device, metric,
                               value.value, unit, value.fresh(CONTROLLER_STALE_MS) ? "fresh" : "stale");
}

static void appendScalar(Print &file, const String &prefix, const char *device, const char *metric, float value, const char *unit, bool valid, bool fresh, const char *quality = "measured") { // Log a scalar while preserving validity and age.
  if (!valid || !isfinite(value)) return;
  file.printf("%s,%s,%s,%.4f,%s,%s\n", prefix.c_str(), device, metric, value, unit, fresh ? quality : "stale");
}

static void appendUnsignedScalar(Print &file, const String &prefix, const char *device, const char *metric, uint32_t value, const char *unit, bool valid, bool fresh) { // Log an exact nonnegative counter or bit field.
  if (!valid) return;
  file.printf("%s,%s,%s,%lu,%s,%s\n", prefix.c_str(), device, metric, static_cast<unsigned long>(value), unit, fresh ? "measured" : "stale");
}

static void appendBool(Print &file, const String &prefix, const char *device, const char *metric, bool value, bool valid, bool fresh) { // Log a boolean state without turning unknown into false.
  if (!valid) return;
  file.printf("%s,%s,%s,%u,bool,%s\n", prefix.c_str(), device, metric, value ? 1U : 0U, fresh ? "measured" : "stale");
}

static void appendLiveTrendHistoryIndex(const char *dataPath, uint32_t dataStart,
                                        uint32_t dataEnd, uint32_t epoch, bool newFile);

static void appendJbdMetric(Print &file,const String &prefix,const char *packId,const BatteryState &sample,const char *metric,const TimedValue &value,const char *unit) { // Preserve scheduled measurement identity even when BLE telemetry is absent.
  if(!sample.jbdFresh() || !value.fresh(BATTERY_STALE_MS) || !isfinite(value.value)){file.printf("%s,%s,%s,,%s,unavailable\n",prefix.c_str(),packId,metric,unit);return;}
  file.printf("%s,%s,%s,%.4f,%s,measured\n",prefix.c_str(),packId,metric,value.value,unit);
}
static void appendJbdState(Print &file,const String &prefix,const char *packId,const char *metric,bool value,bool valid){ // Unknown must never look like a disabled FET.
  if(!valid){file.printf("%s,%s,%s,,bool,unavailable\n",prefix.c_str(),packId,metric);return;}
  appendBool(file,prefix,packId,metric,value,true,true);
}
static void renderTrendRows(Print &file, uint32_t sampleEpoch) { // Format a complete immutable sample while the control owner holds state.
  const String prefix = String(sampleEpoch) + ',' + millis() + ',' + (clockSynchronized ? "synced" : "unsynced"); // Use elapsed milliseconds since boot to track timing without waiting.
  appendMetric(file, prefix, "dc_load_meter", "dc_load_voltage", dcLoadMeterState.voltageSenseV, "V"); // Append metric.
  appendMetric(file, prefix, "dc_load_meter", "dc_load_current", dcLoadMeterState.currentA, "A"); // Append metric.
  TimedValue loadPower; loadPower.set(dcLoadMeterState.powerW()); // Store the decoded reading together with its freshness information.
  appendMetric(file, prefix, "dc_load_meter", "dc_load_power", loadPower, "W"); // Append metric.
  for(const auto &pack:modularDevices){ // Give every enabled battery its own History stream and timing.
    if(!pack.used || !pack.enabled || pack.family!=ModularDeviceFamily::JBD_BATTERY) continue; // Never resurrect a removed device.
    const char *id=pack.id; const auto view=jbdPackView(id); // Use the record ID in every row, including gaps.
    if(!view.sample){ // Waiting for radio capacity must not look like a fresh value.
      appendBool(file,prefix,id,"connected",false,true,true); // Preserve the disconnection marker.
      appendBool(file,prefix,id,"basic_fresh",false,true,true); // Keep plots from extrapolating over a gap.
      continue; // Do not append any readings from a different pack.
    } // Each connected pack owns its data.
    const auto &batteryState=*view.sample; // Scope the existing measurements to the selected session.
    appendJbdMetric(file,prefix,id,batteryState,"battery_voltage", batteryState.jbdVoltageV, "V"); // Append metric.
    appendJbdMetric(file,prefix,id,batteryState,"battery_current", batteryState.jbdCurrentA, "A"); // Append metric.
    appendJbdMetric(file,prefix,id,batteryState,"soc", batteryState.jbdSocPct, "%"); // Append metric.
    appendJbdMetric(file,prefix,id,batteryState,"battery_power", batteryState.jbdPowerW, "W");
    const float heaterPowerW = view.heaterW;
    const bool heaterFlagFresh = batteryState.heaterStateKnown && batteryState.jbdConnected && millis()-batteryState.heaterSampleMs<=BATTERY_STALE_MS;
    // A positive estimate includes an acknowledged timed pulse. A zero requires a fresh status bit.
    // Keep the raw JBD flag below independently; missing evidence is not a recorded zero.
    if (isfinite(heaterPowerW) && (heaterPowerW > 0.0f || (heaterPowerW == 0.0f && heaterFlagFresh))) {
      appendScalar(file, prefix, id, "heater_power", heaterPowerW, "W", isfinite(heaterPowerW), true, "estimated"); // Append metric.
    } else if (id[0]) file.printf("%s,%s,heater_power,,W,unavailable\n", prefix.c_str(),id);
    appendJbdMetric(file,prefix,id,batteryState,"remaining_ah", batteryState.remainingAh, "Ah"); // Append metric.
    appendJbdMetric(file,prefix,id,batteryState,"nominal_capacity_ah", batteryState.nominalCapacityAh, "Ah"); // Append metric.
    const bool jbdFresh = batteryState.jbdFresh();
    const bool cellsFresh = batteryState.cellsFresh();
    const bool temperaturesFresh = batteryState.temperaturesFresh();
    if(id[0]){ // Record acquisition health independently of actual measured state.
      appendBool(file,prefix,id,"basic_fresh",jbdFresh,true,true);
      appendBool(file,prefix,id,"cells_fresh",cellsFresh,true,true);
      appendBool(file,prefix,id,"connected",batteryState.jbdConnected,true,true);
      if(batteryState.jbdSampleMs)appendUnsignedScalar(file,prefix,id,"basic_age_ms",millis()-batteryState.jbdSampleMs,"ms",true,true);
      else file.printf("%s,%s,basic_age_ms,,ms,unavailable\n",prefix.c_str(),id);
    }
    appendUnsignedScalar(file, prefix, id, "cycle_count", batteryState.cycleCount, "cycles", jbdFresh, jbdFresh);
    appendScalar(file, prefix, id, "cell_delta", batteryState.cellDeltaV() * 1000.0f, "mV", cellsFresh, cellsFresh);
    appendJbdState(file,prefix,id,"charge_fet", batteryState.chargeFet, jbdFresh);
    appendJbdState(file,prefix,id,"discharge_fet", batteryState.dischargeFet, jbdFresh);
    appendJbdState(file,prefix,id,"heater",batteryState.heaterOn,heaterFlagFresh);
    appendJbdState(file,prefix,id,"balancing", batteryState.balancing, jbdFresh);
    appendScalar(file, prefix, id, "protection_flags", batteryState.protectionFlags, "flags", jbdFresh, jbdFresh);
    for (size_t index = 0; index < batteryState.cellCount; ++index) file.printf("%s,%s,cell_%u,%.4f,mV,%s\n", prefix.c_str(),id, static_cast<unsigned>(index + 1), static_cast<float>(batteryState.cellMv[index]), cellsFresh ? "measured" : "stale");
    for (size_t index = 0; index < batteryState.temperatureCount; ++index) file.printf("%s,%s,temperature_%u,%.4f,C,%s\n", prefix.c_str(),id, static_cast<unsigned>(index + 1), batteryState.temperaturesC[index], temperaturesFresh ? "measured" : "stale");
  } // End of registered battery History.
  for (const auto &device : modularDevices) { // Record actual board I/O under the owning device, including independently configured instances.
    uint8_t input = 0, output = 0; // Resolve only the channels assigned to this device.
    if (!device.used || !device.enabled || !effectiveLocalDeviceChannels(device, input, output)) continue; // Skip absent devices and invalid or nonlocal mappings.
    if (input && localIoState.inputDebouncedKnown[input - 1]) { // A missing contact sample leaves a gap.
      const bool active = localIoState.inputDebouncedHigh[input - 1] != localDeviceInputActiveLow(device); // Convert the pin to the saved logical sense.
      appendBool(file, prefix, device.id, "device_active", active, true, true); // Preserve actual on and off measurements under this ID.
    }
    if (output) { // Only assigned outputs have a control request.
      const bool requested = localIoState.outputRequestedHigh[output - 1] == localDeviceOutputActiveHigh(device); // Resolve requested polarity without inferring measured feedback.
      appendScalar(file, prefix, device.id, "output_on", requested ? 1.0f : 0.0f, "bool", true, true, "commanded"); // Attribute each request to its own circuit.
    }
  }
  appendMetric(file, prefix, "renogy", "calculated_power", powerBalanceState.calculatedRenogyPowerW, "W"); // Append metric.
  appendMetric(file, prefix, "ac_charger", "calculated_power", powerBalanceState.calculatedAcChargerPowerW, "W"); // Append metric.
  appendMetric(file, prefix, "generator", "calculated_power", powerBalanceState.calculatedGeneratorPowerW, "W"); // Append metric.
  // Automation transitions are timestamped logEvent entries, not sampled graph series.
  file.printf("%s,generator,runtime,%.4f,s,%s\n", prefix.c_str(), generatorState.runtimeMs / 1000.0f, generatorState.commandOn ? "measured" : "stale");
  for (size_t index = 0; index < 3; ++index) {
    const NaturalSourceObservation &observation = naturalSourceObservations[index];
    file.printf("%s,%s,pre_power,%.4f,W,%s\n", prefix.c_str(), naturalSourceName(index), observation.preNetSourceW, qualityText(observation.quality));
    file.printf("%s,%s,post_power,%.4f,W,%s\n", prefix.c_str(), naturalSourceName(index), observation.postNetSourceW, qualityText(observation.quality));
    file.printf("%s,%s,step_delta,%.4f,W,%s\n", prefix.c_str(), naturalSourceName(index), observation.deltaW, qualityText(observation.quality));
    file.printf("%s,%s,settling_ms,%lu,ms,configured\n", prefix.c_str(), naturalSourceName(index), static_cast<unsigned long>(observation.settledMs));
    file.printf("%s,%s,confidence,%.3f,ratio,%s\n", prefix.c_str(), naturalSourceName(index), observation.confidence, qualityText(observation.quality));
    file.printf("%s,%s,step_count,%lu,count,measured\n", prefix.c_str(), naturalSourceName(index), static_cast<unsigned long>(observation.count));
  }
  file.printf("%s,solar_auto,storage_soc_low,%.1f,%%,configured\n", prefix.c_str(), controllerConfig.storageSocLowPct);
  file.printf("%s,solar_auto,storage_soc_high,%.1f,%%,configured\n", prefix.c_str(), controllerConfig.storageSocHighPct);
  file.printf("%s,solar_auto,active_soc_target,%.1f,%%,configured\n", prefix.c_str(), controllerConfig.activeSocTargetPct);
  for (const auto &record : modularDevices) { // Bind each real instrument to its stable ID.
    if (!record.used || !record.enabled || record.family != ModularDeviceFamily::VICTRON_SMARTSHUNT) continue; // Skip disabled or foreign devices.
    DcLoadMeterState *meter = configuredShuntMeter(record.id); // Match the physical identity even if the original role changed.
    if (!meter) continue; // A removed Bluetooth instance supplies no measurements.
    const char *prefixKey = !strcmp(record.role,"Battery bank") ? "bank" : !strcmp(record.role,"Solar branch") ? "solar_dc" : !strcmp(record.role,"AC charger DC") ? "charger_dc" : !strcmp(record.role,"DC-DC charger") ? "vehicle_dc" : !strcmp(record.role,"Custom DC branch") ? "branch" : nullptr; // Keep measurements from different assignments in separate historical series.
    if (!prefixKey && !strcmp(record.id,"inverter_load_meter") && smartShuntRoleIsInverterDc(record.role)) continue; // The legacy inverter series is emitted once below.
    if (!prefixKey && !strcmp(record.id,"inverter_load_meter")) prefixKey = "branch"; // An old inverter stable ID cannot overwrite the reserved group after a role change.
    char metric[24]; // Bound per-reading work on the logging task stack.
    auto key = [&](const char *quantity) { snprintf(metric,sizeof(metric),"%s_%s",prefixKey ? prefixKey : "load",quantity); return metric; }; // Keep the established load series for unchanged instruments.
    const bool signedCircuit = smartShuntRoleIsIndependent(record.role) && strncmp(record.role, "Additional ", 11); // Existing consumption-only records use their positive projection.
    if (!strcmp(record.role,"Battery bank") && meter->socPct.fresh(BATTERY_STALE_MS)) appendMetric(file,prefix,record.id,"bank_soc",meter->socPct,"%"); // Save the actual bank monitor percentage under its own instrument ID.
    appendMetric(file, prefix, record.id, key("voltage"), meter->voltageSenseV, "V"); // Keep sense voltage under the selected circuit.
    TimedValue current, power; // Store a coherent orientation-corrected sample.
    const float amps = meter->fresh() ? meter->currentA.value : NAN; // Both inputs must be current for a signed power sample.
    current.set(signedCircuit || !isfinite(amps) ? amps : max(0.0f, -amps)); // Use both directions on signed instruments.
    power.set(signedCircuit ? amps * meter->voltageSenseV.value : meter->powerW()); // Use the same sign for power without changing aggregate accounting.
    appendMetric(file, prefix, record.id, key("current"), current, "A"); // Keep the measurement identity consistent across quantities.
    appendMetric(file, prefix, record.id, key("power"), power, "W"); // Avoid merging a previous circuit's power into this chart.
  } // End additional instruments.
  for (const auto &record : modularDevices) {
    if (!record.used || !record.enabled) continue; // Removed or disabled instruments must not generate more measurements.
    if (puhAddress(record)) { appendRenogyMetrics(file,prefix,record); continue; } // Preserve the configured inverter identity without adding a second power source.
    if (isEnvironmentFamily(record.family)) { // Record the temperature and humidity pair under one stable instrument ID.
      const EnvironmentSensorState *sensor = configuredEnvironmentSensor(record.id); // Only the assigned RS-485 unit may supply these values.
      if (!sensor || !sensor->fresh() || sensor->unitId != record.modbusUnitId) continue; // Preserve a real gap on stale or replaced instruments.
      appendMetric(file, prefix, record.id, "temperature_c", sensor->temperatureC, "C"); // Log the measured environment separately from battery sensors.
      appendMetric(file, prefix, record.id, "humidity_pct", sensor->humidityPct, "%"); // Keep a valid zero relative humidity reading.
      continue; // Environment readings never enter the energy accounts.
    } // The remaining instruments use the existing DC meter protocol.
    if (record.family == ModularDeviceFamily::PZEM_AC) { // Persist the read-only AC meter under its own device identity.
      const PzemAcMeterState *meter = configuredPzemAcMeter(record.id); // Resolve the exact configured AC owner.
      if (!meter || !meter->fresh()) continue; // Do not create History points from a missing or stale response.
      appendMetric(file, prefix, record.id, "voltage", meter->voltageV, "V"); // Match the live AC detail's voltage quantity.
      appendMetric(file, prefix, record.id, "current", meter->currentA, "A"); // Match the live AC detail's current quantity.
      appendMetric(file, prefix, record.id, "power", meter->activePowerW, "W"); // Match the live AC detail's active-power quantity.
      appendMetric(file, prefix, record.id, "energy_wh", meter->energyWh, "Wh"); // Match the live AC detail's accumulated energy quantity.
      appendMetric(file, prefix, record.id, "frequency_hz", meter->frequencyHz, "Hz"); // Keep AC frequency as a separate recorded quantity.
      appendMetric(file, prefix, record.id, "power_factor", meter->powerFactor, ""); // Keep power factor separate from active power.
      continue; // Do not route an AC meter into DC load keys.
    } // Finish the AC meter stream.
    if (record.family != ModularDeviceFamily::PZEM_DC) continue; // Keep non-DC devices out of DC power channels.
    const PzemAcMeterState *meter = configuredPzemAcMeter(record.id);
    if (!meter || !meter->fresh()) continue;
    appendMetric(file, prefix, record.id, "load_voltage", meter->voltageV, "V");
    appendMetric(file, prefix, record.id, "load_current", meter->currentA, "A");
    appendMetric(file, prefix, record.id, "load_power", meter->activePowerW, "W");
    appendMetric(file, prefix, record.id, "energy_wh", meter->energyWh, "Wh");
  }
  for (size_t index = 0; index < controllerCount; ++index) {
    const ControllerState &state = controllers[index];
    appendMetric(file, prefix, state.id, "pv_voltage", state.pvVoltageV, "V"); // Append metric.
    appendMetric(file, prefix, state.id, "pv_current", state.pvCurrentA, "A"); // Append metric.
    appendMetric(file, prefix, state.id, "pv_power", state.pvPowerW, "W"); // Append metric.
    appendMetric(file, prefix, state.id, "charge_power", state.chargePowerW, "W"); // Append metric.
    appendMetric(file, prefix, state.id, "charge_current", state.chargeCurrentA, "A"); // Append metric.
    appendMetric(file, prefix, state.id, "battery_voltage", state.batteryVoltageV, "V"); // Append metric.
    appendMetric(file, prefix, state.id, "temperature", state.controllerTemperatureC, "C"); // Append metric.
    appendMetric(file, prefix, state.id, "yield", state.dailyYieldKwh, "kWh"); // Append metric.
    appendMetric(file, prefix, state.id, "maximum_power_today", state.maximumPowerTodayW, "W"); // Append the controller-reported daily peak.
    // Fault/alarm telemetry remains live; the owner retired periodic error graph samples.
  }
  appendMetric(file, prefix, "inverter_load_meter", "load_voltage", inverterLoadMeterState.voltageSenseV, "V");
  appendMetric(file, prefix, "inverter_load_meter", "load_current", inverterLoadMeterState.currentA, "A");
  TimedValue inverterPower; inverterPower.set(inverterLoadMeterState.powerW());
  appendMetric(file, prefix, "inverter_load_meter", "load_power", inverterPower, "W");
  file.printf("%s,counters,TriStar60_wh,%.4f,Wh,calculated\n", prefix.c_str(), energyCounters.TriStar60Wh);
  file.printf("%s,counters,SmartSolar30_wh,%.4f,Wh,calculated\n", prefix.c_str(), energyCounters.SmartSolar30Wh);
  file.printf("%s,counters,ProStar40_wh,%.4f,Wh,calculated\n", prefix.c_str(), energyCounters.ProStar40Wh);
  if (netSolarIntervalMeasured && reportingDayStart(sampleEpoch) == currentDay) { // Record only a measured interval belonging to this reporting day.
    for (const auto &entry : daily) if (!strcmp(entry.id, "_net_solar") && entry.coveredSeconds) { // Read the same signed balance shown in Daily totals and saved on the card.
      file.printf("%s,counters,net_solar_wh,%.4f,Wh,calculated\n", prefix.c_str(), entry.energyWh); break; // Keep one point per log tick while measurements overlap.
    }
  } // Missing overlap leaves a gap in Trends.
  file.printf("%s,counters,total_solar_wh,%.4f,Wh,calculated\n", prefix.c_str(), energyCounters.totalSolarWh);
  file.printf("%s,counters,battery_charge_wh,%.4f,Wh,calculated\n", prefix.c_str(), energyCounters.batteryChargeWh);
  file.printf("%s,counters,battery_discharge_wh,%.4f,Wh,calculated\n", prefix.c_str(), energyCounters.batteryDischargeWh);
  file.printf("%s,counters,dc_load_wh,%.4f,Wh,calculated\n", prefix.c_str(), energyCounters.dcLoadWh);
  file.printf("%s,counters,inverter_ac_load_wh,%.4f,Wh,calculated\n", prefix.c_str(), energyCounters.inverterAcLoadWh);
  file.printf("%s,counters,renogy_wh,%.4f,Wh,calculated\n", prefix.c_str(), energyCounters.renogyWh);
  file.printf("%s,counters,ac_charger_wh,%.4f,Wh,calculated\n", prefix.c_str(), energyCounters.acChargerWh);
  file.printf("%s,counters,generator_wh,%.4f,Wh,calculated\n", prefix.c_str(), energyCounters.generatorWh);
  file.printf("%s,counters,heater_wh,%.4f,Wh,estimated\n", prefix.c_str(), energyCounters.heaterWh);
  file.printf("%s,counters,water_heating_wh,%.4f,Wh,calculated\n", prefix.c_str(), energyCounters.surplusHeatingWh);
}
class TrendSampleBuffer final : public Print { // Reuse external RAM for immutable CSV bytes.
 public: // The producer and consumer hand this slot over with a release/acquire flag.
  uint8_t *data=nullptr; size_t used=0, capacity=0; uint32_t epoch=0; bool failed=false; // Retain the entire sample until the writer accepts it.
  size_t write(uint8_t byte) override { return write(&byte,1); } // Support Print's character interface.
  size_t write(const uint8_t *bytes, size_t count) override { // Preserve all complete rows, including a large configured registry.
    if (failed || count>SIZE_MAX-used) { failed=true; return 0; } // Discard the complete sample on insufficient address space.
    if (used+count>capacity) { constexpr size_t maxSampleBytes=65536; if(used+count>maxSampleBytes){failed=true;return 0;} const size_t next=min(maxSampleBytes,max(used+count,capacity ? capacity*2 : static_cast<size_t>(8192))); // Grow only when the installed set of measurements needs more space.
      auto *grown=static_cast<uint8_t *>(heap_caps_realloc(data,next,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)); // Preserve internal RAM for the control and network stacks.
      if (!grown) { failed=true; return 0; } data=grown; capacity=next; // Keep the previous allocation for the next sample if growth fails.
    }
    memcpy(data+used,bytes,count); used+=count; return count; // Report exactly the bytes accepted.
  }
};
template <typename Sample, size_t Capacity> class PendingTrendQueue {
  static_assert(Capacity > 0, "Trend queue must have capacity");
  Sample slots[Capacity];
  std::atomic<uint32_t> head{0}, tail{0}; // Producer and serialized consumer each own one cursor.
 public:
  Sample *producerSlot() { const uint32_t h=head.load(std::memory_order_relaxed); return h-tail.load(std::memory_order_acquire)<Capacity ? &slots[h%Capacity] : nullptr; }
  void publish() { head.store(head.load(std::memory_order_relaxed)+1U,std::memory_order_release); } // Publish only a complete sample.
  Sample *consumerSlot() { const uint32_t t=tail.load(std::memory_order_relaxed); return head.load(std::memory_order_acquire)!=t ? &slots[t%Capacity] : nullptr; }
  void consume() { tail.store(tail.load(std::memory_order_relaxed)+1U,std::memory_order_release); } // Return the slot only after a successful append.
  uint32_t depth() const { const uint32_t t=tail.load(std::memory_order_acquire), h=head.load(std::memory_order_acquire); return min(static_cast<uint32_t>(Capacity),h-t); }
};
static constexpr size_t TREND_PENDING_CAPACITY=8;
static PendingTrendQueue<TrendSampleBuffer,TREND_PENDING_CAPACITY> trendPending; // Eight immutable samples; allocate PSRAM only as each slot is needed.
static std::atomic<uint32_t> trendSamplesSaved{0}, trendSamplesMissed{0}, trendWriteRetries{0}, trendBytesSaved{0}, trendEpochSaved{0};
static std::atomic<uint32_t> firstRecordedTrendEpoch{0}; // Expose the first durable sample alongside the last preboot timestamp.
static std::atomic<uint32_t> trendQueueOverflows{0},trendCaptureFailures{0},trendScheduleMissed{0},trendQueueHighWater{0}; // Attribute each missed interval to its source.
static std::atomic<uint32_t> trendJbdStaleSamples{0},trendJbdCellStaleSamples{0},trendJbdTemperatureStaleSamples{0};
static void captureTrendSample() { // Never block the control owner on the physical SD card.
  if (historyClearActive()) return; // Keep the producer out of the old recording while the worker drains it.
  if (cardMaintenanceBlocksWrites()) return;
  TrendSampleBuffer *sample=trendPending.producerSlot();
  if (!sample) { ++trendQueueOverflows; ++trendSamplesMissed; return; } // Do not overwrite an older, not-yet-durable sample.
  sample->used=0; sample->failed=false; sample->epoch=systemEpoch(); renderTrendRows(*sample,sample->epoch);
  if(sample->failed || !sample->used){++trendCaptureFailures;++trendSamplesMissed;return;} // Never publish a partial record set.
  if(controllerConfig.jbdMac[0]){if(!batteryState.jbdFresh())++trendJbdStaleSamples;if(!batteryState.cellsFresh())++trendJbdCellStaleSamples;if(!batteryState.temperaturesFresh())++trendJbdTemperatureStaleSamples;}
  trendPending.publish();
  const uint32_t depth=trendPending.depth(); uint32_t previous=trendQueueHighWater.load(std::memory_order_relaxed);
  if(depth>previous)trendQueueHighWater.store(depth,std::memory_order_relaxed); // Only this producer updates the high-water mark.
}
static bool trendSampleDue(uint32_t nowMs,uint32_t intervalMs) { // Keep sampling independent of SD writer latency and reboot time.
  static uint32_t previousIntervalMs=0; // Only count skips within the same configured interval.
  if(!intervalMs)return false; // Avoid dividing by an uninitialized cadence during setup.
  if(resumeTrendSchedule){ // The clock can synchronize after the storage mount.
    const uint32_t wall=systemEpoch(); // The log contains synchronized seconds, never the prior boot's millis().
    if(wall && wall>=previousTrendEpoch){ // Preserve the remaining interval rather than adding a whole interval on boot.
      const uint32_t age=wall-previousTrendEpoch,seconds=intervalMs/1000U; // All supported recording intervals use whole seconds.
      if(age<seconds&&nowMs<intervalMs)return false; // The first sample is still ahead, with a monotonic bound for clock faults.
      if(nowMs<std::min(intervalMs,CONTROLLER_STALE_MS)){ // Give an overdue startup sample its first available hardware replies.
        for(size_t i=0;i<controllerCount;++i)if(controllers[i].enabled&&!controllers[i].chargePowerW.fresh(CONTROLLER_STALE_MS))return false; // Never save a stale preboot value.
      } // An offline charger cannot hold up healthy sources indefinitely.
      if(seconds&&age/seconds>1U){ // Count fully elapsed intervals without replaying the current reading into them.
        const uint32_t missed=age/seconds-1U;trendScheduleMissed.fetch_add(missed);trendSamplesMissed.fetch_add(missed); // Keep downtime visible.
      } // Take one real sample now, even if a long power loss crossed several deadlines.
    }else if(nowMs<intervalMs)return false; // Do not wait forever on a lost or backwards wall clock.
    resumeTrendSchedule=false;previousIntervalMs=intervalMs;lastLogMs=nowMs;return true; // Return to monotonic scheduling after one real capture.
  } // Regular operation uses wrap-safe elapsed milliseconds only.
  const uint32_t elapsed=nowMs-lastLogMs; // Preserve the previous deadline across ordinary loop jitter.
  if(elapsed<intervalMs)return false; // Avoid extra storage work between samples.
  if(previousIntervalMs==intervalMs&&!cardMaintenanceBlocksWrites()&&elapsed/intervalMs>1U){ // Report real skipped deadlines once.
    const uint32_t missed=elapsed/intervalMs-1U;trendScheduleMissed.fetch_add(missed);trendSamplesMissed.fetch_add(missed); // Never synthesize samples.
  } // Resume the schedule rather than accumulating a new delay on each pass.
  lastLogMs=previousIntervalMs==intervalMs?nowMs-elapsed%intervalMs:nowMs; // Establish a new anchor only when the selected cadence changes.
  previousIntervalMs=intervalMs;return true; // Freeze exactly one current sample.
}
static void recordBeforeRestart(uint32_t nowMs){ // Preserve a deadline that would otherwise fall inside a planned restart.
  const uint32_t intervalMs=controllerConfig.loggingIntervalSeconds*1000UL,elapsed=nowMs-lastLogMs; // Use the operator's actual interval.
  if(resumeTrendSchedule||!clockSynchronized||!flashLoggingOnline||historyClearActive()||elapsed<1000U)return; // Never duplicate a second, restart during clearing or invent a timestamp.
  if(elapsed<intervalMs&&intervalMs-elapsed>CONTROLLER_STALE_MS)return; // A later deadline will be restored from the existing row.
  captureTrendSample();lastLogMs=nowMs; // Queue current hardware readings for the existing restart drain without touching outputs.
}
static void recordCommittedPlotSample(const uint8_t *data,size_t bytes,uint32_t start,bool fresh); // Feed only samples durably appended to the current log.
static bool serviceTrendSampleLocked() { // Retain the same oldest slot and append position across a short write.
  static LogAppendPosition position; static uint32_t retryAfter=0;
  TrendSampleBuffer *sample=trendPending.consumerSlot();
  if(!sample || (retryAfter && static_cast<int32_t>(millis()-retryAfter)<0))return false;
  static constexpr char header[]="epoch,monotonic_ms,time_quality,device,metric,value,unit,quality\r\n";
  if(!position.append("/trends.csv","/trends.1.csv",TREND_FILE_LIMIT,sample->data,sample->used,header,solsticeLogStorage.isMicroSd()&&recordedPlotBoundaryReached(sample->epoch))){++trendWriteRetries;retryAfter=millis()+1000U;return false;}
  const uint32_t start=position.start ? position.start : sizeof(header)-1;
  appendLiveTrendHistoryIndex("/trends.csv",start,start+sample->used,sample->epoch,!position.start); // Index complete durable bytes only.
  recordCommittedPlotSample(sample->data,sample->used,start,!position.start); // Keep derived data outside the write retry path.
  if(!trendSamplesSaved.load())firstRecordedTrendEpoch=sample->epoch; // Only acknowledge a sample once the append succeeded.
  trendEpochSaved=sample->epoch;trendBytesSaved=sample->used;++trendSamplesSaved;
  position=LogAppendPosition{};retryAfter=0;trendPending.consume();return true;
}
static bool serviceQueuedLogs(bool drain) {
  if(!trendPending.depth() && eventQueued.load()==eventSaved.load())return true;
  HistoryStorageGuard guard(drain ? 5000 : 0);if(!guard.acquired()||cardMaintenanceBlocksWrites()||(!drain&&settingsStoragePriority()))return false;
  serviceQueuedEventsLocked(drain ? SIZE_MAX : 4);
  const size_t limit=drain ? TREND_PENDING_CAPACITY : 1; // Keep routine work bounded; drain the captured FIFO before maintenance.
  for(size_t i=0;i<limit;++i)if(!serviceTrendSampleLocked())break;
  return !trendPending.depth() && eventQueued.load()==eventSaved.load();
}

static bool storageWritesPending() { return trendPending.depth() || eventQueued.load()!=eventSaved.load(); } // Background indexes may not compete with a queued captured log.

static String dailyNumber(double value, uint8_t decimals = 3) {
  return isfinite(value) ? String(value, static_cast<unsigned int>(decimals)) : String("null");
}

// Reuse the versioned accumulator layout: existing solar checkpoints remain readable.
// Underscore-prefixed records describe measured system boundaries, not charger identities.
static uint32_t dailyExpectedSeconds(uint32_t day, bool current, bool synchronized, uint32_t wall, uint32_t through, uint32_t sinceTickMs) { // Compare readings and elapsed time at the same completed sample.
  if (!current) return 86400U; // A closed reporting day retains every real gap.
  const bool inDay = through >= day && through - day <= 86400U; // Never reuse a previous day's integration boundary.
  const bool betweenTicks = inDay && wall >= through && wall - through <= 2U && sinceTickMs <= 2000U; // Ignore only the normal interval before the next one-second pass.
  const uint32_t end = synchronized ? (betweenTicks ? through : wall) : (inDay ? through : day); // A stalled sampler still shows elapsed loss when the clock is valid.
  if (end <= day) return 0; // Pending time sync cannot look like a fully missed day.
  const uint32_t start = dailyRecordingStart >= day && dailyRecordingStart - day < 86400U ? dailyRecordingStart : day; // Anchor the reset day to its actual first possible reading.
  return end <= start ? 0U : min(static_cast<uint32_t>(end - day), static_cast<uint32_t>(86400U)) - (start - day); // Keep every subsequent missing second visible.
} // End the daily coverage calculation.

static const char *const dailyBoundaryIds[] = {
  "_battery_charge", "_battery_discharge", "_dc_load", "_inverter_ac_load",
  "_renogy", "_shore", "_generator", "_heater", "_net_solar" // Keep the original on-card AC charger series so existing daily totals remain continuous.
};
static bool dailyBoundaryId(const char *id) {
  return id[0] == '_' || !strncmp(id, "PZEM-017", 8) || !strncmp(id, "SmartShunt", 10) || !strncmp(id, "dc_load_meter", 13) || !strncmp(id, "inverter_load_meter", 19);
}
static bool dailyBoundarySample(const char *id, float &watts, float &amps, bool *signedMeter = nullptr) { // Reuse the registry lookup to select the integration policy.
  if (signedMeter) *signedMeter = false; // Legacy and aggregate meters use their existing directions.
  watts = amps = NAN;
  if (id[0] != '_' && dailyBoundaryId(id)) {
    const ModularDeviceRecord *record = findModularDevice(id);
    if (record && record->family == ModularDeviceFamily::PZEM_DC) { // Existing independent rows can outlive a reassignment.
      if (!strcmp(record->role, "Camper DC loads")) return true; // Leave this old row unsampled and integrate only the canonical DC reading.
      const PzemAcMeterState *meter = configuredPzemAcMeter(id);
      if (record->enabled && meter && meter->fresh()) { watts = meter->activePowerW.value; amps = meter->currentA.value; }
      return true;
    }
    DcLoadMeterState *meter = configuredShuntMeter(id);
    if (meter && meter->fresh()) { // Never integrate a stale measurement as zero.
      const bool directional = record && smartShuntRoleIsIndependent(record->role) && strncmp(record->role, "Additional ", 11); // Match the signed trend measurements.
      if (signedMeter) *signedMeter = directional; // Pass the direction through to the accumulator without changing its persisted layout.
      amps = directional ? meter->currentA.value : max(0.0f, -meter->currentA.value); // Retain both charging and discharging.
      watts = directional ? amps * meter->voltageSenseV.value : meter->powerW(); // Keep old meters on their consumption projection.
    } // No bank or branch is also counted as charger output.
    return true;
  }
  if (!strcmp(id, "_net_solar")) { watts = measuredNetSolarPowerW(); return true; } // The complete solar and load cohort must be fresh together.
  if (!strcmp(id, "_heater")) { watts = batteryHeaterEstimatedPowerW(); return true; }
  if (!strcmp(id, "_battery_charge") || !strcmp(id, "_battery_discharge")) {
    const float direction = !strcmp(id, "_battery_charge") ? 1.0f : -1.0f;
    const auto bank=BatteryBankReading::read(); // Use the same instrument as the live power balance and lifetime counters.
    if (isfinite(bank.watts)) watts=max(0.0f,direction*bank.watts); // Split measured power by direction without summing branch loads.
    if (isfinite(bank.amps)) amps=max(0.0f,direction*bank.amps); // Leave an unknown current unavailable.
    return true;
  }
  if (!strcmp(id, "_dc_load") || !strcmp(id, "_inverter_ac_load")) {
    const bool inverter = !strcmp(id, "_inverter_ac_load");
    const DcLoadMeterState &meter = inverter ? inverterLoadMeterState : dcLoadMeterState;
    if ((!inverter || controllerConfig.inverterShuntEnabled) && meter.fresh()) {
      watts = meter.powerW(); amps = max(0.0f, -meter.currentA.value);
    }
    return true;
  }
  const TimedValue *power = !strcmp(id, "_renogy") ? &powerBalanceState.calculatedRenogyPowerW :
      (!strcmp(id, "_shore") || !strcmp(id, "_line_power")) ? &powerBalanceState.calculatedAcChargerPowerW :
      !strcmp(id, "_generator") ? &powerBalanceState.calculatedGeneratorPowerW : nullptr;
  if (power) { if (power->fresh(CONTROLLER_STALE_MS)) watts = max(0.0f, power->value); return true; }
  return false;
}

static String dailyRowJson(size_t index, bool current) {
  const bool closed = !current && closedDailyDay != UINT32_MAX;
  const auto &records = closed ? closedDaily : daily;
  const DailyAccumulator &value = records[index];
  const uint32_t rowDay = closed ? closedDailyDay : currentDay;
  const bool boundary = dailyBoundaryId(value.id);
  const bool heater = !strcmp(value.id, "_heater");
  const bool inferred = !strcmp(value.id, "_renogy") || !strcmp(value.id, "_shore") || !strcmp(value.id, "_line_power") || !strcmp(value.id, "_generator");
  const uint32_t expected = current ? dailyExpectedSeconds(rowDay, true, clockSynchronized, clockSynchronized ? systemEpoch() : 0U, previousDailyEpoch, millis()-previousDailyMs) : 86400U; // Frozen archives never consult mutable live sampling state.
  return String("{\"epoch\":") + rowDay + ",\"controller\":\"" + escapedJson(value.id) +
      "\",\"energy_wh\":" + dailyNumber(value.coveredSeconds ? value.energyWh : NAN, 3) +
      ",\"yield_kwh\":" + dailyNumber(value.coveredSeconds ? value.energyWh / 1000.0 : NAN, 6) +
      ",\"charge_ah\":" + dailyNumber(value.currentCoveredSeconds ? value.chargeAh : NAN, 6) +
      ",\"max_power_w\":" + dailyNumber(value.maximumPowerW) +
      ",\"max_pv_voltage_v\":" + dailyNumber(value.maximumPvVoltageV) +
      ",\"min_battery_v\":" + dailyNumber(value.minimumBatteryV) +
      ",\"max_battery_v\":" + dailyNumber(value.maximumBatteryV) +
      ",\"bulk_s\":" + value.bulkSeconds + ",\"absorption_s\":" + value.absorptionSeconds +
      ",\"float_s\":" + value.floatSeconds + ",\"faults\":" + value.faults +
      ",\"covered_s\":" + value.coveredSeconds + ",\"expected_s\":" + expected +
      ",\"current_covered_s\":" + value.currentCoveredSeconds +
      ",\"native_yield_kwh\":" + dailyNumber(value.nativeYieldKwh) +
      ",\"native_resets\":" + value.nativeResets +
      ",\"quality\":\"" + String(heater ? "estimated" : "calculated") + "\",\"basis\":\"" + (heater ? "heater_runtime_estimate" : inferred ? "inferred_source" : boundary ? "measured_boundary" : "charger_output") + "\",\"utc_offset_minutes\":-360" +
      ",\"partial\":" + (value.coveredSeconds < expected || !value.coveredSeconds ? "true" : "false") +
      ",\"current\":" + (current ? "true" : "false") + "}";
}

static constexpr char RADIO_SETTINGS_FILE[] = "/wifi-radio.bin";
static const char *wifiProfileBankPath(unsigned bank) { return bank?"/private/wifi-b.bin":"/private/wifi-a.bin"; } // Keep both credential records outside the root-file download API.
int wifiJournalPresence() { // Distinguish an uncommissioned card from missing or damaged private records.
  HistoryStorageGuard guard; // Serialize the presence check with card operations.
  if (!guard.acquired() || !sdCardOnline || cardMaintenanceBlocksWrites()) return -1; // Treat unavailable storage as unknown, never empty.
  return (SD_MMC.exists(wifiProfileBankPath(0)) ? 2 : 0) | (SD_MMC.exists(wifiProfileBankPath(1)) ? 4 : 0); // Preserve the two Wi-Fi bank bits for the pre-migration reader.
}
int readWifiProfileBank(unsigned bank,void *buffer,size_t size) { // Return -1 when storage must be retried, zero for no valid-sized record and one for a complete read.
  HistoryStorageGuard guard; // Serialize the read with History, enrollment and card maintenance.
  if (!guard.acquired() || !sdCardOnline || cardMaintenanceBlocksWrites()) return -1; // Never confuse a busy or offline card with empty storage.
  if (bank > 1U || !buffer || !size) return -1; // An invalid read must never select a different bank.
  if (!SD_MMC.exists(wifiProfileBankPath(bank))) return 0; // The checked Wi-Fi records stand on their own.
  File file=SD_MMC.open(wifiProfileBankPath(bank),FILE_READ); // Read only the selected fixed private path.
  if (!file) return -1; // Retry an existing record that could not be opened.
  if (file.size()!=size) return 0; // An interrupted inactive-bank write must not displace the previous profile.
  return file.read(static_cast<uint8_t *>(buffer),size)==size?1:-1; // The caller also verifies the payload checksum and version.
}
bool inspectWifiJournalForMigration(void *first, void *second, size_t size, int &firstStatus, int &secondStatus, int &presence) { // Capture the card's Wi-Fi journal without racing a network change.
  HistoryStorageGuard guard; // Hold one recursive storage lock across all three observations.
  if (!guard.acquired() || !sdCardOnline || cardMaintenanceBlocksWrites()) return false; // Treat unavailable storage as unknown.
  firstStatus = readWifiProfileBank(0, first, size); secondStatus = readWifiProfileBank(1, second, size); presence = wifiJournalPresence(); // Read both bounded records and their presence under the same lock.
  return firstStatus >= 0 && secondStatus >= 0 && presence >= 0; // Accept only a complete, consistent snapshot.
}
bool writeWifiProfileBank(unsigned bank,const void *buffer,size_t size) { // The other bank stays intact throughout every commit.
  HistoryStorageGuard guard; // Hold storage ownership from open through checked readback.
  if (!guard.acquired() || !sdCardOnline || cardMaintenanceBlocksWrites() || bank > 1U || !buffer || !size) return false; // Preserve the writable-card and fixed-bank checks.
  if (!SD_MMC.exists("/private") && !SD_MMC.mkdir("/private")) return false; // A card may have no private directory before initial Wi-Fi setup.
  const char *path=wifiProfileBankPath(bank); File out=SD_MMC.open(path,FILE_WRITE); // Replace only the bank selected by the journal.
  if (!out) return false; // Keep the previous valid record on any storage failure.
  const uint8_t *bytes=static_cast<const uint8_t *>(buffer); bool ok=out.write(bytes,size)==size; out.close(); // Flush before reopening to verify the actual bytes.
  File in=SD_MMC.open(path,FILE_READ); ok=ok && in && in.size()==size; // Reject partial and overlong records.
  uint8_t chunk[64]; // Compare bounded chunks without another full profile allocation.
  for (size_t offset=0;ok && offset<size;offset+=sizeof(chunk)) { const size_t n=std::min(sizeof(chunk),size-offset); ok=in.read(chunk,n)==n && !memcmp(chunk,bytes+offset,n); } // Compare all bytes including the checksum.
  return ok; // Expose success only after a complete exact readback.
}
static bool readRadioFile(const char *path, uint8_t *bytes, size_t length) {
  File file = solsticeLogStorage.openCheckpoint(path, FILE_READ);
  return file && file.size() == length && file.read(bytes, length) == length;
}

bool readOnboardRadioRecord(uint8_t *bytes, size_t length) {
  HistoryStorageGuard guard;
  return guard.acquired() && readRadioFile(RADIO_SETTINGS_FILE, bytes, length);
}

#include "DailyAccounting.h" // Reporting-day rollover, recovery, measured totals and checkpoints.
String currentDailyJson() {
  String output = "{\"timezone\":\"Alberta Time\",\"utc_offset_minutes\":-360,\"day_start_epoch\":";
  output += currentDay == UINT32_MAX ? "null" : String(currentDay);
  output += String(",\"current_day\":") + (clockSynchronized && currentDay == reportingDayStart(systemEpoch()) ? "true" : "false");
  output += String(",\"clock_synchronized\":") + (clockSynchronized ? "true" : "false") +
      ",\"checkpoint_ok\":" + (dailyCheckpointOk ? "true" : "false") +
      ",\"checkpoint_failure\":\"" + dailyCheckpointFailure + "\"" +
      ",\"checkpoint_epoch\":" + dailyCheckpointEpoch +
      ",\"checkpoint_generation\":" + dailyCardGeneration + ",\"recovered_through\":" + (dailyRecoveredThrough<=86400U ? 0U : dailyRecoveredThrough) + // Expose durable generation and recovery cutoff.
      ",\"archive_ok\":" + (dailyArchiveOk ? "true" : "false") + ",\"controllers\":[";
  bool first = true;
  for (size_t i = 0; i < daily.size(); ++i) {
    if (dailyBoundaryId(daily[i].id)) continue;
    if (!first) output += ','; first = false; output += dailyRowJson(i, true);
  }
  output += "],\"boundaries\":["; first = true;
  for (size_t i = 0; i < daily.size(); ++i) {
    if (!dailyBoundaryId(daily[i].id)) continue;
    if (!first) output += ','; first = false; output += dailyRowJson(i, true);
  }
  return output + "]}";
}

void serviceLogging(ControlPassTiming &timing) { // Account for each storage operation inside the same control pass.
  if (dailyRecoveryRestartAt && static_cast<int32_t>(millis()-dailyRecoveryRestartAt)>=0 && checkpointEnergyBeforeRestart()) { dailyRecoveryRestartAt=0; ESP.restart(); } // Preserve queued measurements during the existing optional recovery restart.
  servicePeriodicEnergyCapture(); // Publish completed work before integrating or advancing the reporting day.
  updateDaily(); timing.finish("Daily energy integration"); // One-second integration; durable snapshots retain the existing one-minute write cadence.
  if (cardMaintenanceRebootAtMs && static_cast<int32_t>(millis() - cardMaintenanceRebootAtMs) >= 0) {
    cardMaintenanceRebootAtMs = 0;
    Serial.println("Storage maintenance: rebooting to consume the one-shot full-card format request");
    ESP.restart();
    return;
  }
  if(!trendSampleDue(millis(),controllerConfig.loggingIntervalSeconds*1000UL))return; // Resume the clock from the last real sample after a restart.
  const uint32_t logStartUs=micros(); // Measure only the capture phase, without card I/O.
  captureTrendSample(); // Freeze one full CSV sample without any card access.
  timing.finish("Trend sample capture"); // Measure formatting on control separately from worker-side media I/O.
  periodicEnergyRequested = true; servicePeriodicEnergyCapture(); // Enqueue both energy records without waiting for physical writes.
  timing.finish("Energy snapshot capture"); periodicLogPassUs = micros() - logStartUs; // Expose actual foreground time including the trend append.
}

String eventsJson() {
  String output = "[";
  for (size_t offset=0; offset<eventRingCapacity; ++offset) { // Read bounded complete events newest first.
    AlarmRecord record; if (!copyRecentEvent(offset,record)) break; // Stop after the oldest published event.
    if (offset) output += ','; // Continue assembling this response or message without changing device outputs.
    output += String("{\"sequence\":") + record.sequence + ",\"epoch\":" + record.epoch + // Continue assembling this response or message without changing device outputs.
        ",\"monotonic_ms\":" + record.monotonicMs + ",\"severity\":\"" + record.severity + // Continue assembling this response or message without changing device outputs.
        "\",\"source\":\"" + record.source + "\",\"message\":\"" + escapedJson(record.message) + "\"}"; // Continue assembling this response or message without changing device outputs.
  }
  return output + ']';
}

// Retained event pages read newest first without allocating or scanning an entire log segment.
static constexpr size_t EVENT_PAGE_BYTE_LIMIT = 20 * 1024;
static constexpr size_t EVENT_SCAN_BYTE_LIMIT = 32 * 1024;
static constexpr uint32_t EVENT_PAGE_TIME_MS = 40;

static bool retainedEventPathAllowed(const String &path) {
  if (path == "/events.jsonl" || path == "/events.1.jsonl") return true;
  if (path.length() != 32 || !path.startsWith("/archive-") || !path.endsWith("-events.jsonl")) return false;
  for (size_t i = 9; i < 19; ++i) if (path[i] < '0' || path[i] > '9') return false;
  return true;
}

// Validate the flat format emitted by logEvent, including escapes, before returning raw JSON.
static bool retainedEventLineValid(const String &line) {
  size_t at = 0; uint8_t fields = 0;
  auto spaces = [&]() { while (at < line.length() && (line[at] == ' ' || line[at] == '\r' || line[at] == '\t')) ++at; };
  auto quoted = [&](String *key) {
    if (at >= line.length() || line[at++] != '"') return false;
    while (at < line.length()) {
      const unsigned char ch = line[at++];
      if (ch == '"') return true;
      if (ch < 0x20) return false;
      if (ch == '\\') {
        if (at >= line.length()) return false;
        const char escape = line[at++];
        if (escape == 'u') {
          for (uint8_t i = 0; i < 4; ++i) {
            if (at >= line.length()) return false;
            const char hex = line[at++];
            if (!((hex >= '0' && hex <= '9') || (hex >= 'a' && hex <= 'f') || (hex >= 'A' && hex <= 'F'))) return false;
          }
        } else if (!strchr("\"\\/bfnrt", escape)) return false;
        if (key) return false; // Stored field names are literal, never escaped.
      } else if (key) { if (key->length() >= 16) return false; *key += static_cast<char>(ch); }
    }
    return false;
  };
  spaces(); if (at >= line.length() || line[at++] != '{') return false;
  for (;;) {
    spaces(); String key; if (!quoted(&key)) return false;
    spaces(); if (at >= line.length() || line[at++] != ':') return false;
    spaces(); uint8_t bit = 0;
    if (key == "sequence") bit = 1; else if (key == "epoch") bit = 2;
    else if (key == "monotonic_ms") bit = 4; else if (key == "severity") bit = 8;
    else if (key == "source") bit = 16; else if (key == "message") bit = 32;
    if (!bit || (fields & bit)) return false;
    if (bit <= 4) {
      const size_t start = at;
      while (at < line.length() && line[at] >= '0' && line[at] <= '9') ++at;
      if (at == start || at - start > 10 || (at - start > 1 && line[start] == '0')) return false;
    } else if (!quoted(nullptr)) return false;
    fields |= bit; spaces();
    if (at >= line.length()) return false;
    if (line[at] == '}') { ++at; spaces(); return at == line.length() && fields == 63; }
    if (line[at++] != ',') return false;
  }
}

class RetainedEventReader {
 public:
  RetainedEventReader(File &file, uint32_t before, size_t &bytesRead) : file_(file), position_(before), bytesRead_(bytesRead) {}
  uint32_t position() const { return position_; }
  bool next(String &line, bool &oversized) {
    char reverse[1025]; size_t length = 0; oversized = false; bool started = false;
    const uint32_t rowEnd = position_;
    while (position_) {
      if (position_ <= bufferStart_ || position_ > bufferEnd_) {
        if (bytesRead_ >= EVENT_SCAN_BYTE_LIMIT) {
          if (!oversized) { position_ = rowEnd; return false; } // Retry a valid-size row intact on the next page.
          break; // Skip a corrupt overlong record in bounded pieces.
        }
        bufferEnd_ = position_;
        const size_t block = min(sizeof(buffer_), EVENT_SCAN_BYTE_LIMIT - bytesRead_);
        bufferStart_ = position_ > block ? position_ - block : 0;
        const size_t wanted = bufferEnd_ - bufferStart_;
        if (!file_.seek(bufferStart_) || file_.read(buffer_, wanted) != wanted) { failed_ = true; return false; }
        bytesRead_ += wanted;
      }
      const char ch = buffer_[--position_ - bufferStart_];
      if (ch == '\n') { if (started) break; else continue; }
      started = true;
      if (length < sizeof(reverse) - 1) reverse[length++] = ch; else oversized = true;
    }
    line = ""; line.reserve(length);
    while (length) line += reverse[--length];
    line.trim(); return started;
  }
  bool failed() const { return failed_; }
 private:
  File &file_; uint32_t position_, bufferStart_ = 0, bufferEnd_ = 0; size_t &bytesRead_;
  uint8_t buffer_[512]; bool failed_ = false;
};

// Find just the previous event segment; no vector grows with card capacity.
static String previousRetainedEventPath(const String &current, uint32_t started, String &error) {
  if (!solsticeLogStorage.isMicroSd()) return current == "/events.jsonl" && solsticeLogStorage.currentExists("/events.1.jsonl") ? "/events.1.jsonl" : "";
  File root = solsticeLogStorage.openRoot();
  if (!root) { error = "archive_directory_unavailable"; return ""; }
  String previous; size_t entries = 0;
  for (File entry = root.openNextFile(); entry; entry = root.openNextFile()) {
    String path = entry.name(); if (!path.startsWith("/")) path = "/" + path;
    const bool candidate = !entry.isDirectory() && path.startsWith("/archive-") && retainedEventPathAllowed(path);
    entry.close();
    if (candidate && (current == "/events.jsonl" || path < current) && (!previous.length() || path > previous)) previous = path;
    if (++entries >= 4096 || millis() - started >= EVENT_PAGE_TIME_MS) { error = "archive_listing_incomplete"; previous = ""; break; }
  }
  root.close(); return previous;
}

// Build a short timeline from saved decisions. No charger commands or electrical states are inferred.
struct ChargeHistory {
  struct Hold { uint32_t from, until; uint8_t reason; }; // The later decision is an exclusive endpoint.
  Hold spans[64]{}; // Bound RAM even if the operator switches modes repeatedly.
  uint32_t wanted=0, generation=0, revision=0, before=UINT32_MAX, next=0, oldest=UINT32_MAX; // Resume backwards at a whole line.
  size_t fileIndex=0, count=0; // The open file follows the sorted archived segments.
  bool done=false, failed=false; // An incomplete read cannot join decisions across a gap.
  void decision(uint32_t when, uint8_t reason) { // Input is newest first, including releases and unknown decisions.
    if (!when || (next && when>next)) { next=0; return; } // Never carry a restriction across a clock reversal.
    if (reason && next>when && next-when>=86400U && count<64) spans[count++]={when,next,reason}; // Reserve coverage for holds long enough to explain a full day.
    next=when; oldest=min(oldest,when); // A new state always closes the state before it.
  }
  void observe(const String &line, bool oversized) { // Consume only complete policy records written by the logger.
    if (oversized) { next=0; return; } // A missing decision could end a hold.
    if (line.indexOf("\"source\":\"solar_policy\"")<0) return; // Avoid JSON parsing for unrelated equipment.
    const int pos=line.indexOf("\"epoch\":"); // Events contain an integer UTC epoch.
    if (pos<0 || !retainedEventLineValid(line)) { next=0; return; } // Reject incomplete event text.
    const uint32_t when=strtoul(line.c_str()+pos+8,nullptr,10); // Convert only the validated field.
    const uint8_t reason=line.endsWith("\"Storage waiting for its lower SOC threshold\"}") ? 1 : // Storage band stop.
      line.endsWith("\"Active 100% target satisfied\"}") ? 2 : // Active target reached.
      line.endsWith("\"Waiting for battery voltage to fall\"}") ? 3 : // Explicit high-voltage hold.
      line.endsWith("\"Charging paused by current limit; waiting for recovery current and stopped duration\"}") ? 4 : 0; // Everything else is a boundary.
    decision(when,reason); // The date filter belongs to the dashboard's own reporting calendar.
  }
  static constexpr uint32_t window=32768; // One background request uses one contiguous SD read.
  uint32_t reads=0, scanned=0, started=0, elapsed=0; // Allow a cold scan to be distinguished from a cached reply.
  static uint32_t blockStart(uint32_t end) { // Align reads even when the first record crosses a block boundary.
    return end>window ? ((end-window+511U)&~511U) : 0; // Always leave room for the longest logged line.
  } // Earlier bytes are read on the next pass.
  uint32_t consume(const char *data, uint32_t size, uint32_t offset) { // Return the exclusive end of the unconsumed prefix.
    uint32_t end=size; // Each completed record owns its newline.
    while (end && count<64 && oldest>wanted) { // Stop once earlier events cannot change the answer.
      uint32_t begin=end-1; // Skip the last byte while looking for the previous newline.
      while (begin && data[begin-1]!='\n') --begin; // Process the buffer in memory without seeking on the SD card.
      if (!begin && offset) { // The segment may begin in the middle of this record.
        if (end<=1025) return offset+end; // Re-read the partial line with its prefix.
        next=0; return offset; // An oversized fragment interrupts continuity and must still advance the cursor.
      } // Byte zero is a real record boundary.
      const uint32_t length=end-begin; // Includes one newline on a complete record.
      if (length>1025 || data[end-1]!='\n') next=0; // Never treat a torn tail as a completed decision.
      else { // Ignore the usual sensor messages before constructing any Strings.
        static constexpr char key[]="\"source\":\"solar_policy\""; // Match the event writer's exact source field.
        if (std::search(data+begin,data+end,key,key+sizeof(key)-1)!=data+end) { // Only decisions can start or end a hold.
          String row(data+begin,length-1); row.trim(); // Drop the final newline and any carriage return.
          if (!row.length()) next=0; else observe(row,false); // Failed allocation cannot silently span two decisions.
        } // Other events have no effect on the timeline.
      } // The preceding line ends immediately before this one.
      end=begin; // Keep the next cursor on a newline boundary.
    } // Continue later if the owner selects a longer period.
    return offset+end; // Preserve unread rows in the oldest requested block.
  } // The card guard owns all published intervals.
  void reset() { // Restart only after a card or policy change.
    generation=solsticeLogStorage.historyGeneration(); revision=policyLogRevision; // Capture the current sorted log inventory.
    fileIndex=retainedPolicyArchives.size(); before=UINT32_MAX; count=0; next=0; oldest=UINT32_MAX; done=false; failed=false; // Begin at the active log tail.
    reads=scanned=elapsed=0; started=millis(); // Timing includes interleaved foreground work.
  } // A new session still honours the requested date.
  std::unique_ptr<char,decltype(&free)> buffer{nullptr,&free}; // Allocate outside the control task and release after the scan.
  bool stale() const { return generation!=solsticeLogStorage.historyGeneration() || revision!=policyLogRevision; } // Invalidate after durable changes.
  bool pending() const { return wanted && solsticeLogStorage.isMicroSd() && (stale() || (!done && oldest>wanted)); } // A completed week can be extended.
  bool step() { // Called outside the shared state lock under the storage guard.
    if (!pending()) return false; // No SD access on a completed query.
    if (stale()) reset(); // Never continue across a volume change.
    if (!buffer) { // Use PSRAM only while working.
      started=millis(); buffer.reset(static_cast<char *>(heap_caps_malloc(window,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT))); // Leave internal heap available to networking.
      if (!buffer) { failed=done=true; return false; } // A memory failure is not an empty timeline.
    } // Reuse the same allocation through the last block.
    char path[48]="/events.jsonl"; // Start with the active journal.
    if (fileIndex<retainedPolicyArchives.size()) snprintf(path,sizeof(path),"/archive-%010lu-events.jsonl",static_cast<unsigned long>(retainedPolicyArchives[fileIndex])); // Continue through earlier segments.
    File file=solsticeLogStorage.openCurrentReadOnly(path); // Close before yielding to a writer.
    if (file && before==UINT32_MAX) before=file.size(); // Ignore later non-policy appends.
    const uint32_t start=blockStart(before), size=before-start; // Only the final block can be shorter than a sector.
    if (!file || before>file.size() || (size && (!file.seek(start) || file.read(reinterpret_cast<uint8_t *>(buffer.get()),size)!=size))) failed=done=true; // A short read cannot join two intervals.
    if (file) file.close(); // Finish all I/O before scanning the block.
    if (!failed && size) { // Skip truly empty segments.
      ++reads; scanned+=size; before=consume(buffer.get(),size,start); // Parse the block once without a second seek.
    } // Continue on the next worker pass.
    if (count>=64) done=true; // Protect memory on very long date ranges.
    if (!before && !done) { if (!fileIndex) done=true; else { --fileIndex; before=UINT32_MAX; } } // Preserve state across a normal rotation.
    if (!pending()) { elapsed+=millis()-started; buffer.reset(); } // Release PSRAM before the next chart job.
    return true; // At most one event read per worker pass.
  } // No storage handle survives the slice.
}; // Timeline for the saved charging decisions.
static ChargeHistory chargeHistory; // The HTTP task copies only completed intervals under the existing storage guard.
String recordedChargeHoldsJson(uint32_t from) { // Never block the control loop on an event-file read.
  HistoryStorageGuard guard(200); // The HTTP caller releases controller state before admission.
  if (guard.acquired() && from && (!chargeHistory.wanted || from<chargeHistory.wanted)) chargeHistory.wanted=from; // Only scan requested dates.
  if (!guard.acquired() || !solsticeLogStorage.isMicroSd() || chargeHistory.stale()) return "{\"ready\":false,\"holds\":[]}"; // A remount invalidates all previous decisions.
  String out="{\"holds\":["; // Return only timestamp pairs and the documented reason code.
  for (size_t i=0;i<chargeHistory.count;++i) { // Newest first, no unrelated alarm messages.
    const auto &h=chargeHistory.spans[i]; if (h.until<=from) break; // Older spans fall outside this request.
    if (i) out+=','; // Preserve compact JSON.
    out+='['; out+=h.from; out+=','; out+=h.until; out+=','; out+=static_cast<unsigned>(h.reason); out+=']'; // Bound payload to 64 small rows.
  }
  out+="],\"ready\":"; out+=(chargeHistory.done || chargeHistory.oldest<=from)?"true":"false"; // A recent view can finish before older files.
  out+=",\"reads\":";out+=chargeHistory.reads;out+=",\"bytes\":";out+=chargeHistory.scanned; // Count actual reads including split lines.
  out+=",\"oldest\":";out+=chargeHistory.oldest==UINT32_MAX?0U:chargeHistory.oldest; // Zero indicates no timed decisions.
  out+=",\"elapsed_ms\":";out+=chargeHistory.elapsed+(chargeHistory.buffer?millis()-chargeHistory.started:0U); // Exclude idle time between queries.
  out+=",\"failed\":"; out+=chargeHistory.failed?"true":"false"; out+='}'; return out; // Expose incomplete scans independently of a genuine empty list.
}

String retainedEventsJson(uint16_t requestedLimit, const String &requestedPath, uint32_t beforeOffset, uint32_t expectedGeneration) {
  const uint32_t started = millis();
  // A boot token prevents a browser cursor from accidentally addressing the next boot's active file.
  static const uint32_t bootGeneration = esp_random() & 0x7fffffffUL;
  const uint32_t generation = bootGeneration + 2 * eventRotationGeneration + (solsticeLogStorage.isMicroSd() ? 1 : 0);
  const size_t limit = min(static_cast<size_t>(50), max(static_cast<size_t>(1), static_cast<size_t>(requestedLimit)));
  String output = "{\"events\":[", error, path = requestedPath.length() ? requestedPath : "/events.jsonl";
  uint32_t before = beforeOffset; size_t emitted = 0, skipped = 0, bytesRead = 0, files = 0;
  bool hasMore = false, truncated = false;
  const bool durable = solsticeLogStorage.isMicroSd() || solsticeLogStorage.fallbackAvailable(); // Do not report a quarantined fallback as durable storage.
  if (!retainedEventPathAllowed(path)) error = "invalid_event_cursor";
  else if (requestedPath.length() && expectedGeneration != generation) error = "cursor_expired";
  else if (!durable) {
    // Retain the current boot's observations even when neither durable store mounted.
    for (size_t offset=0; offset<limit; ++offset) { // Copy only confirmed events from this boot.
      AlarmRecord record; if (!copyRecentEvent(offset,record)) break; // Keep event encoders outside the producer critical section.
      if (emitted++) output += ',';
      output += String("{\"sequence\":") + record.sequence + ",\"epoch\":" + record.epoch + ",\"monotonic_ms\":" + record.monotonicMs +
          ",\"severity\":\"" + escapedJson(record.severity) + "\",\"source\":\"" + escapedJson(record.source) + "\",\"message\":\"" + escapedJson(record.message) + "\"}";
    }
    error = "durable_storage_unavailable"; path = ""; before = 0;
  } else {
    bool initial = !requestedPath.length();
    while (path.length() && !error.length()) {
      File file = solsticeLogStorage.openCurrentReadOnly(path.c_str());
      if (!file) {
        if (!initial || solsticeLogStorage.currentExists(path.c_str())) { error = "event_file_unavailable"; break; }
        path = previousRetainedEventPath(path, started, error); before = UINT32_MAX; initial = false; continue;
      }
      const uint32_t size = file.size();
      if (initial || before == UINT32_MAX) before = size;
      if (before > size) { error = "cursor_expired"; file.close(); break; }
      RetainedEventReader reader(file, before, bytesRead); String line; bool oversized = false;
      while (before && emitted < limit && bytesRead < EVENT_SCAN_BYTE_LIMIT && millis() - started < EVENT_PAGE_TIME_MS) {
        const uint32_t rowEnd = reader.position();
        if (!reader.next(line, oversized)) { before = reader.position(); break; }
        before = reader.position();
        if (oversized || !retainedEventLineValid(line)) { ++skipped; continue; }
        if (output.length() + line.length() + 2 > EVENT_PAGE_BYTE_LIMIT) { before = rowEnd; truncated = true; break; }
        if (emitted++) output += ',';
        output += line;
      }
      if (reader.failed()) error = "event_read_failed";
      file.close(); initial = false;
      if (error.length()) break;
      if (before) { hasMore = true; truncated = truncated || emitted < limit; break; }
      path = previousRetainedEventPath(path, started, error); before = UINT32_MAX;
      if (!path.length()) break;
      if (emitted >= limit || ++files >= 8 || bytesRead >= EVENT_SCAN_BYTE_LIMIT || millis() - started >= EVENT_PAGE_TIME_MS) { hasMore = true; truncated = emitted < limit; break; }
    }
  }
  if (!hasMore) { path = ""; before = 0; }
  output += ']';
  const char *source = durable ? solsticeLogStorage.type() : "memory";
  output += String(",\"source\":\"") + source + "\",\"available\":" + (durable ? "true" : "false") +
      ",\"error\":" + (error.length() ? "\"" + escapedJson(error) + "\"" : String("null")) +
      ",\"next_path\":\"" + path + "\",\"next_before\":" + before + ",\"next_generation\":" + generation +
      ",\"has_more\":" + (hasMore ? "true" : "false") + ",\"truncated\":" + (truncated ? "true" : "false") +
      ",\"skipped_records\":" + skipped + ",\"bytes_read\":" + bytesRead + ",\"elapsed_ms\":" + (millis() - started) + '}';
  return output;
}

String storageRetentionJson() {
  const bool card = solsticeLogStorage.isMicroSd();
  return String("{\"interval_s\":") + controllerConfig.loggingIntervalSeconds + ",\"storage\":\"" + solsticeLogStorage.type() +
      "\",\"logging_online\":" + (flashLoggingOnline ? "true" : "false") + ",\"free_space_reserve_bytes\":" + String(card ? configuredLogReserve() : 0ULL) +
      ",\"rotation\":\"" + (card ? "oldest_completed_segment_when_below_reserve" : "current_and_one_previous_file_per_stream") +
      "\",\"retention_days\":null,\"trends_segment_bytes\":" + (card ? SD_TREND_SEGMENT_LIMIT : TREND_FILE_LIMIT) +
      ",\"daily_segment_bytes\":" + (card ? SD_DAILY_SEGMENT_LIMIT : DAILY_FILE_LIMIT) +
      ",\"events_segment_bytes\":" + (card ? SD_EVENT_SEGMENT_LIMIT : EVENT_FILE_LIMIT) +
      ",\"trend_export\":true,\"daily_export\":true,\"event_history_paged\":true,\"event_page_limit\":50}";
}

// Internal DMA memory permits multi-sector SDMMC reads on ESP32-S3.
// Keep the former external-RAM window and small reader as allocation fallbacks.
static constexpr size_t HISTORY_LARGE_READ_BYTES = 512 * 1024; // Limit card traffic per service slice independently of RAM.
static constexpr size_t HISTORY_DMA_READ_BYTES = 8 * 1024; // Keep each optional foreground transfer below the measured contiguous limit.
static constexpr size_t HISTORY_DMA_RESERVE_BYTES = 32 * 1024; // Protect communication and control allocations on Ethernet and radio alike.
static size_t historyReadBufferBytes = 0; // Report the last chosen read window.
static bool historyReadBufferDma = false; // Identify direct hardware transfer capability.
static bool historyReadDirect = false; // Distinguish native descriptor reads from File reads.

class HistoryLineReader {
 public:
  explicit HistoryLineReader(File &source, bool largeReads = false,
                             uint64_t snapshotEnd = UINT64_MAX,
                             size_t maximumLineBytes = SIZE_MAX,
                             uint64_t startOffset = 0, const int *directDescriptor = nullptr,
                             size_t maximumDmaBytes = HISTORY_DMA_READ_BYTES) : // Allow background preparation to leave more internal memory for Wi-Fi.
      source_(source), snapshotEnd_(snapshotEnd), physicalBytesRead_(startOffset),
      logicalPosition_(startOffset), maximumLineBytes_(maximumLineBytes), directDescriptor_(directDescriptor) {
    if (largeReads) {
      constexpr uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT; // Match the actual card transfer requirements.
      const size_t freeBytes = heap_caps_get_free_size(caps); // Inspect only the pool that can satisfy this request.
      const size_t budget = freeBytes > HISTORY_DMA_RESERVE_BYTES ? freeBytes - HISTORY_DMA_RESERVE_BYTES : 0; // Leave the protected headroom alone.
      const size_t largest = heap_caps_get_largest_free_block(caps); // Fragmented space cannot satisfy one buffer.
      for (size_t capacity = std::min(HISTORY_DMA_READ_BYTES, maximumDmaBytes); capacity >= 4096; capacity /= 2) { // Select one affordable size.
        if (capacity > budget || capacity > largest) continue; // Skip impossible allocations.
        largeBuffer_ = static_cast<uint8_t *>(heap_caps_malloc(capacity, caps)); // Allocate only for this reader's lifetime.
        if (largeBuffer_) readCapacity_ = capacity; // Keep the embedded window if the heap changed during admission.
        break; // Do not probe smaller allocations after a race.
      } // Reuse the existing 2 KiB buffer whenever a larger window is unavailable.
      dmaReads_ = esp_ptr_dma_capable(largeBuffer_ ? largeBuffer_ : buffer_);
      historyReadBufferBytes = largeBuffer_ ? readCapacity_ : sizeof(buffer_);
      historyReadBufferDma = dmaReads_;
    }
  }
  ~HistoryLineReader() { free(largeBuffer_); }
  HistoryLineReader(const HistoryLineReader &) = delete;
  HistoryLineReader &operator=(const HistoryLineReader &) = delete;
  uint32_t readWaitUs() const { return readWaitUs_; }
  uint32_t readCalls() const { return readCalls_; }
  uint64_t logicalPosition() const { return logicalPosition_; }
  uint64_t physicalBytesRead() const { return physicalBytesRead_; }
  bool overflowed() const { return overflowed_; }
  bool failed() const { return failed_; }
  bool eof() const { return eof_; }
  bool next(String &line) {
    line = "";
    for (;;) {
      if (position_ == length_) {
        if (physicalBytesRead_ >= snapshotEnd_ || sourceEof_) {
          eof_ = true;
          if (line.length()) { logicalPosition_ += line.length(); return true; }
          return false;
        }
        const uint32_t startedUs = micros();
        const size_t capacity = nextReadCapacity();
        const uint64_t remaining = snapshotEnd_ - physicalBytesRead_;
        const size_t requestSize = static_cast<size_t>(remaining < capacity ? remaining : capacity);
        length_ = readSource(largeBuffer_ ? largeBuffer_ : buffer_, requestSize);
        readWaitUs_ += micros() - startedUs; ++readCalls_; position_ = 0;
        physicalBytesRead_ += length_;
        if (!length_) {
          if (failed_ || (snapshotEnd_ != UINT64_MAX && physicalBytesRead_ < snapshotEnd_)) { failed_ = true; return false; }
          sourceEof_ = true; continue;
        }
      }
      const size_t start = position_;
      const uint8_t *activeBuffer = largeBuffer_ ? largeBuffer_ : buffer_;
      const uint8_t *newline = static_cast<const uint8_t *>(memchr(activeBuffer + position_, '\n', length_ - position_));
      position_ = newline ? static_cast<size_t>(newline - activeBuffer) : length_;
      const size_t segmentLength = position_ - start;
      if (line.length() > maximumLineBytes_ || segmentLength > maximumLineBytes_ - line.length()) {
        overflowed_ = true; return false;
      }
      line.concat(reinterpret_cast<const char *>(activeBuffer + start), segmentLength);
      if (position_ < length_) {
        ++position_; logicalPosition_ += line.length() + 1; return true;
      }
    }
  }
  bool next(char *line, size_t capacity, size_t &lineLength) { // Read a bounded row without allocating a temporary String for every recorded metric.
    lineLength = 0;
    if (!line || capacity < 2) { overflowed_ = true; return false; }
    for (;;) {
      if (position_ == length_) {
        if (physicalBytesRead_ >= snapshotEnd_ || sourceEof_) {
          eof_ = true;
          if (lineLength) { line[lineLength] = 0; logicalPosition_ += lineLength; return true; }
          return false;
        }
        const uint32_t startedUs = micros();
        const size_t readCapacity = nextReadCapacity();
        const uint64_t remaining = snapshotEnd_ - physicalBytesRead_;
        const size_t requestSize = static_cast<size_t>(remaining < readCapacity ? remaining : readCapacity);
        length_ = readSource(largeBuffer_ ? largeBuffer_ : buffer_, requestSize);
        readWaitUs_ += micros() - startedUs; ++readCalls_; position_ = 0;
        physicalBytesRead_ += length_;
        if (!length_) {
          if (failed_ || (snapshotEnd_ != UINT64_MAX && physicalBytesRead_ < snapshotEnd_)) { failed_ = true; return false; }
          sourceEof_ = true; continue;
        }
      }
      const size_t start = position_;
      const uint8_t *activeBuffer = largeBuffer_ ? largeBuffer_ : buffer_;
      const uint8_t *newline = static_cast<const uint8_t *>(memchr(activeBuffer + position_, '\n', length_ - position_));
      position_ = newline ? static_cast<size_t>(newline - activeBuffer) : length_;
      const size_t segmentLength = position_ - start;
      if (lineLength > maximumLineBytes_ || segmentLength > maximumLineBytes_ - lineLength ||
          segmentLength >= capacity - lineLength) {
        overflowed_ = true; return false;
      }
      memcpy(line + lineLength, activeBuffer + start, segmentLength);
      lineLength += segmentLength;
      if (position_ < length_) {
        ++position_; line[lineLength] = 0; logicalPosition_ += lineLength + 1; return true;
      }
    }
  }
  bool nextView(const char *&line, char *scratch, size_t capacity, size_t &lineLength) { // Expose a complete buffered row without copying it when its lifetime is bounded by the next read.
    if (position_ < length_) { // Inspect only bytes already held by this reader.
      const uint8_t *active = largeBuffer_ ? largeBuffer_ : buffer_; // Use the same owned buffer as the existing reader.
      const uint8_t *newline = static_cast<const uint8_t *>(memchr(active + position_, '\n', length_ - position_)); // Find a complete row without changing the buffer.
      if (newline) { // A complete buffered row can be consumed before another read reuses its storage.
        lineLength = static_cast<size_t>(newline - (active + position_)); // Preserve the exact row length without including its newline.
        if (!scratch || capacity < 2 || lineLength > maximumLineBytes_ || lineLength >= capacity) { overflowed_ = true; return false; } // Keep the same bounded-row validation as the copying path.
        line = reinterpret_cast<const char *>(active + position_); position_ += lineLength + 1; logicalPosition_ += lineLength + 1; return true; // Advance both cursors while leaving the row bytes unchanged.
      } // A row spanning buffers must use the established copying path.
    }
    line = scratch; return next(scratch, capacity, lineLength); // Preserve split-row, empty-buffer, final-row and error handling exactly.
  }
 private:
  size_t readSource(uint8_t *buffer, size_t count) {
    if (!directDescriptor_ || *directDescriptor_ < 0) return source_.read(buffer, count);
    ssize_t result;
    do { result = ::read(*directDescriptor_, buffer, count); } while (result < 0 && errno == EINTR);
    if (result < 0) { failed_ = true; return 0; }
    return static_cast<size_t>(result);
  }
  size_t nextReadCapacity() const {
    // A CSV index may seek into a sector. Consume its prefix separately so
    // FatFs can pass the following complete sectors an aligned DMA buffer.
    const size_t offset = static_cast<size_t>(physicalBytesRead_ % 512);
    if (dmaReads_ && offset) return 512 - offset;
    return largeBuffer_ ? readCapacity_ : sizeof(buffer_);
  }
  File &source_;
  alignas(4) uint8_t buffer_[2048]; // Align the built-in four-sector window for internal readers.
  uint8_t *largeBuffer_ = nullptr;
  size_t readCapacity_ = sizeof(buffer_); // The built-in buffer needs no additional heap allocation.
  bool dmaReads_ = false;
  uint32_t readWaitUs_ = 0, readCalls_ = 0;
  uint64_t snapshotEnd_ = UINT64_MAX, physicalBytesRead_ = 0, logicalPosition_ = 0;
  size_t maximumLineBytes_ = SIZE_MAX;
  const int *directDescriptor_ = nullptr;
  bool failed_ = false;
  size_t position_ = 0, length_ = 0;
  bool sourceEof_ = false, eof_ = false, overflowed_ = false;
};
static uint32_t historyQueryCount = 0, historyLastQueryMs = 0, historyMaximumQueryMs = 0;
static uint32_t historyRowsScanned = 0, historyLastPoints = 0;
static uint32_t historyReadWaitUs = 0, historyReadCalls = 0, historySerializeMs = 0;
static uint32_t historyMaximumSliceUs = 0;
static uint32_t historyFileOpenCalls = 0, historyFileSeekCalls = 0, historyFileCloseCalls = 0;
static uint32_t historyMetadataUs = 0, historyServiceUs = 0, historyProcessingUs = 0;
static uint32_t historyServiceGapMs = 0, historyMaximumServiceGapMs = 0;

// The solar graph needs the newest displayed days for each recorded charger.
// Anchoring each source to its own newest day preserves disconnected equipment.
class DailyChartRows {
  struct Day { uint32_t epoch; size_t length; std::unique_ptr<char,decltype(&free)> row; };
  struct Source {
    String id; uint32_t newest; std::vector<Day> days;
    Source(const char *name,uint32_t epoch):id(name),newest(epoch) {}
    Source(Source &&)=default;
  };
  std::vector<Source> sources;
  const uint32_t span;
  const uint32_t earliest; // Only explicit calendar views discard dates before this reporting day.
  const bool includeBattery;
  JsonDocument filter, identity; // Extract three identity fields without allocating a JSON tree for all measurements in every stored revision.
 public:
  bool complete=true;
  explicit DailyChartRows(unsigned days,bool battery=false,uint32_t firstDay=0):span(days?(days-1)*86400UL:UINT32_MAX),earliest(firstDay),includeBattery(battery) { // Index only the fields that decide which unmodified row to retain.
    filter["epoch"]=true; filter["controller"]=true; filter["basis"]=true; // Skip decoding measurements while choosing the latest revision of each day.
  }
  void append(const String &row) { // Index one stored record while preserving its original bytes.
    if (!complete) return; // A failed index cannot be served as complete.
    if (filter.overflowed() || deserializeJson(identity, row.c_str(), row.length(), DeserializationOption::Filter(filter))) { complete=false; sources.clear(); return; } // Reject a failed parse or allocation.
    const char *basis=identity["basis"]; const char *id=identity["controller"]; // Leave legacy rows without a basis eligible.
    const bool boundary=basis && (!strcmp(basis,"measured_boundary") || !strcmp(basis,"inferred_source") || !strcmp(basis,"heater_runtime_estimate")); // Keep non-solar daily totals out of the charger graph.
    const auto stamp=identity["epoch"]; // Validate the recorded day before indexing it.
    const bool batteryBoundary=includeBattery&&id&&(!strcmp(id,"_battery_charge")||!strcmp(id,"_battery_discharge")); // Admit only the two net-battery totals alongside the solar rows.
    if ((!boundary || batteryBoundary) && id && stamp.is<double>() && stamp.as<double>()>=0 && stamp.as<double>()<=UINT32_MAX) storeDay(id,uint32_t(stamp.as<double>()),row.c_str(),row.length()); // Keep exact charger identity and original measurement JSON.
  }
  void storeDay(const char *name, uint32_t epoch, const char *jsonText, size_t length) { // Copy validated rows without parsing the same measurements again.
    if (!complete || epoch < earliest) return; // Apply the same boundary to cached, mixed and individual daily records.
    auto source=std::find_if(sources.begin(),sources.end(),[&](const Source &s){return s.id==name;});
    if (source==sources.end()) { sources.emplace_back(name,epoch); source=sources.end()-1; }
    if (epoch>source->newest) {
      source->newest=epoch;
      auto &days=source->days;
      days.erase(std::remove_if(days.begin(),days.end(),[&](const Day &d){return epoch-d.epoch>span;}),days.end());
    }
    if (source->newest-epoch<=span) {
      auto &days=source->days;
      auto entry=std::find_if(days.begin(),days.end(),[&](const Day &d){return d.epoch==epoch;});
      Day replacement{epoch,length,{static_cast<char *>(ps_malloc(length+1)),&free}};
      if (replacement.row) {
        memcpy(replacement.row.get(),jsonText,length+1);
        if (entry==days.end()) days.push_back(std::move(replacement));
        else *entry=std::move(replacement);
      } else { complete=false; sources.clear(); }
    }
  }
  size_t bytes() const {
    size_t count=0; for (const auto &source:sources) for (const auto &day:source.days) count+=day.length+1;
    return count;
  }
  void copyTo(DailyChartRows &target) const {
    for (const auto &source:sources) for (const auto &day:source.days) target.storeDay(source.id.c_str(), day.epoch, day.row.get(), day.length);
  }
  bool write(String &output) {
    size_t bytes=2; for (const auto &source:sources) for (const auto &day:source.days) bytes+=day.length+1;
    if (!output.reserve(bytes)) { sources.clear(); return false; }
    for (const auto &source:sources) for (const auto &day:source.days) {
      if (output.length()>1) output+=','; output.concat(day.row.get(),day.length);
    }
    return true;
  }
};

static uint32_t historySliceCadence = 0; // Configured sample interval for one storage-owned pass.
static uint64_t historySliceReserve = 0; // Keep an in-flight index writer independent of configuration replacement.
static bool historySliceIdleAllowed = false; // Daily rollover takes priority over optional work.
void captureHistorySliceInputs() { // Caller owns controller state and storage, in that order.
  solsticeLogStorage.servicePendingSdFailure(); // Unmount only on the serialized path before allowing any new work.
  historySliceCadence = historyPlotCadence(); // Never follow live configuration during a card scan.
  historySliceReserve = configuredLogReserve(); // Capture both halves of the 64-bit reserve together.
  historySliceIdleAllowed = closedDailyDay == UINT32_MAX; // Read the day rollover flag before releasing controller state.
} // The worker retains storage until its queue and reader have both yielded.
#include "HistoryReader.h" // Bounded historical queries, indexes, job lifecycle and serialization.
#include "CardMaintenance.h" // Authorized pause, recovery, verified file restoration and resumption.
