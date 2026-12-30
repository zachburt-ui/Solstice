#pragma once
// Bounded settings memory, durable writes, checksums and controller value validation.
class SettingsPsramAllocator final : public ArduinoJson::Allocator { // Keep settings documents out of scarce internal network memory.
  struct alignas(max_align_t) Allocation { size_t requested; }; // Record the exact requested length while preserving normal allocation alignment.
 public:
  void *allocate(size_t size) override { // Allocate document storage only in byte-addressable PSRAM.
    if (!size || size > SIZE_MAX - sizeof(Allocation)) return nullptr; // Reject empty or overflowing allocation requests.
    Allocation *block = static_cast<Allocation *>(heap_caps_malloc(sizeof(Allocation) + size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); // Reserve an aligned header and exactly the requested payload.
    if (!block) return nullptr; // Preserve the allocator's failure contract.
    block->requested = size; return block + 1; // Return the aligned payload while retaining its true length.
  }
  void deallocate(void *address) override { // Erase credentials before returning document memory to the heap.
    if (!address) return; // Match the allocator contract for an empty pointer.
    Allocation *block = static_cast<Allocation *>(address) - 1; // Recover the original allocation and its requested payload length.
    mbedtls_platform_zeroize(address, block->requested); // Clear only requested bytes and leave heap guard bytes intact.
    mbedtls_platform_zeroize(block, sizeof(Allocation)); // Clear the private allocation header before release.
    heap_caps_free(block); // Release the original PSRAM allocation.
  }
  void *reallocate(void *address, size_t size) override { // Resize without leaving a discarded copy of private settings.
    if (!address) return allocate(size); // Allocate a new PSRAM block when no previous block exists.
    if (!size) { deallocate(address); return nullptr; } // Match realloc's release behavior for a zero-sized request.
    const size_t previous = (static_cast<Allocation *>(address) - 1)->requested; // Copy only the original requested payload, never heap padding or guards.
    void *replacement = allocate(size); // Keep the original intact if another PSRAM block cannot be allocated.
    if (!replacement) return nullptr; // Report allocation failure without losing the original document.
    memcpy(replacement, address, size < previous ? size : previous); // Preserve only bytes that fit in the new allocation.
    deallocate(address); // Wipe the old allocation after its contents have been copied.
    return replacement; // Transfer ownership of the new PSRAM block to ArduinoJson.
  }
};
class SettingsDmaScratch final { // Own one explicitly DMA-capable sector without relying on the caller's stack placement.
 public: // Expose fixed-size, single-owner scratch access.
  static constexpr size_t BYTES = 512; // Preserve the existing one-sector I/O bound.
  SettingsDmaScratch() : data_(static_cast<uint8_t *>(heap_caps_malloc(BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT))) { if (data_) memset(data_, 0, BYTES); } // Allocate and initialize only internal DMA memory.
  ~SettingsDmaScratch() { if (data_) { mbedtls_platform_zeroize(data_, BYTES); heap_caps_free(data_); } } // Erase private bytes before releasing the sector.
  SettingsDmaScratch(const SettingsDmaScratch &) = delete; // Prevent accidental ownership copies.
  SettingsDmaScratch &operator=(const SettingsDmaScratch &) = delete; // Prevent double release.
  bool valid() const { return data_ && esp_ptr_internal(data_) && esp_ptr_dma_capable(data_); } // Confirm both the requested internal and DMA capabilities.
  uint8_t *data() const { return data_; } // Expose the owned sector without transferring ownership.
 private: // Retain one noncopyable allocation.
  uint8_t *data_ = nullptr; // Track the buffer until the owning scope ends.
};
class SettingsDurableWriter final : public Print { // Check write, synchronization and close failures for private settings transactions.
 public:
  explicit SettingsDurableWriter(const char *path) { internal_ = path && strncmp(path, "/littlefs/", 10) == 0; if (!path || !scratch_.valid()) failed_ = true; else fd_ = ::open(path, O_WRONLY | O_CREAT | O_EXCL, 0600); } // Open only after obtaining an internal DMA sector.
  ~SettingsDurableWriter() override { if (fd_ >= 0 && ::close(fd_) != 0) quarantineInternal(); } // Quarantine close failures; the scratch owner erases buffered credentials.
  SettingsDurableWriter(const SettingsDurableWriter &) = delete; // Keep a single owner for the staging descriptor.
  SettingsDurableWriter &operator=(const SettingsDurableWriter &) = delete; // Prevent double-closing a copied descriptor.
  bool opened() const { return fd_ >= 0 && !failed_; } // Refuse an unavailable file or a buffer outside internal RAM.
  size_t write(uint8_t value) override { return write(&value, 1); } // Forward single-byte serialization to the checked writer.
  size_t write(const uint8_t *data, size_t size) override { // Handle short writes without silently dropping settings bytes.
    if (fd_ < 0 || failed_ || (!data && size)) return 0; // Refuse invalid buffers and writes after an error.
    size_t offset = 0; // Count bytes accepted into the bounded internal buffer.
    while (offset < size) { // Copy data in chunks suitable for SD and flash storage.
      const size_t available = SettingsDmaScratch::BYTES - buffered_, remaining = size - offset, count = remaining < available ? remaining : available; // Bound the next copy by the free buffer space.
      memcpy(scratch_.data() + buffered_, data + offset, count); buffered_ += count; offset += count; // Copy private bytes into internal RAM before storage I/O.
      if (buffered_ == SettingsDmaScratch::BYTES && !flushBuffer()) return offset - count; // Stop on the first failed or stalled filesystem write.
    }
    return offset; // Let the serializer detect a short write.
  }
  bool finish() { // Confirm that accepted bytes were synchronized and the file closed successfully.
    if (fd_ < 0) return false; // An unopened or already closed file cannot be committed.
    bool ok = !failed_ && flushBuffer(); // Flush the final bounded buffer and retain earlier write failures.
    if (ok && ::fsync(fd_) != 0) { ok = false; quarantineInternal(); } // Quarantine an internal mount after a failed synchronization.
    if (::close(fd_) != 0) { ok = false; quarantineInternal(); } // Include close errors and quarantine an affected internal mount.
    fd_ = -1; // Prevent the destructor from closing a reused descriptor.
    return ok; // Permit publication only after all checked operations succeeded.
  }
 private:
  bool flushBuffer() { // Write buffered bytes from internal RAM and erase them afterward.
    if (failed_) return false; // Preserve the first storage failure.
    size_t sent = 0; // Track bytes actually accepted by the filesystem.
    while (sent < buffered_) { // Handle short writes without losing data.
      const ssize_t count = ::write(fd_, scratch_.data() + sent, buffered_ - sent); // Write only from the internal staging buffer.
      if (count < 0 && errno == EINTR) continue; // Retry a system call interrupted before completion.
      if (count <= 0) { failed_ = true; quarantineInternal(); break; } // Retain the failure and quarantine an affected internal mount.
      sent += static_cast<size_t>(count); // Advance by the bytes actually written.
    }
    mbedtls_platform_zeroize(scratch_.data(), buffered_); buffered_ = 0; return !failed_; // Erase credentials from the temporary buffer.
  }
  void quarantineInternal() { if (internal_) settingsRecoveryFilesystemQuarantined.store(true, std::memory_order_release); } // Prevent further internal writes after an ambiguous staging failure.
  int fd_ = -1; // Own one private staging descriptor until finish or destruction.
  bool internal_ = false; // Distinguish recovery storage from an independent SD card failure.
  bool failed_ = false; // Retain the first failed or stalled write.
  SettingsDmaScratch scratch_; size_t buffered_ = 0; // Keep the internal DMA sector independent of task stack placement.
};
class SettingsKeyCounter final : public Print { // Count object properties without storing credential-bearing JSON again.
 public:
  size_t write(uint8_t value) override { // Inspect one byte while respecting quoted JSON strings.
    if ((quoted_ && value < 0x20U) || (!quoted_ && value < 0x20U && value != ' ' && value != '\t' && value != '\r' && value != '\n') || (!quoted_ && value == '\'')) valid_ = false; // Reject raw controls and single-quoted strings that the permissive parser would otherwise accept.
    if (quoted_) { if (escaped_) escaped_ = false; else if (value == '\\') escaped_ = true; else if (value == '"') quoted_ = false; } // Ignore colons and escaped quotes inside string values.
    else if (value == '"') quoted_ = true; else if (value == ':') ++count_; // Count each property separator outside strings.
    return 1; // Report every inspected byte to the JSON serializer.
  }
  size_t write(const uint8_t *data, size_t size) override { if (!data && size) return 0; for (size_t i = 0; i < size; ++i) write(data[i]); return size; } // Process complete bounded buffers in their original order.
  size_t count() const { return count_; } // Return the total number of property separators.
  bool complete() const { return valid_ && !quoted_ && !escaped_; } // Refuse invalid characters or an unterminated quoted string.
 private:
  size_t count_ = 0; bool quoted_ = false, escaped_ = false, valid_ = true; // Keep only the property count and bounded string-scanning state.
};
class SettingsIntegrityWriter final : public Print { // Calculate an integrity check while serializing settings without a second large buffer.
 public:
  size_t write(uint8_t value) override { hash_ = (hash_ ^ value) * 16777619UL; return 1; } // Fold one serialized byte into the check.
  size_t write(const uint8_t *data, size_t size) override { // Process the complete serializer output in order.
    if (!data && size) return 0; // Reject an invalid nonempty buffer.
    for (size_t index = 0; index < size; ++index) write(data[index]); // Include every serialized byte exactly once.
    return size; // Tell the serializer how many bytes were accepted.
  }
  uint32_t value() const { return hash_; } // Return the completed accidental-corruption check to the transaction.
 private:
  uint32_t hash_ = 2166136261UL; // Start with the fixed 32-bit FNV-1a offset basis.
};
class SettingsDigestWriter final : public Print { // Fingerprint an isolated settings snapshot without a large serialization buffer.
 public:
  SettingsDigestWriter() { mbedtls_sha256_init(&context_); valid_ = mbedtls_sha256_starts(&context_, 0) == 0; } // Initialize a full SHA-256 digest.
  ~SettingsDigestWriter() override { mbedtls_platform_zeroize(buffer_, sizeof(buffer_)); mbedtls_sha256_free(&context_); } // Clear buffered private data and release the digest context.
  size_t write(uint8_t value) override { return write(&value, 1); } // Route single-byte output through the bounded buffer.
  size_t write(const uint8_t *data, size_t size) override { // Hash every serialized byte in order.
    if (!valid_ || (!data && size)) return 0; // Reject invalid state or a missing nonempty input.
    size_t offset = 0; // Count the source bytes accepted.
    while (offset < size) { // Feed the input through a fixed-size stack buffer.
      const size_t available = sizeof(buffer_) - used_; const size_t remaining = size - offset; const size_t count = remaining < available ? remaining : available; // Bound the next copy by available space.
      memcpy(buffer_ + used_, data + offset, count); used_ += count; offset += count; // Copy only the current input segment.
      if (used_ == sizeof(buffer_) && !flushBuffer()) return offset - count; // Stop immediately if the cryptographic update fails.
    }
    return offset; // Tell the serializer how many bytes were accepted.
  }
  bool finish(uint8_t result[32]) { // Complete the fingerprint after all bytes have been written.
    if (!result || !valid_ || !flushBuffer()) return false; // Reject an incomplete or failed digest.
    valid_ = false; return mbedtls_sha256_finish(&context_, result) == 0; // Permit the context to finish only once.
  }
 private:
  bool flushBuffer() { // Feed a pending bounded segment into SHA-256.
    if (!valid_) return false; // Do not update a failed or finished digest.
    if (used_ && mbedtls_sha256_update(&context_, buffer_, used_) != 0) { valid_ = false; return false; } // Preserve an update failure for the caller.
    mbedtls_platform_zeroize(buffer_, used_); used_ = 0; return true; // Clear private bytes after the cryptographic update.
  }
  mbedtls_sha256_context context_{}; uint8_t buffer_[128]{}; size_t used_ = 0; bool valid_ = false; // Keep digest state and buffering bounded.
};
class SettingsValueCodec { // Validate individual settings without modifying active controller state.
 public:
  template <typename T> static bool readScalar(JsonVariantConst input, T &output) { // Require the stored scalar's type and numeric range.
    if (!input.is<T>()) return false; // Reject missing, differently typed or out-of-range values.
    output = input.as<T>(); // Copy the validated value into an isolated candidate.
    return true; // Confirm that the scalar was decoded.
  }
  static bool writeCentivolts(JsonVariant output, uint16_t value) { // Show an exact centivolt setting as ordinary volts.
    char text[8]; // Fit the complete range from zero through 655.35 volts.
    const int used = snprintf(text, sizeof(text), "%u.%02u", unsigned(value / 100U), unsigned(value % 100U)); // Format the exact integer without floating-point rounding.
    if (used <= 0 || static_cast<size_t>(used) >= sizeof(text)) return false; // Reject formatting errors or truncation.
    return output.set(ArduinoJson::JsonString(text, false)); // Copy the readable value into the settings document.
  }
  static bool readCentivolts(JsonVariantConst input, uint16_t &output) { // Decode volts without rounding a protection threshold.
    if (!input.is<const char *>()) return false; // Require the readable voltage text.
    JsonString text = input.as<JsonString>(); // Preserve the full parsed byte length.
    if (!text.c_str() || !text.size() || text.size() > 6 || memchr(text.c_str(), 0, text.size())) return false; // Reject empty, oversized or embedded-NUL input.
    size_t at = 0; uint32_t whole = 0; // Accumulate whole volts without overflowing the supported range.
    while (at < text.size() && text.c_str()[at] >= '0' && text.c_str()[at] <= '9') { whole = whole * 10U + unsigned(text.c_str()[at++] - '0'); if (whole > 655U) return false; } // Consume and bound the whole-voltage portion.
    if (!at) return false; // Require at least one whole-voltage digit.
    uint32_t fraction = 0, fractionDigits = 0; // Track at most two decimal places.
    if (at < text.size() && text.c_str()[at] == '.') { ++at; while (at < text.size() && text.c_str()[at] >= '0' && text.c_str()[at] <= '9' && fractionDigits < 2) { fraction = fraction * 10U + unsigned(text.c_str()[at++] - '0'); ++fractionDigits; } if (!fractionDigits) return false; } // Parse a nonempty fractional portion.
    if (at != text.size()) return false; // Reject signs, extra precision and trailing characters.
    if (fractionDigits == 1) fraction *= 10U; // Interpret one decimal place as tenths of a volt.
    const uint32_t centivolts = whole * 100U + fraction; // Reconstruct the exact persisted integer.
    if (centivolts > UINT16_MAX) return false; // Reject values that cannot fit the original setting.
    output = static_cast<uint16_t>(centivolts); // Apply only the complete validated threshold.
    return true; // Confirm exact conversion.
  }
  static bool writeFloat(JsonVariant output, float value, bool allowUnset) { // Preserve float precision as readable decimal text.
    if (isnan(value)) return allowUnset && output.set(nullptr); // Store an explicitly unset value only where the field allows it.
    if (!isfinite(value)) return false; // Reject infinities and invalid values.
    char text[24]; // Bound the representation of a finite 32-bit float.
    const int used = snprintf(text, sizeof(text), "%.9g", static_cast<double>(value)); // Retain enough significant decimal digits for float reconstruction.
    if (used <= 0 || static_cast<size_t>(used) >= sizeof(text)) return false; // Refuse formatting failures and truncation.
    return output.set(ArduinoJson::JsonString(text, false)); // Copy the decimal text and report allocation failure.
  }
  static bool readFloat(JsonVariantConst input, float &output, bool allowUnset) { // Restore a complete decimal setting or an allowed unset value.
    if (input.isNull()) { if (!allowUnset) return false; output = NAN; return true; } // Preserve an explicit unset value for optional fields.
    if (!input.is<const char *>()) return false; // Require the readable decimal text used in the settings file.
    JsonString text = input.as<JsonString>(); // Keep the full parsed length for validation.
    if (!text.c_str() || !text.size() || text.size() > 64 || memchr(text.c_str(), 0, text.size())) return false; // Reject empty, oversized or embedded-NUL input.
    size_t at = 0; if (text.c_str()[at] == '-') ++at; // Permit a leading negative sign.
    size_t digits = 0; // Require at least one decimal digit.
    while (at < text.size() && text.c_str()[at] >= '0' && text.c_str()[at] <= '9') { ++at; ++digits; } // Consume integer digits.
    if (at < text.size() && text.c_str()[at] == '.') { ++at; while (at < text.size() && text.c_str()[at] >= '0' && text.c_str()[at] <= '9') { ++at; ++digits; } } // Consume optional fractional digits.
    if (!digits) return false; // A sign or decimal point alone is not a number.
    if (at < text.size() && (text.c_str()[at] == 'e' || text.c_str()[at] == 'E')) { ++at; if (at < text.size() && (text.c_str()[at] == '+' || text.c_str()[at] == '-')) ++at; const size_t first = at; while (at < text.size() && text.c_str()[at] >= '0' && text.c_str()[at] <= '9') ++at; if (at == first) return false; } // Require digits after an exponent.
    if (at != text.size()) return false; // Reject whitespace, hexadecimal notation and trailing characters.
    char *end = nullptr; errno = 0; // Detect partial and out-of-range conversions.
    const float value = strtof(text.c_str(), &end); // Convert using the controller's float representation.
    if (end != text.c_str() + text.size() || (errno == ERANGE && value == 0.0f) || !isfinite(value)) return false; // Preserve representable subnormal values while rejecting underflow and overflow.
    output = value; // Apply the validated number to the isolated candidate.
    return true; // Confirm the complete number was decoded.
  }
  static bool readText(JsonVariantConst input, char *output, size_t capacity) { // Restore text without silent truncation.
    if (!input.is<const char *>() || !output || !capacity) return false; // Require a string and a bounded destination.
    JsonString text = input.as<JsonString>(); // Retain the complete parsed byte length.
    if (!text.c_str() || text.size() >= capacity || memchr(text.c_str(), 0, text.size())) return false; // Reject overlong or embedded-NUL data.
    memcpy(output, text.c_str(), text.size()); output[text.size()] = 0; // Copy the full value and terminate it.
    return true; // Confirm that the complete value fits.
  }
  static bool readChoice(JsonVariantConst input, const char *const *names, size_t count, unsigned &output) { // Restore only an explicitly supported named choice.
    if (!input.is<const char *>()) return false; // Require a text choice.
    JsonString text = input.as<JsonString>(); // Keep its complete parsed length for exact matching.
    if (!text.c_str() || memchr(text.c_str(), 0, text.size())) return false; // Reject embedded-NUL data.
    for (size_t i = 0; i < count; ++i) { if (strlen(names[i]) == text.size() && !memcmp(names[i], text.c_str(), text.size())) { output = i; return true; } } // Accept only an exact known label.
    return false; // Reject an unknown choice.
  }
};
class SettingsControlCodec { // Serialize related protection settings as readable, validated groups.
 public:
  static bool writeChargeVoltage(JsonObject out, const ChargeVoltageSettings &value) { // Preserve the exact charger pause, resume and battery limits.
    if (out.isNull()) return false; // Refuse a missing document object.
    out["Enabled"] = value.enabled; // Preserve the owner's shared charge-control selection.
    return SettingsValueCodec::writeCentivolts(out["Pause voltage (V)"].to<JsonVariant>(), value.pauseCv) && SettingsValueCodec::writeCentivolts(out["Resume voltage (V)"].to<JsonVariant>(), value.resumeCv) && SettingsValueCodec::writeCentivolts(out["Battery maximum (V)"].to<JsonVariant>(), value.batteryMaxCv) && out.containsKey("Enabled"); // Store each threshold exactly and detect allocation failures.
  }
  static bool readChargeVoltage(JsonObjectConst in, ChargeVoltageSettings &value) { // Validate a complete charge-voltage group before changing controls.
    if (in.isNull() || in.size() != 4 || !in.containsKey("Enabled") || !in.containsKey("Pause voltage (V)") || !in.containsKey("Resume voltage (V)") || !in.containsKey("Battery maximum (V)")) return false; // Refuse missing and unknown settings.
    ChargeVoltageSettings candidate{}; // Keep rejected values separate from the caller's candidate.
    if (!SettingsValueCodec::readScalar(in["Enabled"], candidate.enabled) || !SettingsValueCodec::readCentivolts(in["Pause voltage (V)"], candidate.pauseCv) || !SettingsValueCodec::readCentivolts(in["Resume voltage (V)"], candidate.resumeCv) || !SettingsValueCodec::readCentivolts(in["Battery maximum (V)"], candidate.batteryMaxCv) || !candidate.valid()) return false; // Preserve the existing protection ordering and maximum.
    value = candidate; return true; // Return only the complete validated group.
  }
  static bool writeCells(JsonObject out, const ChargeCurrentLimitSettings::CellProfile &p) { // Share the same human-readable table between the SD file and dashboard.
    if (out.isNull() || !p.valid()) return false; // Do not publish an incomplete draft.
    out["through_c"]=p.throughC; out["mid_pct"]=p.midPct; out["high_pct"]=p.highPct; // Save all user-selectable breakpoints.
    JsonArray rows=out["bands"].to<JsonArray>(); // Adjacent temperatures share a single boundary.
    for (uint8_t i=0;i<p.count;++i) { // Preserve the entered order exactly.
      const auto &r=p.bands[i]; JsonObject row=rows.add<JsonObject>(); // One step per row.
      row["from_c"]=r.fromC; row["above"]=r.above; // Store the inclusive or exclusive comparison.
      JsonArray rates=row["rates"].to<JsonArray>(); // Specify all three charge levels.
      for (float rate:r.rates) if (!rates.add(rate)) return false; // Reject a partial allocation.
      if (row.size()!=3) return false; // An omitted comparison changes behavior.
    } // End row encoding.
    return rows.size()==p.count && out.size()==4; // Require the complete profile.
  } // End cell table serialization.
  static bool readCells(JsonObjectConst in,ChargeCurrentLimitSettings::CellProfile &p) { // The same validation serves settings edits, recovery and startup.
    ChargeCurrentLimitSettings::CellProfile next{}; // Keep the last valid table until the new one is complete.
    JsonArrayConst rows=in["bands"].as<JsonArrayConst>(); // Reject nulls, missing columns and excess rows.
    if (in.size()!=4 || !rows.size() || rows.size()>next.maxBands || !SettingsValueCodec::readScalar(in["through_c"],next.throughC) || // Temperatures may be negative.
        !SettingsValueCodec::readScalar(in["mid_pct"],next.midPct) || !SettingsValueCodec::readScalar(in["high_pct"],next.highPct)) return false; // No implicit SOC divisions.
    for (JsonObjectConst row:rows) { // Read only named, complete steps.
      auto &r=next.bands[next.count++]; const auto rates=row["rates"].as<JsonArrayConst>(); // Reject malformed current columns.
      if (row.size()!=3 || rates.size()!=3 || !SettingsValueCodec::readScalar(row["from_c"],r.fromC) || !SettingsValueCodec::readScalar(row["above"],r.above)) return false; // No silent sorting.
      for (uint8_t j=0;j<3;++j) if (!SettingsValueCodec::readScalar(rates[j],r.rates[j])) return false; // Strings and nulls are not rates.
    } // End row decoding.
    if (!next.valid()) return false; // Reject non-finite, negative rates and nonascending boundaries.
    p=next; return true; // Publish the complete validated table.
  } // End profile decoding.
  static bool writeChargeCurrent(JsonObject out, const ChargeCurrentLimitSettings &value) { // Preserve the existing shared charge-current settings.
    if (out.isNull()) return false; // Refuse a missing document object.
    if (!value.valid()) return false; // Never encode invalid charger permissions.
    if (value.lineConfigured) { // Keep prior SD records stable until a Line Power selection is saved.
      JsonObject line=out["Line Power"].to<JsonObject>(); // One installation setting for both AC decisions.
      line["Supply (A)"]=value.line.supplyA; line["Restart (ms)"]=value.line.restartMs; // Store the chosen connection and quiet period.
      line["Full draw (A)"]=value.line.fullDrawA; line["Reserve (A)"]=value.line.reserveA; // Keep input separate from DC output.
      if (value.lineMeterId[0]) line["Monitor"]=ArduinoJson::JsonString(value.lineMeterId,false); // Preserve an explicitly selected aggregate meter.
      if (line.size()!=4U+unsigned(value.lineMeterId[0]!=0)) return false; // Do not accept a partial AC section.
    } // End optional AC settings.
    if (value.savedCells.count) { // Persist Custom even while a different profile is active.
      out["Use custom cells"]=value.custom; // The selection and the table are independent.
      if (!out.containsKey("Use custom cells") || !writeCells(out["Custom cells"].to<JsonObject>(),value.savedCells)) return false; // Encode both or neither.
    } // End optional profile.
    if (value.lf230 || value.lineChargerA || value.vehicleChargerA || value.preheat || value.preheatTargetC!=12.0f || value.stageMs!=5000) { // Leave old settings byte-compatible until the owner chooses the new profile or records ratings.
      out["EVE LF230"] = value.lf230; // Never infer a battery type from its size.
      out["Preheat"]=value.preheat; out["Stage interval (ms)"]=value.stageMs; // Retain assisted heat and the first fresh sample interval.
      if(!out.containsKey("Preheat") || !out.containsKey("Stage interval (ms)") || !SettingsValueCodec::writeFloat(out["Preheat target (C)"].to<JsonVariant>(),value.preheatTargetC,false))return false; // Fail an incomplete write.
      if (!out.containsKey("EVE LF230") || !SettingsValueCodec::writeFloat(out["Line charger (A)"].to<JsonVariant>(),value.lineChargerA,false) || !SettingsValueCodec::writeFloat(out["Vehicle charger (A)"].to<JsonVariant>(),value.vehicleChargerA,false)) return false; // Persist all new settings together.
    } // Leave the old five fields readable on unchanged banks.
    out["Configured"] = value.configured; out["Allow manual override"] = value.overrideManual; out["Minimum off time (ms)"] = value.minimumOffMs; // Preserve the owner's selections and timing.
    return SettingsValueCodec::writeFloat(out["Current limit (A)"].to<JsonVariant>(), value.ceilingA, false) && SettingsValueCodec::writeFloat(out["Resume current (A)"].to<JsonVariant>(), value.recoveryA, false) && out.containsKey("Configured") && out.containsKey("Allow manual override") && out.containsKey("Minimum off time (ms)"); // Preserve both current thresholds and detect allocation failure.
  }
  static bool readChargeCurrent(JsonObjectConst in, ChargeCurrentLimitSettings &value) { // Validate a complete charge-current group.
    const bool hasLine=in.containsKey("Line Power"),hasCustom=in.containsKey("Custom cells"); // Accept existing short and extended records.
    if (hasCustom!=in.containsKey("Use custom cells")) return false; // A missing selector or table cannot silently disable protection.
    const size_t baseKeys=in.size()-unsigned(hasLine)-2U*unsigned(hasCustom); // Count the original keys independently.
    if (in.isNull() || (baseKeys != 5 && baseKeys != 11) || !in.containsKey("Configured") || !in.containsKey("Allow manual override") || !in.containsKey("Minimum off time (ms)") || !in.containsKey("Current limit (A)") || !in.containsKey("Resume current (A)")) return false; // Reject missing and unknown settings.
    ChargeCurrentLimitSettings candidate{}; // Build an isolated group for validation.
    if (hasLine) { // Validate all four AC values before they take effect.
      const auto line=in["Line Power"].as<JsonObjectConst>(); candidate.lineConfigured=true; // An explicit connection persists across restarts.
      if (line.containsKey("Monitor")) { // Keep previous single-monitor installations compatible.
        const char *id=line["Monitor"].as<const char *>(); // Reject invalid or truncated IDs.
        if (!id || !*id || strlen(id)>=sizeof(candidate.lineMeterId) || strspn(id,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")!=strlen(id)) return false; // A replacement needs a deliberate selection.
        strlcpy(candidate.lineMeterId,id,sizeof(candidate.lineMeterId)); // Preserve the exact registry identity.
      } // End optional meter ownership.
      if (line.size()!=4U+unsigned(candidate.lineMeterId[0]!=0) || !SettingsValueCodec::readScalar(line["Supply (A)"],candidate.line.supplyA) || !SettingsValueCodec::readScalar(line["Restart (ms)"],candidate.line.restartMs) || // Whole-number timing and supply.
          !SettingsValueCodec::readScalar(line["Full draw (A)"],candidate.line.fullDrawA) || !SettingsValueCodec::readScalar(line["Reserve (A)"],candidate.line.reserveA)) return false; // Fractional AC allowances are permitted.
    } // End Line Power decoding.
    if (hasCustom && (!SettingsValueCodec::readScalar(in["Use custom cells"],candidate.custom) || !readCells(in["Custom cells"].as<JsonObjectConst>(),candidate.savedCells))) return false; // Check inactive tables too.
    if (baseKeys==11 && (!SettingsValueCodec::readScalar(in["EVE LF230"],candidate.lf230) || !SettingsValueCodec::readFloat(in["Line charger (A)"],candidate.lineChargerA,false) || !SettingsValueCodec::readFloat(in["Vehicle charger (A)"],candidate.vehicleChargerA,false))) return false; // An incomplete extended profile must never become fixed-current on reboot.
    if(baseKeys==11 && (!SettingsValueCodec::readScalar(in["Preheat"],candidate.preheat) || !SettingsValueCodec::readScalar(in["Stage interval (ms)"],candidate.stageMs) || !SettingsValueCodec::readFloat(in["Preheat target (C)"],candidate.preheatTargetC,false)))return false; // Reject a partial adaptive profile.
    if (!SettingsValueCodec::readScalar(in["Configured"], candidate.configured) || !SettingsValueCodec::readScalar(in["Allow manual override"], candidate.overrideManual) || !SettingsValueCodec::readScalar(in["Minimum off time (ms)"], candidate.minimumOffMs) || !SettingsValueCodec::readFloat(in["Current limit (A)"], candidate.ceilingA, false) || !SettingsValueCodec::readFloat(in["Resume current (A)"], candidate.recoveryA, false) || !candidate.valid()) return false; // Keep the current-limit hysteresis and timing checks.
    value = candidate; return true; // Return only the complete validated group.
  }
  static bool writeInverterSoc(JsonObject out, const InverterSocSettings &value) { // Preserve the inverter's configured battery thresholds.
    if (out.isNull()) return false; // Refuse a missing document object.
    return SettingsValueCodec::writeFloat(out["Cutoff (%)"].to<JsonVariant>(), value.cutoffPct, false) && SettingsValueCodec::writeFloat(out["Restart (%)"].to<JsonVariant>(), value.restartPct, false) && SettingsValueCodec::writeFloat(out["Reserve (%)"].to<JsonVariant>(), value.reservePct, false); // Preserve each percentage without float truncation.
  }
  static bool readInverterSoc(JsonObjectConst in, InverterSocSettings &value) { // Validate a complete inverter threshold group.
    if (in.isNull() || in.size() != 3 || !in.containsKey("Cutoff (%)") || !in.containsKey("Restart (%)") || !in.containsKey("Reserve (%)")) return false; // Refuse missing and unknown settings.
    InverterSocSettings candidate{}; // Keep invalid values away from the caller's candidate.
    if (!SettingsValueCodec::readFloat(in["Cutoff (%)"], candidate.cutoffPct, false) || !SettingsValueCodec::readFloat(in["Restart (%)"], candidate.restartPct, false) || !SettingsValueCodec::readFloat(in["Reserve (%)"], candidate.reservePct, false) || !candidate.valid()) return false; // Preserve the existing threshold order and range.
    value = candidate; return true; // Return only the complete validated group.
  }
  static bool writeInverterRemote(JsonObject out, const InverterRemoteSettings &value) { // Preserve the configured inverter remote interface.
    if (out.isNull()) return false; // Refuse a missing document object.
    static const char *const modes[] = {"Unconfigured", "Maintained", "Pulse toggle"}; // Give each supported interface a readable label.
    const unsigned selected = static_cast<unsigned>(value.mode); if (selected >= sizeof(modes) / sizeof(modes[0])) return false; // Refuse an unknown saved interface mode.
    out["Interface"] = modes[selected]; out["Automatic SOC control"] = value.automaticSocEnabled; // Persist the switch type and ownership exactly once.
    out["Pulse duration (ms)"] = value.pulseDurationMs; out["Feedback timeout (ms)"] = value.feedbackTimeoutMs; // Preserve the configured timing values.
    return out.size() == 4; // Require both timings and both settings.
  }
  static bool readInverterRemote(JsonObjectConst in, InverterRemoteSettings &value) { // Validate the complete inverter interface candidate.
    const bool legacy = in.containsKey("Interface confirmed"); // Read an old SD file without changing previously inactive outputs.
    if (in.isNull() || in.size() != (legacy ? 5U : 4U) || !in.containsKey("Interface") || !in.containsKey("Automatic SOC control") || !in.containsKey("Pulse duration (ms)") || !in.containsKey("Feedback timeout (ms)")) return false; // Reject unknown or missing fields.
    bool wasEnabled = true; // Current files select operation through the mode.
    if (legacy && !SettingsValueCodec::readScalar(in["Interface confirmed"], wasEnabled)) return false; // Accept only the old boolean type.
    static const char *const modes[] = {"Unconfigured", "Maintained", "Pulse toggle"}; unsigned selected = 0; // Match only supported interface names.
    InverterRemoteSettings candidate{}; // Keep invalid timing or mode data isolated.
    if (!SettingsValueCodec::readChoice(in["Interface"], modes, sizeof(modes) / sizeof(modes[0]), selected) || !SettingsValueCodec::readScalar(in["Automatic SOC control"], candidate.automaticSocEnabled) || !SettingsValueCodec::readScalar(in["Pulse duration (ms)"], candidate.pulseDurationMs) || !SettingsValueCodec::readScalar(in["Feedback timeout (ms)"], candidate.feedbackTimeoutMs)) return false; // Validate every field before selecting the interface.
    candidate.mode = static_cast<InverterRemoteMode>(selected); if (!candidate.valid()) return false; // Reject invalid timing before accepting the interface.
    if (legacy && !wasEnabled && candidate.mode != InverterRemoteMode::UNCONFIGURED) candidate = InverterRemoteSettings{}; // Never activate a previously inactive legacy switch during migration.
    value = candidate; return true; // Return only the complete validated interface.
  }
};
class SettingsControllerCodec { // Preserve controller settings that are not duplicated device identities.
 public:
  static bool validBatteryConfigurationValues(const char *chemistry, float capacityAh, const char *monitorId) { // Validate only the persisted battery profile values without copying the complete controller configuration.
    using Config=ControllerConfiguration; // Keep the five supported chemistry labels explicit.
    bool chemistryKnown=false; for (unsigned i=0;chemistry && i<Config::profileCount;++i) if (!strcmp(chemistry,Config::profileKey(i))) chemistryKnown=true; // Share the validated on-card choices.
    if (!chemistryKnown || !isfinite(capacityAh) || capacityAh < 0.0f || capacityAh > 100000.0f || !monitorId || !monitorId[0]) return false; // Allow zero capacity as unspecified but never a negative or oversized value.
    if (!strcmp(monitorId, "auto") || !strcmp(monitorId, "voltage_only")) return true; // Keep the two non-device selections independent of registry order.
    for (const char *cursor = monitorId; *cursor; ++cursor) if (!(isalnum(static_cast<unsigned char>(*cursor)) || *cursor == '_' || *cursor == '-')) return false; // Permit only stable registry ID characters.
    return true; // A caller with the candidate registry must still verify the named enabled bank monitor.
  }
  static bool validBatteryConfiguration(const ControllerConfiguration &value) { // Validate a complete controller's persisted battery profile fields.
    for (unsigned i=0;i<value.profileCount;++i) if (!value.chargeProfiles[i].valid(!strcmp(value.profileKey(i),"lifepo4"))) return false; // Check inactive curves too before storing them.
    return validBatteryConfigurationValues(value.batteryChemistry, value.batteryCapacityAh, value.batteryMonitorId); // Reuse the bounded field validator without a second policy definition.
  }
  static bool writeBatteryConfiguration(JsonObject out, const ControllerConfiguration &value) { // Export the optional battery profile as one readable grouped field.
    if (out.isNull() || !validBatteryConfiguration(value)) return false; // Refuse malformed profile values before allocating document members.
    out["Chemistry"] = ArduinoJson::JsonString(value.batteryChemistry, false); // Preserve the selected chemistry without exposing a hidden default.
    if (!SettingsValueCodec::writeFloat(out["Capacity (Ah)"].to<JsonVariant>(), value.batteryCapacityAh, false)) return false; // Preserve zero as an explicit unspecified capacity.
    out["Monitor ID"] = ArduinoJson::JsonString(value.batteryMonitorId, false); // Preserve automatic, voltage-only or named monitor selection.
    JsonObject profiles; // Omit the optional group on existing cards until the first curve is entered.
    for (unsigned i=0;i<value.profileCount;++i) { // Persist every configured chemistry across selection changes.
      const auto &p=value.chargeProfiles[i]; if (!p.configured()) continue; // Do not serialize empty placeholders.
      if (profiles.isNull()) profiles=out["Charge profiles"].to<JsonObject>(); // Use one nested group in the existing settings file.
      auto row=profiles[value.profileKey(i)].to<JsonObject>(); // Human-readable voltage and current units belong to each value.
      const auto put=[&](const char *key,float number){return SettingsValueCodec::writeFloat(row[key].to<JsonVariant>(),number,false);}; // Use the established round-trip float encoding.
      if (!put("Maximum (V)",p.ceilingV)||!put("Resume (V)",p.resumeV)||!put("Absorption (V)",p.absorptionV)||!put("Float (V)",p.floatV)||!put("Temperature (mV per C)",p.coefficient)||!put("Charged (V)",p.chargedV)||!put("Tail current (A)",p.tailA)) return false; // Reject partial allocation.
      row["Detection (s)"]=p.qualifyS; row["Storage interval (days)"]=p.intervalDays; // Periodic storage charging is opt-in.
      if (row.size()!=9U) return false; // A truncated profile cannot be committed.
    } // Preserve all inactive curves.
    return out.size()==3U+unsigned(!profiles.isNull()); // Preserve the original three-field shape when no profile is configured.
  } // End bank settings serialization.
  static bool readBatteryConfiguration(JsonObjectConst in, ControllerConfiguration &value) { // Read original cards and explicit profiles through a single path.
    const bool supplied=in.containsKey("Charge profiles"); // Absence means the owner has not supplied any manufacturer settings.
    if (in.isNull() || in.size()!=3U+unsigned(supplied) || !in.containsKey("Chemistry") || !in.containsKey("Capacity (Ah)") || !in.containsKey("Monitor ID")) return false; // Reject mislabeled groups.
    const auto profiles=in["Charge profiles"].as<JsonObjectConst>(); // Preserve previously valid cards with no group.
    if (supplied && (profiles.isNull() || !profiles.size())) return false; // Do not silently drop corrupted profiles.
    unsigned decoded=0; // Count recognized names to reject unsupported chemistry keys.
    for (unsigned i=0;i<value.profileCount;++i) { // Do not retain curves removed in a restored card document.
      auto &p=value.chargeProfiles[i]; p={}; const char *key=value.profileKey(i); // Reset the candidate, leaving live settings untouched.
      if (!profiles.containsKey(key)) continue; // Unconfigured chemistry.
      const auto row=profiles[key].as<JsonObjectConst>(); if (row.size()!=9U) return false; // Never assume missing thresholds.
      const auto get=[&](const char *name,float &v){return SettingsValueCodec::readFloat(row[name],v,false);}; // Parse using the same format as all other bank values.
      if (!get("Maximum (V)",p.ceilingV)||!get("Resume (V)",p.resumeV)||!get("Absorption (V)",p.absorptionV)||!get("Float (V)",p.floatV)||!get("Temperature (mV per C)",p.coefficient)||!get("Charged (V)",p.chargedV)||!get("Tail current (A)",p.tailA)) return false; // Reject a partial or non-finite curve.
      if (!SettingsValueCodec::readScalar(row["Detection (s)"],p.qualifyS)||!SettingsValueCodec::readScalar(row["Storage interval (days)"],p.intervalDays)||!p.configured()||!p.valid(!strcmp(key,"lifepo4"))) return false; // Validate limits and recovery before application.
      ++decoded; // Recognized one complete profile.
    } // End profile restore.
    if (decoded!=profiles.size()) return false; // Never lose an unknown profile by silently resaving it.
    char chemistry[sizeof(value.batteryChemistry)] = {}, monitorId[sizeof(value.batteryMonitorId)] = {}; float capacityAh = 0.0f; // Keep only the small grouped candidate on the stack.
    if (!SettingsValueCodec::readText(in["Chemistry"], chemistry, sizeof(chemistry)) || !SettingsValueCodec::readFloat(in["Capacity (Ah)"], capacityAh, false) || !SettingsValueCodec::readText(in["Monitor ID"], monitorId, sizeof(monitorId)) || !validBatteryConfigurationValues(chemistry, capacityAh, monitorId)) return false; // Apply only the complete bounded profile.
    strlcpy(value.batteryChemistry, chemistry, sizeof(value.batteryChemistry)); value.batteryCapacityAh = capacityAh; strlcpy(value.batteryMonitorId, monitorId, sizeof(value.batteryMonitorId)); // Copy validated fields without retaining an unbounded temporary.
    return true; // Confirm that the isolated group is ready for the controller candidate.
  }
  static bool writeCabin(JsonObject out, const ControllerConfiguration::CabinProfile &profile) { // Serialize a complete optional thermostat profile into the existing settings file.
    if (out.isNull() || !profile.valid()) return false; // Retain the previously verified document on invalid input.
    out["Mode"] = ArduinoJson::JsonString(profile.mode,false); // Use readable mode names even for physical edits of the card.
    if (profile.outputChannel) out["Heat request output"] = profile.outputChannel; // Old profiles keep their original shape and no hardware assignment.
    out["Minimum on (s)"] = profile.minimumOnS; out["Minimum off (s)"] = profile.minimumOffS; // Zero records missing equipment timing.
    return SettingsValueCodec::writeFloat(out["Target (C)"].to<JsonVariant>(),profile.targetC,true) && // An unset target has no numerical substitute.
           SettingsValueCodec::writeFloat(out["Freeze protection (C)"].to<JsonVariant>(),profile.freezeC,true) && // Keep freeze policy separate from comfort heat.
           SettingsValueCodec::writeFloat(out["Differential (C)"].to<JsonVariant>(),profile.differentialC,true) && out.size()==6U+unsigned(profile.outputChannel!=0); // Reject a truncated group.
  } // End optional profile encoding.
  static bool readCabin(JsonObjectConst in, ControllerConfiguration::CabinProfile &profile) { // Decode an entire group before allowing a live swap.
    const bool wired=in.containsKey("Heat request output"); // Accept both the original profile and the explicit output assignment.
    profile.outputChannel=0; // Never inherit an assignment from another card.
    if (wired && (!SettingsValueCodec::readScalar(in["Heat request output"],profile.outputChannel) || profile.outputChannel>8)) return false; // Reject impossible board channels.
    if (in.size()!=6U+unsigned(wired) || !in.containsKey("Target (C)") || !in.containsKey("Freeze protection (C)") || !in.containsKey("Differential (C)")) return false; // A missing field differs from an explicit null.
    return SettingsValueCodec::readText(in["Mode"],profile.mode,sizeof(profile.mode)) && // Check the string capacity before the policy name.
           SettingsValueCodec::readScalar(in["Minimum on (s)"],profile.minimumOnS) && SettingsValueCodec::readScalar(in["Minimum off (s)"],profile.minimumOffS) && // Bound both whole-second delays.
           SettingsValueCodec::readFloat(in["Target (C)"],profile.targetC,true) && SettingsValueCodec::readFloat(in["Freeze protection (C)"],profile.freezeC,true) && // Read either temperature without inventing a setpoint.
           SettingsValueCodec::readFloat(in["Differential (C)"],profile.differentialC,true) && profile.valid(); // Reject inconsistent or incomplete active modes.
  } // End optional profile decoding.
  static bool write(JsonObject out, const ControllerConfiguration &value) { // Export the complete controller settings candidate.
    if (out.isNull()) return false; // Refuse a missing settings object.
    if (!SettingsControlCodec::writeChargeVoltage(out["Charge voltage"].to<JsonObject>(), value.chargeVoltage)) return false; // Preserve the complete charge voltage group.
    if (!SettingsControlCodec::writeChargeCurrent(out["Charge current limit"].to<JsonObject>(), value.chargeCurrentLimit)) return false; // Preserve the complete charge current limit group.
    if (!SettingsControlCodec::writeInverterSoc(out["Inverter battery thresholds"].to<JsonObject>(), value.inverterSoc)) return false; // Preserve the complete inverter battery thresholds group.
    if (!SettingsControlCodec::writeInverterRemote(out["Inverter remote interface"].to<JsonObject>(), value.inverterRemote)) return false; // Preserve the complete inverter remote interface group.
    if (!writeBatteryConfiguration(out["Battery configuration"].to<JsonObject>(), value)) return false; // Preserve the optional battery profile in the authoritative SD document.
    if (value.furnace.configured() && !writeCabin(out["Cabin thermostat"].to<JsonObject>(),value.furnace)) return false; // Save a configured thermostat with the controller.
    out["History recording interval (seconds)"] = value.loggingIntervalSeconds; // Preserve history recording interval (seconds).
    out["Card space kept free (MiB)"] = value.loggingReserveMiB; // Preserve card space kept free (mib).
    out["Commissioning complete"] = value.commissioned; // Preserve commissioning complete.
    out["Charger service enabled"] = value.chargerServiceEnabled; // Preserve charger service enabled.
    out["Battery hardware identity"] = ArduinoJson::JsonString(value.jbdHardwareId, false); // Copy the complete battery hardware identity.
    out["Battery software version"] = value.jbdSoftwareVersion; // Preserve battery software version.
    out["TriStar Modbus port"] = value.TriStar60Port; // Preserve tristar modbus port.
    out["ProStar USB baud rate"] = value.ProStar40UsbBaud; // Preserve prostar usb baud rate.
    if (!value.transfer.valid()) return false; // Reject malformed pairs even in an in-memory save.
    if (value.transfer.design != TransferDesign::UNCONFIRMED) { // Preserve the old file representation until hardware is explicitly assigned.
      JsonObject hardware = out["Transfer hardware"].to<JsonObject>(); // Group the pair and selector in one setting.
      hardware["Design"] = value.transfer.name(); // The two modes never share an output driver.
      hardware["Inverter output"] = value.transfer.inverter; // Preserve the owner-assigned source A channel.
      hardware["Line Power output"] = value.transfer.linePower; // Preserve the owner-assigned source B channel.
      if (value.transfer.keepOffOnRestart) hardware["Keep off on restart"] = true; // Keep the original three-field form for Auto and legacy installations.
      if (hardware.size() != 3U + unsigned(value.transfer.keepOffOnRestart)) return false; // A missing preference would lose the saved stop.
    } // Old cards remain readable with no active transfer design.
    out["Transfer assist output channel"] = value.atsTransferAssistOutputChannel; // Preserve transfer assist output channel.
    out["Transfer assist output active high"] = value.atsTransferAssistOutputActiveHigh; // Preserve transfer assist output active high.
    out["Camper DC output channel"] = value.camperDcMasterOutputChannel; // Preserve camper dc output channel.
    out["Camper DC output active high"] = value.camperDcMasterOutputActiveHigh; // Preserve camper dc output active high.
    out["Camper DC manual mode"] = value.camperDcMode; // Preserve camper dc manual mode.
    out["Inverter manual mode"] = value.inverterManualMode; // Preserve inverter manual mode.
    out["Cabinet fan output channel"] = value.fanOutputChannel; // Preserve cabinet fan output channel.
    out["Cabinet fan output active high"] = value.fanOutputActiveHigh; // Preserve cabinet fan output active high.
    out["Spare output channel"] = value.spareOutputChannel; // Preserve spare output channel.
    { JsonArray names = out["Output names"].to<JsonArray>(); if (names.isNull()) return false; for (size_t i = 0; i < 8; ++i) if (!names.add(ArduinoJson::JsonString(value.relayOutputNames[i], false))) return false; } // Copy each configured output name.
    out["Water heater output channel"] = value.surplusHeatingChannel; // Preserve water heater output channel.
    out["Source B input channel"] = value.bAcPresentInputChannel; // Preserve source b input channel.
    out["Source B input active low"] = value.bAcPresentInputActiveLow; // Preserve source b input active low.
    out["Transfer position A input channel"] = value.atsPositionAInputChannel; // Preserve transfer position a input channel.
    out["Transfer position A input active low"] = value.atsPositionAInputActiveLow; // Preserve transfer position a input active low.
    out["Transfer position B input channel"] = value.atsPositionBInputChannel; // Preserve transfer position b input channel.
    out["Transfer position B input active low"] = value.atsPositionBInputActiveLow; // Preserve transfer position b input active low.
    out["Use camper output voltage feedback"] = value.atsUseOutputVoltageFeedback; // Preserve use camper output voltage feedback.
    out["Inverter feedback enabled"] = value.inverterFeedbackEnabled; // Preserve the saved feedback selection independently of its input channel.
    out["Generator feedback enabled"] = value.generatorFeedbackEnabled; // Preserve whether the generator's running feedback is used.
    out["Automatic source A priority"] = value.atsAutomaticAPriority; // Preserve automatic source a priority.
    out["Camper AC input channel"] = value.camperAcPresentInputChannel; // Preserve camper ac input channel.
    out["Camper AC input active low"] = value.camperAcPresentInputActiveLow; // Preserve camper ac input active low.
    out["Spare input 1 channel"] = value.spareInput1Channel; // Preserve spare input 1 channel.
    out["Spare input 2 channel"] = value.spareInput2Channel; // Preserve spare input 2 channel.
    out["Natural transfer grace (ms)"] = value.atsNaturalTransferGraceMs; // Preserve natural transfer grace (ms).
    out["Transfer timeout (ms)"] = value.atsTransferTimeoutMs; // Preserve transfer timeout (ms).
    out["Default automation output active high"] = value.automationOutputsActiveHigh; // Preserve default automation output active high.
    { static const char *const choices[] = {"Active", "Storage"}; const unsigned choice = static_cast<unsigned>(value.operatingMode); if (choice >= sizeof(choices) / sizeof(choices[0])) return false; out["Operating mode"] = choices[choice]; } // Preserve the configured operating mode.
    if (!SettingsValueCodec::writeFloat(out["Active charge target (%)"].to<JsonVariant>(), value.activeSocTargetPct, false)) return false; // Preserve active charge target (%) without float truncation.
    if (!SettingsValueCodec::writeFloat(out["Storage charge start (%)"].to<JsonVariant>(), value.storageSocLowPct, false)) return false; // Preserve storage charge start (%) without float truncation.
    if (!SettingsValueCodec::writeFloat(out["Storage charge stop (%)"].to<JsonVariant>(), value.storageSocHighPct, false)) return false; // Preserve storage charge stop (%) without float truncation.
    out["Balancing start difference (mV)"] = value.balanceStartMv; // Preserve balancing start difference (mv).
    out["Balancing stop difference (mV)"] = value.balanceClearMv; // Preserve balancing stop difference (mv).
    out["Balancing delay (seconds)"] = value.balanceDelaySeconds; // Preserve balancing delay (seconds).
    if (!SettingsValueCodec::writeFloat(out["Storage charge ceiling (%)"].to<JsonVariant>(), value.storageSocCeilingPct, false)) return false; // Preserve storage charge ceiling (%) without float truncation.
    if (!SettingsValueCodec::writeFloat(out["Critical load disconnect (%)"].to<JsonVariant>(), value.criticalLoadShedSocPct, false)) return false; // Preserve critical load disconnect (%) without float truncation.
    if (!SettingsValueCodec::writeFloat(out["Critical load reconnect (%)"].to<JsonVariant>(), value.criticalLoadRestoreSocPct, false)) return false; // Preserve critical load reconnect (%) without float truncation.
    if (!SettingsValueCodec::writeFloat(out["Water heater minimum surplus (W)"].to<JsonVariant>(), value.surplusHeatingMinimumW, false)) return false; // Preserve water heater minimum surplus (w) without float truncation.
    if (!SettingsValueCodec::writeFloat(out["Water heater estimated power (W)"].to<JsonVariant>(), value.surplusHeatingEstimatedW, false)) return false; // Preserve water heater estimated power (w) without float truncation.
    out["Allow battery assisted water heating"] = value.surplusHeatingBatteryAssist; // Preserve allow battery assisted water heating.
    if (!SettingsValueCodec::writeFloat(out["Water heater minimum battery charge (%)"].to<JsonVariant>(), value.surplusHeatingMinimumSocPct, false)) return false; // Preserve water heater minimum battery charge (%) without float truncation.
    if (!SettingsValueCodec::writeFloat(out["Water heater battery temperature limit (C)"].to<JsonVariant>(), value.surplusHeatingMaximumBatteryC, false)) return false; // Preserve water heater battery temperature limit (c) without float truncation.
    out["Battery heater control enabled"] = value.batteryHeaterControlEnabled; // Preserve battery heater control enabled.
    { static const char *const choices[] = {"Off", "Auto", "On"}; const unsigned choice = static_cast<unsigned>(value.batteryHeaterMode); if (choice >= sizeof(choices) / sizeof(choices[0])) return false; out["Battery heater mode"] = choices[choice]; } // Preserve the configured battery heater mode.
    if (!SettingsValueCodec::writeFloat(out["Battery heater start temperature (C)"].to<JsonVariant>(), value.batteryHeaterStartC, false)) return false; // Preserve battery heater start temperature (c) without float truncation.
    if (!SettingsValueCodec::writeFloat(out["Battery heater stop temperature (C)"].to<JsonVariant>(), value.batteryHeaterStopC, false)) return false; // Preserve battery heater stop temperature (c) without float truncation.
    if (!SettingsValueCodec::writeFloat(out["Battery heater coldest probe target (C)"].to<JsonVariant>(), value.batteryHeaterTargetC, false)) return false; // Store the completion target independently from the warmest-probe cutoff.
    if (!SettingsValueCodec::writeFloat(out["Battery heater maximum temperature (C)"].to<JsonVariant>(), value.batteryHeaterMaximumC, false)) return false; // Preserve battery heater maximum temperature (c) without float truncation.
    if (!SettingsValueCodec::writeFloat(out["Battery heater estimated power (W)"].to<JsonVariant>(), value.batteryHeaterEstimatedW, false)) return false; // Preserve battery heater estimated power (w) without float truncation.
    out["Generator automatic enabled"] = value.generatorAutomaticEnabled; // Preserve generator automatic enabled.
    out["Generator manual mode"] = value.generatorManualMode; // Preserve generator manual mode.
    out["Generator battery thresholds configured"] = value.generatorSocConfigured; // Preserve generator battery thresholds configured.
    if (!SettingsValueCodec::writeFloat(out["Generator start battery charge (%)"].to<JsonVariant>(), value.generatorStartSocPct, true)) return false; // Preserve generator start battery charge (%) without float truncation.
    if (!SettingsValueCodec::writeFloat(out["Generator stop battery charge (%)"].to<JsonVariant>(), value.generatorRecoverySocPct, true)) return false; // Preserve generator stop battery charge (%) without float truncation.
    { static const char *const choices[] = {"Contact", "Pulse", "Latched"}; const unsigned choice = static_cast<unsigned>(value.generatorInterface); if (choice >= sizeof(choices) / sizeof(choices[0])) return false; out["Generator interface"] = choices[choice]; } // Preserve the configured generator interface.
    out["Generator start timeout (ms)"] = value.generatorStartTimeoutMs; // Preserve generator start timeout (ms).
    out["Generator stop timeout (ms)"] = value.generatorStopTimeoutMs; // Preserve generator stop timeout (ms).
    out["Generator warmup (ms)"] = value.generatorWarmupMs; // Preserve generator warmup (ms).
    out["Generator cooldown (ms)"] = value.generatorCooldownMs; // Preserve generator cooldown (ms).
    out["Generator minimum runtime (ms)"] = value.generatorMinimumRuntimeMs; // Preserve generator minimum runtime (ms).
    out["Generator minimum off time (ms)"] = value.generatorMinimumOffMs; // Preserve generator minimum off time (ms).
    out["Generator restart lockout (ms)"] = value.generatorRestartLockoutMs; // Preserve generator restart lockout (ms).
    if (!SettingsValueCodec::writeFloat(out["Cabinet fan on temperature (C)"].to<JsonVariant>(), value.fanOnC, false)) return false; // Preserve cabinet fan on temperature (c) without float truncation.
    if (!SettingsValueCodec::writeFloat(out["Cabinet fan off temperature (C)"].to<JsonVariant>(), value.fanOffC, false)) return false; // Preserve cabinet fan off temperature (c) without float truncation.
    return out.size() == (value.transfer.design == TransferDesign::UNCONFIRMED ? 78U : 79U) + unsigned(value.furnace.configured()); // Require the full controller record including the battery profile and independent coldest-probe target.
  }
  static bool read(JsonObjectConst in, ControllerConfiguration &value) { // Restore settings into an isolated controller candidate.
    const bool hasHardware = in.containsKey("Transfer hardware"); // A missing design keeps pre-conversion cards locked.
    value.furnace=ControllerConfiguration::CabinProfile{}; // Clear a prior setting when restoring an older file without a thermostat.
    const bool hasCabin=in.containsKey("Cabin thermostat"); // Keep all earlier cards readable.
    if (hasCabin && !readCabin(in["Cabin thermostat"].as<JsonObjectConst>(),value.furnace)) return false; // Restore only a validated group.
    const bool hasBatteryConfiguration = in.containsKey("Battery configuration"); // Older cards omit this optional group and retain the seeded defaults.
    if (in.isNull() || in.size() != (in.containsKey("Battery heater coldest probe target (C)") ? 77U : 76U) + unsigned(hasHardware) + unsigned(hasBatteryConfiguration) + unsigned(hasCabin)) return false; // Reject unknown extra fields while preserving old documents.
    value.transfer = TransferHardware{}; // Never inherit an armed mode from a previously parsed document.
    if (hasHardware) { // Restore only a complete, explicit design.
      JsonObjectConst hardware = in["Transfer hardware"].as<JsonObjectConst>(); // Read the selector and contactors together.
      static const char *const names[] = {"Senway B/CENYB", "Dual contactor"}; // Old files omit this object.
      unsigned design = 0; // The named choice parser rejects unknown or embedded-NUL values.
      const bool hasRestart = hardware.containsKey("Keep off on restart"); // Recognize cards saved before the dual restart preference.
      if (hardware.size() != 3U + unsigned(hasRestart) || !SettingsValueCodec::readChoice(hardware["Design"], names, 2, design) || // Reject unknown hardware properties.
          !SettingsValueCodec::readScalar(hardware["Inverter output"], value.transfer.inverter) || // Decode without narrowing.
          !SettingsValueCodec::readScalar(hardware[hardware.containsKey("Line Power output") ? "Line Power output" : "Shore output"], value.transfer.linePower)) return false; // Reject a partial pair.
      value.transfer.design = design ? TransferDesign::DUAL : TransferDesign::LEGACY; // Both variants require a deliberate selection.
      if (hasRestart && (!value.transfer.dual() || !SettingsValueCodec::readScalar(hardware["Keep off on restart"], value.transfer.keepOffOnRestart))) return false; // Require a Boolean on dual hardware only.
      if (!value.transfer.valid()) return false; // Check range and exclusive ownership before projection.
    } // Accept the exact original or extended schema while rejecting unrelated fields.
    if (!in.containsKey("Charge voltage")) return false; // Require the explicitly saved charge voltage.
    if (!SettingsControlCodec::readChargeVoltage(in["Charge voltage"].as<JsonObjectConst>(), value.chargeVoltage)) return false; // Validate the complete charge voltage group.
    if (!in.containsKey("Charge current limit")) return false; // Require the explicitly saved charge current limit.
    if (!SettingsControlCodec::readChargeCurrent(in["Charge current limit"].as<JsonObjectConst>(), value.chargeCurrentLimit)) return false; // Validate the complete charge current limit group.
    if (!in.containsKey("Inverter battery thresholds")) return false; // Require the explicitly saved inverter battery thresholds.
    if (!SettingsControlCodec::readInverterSoc(in["Inverter battery thresholds"].as<JsonObjectConst>(), value.inverterSoc)) return false; // Validate the complete inverter battery thresholds group.
    if (!in.containsKey("Inverter remote interface")) return false; // Require the explicitly saved inverter remote interface.
    if (!SettingsControlCodec::readInverterRemote(in["Inverter remote interface"].as<JsonObjectConst>(), value.inverterRemote)) return false; // Validate the complete inverter remote interface group.
    if (hasBatteryConfiguration && !readBatteryConfiguration(in["Battery configuration"].as<JsonObjectConst>(), value)) return false; // Decode the new group only when an uploaded or saved file supplies it.
    if (!in.containsKey("History recording interval (seconds)")) return false; // Require the explicitly saved history recording interval (seconds).
    if (!SettingsValueCodec::readScalar(in["History recording interval (seconds)"], value.loggingIntervalSeconds)) return false; // Validate the type and range of history recording interval (seconds).
    if (!in.containsKey("Card space kept free (MiB)")) return false; // Require the explicitly saved card space kept free (mib).
    if (!SettingsValueCodec::readScalar(in["Card space kept free (MiB)"], value.loggingReserveMiB)) return false; // Validate the type and range of card space kept free (mib).
    if (!in.containsKey("Commissioning complete")) return false; // Require the explicitly saved commissioning complete.
    if (!SettingsValueCodec::readScalar(in["Commissioning complete"], value.commissioned)) return false; // Validate the type and range of commissioning complete.
    if (!in.containsKey("Charger service enabled")) return false; // Require the explicitly saved charger service enabled.
    if (!SettingsValueCodec::readScalar(in["Charger service enabled"], value.chargerServiceEnabled)) return false; // Validate the type and range of charger service enabled.
    if (!in.containsKey("Battery hardware identity")) return false; // Require the explicitly saved battery hardware identity.
    if (!SettingsValueCodec::readText(in["Battery hardware identity"], value.jbdHardwareId, sizeof(value.jbdHardwareId))) return false; // Reject an invalid or truncated battery hardware identity.
    if (!in.containsKey("Battery software version")) return false; // Require the explicitly saved battery software version.
    if (!SettingsValueCodec::readScalar(in["Battery software version"], value.jbdSoftwareVersion)) return false; // Validate the type and range of battery software version.
    if (!in.containsKey("TriStar Modbus port")) return false; // Require the explicitly saved tristar modbus port.
    if (!SettingsValueCodec::readScalar(in["TriStar Modbus port"], value.TriStar60Port)) return false; // Validate the type and range of tristar modbus port.
    if (!in.containsKey("ProStar USB baud rate")) return false; // Require the explicitly saved prostar usb baud rate.
    if (!SettingsValueCodec::readScalar(in["ProStar USB baud rate"], value.ProStar40UsbBaud)) return false; // Validate the type and range of prostar usb baud rate.
    if (!in.containsKey("Transfer assist output channel")) return false; // Require the explicitly saved transfer assist output channel.
    if (!SettingsValueCodec::readScalar(in["Transfer assist output channel"], value.atsTransferAssistOutputChannel)) return false; // Validate the type and range of transfer assist output channel.
    if (!in.containsKey("Transfer assist output active high")) return false; // Require the explicitly saved transfer assist output active high.
    if (!SettingsValueCodec::readScalar(in["Transfer assist output active high"], value.atsTransferAssistOutputActiveHigh)) return false; // Validate the type and range of transfer assist output active high.
    if (!in.containsKey("Camper DC output channel")) return false; // Require the explicitly saved camper dc output channel.
    if (!SettingsValueCodec::readScalar(in["Camper DC output channel"], value.camperDcMasterOutputChannel)) return false; // Validate the type and range of camper dc output channel.
    if (!in.containsKey("Camper DC output active high")) return false; // Require the explicitly saved camper dc output active high.
    if (!SettingsValueCodec::readScalar(in["Camper DC output active high"], value.camperDcMasterOutputActiveHigh)) return false; // Validate the type and range of camper dc output active high.
    if (!in.containsKey("Camper DC manual mode")) return false; // Require the explicitly saved camper dc manual mode.
    if (!SettingsValueCodec::readScalar(in["Camper DC manual mode"], value.camperDcMode)) return false; // Validate the type and range of camper dc manual mode.
    if (!in.containsKey("Inverter manual mode")) return false; // Require the explicitly saved inverter manual mode.
    if (!SettingsValueCodec::readScalar(in["Inverter manual mode"], value.inverterManualMode)) return false; // Validate the type and range of inverter manual mode.
    if (!in.containsKey("Cabinet fan output channel")) return false; // Require the explicitly saved cabinet fan output channel.
    if (!SettingsValueCodec::readScalar(in["Cabinet fan output channel"], value.fanOutputChannel)) return false; // Validate the type and range of cabinet fan output channel.
    if (!in.containsKey("Cabinet fan output active high")) return false; // Require the explicitly saved cabinet fan output active high.
    if (!SettingsValueCodec::readScalar(in["Cabinet fan output active high"], value.fanOutputActiveHigh)) return false; // Validate the type and range of cabinet fan output active high.
    if (!in.containsKey("Spare output channel")) return false; // Require the explicitly saved spare output channel.
    if (!SettingsValueCodec::readScalar(in["Spare output channel"], value.spareOutputChannel)) return false; // Validate the type and range of spare output channel.
    if (!in.containsKey("Output names")) return false; // Require the explicitly saved output names.
    { JsonArrayConst names = in["Output names"].as<JsonArrayConst>(); if (names.isNull() || names.size() != 8) return false; size_t i = 0; for (JsonVariantConst name : names) { if (!SettingsValueCodec::readText(name, value.relayOutputNames[i], sizeof(value.relayOutputNames[i]))) return false; ++i; } } // Validate all configured output names.
    if (!in.containsKey("Water heater output channel")) return false; // Require the explicitly saved water heater output channel.
    if (!SettingsValueCodec::readScalar(in["Water heater output channel"], value.surplusHeatingChannel)) return false; // Validate the type and range of water heater output channel.
    if (!in.containsKey("Source B input channel")) return false; // Require the explicitly saved source b input channel.
    if (!SettingsValueCodec::readScalar(in["Source B input channel"], value.bAcPresentInputChannel)) return false; // Validate the type and range of source b input channel.
    if (!in.containsKey("Source B input active low")) return false; // Require the explicitly saved source b input active low.
    if (!SettingsValueCodec::readScalar(in["Source B input active low"], value.bAcPresentInputActiveLow)) return false; // Validate the type and range of source b input active low.
    if (!in.containsKey("Transfer position A input channel")) return false; // Require the explicitly saved transfer position a input channel.
    if (!SettingsValueCodec::readScalar(in["Transfer position A input channel"], value.atsPositionAInputChannel)) return false; // Validate the type and range of transfer position a input channel.
    if (!in.containsKey("Transfer position A input active low")) return false; // Require the explicitly saved transfer position a input active low.
    if (!SettingsValueCodec::readScalar(in["Transfer position A input active low"], value.atsPositionAInputActiveLow)) return false; // Validate the type and range of transfer position a input active low.
    if (!in.containsKey("Transfer position B input channel")) return false; // Require the explicitly saved transfer position b input channel.
    if (!SettingsValueCodec::readScalar(in["Transfer position B input channel"], value.atsPositionBInputChannel)) return false; // Validate the type and range of transfer position b input channel.
    if (!in.containsKey("Transfer position B input active low")) return false; // Require the explicitly saved transfer position b input active low.
    if (!SettingsValueCodec::readScalar(in["Transfer position B input active low"], value.atsPositionBInputActiveLow)) return false; // Validate the type and range of transfer position b input active low.
    if (!in.containsKey("Use camper output voltage feedback")) return false; // Require the explicitly saved use camper output voltage feedback.
    if (!SettingsValueCodec::readScalar(in["Use camper output voltage feedback"], value.atsUseOutputVoltageFeedback)) return false; // Validate the type and range of use camper output voltage feedback.
    if (!in.containsKey("Inverter feedback enabled") || !SettingsValueCodec::readScalar(in["Inverter feedback enabled"], value.inverterFeedbackEnabled)) return false; // Restore the explicit inverter feedback setting.
    if (!in.containsKey("Generator feedback enabled") || !SettingsValueCodec::readScalar(in["Generator feedback enabled"], value.generatorFeedbackEnabled)) return false; // Restore the explicit generator feedback setting.
    if (!in.containsKey("Automatic source A priority")) return false; // Require the explicitly saved automatic source a priority.
    if (!SettingsValueCodec::readScalar(in["Automatic source A priority"], value.atsAutomaticAPriority)) return false; // Validate the type and range of automatic source a priority.
    if (!in.containsKey("Camper AC input channel")) return false; // Require the explicitly saved camper ac input channel.
    if (!SettingsValueCodec::readScalar(in["Camper AC input channel"], value.camperAcPresentInputChannel)) return false; // Validate the type and range of camper ac input channel.
    if (!in.containsKey("Camper AC input active low")) return false; // Require the explicitly saved camper ac input active low.
    if (!SettingsValueCodec::readScalar(in["Camper AC input active low"], value.camperAcPresentInputActiveLow)) return false; // Validate the type and range of camper ac input active low.
    if (!in.containsKey("Spare input 1 channel")) return false; // Require the explicitly saved spare input 1 channel.
    if (!SettingsValueCodec::readScalar(in["Spare input 1 channel"], value.spareInput1Channel)) return false; // Validate the type and range of spare input 1 channel.
    if (!in.containsKey("Spare input 2 channel")) return false; // Require the explicitly saved spare input 2 channel.
    if (!SettingsValueCodec::readScalar(in["Spare input 2 channel"], value.spareInput2Channel)) return false; // Validate the type and range of spare input 2 channel.
    if (!in.containsKey("Natural transfer grace (ms)")) return false; // Require the explicitly saved natural transfer grace (ms).
    if (!SettingsValueCodec::readScalar(in["Natural transfer grace (ms)"], value.atsNaturalTransferGraceMs)) return false; // Validate the type and range of natural transfer grace (ms).
    if (!in.containsKey("Transfer timeout (ms)")) return false; // Require the explicitly saved transfer timeout (ms).
    if (!SettingsValueCodec::readScalar(in["Transfer timeout (ms)"], value.atsTransferTimeoutMs)) return false; // Validate the type and range of transfer timeout (ms).
    if (!in.containsKey("Default automation output active high")) return false; // Require the explicitly saved default automation output active high.
    if (!SettingsValueCodec::readScalar(in["Default automation output active high"], value.automationOutputsActiveHigh)) return false; // Validate the type and range of default automation output active high.
    if (!in.containsKey("Operating mode")) return false; // Require the explicitly saved operating mode.
    { static const char *const choices[] = {"Active", "Storage"}; unsigned choice = 0; if (!SettingsValueCodec::readChoice(in["Operating mode"], choices, sizeof(choices) / sizeof(choices[0]), choice)) return false; value.operatingMode = static_cast<OperatingMode>(choice); } // Accept only a supported operating mode.
    if (!in.containsKey("Active charge target (%)")) return false; // Require the explicitly saved active charge target (%).
    if (!SettingsValueCodec::readFloat(in["Active charge target (%)"], value.activeSocTargetPct, false)) return false; // Validate the complete active charge target (%).
    if (!in.containsKey("Storage charge start (%)")) return false; // Require the explicitly saved storage charge start (%).
    if (!SettingsValueCodec::readFloat(in["Storage charge start (%)"], value.storageSocLowPct, false)) return false; // Validate the complete storage charge start (%).
    if (!in.containsKey("Storage charge stop (%)")) return false; // Require the explicitly saved storage charge stop (%).
    if (!SettingsValueCodec::readFloat(in["Storage charge stop (%)"], value.storageSocHighPct, false)) return false; // Validate the complete storage charge stop (%).
    if (!in.containsKey("Balancing start difference (mV)")) return false; // Require the explicitly saved balancing start difference (mv).
    if (!SettingsValueCodec::readScalar(in["Balancing start difference (mV)"], value.balanceStartMv)) return false; // Validate the type and range of balancing start difference (mv).
    if (!in.containsKey("Balancing stop difference (mV)")) return false; // Require the explicitly saved balancing stop difference (mv).
    if (!SettingsValueCodec::readScalar(in["Balancing stop difference (mV)"], value.balanceClearMv)) return false; // Validate the type and range of balancing stop difference (mv).
    if (!in.containsKey("Balancing delay (seconds)")) return false; // Require the explicitly saved balancing delay (seconds).
    if (!SettingsValueCodec::readScalar(in["Balancing delay (seconds)"], value.balanceDelaySeconds)) return false; // Validate the type and range of balancing delay (seconds).
    if (!in.containsKey("Storage charge ceiling (%)")) return false; // Require the explicitly saved storage charge ceiling (%).
    if (!SettingsValueCodec::readFloat(in["Storage charge ceiling (%)"], value.storageSocCeilingPct, false)) return false; // Validate the complete storage charge ceiling (%).
    if (!in.containsKey("Critical load disconnect (%)")) return false; // Require the explicitly saved critical load disconnect (%).
    if (!SettingsValueCodec::readFloat(in["Critical load disconnect (%)"], value.criticalLoadShedSocPct, false)) return false; // Validate the complete critical load disconnect (%).
    if (!in.containsKey("Critical load reconnect (%)")) return false; // Require the explicitly saved critical load reconnect (%).
    if (!SettingsValueCodec::readFloat(in["Critical load reconnect (%)"], value.criticalLoadRestoreSocPct, false)) return false; // Validate the complete critical load reconnect (%).
    if (!in.containsKey("Water heater minimum surplus (W)")) return false; // Require the explicitly saved water heater minimum surplus (w).
    if (!SettingsValueCodec::readFloat(in["Water heater minimum surplus (W)"], value.surplusHeatingMinimumW, false)) return false; // Validate the complete water heater minimum surplus (w).
    if (!in.containsKey("Water heater estimated power (W)")) return false; // Require the explicitly saved water heater estimated power (w).
    if (!SettingsValueCodec::readFloat(in["Water heater estimated power (W)"], value.surplusHeatingEstimatedW, false)) return false; // Validate the complete water heater estimated power (w).
    if (!in.containsKey("Allow battery assisted water heating")) return false; // Require the explicitly saved allow battery assisted water heating.
    if (!SettingsValueCodec::readScalar(in["Allow battery assisted water heating"], value.surplusHeatingBatteryAssist)) return false; // Validate the type and range of allow battery assisted water heating.
    if (!in.containsKey("Water heater minimum battery charge (%)")) return false; // Require the explicitly saved water heater minimum battery charge (%).
    if (!SettingsValueCodec::readFloat(in["Water heater minimum battery charge (%)"], value.surplusHeatingMinimumSocPct, false)) return false; // Validate the complete water heater minimum battery charge (%).
    if (!in.containsKey("Water heater battery temperature limit (C)")) return false; // Require the explicitly saved water heater battery temperature limit (c).
    if (!SettingsValueCodec::readFloat(in["Water heater battery temperature limit (C)"], value.surplusHeatingMaximumBatteryC, false)) return false; // Validate the complete water heater battery temperature limit (c).
    if (!in.containsKey("Battery heater control enabled")) return false; // Require the explicitly saved battery heater control enabled.
    if (!SettingsValueCodec::readScalar(in["Battery heater control enabled"], value.batteryHeaterControlEnabled)) return false; // Validate the type and range of battery heater control enabled.
    if (!in.containsKey("Battery heater mode")) return false; // Require the explicitly saved battery heater mode.
    { static const char *const choices[] = {"Off", "Auto", "On"}; unsigned choice = 0; if (!SettingsValueCodec::readChoice(in["Battery heater mode"], choices, sizeof(choices) / sizeof(choices[0]), choice)) return false; value.batteryHeaterMode = static_cast<BatteryHeaterMode>(choice); } // Accept only a supported battery heater mode.
    if (!in.containsKey("Battery heater start temperature (C)")) return false; // Require the explicitly saved battery heater start temperature (c).
    if (!SettingsValueCodec::readFloat(in["Battery heater start temperature (C)"], value.batteryHeaterStartC, false)) return false; // Validate the complete battery heater start temperature (c).
    if (!in.containsKey("Battery heater stop temperature (C)")) return false; // Require the explicitly saved battery heater stop temperature (c).
    if (!SettingsValueCodec::readFloat(in["Battery heater stop temperature (C)"], value.batteryHeaterStopC, false)) return false; // Validate the complete battery heater stop temperature (c).
    value.batteryHeaterTargetC = value.batteryHeaterStopC; // Older cards retain their exact saved cutoff when first loaded.
    if (in.containsKey("Battery heater coldest probe target (C)") && !SettingsValueCodec::readFloat(in["Battery heater coldest probe target (C)"], value.batteryHeaterTargetC, false)) return false; // Reject an invalid explicit target rather than using the legacy value.
    if (!in.containsKey("Battery heater maximum temperature (C)")) return false; // Require the explicitly saved battery heater maximum temperature (c).
    if (!SettingsValueCodec::readFloat(in["Battery heater maximum temperature (C)"], value.batteryHeaterMaximumC, false)) return false; // Validate the complete battery heater maximum temperature (c).
    if (!in.containsKey("Battery heater estimated power (W)")) return false; // Require the explicitly saved battery heater estimated power (w).
    if (!SettingsValueCodec::readFloat(in["Battery heater estimated power (W)"], value.batteryHeaterEstimatedW, false)) return false; // Validate the complete battery heater estimated power (w).
    if (!in.containsKey("Generator automatic enabled")) return false; // Require the explicitly saved generator automatic enabled.
    if (!SettingsValueCodec::readScalar(in["Generator automatic enabled"], value.generatorAutomaticEnabled)) return false; // Validate the type and range of generator automatic enabled.
    if (!in.containsKey("Generator manual mode")) return false; // Require the explicitly saved generator manual mode.
    if (!SettingsValueCodec::readScalar(in["Generator manual mode"], value.generatorManualMode)) return false; // Validate the type and range of generator manual mode.
    if (!in.containsKey("Generator battery thresholds configured")) return false; // Require the explicitly saved generator battery thresholds configured.
    if (!SettingsValueCodec::readScalar(in["Generator battery thresholds configured"], value.generatorSocConfigured)) return false; // Validate the type and range of generator battery thresholds configured.
    if (!in.containsKey("Generator start battery charge (%)")) return false; // Require the explicitly saved generator start battery charge (%).
    if (!SettingsValueCodec::readFloat(in["Generator start battery charge (%)"], value.generatorStartSocPct, true)) return false; // Validate the complete generator start battery charge (%).
    if (!in.containsKey("Generator stop battery charge (%)")) return false; // Require the explicitly saved generator stop battery charge (%).
    if (!SettingsValueCodec::readFloat(in["Generator stop battery charge (%)"], value.generatorRecoverySocPct, true)) return false; // Validate the complete generator stop battery charge (%).
    if (!in.containsKey("Generator interface")) return false; // Require the explicitly saved generator interface.
    { static const char *const choices[] = {"Contact", "Pulse", "Latched"}; unsigned choice = 0; if (!SettingsValueCodec::readChoice(in["Generator interface"], choices, sizeof(choices) / sizeof(choices[0]), choice)) return false; value.generatorInterface = static_cast<GeneratorInterface>(choice); } // Accept only a supported generator interface.
    if (!in.containsKey("Generator start timeout (ms)")) return false; // Require the explicitly saved generator start timeout (ms).
    if (!SettingsValueCodec::readScalar(in["Generator start timeout (ms)"], value.generatorStartTimeoutMs)) return false; // Validate the type and range of generator start timeout (ms).
    if (!in.containsKey("Generator stop timeout (ms)")) return false; // Require the explicitly saved generator stop timeout (ms).
    if (!SettingsValueCodec::readScalar(in["Generator stop timeout (ms)"], value.generatorStopTimeoutMs)) return false; // Validate the type and range of generator stop timeout (ms).
    if (!in.containsKey("Generator warmup (ms)")) return false; // Require the explicitly saved generator warmup (ms).
    if (!SettingsValueCodec::readScalar(in["Generator warmup (ms)"], value.generatorWarmupMs)) return false; // Validate the type and range of generator warmup (ms).
    if (!in.containsKey("Generator cooldown (ms)")) return false; // Require the explicitly saved generator cooldown (ms).
    if (!SettingsValueCodec::readScalar(in["Generator cooldown (ms)"], value.generatorCooldownMs)) return false; // Validate the type and range of generator cooldown (ms).
    if (!in.containsKey("Generator minimum runtime (ms)")) return false; // Require the explicitly saved generator minimum runtime (ms).
    if (!SettingsValueCodec::readScalar(in["Generator minimum runtime (ms)"], value.generatorMinimumRuntimeMs)) return false; // Validate the type and range of generator minimum runtime (ms).
    if (!in.containsKey("Generator minimum off time (ms)")) return false; // Require the explicitly saved generator minimum off time (ms).
    if (!SettingsValueCodec::readScalar(in["Generator minimum off time (ms)"], value.generatorMinimumOffMs)) return false; // Validate the type and range of generator minimum off time (ms).
    if (!in.containsKey("Generator restart lockout (ms)")) return false; // Require the explicitly saved generator restart lockout (ms).
    if (!SettingsValueCodec::readScalar(in["Generator restart lockout (ms)"], value.generatorRestartLockoutMs)) return false; // Validate the type and range of generator restart lockout (ms).
    if (!in.containsKey("Cabinet fan on temperature (C)")) return false; // Require the explicitly saved cabinet fan on temperature (c).
    if (!SettingsValueCodec::readFloat(in["Cabinet fan on temperature (C)"], value.fanOnC, false)) return false; // Validate the complete cabinet fan on temperature (c).
    if (!in.containsKey("Cabinet fan off temperature (C)")) return false; // Require the explicitly saved cabinet fan off temperature (c).
    if (!SettingsValueCodec::readFloat(in["Cabinet fan off temperature (C)"], value.fanOffC, false)) return false; // Validate the complete cabinet fan off temperature (c).
    return true; // The caller must still run the full controller and device safety checks.
  }
  static bool validPolicies(const ControllerConfiguration &value) { // Apply the existing settings safety ranges to the complete candidate.
    if (!value.chargeVoltage.valid() || !value.chargeCurrentLimit.valid() || !value.inverterSoc.valid() || !value.inverterRemote.valid() || !validBatteryConfiguration(value)) return false; // Preserve existing protection rules and reject malformed battery profile metadata.
    const float required[] = {value.activeSocTargetPct, value.storageSocLowPct, value.storageSocHighPct, value.storageSocCeilingPct, value.criticalLoadShedSocPct, value.criticalLoadRestoreSocPct, value.batteryHeaterStartC, value.batteryHeaterStopC, value.batteryHeaterMaximumC, value.batteryHeaterEstimatedW, value.surplusHeatingMinimumSocPct, value.surplusHeatingMaximumBatteryC, value.surplusHeatingMinimumW, value.surplusHeatingEstimatedW, value.fanOnC, value.fanOffC}; // List every mandatory floating-point policy value.
    for (float number : required) if (!isfinite(number)) return false; // Never let an invalid number bypass range comparisons.
    if ((!isfinite(value.generatorStartSocPct) && !isnan(value.generatorStartSocPct)) || (!isfinite(value.generatorRecoverySocPct) && !isnan(value.generatorRecoverySocPct))) return false; // Allow only finite or explicitly unset generator targets.
    if (value.loggingIntervalSeconds < 10 || value.loggingIntervalSeconds > 3600 || value.loggingReserveMiB < 16 || value.loggingReserveMiB > 4096) return false; // Preserve the recording interval and card-reserve limits.
    if (value.activeSocTargetPct < 50.0f || value.activeSocTargetPct > 100.0f || value.storageSocLowPct < 20.0f || value.storageSocLowPct > 90.0f || value.storageSocHighPct < value.storageSocLowPct + 5.0f || value.storageSocHighPct > 95.0f || value.storageSocCeilingPct < value.storageSocHighPct + 2.0f || value.storageSocCeilingPct > 99.0f) return false; // Preserve loadable legacy Active values and the established Storage charge ranges.
    if (value.criticalLoadShedSocPct < 0.0f || value.criticalLoadShedSocPct > 95.0f || value.criticalLoadRestoreSocPct < 1.0f || value.criticalLoadRestoreSocPct > 100.0f || value.criticalLoadRestoreSocPct <= value.criticalLoadShedSocPct) return false; // Preserve critical-load recovery hysteresis.
    if (!validBalanceChargeSettings(value.balanceStartMv, value.balanceClearMv, value.balanceDelaySeconds)) return false; // Reuse the existing cell-balancing validation.
    if (value.TriStar60Port == 0 || value.ProStar40UsbBaud < 1200 || value.ProStar40UsbBaud > 115200) return false; // Preserve the existing Morningstar transport bounds.
    if (value.surplusHeatingChannel != 0) return false; // Do not allow an unsupported output to bypass the existing relay ownership checks.
    if (value.atsNaturalTransferGraceMs > 30000UL || value.atsTransferTimeoutMs < 500UL || value.atsTransferTimeoutMs > 30000UL) return false; // Preserve the existing transfer timing limits.
    if (!isfinite(value.batteryHeaterTargetC) || value.batteryHeaterTargetC <= value.batteryHeaterStartC || value.batteryHeaterTargetC > value.batteryHeaterStopC) return false; // Require an attainable target above the cold start threshold.
    const auto &profile=value.chargeCurrentLimit; // The saved profile must remain usable after a card restore or restart.
    if(profile.adaptive() && ((!profile.custom && strcmp(value.batteryChemistry,"lifepo4")) || !(value.batteryCapacityAh>0) || (profile.preheat && (profile.preheatTargetC<value.batteryHeaterTargetC || profile.preheatTargetC>value.batteryHeaterStopC))))return false; // Match the online edit validation.
    if (value.batteryHeaterStartC < -40.0f || value.batteryHeaterStartC > 20.0f || value.batteryHeaterStopC < -30.0f || value.batteryHeaterStopC > 40.0f || value.batteryHeaterMaximumC < 5.0f || value.batteryHeaterMaximumC > 60.0f || value.batteryHeaterStopC <= value.batteryHeaterStartC || value.batteryHeaterMaximumC <= value.batteryHeaterStopC || value.batteryHeaterEstimatedW < 1.0f || value.batteryHeaterEstimatedW > 1000.0f) return false; // Preserve heater temperature ordering and estimate bounds.
    if (value.surplusHeatingMinimumSocPct < 20.0f || value.surplusHeatingMinimumSocPct > 99.0f || value.surplusHeatingMaximumBatteryC < 5.0f || value.surplusHeatingMaximumBatteryC > 60.0f || value.surplusHeatingMinimumW < 25.0f || value.surplusHeatingMinimumW > 5000.0f || value.surplusHeatingEstimatedW < 0.0f || value.surplusHeatingEstimatedW > 5000.0f) return false; // Preserve water-heating limits.
    if (value.fanOnC < 20.0f || value.fanOnC > 80.0f || value.fanOffC < 15.0f || value.fanOffC > 75.0f || fabsf(value.fanOnC * 10 - roundf(value.fanOnC * 10)) >= 0.001f || fabsf(value.fanOffC * 10 - roundf(value.fanOffC * 10)) >= 0.001f || lroundf(value.fanOnC * 10) - lroundf(value.fanOffC * 10) <= 10) return false; // Preserve cabinet-fan temperature hysteresis.
    if (value.generatorStartTimeoutMs < 1000UL || value.generatorStartTimeoutMs > 3600000UL || value.generatorStopTimeoutMs < 1000UL || value.generatorStopTimeoutMs > 3600000UL || value.generatorWarmupMs > 3600000UL || value.generatorCooldownMs > 3600000UL || value.generatorMinimumRuntimeMs > 86400000UL || value.generatorMinimumOffMs > 86400000UL || value.generatorRestartLockoutMs > 86400000UL) return false; // Preserve the existing generator timing ranges.
    if ((isfinite(value.generatorStartSocPct) && (value.generatorStartSocPct < 0.0f || value.generatorStartSocPct > 100.0f)) || (isfinite(value.generatorRecoverySocPct) && (value.generatorRecoverySocPct < 0.0f || value.generatorRecoverySocPct > 100.0f))) return false; // Bound each configured generator percentage.
    if (value.generatorSocConfigured && (!isfinite(value.generatorStartSocPct) || !isfinite(value.generatorRecoverySocPct) || value.generatorStartSocPct >= value.generatorRecoverySocPct)) return false; // Require valid ordered generator targets when enabled.
    if (value.camperDcMode < -1 || value.camperDcMode > 2 || value.inverterManualMode < -1 || value.inverterManualMode > 1 || value.generatorManualMode < -1 || value.generatorManualMode > 1) return false; // Preserve supported manual control modes.
    return true; // Wiring and live-actuation safety must also be checked by the transaction caller.
  }
};
