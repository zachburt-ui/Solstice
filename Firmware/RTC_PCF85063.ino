/*
 * PCF85063 RTC for the Waveshare ESP32-S3-POE-ETH-8DI-8RO.
 *
 * The RTC shares SDA 42/SCL 41 with the TCA9554. It is a time source only;
 * it never participates in charger or battery safety decisions. Retained RTC
 * time is used at boot, and network/browser synchronization writes it back.
 */

static constexpr uint8_t PCF85063_ADDRESS = 0x51;
static constexpr uint8_t PCF85063_SECONDS_REGISTER = 0x04;
static uint32_t nextRtcHealthReadMs = 0;

static uint8_t rtcBcdToDec(uint8_t value) {
  return static_cast<uint8_t>((value >> 4) * 10U + (value & 0x0FU));
}

static uint8_t rtcDecToBcd(uint8_t value) {
  return static_cast<uint8_t>(((value / 10U) << 4) | (value % 10U));
}

// Convert a broken-down UTC date without relying on the host-only timegm()
// declaration. This keeps the RTC path portable across Arduino-ESP32 cores.
static time_t rtcTimegm(const struct tm &value) {
  int year = value.tm_year + 1900;
  const unsigned month = static_cast<unsigned>(value.tm_mon + 1);
  const unsigned day = static_cast<unsigned>(value.tm_mday);
  year -= month <= 2 ? 1 : 0;
  const int era = (year >= 0 ? year : year - 399) / 400;
  const unsigned yearOfEra = static_cast<unsigned>(year - era * 400);
  const unsigned shiftedMonth = month > 2 ? month - 3U : month + 9U;
  const unsigned dayOfYear = (153U * shiftedMonth + 2U) / 5U + day - 1U;
  const unsigned dayOfEra = yearOfEra * 365U + yearOfEra / 4U - yearOfEra / 100U + dayOfYear;
  const int64_t days = static_cast<int64_t>(era) * 146097LL + static_cast<int64_t>(dayOfEra) - 719468LL;
  return static_cast<time_t>(days * 86400LL + value.tm_hour * 3600L + value.tm_min * 60L + value.tm_sec);
}

static bool readPcf85063Epoch(uint32_t &epoch) {
  Wire.beginTransmission(PCF85063_ADDRESS);
  Wire.write(PCF85063_SECONDS_REGISTER);
  if (Wire.endTransmission(false) != 0 || Wire.requestFrom(PCF85063_ADDRESS, static_cast<uint8_t>(7)) != 7) return false;
  const uint8_t secondsRaw = Wire.read();
  const uint8_t minutesRaw = Wire.read();
  const uint8_t hoursRaw = Wire.read();
  const uint8_t dayRaw = Wire.read();
  (void)Wire.read(); // weekday
  const uint8_t monthRaw = Wire.read();
  const uint8_t yearRaw = Wire.read();
  if (secondsRaw & 0x80U) return false; // The oscillator-stop flag invalidates the retained calendar.
  const uint8_t seconds = rtcBcdToDec(secondsRaw & 0x7FU);
  const uint8_t minutes = rtcBcdToDec(minutesRaw & 0x7FU);
  const uint8_t hours = rtcBcdToDec(hoursRaw & 0x3FU);
  const uint8_t day = rtcBcdToDec(dayRaw & 0x3FU);
  const uint8_t month = rtcBcdToDec(monthRaw & 0x1FU);
  const uint16_t year = static_cast<uint16_t>(2000U + rtcBcdToDec(yearRaw));
  if (seconds > 59 || minutes > 59 || hours > 23 || day < 1 || day > 31 || month < 1 || month > 12 || year < 2023) return false;
  struct tm value{};
  value.tm_year = static_cast<int>(year) - 1900;
  value.tm_mon = static_cast<int>(month) - 1;
  value.tm_mday = day;
  value.tm_hour = hours;
  value.tm_min = minutes;
  value.tm_sec = seconds;
  const time_t converted = rtcTimegm(value);
  if (converted < 1700000000) return false;
  epoch = static_cast<uint32_t>(converted);
  return true;
}

bool rtcWriteEpoch(uint32_t epoch) {
  if (epoch < 1700000000UL) return false;
  time_t raw = static_cast<time_t>(epoch);
  struct tm value{};
  if (!gmtime_r(&raw, &value)) return false;
  Wire.beginTransmission(PCF85063_ADDRESS);
  Wire.write(PCF85063_SECONDS_REGISTER);
  Wire.write(rtcDecToBcd(static_cast<uint8_t>(value.tm_sec)));
  Wire.write(rtcDecToBcd(static_cast<uint8_t>(value.tm_min)));
  Wire.write(rtcDecToBcd(static_cast<uint8_t>(value.tm_hour)));
  Wire.write(rtcDecToBcd(static_cast<uint8_t>(value.tm_mday)));
  Wire.write(rtcDecToBcd(static_cast<uint8_t>(value.tm_wday)));
  Wire.write(rtcDecToBcd(static_cast<uint8_t>(value.tm_mon + 1)));
  Wire.write(rtcDecToBcd(static_cast<uint8_t>(value.tm_year + 1900 - 2000)));
  const bool ok = Wire.endTransmission() == 0;
  if (ok) { rtcOnline = true; rtcTimeValid = true; } // A complete write proves both I2C transport and retained-time validity.
  return ok;
}

void beginRtc() {
  uint32_t retainedEpoch = 0;
  rtcOnline = readPcf85063Epoch(retainedEpoch);
  rtcTimeValid = rtcOnline;
  if (rtcOnline) {
    applyControllerTime(retainedEpoch, "Retained clock"); // Supply offline time immediately while allowing later network correction.
    logEvent("info", "rtc", String("PCF85063 retained UTC time ") + isoTimestamp(retainedEpoch));
  } else {
    logEvent("warning", "rtc", "PCF85063 not responding or time is invalid");
  }
  nextRtcHealthReadMs = millis() + 60000UL;
}

void serviceRtc() {
  if (!rtcOnline || static_cast<int32_t>(millis() - nextRtcHealthReadMs) < 0) return;
  nextRtcHealthReadMs = millis() + 60000UL;
  uint32_t ignored = 0;
  if (!readPcf85063Epoch(ignored)) {
    rtcOnline = false;
    rtcTimeValid = false;
    logEvent("warning", "rtc", "PCF85063 health read failed");
  }
}
