#pragma once
// Bounded historical queries, indexes, job lifecycle and serialization.
struct DailyHistorySnapshot { // Capture the mutable reporting state before the HTTP task releases the control mutex.
  uint32_t firstDay=0,skippedDays=0,skippedMixedBytes=0,readBytes=0; // Zero retains the unbounded archive reader and original export semantics.
  bool reusedArchive=false; // Distinguish a cache hit from a short physical read.
  std::vector<String> liveRows, paths; // Own each live row and archive name through parsing and response packing.
  uint32_t generation=0, revision=0, readCalls=0, readUs=0, opens=0, listingMs=0, longestStorageUs=0, lockWaitUs=0, openSeekUs=0, rowParseUs=0; // Attribute storage, lock and archive-row work to this request.
  bool online=false, card=false, haveInventory=false, refreshedInventory=false; // Distinguish an empty verified list from an unread directory.
};
static bool dailyFileJson(DailyHistorySnapshot &snap,const String &path,const String &controllerId,String &output,bool &first,DailyChartRows *chart,uint8_t *page,uint8_t *sector,bool optional); // Keep the reader local to its immutable request.
static bool dailyHistoryMatches(const DailyHistorySnapshot &snap); // Compare versioned storage facts before publishing a read.
static bool dailyHistoryMatches(const DailyHistorySnapshot &snap) { // Safe under either the storage or control owner.
  return snap.generation==solsticeLogStorage.historyGeneration() && snap.revision==dailyFileRevision.load() && snap.card==solsticeLogStorage.isMicroSd(); // Reject replaced media, changed files and rollovers.
}
static bool captureDailyHistory(DailyHistorySnapshot &snap,const String &controllerId); // The caller owns the live state mutex.
static bool captureDailyHistory(DailyHistorySnapshot &snap,const String &controllerId) { // Capture only values needed to render the response.
  snap.generation=solsticeLogStorage.historyGeneration();snap.revision=dailyFileRevision.load();snap.online=flashLoggingOnline;snap.card=solsticeLogStorage.isMicroSd(); // Bind live rows to this storage view.
  snap.haveInventory=retainedDailyGeneration==snap.generation; // The startup card walk may already have supplied the complete inventory.
  if (snap.haveInventory) { for(const auto &path:retainedDailyPaths){snap.paths.push_back(path);if(snap.paths.back()!=path)return false;} } // Make directory entries independent of later storage maintenance.
  for (size_t i=0;i<daily.size();++i) { // Snapshot the requested live devices before releasing the control state.
    if (controllerId.length() && controllerId!=daily[i].id) continue; // Preserve exact device filtering.
    snap.liveRows.emplace_back(dailyRowJson(i,true));if(!snap.liveRows.back().endsWith("}"))return false; // Reject an incomplete serialized snapshot.
  } // Later chart preparation reads only these owned rows.
  return true; // The handler can now release its control mutex.
}
static bool appendDailyHistoryLine(String &line,const String &controllerId,String &output,bool &first,DailyChartRows *chart); // Decode current JSON and retained legacy CSV identically.
static bool appendDailyHistoryLine(String &line,const String &controllerId,String &output,bool &first,DailyChartRows *chart) {
    line.trim();
    if (!line.length() || line.startsWith("epoch,")) return true;
    String row;
    if (line.startsWith("{")) {
      if (controllerId.length() && line.indexOf("\"controller\":\"" + controllerId + "\"") < 0) return true;
      if (!line.endsWith("}")) return true; // Ignore a torn final write; the prior checkpoint remains recoverable.
      row = line;
    } else {
      std::array<String, 10> fields; int start = 0; bool complete = true;
      for (size_t i = 0; i < fields.size(); ++i) {
        int end = line.indexOf(',', start);
        if (end < 0) { if (i != fields.size()-1) complete = false; end = line.length(); }
        fields[i] = line.substring(start, end); start = end + 1;
      }
      if (!complete || (controllerId.length() && fields[1] != controllerId)) return true;
      for (size_t i = 2; i < fields.size(); ++i) if (fields[i] == "nan" || fields[i] == "inf" || !fields[i].length()) fields[i] = "null";
      row = String("{\"epoch\":") + fields[0] + ",\"controller\":\"" + escapedJson(fields[1]) +
          "\",\"yield_kwh\":" + fields[2] + ",\"max_power_w\":" + fields[3] +
          ",\"min_battery_v\":" + fields[4] + ",\"max_battery_v\":" + fields[5] +
          ",\"bulk_s\":" + fields[6] + ",\"absorption_s\":" + fields[7] +
          ",\"float_s\":" + fields[8] + ",\"faults\":" + fields[9] +
          ",\"quality\":\"legacy_native_counter_difference\",\"utc_offset_minutes\":0,\"partial\":true}";
    }
    if (chart) { chart->append(row); return chart->complete; } // Preserve the chart's per-source newest-day selection.
    if ((!first && !output.concat(',')) || !output.concat(row)) return false; // Never serve a truncated archive response after an allocation failure.
    first=false;return true; // This row belongs to the requested source.

}
class DailyCalendarIndex { // Prepare retained daily summaries once and index date boundaries in the original mixed file.
  struct Boundary { uint32_t end, newest; }; // Maximum timestamp across every complete row through this byte.
  Boundary bounds[64]{}; // Limit memory independently of the age of the card.
  size_t count=0, offset=0, extent=0; // The worker alone advances the partial scan.
  uint32_t generation=0, revision=0, newest=0; // Bind the result to the card and daily data revision.
  bool published=false, stopped=false; // Readers inspect published data only under the storage mutex.
  std::unique_ptr<uint8_t,decltype(&free)> page{nullptr,&free}; // Keep the staging page out of internal RAM.
  String line; // A row can span two SD reads.
  std::vector<String> paths; // Capture the archive order before reading the active ledger.
  size_t pathIndex=0; // Only the worker advances this cursor.
  std::shared_ptr<DailyChartRows> building; // Never copy a partially read calendar into a response.
  std::shared_ptr<const DailyChartRows> ready; // The published rows are immutable while a browser holds them.
  void stop() { stopped=true;page.reset();line=String();building.reset();paths.clear(); } // Drop all partial data on error.
  void finishFile() { // Called with storage ownership after the complete file was parsed.
    if(pathIndex<paths.size()){++pathIndex;offset=extent=0;line="";return;} // The active ledger is always last.
    published=count&&bounds[count-1].end==extent; // Preserve the original prefix optimization for other views.
    if(building&&building->complete)ready=building; // A published pointer outlives any concurrently started rebuild.
    stop(); // Release the temporary page and inventory.
  } // A replacement source necessarily starts with a new revision.
  bool consume(size_t used) { // Parse after releasing both the control and SD locks.
    JsonDocument filter,record;filter["epoch"]=true; // Ignore measurements while finding each row's date.
    if(filter.overflowed())return false; // Insufficient memory leaves the ordinary reader in charge.
    for(size_t begin=0;begin<used;){ // Walk contiguous segments rather than appending individual characters.
      const uint8_t *start=page.get()+begin; // Locate the next complete line or page edge.
      const auto *nl=static_cast<const uint8_t *>(memchr(start,'\n',used-begin)); // A single row may straddle two pages.
      const size_t n=nl?size_t(nl-start):used-begin; // Exclude the delimiter from the JSON document.
      if(line.length()+n>4096U || (n&&!line.concat(reinterpret_cast<const char *>(start),n)))return false; // Decline oversized or truncated rows.
      begin+=n+(nl?1U:0U); // Include the delimiter in the safe seek position.
      if(!nl && offset+begin!=extent)break; // Continue the same row on the next worker slice.
      if(line.length()){ // Parse every archived or current daily record exactly once per generation.
        if(pathIndex>=paths.size() && line[0]=='{'){ // Only mixed JSON contributes to the legacy skip table.
          if(deserializeJson(record,line.c_str(),line.length(),DeserializationOption::Filter(filter))||!record["epoch"].is<uint32_t>())return false; // Never claim coverage from unreadable data.
          newest=std::max(newest,record["epoch"].as<uint32_t>()); // Include older records written out of order.
        }else if(pathIndex>=paths.size())newest=UINT32_MAX; // A legacy text row must never be skipped on an uncertain bound.
        String unused;bool first=true; // The same daily parser handles legacy text and current JSON.
        if(!appendDailyHistoryLine(line,"",unused,first,building.get()))return false; // Preserve controller identity and boundary filters.
        line=""; // Do not retain input beyond the current record.
      } // A blank line carries no measurement.
      if(pathIndex<paths.size())continue; // Byte offsets belong to the mixed ledger only.
      const size_t end=offset+begin; // Track absolute offsets even on pages with split rows.
      if(end==extent || (count<63 && end>=(count+1)*((extent+63U)/64U)))bounds[count++]={uint32_t(end),newest}; // Reserve the final entry for EOF.
    } // A partially read final line remains private.
    offset+=used;return true; // Publish only on the next guarded visit.
  }
 public:
  std::shared_ptr<const DailyChartRows> acquire(const DailyHistorySnapshot &snap) { // Keep the card lock out of copying and JSON packing.
    HistoryStorageGuard guard(200); // Only the pointer and its revision are shared.
    if(!guard.acquired()||snap.generation!=generation||snap.revision!=revision||!dailyHistoryMatches(snap))return {}; // Never serve rows from an older volume.
    return ready; // Capture an immutable view before returning control to the worker.
  } // Existing readers finish using their captured snapshot.
  bool pending() const { return !stopped && building!=nullptr; } // Keep the worker responsive only during an active scan.
  size_t skip(const DailyHistorySnapshot &snap,size_t size) const { // Caller holds storage ownership through file open and seek.
    if(!published||!snap.firstDay||!snap.card||snap.generation!=generation||snap.revision!=revision||size!=extent)return 0; // Unbounded and changed sources always start at zero.
    size_t end=0; // Preserve every row on the first requested day.
    for(size_t i=0;i<count&&bounds[i].newest<snap.firstDay;++i)end=bounds[i].end; // Stop before the first overlapping group.
    return end; // The entire file can be skipped when its newest date precedes the window.
  }
  void prepare() { // Called only by the History worker after it releases the controller lock.
    size_t used=0; // Limit this visit to a single bounded page.
    { HistoryStorageGuard guard(0); // Leave immediately if a log or settings operation owns the card.
      if(!guard.acquired()||!flashLoggingOnline||!solsticeLogStorage.isMicroSd()||historyJobsPending())return; // Defer to active jobs while holding the same storage lock.
      const uint32_t gen=solsticeLogStorage.historyGeneration(),rev=dailyFileRevision.load(); // Detect card maintenance and day rollover.
      if(gen!=generation||rev!=revision){ // Discard all unpublished offsets on a source change.
        published=stopped=false;generation=gen;revision=rev;count=offset=extent=newest=pathIndex=0;line="";ready.reset(); // Invalidate all previous day and offset data.
        bool listed=retainedDailyGeneration==gen;paths=listed?retainedDailyPaths:archivedLogPaths("daily",&listed); // Match the chart's own archive order.
        building.reset(new(std::nothrow) DailyChartRows(0,true,0)); // Keep every closed day and both battery boundaries.
        if(!listed||!building){stop();return;} // Publishing a partial inventory would create false gaps.
      } // The stored publication must match both identities.
      if(stopped||!building)return; // An unchanged calendar costs no card work.
      if(extent&&offset==extent){finishFile();return;} // Publish only when the last record has been parsed.
      const bool mixed=pathIndex==paths.size(); // Archived files take precedence in traversal, the active file replaces duplicates.
      const char *path=mixed?"/daily.csv":paths[pathIndex].c_str(); // An absent active ledger is valid after rotation.
      File source=solsticeLogStorage.openCurrentReadOnly(path); // Open one bounded page at a time.
      if(!source){if(mixed&&!offset&&!solsticeLogStorage.currentExists(path))finishFile();else stop();return;} // Refuse a missing archive.
      if(!source.size()&&!offset){finishFile();return;} // An empty file contributes no rows.
      if(source.size()>UINT32_MAX-63U){stop();return;} // Keep the sector math within 32-bit bounds.
      if(!offset)extent=source.size(); // Freeze the source length across worker visits.
      if(source.size()!=extent||(offset&&!source.seek(offset))){stop();return;} // Refuse partial or replaced input.
      constexpr size_t capacity=16384; // Four to eight small transfers per visit.
      if(!page)page.reset(static_cast<uint8_t *>(ps_malloc(capacity))); // Allocate one external page for the entire pass.
      if(!page){stop();return;} // Foreground access remains independent.
      alignas(4) uint8_t sector[2048]; // Use bounded internal stack space for SD DMA.
      const size_t target=std::min(capacity,extent-offset);const uint32_t start=micros(); // Avoid holding storage during prolonged reads.
      while(used<target){ // Copy only whole successful transfers.
        const size_t n=std::min(sizeof(sector),target-used); // Limit the final transfer to the frozen extent.
        if(source.read(sector,n)!=n){stop();return;} // A short read cannot prove an older date.
        memcpy(page.get()+used,sector,n);used+=n; // Keep parsing off the shared storage lock.
        if(micros()-start>=8000U)break; // Yield to waiting traffic between pages.
      } // The local file closes before storage ownership ends.
    } // Release the SD card before parsing any JSON.
    if(!consume(used)||building->bytes()>1536U*1024U)stop(); // A malformed record invalidates every prefix.
  }
}; // Only completed prefix tables are visible to HTTP.
static DailyCalendarIndex dailyCalendar; // Share a single table across every controller and date range.
static constexpr size_t DAILY_READ_PAGE_BYTES=32768, DAILY_READ_SECTOR_BYTES=4096; // Parse in PSRAM and use an internal DMA buffer for the card.
static bool dailyFileJson(DailyHistorySnapshot &snap,const String &path,const String &controllerId,String &output,bool &first,DailyChartRows *chart,uint8_t *page,uint8_t *sector,bool optional) { // Close each file before releasing storage for parsing.
  size_t offset=0,end=0;String line; // Preserve a row that crosses a page boundary without rescanning bytes.
  do { // A bounded page holds no live filesystem handle after leaving this scope.
    size_t used=0; // Count exact bytes available to this parse pass.
    { const uint32_t lockStarted=micros(); HistoryStorageGuard guard(2000); snap.lockWaitUs+=micros()-lockStarted; if(!guard.acquired()||!dailyHistoryMatches(snap))return false; // Separate storage-lock admission from the I/O and parsing stages.
      const uint32_t start=micros(); const uint32_t openStarted=micros(); File file=solsticeLogStorage.openCurrentReadOnly(path.c_str());++snap.opens; // Read only from the selected volume.
      if (!file) { snap.openSeekUs+=micros()-openStarted; return optional && !offset && !solsticeLogStorage.currentExists(path.c_str()); } // A genuinely absent legacy or current log is allowed.
      if(!offset){ // Look up the original mixed file only once per response.
        end=file.size(); // Compare against the actual open file while storage ownership is held.
        if(chart&&path=="/daily.csv")offset=snap.skippedMixedBytes=dailyCalendar.skip(snap,end); // Raw exports keep their complete range.
        if(offset==end){snap.openSeekUs+=micros()-openStarted;return true;} // Avoid seeking to EOF when the whole file is older.
      } // Read a partially overlapping file from a complete row boundary.
      if (file.size()!=end || (offset&&!file.seek(offset))) { snap.openSeekUs+=micros()-openStarted; return false; } // Never join a rewritten or shortened file to the prior bytes.
      snap.openSeekUs+=micros()-openStarted; // Keep open, extent validation and seek separate from actual sector reads.
      const size_t target=std::min(DAILY_READ_PAGE_BYTES,end-offset); // Bound storage ownership even for a large legacy daily file.
      while(used<target){const size_t n=std::min(DAILY_READ_SECTOR_BYTES,target-used);const uint32_t at=micros();const size_t count=file.read(sector,n);snap.readUs+=micros()-at;++snap.readCalls;snap.readBytes+=count;if(count!=n)return false;memcpy(page+used,sector,n);used+=n;if(micros()-start>=16000U)break;} // Yield storage between slow pages without splitting or losing a row.
      file.close();snap.longestStorageUs=std::max(snap.longestStorageUs,static_cast<uint32_t>(micros()-start)); // Release the handle before another task can unmount or rotate the card.
    } // Control and storage mutations can proceed throughout decoding.
    size_t begin=0;while(begin<used){const auto *nl=static_cast<const uint8_t *>(memchr(page+begin,'\n',used-begin));const size_t count=nl?size_t(nl-(page+begin)):used-begin; // Find the next row in the bytes already read.
      if(count&&!line.concat(reinterpret_cast<const char *>(page+begin),count))return false; // Reject allocation failure without silently skipping a record.
      begin+=count;if(nl){const uint32_t parseStarted=micros();const bool appended=appendDailyHistoryLine(line,controllerId,output,first,chart);snap.rowParseUs+=micros()-parseStarted;if(!appended)return false;line="";++begin;} // Time archive-row conversion and device/date selection without changing their semantics.
    } // All complete rows on this page have been consumed exactly once.
    offset+=used; // Continue from the first byte not yet parsed.
  }while(offset<end); // The snapshot ends at its original, verified extent.
  if(!line.length())return true; const uint32_t parseStarted=micros();const bool appended=appendDailyHistoryLine(line,controllerId,output,first,chart);snap.rowParseUs+=micros()-parseStarted;return appended; // Retain and time a complete final row without a trailing newline.
}
class DailyHistoryResponse { // Keep this typed reader outside Arduino automatic prototype generation.
public:
static bool beforeWindow(const String &path,uint32_t firstDay) { // Exclude only a completed single-day file written by archiveDaily.
  constexpr char prefix[]="/archive-day-",suffix[]="-daily.csv"; // Older sequence-numbered archives can contain many dates.
  constexpr size_t start=sizeof(prefix)-1,digits=10; // The published name has ten zero-padded decimal digits.
  const char *name=path.c_str(); // Inspect directory metadata without opening the file.
  if(!firstDay||path.length()!=start+digits+sizeof(suffix)-1||memcmp(name,prefix,start)||strcmp(name+start+digits,suffix))return false; // Unknown formats always take the full reader.
  uint64_t day=0; // Reject overflowing names rather than wrapping them into the past.
  for(size_t i=start;i<start+digits;++i){if(name[i]<'0'||name[i]>'9')return false;day=day*10+uint64_t(name[i]-'0');} // Parse only the fixed-width date.
  return day>0&&day<firstDay&&(firstDay-day)%86400UL==0; // A different reporting offset must be checked row by row.
}
static String dailyHistoryJson(DailyHistorySnapshot &snap,const String &controllerId,bool solarChart,unsigned days,bool includeBattery) { // Prepare the response outside the HTTP state lock.
  String output="[";bool first=true;DailyChartRows rows(days,includeBattery,snap.firstDay);DailyChartRows *chart=solarChart?&rows:nullptr; // Reuse the existing date, identity and completeness rules.
  static std::unique_ptr<DailyChartRows> retained;static uint32_t savedGeneration=0,savedRevision=0,savedFirstDay=0; static bool savedBattery=false; // One thirty-day archive cache supplies both normal periods.
  auto calendar=snap.online&&snap.card&&solarChart&&includeBattery&&!controllerId.length()?dailyCalendar.acquire(snap):std::shared_ptr<const DailyChartRows>{}; // Every calendar button uses this same data.
  const bool cacheable=snap.online&&snap.card&&solarChart&&(days==7||days==30)&&!controllerId.length(); // Match the normal 30-day dashboard read.
  if(retained&&(savedGeneration!=snap.generation||savedRevision!=snap.revision||!snap.online||!snap.card||savedBattery!=includeBattery))retained.reset(); // Never reuse obsolete archived data.
  if(calendar){retained.reset();calendar->copyTo(rows);snap.reusedArchive=true;} // Apply the requested date span before adding today.
  else if(cacheable&&retained&&savedFirstDay<=snap.firstDay){retained->copyTo(rows);snap.reusedArchive=true;} // Each request appends its own current measurements.
  else if(snap.online){ // Read the historical source set once on a cache miss.
    if(snap.card&&!snap.haveInventory){const uint32_t lockStarted=micros();HistoryStorageGuard guard(2000);snap.lockWaitUs+=micros()-lockStarted;if(!guard.acquired()||!dailyHistoryMatches(snap))return String();const uint32_t at=millis();snap.paths=archivedLogPaths("daily",&snap.haveInventory);snap.listingMs=millis()-at;if(!snap.haveInventory)return String();snap.refreshedInventory=true;} // Publish the new list only after final generation validation while retaining directory-lock wait.
    std::unique_ptr<uint8_t,decltype(&free)> page(static_cast<uint8_t *>(ps_malloc(DAILY_READ_PAGE_BYTES)),&free); // Keep the archive parse page outside internal memory.
    std::unique_ptr<uint8_t,decltype(&free)> sector(static_cast<uint8_t *>(heap_caps_malloc(DAILY_READ_SECTOR_BYTES,MALLOC_CAP_INTERNAL|MALLOC_CAP_DMA|MALLOC_CAP_8BIT)),&free); // Keep only the card I/O buffer in DMA memory.
    if(!page||!sector)return String(); // The caller can retry after memory becomes available.
    // Build the superset while reading the archive once; the requested result still retains only its own days.
    std::unique_ptr<DailyChartRows> archive(cacheable?new(std::nothrow) DailyChartRows(30,includeBattery,snap.firstDay):nullptr);
    DailyChartRows *destination=archive?archive.get():chart;
    auto read=[&](const String &path,bool optional){return dailyFileJson(snap,path,controllerId,output,first,destination,page.get(),sector.get(),optional);}; // Use identical framing and revision checks for all files.
    if(snap.card){ // Keep original order for duplicate revisions within a reporting day.
      for(const auto &path:snap.paths){ // Decide from the validated name before taking the storage lock.
        if(beforeWindow(path,snap.firstDay)){++snap.skippedDays;continue;} // Exclude only files entirely outside the calendar view.
        if(!read(path,false))return String(); // Preserve required-file failures inside the range.
      }
    }else if(!read("/daily.1.csv",true))return String(); // A listed archive is required, while a freshly initialized fallback may be empty.
    if(!read("/daily.csv",true))return String(); // A new card can hold dated archives without a legacy current file.
    if(archive){
      if(!archive->complete)return String(); // A failed allocation or parse must not become a complete cached result.
      archive->copyTo(rows);
      if(rows.complete&&archive->bytes()<=256*1024&&dailyHistoryMatches(snap)){retained=std::move(archive);savedGeneration=snap.generation;savedRevision=snap.revision;savedBattery=includeBattery;savedFirstDay=snap.firstDay;}
    } // Retain only the bounded archive superset, never cache live measurements.
  }
  for(const auto &row:snap.liveRows){if(chart)chart->append(row);else{if((!first&&!output.concat(','))||!output.concat(row))return String();first=false;}} // Reconcile archived and live rows from the same reporting day.
  if(chart&&(!chart->complete||!chart->write(output)))return String(); // Return a retryable error rather than serving an incomplete selection.
  if(!output.concat(']'))return String();return output; // Close only a fully assembled response.
}
};

// One file pass serves all measurements requested for the same device.
struct TrendPoint {
  size_t ordinal = 0;
  String row;
};

static constexpr size_t TREND_ROW_PSRAM_RESERVE = 1024; // Keep each retained row buffer in PSRAM under the installed allocator threshold.

struct TrendSelection {
  String device; // Keep each requested device paired with its own metric and sampler.
  String metric;
  size_t matched = 0, interiorMatched = 0, emitted = 0, pointBudget = 150;
  uint32_t randomState = 1;
  String firstRow, lastRow;
  std::vector<TrendPoint> samples;
};

static uint32_t trendSelectionSeed(const String &deviceId, const String &metric) {
  uint32_t hash = 2166136261u; // Stable per device and metric so refreshes retain the same chart shape.
  for (const char *text : {deviceId.c_str(), metric.c_str()}) {
    for (const uint8_t *cursor = reinterpret_cast<const uint8_t *>(text); *cursor; ++cursor) {
      hash = (hash ^ *cursor) * 16777619u;
    }
    hash = (hash ^ 0xFFu) * 16777619u;
  }
  return hash ? hash : 1u;
}

static uint32_t nextTrendRandom(TrendSelection &series) {
  uint32_t value = series.randomState;
  value ^= value << 13; value ^= value >> 17; value ^= value << 5;
  series.randomState = value ? value : 1u;
  return series.randomState;
}

static void assignTrendRow(String &destination, const char *row, size_t length) {
  destination = "";
  destination.reserve(length + 1 > TREND_ROW_PSRAM_RESERVE ? length + 1 : TREND_ROW_PSRAM_RESERVE);
  destination.concat(row, length);
}

// Keep actual records in a bounded deterministic reservoir; endpoints are reserved separately.
static void retainTrendRow(TrendSelection &series, const char *row, size_t length) {
  if (!series.matched) {
    assignTrendRow(series.firstRow, row, length);
    assignTrendRow(series.lastRow, row, length);
    series.matched = 1;
    return;
  }

  if (series.matched >= 2) {
    ++series.interiorMatched;
    const size_t capacity = series.pointBudget > 2 ? series.pointBudget - 2 : 0;
    if (series.samples.size() < capacity) {
      TrendPoint point; point.ordinal = series.matched;
      point.row.reserve(TREND_ROW_PSRAM_RESERVE); point.row = series.lastRow;
      series.samples.push_back(std::move(point));
    } else if (capacity) {
      const size_t slot = static_cast<size_t>(
          (static_cast<uint64_t>(nextTrendRandom(series)) * series.interiorMatched) >> 32);
      if (slot < capacity) {
        series.samples[slot].ordinal = series.matched;
        series.samples[slot].row = series.lastRow;
      }
    }
  }

  ++series.matched;
  assignTrendRow(series.lastRow, row, length);
}

static void retainTrendRow(TrendSelection &series, const String &row) { // Keep the production sampling helper directly testable with constructed rows.
  retainTrendRow(series, row.c_str(), row.length());
}

static bool appendRecordedNumberOrNull(String &output, const char *text, size_t length) { // Preserve finite recorded numbers while making malformed observations valid JSON null.
  if (!text || !length || length >= 48) { output += "null"; return false; } // Bound validation storage and reject an empty observation.
  size_t at = 0; // Track the complete JSON-number grammar position.
  if (text[at] == '-') ++at; // Permit the JSON negative sign before the number.
  if (at >= length) { output += "null"; return false; } // Reject a sign without digits.
  if (text[at] == '0') { ++at; if (at < length && text[at] >= '0' && text[at] <= '9') { output += "null"; return false; } } // Reject JSON leading zeroes while accepting zero.
  else if (text[at] >= '1' && text[at] <= '9') { while (at < length && text[at] >= '0' && text[at] <= '9') ++at; } // Consume a nonzero integer without changing its spelling.
  else { output += "null"; return false; } // Reject names, signs and other malformed integer starts.
  if (at < length && text[at] == '.') { ++at; const size_t fractionStart = at; while (at < length && text[at] >= '0' && text[at] <= '9') ++at; if (at == fractionStart) { output += "null"; return false; } } // Require digits after a decimal point.
  if (at < length && (text[at] == 'e' || text[at] == 'E')) { ++at; if (at < length && (text[at] == '+' || text[at] == '-')) ++at; const size_t exponentStart = at; while (at < length && text[at] >= '0' && text[at] <= '9') ++at; if (at == exponentStart) { output += "null"; return false; } } // Require a complete exponent when present.
  if (at != length) { output += "null"; return false; } // Reject trailing characters that would invalidate the JSON number.
  char numericText[48] = {}; // Provide strtof a bounded terminated copy of the recorded field.
  memcpy(numericText, text, length); // Copy only the validated field without reading beyond the CSV row.
  char *end = nullptr; // Receive the conversion boundary for a second exactness check.
  errno = 0; // Reset conversion status before checking finite range.
  const float value = strtof(numericText, &end); // Convert the validated token using the firmware float representation.
  if (end != numericText + length || !isfinite(value)) { output += "null"; return false; } // Convert overflow, NaN and infinity observations to JSON null.
  output.concat(text, length); // Preserve every finite recorded value byte-for-byte.
  return true; // Report that the original finite numeric token was retained.
}

static bool appendTrendRecordJson(const String &record, const String &metric,
                                  String &output, bool &first, size_t &emitted,
                                  size_t maximumOutputBytes, bool compact = false) { // Retain the existing object format unless a client requests compact rows.
  const char *row = record.c_str();
  int commas[7], found = 0;
  for (int i = 0; i < static_cast<int>(record.length()) && found < 7; ++i)
    if (row[i] == ',') commas[found++] = i;
  if (found < 7) return true;

  const String device = record.substring(commas[2] + 1, commas[3]);
  const String unit = record.substring(commas[5] + 1, commas[6]);
  String quality = record.substring(commas[6] + 1); quality.trim();
  String encoded; encoded.reserve(384);
  encoded += compact ? "[" : "{\"epoch\":"; appendRecordedNumberOrNull(encoded, row, commas[0]); // Preserve a valid epoch and null a malformed timestamp.
  encoded += compact ? "," : ",\"monotonic_ms\":"; appendRecordedNumberOrNull(encoded, row + commas[0] + 1, commas[1] - commas[0] - 1); // Preserve valid monotonic time and null malformed text.
  encoded += compact ? ",\"" : ",\"device\":\""; encoded += escapedJson(device); // Escape the recorded device identity.
  encoded += compact ? "\",\"" : "\",\"metric\":\""; encoded += escapedJson(metric); // Preserve the selected metric name.
  encoded += compact ? "\"," : "\",\"value\":"; appendRecordedNumberOrNull(encoded, row + commas[4] + 1, commas[5] - commas[4] - 1); // Preserve finite readings and represent invalid observations as null.
  encoded += compact ? ",\"" : ",\"unit\":\""; encoded += escapedJson(unit); // Preserve the recorded unit without repeated field names.
  encoded += compact ? "\",\"" : "\",\"quality\":\""; encoded += escapedJson(quality); encoded += compact ? "\"]" : "\"}"; // Preserve quality and close the chosen row format.
  const size_t commaBytes = first ? 0 : 1;
  if (output.length() + commaBytes + encoded.length() + 1 > maximumOutputBytes) return false;
  if (!first) output += ','; first = false; output += encoded;
  ++emitted;
  return true;
}

static bool appendPackedTrendRecord(const String &record, size_t selectionIndex, String &output, bool &first, size_t &emitted, size_t maximumOutputBytes) { // Encode the same seven fields using the exact selected device and metric index.
  const char *row = record.c_str(); int commas[7], found = 0; // Retain the existing bounded CSV field boundaries.
  for (int i = 0; i < static_cast<int>(record.length()) && found < 7; ++i) if (row[i] == ',') commas[found++] = i; // Locate each recorded field without changing its value.
  if (found < 7) return true; // Preserve the established handling of an incomplete row.
  const String unit = record.substring(commas[5] + 1, commas[6]); String quality = record.substring(commas[6] + 1); quality.trim(); // Preserve the same unit and quality text as compact output.
  String encoded; if (!encoded.reserve(record.length() * 2 + 64)) return false; encoded += '['; appendRecordedNumberOrNull(encoded, row, commas[0]); encoded += ','; appendRecordedNumberOrNull(encoded, row + commas[0] + 1, commas[1] - commas[0] - 1); encoded += ','; encoded += static_cast<unsigned>(selectionIndex); encoded += ','; appendRecordedNumberOrNull(encoded, row + commas[4] + 1, commas[5] - commas[4] - 1); encoded += ",\""; encoded += escapedJson(unit); encoded += "\",\""; encoded += escapedJson(quality); encoded += "\"]"; // Preserve valid recorded fields and null malformed numeric fields.
  if (output.length() + (first ? 0 : 1) + encoded.length() + 2 > maximumOutputBytes) return false; // Reserve space for the closing packed envelope.
  if (!first) output += ','; first = false; output += encoded; ++emitted; return true; // Publish one bounded complete point.
}

static void appendTrendSelectionJson(TrendSelection &series, String &output, bool &first) {
  if (!series.matched) return;
  std::sort(series.samples.begin(), series.samples.end(),
      [](const TrendPoint &left, const TrendPoint &right) { return left.ordinal < right.ordinal; });
  series.emitted = 0;
  appendTrendRecordJson(series.firstRow, series.metric, output, first, series.emitted, SIZE_MAX);
  for (const TrendPoint &point : series.samples)
    appendTrendRecordJson(point.row, series.metric, output, first, series.emitted, SIZE_MAX);
  if (series.matched > 1)
    appendTrendRecordJson(series.lastRow, series.metric, output, first, series.emitted, SIZE_MAX);
}

// History trend jobs keep file reads and result serialization out of the HTTP handler.
static void accountTrendHistoryReader();
struct HistorySliceTimer {
  uint32_t startedUs = micros();
  uint32_t readWaitAtStart = 0, metadataAtStart = 0;
  bool trackActiveJob = false;
  void beginActiveJob() {
    trackActiveJob = true;
    startedUs = micros();
    readWaitAtStart = historyReadWaitUs;
    metadataAtStart = historyMetadataUs;
  }
  ~HistorySliceTimer() {
    accountTrendHistoryReader();
    const uint32_t elapsedUs = static_cast<uint32_t>(micros() - startedUs);
    historyMaximumSliceUs = max(historyMaximumSliceUs, elapsedUs);
    if (!trackActiveJob) return;
    historyServiceUs += elapsedUs;
    const uint32_t readWaitUs = historyReadWaitUs - readWaitAtStart;
    const uint32_t metadataUs = historyMetadataUs - metadataAtStart;
    const uint64_t accountedUs = static_cast<uint64_t>(readWaitUs) + metadataUs;
    historyProcessingUs += accountedUs < elapsedUs ? static_cast<uint32_t>(elapsedUs - accountedUs) : 0;
  }
};

enum class TrendHistoryJobState : uint8_t { FREE, QUEUED, SCANNING, SERIALIZING, COMPLETE, FAILED };
static constexpr size_t TREND_HISTORY_JOB_CAPACITY = 3;
static constexpr size_t TREND_HISTORY_MAX_ROW_BYTES = 512;
static constexpr size_t TREND_HISTORY_MAX_RESULT_BYTES = 256 * 1024;
static constexpr size_t TREND_EXACT_PAGE_BYTES = 64 * 1024; // Bounded response page, not a reservoir.
static constexpr size_t TREND_HISTORY_MAX_METRICS = 9;
static constexpr size_t TREND_FULL_RESOLUTION_MAX_METRICS = 16; // Fit the complete Battery view in one scan, without expanding the page buffer.
static constexpr uint32_t TREND_HISTORY_INDEX_BLOCK_BYTES = 64 * 1024;
static constexpr const char *TREND_HISTORY_INDEX_HEADER = "HIDX1";
static constexpr size_t TREND_HISTORY_PREFERRED_TOTAL_POINTS = 1200; // Preserve the established 1,200-point target where possible, while retaining at least 150 points per selected metric.
static constexpr uint32_t TREND_HISTORY_ABANDON_MS = 120000; // Match the paired client's bounded request lifetime when a card read delays a poll.
static constexpr uint32_t TREND_HISTORY_RESULT_TTL_MS = 30000;
static constexpr uint32_t TREND_HISTORY_SLICE_US = 12000; // Amortize scheduler overhead while keeping each cooperative pass below one display frame.
static constexpr uint16_t TREND_HISTORY_SLICE_ROWS = 4096; // Let the elapsed-time and read-window bounds, rather than a small row count, govern cooperative scan work.

struct TrendHistoryJob {
  TrendHistoryJobState state = TrendHistoryJobState::FREE;
  bool compact = false; // Store the response format with its own queued job.
  bool packed = false; // Store the explicit dictionary representation without changing existing formats.
  bool levelsOnly = false; // Longer summaries need the closing percentage without the daily spread.
  bool prepareBatteryWeek = false; // A low-priority internal request uses the same exact reader as the dashboard.
  bool exact = false, exactPageReady = false, batteryDays = false; // The daily battery reduction is opt-in, never a replacement for detailed History.
  uint8_t plotMode = 0; // 1 = compact plot, 2 = yield increments, 3 = detailed paged plot.
  uint32_t previewRows = 0,previewMs = 0; // Bound snapshots of a plot in progress independently of raw page acknowledgements.
  uint32_t plotCadence = 60; // Capture the logging cadence when admitting a display job.
  uint32_t exactPage = 1, exactRecords = 0; // One acknowledged raw page per job; scanner owns the next unread row.
  uint32_t id = 0, sequence = 0, fromEpoch = 0, toEpoch = 0;
  uint32_t queuedMs = 0, lastPollMs = 0, completedMs = 0, scannedRows = 0;
  uint8_t restartCount = 0;
  bool grouped = false; // Distinguish exact cross-device pairs from the established request shape.
  bool preserveDeviceDensity = false; // Keep each device's prior sampling budget for explicitly requested equipment comparisons.
  String metrics, deviceId, pairSpec, result, error; // Keep the complete selection with its queued job.
};

struct TrendHistoryPath {
  char path[64] = {};
  uint32_t startBytes = 0;
  uint32_t endBytes = 0;
  uint32_t firstRecordedEpoch=0; // A legacy segment can begin with a reading instead of a CSV heading.
  bool headerRequired = true, indexUsed = false, indexBackfill = false, skip = false;
};

struct TrendHistoryIndexEntry {
  uint32_t startBytes = 0, endBytes = 0;
  uint32_t minimumEpoch = 0, maximumEpoch = 0;
  uint32_t rowCount = 0, checksum = 0;
};

struct TrendMetricLookupEntry { // Keep the lookup sorted without changing requested response order.
  String device; // Preserve the exact device key when several devices share a metric name.
  String metric; // Preserve the exact metric key from the caller.
  size_t selectionIndex = 0; // Point to the existing sampling state for this metric.
};

// Advisory raw rows: no resampling, reordering, or durable log replacement.
class HistoryDeviceCache {
 public:
  static constexpr size_t capacity = 3 * 1024 * 1024;
  char *data = nullptr;
  size_t used = 0;
  String device;
  uint32_t lowerEpoch = 0, generation = 0, archiveSequence = 0, currentEnd = 0;
  bool ready = false, building = false;
  void invalidate() { ready = false; building = false; used = 0; }
  bool begin(const String &id, uint32_t lower, uint32_t gen, uint32_t sequence) {
    invalidate();
    if (!id.length()) return false;
    if (!data) data = static_cast<char *>(ps_malloc(capacity));
    if (!data) return false;
    device = id; lowerEpoch = lower; generation = gen; archiveSequence = sequence;
    currentEnd = 0; building = true; return true;
  }
  bool matches(const String &id, uint32_t lower, uint32_t gen, uint32_t sequence) const {
    return ready && device == id && lower >= lowerEpoch && generation == gen && archiveSequence == sequence;
  }
  void append(const char *row, size_t length) {
    if (!building) return;
    const char *end = row + length, *fields[4]; const char *cursor = row;
    for (size_t i = 0; i < 4; ++i) {
      fields[i] = static_cast<const char *>(memchr(cursor, ',', end - cursor));
      if (!fields[i]) return;
      cursor = fields[i] + 1;
    }
    const size_t count = fields[3] - fields[2] - 1;
    if (device.length() != count || memcmp(fields[2] + 1, device.c_str(), count)) return;
    if (static_cast<uint32_t>(strtoul(row, nullptr, 10)) < lowerEpoch) return;
    if (length + 1 > capacity - used) { invalidate(); return; }
    memcpy(data + used, row, length); used += length; data[used++] = '\n';
  }
};
static HistoryDeviceCache historyDeviceCache;
static bool historyCacheHit = false;
static uint32_t historyCacheTailBytes = 0;

// The quick battery charts need the latest measured SOC and maximum cell spread per day,
// not thousands of raw rows. Retain the original winning rows so the checked page protocol
// and browser decoder preserve timestamps, units and quality. No new task or SD owner.
#include "HistoryPlots.h" // Reduce daily battery rows and display samples on the existing History worker.
enum class TrendHistoryPhase : uint8_t { IDLE, LISTING, SCANNING, CACHED, SERIALIZING };
struct WeekPositions { // Bounded seek list for a completed week, with no cached readings on disk.
  struct Source { uint32_t number=0, size=0, modified=0; }; // Number zero identifies the growing trends file.
  struct Row { uint32_t source=0, offset=0, length=0, hash=0; }; // Each slot refers to one original measurement.
  uint32_t format=0x574B5031, first=0, last=0, archive=0, count=0; // WKP1 binds a reporting calendar to one rotation.
  Source sources[12]{}; // More than twelve relevant files use the complete reader.
  Row rows[14]{}; // Latest state of charge and largest cell spread per day.
  uint32_t checksum=0; // Cover each source and location before using a seek.
  void observe(uint32_t number,uint32_t size,uint32_t modified) { // Track every file contributing to the reduction.
    if(!modified||count>=12U){format=0;return;} // No unverified source or truncated file list may be published.
    sources[count++]={number,size,modified}; // The active file follows the retained archives.
  } // Slot ownership lasts only for this scan.
}; // Index contents are advisory. Original CSV values supply every chart point.

struct TrendHistoryScanner {
  bool cacheBuilding = false, cacheTail = false;
  size_t cachePosition = 0;
  uint32_t cacheCurrentEnd = 0;
  bool active = false, microSd = false, firstOutput = true, hasActivePath = false;
  bool currentPathVisited = false, headerSkipped = false, fileOpen = false;
  uint8_t jobIndex = 0, fallbackPathIndex = 0;
  size_t serializeSelection = 0, serializeRecord = 0;
  uint32_t generation = 0, startedMs = 0, lastServiceMs = 0, nextArchiveSequence = 1, archiveSequenceLimit = 0;
  size_t archivePosition = 0;
  bool directoryChecked = false, useArchiveDirectory = false;
  uint32_t accountedReadWaitUs = 0, accountedReadCalls = 0;
  uint32_t filesScanned = 0;
  uint64_t logicalCursor = 0, serializationUs = 0;
  bool indexBackfillActive = false, indexBlockUnknownEpoch = false;
  uint32_t indexBlockStart = 0, indexBlockEnd = 0, indexBlockMinimumEpoch = UINT32_MAX;
  uint32_t indexBlockMaximumEpoch = 0, indexBlockRows = 0, indexBackfillStartedMs = 0;
  TrendHistoryPhase phase = TrendHistoryPhase::IDLE;
  TrendHistoryPath activePath;
  std::vector<TrendHistoryIndexEntry> indexEntries;
  TrendPlotReduction plot; // Owned only for an explicitly requested display reduction.
  bool fullBatteryWeek = false; // Only a complete reporting week may seed the incremental battery chart.
  uint32_t batterySamplesAtStart = 0; // A write arriving mid-scan must remain eligible for the next idle refresh.
  uint32_t batteryLastEpoch = 0; // Prevent a historical request from receiving later measurements.
  WeekPositions positions; // Keep original row locations alongside the active reduction.
  DailyBatteryTrendRows batteryDays; // Only the active scanner owns this bounded reduction.
  std::vector<TrendMetricLookupEntry> metricIndex; // Find requested metrics without scanning every selection for each row.
  std::vector<TrendSelection> selections;
};

static std::array<TrendHistoryJob, TREND_HISTORY_JOB_CAPACITY> trendHistoryJobs;
bool historyJobsPending() { // All readers and writers hold the storage lease, including the independent History worker.
  for (const TrendHistoryJob &job : trendHistoryJobs) if (job.state == TrendHistoryJobState::QUEUED || job.state == TrendHistoryJobState::SCANNING || job.state == TrendHistoryJobState::SERIALIZING) return true; // Keep the worker responsive only while a query can advance.
  return false; // Completed or idle jobs do not require a fast service cadence.
}
static TrendHistoryScanner trendHistoryScanner;
static File trendHistoryFile;
static int trendHistoryDirectDescriptor = -1;
alignas(HistoryLineReader) static uint8_t trendHistoryReaderStorage[sizeof(HistoryLineReader)];
static HistoryLineReader *trendHistoryReader = nullptr;
static uint32_t trendHistoryNextId = 1, trendHistoryNextSequence = 1;
static uint32_t historyIndexHits = 0, historyIndexMisses = 0, historyIndexInvalid = 0;
static uint32_t historyIndexFilesSkipped = 0, historyIndexBlocksMatched = 0;
static uint64_t historyIndexBytesSkipped = 0, historyIndexBytesScanned = 0;
static uint32_t historyIndexBackfillFiles = 0, historyIndexBackfillMs = 0, historyIndexBackfillBlocks = 0;

static bool trendHistoryPathExists(const char *path) {
  const uint32_t startedUs = micros();
  const bool exists = solsticeLogStorage.currentExists(path);
  historyMetadataUs += static_cast<uint32_t>(micros() - startedUs);
  return exists;
}

static File openTrendHistoryFile(const char *path) {
  const uint32_t startedUs = micros();
  File file = solsticeLogStorage.openCurrentReadOnly(path);
  ++historyFileOpenCalls;
  historyMetadataUs += static_cast<uint32_t>(micros() - startedUs);
  return file;
}

static uint32_t trendHistoryFileSize(File &file) {
  const uint32_t startedUs = micros();
  const uint32_t size = static_cast<uint32_t>(file.size());
  historyMetadataUs += static_cast<uint32_t>(micros() - startedUs);
  return size;
}

static bool seekTrendHistoryFile(File &file, uint32_t offset) {
  const uint32_t startedUs = micros();
  const bool sought = file.seek(offset);
  ++historyFileSeekCalls;
  historyMetadataUs += static_cast<uint32_t>(micros() - startedUs);
  return sought;
}

static void closeTrendHistoryFile(File &file) {
  if (!file) return;
  const uint32_t startedUs = micros();
  file.close();
  ++historyFileCloseCalls;
  historyMetadataUs += static_cast<uint32_t>(micros() - startedUs);
}

static void closeTrendHistoryFileHandle() {
  if (trendHistoryDirectDescriptor >= 0) {
    ::close(trendHistoryDirectDescriptor);
    trendHistoryDirectDescriptor = -1;
  }
  closeTrendHistoryFile(trendHistoryFile);
  trendHistoryScanner.fileOpen = false;
}

static void closeTrendHistoryFileForStorageChange() {
  closeTrendHistoryFileHandle(); // Preserve buffered rows and reader offset so failed mutations can reopen at the physical prefetch cursor.
}

static void closeTrendHistoryReader() {
  if (trendHistoryReader) { accountTrendHistoryReader(); trendHistoryReader->~HistoryLineReader(); trendHistoryReader = nullptr; }
  closeTrendHistoryFileHandle();
}

static void resetIndexedPlot(); // Dispose the indexed range on all existing scan exit paths.
static void resetTrendHistoryScanner() {
  resetIndexedPlot(); // Expiry and cancellation cannot leave a cursor in a later graph.
  if (trendHistoryScanner.cacheBuilding || trendHistoryScanner.cacheTail) historyDeviceCache.invalidate();
  closeTrendHistoryReader();
  trendHistoryScanner.selections.clear();
  trendHistoryScanner = TrendHistoryScanner{};
}

static void setTrendHistoryFailure(TrendHistoryJob &job, const char *message) {
  job.state = TrendHistoryJobState::FAILED;
  job.error = message;
  job.completedMs = millis();
  if (trendHistoryScanner.active && &job == &trendHistoryJobs[trendHistoryScanner.jobIndex])
    resetTrendHistoryScanner();
}

static void expireTrendHistoryJobs(uint32_t now) {
  for (size_t i = 0; i < trendHistoryJobs.size(); ++i) {
    TrendHistoryJob &job = trendHistoryJobs[i];
    if (job.state == TrendHistoryJobState::FREE) continue;
    const bool inProgress = job.state == TrendHistoryJobState::QUEUED ||
        job.state == TrendHistoryJobState::SCANNING || job.state == TrendHistoryJobState::SERIALIZING;
    const bool waitingForReader=inProgress&&job.exactPageReady&&static_cast<uint32_t>(now-job.lastPollMs)>20000U; // A closed page can no longer acknowledge its buffered result.
    const bool yielded=waitingForReader&&std::any_of(trendHistoryJobs.begin(),trendHistoryJobs.end(),[](const TrendHistoryJob &other){return other.state==TrendHistoryJobState::QUEUED&&!other.prepareBatteryWeek;}); // Yield only when an actual foreground request is waiting.
    const bool expired = inProgress ? yielded||static_cast<uint32_t>(now - job.lastPollMs) > TREND_HISTORY_ABANDON_MS :
        static_cast<uint32_t>(now - job.completedMs) > TREND_HISTORY_RESULT_TTL_MS;
    if (!expired) continue;
    if (trendHistoryScanner.active && trendHistoryScanner.jobIndex == i) resetTrendHistoryScanner();
    job = TrendHistoryJob{}; // Release every field of the retired request through the same default state.
  }
}

bool parseHistoryTrendJobId(const String &text, uint32_t &id) {
  if (!text.length() || text.length() > 10) return false;
  uint64_t parsed = 0;
  for (size_t i = 0; i < text.length(); ++i) {
    const char digit = text[i];
    if (digit < '0' || digit > '9') return false;
    parsed = parsed * 10 + static_cast<uint8_t>(digit - '0');
    if (parsed > UINT32_MAX) return false;
  }
  if (!parsed) return false;
  id = static_cast<uint32_t>(parsed);
  return true;
}

static bool validTrendHistoryMetricList(const String &metrics) {
  if (!metrics.length() || metrics.length() > TREND_HISTORY_MAX_METRICS * 48 + TREND_HISTORY_MAX_METRICS - 1) return false;
  size_t names = 0; int start = 0;
  while (start < static_cast<int>(metrics.length())) {
    int end = metrics.indexOf(',', start); if (end < 0) end = metrics.length();
    String name = metrics.substring(start, end); name.trim();
    if (!name.length() || name.length() > 48 || ++names > TREND_HISTORY_MAX_METRICS) return false;
    start = end + 1;
  }
  return names > 0;
}

static void trendHistoryErrorBody(String &body, const char *message) {
  body = String("{\"error\":\"") + escapedJson(message) + "\"}";
}

static bool parseTrendHistoryPairs(const String &raw, std::vector<TrendSelection> &pairs, String &error, size_t maximumPairs) { // Validate the explicit bounded pair contract before queueing any work.
  if (!raw.length() || raw.length() > 4096) { error = "History pairs must be a non-empty JSON array within 4 KiB."; return false; } // Bound parsing and reject an absent list.
  if (memchr(raw.c_str(), 0, raw.length()) || raw.indexOf("\\u0000") >= 0) { error = "History pair identifiers cannot contain a null character."; return false; } // Reject both literal and escaped NULs before cJSON can truncate identities or trailing input.
  cJSON *root = cJSON_ParseWithLengthOpts(raw.c_str(), raw.length() + 1U, nullptr, 1); // Include the String terminator required by cJSON's strict bounded parser.
  if (!root || !cJSON_IsArray(root)) { if (root) cJSON_Delete(root); error = "History pairs must be a JSON array."; return false; } // Reject malformed or non-array requests.
  const int count = cJSON_GetArraySize(root); // Bound allocations and response points to the existing metric limit.
  if (count < 1 || count > static_cast<int>(maximumPairs)) { cJSON_Delete(root); error = maximumPairs == TREND_FULL_RESOLUTION_MAX_METRICS ? "Full-resolution History pairs must contain 1 to 16 entries." : "History pairs must contain 1 to 9 entries."; return false; } // Preserve the existing selection limit.
  pairs.clear(); pairs.reserve(static_cast<size_t>(count)); // Prepare only the bounded requested selections.
  for (int index = 0; index < count; ++index) { // Require every array entry to carry both exact keys.
    const cJSON *item = cJSON_GetArrayItem(root, index); // Inspect one ordered pair without accepting wildcard forms.
    const cJSON *device = item && cJSON_IsObject(item) ? cJSON_GetObjectItemCaseSensitive(item, "device") : nullptr; // Read the exact device key.
    const cJSON *metric = item && cJSON_IsObject(item) ? cJSON_GetObjectItemCaseSensitive(item, "metric") : nullptr; // Read the exact metric key.
    if (!item || !cJSON_IsObject(item) || cJSON_GetArraySize(item) != 2 || !device || !cJSON_IsString(device) || !metric || !cJSON_IsString(metric) || !device->valuestring || !metric->valuestring) { cJSON_Delete(root); error = "Each History pair needs exactly device and metric strings."; return false; } // Reject missing, repeated or extra fields.
    String deviceText(device->valuestring), metricText(metric->valuestring); String trimmedDevice = deviceText, trimmedMetric = metricText; trimmedDevice.trim(); trimmedMetric.trim(); // Reject whitespace-padded identities instead of silently changing exact keys.
    if (trimmedDevice != deviceText || trimmedMetric != metricText) { cJSON_Delete(root); error = "History pair device and metric strings may not have surrounding whitespace."; return false; } // Keep identities exact rather than normalizing them silently.
    if (!deviceText.length() || !metricText.length() || deviceText.length() > 32 || metricText.length() > 48 || deviceText.indexOf('\n') >= 0 || deviceText.indexOf('\r') >= 0 || deviceText.indexOf('\t') >= 0 || metricText.indexOf(',') >= 0 || metricText.indexOf('\n') >= 0 || metricText.indexOf('\r') >= 0 || metricText.indexOf('\t') >= 0) { cJSON_Delete(root); error = "History pair device or metric exceeds its bounds."; return false; } // Keep each identity inside the scanner's bounded encoding.
    for (const TrendSelection &prior : pairs) if (prior.device == deviceText && prior.metric == metricText) { cJSON_Delete(root); error = "History pairs must be unique."; return false; } // Avoid ambiguous duplicate samplers.
    TrendSelection pair; pair.device = deviceText; pair.metric = metricText; pairs.push_back(std::move(pair)); // Preserve caller order for deterministic output ordering.
  }
  cJSON_Delete(root); return true; // Return only fully validated exact pairs.
}

static bool encodeTrendHistoryPairs(const std::vector<TrendSelection> &pairs, String &encoded) { // Store validated pair identity in a compact internal form for the queued job.
  encoded = ""; if (!encoded.reserve(82 * pairs.size())) return false; // Refuse to queue when the bounded internal representation cannot be allocated.
  for (const TrendSelection &pair : pairs) { // Preserve caller order while checking every concatenation.
    if (encoded.length() && !encoded.concat('\n')) return false; // Keep pair records unambiguous for the scanner.
    if (!encoded.concat(pair.device) || !encoded.concat('\t') || !encoded.concat(pair.metric)) return false; // Require complete device/metric ownership before publication.
  }
  return true; // Return only a fully encoded bounded pair list.
}

class TrendHistoryQueue { // One admission path for raw, grouped, exact, battery-day and display-summary jobs.
 public:
  static uint16_t enqueue(TrendHistoryJob &&candidate, String &responseBody) { // Admit only a fully validated selection under the existing storage boundary.
    if (cardMaintenanceBlocksWrites()) { trendHistoryErrorBody(responseBody, "History reads are paused for card maintenance"); return 503; } // Preserve the maintenance gate.
    HistoryStorageGuard storageGuard; if (!storageGuard.acquired()) { ++historyStorageLockFailures; trendHistoryErrorBody(responseBody, "History storage is busy; retry shortly"); return 503; } // Preserve bounded storage admission.
    expireTrendHistoryJobs(millis()); // Reclaim abandoned work before looking for capacity.
    if (!flashLoggingOnline) { trendHistoryErrorBody(responseBody, "History logging storage is unavailable"); return 503; } // Do not publish a job without readable storage.
    TrendHistoryJob *available = nullptr; // Prefer compatible work even when an earlier slot is free.
    for (TrendHistoryJob &slot : trendHistoryJobs) { // Inspect the bounded queue under its existing storage guard.
      if (!available && slot.state == TrendHistoryJobState::FREE) available = &slot; // Remember the first free slot.
      if (!candidate.batteryDays || candidate.levelsOnly || slot.levelsOnly || !slot.prepareBatteryWeek || slot.fromEpoch != candidate.fromEpoch || candidate.toEpoch > slot.toEpoch) continue; // Require the same calendar baseline.
      const bool scanning = slot.state == TrendHistoryJobState::SCANNING && trendHistoryScanner.active && &trendHistoryJobs[trendHistoryScanner.jobIndex] == &slot; // Confirm ownership before adopting the cursor.
      if (slot.state != TrendHistoryJobState::QUEUED && (!scanning || trendHistoryScanner.batteryLastEpoch > candidate.toEpoch)) continue; // Exclude future readings.
      available = &slot; // Promote only after the acknowledgement allocation succeeds.
      break; // At most one background scan can own this week.
    }
    if (available) { // Keep unrelated queue entries unchanged.
      TrendHistoryJob &slot = *available; // Preserve scanner ownership by index.
      String reply; if (!reply.reserve(64) || !reply.concat("{\"job_id\":") || !reply.concat(String(trendHistoryNextId)) || !reply.concat(",\"status\":\"queued\"}")) { trendHistoryErrorBody(responseBody, "History response memory unavailable"); return 503; } // Never leave an orphan queued job when its acknowledgement cannot be built.
      candidate.id = trendHistoryNextId++; if (!trendHistoryNextId) trendHistoryNextId = 1; // Preserve nonzero wrapping IDs.
      if (slot.prepareBatteryWeek) { // Continue the existing scan for the requesting browser.
        slot.prepareBatteryWeek = false; // Protect the foreground request from preemption.
        slot.id = candidate.id; // Use the new public poll identifier.
        slot.toEpoch = candidate.toEpoch; // Filter remaining records at the requested end.
        slot.queuedMs = slot.lastPollMs = millis(); // Start measuring foreground time when the browser claims this scan.
        ++historyQueryCount; // Count only the foreground request.
        responseBody = std::move(reply); // Send the acknowledged job identity.
        return 202; // Resume at the saved cursor on the next slice.
      }
      candidate.sequence = trendHistoryNextSequence++; if (!trendHistoryNextSequence) trendHistoryNextSequence = 1; // Preserve FIFO selection ordering.
      candidate.queuedMs = candidate.lastPollMs = millis(); // Initialize both timestamps together.
      candidate.plotCadence = candidate.plotMode ? historyPlotCadence() : 60U; // Capture the configured cadence only for summary jobs.
      candidate.state = TrendHistoryJobState::QUEUED; slot = std::move(candidate); // Replace the entire old slot, including exact-page and reduction fields, in one locked operation.
      ++historyQueryCount; responseBody = std::move(reply); return 202; // Acknowledge only a published job.
    }
    trendHistoryErrorBody(responseBody, "History query queue is full; retry shortly"); return 503; // Preserve bounded capacity.
  }
};

uint16_t createTrendHistoryJob(const String &metrics, uint32_t fromEpoch, uint32_t toEpoch,
                               const String &deviceId, String &responseBody, bool compact, bool packed) { // Validate a legacy single-device selection without duplicating queue ownership.
  if (packed && !deviceId.length()) { trendHistoryErrorBody(responseBody, "Packed History requires a device"); return 400; } // Keep dictionary identities exact.
  if (!validTrendHistoryMetricList(metrics) || deviceId.length() > 32) { trendHistoryErrorBody(responseBody, "History trend query is invalid or exceeds its bounds"); return 400; } // Bound the request before retaining it.
  TrendHistoryJob candidate; candidate.metrics = metrics; candidate.deviceId = deviceId; // Start every request with the type's complete default state.
  if (candidate.metrics != metrics || candidate.deviceId != deviceId) { trendHistoryErrorBody(responseBody, "History selection memory unavailable"); return 503; } // Refuse a truncated identity after allocation failure.
  candidate.fromEpoch = fromEpoch; candidate.toEpoch = toEpoch; candidate.compact = compact; candidate.packed = packed; // Set only the fields specific to this request shape.
  return TrendHistoryQueue::enqueue(std::move(candidate), responseBody); // Share admission with every exact and grouped query.
}

uint16_t createTrendHistoryPairJob(const String &pairsJson, uint32_t fromEpoch, uint32_t toEpoch,
                                   String &responseBody, bool compact, bool preserveDeviceDensity, bool packed, bool exact, bool batteryDays, uint8_t plotMode) { // Bind the optional daily reduction before publishing the existing job.
  std::vector<TrendSelection> pairs; String error; // Keep parsing temporary and outside the shared scanner state.
  if (!parseTrendHistoryPairs(pairsJson, pairs, error, exact ? TREND_FULL_RESOLUTION_MAX_METRICS : TREND_HISTORY_MAX_METRICS)) { trendHistoryErrorBody(responseBody, error.c_str()); return 400; } // Reject malformed requests before they claim a queue slot.
  const bool levelsOnly=batteryDays&&pairs.size()==1; // A single state-of-charge series identifies the extended calendar.
  if(levelsOnly){ // Validate the selector independently of the paired weekly read.
    if(!exact||!fromEpoch||toEpoch<fromEpoch||toEpoch-fromEpoch>=90U*86400U||pairs[0].device!="jbd"||pairs[0].metric!="soc"){trendHistoryErrorBody(responseBody,"Invalid battery level period");return 400;} // Keep the response bounded.
  }else if (batteryDays) { // Only the weekly chart requires the cell spread.
    if (!exact || !fromEpoch || toEpoch < fromEpoch || toEpoch-fromEpoch >= 7U*86400U || pairs.size()!=2 ||
        pairs[0].device!="jbd" || pairs[0].metric!="soc" || pairs[1].device!="jbd" || pairs[1].metric!="cell_delta") { trendHistoryErrorBody(responseBody,"Invalid seven-day battery History request");return 400; } // Refuse unrelated reductions and unbounded intervals.
  }
  if(plotMode){ // Require a finite display range; the unbounded/raw API remains available separately.
    if(!exact||batteryDays||plotMode>3||!fromEpoch||toEpoch<fromEpoch||toEpoch-fromEpoch>365U*86400U||(plotMode==2&&toEpoch-fromEpoch>=86400U)){trendHistoryErrorBody(responseBody,"Invalid plot History range");return 400;}
    if(plotMode==2)for(const auto &pair:pairs)if(pair.metric!="yield"){trendHistoryErrorBody(responseBody,"Solar plot requires yield measurements");return 400;} // A counter sum is never used for another metric.
  }
  if (preserveDeviceDensity) { // Bound higher-density equipment requests to two devices and the existing per-device point limits.
    size_t devices = 0, points = 0; // Estimate retained row storage before accepting the combined request.
    for (size_t i = 0; i < pairs.size(); ++i) { bool first = true; size_t count = 0; for (size_t j = 0; j < pairs.size(); ++j) { if (j < i && pairs[j].device == pairs[i].device) first = false; if (pairs[j].device == pairs[i].device) ++count; } if (first) { ++devices; points += count * max(static_cast<size_t>(150), TREND_HISTORY_PREFERRED_TOTAL_POINTS / count); } } // Retain the original sample budget for each complete device group.
    if (devices > 2 || ESP.getFreePsram() < 2ULL * points * (TREND_ROW_PSRAM_RESERVE + sizeof(TrendPoint))) { trendHistoryErrorBody(responseBody, "Combined History needs more memory; retry each device separately"); return 409; } // Let the client fall back to independent scans without reducing detail.
  }
  String encodedPairs; if (!encodeTrendHistoryPairs(pairs, encodedPairs)) { trendHistoryErrorBody(responseBody, "History pair selection could not be allocated; retry shortly"); return 503; } // Do not claim a queue slot until its exact selection is retained.
  TrendHistoryJob candidate; candidate.fromEpoch = fromEpoch; candidate.toEpoch = toEpoch; candidate.pairSpec = std::move(encodedPairs); // A new job starts with no previous result, counters or page state.
  candidate.grouped = true; candidate.preserveDeviceDensity = preserveDeviceDensity; candidate.compact = compact; candidate.packed = packed; candidate.exact = exact; candidate.batteryDays = batteryDays; candidate.levelsOnly = levelsOnly; candidate.plotMode = plotMode; // Retain only the validated request-specific representation and density.
  return TrendHistoryQueue::enqueue(std::move(candidate), responseBody); // Publish through the same queue owner as legacy queries.
}

uint16_t createTrendHistoryPairJob(const String &pairsJson, uint32_t fromEpoch, uint32_t toEpoch, String &responseBody, bool compact, bool preserveDeviceDensity, bool packed) {
  return createTrendHistoryPairJob(pairsJson, fromEpoch, toEpoch, responseBody, compact, preserveDeviceDensity, packed, false, false, 0);
}
uint16_t createTrendExactHistoryJob(const String &pairsJson, uint32_t fromEpoch, uint32_t toEpoch, String &responseBody) {
  if (fromEpoch && toEpoch && fromEpoch > toEpoch) { trendHistoryErrorBody(responseBody, "History range is reversed"); return 400; }
  return createTrendHistoryPairJob(pairsJson, fromEpoch, toEpoch, responseBody, false, false, false, true, false, 0); // Preserve full resolution for every existing caller.
}
uint16_t createTrendPlotJob(const String &pairsJson,uint32_t fromEpoch,uint32_t toEpoch,uint8_t mode,String &responseBody){ // Reuse the existing exact-job admission and checked pages.
  return createTrendHistoryPairJob(pairsJson,fromEpoch,toEpoch,responseBody,false,false,false,true,false,mode);
}
uint16_t createTrendBatteryLevelsJob(uint32_t fromEpoch,uint32_t toEpoch,String &responseBody) { // Route long summaries through the checked page queue.
  return createTrendHistoryPairJob("[{\"device\":\"jbd\",\"metric\":\"soc\"}]",fromEpoch,toEpoch,responseBody,false,false,false,true,true,0); // Keep exact source records for selected dates.
}
uint16_t createTrendBatteryDaysJob(uint32_t fromEpoch,uint32_t toEpoch,String &responseBody) { // Queue one bounded daily reduction on the same History worker.
  return createTrendHistoryPairJob("[{\"device\":\"jbd\",\"metric\":\"soc\"},{\"device\":\"jbd\",\"metric\":\"cell_delta\"}]",fromEpoch,toEpoch,responseBody,false,false,false,true,true,0); // Fixed identities match the recorded battery metrics.
}
uint16_t createTrendHistoryPairJob(const String &pairsJson, uint32_t fromEpoch, uint32_t toEpoch, String &responseBody, bool compact, bool preserveDeviceDensity) { // Preserve the existing grouped History entry point.
  return createTrendHistoryPairJob(pairsJson, fromEpoch, toEpoch, responseBody, compact, preserveDeviceDensity, false); // Keep its established output representation.
}

uint16_t createTrendHistoryPairJob(const String &pairsJson, uint32_t fromEpoch, uint32_t toEpoch, String &responseBody, bool compact) { // Preserve the existing grouped History API for callers that do not request extra density.
  return createTrendHistoryPairJob(pairsJson, fromEpoch, toEpoch, responseBody, compact, false); // Keep the established total-point budget for legacy grouped requests.
}

uint16_t createTrendHistoryJob(const String &metrics, uint32_t fromEpoch, uint32_t toEpoch, const String &deviceId, String &responseBody, bool compact) { // Preserve the existing compact and object History API.
  return createTrendHistoryJob(metrics, fromEpoch, toEpoch, deviceId, responseBody, compact, false); // Leave legacy representations unchanged.
}

uint16_t createTrendHistoryJob(const String &metrics, uint32_t fromEpoch, uint32_t toEpoch,
                               const String &deviceId, String &responseBody) { // Preserve the existing object-format API for other callers.
  return createTrendHistoryJob(metrics, fromEpoch, toEpoch, deviceId, responseBody, false); // Keep legacy requests unchanged.
}

static constexpr size_t TREND_HISTORY_PROVISIONAL_MAX_BYTES = 6144; // Keep each optional snapshot below the measured internal-heap headroom while allowing bounded failure.

static bool buildTrendHistoryProvisionalPacked(const TrendHistoryJob &job, String &snapshot) { // Encode a read-only provisional view without changing the final result or reservoir order.
  if (!trendHistoryScanner.active || trendHistoryScanner.jobIndex >= trendHistoryJobs.size() || &job != &trendHistoryJobs[trendHistoryScanner.jobIndex] || !job.packed) return false; // Publish provisional data only for the active explicitly packed job.
  if (std::none_of(trendHistoryScanner.selections.begin(), trendHistoryScanner.selections.end(), [](const TrendSelection &series) { return series.matched != 0; })) return false; // Do not allocate a provisional buffer until at least one selected series has actual samples.
  snapshot = "{\"v\":1,\"devices\":["; // Start the same versioned identity envelope used by the terminal packed response.
  if (!snapshot.reserve(TREND_HISTORY_PROVISIONAL_MAX_BYTES)) return false; // Refuse the optional snapshot when its bounded allocation is unavailable.
  for (size_t index = 0; index < trendHistoryScanner.selections.size(); ++index) { if (index) snapshot += ','; snapshot += '\"'; snapshot += escapedJson(trendHistoryScanner.selections[index].device); snapshot += '\"'; } // Preserve every selected device identity in selection order.
  snapshot += "],\"metrics\":["; // Start the parallel metric identity dictionary.
  for (size_t index = 0; index < trendHistoryScanner.selections.size(); ++index) { if (index) snapshot += ','; snapshot += '\"'; snapshot += escapedJson(trendHistoryScanner.selections[index].metric); snapshot += '\"'; } // Preserve every selected metric identity.
  snapshot += "],\"rows\":["; // Start bounded provisional rows with the terminal packed field contract.
  bool first = true; // Track commas without changing any series serializer state.
  size_t emitted = 0; // Count only this provisional response's rows.
  for (size_t selectionIndex = 0; selectionIndex < trendHistoryScanner.selections.size(); ++selectionIndex) { // Visit each selected series without sorting or mutating its reservoir.
    const TrendSelection &series = trendHistoryScanner.selections[selectionIndex]; // Borrow the active selection under the existing state/storage guard.
    if (!series.matched) continue; // Do not invent a point for an unmatched series.
    if (!appendPackedTrendRecord(series.firstRow, selectionIndex, snapshot, first, emitted, TREND_HISTORY_PROVISIONAL_MAX_BYTES)) return false; // Include the first observed point with all seven recorded fields.
    const size_t take = min<size_t>(8, series.samples.size()); // Bound provisional interior rows while retaining a useful early shape.
    for (size_t sample = 0; sample < take; ++sample) { const size_t sampleIndex = (sample * series.samples.size()) / take; if (!appendPackedTrendRecord(series.samples[sampleIndex].row, selectionIndex, snapshot, first, emitted, TREND_HISTORY_PROVISIONAL_MAX_BYTES)) return false; } // Select evenly spaced reservoir positions without reordering or modifying them.
    if (series.matched > 1 && !appendPackedTrendRecord(series.lastRow, selectionIndex, snapshot, first, emitted, TREND_HISTORY_PROVISIONAL_MAX_BYTES)) return false; // Include the latest observed point when it differs from the first.
  }
  if (!emitted || snapshot.length() + 2 > TREND_HISTORY_PROVISIONAL_MAX_BYTES) return false; // Wait for real selected samples and reserve the packed closing bytes inside the bound.
  snapshot += "]}"; // Close the same packed envelope that the terminal decoder already understands.
  return true; // Return only a complete bounded snapshot.
}

uint16_t pollTrendHistoryJobProgressive(uint32_t id, String &responseBody, const String *&completedArray) { // Add an opt-in provisional poll while preserving the existing terminal result path.
  completedArray = nullptr; // Keep the terminal result pointer semantics identical to the established poll function.
  HistoryStorageGuard storageGuard; // Serialize the snapshot with the active scanner and storage lifecycle.
  if (!storageGuard.acquired()) { ++historyStorageLockFailures; trendHistoryErrorBody(responseBody, "History storage is busy; retry shortly"); return 503; } // Preserve the existing bounded busy response.
  expireTrendHistoryJobs(millis()); // Retire abandoned jobs before looking up the requested identity.
  for (size_t index = 0; index < trendHistoryJobs.size(); ++index) { // Inspect only the fixed bounded job table.
    TrendHistoryJob &job = trendHistoryJobs[index]; // Borrow the selected job under the guard.
    if (job.state == TrendHistoryJobState::FREE || job.id != id) continue; // Ignore retired or unrelated jobs.
    if (job.state == TrendHistoryJobState::COMPLETE) { completedArray = &job.result; return 200; } // Preserve the exact existing final 200 response and result bytes.
    if (job.state == TrendHistoryJobState::FAILED) { responseBody = String("{\"job_id\":") + job.id + ",\"status\":\"failed\",\"error\":\"" + escapedJson(job.error) + "\"}"; return 500; } // Preserve established terminal failure semantics.
    job.lastPollMs = millis(); // Keep active-job expiry alive for the opt-in polling client.
    const char *status = job.state == TrendHistoryJobState::SCANNING ? "scanning" : (job.state == TrendHistoryJobState::SERIALIZING ? "serializing" : "queued"); // Report the same lifecycle state as ordinary polling.
    String provisional; // Keep the optional snapshot local to this HTTP response.
    const bool available = buildTrendHistoryProvisionalPacked(job, provisional); // Never mutate job.result or the active reservoir while encoding.
    responseBody = String("{\"job_id\":") + job.id + ",\"status\":\"" + status + "\",\"complete\":false,\"revision\":" + job.scannedRows + ",\"rows_scanned\":" + job.scannedRows; // Return bounded progress metadata even when no snapshot is available yet.
    if (available && responseBody.reserve(responseBody.length() + provisional.length() + 16)) { const size_t base = responseBody.length(); responseBody += ",\"partial\":"; if (!responseBody.concat(provisional)) responseBody.remove(base); } // Publish only a complete snapshot without a third temporary copy; allocation failure keeps the normal status.
    responseBody += "}"; // Close the provisional status envelope.
    return 202; // Keep provisional polling nonterminal so the client continues until the exact final result arrives.
  }
  trendHistoryErrorBody(responseBody, "History job was not found or has expired"); return 404; // Preserve the established missing-job response.
}

uint16_t pollTrendHistoryJob(uint32_t id, String &responseBody, const String *&completedArray) {
  completedArray = nullptr;
  HistoryStorageGuard storageGuard;
  if (!storageGuard.acquired()) {
    ++historyStorageLockFailures;
    trendHistoryErrorBody(responseBody, "History storage is busy; retry shortly"); return 503;
  }
  expireTrendHistoryJobs(millis());
  for (TrendHistoryJob &job : trendHistoryJobs) {
    if (job.state == TrendHistoryJobState::FREE || job.id != id) continue;
    if (job.state == TrendHistoryJobState::COMPLETE) { completedArray = &job.result; return 200; }
    if (job.state == TrendHistoryJobState::FAILED) {
      responseBody = String("{\"job_id\":") + job.id + ",\"status\":\"failed\",\"error\":\"" + escapedJson(job.error) + "\"}";
      return 500;
    }
    job.lastPollMs = millis();
    const char *status = job.state == TrendHistoryJobState::SCANNING ? "scanning" :
        (job.state == TrendHistoryJobState::SERIALIZING ? "serializing" : "queued");
    responseBody = String("{\"job_id\":") + job.id + ",\"status\":\"" + status +
        "\",\"rows_scanned\":" + job.scannedRows + ",\"files_scanned\":" +
        ((trendHistoryScanner.active && &job == &trendHistoryJobs[trendHistoryScanner.jobIndex]) ? trendHistoryScanner.filesScanned : 0) +
        ",\"logical_cursor_bytes\":" + String(static_cast<uint32_t>(
        (trendHistoryScanner.active && &job == &trendHistoryJobs[trendHistoryScanner.jobIndex]) ? trendHistoryScanner.logicalCursor : 0)) +
        ",\"archive_cursor\":" +
        ((trendHistoryScanner.active && &job == &trendHistoryJobs[trendHistoryScanner.jobIndex]) ?
          (trendHistoryScanner.microSd ? trendHistoryScanner.nextArchiveSequence - 1 : trendHistoryScanner.fallbackPathIndex) : 0) + "}";
    return 202;
  }
  trendHistoryErrorBody(responseBody, "History job was not found or has expired"); return 404;
}

// The caller acknowledges a complete page only after its body has been decoded.
// Repeated reads of the same page return identical bytes until acknowledged.
uint16_t pollTrendExactHistoryPage(uint32_t id, uint32_t ack, String &body, uint32_t &page, bool &complete) {
  page = 0; complete = false;
  HistoryStorageGuard guard;
  if (!guard.acquired()) { trendHistoryErrorBody(body, "History storage is busy; retry shortly"); return 503; }
  expireTrendHistoryJobs(millis());
  for (TrendHistoryJob &job : trendHistoryJobs) {
    if (job.state == TrendHistoryJobState::FREE || job.id != id) continue;
    if (!job.exact) { trendHistoryErrorBody(body, "Not an exact History job"); return 400; }
    if (job.state == TrendHistoryJobState::FAILED) { trendHistoryErrorBody(body, job.error.c_str()); return 500; }
    if (ack == job.exactPage && job.exactPageReady && job.state != TrendHistoryJobState::COMPLETE) {
      job.result = ""; job.exactPageReady = false; ++job.exactPage; // Release only the acknowledged page.
    } else if (ack != job.exactPage - 1) { trendHistoryErrorBody(body, "History page acknowledgement is out of sequence"); return 409; }
    job.lastPollMs = millis();
    if (job.exactPageReady || job.state == TrendHistoryJobState::COMPLETE) {
      const size_t bytes = job.result.length();
      body = "";
      if (bytes && (!body.reserve(bytes) || !body.concat(job.result.c_str(), bytes) || body.length() != bytes)) { trendHistoryErrorBody(body, "History page memory unavailable"); return 503; }
      page = job.exactPage; complete = job.state == TrendHistoryJobState::COMPLETE; return 200;
    }
    body = String("{\"job_id\":") + job.id + ",\"status\":\"scanning\",\"rows_scanned\":" + job.scannedRows + "}";
    if((job.plotMode==1||job.plotMode==3)&&!job.previewRows&&job.state==TrendHistoryJobState::SCANNING&&job.scannedRows>job.previewRows&&trendHistoryScanner.active&&trendHistoryScanner.jobIndex==static_cast<size_t>(&job-trendHistoryJobs.data())&&(!job.previewMs||static_cast<uint32_t>(millis()-job.previewMs)>=2500U)){ // Offer measured values during longer multi-file reads.
      String partial;uint32_t records=0;job.previewMs=millis();job.previewRows=job.scannedRows; // Never repeat the same snapshot on every poll.
      if(trendHistoryScanner.plot.finish(partial,records,0,job.plotMode==3?2U:SIZE_MAX)&&records&&partial.length()<=40960U){ // A preview cannot block the final page or consume its acknowledgement.
        const String encoded=escapedJson(partial); // Encode the same fields used by the final plot reader.
        if(encoded.length()>=partial.length()&&body.reserve(body.length()+encoded.length()+20)){body.remove(body.length()-1);body+=",\"preview\":\"";body+=encoded;body+="\"}";} // Omit optional progress when memory is tight.
      } // Larger graphs continue with the same in-flight worker.
    } // The final response is still independently checksummed.
    return 202;
  }
  trendHistoryErrorBody(body, "History job was not found or has expired"); return 404;
}

uint16_t cancelTrendHistoryJob(uint32_t id) {
  HistoryStorageGuard storageGuard;
  if (!storageGuard.acquired()) { ++historyStorageLockFailures; return 503; }
  for (size_t index = 0; index < trendHistoryJobs.size(); ++index) {
    TrendHistoryJob &job = trendHistoryJobs[index];
    if (job.id != id || job.state == TrendHistoryJobState::FREE) continue;
    if (trendHistoryScanner.active && trendHistoryScanner.jobIndex == index) resetTrendHistoryScanner();
    job = TrendHistoryJob{}; // Release every field of the retired request through the same default state.
    return 200;
  }
  return 404;
}

uint16_t releaseTrendHistoryJob(uint32_t id) {
  HistoryStorageGuard storageGuard;
  if (!storageGuard.acquired()) { ++historyStorageLockFailures; return 503; }
  expireTrendHistoryJobs(millis());
  for (TrendHistoryJob &job : trendHistoryJobs) {
    if (job.id != id || job.state != TrendHistoryJobState::COMPLETE) continue;
    job = TrendHistoryJob{}; // Release every field of the retired request through the same default state.
    return 200;
  }
  return 404;
}

static uint32_t trendHistoryIndexChecksum(const TrendHistoryIndexEntry &entry) {
  uint32_t hash = 2166136261UL;
  const uint32_t values[] = {entry.startBytes, entry.endBytes, entry.minimumEpoch,
                             entry.maximumEpoch, entry.rowCount};
  for (uint32_t value : values) {
    for (uint8_t byte = 0; byte < sizeof(value); ++byte) {
      hash ^= static_cast<uint8_t>(value >> (byte * 8));
      hash *= 16777619UL;
    }
  }
  return hash;
}

static bool parseTrendHistoryIndexEntry(const String &text, TrendHistoryIndexEntry &entry) {
  unsigned long values[6] = {};
  char trailing = 0;
  const int fields = sscanf(text.c_str(), "B,%lu,%lu,%lu,%lu,%lu,%lu%c",
                            &values[0], &values[1], &values[2], &values[3],
                            &values[4], &values[5], &trailing);
  if (fields != 6) return false;
  entry.startBytes = static_cast<uint32_t>(values[0]);
  entry.endBytes = static_cast<uint32_t>(values[1]);
  entry.minimumEpoch = static_cast<uint32_t>(values[2]);
  entry.maximumEpoch = static_cast<uint32_t>(values[3]);
  entry.rowCount = static_cast<uint32_t>(values[4]);
  entry.checksum = static_cast<uint32_t>(values[5]);
  return entry.checksum == trendHistoryIndexChecksum(entry);
}

enum class TrendHistoryIndexStatus : uint8_t { MISSING, INVALID, VALID };

// An archive is immutable until the storage generation changes. This
// independent summary is written only after every block and the CSV end agree.
struct TrendArchiveRange {
  uint32_t format=0x48524732, sequence=0, dataBytes=0, indexBytes=0;
  uint32_t first=UINT32_MAX, last=0, checksum=0;
  bool excludes(uint32_t from,uint32_t to) const {
    return (from && last<from) || (to && first>to);
  }
  uint32_t hash() const {
    return configurationBackupHash(2166136261UL,reinterpret_cast<const uint8_t *>(this),offsetof(TrendArchiveRange,checksum));
  }
};
static std::vector<TrendArchiveRange> recentArchiveRanges;
static uint32_t archiveRangeGeneration=0;
static uint32_t trendArchiveSequence(const char *path) {
  if (!path || strlen(path)!=30 || strncmp(path,"/archive-",9) || strcmp(path+19,"-trends.csv")) return 0;
  for (int i=9;i<19;++i) if (path[i]<'0' || path[i]>'9') return 0;
  return strtoul(path+9,nullptr,10);
}
static void accountExcludedArchive(uint32_t bytes) {
  ++historyIndexHits; ++historyIndexFilesSkipped; historyIndexBytesSkipped+=bytes;
}
static void rememberArchiveRange(const TrendArchiveRange &range) {
  auto found=std::find_if(recentArchiveRanges.begin(),recentArchiveRanges.end(),[&](const TrendArchiveRange &r){return r.sequence==range.sequence;});
  if (found!=recentArchiveRanges.end()) { *found=range; return; }
  if (recentArchiveRanges.size()>=64) recentArchiveRanges.erase(recentArchiveRanges.begin());
  recentArchiveRanges.push_back(range);
}

// Warm only existing immutable range sidecars; missing or invalid records stay on the request-time fallback path.
static constexpr size_t TREND_IDENTITY_KEY_BYTES = 64; // Bound exact recorded identities without truncation.
static constexpr size_t TREND_IDENTITY_ACCUMULATOR_BYTES = 4096; // Match the independently compressed History frame size.

struct TrendIdentityAccumulatorEntry { // Retain one exact identity and its ordered complete-row bytes.
  TrendIdentityAccumulatorEntry *next = nullptr; // Link dynamically encountered identities without imposing an equipment count.
  char device[TREND_IDENTITY_KEY_BYTES] = {}; // Preserve the complete bounded device identity.
  char metric[TREND_IDENTITY_KEY_BYTES] = {}; // Preserve the complete bounded metric identity.
  uint8_t *bytes = nullptr; // Own the PSRAM row buffer for this exact identity.
  size_t usedBytes = 0; // Track complete newline-terminated bytes waiting for the callback.
};

class TrendIdentityBlockAccumulator { // Group complete CSV rows by exact identity without changing raw storage.
 public:
  ~TrendIdentityBlockAccumulator() { reset(); } // Release dynamic PSRAM identities when the integration owner retires the accumulator.

  bool begin(size_t budgetBytes) { // Prepare a fresh grouping session from the caller's explicit PSRAM budget.
    reset(); // Release any prior buffers before accepting a new source sequence.
    budgetBytes_ = budgetBytes; // Retain the caller-owned memory ceiling for dynamic identity entries and payloads.
    allocatedBytes_ = 0; // Start accounting at zero for this source sequence.
    failed_ = false; // Permit rows until a bounded integrity or allocation failure occurs.
    failed_ = budgetBytes_ < sizeof(TrendIdentityAccumulatorEntry) + TREND_IDENTITY_ACCUMULATOR_BYTES; // Fail closed when the caller cannot fund one complete identity buffer.
    return !failed_; // Report whether this explicit budget can support grouped preparation.
  }

  bool addLine(const char *line, size_t length, TrendIdentityAccumulatorFlush flush) { // Accept one complete row and flush only complete identity payloads.
    if (failed_ || !line || length < 2 || line[length - 1] != '\n' || !flush) { failed_ = true; return false; } // Reject incomplete rows, missing callbacks, and prior failures without partial parsing.
    char device[TREND_IDENTITY_KEY_BYTES] = {}; // Hold the exact bounded device field before selecting a group.
    char metric[TREND_IDENTITY_KEY_BYTES] = {}; // Hold the exact bounded metric field before selecting a group.
    if (!parseIdentity(line, length, device, metric)) { failed_ = true; return false; } // Refuse malformed or overlong identities rather than guessing fields.
    TrendIdentityAccumulatorEntry *entry = findOrCreate(device, metric); // Locate or allocate the exact identity bucket.
    if (!entry) { failed_ = true; return false; } // Fall back to raw CSV when the bounded identity table is exhausted.
    if (length > TREND_IDENTITY_ACCUMULATOR_BYTES - entry->usedBytes) { // Flush a full bucket before accepting the next complete row.
      if (!flushEntry(*entry, flush, false)) { failed_ = true; return false; } // Stop on callback failure without losing the current raw row.
    }
    if (length > TREND_IDENTITY_ACCUMULATOR_BYTES - entry->usedBytes) { failed_ = true; return false; } // Reject one row larger than the bounded per-identity payload.
    memcpy(entry->bytes + entry->usedBytes, line, length); // Preserve the complete source row including its newline.
    entry->usedBytes += length; // Advance only after the complete row copy succeeds.
    return true; // Confirm that this row remains in source order within its identity.
  }

  bool finish(TrendIdentityAccumulatorFlush flush) { // Flush every remaining identity payload in deterministic slot order.
    if (failed_ || !flush) return false; // Keep raw fallback authoritative after any prior bounded failure.
    for (TrendIdentityAccumulatorEntry *entry = head_; entry; entry = entry->next) { // Visit every dynamically encountered identity exactly once.
      if (!flushEntry(*entry, flush, true)) { failed_ = true; return false; } // Preserve each identity's accumulated source order through its final callback.
    }
    return true; // Report complete grouped delivery preparation.
  }

  bool finishNext(TrendIdentityAccumulatorFlush flush, bool &done) { // Flush at most one remaining identity bucket during one cooperative pass.
    done = false; // Keep completion private until the cursor reaches the end of the dynamic list.
    if (failed_ || !flush) return false; // Preserve raw fallback after any prior failure.
    if (!finishCursor_) finishCursor_ = head_; // Start final flushing at the first encountered identity.
    while (finishCursor_ && !finishCursor_->usedBytes) finishCursor_ = finishCursor_->next; // Skip buckets already emitted by a full-buffer flush.
    if (!finishCursor_) { done = true; return true; } // Report final completion without invoking an empty callback.
    TrendIdentityAccumulatorEntry *entry = finishCursor_; // Retain the one bucket selected for this pass.
    finishCursor_ = finishCursor_->next; // Advance before invoking the integration callback.
    if (!flushEntry(*entry, flush, true)) { failed_ = true; return false; } // Flush exactly one final identity payload.
    return true; // Leave later identity buckets for later cooperative passes.
  }

  bool failed() const { return failed_; } // Expose only the fail-closed state needed to select raw CSV fallback.

  void reset() { // Release all PSRAM buffers and forget identities without touching retained storage.
    TrendIdentityAccumulatorEntry *entry = head_; // Start at the first dynamically allocated identity.
    while (entry) { // Release every dynamic identity without relying on a fixed device count.
      TrendIdentityAccumulatorEntry *next = entry->next; // Preserve the next node before freeing this node.
      if (entry->bytes) heap_caps_free(entry->bytes); // Release the identity's PSRAM row buffer.
      heap_caps_free(entry); // Release the PSRAM identity node itself.
      entry = next; // Advance through the complete dynamic list.
    }
    head_ = nullptr; // Retire the list after every node is released.
    finishCursor_ = nullptr; // Retire the final-flush cursor with the dynamic list.
    budgetBytes_ = 0; // Clear the caller-supplied budget after cleanup.
    allocatedBytes_ = 0; // Clear allocation accounting after cleanup.
    failed_ = false; // Return to the empty safe state after cleanup.
  }

 public: // Share exact CSV identity parsing with the live-tail reader.
  static bool parseIdentity(const char *line, size_t length, char *device, char *metric) { // Parse exact CSV fields without allocating or accepting truncated identities.
    const char *end = line + length - 1; // Exclude the required newline from field scanning.
    const char *cursor = line;
    for (uint8_t field = 0; field < 3; ++field) { // Skip epoch, monotonic time, and time-quality fields.
      const char *separator = static_cast<const char *>(memchr(cursor, ',', end - cursor)); // Locate one required CSV separator.
      if (!separator) return false; // Reject a row without all leading fields.
      cursor = separator + 1; // Advance to the next CSV field.
    }
    const char *deviceEnd = static_cast<const char *>(memchr(cursor, ',', end - cursor)); // Locate the device/metric boundary.
    if (!deviceEnd || deviceEnd == cursor || static_cast<size_t>(deviceEnd - cursor) >= TREND_IDENTITY_KEY_BYTES) return false; // Reject empty or overlong device identities.
    memcpy(device, cursor, static_cast<size_t>(deviceEnd - cursor)); // Copy the complete device identity without truncating it.
    cursor = deviceEnd + 1; // Advance to the metric field.
    const char *metricEnd = static_cast<const char *>(memchr(cursor, ',', end - cursor)); // Locate the metric/value boundary.
    if (!metricEnd || metricEnd == cursor || static_cast<size_t>(metricEnd - cursor) >= TREND_IDENTITY_KEY_BYTES) return false; // Reject empty or overlong metric identities.
    memcpy(metric, cursor, static_cast<size_t>(metricEnd - cursor)); // Copy the complete metric identity without truncating it.
    return true; // Confirm that both exact identity fields fit the bounded representation.
  }

 private: // Keep bucket ownership private to the accumulator.
  TrendIdentityAccumulatorEntry *findOrCreate(const char *device, const char *metric) { // Find an existing identity or claim one bounded slot.
    for (TrendIdentityAccumulatorEntry *entry = head_; entry; entry = entry->next) { // Search every dynamically encountered identity.
      if (!strcmp(entry->device, device) && !strcmp(entry->metric, metric)) return entry; // Preserve one ordered buffer per exact pair.
    }
    const size_t requiredBytes = sizeof(TrendIdentityAccumulatorEntry) + TREND_IDENTITY_ACCUMULATOR_BYTES; // Account for both the identity node and its bounded row payload.
    if (requiredBytes > budgetBytes_ - allocatedBytes_) return nullptr; // Fail safely only when the caller's actual PSRAM budget is exhausted.
    TrendIdentityAccumulatorEntry *entry = static_cast<TrendIdentityAccumulatorEntry *>(heap_caps_malloc(sizeof(TrendIdentityAccumulatorEntry), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); // Allocate the exact identity node in PSRAM.
    if (!entry) return nullptr; // Preserve raw fallback when the node allocation fails.
    new (entry) TrendIdentityAccumulatorEntry(); // Initialize the dynamically allocated node before publishing it.
    entry->bytes = static_cast<uint8_t *>(heap_caps_malloc(TREND_IDENTITY_ACCUMULATOR_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); // Allocate the identity's bounded PSRAM row buffer.
    if (!entry->bytes) { entry->~TrendIdentityAccumulatorEntry(); heap_caps_free(entry); return nullptr; } // Release the node when its payload cannot be allocated.
    strlcpy(entry->device, device, sizeof(entry->device)); // Retain the complete validated device identity.
    strlcpy(entry->metric, metric, sizeof(entry->metric)); // Retain the complete validated metric identity.
    entry->next = head_; // Link the new identity after all previously encountered identities.
    head_ = entry; // Publish the fully initialized identity node.
    allocatedBytes_ += requiredBytes; // Charge the exact node and payload against the caller's budget.
    return entry; // Return the newly owned exact identity bucket.
  }

  static bool flushEntry(TrendIdentityAccumulatorEntry &entry, TrendIdentityAccumulatorFlush flush, bool final) { // Deliver one complete identity payload and reset only its byte cursor.
    if (!entry.bytes || !entry.usedBytes) return true; // Treat an empty identity as already flushed.
    if (!flush(entry.device, entry.metric, entry.bytes, entry.usedBytes, final)) return false; // Let the integration writer reject the frame without changing raw data.
    entry.usedBytes = 0; // Retain identity ownership while starting its next source-ordered frame.
    return true; // Confirm that the complete payload was accepted.
  }

  TrendIdentityAccumulatorEntry *head_ = nullptr; // Own the dynamically encountered identity list in PSRAM.
  TrendIdentityAccumulatorEntry *finishCursor_ = nullptr; // Resume one-bucket final flushing across cooperative passes.
  size_t budgetBytes_ = 0; // Retain the caller-supplied total PSRAM ceiling.
  size_t allocatedBytes_ = 0; // Track exact node and payload allocations against that ceiling.
  bool failed_ = false; // Retain fail-closed state until the caller resets the accumulator.
};

struct TrendIdentitySourceReaderState { // Retain only the captured source identity and logical row cursor between passes.
  String path; // Retain the exact CSV segment selected by the caller.
  uint32_t generation = 0; // Bind the reader to one storage generation.
  uint32_t endBytes = 0; // Bind every reopen to the captured source length.
  uint32_t logicalOffset = 0; // Resume after the last complete row, not buffered physical read-ahead.
  uint32_t sourceChecksum = 2166136261UL; // Accumulate the exact captured prefix bytes for final seal validation.
  bool active = false; // Distinguish an initialized reader cursor from an unselected source.
  bool allowAppend = false; // Permit an active append-only file to grow beyond its captured prefix end.
  bool failed = false; // Preserve fail-closed state for raw CSV fallback.
};

static bool beginTrendIdentitySourceReader(TrendIdentitySourceReaderState &state, const char *path, uint32_t generation, uint32_t endBytes, bool allowAppend) { // Capture one source identity before reading its immutable prefix or append-only snapshot.
  if (!path || !path[0] || !generation || !endBytes) { state.failed = true; return false; } // Reject incomplete source snapshots before opening a descriptor.
  state.path = path; // Retain the exact source path for every bounded reopen.
  state.generation = generation; // Bind the cursor to the caller's storage generation.
  state.endBytes = endBytes; // Bind the cursor to the caller's captured source length.
  state.logicalOffset = 0; // Start at the source beginning for the first complete row.
  state.sourceChecksum = 2166136261UL; // Start the captured-prefix digest before the header.
  state.active = true; // Publish the initialized cursor only after every identity field is captured.
  state.allowAppend = allowAppend; // Retain whether later size growth is permitted for this captured prefix.
  state.failed = false; // Permit bounded rows until a source or accumulator failure occurs.
  return true; // Confirm that the source cursor is ready for a cooperative pass.
}

static bool trendColumnHeading(uint32_t position, const char *bytes, size_t count) { // Only the first row can name the CSV columns.
  return !position && bytes && count>=6 && !memcmp(bytes,"epoch,",6); // A digit at byte zero is part of a real measurement.
}
static bool serviceTrendIdentitySourceReader(TrendIdentitySourceReaderState &state, TrendIdentityBlockAccumulator &accumulator, TrendIdentityAccumulatorFlush flush, uint16_t rowBudget = TREND_HISTORY_SLICE_ROWS) { // Read complete rows under the existing cooperative History slice bounds.
  if (!state.active || state.failed || !rowBudget || !flush) return false; // Refuse work after cancellation or an incomplete integration callback.
  HistoryStorageGuard storageGuard; // Serialize this bounded source pass with card mutation and maintenance.
  if (!storageGuard.acquired()) { state.failed = true; return false; } // Preserve raw fallback when storage ownership cannot be acquired.
  if (solsticeLogStorage.historyGeneration() != state.generation) { state.failed = true; return false; } // Reject a remount or mutation after the source snapshot.
  File source = openTrendHistoryFile(state.path.c_str()); // Reopen the captured CSV segment only for this bounded pass.
  const uint32_t sourceSize = source ? trendHistoryFileSize(source) : 0; // Capture the current source size before deciding whether this prefix remains valid.
  if (!source || sourceSize < state.endBytes || (!state.allowAppend && sourceSize != state.endBytes) || !seekTrendHistoryFile(source, state.logicalOffset)) { if (source) closeTrendHistoryFile(source); state.failed = true; return false; } // Reject replacement or truncation while allowing only the explicitly captured append-only growth.
  uint8_t *readerStorage = static_cast<uint8_t *>(heap_caps_malloc(sizeof(HistoryLineReader), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); // Keep the measured History worker stack free of reader state.
  if (!readerStorage) { closeTrendHistoryFile(source); state.failed = true; return false; } // Preserve raw fallback when PSRAM cannot provide reader placement storage.
  bool passOk = true; // Retain the bounded pass result until the reader scope releases its buffers.
  { // Limit the reader lifetime so its destructor runs before the source descriptor closes.
    HistoryLineReader *reader = new (readerStorage) HistoryLineReader(source, true, state.endBytes, TREND_HISTORY_MAX_ROW_BYTES, state.logicalOffset, nullptr, 4096); // Read in a smaller DMA window while retaining PSRAM reader state.
    uint16_t rows = 0; // Count only complete rows accepted by the accumulator during this pass.
    const uint32_t startedUs = micros(); // Bound this reader pass by the same elapsed-time slice as the existing History worker.
    while (rows < rowBudget && (rows == 0 || static_cast<uint32_t>(micros() - startedUs) < TREND_HISTORY_SLICE_US)) { // Bound parser work by both row count and elapsed time.
      if (!passOk) break; // Leave the reader scope immediately after a failed header check.
      char scratch[TREND_HISTORY_MAX_ROW_BYTES + 2] = {}; // Hold one bounded row plus its required newline and sentinel space.
      const char *view = nullptr; // Receive the reader's complete row view without copying first.
      size_t length = 0; // Receive the row length excluding its newline.
      const uint32_t rowStart = static_cast<uint32_t>(reader->logicalPosition()); // Capture the row's logical start before buffered read-ahead.
      if (!reader->nextView(view, scratch, sizeof(scratch), length)) { // Stop only at a complete EOF or a proven reader failure.
        if (reader->failed() || reader->overflowed()) passOk = false; // Reject I/O errors and oversized rows for raw fallback.
        else state.logicalOffset = static_cast<uint32_t>(reader->logicalPosition()); // Preserve the last complete logical boundary at a proven EOF.
        break; // Leave the reader scope before releasing the source descriptor.
      }
      if (length > TREND_HISTORY_MAX_ROW_BYTES || static_cast<uint32_t>(reader->logicalPosition()) - rowStart != length + 1) { passOk = false; break; } // Accept a full 512-byte row plus newline while rejecting oversized or unterminated data.
      if (view != scratch) memcpy(scratch, view, length); // Copy only when the reader did not already use the caller's scratch buffer.
      scratch[length] = '\n'; // Restore the exact newline required by identity accumulation.
      state.sourceChecksum = configurationBackupHash(state.sourceChecksum, reinterpret_cast<const uint8_t *>(scratch), length + 1); // Bind every exact accepted row byte into the source seal.
      if (!trendColumnHeading(rowStart,scratch,length) && !accumulator.addLine(scratch, length + 1, flush)) { passOk = false; break; } // Preserve raw fallback when grouping rejects any complete row.
      state.logicalOffset = static_cast<uint32_t>(reader->logicalPosition()); // Resume after this complete row rather than physical read-ahead.
      ++rows; // Count only rows successfully transferred to the accumulator.
    }
    reader->~HistoryLineReader(); // Destroy PSRAM-placed reader state before closing the source descriptor.
  } // Destroy the reader before closing the source descriptor.
  heap_caps_free(readerStorage); // Release the explicit PSRAM reader placement after its destructor completes.
  if (solsticeLogStorage.historyGeneration() != state.generation) passOk = false; // Reject a storage mutation observed before releasing the source descriptor.
  closeTrendHistoryFile(source); // Release storage ownership before the next cooperative pass.
  if (!passOk) state.failed = true; // Publish the fail-closed result only after the descriptor is released.
  return passOk; // Report failure whenever any generation, row, or accumulator boundary failed.
}

struct TrendFastHistorySeal { // Bind advisory compressed History files to one captured CSV prefix.
  uint32_t magic = 0x53484931U, version = 1U; // Identify this exact seal format.
  uint32_t sourceBytes = 0, sourceChecksum = 0; // Retain the captured CSV prefix length and checksum.
  uint32_t payloadBytes = 0, payloadChecksum = 0; // Bind the complete compressed frame stream.
  uint32_t directoryBytes = 0, directoryChecksum = 0; // Bind the checked frame directory.
  uint32_t frameCount = 0, checksum = 0; // Retain the complete frame count and seal checksum.
};

struct TrendFastHistoryReady { // Retain one index proven against its source during the current boot and storage generation.
  String path; // Preserve the exact History segment name.
  uint32_t generation = 0, sourceBytes = 0, sourceChecksum = 0; // Bind readiness to the captured raw CSV prefix.
  uint32_t payloadBytes = 0, directoryBytes = 0; // Bound later payload and directory reads.
  TrendIdentityDirectoryView view; uint32_t directoryChecksum = 0; // Retain the immutable directory validated at publication.
  uint8_t *directory = nullptr; // Keep the validated directory in PSRAM to avoid a long card read when the graph opens.
};
static std::vector<TrendFastHistoryReady> trendFastHistoryReady; // Keep only indexes validated during the present runtime.
static size_t trendFastDirectoryMemory = 0; // Bound retained acceleration metadata independently of recorded History.

static uint64_t trendFastBypassedBytes = 0; // Sum the full source extents excluded before a redundant rebuild.
static uint32_t trendFastBudgetSkips = 0; // Separate directory admission decisions from damaged recordings.
static bool trendDirectoryFits(const String &path, size_t bytes) { // Give the growing live prefix a bounded PSRAM allowance.
  if (!bytes || bytes > TREND_IDENTITY_DIRECTORY_MAX_BYTES) return false; // Enforce the existing per-file limit.
  if (path == "/trends.csv") return true; // Leave space for one current directory independent of archive growth.
  size_t used = 0; // Account for archives only.
  for (const auto &item : trendFastHistoryReady) { // Exclude the item that will be replaced.
    if (item.path != "/trends.csv" && item.path != path) used += item.directoryBytes; // Count each retained archive once.
  }
  return used + bytes <= 1024U * 1024U; // Retain up to one MiB of archived directories.
}
static void rememberTrendFastHistory(const String &path, uint32_t generation, const TrendFastHistorySeal &seal, uint8_t *directory) { // Publish a completed source-bound index and take ownership of its directory.
  auto existing = std::find_if(trendFastHistoryReady.begin(), trendFastHistoryReady.end(), [&](const TrendFastHistoryReady &entry) { return entry.path == path; }); // Find a prior readiness record without inventing device slots.
  if (existing != trendFastHistoryReady.end()) { trendFastDirectoryMemory -= existing->directoryBytes; if (existing->directory) heap_caps_free(existing->directory); trendFastHistoryReady.erase(existing); } // Retire any replaced source and its owned directory before publication.
  if (!directory || !trendDirectoryFits(path, seal.directoryBytes) || heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) < 1024U * 1024U) { // Retain the working reserve.
    ++trendFastBudgetSkips; // Count a skipped publication.
    if (directory) heap_caps_free(directory); // Release the newly built directory.
    return; // Keep the raw recordings available.
  }
  TrendFastHistoryReady ready; ready.path = path; ready.generation = generation; ready.sourceBytes = seal.sourceBytes; ready.sourceChecksum = seal.sourceChecksum; ready.payloadBytes = seal.payloadBytes; ready.directoryBytes = seal.directoryBytes; ready.directory = directory; // Retain the exact captured source and its checked in-memory directory.
  if (!parseTrendIdentityDirectory(directory, seal.directoryBytes, ready.view) || ready.view.entries != seal.frameCount) { heap_caps_free(directory); return; } // Validate the entire immutable directory once before advertising it.
  ready.directoryChecksum = seal.directoryChecksum; // Retain the checksum bound to the publication seal.
  trendFastDirectoryMemory += seal.directoryBytes; trendFastHistoryReady.push_back(std::move(ready)); // Publish the complete source only after memory ownership is established.
}

struct TrendCompressedRun { // Accumulate consecutive compressed frames from one exact measurement before writing.
  char device[TREND_IDENTITY_MAX_DEVICE_BYTES + 1] = {}, metric[TREND_IDENTITY_MAX_METRIC_BYTES + 1] = {}; // Keep the same bounded device and measurement names as the frame header.
  uint8_t *bytes = nullptr; size_t used = 0, capacity = 0; // Hold only this measurement's unpublished bytes in external RAM.
  TrendCompressedRun *next = nullptr; // Keep run metadata outside internal networking memory.
};
struct TrendFastHistoryWriter { // Own one cooperative compressed-index transaction without retaining SD handles.
  TrendIdentitySourceReaderState reader; // Retain the captured source and complete-row cursor.
  TrendIdentityBlockAccumulator accumulator; // Group recorded rows by their exact identities.
  TrendIdentityDirectory directory; // Keep the frame directory in bounded PSRAM.
  TrendCompressedRun *runs = nullptr; size_t runCapacity = 0; // Account for compressed write buffers under a shared external-memory limit.
  String payload, directoryPath, seal; // Retain the published sidecar names.
  String payloadTemp, directoryTemp, sealTemp; // Keep unfinished sidecars out of the published namespace.
  tdefl_compressor *compressor = nullptr; // Keep the ROM compressor state in PSRAM.
  uint8_t *compressed = nullptr, *frame = nullptr; // Own bounded compressed and framed output buffers.
  uint32_t payloadBytes = 0, payloadChecksum = 2166136261U; // Track every complete framed byte in order.
  bool active = false, finishing = false; // Distinguish source scanning and final bucket flushing.
  bool startPending = false, startFailed = false; uint64_t requiredFreeBytes = 0; // Hand the exact reserve check to this worker after it releases controller state.
  // Reuse existing sealed files across boots; the same preparation owner validates them instead of recompressing.
  TrendFastHistorySeal reuseSeal{};
  uint8_t *reuseDirectory = nullptr;
  uint8_t reusePhase = 0; // 1 raw prefix, 2 payload, 3 directory, 0 normal compressor.
  uint32_t reuseOffset = 0, reuseHash = 2166136261U;
};
static TrendFastHistoryWriter trendFastHistoryWriter; // Serialize preparation through the existing History owner.
static bool plotSliceScheduled=false; // Pass one idle slot from the controller lock to the storage worker.
static void prepareRecordedPlots(); // Implemented beside the plot reader.
static bool readingChargeHistory=false; // Only the History worker accesses this scheduling flag.
bool historyFastPreparationPending() { return plotSliceScheduled || trendFastHistoryWriter.active || dailyCalendar.pending() || readingChargeHistory; } // Use the active worker cadence while a bounded index transaction is underway.
static uint32_t trendFailedArchive=0; // Identify the failed source without exposing a file path.
static const char *trendFailedStage="none"; // Distinguish the last failure from an intentional memory skip.
static uint32_t trendFastStackRejects = 0, trendFastPreparationFailures = 0; // Expose why background acceleration could not be prepared.
static std::atomic<uint32_t> trendFastCapacityChecks{0}, trendFastCapacityUs{0}; // Report actual unlocked allocation checks without racing the HTTP snapshot.

static void resetTrendFastHistoryWriter(bool removeTemporary) { // Release an unfinished writer without changing retained CSV data.
  TrendFastHistoryWriter &writer = trendFastHistoryWriter; // Use the single History-owned preparation state.
  if (removeTemporary) { if (writer.payloadTemp.length()) rawTrendHistoryMetadataRemove(writer.payloadTemp.c_str()); if (writer.directoryTemp.length()) rawTrendHistoryMetadataRemove(writer.directoryTemp.c_str()); if (writer.sealTemp.length()) rawTrendHistoryMetadataRemove(writer.sealTemp.c_str()); } // Remove only this writer's unpublished derived files.
  while (writer.runs) { TrendCompressedRun *run = writer.runs; writer.runs = run->next; heap_caps_free(run->bytes); heap_caps_free(run); } // Release every unpublished run on success, media change or failure.
  writer.runCapacity = 0; // Return the entire write-buffer budget to the next segment.
  if (writer.reuseDirectory) heap_caps_free(writer.reuseDirectory);
  writer.reuseDirectory = nullptr; writer.reusePhase = 0; writer.reuseOffset = 0; writer.reuseHash = 2166136261U; writer.reuseSeal = TrendFastHistorySeal{};
  writer.accumulator.reset(); releaseTrendIdentityDirectory(writer.directory); // Release bounded identity and directory memory.
  if (writer.compressor) heap_caps_free(writer.compressor); if (writer.compressed) heap_caps_free(writer.compressed); if (writer.frame) heap_caps_free(writer.frame); // Release each explicitly PSRAM-owned encoder buffer.
  writer.compressor = nullptr; writer.compressed = nullptr; writer.frame = nullptr; // Clear every released pointer.
  writer.reader = TrendIdentitySourceReaderState{}; writer.payload = ""; writer.directoryPath = ""; writer.seal = ""; writer.payloadTemp = ""; writer.directoryTemp = ""; writer.sealTemp = ""; // Retire the previous captured source and paths.
  writer.payloadBytes = 0; writer.payloadChecksum = 2166136261U; writer.active = false; writer.finishing = false; // Reset counters and lifecycle state together.
  writer.startPending = false; writer.startFailed = false; writer.requiredFreeBytes = 0; // Retire the matching capacity request with its writer.
}

static bool trendCompressionHasSafeStack() { // Permit ROM compression only on the dedicated worker with enough observed stack.
  return historyWorkerActive() && uxTaskGetStackHighWaterMark(nullptr) >= 4096U; // Preserve the raw History path below four KiB of measured remaining worker stack.
}

static bool writeTrendCompressedRun(TrendFastHistoryWriter &writer, TrendCompressedRun &run) { // Append one contiguous SD extent containing complete frames from one series.
  if (!run.used) return true; // Empty groups own no data to publish.
  if (run.used > UINT32_MAX - writer.payloadBytes) return false; // Keep on-card directory offsets representable.
  size_t storedBytes = 0; // Pack the network frames without their temporary time metadata.
  for (size_t offset = 0; offset < run.used;) { // Walk complete tagged frames while their original offsets are intact.
    if (run.used - offset < 8U) return false; // Require both time bounds.
    const uint32_t earliest = readTrendIdentityLe32(run.bytes + offset), latest = readTrendIdentityLe32(run.bytes + offset + 4U); offset += 8U; // Consume this frame's preparation metadata.
    TrendIdentityFrameView frame; if (!parseTrendIdentityFrame(run.bytes + offset, run.used - offset, frame)) return false; // Verify the original frame before indexing it.
    if (!appendTrendIdentityDirectoryEntry(writer.directory, writer.directory.entries, writer.payloadBytes + storedBytes, frame.frameBytes, run.device, frame.deviceBytes, run.metric, frame.metricBytes, earliest, latest)) return false; // Bind the time interval and series to their final byte extent.
    memmove(run.bytes + storedBytes, run.bytes + offset, frame.frameBytes); storedBytes += frame.frameBytes; offset += frame.frameBytes; // Remove only the private indexing prefix.
  }
  File output = openTrendHistoryMetadataForWrite(writer.payloadTemp.c_str(), FILE_APPEND); // Open this contiguous extent once.
  const bool stored = output && output.size() == writer.payloadBytes && output.write(run.bytes, storedBytes) == storedBytes; if (output) output.close(); // Require one complete append.
  if (!stored) return false; // Leave an incomplete derived file unpublished.
  writer.payloadChecksum = configurationBackupHash(writer.payloadChecksum, run.bytes, storedBytes); writer.payloadBytes += static_cast<uint32_t>(storedBytes); // Bind only wire-format bytes to the seal.
  writer.runCapacity -= run.capacity; heap_caps_free(run.bytes); run.bytes = nullptr; run.capacity = run.used = 0; // Let other active measurements use this buffer budget.
  return true; // Confirm one source-ordered run is stored.
}

static bool queueTrendCompressedFrame(TrendFastHistoryWriter &writer, const char *device, const char *metric, size_t length, uint32_t earliest, uint32_t latest) { // Batch writes by exact identity without requiring a fixed device list.
  constexpr size_t runLimit = 16384U, budget = 768U * 1024U; // Bound individual storage transactions and total external RAM.
  TrendCompressedRun *run = writer.runs; // Find this measurement's unsent frames.
  while (run && (strcmp(run->device, device) || strcmp(run->metric, metric))) run = run->next; // Match both names exactly.
  if (!run) { // Register an identity already checked by the frame encoder.
    void *storage = heap_caps_malloc(sizeof(TrendCompressedRun), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); if (!storage) return false; // Keep metadata away from Wi-Fi DMA memory.
    run = new (storage) TrendCompressedRun{}; strcpy(run->device, device); strcpy(run->metric, metric); run->next = writer.runs; writer.runs = run; // Preserve the encoder's checked and terminated names.
  }
  if (length > runLimit - 8U || (run->used + 8U + length > runLimit && !writeTrendCompressedRun(writer, *run))) return false; // Write a full run before starting the next one for the same measurement.
  const size_t needed = run->used + 8U + length; // Never split a frame between runs.
  if (needed > run->capacity) { // Grow only the streams that have actually produced bytes.
    const size_t capacity = std::min(runLimit, std::max((needed + 511U) & ~size_t(511U), run->capacity * 2U)); // Round allocations to a bounded useful size.
    while (capacity - run->capacity > budget - writer.runCapacity) { // Reclaim the fullest other buffer before exceeding the external-memory budget.
      TrendCompressedRun *largest = nullptr; for (auto *item = writer.runs; item; item = item->next) if (item != run && item->used && (!largest || item->used > largest->used)) largest = item; // Prefer fewer, longer writes when memory is tight.
      if (!largest || !writeTrendCompressedRun(writer, *largest)) return false; // Preserve raw data on any failed derived write.
    }
    auto *bytes = static_cast<uint8_t *>(heap_caps_realloc(run->bytes, capacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); if (!bytes) return false; // Keep the previous allocation valid on failure.
    writer.runCapacity += capacity - run->capacity; run->bytes = bytes; run->capacity = capacity; // Publish the new capacity after allocation succeeds.
  }
  writeTrendIdentityLe32(run->bytes + run->used, earliest); writeTrendIdentityLe32(run->bytes + run->used + 4U, latest); // Keep the interval attached to this buffered frame.
  memcpy(run->bytes + run->used + 8U, writer.frame, length); run->used = needed; return true; // Preserve every frame in original order within its measurement.
}

static void trendFrameEpochRange(const uint8_t *bytes, size_t length, uint32_t &earliest, uint32_t &latest) { // Find inclusive bounds even when samples arrive out of order.
  earliest = 0; latest = 0; uint32_t low = UINT32_MAX, high = 0; // An unreadable timestamp disables pruning for the whole frame.
  for (size_t cursor = 0; cursor < length;) { // Read only the first CSV field of each complete line.
    const size_t start = cursor; uint64_t epoch = 0; // Parse the timestamp without accepting signs, truncation or overflow.
    while (cursor < length && bytes[cursor] >= '0' && bytes[cursor] <= '9') { epoch = epoch * 10U + bytes[cursor++] - '0'; if (epoch > UINT32_MAX) return; } // Bound arithmetic at the recorded epoch width.
    if (cursor == start || cursor == length || bytes[cursor] != ',' || !epoch) return; // Retain the frame for all queries if an epoch is unknown.
    const auto *end = static_cast<const uint8_t *>(memchr(bytes + cursor, '\n', length - cursor)); if (!end) return; // Require every indexed row to be complete.
    low = std::min(low, static_cast<uint32_t>(epoch)); high = std::max(high, static_cast<uint32_t>(epoch)); cursor = static_cast<size_t>(end - bytes) + 1U; // Include this epoch and advance past its row.
  }
  if (high) { earliest = low; latest = high; } // Publish only fully proved bounds.
}

static bool flushTrendFastHistoryFrame(const char *device, const char *metric, const uint8_t *bytes, size_t length, bool finalFrame) { // Compress and append one complete identity bucket to the unpublished sidecar.
  (void)finalFrame; TrendFastHistoryWriter &writer = trendFastHistoryWriter; // The callback uses only the currently serialized writer.
  if (!writer.active || !writer.compressor || !writer.compressed || !writer.frame || !bytes || !length || length > TREND_IDENTITY_MAX_RAW_BYTES) return false; // Refuse stale ownership or an invalid frame before compression.
  if (!trendCompressionHasSafeStack()) { ++trendFastStackRejects; return false; } // Keep compression off the fallback loop and record insufficient worker stack margin.
  const int flags = TDEFL_WRITE_ZLIB_HEADER | TDEFL_COMPUTE_ADLER32 | (16 & TDEFL_MAX_PROBES_MASK); // Produce a browser-compatible independent zlib stream with bounded search.
  if (tdefl_init(writer.compressor, nullptr, nullptr, flags) != TDEFL_STATUS_OKAY) return false; // Leave CSV authoritative if the ROM encoder cannot initialize.
  size_t inputBytes = length, compressedBytes = TREND_IDENTITY_MAX_COMPRESSED_BYTES; // Supply exact input and bounded compressed-output capacities.
  if (tdefl_compress(writer.compressor, bytes, &inputBytes, writer.compressed, &compressedBytes, TDEFL_FINISH) != TDEFL_STATUS_DONE || inputBytes != length) return false; // Reject incomplete or stalled compression.
  size_t frameBytes = 0; const size_t capacity = TREND_IDENTITY_FRAME_HEADER_BYTES + TREND_IDENTITY_MAX_DEVICE_BYTES + TREND_IDENTITY_MAX_METRIC_BYTES + TREND_IDENTITY_MAX_COMPRESSED_BYTES; // Bound the complete binary frame buffer.
  if (!encodeTrendIdentityFrame(device, strlen(device), metric, strlen(metric), bytes, length, writer.compressed, compressedBytes, writer.frame, capacity, frameBytes) || frameBytes > UINT32_MAX - writer.payloadBytes) return false; // Validate identities and lengths before publishing derived bytes.
  uint32_t earliest = 0, latest = 0; trendFrameEpochRange(bytes, length, earliest, latest); // Determine which time windows need this complete frame.
  return queueTrendCompressedFrame(writer, device, metric, frameBytes, earliest, latest); // Group complete encoded frames by series before writing to the card.
}

// Revalidate an existing publication in small reads. A failed check leaves raw logs authoritative.
// No source bytes are skipped on a reboot or card replacement, and no extra storage worker is created.
class TrendFastSealedReuse {
 public:
  static bool begin(TrendFastHistoryWriter &w, const char *path, uint32_t generation, uint32_t size, bool append, bool *deferred=nullptr) { // Distinguish an invalid seal from a valid index that cannot fit.
    if(deferred)*deferred=false; // Missing or invalid publications can still be rebuilt.
    File file = solsticeLogStorage.metadataOpen(w.seal.c_str(), FILE_READ, false);
    TrendFastHistorySeal seal;
    const bool read = file && file.size() == sizeof(seal) && file.read(reinterpret_cast<uint8_t *>(&seal), sizeof(seal)) == sizeof(seal);
    if (file) file.close();
    if (!read || seal.magic != TrendFastHistorySeal{}.magic || seal.version != TrendFastHistorySeal{}.version ||
        seal.checksum != configurationBackupHash(2166136261U,reinterpret_cast<const uint8_t *>(&seal),offsetof(TrendFastHistorySeal,checksum)) ||
        !seal.sourceBytes || seal.sourceBytes > size || (!append && seal.sourceBytes != size) || !seal.payloadBytes || !seal.frameCount ||
        seal.directoryBytes < TREND_IDENTITY_DIRECTORY_HEADER_BYTES || seal.directoryBytes > TREND_IDENTITY_DIRECTORY_MAX_BYTES) return false; // Reject structurally invalid metadata before testing the RAM cap.
    const bool fits=trendDirectoryFits(path,seal.directoryBytes)&&heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)>=1024U*1024U+seal.directoryBytes; // Keep the existing reserve before allocation.
    uint8_t *directory=fits?static_cast<uint8_t *>(heap_caps_malloc(seal.directoryBytes,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)):nullptr; // One bounded attempt, without touching the payload.
    if(!directory){ // A rebuild needs the same directory and more scratch space.
      ++trendFastBudgetSkips;trendFastBypassedBytes+=size; // Count the skipped source once for this generation.
      if(deferred)*deferred=true; // Tell the caller to leave this publication in place.
      return false; // The raw reader stays available.
    } // Only admitted publications can proceed to full validation.
    if (!beginTrendIdentitySourceReader(w.reader,path,generation,seal.sourceBytes,append)) { heap_caps_free(directory); return false; }
    w.reuseSeal = seal; w.reuseDirectory = directory; w.reusePhase = 1; w.reuseOffset = 0; w.reuseHash = 2166136261U; w.active = true;
    return true;
  }
  // Return -1 for invalid data, 0 for more work and 1 for a fully verified publication.
  static __attribute__((noinline)) int step(TrendFastHistoryWriter &w) { // Keep scratch off the compression and foreground call paths.
    if (!w.reusePhase || w.reusePhase > 3 || !w.reuseDirectory || !solsticeLogStorage.isMicroSd() ||
        solsticeLogStorage.historyGeneration() != w.reader.generation) return -1;
    const TrendFastHistorySeal &seal=w.reuseSeal;
    const uint32_t total=w.reusePhase==1?seal.sourceBytes:w.reusePhase==2?seal.payloadBytes:seal.directoryBytes;
    const uint32_t expected=w.reusePhase==1?seal.sourceChecksum:w.reusePhase==2?seal.payloadChecksum:seal.directoryChecksum;
    const char *path=w.reusePhase==1?w.reader.path.c_str():w.reusePhase==2?w.payload.c_str():w.directoryPath.c_str();
    File file=solsticeLogStorage.metadataOpen(path,FILE_READ,false);
    if (!file || file.size()<total || ((w.reusePhase!=1 || !w.reader.allowAppend) && file.size()!=total) || !file.seek(w.reuseOffset)) { if(file)file.close(); return -1; }
    alignas(4) uint8_t buffer[2048]; // Reuse four sectors on the internal History worker stack without probing the DMA heap.
    constexpr size_t capacity = sizeof(buffer); // Keep the time and 64 KiB slice limits independent of the read size.
    const uint32_t started=micros(), initial=w.reuseOffset; bool ok=true;
    while(w.reuseOffset<total && w.reuseOffset-initial<65536U && (w.reuseOffset==initial || static_cast<uint32_t>(micros()-started)<TREND_HISTORY_SLICE_US)){
      const size_t n=std::min(capacity,static_cast<size_t>(total-w.reuseOffset));
      if(file.read(buffer,n)!=n){ok=false;break;}
      w.reuseHash=configurationBackupHash(w.reuseHash,buffer,n);
      if(w.reusePhase==1 && w.reuseOffset+n==total && buffer[n-1]!='\n'){ok=false;break;} // Never accept a seal ending in a partial CSV row.
      if(w.reusePhase==3)memcpy(w.reuseDirectory+w.reuseOffset,buffer,n);
      w.reuseOffset+=static_cast<uint32_t>(n);
      if(w.reusePhase==1)w.reader.logicalOffset=w.reuseOffset;
    }
    file.close(); // Scratch expires with this verification slice.
    if(!ok || solsticeLogStorage.historyGeneration()!=w.reader.generation)return -1;
    if(w.reuseOffset<total)return 0;
    if(w.reuseHash!=expected)return -1;
    if(w.reusePhase<3){++w.reusePhase;w.reuseOffset=0;w.reuseHash=2166136261U;return 0;}
    TrendIdentityDirectoryView view;
    if(!parseTrendIdentityDirectory(w.reuseDirectory,seal.directoryBytes,view)||view.entries!=seal.frameCount)return -1;
    // Validate the seal once more, including the source/payload extents, before borrowing the checked directory in a new session.
    File source=solsticeLogStorage.metadataOpen(w.reader.path.c_str(),FILE_READ,false);
    const bool sourceOk=source&&source.size()>=seal.sourceBytes&&(w.reader.allowAppend||source.size()==seal.sourceBytes);if(source)source.close();
    File payload=solsticeLogStorage.metadataOpen(w.payload.c_str(),FILE_READ,false);
    const bool payloadOk=payload&&payload.size()==seal.payloadBytes;if(payload)payload.close();
    File marker=solsticeLogStorage.metadataOpen(w.seal.c_str(),FILE_READ,false);TrendFastHistorySeal finalSeal;
    const bool markerOk=marker&&marker.size()==sizeof(finalSeal)&&marker.read(reinterpret_cast<uint8_t *>(&finalSeal),sizeof(finalSeal))==sizeof(finalSeal)&&!memcmp(&seal,&finalSeal,sizeof(seal));if(marker)marker.close();
    if(!sourceOk||!payloadOk||!markerOk||solsticeLogStorage.historyGeneration()!=w.reader.generation)return -1;
    uint8_t *directory=w.reuseDirectory;w.reuseDirectory=nullptr;
    rememberTrendFastHistory(w.reader.path,w.reader.generation,seal,directory); // The existing bounded directory owner takes the validated bytes.
    return 1;
  }
};

static bool beginTrendFastHistoryWriterInternal(const char *path, uint32_t generation, uint32_t sourceBytes, bool allowAppend, bool permitReuse) { // Start one advisory index for an exact captured CSV prefix.
  if (trendFastHistoryWriter.active || !path || !generation || !sourceBytes || !solsticeLogStorage.isMicroSd()) return false; // Refuse concurrent, missing or non-card sources.
  String source(path); if (source != "/trends.csv" && !trendArchiveSequence(path)) return false; // Accept only the active History file or an established archive identity.
  if (!source.endsWith(".csv")) return false; source.remove(source.length() - 4); // Derive sidecar names only from a verified CSV path.
  TrendFastHistoryWriter &writer = trendFastHistoryWriter; resetTrendFastHistoryWriter(true); // Start from a clean in-memory owner.
  writer.payload = source + ".cblk"; writer.directoryPath = source + ".cdir"; writer.seal = source + ".cseal"; // Name the three advisory files beside their original CSV.
  // A live refresh already has a proven prefix. Only initial preparation attempts reuse from disk.
  const bool alreadyReady=std::any_of(trendFastHistoryReady.begin(),trendFastHistoryReady.end(),[&](const TrendFastHistoryReady &ready){return ready.generation==generation&&ready.path==path;});
  bool deferred=false; // A skipped index must not enter the writer path.
  if(permitReuse&&!alreadyReady&&TrendFastSealedReuse::begin(writer,path,generation,sourceBytes,allowAppend,&deferred))return true; // Verify existing content before publication.
  if(deferred)return false; // This path was already attempted and stays ineligible until the generation changes.
  if (!beginTrendIdentitySourceReader(writer.reader, path, generation, sourceBytes, allowAppend)) { resetTrendFastHistoryWriter(true); return false; } // Capture the source while its state-owned admission is still current.
  writer.requiredFreeBytes = historySliceReserve + static_cast<uint64_t>(sourceBytes) * 2U + TREND_IDENTITY_DIRECTORY_MAX_BYTES; // Freeze the same complete reserve requirement as the original checked start.
  writer.startPending = true; writer.active = true; return true; // The existing worker performs the blocking capacity query only after releasing controller state.
}

static bool beginTrendFastHistoryWriter(const char *path, uint32_t generation, uint32_t sourceBytes, bool allowAppend) {
  return beginTrendFastHistoryWriterInternal(path,generation,sourceBytes,allowAppend,true);
}
void serviceHistoryStoragePreparation() {
  if (!historyWorkerActive() || (stateMutex && xSemaphoreGetMutexHolder(stateMutex) == xTaskGetCurrentTaskHandle())) return; // Never perform an allocation-table check while controls are locked or on the fallback loop.
  if(!settingsStoragePriority()&&!cardMaintenanceBlocksWrites()&&!storageWritesPending()&&energySavePhase.load(std::memory_order_acquire)!=EnergySavePhase::Ready)dailyCalendar.prepare(); // Keep service traffic ahead of mixed-file preparation.
  HistoryStorageGuard guard(0); if (!guard.acquired()) return; // Take only storage ownership; do not reacquire state inside this scope.
  readingChargeHistory=chargeHistory.pending(); // Check HTTP request state only under the card guard.
  if (readingChargeHistory && !settingsStoragePriority() && !cardMaintenanceBlocksWrites() && !storageWritesPending() && energySavePhase.load(std::memory_order_acquire)!=EnergySavePhase::Ready && !historyJobsPending()) { // Keep user and logging work ahead of scanning.
    chargeHistory.step(); readingChargeHistory=chargeHistory.pending(); return; // One block, always outside controller state ownership.
  } // Continue normal preparation when the event job yields.
  TrendFastHistoryWriter &writer = trendFastHistoryWriter; // Inspect request fields only after serializing with cancellation, maintenance and publication.
  if(plotBudgetGeneration!=solsticeLogStorage.historyGeneration()&&flashLoggingOnline&&solsticeLogStorage.isMicroSd()&&!settingsStoragePriority()&&!cardMaintenanceBlocksWrites()&&!storageWritesPending()&&!historyJobsPending()){ // Check the budget even if all compression work is complete.
    const uint64_t total=solsticeLogStorage.totalBytes(),used=solsticeLogStorage.usedBytes();setPlotWriteBudget(total>used?total-used:0);return; // Keep capacity checks off HTTP requests.
  } // End volume admission.
  if(plotSliceScheduled&&!writer.startPending&&!settingsStoragePriority()&&!cardMaintenanceBlocksWrites()&&!storageWritesPending()&&energySavePhase.load(std::memory_order_acquire)!=EnergySavePhase::Ready&&!historyJobsPending()){prepareRecordedPlots();return;} // One independent slice after real writes and requests.
  if (!writer.active || !writer.startPending || settingsStoragePriority() || cardMaintenanceBlocksWrites() || storageWritesPending() || energySavePhase.load(std::memory_order_acquire) == EnergySavePhase::Ready || historyJobsPending()) return; // Leave actual log writes, settings and requested charts ahead of optional preparation.
  if (!flashLoggingOnline || !solsticeLogStorage.isMicroSd() || solsticeLogStorage.historyGeneration() != writer.reader.generation) { writer.startFailed = true; writer.startPending = false; return; } // Retire a changed captured volume on the next normal state-owned pass.
  const uint32_t started = micros(); const uint64_t total = solsticeLogStorage.totalBytes(), used = solsticeLogStorage.usedBytes(); // Check current free space exactly once while the same storage lease protects the subsequent start.
  trendFastCapacityUs.store(micros() - started, std::memory_order_relaxed); trendFastCapacityChecks.fetch_add(1U, std::memory_order_relaxed); // Attribute the actual query cost without holding the control mutex.
  if (settingsStoragePriority() || cardMaintenanceBlocksWrites()) return; // A save requested during the capacity query wins before any temporary index is created; retry with a fresh measurement later.
  if (!solsticeLogStorage.isMicroSd() || solsticeLogStorage.historyGeneration() != writer.reader.generation || total <= used || total - used < writer.requiredFreeBytes) { writer.startFailed = true; writer.startPending = false; return; } // Preserve the original full reserve and reject a changed or insufficient volume.
  setPlotWriteBudget(total-used); // Share the existing card capacity read with the bounded plot index.
  writer.payloadTemp = writer.payload + ".tmp"; writer.directoryTemp = writer.directoryPath + ".tmp"; writer.sealTemp = writer.seal + ".tmp"; // Keep incomplete derived files outside the published names.
  rawTrendHistoryMetadataRemove(writer.payloadTemp.c_str()); rawTrendHistoryMetadataRemove(writer.directoryTemp.c_str()); rawTrendHistoryMetadataRemove(writer.sealTemp.c_str()); // Clear only these unpublished sidecars under the same current-capacity lease.
  const size_t freePsram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); const size_t identityBudget = min(HistoryDeviceCache::capacity, freePsram / 2); // Preserve the existing external-memory budget.
  const size_t frameCapacity = TREND_IDENTITY_FRAME_HEADER_BYTES + TREND_IDENTITY_MAX_DEVICE_BYTES + TREND_IDENTITY_MAX_METRIC_BYTES + TREND_IDENTITY_MAX_COMPRESSED_BYTES; // Keep exactly the established frame buffer bound.
  writer.compressor = static_cast<tdefl_compressor *>(heap_caps_malloc(sizeof(tdefl_compressor), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); writer.compressed = static_cast<uint8_t *>(heap_caps_malloc(TREND_IDENTITY_MAX_COMPRESSED_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); writer.frame = static_cast<uint8_t *>(heap_caps_malloc(frameCapacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); // Prepare the existing encoder without consuming internal networking memory.
  bool ready = writer.compressor && writer.compressed && writer.frame && beginTrendIdentityDirectory(writer.directory, TREND_IDENTITY_DIRECTORY_MAX_BYTES) && writer.accumulator.begin(identityBudget); // Keep partial allocations owned until the next state-owned cleanup.
  if (ready) { File output = openTrendHistoryMetadataForWrite(writer.payloadTemp.c_str(), FILE_WRITE); ready = bool(output); if (output) output.close(); } // Create the first unpublished file before releasing the checked storage lease.
  writer.startFailed = !ready; writer.startPending = false; // The next normal History pass either starts scanning or releases the failed preparation without racing health-visible fields.
}

static bool serviceTrendFastHistoryWriter() { // Advance source reading or one final identity bucket without keeping file handles between passes.
  TrendFastHistoryWriter &writer = trendFastHistoryWriter; if (!writer.active) return false; // Stop immediately when no writer owns the captured source.
  HistoryStorageGuard guard; if (!guard.acquired()) return true; // Retry a busy storage owner without changing the captured transaction.
  if (solsticeLogStorage.historyGeneration() != writer.reader.generation) { resetTrendFastHistoryWriter(true); return false; } // Abandon derived work after rotation, restore or card change.
  if (writer.startPending) return true; // The worker must release state before completing the allocation-table check.
  if (writer.startFailed) { trendFailedStage="setup";trendFailedArchive=trendArchiveSequence(writer.reader.path.c_str());++trendFastPreparationFailures; resetTrendFastHistoryWriter(true); return false; } // Publish failure and release all partial resources under the original state boundary.
  if(writer.reusePhase){
    const int result=TrendFastSealedReuse::step(writer);
    if(!result)return true;
    if(result>0){resetTrendFastHistoryWriter(false);return false;}
    String path=writer.reader.path;const uint32_t generation=writer.reader.generation;const bool append=writer.reader.allowAppend;
    resetTrendFastHistoryWriter(false); // Never delete published sidecars or source data because validation failed.
    if(generation!=solsticeLogStorage.historyGeneration()||settingsStoragePriority()||cardMaintenanceBlocksWrites())return false;
    File source=openTrendHistoryFile(path.c_str());const uint32_t size=source?trendHistoryFileSize(source):0;if(source)closeTrendHistoryFile(source);
    if(size)return beginTrendFastHistoryWriterInternal(path.c_str(),generation,size,append,false); // One normal rebuild, never an endless validation retry.
    return false;
  }
  if (!writer.finishing) { if (!serviceTrendIdentitySourceReader(writer.reader, writer.accumulator, &flushTrendFastHistoryFrame)) { trendFailedStage="scan";trendFailedArchive=trendArchiveSequence(writer.reader.path.c_str());++trendFastPreparationFailures; resetTrendFastHistoryWriter(true); return false; } if (writer.reader.logicalOffset < writer.reader.endBytes) return true; writer.finishing = true; } // Consume the captured prefix before publishing any index.
  bool done = false; if (!writer.accumulator.finishNext(&flushTrendFastHistoryFrame, done)) { trendFailedStage="finish";trendFailedArchive=trendArchiveSequence(writer.reader.path.c_str());++trendFastPreparationFailures; resetTrendFastHistoryWriter(true); return false; } if (!done) return true; // Flush at most one remaining identity bucket per cooperative pass.
  for (auto *run = writer.runs; run; run = run->next) if (run->used) { if (!writeTrendCompressedRun(writer, *run)) { trendFailedStage="write";trendFailedArchive=trendArchiveSequence(writer.reader.path.c_str());++trendFastPreparationFailures; resetTrendFastHistoryWriter(true); return false; } return true; } // Drain one remaining series per worker slice before sealing its directory.
  const size_t directoryCapacity = TREND_IDENTITY_DIRECTORY_HEADER_BYTES + writer.directory.used; uint8_t *directoryBytes = static_cast<uint8_t *>(heap_caps_malloc(directoryCapacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); size_t directoryLength = 0; // Allocate only the completed directory size in PSRAM.
  if (!directoryBytes || !serializeTrendIdentityDirectory(writer.directory, directoryBytes, directoryCapacity, directoryLength)) { if (directoryBytes) heap_caps_free(directoryBytes); resetTrendFastHistoryWriter(true); return false; } // Refuse to publish an incomplete or unallocatable directory.
  File directoryFile = openTrendHistoryMetadataForWrite(writer.directoryTemp.c_str(), FILE_WRITE); const bool directoryWritten = directoryFile && directoryFile.write(directoryBytes, directoryLength) == directoryLength; if (directoryFile) directoryFile.close(); // Write the entire checked directory to its temporary file.
  TrendFastHistorySeal seal; seal.sourceBytes = writer.reader.endBytes; seal.sourceChecksum = writer.reader.sourceChecksum; seal.payloadBytes = writer.payloadBytes; seal.payloadChecksum = writer.payloadChecksum; seal.directoryBytes = static_cast<uint32_t>(directoryLength); seal.directoryChecksum = configurationBackupHash(2166136261U, directoryBytes, directoryLength); seal.frameCount = writer.directory.entries; seal.checksum = configurationBackupHash(2166136261U, reinterpret_cast<const uint8_t *>(&seal), offsetof(TrendFastHistorySeal, checksum)); // Bind every complete derived component to the captured source.
  if (!directoryWritten) { heap_caps_free(directoryBytes); resetTrendFastHistoryWriter(true); return false; } // Keep raw CSV authoritative after an incomplete directory write.
  File sealFile = openTrendHistoryMetadataForWrite(writer.sealTemp.c_str(), FILE_WRITE); const bool sealWritten = sealFile && sealFile.write(reinterpret_cast<const uint8_t *>(&seal), sizeof(seal)) == sizeof(seal); if (sealFile) sealFile.close(); // Write the completion marker separately from both temporary data files.
  if (!sealWritten) { heap_caps_free(directoryBytes); resetTrendFastHistoryWriter(true); return false; } // Refuse publication without a complete seal.
  rawTrendHistoryMetadataRemove(writer.seal.c_str()); rawTrendHistoryMetadataRemove(writer.payload.c_str()); rawTrendHistoryMetadataRemove(writer.directoryPath.c_str()); // Invalidate older derived files before promoting the new set; raw CSV is untouched.
  const bool published = rawTrendHistoryMetadataRename(writer.payloadTemp.c_str(), writer.payload.c_str()) && rawTrendHistoryMetadataRename(writer.directoryTemp.c_str(), writer.directoryPath.c_str()) && rawTrendHistoryMetadataRename(writer.sealTemp.c_str(), writer.seal.c_str()); // Publish the checked payload and directory before the seal.
  if (!published) { heap_caps_free(directoryBytes); rawTrendHistoryMetadataRemove(writer.seal.c_str()); rawTrendHistoryMetadataRemove(writer.payload.c_str()); rawTrendHistoryMetadataRemove(writer.directoryPath.c_str()); resetTrendFastHistoryWriter(true); return false; } // Hide partial publication and leave the original CSV as the fallback.
  rememberTrendFastHistory(writer.reader.path, writer.reader.generation, seal, directoryBytes); // Transfer the checked directory only after the entire sealed index is in place.
  resetTrendFastHistoryWriter(false); return false; // Retire the completed writer without deleting its published files.
}

struct TrendFastHistoryPreparation { // Track attempted files for one mounted storage generation.
  uint32_t generation = 0; // Discard attempts when History storage changes.
  uint32_t lastTailCheckMs = 0; // Limit active-file size checks once archive preparation is complete.
  std::vector<String> attempted; // Avoid repeatedly allocating for an unreadable or unsupported segment.
};
static TrendFastHistoryPreparation trendFastHistoryPreparation; // Keep preparation independent from the live History queue.
static bool trendFastSessionsBusy(uint32_t now); // Check session ownership before replacing a published active index.

static void serviceTrendFastHistoryPreparation() { // Prepare one captured segment only while no History request owns the worker.
  if (!historyWorkerActive()) return; // Keep ROM compression off the smaller fallback control-loop stack if the dedicated worker could not start.
  const uint32_t generation = solsticeLogStorage.historyGeneration(); // Capture the storage identity under the caller's storage lease.
  if (!solsticeLogStorage.isMicroSd() || !flashLoggingOnline || !generation || retainedTrendGeneration != generation) { if (trendFastHistoryWriter.active) resetTrendFastHistoryWriter(true); return; } // Stop advisory work when its card or checked archive list is unavailable.
  if (trendFastHistoryPreparation.generation != generation) { if (trendFastHistoryWriter.active) resetTrendFastHistoryWriter(true); trendFastHistoryPreparation.attempted.clear(); for (TrendFastHistoryReady &ready : trendFastHistoryReady) if (ready.directory) heap_caps_free(ready.directory); trendFastHistoryReady.clear(); trendFastDirectoryMemory = 0; trendFastHistoryPreparation.generation = generation; trendFastHistoryPreparation.lastTailCheckMs = millis(); } // Retire previous-generation cursors and owned directories together.
  if (trendFastHistoryWriter.active) { if (!trendFastSessionsBusy(millis())) serviceTrendFastHistoryWriter(); return; } // Let captured sessions finish before changing any published sidecar.
  String candidate; // Hold the next exact source path without keeping an SD descriptor open.
  auto eligible = [&](const String &path) { // Skip a path already prepared or attempted during this generation.
    for (const String &attempt : trendFastHistoryPreparation.attempted) if (attempt == path) return false; // Avoid a repeated failure loop on an unsupported file.
    for (const TrendFastHistoryReady &ready : trendFastHistoryReady) if (ready.generation == generation && ready.path == path) return false; // Keep a published captured prefix until storage changes.
    return true; // Permit one preparation attempt for this source.
  };
  if (eligible(String("/trends.csv"))) candidate = "/trends.csv"; // Prepare the active file before retained segments.
  else for (size_t index = retainedTrendPaths.size(); index > 0; --index) { const String &path = retainedTrendPaths[index - 1]; if (trendArchiveSequence(path.c_str()) && eligible(path)) { candidate = path; break; } } // Prepare recent archives before older ones.
  const uint32_t now = millis(); // Recheck the live suffix between preparation jobs, including while older archives remain.
  if (static_cast<uint32_t>(now - trendFastHistoryPreparation.lastTailCheckMs) >= 30000U && !trendFastSessionsBusy(now)) { // Let open clients finish before refreshing any prefix.
    trendFastHistoryPreparation.lastTailCheckMs = now; // Bound idle card metadata traffic.
    auto active = std::find_if(trendFastHistoryReady.begin(), trendFastHistoryReady.end(), [&](const TrendFastHistoryReady &ready) { return ready.generation == generation && ready.path == "/trends.csv"; }); // Locate the last verified active prefix.
    if (active != trendFastHistoryReady.end()) { // Only refresh when a usable previous prefix exists.
      File source = openTrendHistoryFile("/trends.csv"); const uint32_t length = source ? trendHistoryFileSize(source) : 0; if (source) closeTrendHistoryFile(source); // Capture append-only growth under the storage lease.
      if (length >= active->sourceBytes && length - active->sourceBytes >= std::max(uint32_t(256U*1024U),std::min(uint32_t(1024U*1024U),active->sourceBytes/8U)) && beginTrendFastHistoryWriter("/trends.csv", generation, length, true)) return; // Bound the live suffix before moving on to older archives.
    }
  }
  if (!candidate.length()) return; // No other source is waiting for preparation.
  trendFastHistoryPreparation.attempted.push_back(candidate); // Record the attempt before opening the source so failures do not spin.
  File source = openTrendHistoryFile(candidate.c_str()); // Capture one source length under the current storage lease.
  if (!source) return; // Leave unreadable or absent files to the existing History path.
  const uint32_t sourceBytes = trendHistoryFileSize(source); closeTrendHistoryFile(source); // Release the descriptor immediately after the snapshot.
  if (sourceBytes) beginTrendFastHistoryWriter(candidate.c_str(), generation, sourceBytes, candidate == "/trends.csv"); // Bind the active prefix to append-only growth and archives to their full size.
}

struct TrendFastHistoryTail { // Retain the append-only portion of one exact active-file snapshot.
  uint32_t generation = 0, cursor = 0, end = 0; // Bind every chunk to one storage generation and captured byte range.
  bool active = false, streamed = false; // Track whether a previous response may have ended inside a row and distinguish an initialized snapshot from an absent tail.
};

static bool beginTrendFastHistoryTail(const TrendFastHistoryReady &ready, TrendFastHistoryTail &tail) { // Capture all active rows after the source-bound compressed prefix.
  tail = TrendFastHistoryTail{}; // Clear any earlier snapshot before accepting a new one.
  if (ready.path != "/trends.csv" || !ready.generation || ready.generation != solsticeLogStorage.historyGeneration()) return false; // Require the active source and its current storage generation.
  File source = openTrendHistoryFile(ready.path.c_str()); if (!source) return false; // Open the active CSV only while the caller holds the storage lease.
  const uint32_t end = trendHistoryFileSize(source); bool valid = end >= ready.sourceBytes; // Never reinterpret a truncated source as append-only growth.
  if (valid && end > ready.sourceBytes) { valid = seekTrendHistoryFile(source, end - 1U) && source.read() == '\n'; } // A published tail must end on a complete recorded row.
  closeTrendHistoryFile(source); // Release the descriptor before exposing the snapshot.
  if (!valid || solsticeLogStorage.historyGeneration() != ready.generation) return false; // Decline incomplete or changed data and retain the installed fallback.
  tail.generation = ready.generation; tail.cursor = ready.sourceBytes; tail.end = end; tail.active = true; // Capture the exact prefix-to-end interval without holding storage.
  return true; // Permit bounded reads from this exact active snapshot.
}

static bool readTrendFastHistoryTail(TrendFastHistoryTail &tail, uint8_t *output, size_t capacity, size_t &written, bool &complete) { // Copy a bounded portion of the captured active tail for browser processing.
  written = 0; complete = false; // Publish no bytes or completion until the entire requested read succeeds.
  if (!tail.active || !output || !capacity || capacity > TREND_IDENTITY_MAX_BATCH_BYTES || tail.cursor > tail.end || solsticeLogStorage.historyGeneration() != tail.generation) return false; // Reject stale, malformed or oversized transfer state.
  if (tail.cursor == tail.end) { complete = true; return true; } // Preserve a valid empty tail without opening the active file.
  File source = openTrendHistoryFile("/trends.csv"); if (!source) return false; // Reopen the captured active source for this bounded read only.
  const uint32_t sourceBytes = trendHistoryFileSize(source); const size_t wanted = min(capacity, static_cast<size_t>(tail.end - tail.cursor)); // Never read bytes appended after the request snapshot.
  const bool valid = sourceBytes >= tail.end && seekTrendHistoryFile(source, tail.cursor) && source.read(output, wanted) == wanted; // Require an intact captured prefix and a complete bounded read.
  closeTrendHistoryFile(source); // Release the storage descriptor before any network transfer.
  if (!valid || solsticeLogStorage.historyGeneration() != tail.generation) return false; // Discard short reads or a changed storage generation.
  tail.cursor += static_cast<uint32_t>(wanted); written = wanted; complete = tail.cursor == tail.end; // Advance only after the exact captured bytes were read.
  return true; // Return a complete chunk without altering the recorded CSV.
}

static bool loadTrendFastHistoryDirectory(const TrendFastHistoryReady &ready, uint8_t *&bytes, TrendIdentityDirectoryView &view) { // Open a current-boot source-bound directory for a future binary History session.
  bytes = nullptr; view = TrendIdentityDirectoryView{}; // Publish no directory until all source and metadata checks pass.
  if (!solsticeLogStorage.isMicroSd() || !ready.generation || ready.generation != solsticeLogStorage.historyGeneration() || !ready.path.endsWith(".csv") || ready.directoryBytes < TREND_IDENTITY_DIRECTORY_HEADER_BYTES || ready.directoryBytes > TREND_IDENTITY_DIRECTORY_MAX_BYTES) return false; // Decline absent, stale or oversized derived state.
  String stem = ready.path; stem.remove(stem.length() - 4); // Derive only sibling metadata for the captured source identity.
  File source = openTrendHistoryFile(ready.path.c_str()); if (!source) return false; // Verify the canonical CSV remains present.
  const uint32_t sourceBytes = trendHistoryFileSize(source); const auto archiveTime=ready.path=="/trends.csv"?0:source.getLastWrite();closeTrendHistoryFile(source); // Compare closed logs against their publication date even when their length is unchanged.
  if (sourceBytes < ready.sourceBytes || (ready.path != "/trends.csv" && sourceBytes != ready.sourceBytes)) return false; // Permit only active append-only growth beyond the proven prefix.
  File sealFile = solsticeLogStorage.metadataOpen((stem + ".cseal").c_str(), FILE_READ, false); TrendFastHistorySeal seal; // Open the final publication marker without mutating storage.
  const bool sealRead = sealFile && (!archiveTime || archiveTime<=sealFile.getLastWrite()) && sealFile.size() == sizeof(seal) && sealFile.read(reinterpret_cast<uint8_t *>(&seal), sizeof(seal)) == sizeof(seal); if (sealFile) sealFile.close(); // Require one complete seal and release its descriptor.
  if (!sealRead || seal.magic != TrendFastHistorySeal().magic || seal.version != TrendFastHistorySeal().version || seal.sourceBytes != ready.sourceBytes || seal.sourceChecksum != ready.sourceChecksum || seal.payloadBytes != ready.payloadBytes || seal.directoryBytes != ready.directoryBytes || seal.checksum != configurationBackupHash(2166136261U, reinterpret_cast<const uint8_t *>(&seal), offsetof(TrendFastHistorySeal, checksum))) return false; // Bind the final seal to this boot's validated source prefix and derived sizes.
  File payload = solsticeLogStorage.metadataOpen((stem + ".cblk").c_str(), FILE_READ, false); const bool payloadValid = payload && payload.size() == seal.payloadBytes; if (payload) payload.close(); // Require the complete sealed frame file before exposing its directory.
  if (!payloadValid) return false; // Keep a missing or truncated payload on the original History path.
  uint8_t *candidate = ready.directory; if (!candidate) return false; // Borrow the current-boot directory prepared during idle work.
  if (ready.directoryChecksum != seal.directoryChecksum || ready.view.entries != seal.frameCount || solsticeLogStorage.historyGeneration() != ready.generation) return false; // Confirm the seal still describes the same immutable directory.
  bytes = candidate; view = ready.view; return true; // Borrow the already validated directory under the storage lease.
}

static constexpr size_t TREND_FAST_MAX_FRAMES = 4096; // Bound one browser session's selected-frame references in external memory.
struct TrendFastFrameReference { uint32_t offset = 0, length = 0; uint16_t segment = 0; }; // Describe one selected frame without retaining its contents.
struct TrendFastSession { // Own one captured ordered set of indexed History frames and its active tail.
  uint32_t firstFrame=UINT32_MAX,lastFrame=0; // Track coverage of the selected frames without another directory walk.
  uint32_t id = 0, generation = 0, lastUse = 0, fromEpoch = 0, toEpoch = 0; // Bind the selected range and the opaque session to one storage generation and inactivity deadline.
  TrendFastFrameReference *frames = nullptr; size_t count = 0, cursor = 0; // Own bounded PSRAM frame references and the next unsent frame.
  std::vector<String> segments; std::vector<TrendSelection> pairs; // Retain exact source identities and requested pairs for validation.
  TrendFastHistoryTail tail; // Retain the append-only suffix captured at session creation.
};
static std::array<TrendFastSession, TREND_HISTORY_JOB_CAPACITY> trendFastSessions; // Match the existing simultaneous History request limit.

static void clearTrendFastSession(TrendFastSession &session) { // Release one abandoned, completed or failed browser session.
  if (session.frames) heap_caps_free(session.frames); session.frames = nullptr; // Return only this session's PSRAM reference array.
  session.segments.clear(); session.pairs.clear(); session.tail = TrendFastHistoryTail{}; // Retire selected identities and the captured tail.
  session.firstFrame=UINT32_MAX;session.lastFrame=0; // A new plan cannot inherit another segment’s time bounds.
  session.id = 0; session.generation = 0; session.lastUse = 0; session.count = 0; session.cursor = 0; // Clear ownership and all cursors together.
}

static bool trendFastSessionsBusy(uint32_t now) { // Keep published source files stable while browsers own captured frame offsets.
  bool busy = false; for (TrendFastSession &session : trendFastSessions) { if (session.id && static_cast<uint32_t>(now - session.lastUse) > TREND_HISTORY_ABANDON_MS) clearTrendFastSession(session); if (session.id) busy = true; } // Reclaim expired owners and report any remaining session.
  return busy; // Allow index replacement only after all owners have released or expired.
}

static bool appendTrendFastSessionSegment(TrendFastSession &session, const TrendFastHistoryReady &ready) { // Validate one segment and select its exact requested frames in source order.
  if (session.segments.size() >= 256) return false; // Refuse an unbounded archive list instead of truncating it.
  uint8_t *directoryBytes = nullptr; TrendIdentityDirectoryView directory; // Keep the checked directory privately owned for this pass.
  if (!loadTrendFastHistoryDirectory(ready, directoryBytes, directory)) return false; // Retain the original History path for unavailable or unverified indexes.
  String stem = ready.path; stem.remove(stem.length() - 4); const uint16_t segment = static_cast<uint16_t>(session.segments.size()); session.segments.push_back(stem + ".cblk"); // Bind all selected references to this verified payload path.
  bool valid = true; size_t cursor = 0; // Walk every validated directory entry once in its published order.
  while (cursor < directory.payloadBytes) { // Continue only over complete directory records.
    const uint8_t *record = directory.payload + cursor; const uint32_t offset = readTrendIdentityLe32(record + 4U), length = readTrendIdentityLe32(record + 8U); const uint16_t deviceBytes = readTrendIdentityLe16(record + 12U), metricBytes = readTrendIdentityLe16(record + 14U); // Read the validated frame extent and identity lengths.
    const size_t recordBytes = 24U + deviceBytes + metricBytes; if (offset > ready.payloadBytes || length > ready.payloadBytes - offset || recordBytes > directory.payloadBytes - cursor) { valid = false; break; } // Reject any frame outside its sealed payload.
    const uint32_t low = readTrendIdentityLe32(record + 16U), high = readTrendIdentityLe32(record + 20U); // Inspect the sealed inclusive frame range before touching payload storage.
    if(low&&high>=low){session.firstFrame=min(session.firstFrame,low);session.lastFrame=max(session.lastFrame,high);}else session.firstFrame=0; // Track whole-file bounds before filtering the window.
    if (low && high >= low && ((session.fromEpoch && high < session.fromEpoch) || (session.toEpoch && low > session.toEpoch))) { cursor += recordBytes; continue; } // Skip only frames wholly outside the requested window.
    bool selected = false; for (const TrendSelection &pair : session.pairs) if (pair.device.length() == deviceBytes && pair.metric.length() == metricBytes && !memcmp(record + 24U, pair.device.c_str(), deviceBytes) && !memcmp(record + 24U + deviceBytes, pair.metric.c_str(), metricBytes)) { selected = true; break; } // Match complete exact device and measurement identities.
    if (selected) { if (session.count >= TREND_FAST_MAX_FRAMES) { valid = false; break; } TrendFastFrameReference &frame = session.frames[session.count++]; frame.offset = offset; frame.length = length; frame.segment = segment; } // Retain every selected frame without dropping data or allocating internal row buffers.
    cursor += recordBytes; // Advance to the next fully checked directory record.
  }
  return valid; // Keep the borrowed directory owned by the current storage generation.
}

// A closed archive never receives new samples. Its final seal identifies the derived chart data.
static bool selectClosedTrendFrames(TrendFastSession &plan,const String &path){ // Use one temporary directory when a sealed archive has not been warmed in this boot.
  if(!trendArchiveSequence(path.c_str())||plan.generation!=solsticeLogStorage.historyGeneration())return false; // The growing log always requires its verified prefix.
  String stem=path;stem.remove(stem.length()-4); // Access only the matching immutable archive.
  File marker=solsticeLogStorage.metadataOpen((stem+".cseal").c_str(),FILE_READ,false);TrendFastHistorySeal seal; // Open the last-published commit marker.
  if(!marker)return false; // Unprepared files stay on the original reader.
  const auto published=marker.getLastWrite(); // Reject a recording changed after its chart publication.
  const bool read=marker.size()==sizeof(seal)&&marker.read(reinterpret_cast<uint8_t *>(&seal),sizeof(seal))==sizeof(seal);marker.close(); // Read the complete fixed seal before trusting any sizes.
  if(!read||!published||seal.magic!=TrendFastHistorySeal{}.magic||seal.version!=TrendFastHistorySeal{}.version||!seal.sourceBytes||!seal.payloadBytes||!seal.frameCount)return false; // Keep unsupported formats out of the plan.
  if(seal.checksum!=configurationBackupHash(2166136261U,reinterpret_cast<const uint8_t *>(&seal),offsetof(TrendFastHistorySeal,checksum)))return false; // Bind the source checksum, directory and payload.
  if(seal.directoryBytes<TREND_IDENTITY_DIRECTORY_HEADER_BYTES||seal.directoryBytes>TREND_IDENTITY_DIRECTORY_MAX_BYTES)return false; // Bound the temporary allocation.
  File source=openTrendHistoryFile(path.c_str());if(!source)return false; // Leave the original log authoritative when a seal is stale.
  const auto modified=source.getLastWrite();const bool current=modified&&modified<=published&&source.size()==seal.sourceBytes;closeTrendHistoryFile(source); // Never read derived data after a newer rewrite.
  if(!current||heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)<1024U*1024U+seal.directoryBytes)return false; // Respect the existing external-memory reserve.
  std::unique_ptr<uint8_t,decltype(&free)> bytes(static_cast<uint8_t *>(ps_malloc(seal.directoryBytes)),&free);if(!bytes)return false; // The directory lives for one selection only.
  File dir=solsticeLogStorage.metadataOpen((stem+".cdir").c_str(),FILE_READ,false); // Only accept the exact sealed directory.
  const bool valid=dir&&dir.size()==seal.directoryBytes&&dir.read(bytes.get(),seal.directoryBytes)==seal.directoryBytes;if(dir)dir.close(); // Release the file before validating its in-memory representation.
  if(!valid||configurationBackupHash(2166136261U,bytes.get(),seal.directoryBytes)!=seal.directoryChecksum)return false; // Detect a partial or altered directory.
  TrendFastHistoryReady item;item.path=path;item.generation=plan.generation;item.sourceBytes=seal.sourceBytes;item.sourceChecksum=seal.sourceChecksum; // Bind the borrowed directory to this mounted card and source.
  item.directory=bytes.get();item.directoryBytes=seal.directoryBytes;item.directoryChecksum=seal.directoryChecksum;item.payloadBytes=seal.payloadBytes; // Payload frames are independently verified before use.
  if(!parseTrendIdentityDirectory(item.directory,item.directoryBytes,item.view)||item.view.entries!=seal.frameCount)return false; // Require the complete identity and time map.
  return appendTrendFastSessionSegment(plan,item); // Recheck the marker and payload extent, then retain only matching offsets.
} // The reader retains no temporary directory bytes.

static uint16_t openTrendFastSession(const String &pairsJson, uint32_t fromEpoch, uint32_t toEpoch, uint32_t &sessionId) { // Capture all required compressed segments and the current raw tail.
  sessionId = 0; HistoryStorageGuard guard; if (!guard.acquired() || cardMaintenanceBlocksWrites()) return 503; // Serialize the snapshot with storage maintenance and index preparation.
  const uint32_t now = millis(), generation = solsticeLogStorage.historyGeneration(); // Capture one generation and expiration clock.
  for (TrendFastSession &old : trendFastSessions) if (old.id && static_cast<uint32_t>(now - old.lastUse) > TREND_HISTORY_ABANDON_MS) clearTrendFastSession(old); // Reclaim abandoned sessions without altering History data.
  if (!solsticeLogStorage.isMicroSd() || !generation || retainedTrendGeneration != generation || retainedTrendPaths.size() > 256 || (fromEpoch && toEpoch && fromEpoch > toEpoch)) return 409; // Fall back while the active prefix is being replaced or a checked archive snapshot is unavailable.
  TrendFastSession *slot = nullptr; for (TrendFastSession &candidate : trendFastSessions) if (!candidate.id) { slot = &candidate; break; } if (!slot) return 503; // Match the established bounded History concurrency.
  String error; if (!parseTrendHistoryPairs(pairsJson, slot->pairs, error, TREND_FULL_RESOLUTION_MAX_METRICS)) { clearTrendFastSession(*slot); return 400; } // Preserve exact validated pair semantics.
  slot->frames = static_cast<TrendFastFrameReference *>(heap_caps_malloc(sizeof(TrendFastFrameReference) * TREND_FAST_MAX_FRAMES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); if (!slot->frames) { clearTrendFastSession(*slot); return 503; } // Put frame references in external memory and fail without affecting raw History.
  slot->generation = generation; slot->fromEpoch = fromEpoch; slot->toEpoch = toEpoch; // Bind every selected source to this mounted storage generation.
  for (const String &path : retainedTrendPaths) { // Visit retained segments in the scanner's original chronological order.
    const uint32_t sequence = trendArchiveSequence(path.c_str()); if (!sequence) { clearTrendFastSession(*slot); return 409; } // Refuse unexpected names instead of silently omitting recorded data.
    bool excluded = false; if (archiveRangeGeneration == generation) for (const TrendArchiveRange &range : recentArchiveRanges) if (range.sequence == sequence && range.excludes(fromEpoch, toEpoch)) { excluded = true; break; } // Skip only ranges already validated against this storage generation.
    if (excluded) continue; // Do not request a compressed index for an archive proven outside the selection.
    auto ready = std::find_if(trendFastHistoryReady.begin(), trendFastHistoryReady.end(), [&](const TrendFastHistoryReady &item) { return item.generation == generation && item.path == path; }); // Locate this boot's exact source-bound index.
    if (!(ready == trendFastHistoryReady.end() ? selectClosedTrendFrames(*slot,path) : appendTrendFastSessionSegment(*slot,*ready))) { clearTrendFastSession(*slot); return 409; } // Use the existing scan if any relevant segment lacks complete coverage.
  }
  auto active = std::find_if(trendFastHistoryReady.begin(), trendFastHistoryReady.end(), [&](const TrendFastHistoryReady &item) { return item.generation == generation && item.path == "/trends.csv"; }); // Locate the proven prefix of the active file.
  if (active == trendFastHistoryReady.end() || !appendTrendFastSessionSegment(*slot, *active) || !beginTrendFastHistoryTail(*active, slot->tail) || solsticeLogStorage.historyGeneration() != generation) { clearTrendFastSession(*slot); return 409; } // Require the complete active prefix and its captured tail before accepting a session.
  do { slot->id = esp_random(); } while (!slot->id || std::any_of(trendFastSessions.begin(), trendFastSessions.end(), [&](const TrendFastSession &other) { return &other != slot && other.id == slot->id; })); // Give this session a nonzero unique opaque identifier.
  slot->lastUse = now; sessionId = slot->id; return 200; // Publish the session only after all required sources passed validation.
}

static size_t selectTrendTailRows(uint8_t *bytes, size_t length, const std::vector<TrendSelection> &pairs) { // Keep only complete rows belonging to the requested traces.
  size_t stored = 0; // Compact selected bytes in place and preserve their original order.
  for (size_t start = 0; start < length;) { // Inspect only the complete suffix captured at a row boundary.
    const auto *end = static_cast<const uint8_t *>(memchr(bytes + start, '\n', length - start)); // Locate the next complete raw record.
    const size_t count = end ? static_cast<size_t>(end - bytes) + 1U - start : length - start; // Keep uncertain trailing bytes intact for browser validation.
    char device[TREND_IDENTITY_KEY_BYTES] = {}, metric[TREND_IDENTITY_KEY_BYTES] = {}; // Use the same identity bounds as archived records.
    bool keep = !end || !TrendIdentityBlockAccumulator::parseIdentity(reinterpret_cast<const char *>(bytes + start), count, device, metric); // Preserve rows whose identity cannot be established.
    if (!keep) for (const auto &pair : pairs) if (pair.device == device && pair.metric == metric) { keep = true; break; } // Identify each selected measurement exactly.
    if (keep) { memmove(bytes + stored, bytes + start, count); stored += count; } start += count; // Copy the complete original record, including its line ending.
  }
  return stored; // Report the number of relevant bytes for the browser.
}

static uint16_t readTrendFastSession(uint32_t id, uint8_t *output, size_t capacity, size_t &written, bool &tailPart, bool &complete, uint32_t &reads, bool bundle, size_t &frameBytes) { // Return one bounded ordered binary batch for the selected snapshot.
  written = 0; tailPart = false; complete = false; HistoryStorageGuard guard; if (!guard.acquired() || cardMaintenanceBlocksWrites()) return 503; // Keep storage and session cursors serialized during each bounded read.
  auto found = std::find_if(trendFastSessions.begin(), trendFastSessions.end(), [&](const TrendFastSession &item) { return item.id == id && id; }); if (found == trendFastSessions.end()) return 404; // Never interpret an unknown session as a file path.
  TrendFastSession &session = *found; if (!output || !capacity || capacity > TREND_IDENTITY_MAX_BATCH_BYTES || session.generation != solsticeLogStorage.historyGeneration() || static_cast<uint32_t>(millis() - session.lastUse) > TREND_HISTORY_ABANDON_MS) { clearTrendFastSession(session); return 409; } // Retire stale, expired or malformed sessions before reading.
  session.lastUse = millis(); // Refresh the deadline only for an accepted session request.
  File source; uint16_t segment = UINT16_MAX; // Hold at most one payload handle for this bounded HTTP batch.
  while (session.cursor < session.count) { // Read adjacent frames as one physical span.
    const TrendFastFrameReference &first = session.frames[session.cursor]; // Start at the next frame in the selected chronological segments.
    if (first.segment >= session.segments.size() || first.length > capacity - written) { if (written) break; clearTrendFastSession(session); return 409; } // Never split the first frame of a span.
    if (segment != first.segment) { if (source) source.close(); source = solsticeLogStorage.metadataOpen(session.segments[first.segment].c_str(), FILE_READ, false); segment = first.segment; } // Open each source once while visiting it.
    size_t end = session.cursor + 1, span = first.length; // Count contiguous frames that fit in the response.
    while (end < session.count) { const auto &next = session.frames[end]; if (next.segment != segment || next.offset != first.offset + span || next.length > capacity - written - span) break; span += next.length; ++end; } // Coalesce only adjacent, requested extents.
    ++reads; // Count physical spans for latency diagnosis on this response.
    if (!source || (source.position() != first.offset && !source.seek(first.offset)) || source.read(output + written, span) != span) { clearTrendFastSession(session); written = 0; return 409; } // Reject an incomplete batch before sending it.
    for (size_t offset = 0; session.cursor < end; ++session.cursor) { // Validate the individual wire frames after the shared read.
      const auto length = session.frames[session.cursor].length; TrendIdentityFrameView frame; bool identity = false; // Retain the same length, checksum and exact identity checks.
      if (parseTrendIdentityFrame(output + written + offset, length, frame) && frame.frameBytes == length) for (const TrendSelection &pair : session.pairs) { TrendIdentityRequest request; request.device = pair.device.c_str(); request.deviceBytes = pair.device.length(); request.metric = pair.metric.c_str(); request.metricBytes = pair.metric.length(); if (trendIdentityRequestMatches(frame, request)) { identity = true; break; } } // Reject data from another device or measurement.
      if (!identity) { clearTrendFastSession(session); written = 0; return 409; } offset += length; // Never publish a corrupt or mismatched frame.
    }
    written += span; // Publish the validated bytes within this batch.
  } // Release the local file handle when this response leaves the storage lease.
  frameBytes = written; // Describe the boundary between checked frames and selected live rows.
  if (bundle && session.cursor == session.count && !session.tail.streamed && session.tail.end >= session.tail.cursor) { // Combine the final indexed bytes and small complete suffix when possible.
    const size_t pending = session.tail.end - session.tail.cursor; // Capture the exact remaining byte count.
    if (!pending) { complete = true; tailPart = !written; return 200; }
    if (pending <= TREND_IDENTITY_MAX_BATCH_BYTES) { // Bound external memory and each card transaction.
      auto *raw = static_cast<uint8_t *>(heap_caps_malloc(pending, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); // Leave the output buffer intact until the suffix fits.
      if (raw) { // The ordinary bounded tail read remains available if memory is busy.
        auto snapshot = session.tail; size_t bytes = 0; bool ended = false; // Use a trial cursor until all selected bytes fit.
        if (!readTrendFastHistoryTail(snapshot, raw, pending, bytes, ended) || !ended || bytes != pending) { heap_caps_free(raw); clearTrendFastSession(session); return 409; } // Never publish an incomplete suffix.
        const size_t selected = selectTrendTailRows(raw, bytes, session.pairs); // Discard unrelated recent measurements before transmission.
        if (selected <= capacity - written) { memcpy(output + written, raw, selected); written += selected; session.tail = snapshot; complete = true; tailPart = !frameBytes; } // Commit the cursor only when the complete selected suffix fits this response.
        heap_caps_free(raw); if (complete) return 200; // Release transient memory before sending the response.
      }
    }
  }
  if (written) return 200; // Send frames before any active-file tail bytes.
  session.tail.streamed=true;tailPart=true; // Preserve the raw API for clients that did not request a filtered bundle.
  if(!bundle){if(!readTrendFastHistoryTail(session.tail,output,capacity,written,complete)){clearTrendFastSession(session);return 409;}return 200;} // Keep legacy framing unchanged.
  const uint32_t started=micros(); // Limit each request to a bounded amount of card work.
  do { // Compact complete rows in place for tails larger than a single response.
    size_t bytes=0;const size_t space=capacity-written; // Never overwrite selected data from earlier reads.
    if(!readTrendFastHistoryTail(session.tail,output+written,space,bytes,complete)){clearTrendFastSession(session);return 409;} // Keep generation and size checks on every read.
    ++reads; // Include filtered suffix reads in the existing diagnostics.
    if(!complete){ // Preserve any split line for the following read.
      size_t kept=bytes;while(kept&&output[written+kept-1]!='\n')--kept; // Find the last complete CSV row.
      if(!kept){clearTrendFastSession(session);return 409;} // Refuse corrupt input instead of repeating the same offset forever.
      session.tail.cursor-=static_cast<uint32_t>(bytes-kept);bytes=kept; // Start the next read at a verified boundary.
    } // An end-of-file read already ends on a complete row.
    written+=selectTrendTailRows(output+written,bytes,session.pairs); // Omit unrelated metrics regardless of total tail size.
  }while(!complete&&capacity-written>=4096U&&static_cast<uint32_t>(micros()-started)<80000U); // Release the SD guard periodically.
  return 200; // Report one checked tail chunk or an empty completed suffix.
}

static void releaseTrendFastSession(uint32_t id) { // Retire one opaque browser session without touching recorded data.
  HistoryStorageGuard guard; if (!guard.acquired()) return; // Let the existing inactivity deadline clean up if storage is busy.
  for (TrendFastSession &session : trendFastSessions) if (id && session.id == id) { clearTrendFastSession(session); return; } // Release only the exact requested session.
}

struct TrendArchiveRangeWarmupState { // Keep only a bounded list cursor and its generation identity.
  size_t pathPosition = 0; // Visit at most one retained archive per idle service pass.
  size_t pathCount = 0; // Detect retained-list replacement without retaining a card descriptor.
  uint32_t generation = 0; // Reject cursor state after a storage-generation change.
  uint32_t pathHash = 0; // Detect same-sized retained-list replacements before reusing ranges.
};
static TrendArchiveRangeWarmupState trendArchiveRangeWarmup; // Keep idle progress separate from active History scanning.

static void resetTrendArchiveRangeWarmup() { // Reset only metadata cursor state; no persistent file ownership exists.
  trendArchiveRangeWarmup = TrendArchiveRangeWarmupState(); // Discard state that may describe an older generation or list.
}

static uint32_t trendArchiveRangeListHash() { // Compute a bounded identity for the retained archive list.
  if (retainedTrendPaths.size() > 256) return 0; // Refuse idle work rather than hashing an unexpectedly large list under the lock.
  uint32_t hash = 2166136261UL; // Start with the existing FNV seed used by archive metadata checksums.
  for (const String &path : retainedTrendPaths) { for (size_t index = 0; index < path.length(); ++index) { hash ^= static_cast<uint8_t>(path[index]); hash *= 16777619UL; } hash ^= 0xFFU; hash *= 16777619UL; } // Bind list identity to every retained path without allocating.
  return hash ^ static_cast<uint32_t>(retainedTrendPaths.size()); // Include list length so prefix collisions cannot hide a replacement.
}

static bool readStoredTrendArchiveRange(const char *indexPath, uint32_t sequence, uint32_t dataBytes, uint32_t indexBytes, TrendArchiveRange &range) { // Reuse only a complete sidecar whose file sizes still match.
  if (!indexPath || !sequence) return false; // Reject malformed paths before constructing a metadata name.
  char rangePath[64] = {}; // Hold the sidecar name without allocating a persistent string.
  strlcpy(rangePath, indexPath, sizeof(rangePath)); // Preserve the existing index basename and directory.
  char *extension = strrchr(rangePath, '.'); // Locate the index suffix in the already validated path.
  if (!extension) return false; // Refuse a sidecar for a path without an extension.
  strcpy(extension, ".rng"); // Match the existing archive range sidecar naming convention.
  if (!rawTrendHistoryMetadataExists(rangePath)) return false; // Missing summaries must use the conservative request-time parser.
  File summary = solsticeLogStorage.metadataOpen(rangePath, FILE_READ, false); // Read only the immutable metadata record.
  TrendArchiveRange saved; // Keep the candidate private until every field and checksum passes.
  const bool valid = summary && summary.size() == sizeof(saved) && summary.read(reinterpret_cast<uint8_t *>(&saved), sizeof(saved)) == sizeof(saved) && // Require an exact record-sized read.
      saved.format == TrendArchiveRange().format && saved.sequence == sequence && saved.dataBytes == dataBytes && saved.indexBytes == indexBytes && // Bind the record to this archive and both file sizes.
      saved.first <= saved.last && saved.hash() == saved.checksum; // Preserve the established range checksum and epoch ordering.
  if (summary) summary.close(); // Release the metadata descriptor before returning to the idle scheduler.
  if (!valid) return false; // Leave invalid summaries to the existing request-time validation and fallback.
  range = saved; // Publish the fully validated immutable summary to the caller.
  return true; // Confirm that this archive can avoid a request-time index scan.
}

static bool serviceTrendArchiveRangeWarmup() { // Validate at most one existing sidecar during an otherwise-idle pass.
  const uint32_t generation = solsticeLogStorage.historyGeneration(); // Observe the storage generation under the existing storage guard.
  const uint32_t listHash = trendArchiveRangeListHash(); // Detect retained-list changes before using warmed ranges.
  if (!solsticeLogStorage.isMicroSd() || !flashLoggingOnline || !listHash || retainedTrendGeneration != generation) { resetTrendArchiveRangeWarmup(); return false; } // Stop idle work during fallback, logging failure, oversized lists or an unlisted generation.
  if (archiveRangeGeneration != generation || trendArchiveRangeWarmup.generation != generation || trendArchiveRangeWarmup.pathCount != retainedTrendPaths.size() || trendArchiveRangeWarmup.pathHash != listHash) { recentArchiveRanges.clear(); archiveRangeGeneration = generation; trendArchiveRangeWarmup = TrendArchiveRangeWarmupState(); trendArchiveRangeWarmup.generation = generation; trendArchiveRangeWarmup.pathCount = retainedTrendPaths.size(); trendArchiveRangeWarmup.pathHash = listHash; } // Reset warmed ranges and cursor together whenever storage or the retained list changes.
  if (trendArchiveRangeWarmup.pathPosition >= retainedTrendPaths.size()) return false; // Avoid any unbounded idle loop after the retained list is exhausted.
  const String &path = retainedTrendPaths[trendArchiveRangeWarmup.pathPosition++]; // Claim exactly one archive before opening any metadata.
  const uint32_t sequence = trendArchiveSequence(path.c_str()); // Decode only the existing archive naming convention.
  if (!sequence || std::find_if(recentArchiveRanges.begin(), recentArchiveRanges.end(), [&](const TrendArchiveRange &range) { return range.sequence == sequence; }) != recentArchiveRanges.end()) return true; // Skip malformed or already-warmed archives without I/O.
  char indexPath[64] = {}; // Hold the matching index path for exact sidecar validation.
  if (!trendHistoryIndexPathForData(path.c_str(), indexPath, sizeof(indexPath))) return true; // Preserve the request-time fallback for an unrecognized archive name.
  char rangePath[64] = {}; // Build the sidecar path before opening the larger data and index files.
  strlcpy(rangePath, indexPath, sizeof(rangePath)); // Preserve the exact index basename.
  char *extension = strrchr(rangePath, '.'); // Locate the index suffix in the local path copy.
  if (!extension) return true; // Refuse malformed metadata names without touching storage.
  strcpy(extension, ".rng"); // Match the established archive range sidecar suffix.
  if (!rawTrendHistoryMetadataExists(rangePath)) return true; // Do not scan or repair missing summaries during idle time.
  File data = openTrendHistoryFile(path.c_str()); // Snapshot the canonical trend-file size under the storage guard.
  if (!data) return true; // Leave unreadable data to the conservative request-time path.
  const uint32_t dataBytes = trendHistoryFileSize(data); closeTrendHistoryFile(data); // Release the data descriptor before opening index metadata.
  File index = openTrendHistoryFile(indexPath); // Snapshot the matching index-file size under the same guard.
  if (!index) return true; // Leave an unavailable index to the request-time fallback.
  const uint32_t indexBytes = trendHistoryFileSize(index); closeTrendHistoryFile(index); // Release the index descriptor before reading the sidecar.
  TrendArchiveRange stored; // Keep the sidecar candidate private until its checksum and sizes pass.
  if (readStoredTrendArchiveRange(indexPath, sequence, dataBytes, indexBytes, stored) && solsticeLogStorage.isMicroSd() && solsticeLogStorage.historyGeneration() == generation) { rememberArchiveRange(stored); } // Publish only an already validated range; never write or repair from idle time.
  return true; // This pass consumed one optional archive work item.
}

static TrendHistoryIndexStatus readTrendHistoryIndex(const char *dataPath, uint32_t dataEnd,
                                                     uint32_t fromEpoch, uint32_t toEpoch,
                                                     TrendHistoryPath &snapshot,
                                                     bool accountDiagnostics) {
  snapshot.startBytes = 0; snapshot.endBytes = dataEnd;
  snapshot.headerRequired = true; snapshot.indexUsed = false;
  snapshot.indexBackfill = false; snapshot.skip = false;
  char indexPath[64];
  if (!trendHistoryIndexPathForData(dataPath, indexPath, sizeof(indexPath)) ||
      !rawTrendHistoryMetadataExists(indexPath)) return TrendHistoryIndexStatus::MISSING;
  File index = openTrendHistoryFile(indexPath);
  if (!index) return TrendHistoryIndexStatus::INVALID;
  const uint32_t indexEnd = trendHistoryFileSize(index);
  TrendArchiveRange range;
  range.sequence=trendArchiveSequence(dataPath); range.dataBytes=dataEnd; range.indexBytes=indexEnd;
  char rangePath[64]={};
  bool rangeStored=false;
  if (range.sequence && accountDiagnostics) {
    strlcpy(rangePath,indexPath,sizeof(rangePath)); strcpy(strrchr(rangePath,'.'),".rng");
    File summary=solsticeLogStorage.metadataOpen(rangePath,FILE_READ,false);
    TrendArchiveRange saved;
    rangeStored=summary && summary.size()==sizeof(saved) &&
        summary.read(reinterpret_cast<uint8_t *>(&saved),sizeof(saved))==sizeof(saved) &&
        saved.format==range.format && saved.sequence==range.sequence && saved.dataBytes==dataEnd &&
        saved.indexBytes==indexEnd && saved.first<=saved.last && saved.hash()==saved.checksum;
    if (summary) summary.close();
    if (rangeStored && saved.excludes(fromEpoch,toEpoch)) {
      rememberArchiveRange(saved); closeTrendHistoryFile(index);
      snapshot.startBytes=dataEnd; snapshot.headerRequired=false; snapshot.skip=snapshot.indexUsed=true;
      accountExcludedArchive(dataEnd); return TrendHistoryIndexStatus::VALID;
    }
  }
  HistoryLineReader reader(index, false, indexEnd, 180);
  String line;
  bool valid = reader.next(line);
  line.trim();
  if (!valid || line != TREND_HISTORY_INDEX_HEADER) valid = false;
  uint32_t previousEnd = 0, entries = 0;
  uint32_t selectedStart = UINT32_MAX, selectedEnd = 0, selectedBlocks = 0;
  while (valid && reader.next(line)) {
    line.trim();
    TrendHistoryIndexEntry entry;
    if (!line.length() || !parseTrendHistoryIndexEntry(line, entry) || (!entry.startBytes && !snapshot.firstRecordedEpoch) ||
        entry.endBytes <= entry.startBytes || entry.endBytes > dataEnd ||
        (entries && entry.startBytes != previousEnd) || entry.minimumEpoch > entry.maximumEpoch) {
      valid = false; break;
    }
    if (!entries && snapshot.firstRecordedEpoch && entry.startBytes) { // Repair legacy headerless offsets in memory only.
      entry.startBytes=0; entry.minimumEpoch=min(entry.minimumEpoch,snapshot.firstRecordedEpoch); entry.maximumEpoch=max(entry.maximumEpoch,snapshot.firstRecordedEpoch); // Include the skipped sample before filtering.
    }
    previousEnd = entry.endBytes; ++entries;
    range.first=min(range.first,entry.minimumEpoch); range.last=max(range.last,entry.maximumEpoch);
    const bool overlaps = (!fromEpoch || entry.maximumEpoch >= fromEpoch) &&
        (!toEpoch || entry.minimumEpoch <= toEpoch);
    if (overlaps) {
      if(accountDiagnostics&&trendHistoryScanner.batteryDays.levelsOnly())trendHistoryScanner.indexEntries.push_back(entry); // Keep overlapping block bounds for this file only.
      selectedStart = min(selectedStart, entry.startBytes);
      selectedEnd = max(selectedEnd, entry.endBytes);
      ++selectedBlocks;
    }
  }
  if (!reader.eof() || reader.overflowed() || !entries || previousEnd != dataEnd) valid = false;
  const uint32_t indexReadWaitUs = reader.readWaitUs();
  const uint32_t indexReadCalls = reader.readCalls();
  closeTrendHistoryFile(index);
  if (accountDiagnostics) {
    historyReadWaitUs += indexReadWaitUs;
    historyReadCalls += indexReadCalls;
  }
  if (!valid) {
    if (accountDiagnostics) ++historyIndexInvalid;
    return TrendHistoryIndexStatus::INVALID;
  }
  if (accountDiagnostics) {
    ++historyIndexHits;
    historyIndexBlocksMatched += selectedBlocks;
    if (range.sequence) {
      rememberArchiveRange(range);
      if (!rangeStored && !cardMaintenanceBlocksWrites()) {
        range.checksum=range.hash();
        File summary=openTrendHistoryMetadataForWrite(rangePath,FILE_WRITE);
        if (summary) { summary.write(reinterpret_cast<const uint8_t *>(&range),sizeof(range)); summary.close(); }
      }
    }
  }
  snapshot.indexUsed = true;
  if (!selectedBlocks) {
    snapshot.startBytes = dataEnd; snapshot.endBytes = dataEnd;
    snapshot.headerRequired = false; snapshot.skip = true;
    if (accountDiagnostics) ++historyIndexFilesSkipped;
    if (accountDiagnostics) historyIndexBytesSkipped += dataEnd;
    return TrendHistoryIndexStatus::VALID;
  }
  snapshot.startBytes = selectedStart; snapshot.endBytes = selectedEnd;
  snapshot.headerRequired = selectedStart == 0;
  if (accountDiagnostics) historyIndexBytesSkipped += dataEnd - (selectedEnd - selectedStart);
  return TrendHistoryIndexStatus::VALID;
}

static void resetTrendHistoryIndexBuilder() {
  trendHistoryScanner.indexEntries.clear();
  trendHistoryScanner.indexBlockStart = 0;
  trendHistoryScanner.indexBlockEnd = 0;
  trendHistoryScanner.indexBlockMinimumEpoch = UINT32_MAX;
  trendHistoryScanner.indexBlockMaximumEpoch = 0;
  trendHistoryScanner.indexBlockRows = 0;
  trendHistoryScanner.indexBlockUnknownEpoch = false;
}

static void flushTrendHistoryIndexBlock() {
  if (!trendHistoryScanner.indexBlockRows || trendHistoryScanner.indexBlockEnd <= trendHistoryScanner.indexBlockStart) return;
  TrendHistoryIndexEntry entry;
  entry.startBytes = trendHistoryScanner.indexBlockStart;
  entry.endBytes = trendHistoryScanner.indexBlockEnd;
  entry.minimumEpoch = trendHistoryScanner.indexBlockUnknownEpoch ? 0 : trendHistoryScanner.indexBlockMinimumEpoch;
  entry.maximumEpoch = trendHistoryScanner.indexBlockUnknownEpoch ? UINT32_MAX : trendHistoryScanner.indexBlockMaximumEpoch;
  entry.rowCount = trendHistoryScanner.indexBlockRows;
  entry.checksum = trendHistoryIndexChecksum(entry);
  trendHistoryScanner.indexEntries.push_back(entry);
  trendHistoryScanner.indexBlockStart = 0;
  trendHistoryScanner.indexBlockEnd = 0;
  trendHistoryScanner.indexBlockMinimumEpoch = UINT32_MAX;
  trendHistoryScanner.indexBlockMaximumEpoch = 0;
  trendHistoryScanner.indexBlockRows = 0;
  trendHistoryScanner.indexBlockUnknownEpoch = false;
}

static void recordTrendHistoryIndexRow(const char *row, size_t length, uint32_t rowStart, uint32_t rowEnd) {
  if (!trendHistoryScanner.indexBackfillActive || rowEnd <= rowStart) return;
  if (!trendHistoryScanner.indexBlockRows) trendHistoryScanner.indexBlockStart = rowStart;
  trendHistoryScanner.indexBlockEnd = rowEnd;
  ++trendHistoryScanner.indexBlockRows;
  const char *separator = static_cast<const char *>(memchr(row, ',', length));
  char epochText[16] = {};
  const size_t epochLength = separator ? static_cast<size_t>(separator - row) : 0;
  if (!separator || !epochLength || epochLength >= sizeof(epochText)) {
    trendHistoryScanner.indexBlockUnknownEpoch = true;
  } else {
    memcpy(epochText, row, epochLength);
    char *end = nullptr;
    const unsigned long parsed = strtoul(epochText, &end, 10);
    if (!end || *end || parsed > UINT32_MAX) trendHistoryScanner.indexBlockUnknownEpoch = true;
    else {
      const uint32_t epoch = static_cast<uint32_t>(parsed);
      trendHistoryScanner.indexBlockMinimumEpoch = min(trendHistoryScanner.indexBlockMinimumEpoch, epoch);
      trendHistoryScanner.indexBlockMaximumEpoch = max(trendHistoryScanner.indexBlockMaximumEpoch, epoch);
    }
  }
  if (trendHistoryScanner.indexBlockEnd - trendHistoryScanner.indexBlockStart >= TREND_HISTORY_INDEX_BLOCK_BYTES)
    flushTrendHistoryIndexBlock();
}

static bool publishTrendHistoryIndex(const TrendHistoryPath &path) {
  if (!path.indexBackfill) return true;
  flushTrendHistoryIndexBlock();
  if (trendHistoryScanner.indexEntries.empty()) return false;
  char indexPath[64];
  if (!trendHistoryIndexPathForData(path.path, indexPath, sizeof(indexPath))) return false;
  char temporaryPath[72];
  snprintf(temporaryPath, sizeof(temporaryPath), "%s.tmp", indexPath);
  rawTrendHistoryMetadataRemove(temporaryPath);
  File output = openTrendHistoryMetadataForWrite(temporaryPath, FILE_WRITE);
  if (!output) return false;
  bool written = output.println(TREND_HISTORY_INDEX_HEADER) > 0;
  for (const TrendHistoryIndexEntry &entry : trendHistoryScanner.indexEntries) {
    if (!written) break;
    written = output.printf("B,%lu,%lu,%lu,%lu,%lu,%lu\n",
        static_cast<unsigned long>(entry.startBytes), static_cast<unsigned long>(entry.endBytes),
        static_cast<unsigned long>(entry.minimumEpoch), static_cast<unsigned long>(entry.maximumEpoch),
        static_cast<unsigned long>(entry.rowCount), static_cast<unsigned long>(entry.checksum)) > 0;
  }
  output.close();
  if (!written) { rawTrendHistoryMetadataRemove(temporaryPath); return false; }
  rawTrendHistoryMetadataRemove(indexPath);
  if (!rawTrendHistoryMetadataRename(temporaryPath, indexPath)) {
    rawTrendHistoryMetadataRemove(temporaryPath); return false;
  }
  ++historyIndexBackfillFiles;
  historyIndexBackfillBlocks += trendHistoryScanner.indexEntries.size();
  historyIndexBackfillMs += static_cast<uint32_t>(millis() - trendHistoryScanner.indexBackfillStartedMs);
  return true;
}

static void appendLiveTrendHistoryIndex(const char *dataPath, uint32_t dataStart,
                                        uint32_t dataEnd, uint32_t epoch, bool newFile) {
  if (dataEnd <= dataStart) return;
  char indexPath[64];
  if (!trendHistoryIndexPathForData(dataPath, indexPath, sizeof(indexPath))) return;
  const uint32_t generation=solsticeLogStorage.historyGeneration(); // A remount or segment change requires fresh validation.
  if (newFile) { // Create an index only for a newly started CSV with a known header.
    File created=openTrendHistoryMetadataForWrite(indexPath,FILE_WRITE); if (!created) return; // Derived metadata is optional.
    const size_t expected=strlen(TREND_HISTORY_INDEX_HEADER)+2; const bool ok=created.println(TREND_HISTORY_INDEX_HEADER)==expected; created.close(); // Verify the complete header and CRLF.
    if (!ok) { rawTrendHistoryMetadataRemove(indexPath); return; } // Never append entries to a truncated header.
  } else if (!rawTrendHistoryMetadataExists(indexPath)) return; // Leave missing metadata for the normal history backfill path.
  File index=openTrendHistoryMetadataForWrite(indexPath,FILE_APPEND); if (!index) return; // Obtain the actual index extent before considering the cache.
  const uint32_t indexEnd=index.size(); // A truncated or enlarged index requires a fresh scan.
  if (!newFile) { // Existing prefixes must be proven before extension.
    if (verifiedTrendIndexEnd && verifiedTrendIndexEnd==indexEnd && verifiedTrendDataEnd==dataStart && verifiedTrendGeneration==generation) ++trendIndexReuses; // Reuse only an unchanged, previously committed prefix.
    else { // Validate once on boot, mutation or unexpected extents.
      index.close(); ++trendIndexScans; TrendHistoryPath checked; // Do not keep two open handles to the same file on FatFs.
      if (readTrendHistoryIndex(dataPath,dataStart,0,0,checked,false)!=TrendHistoryIndexStatus::VALID || checked.endBytes!=dataStart) { verifiedTrendIndexEnd=0; return; } // Incomplete indexes remain advisory.
      index=openTrendHistoryMetadataForWrite(indexPath,FILE_APPEND); if (!index || index.size()!=indexEnd) return; // Refuse an index replaced during validation.
    }
  }
  TrendHistoryIndexEntry entry;
  entry.startBytes = dataStart; entry.endBytes = dataEnd;
  entry.minimumEpoch = epoch; entry.maximumEpoch = epoch;
  // The writer appends one telemetry snapshot containing several CSV rows.
  // Backfilled entries carry their exact row count; zero here means the live
  // append path intentionally did not rescan the just-written snapshot.
  entry.rowCount = 0; entry.checksum = trendHistoryIndexChecksum(entry);
  char row[100]; const int bytes=snprintf(row,sizeof(row),"B,%lu,%lu,%lu,%lu,%lu,%lu\n", // Encode the exact advisory block length.
      static_cast<unsigned long>(entry.startBytes),static_cast<unsigned long>(entry.endBytes), // Record the exact CSV span.
      static_cast<unsigned long>(entry.minimumEpoch),static_cast<unsigned long>(entry.maximumEpoch), // Record its single sampling time.
      static_cast<unsigned long>(entry.rowCount),static_cast<unsigned long>(entry.checksum)); // Seal the entry for later reader validation.
  const bool written=bytes>0 && static_cast<size_t>(bytes)<sizeof(row) && index.write(reinterpret_cast<const uint8_t *>(row),bytes)==static_cast<size_t>(bytes); // A short index write is never accepted.
  index.close(); // Make the new prefix visible before caching its end.
  if (!written) { rawTrendHistoryMetadataRemove(indexPath); return; } // Fall back to intact CSV data after a partial metadata append.
  verifiedTrendIndexEnd=indexEnd+bytes; verifiedTrendDataEnd=dataEnd; verifiedTrendGeneration=generation; // Advance the proof only after the exact complete entry.
}

static bool addTrendHistoryPath(const char *path, uint32_t endBytes) {
  TrendHistoryPath &snapshot = trendHistoryScanner.activePath;
  snapshot = TrendHistoryPath{};
  strlcpy(snapshot.path, path, sizeof(snapshot.path)); snapshot.endBytes = endBytes;
  trendHistoryScanner.hasActivePath = true;
  return true;
}

static bool selectBatteryLevelBlock(){ // Traverse one validated directory from its newest block to its oldest.
  auto &scan=trendHistoryScanner;auto &path=scan.activePath; // Only the current worker owns this cursor.
  const auto &job=trendHistoryJobs[scan.jobIndex]; // Use the frozen bounds even if the calendar changes on screen.
  while(!scan.indexEntries.empty()){ // Stop as soon as a block could supply a later daily value.
    const auto entry=scan.indexEntries.back();scan.indexEntries.pop_back(); // Keep normal forward order within each source block.
    if(!scan.batteryDays.needs(job.fromEpoch,job.toEpoch,entry.minimumEpoch,entry.maximumEpoch)){ // Do not rely on file order for timestamp correctness.
      historyIndexBytesSkipped+=entry.endBytes-entry.startBytes;continue; // A later valid row already covers each date.
    } // Read uncertain bounds and missing days.
    path.startBytes=entry.startBytes;path.endBytes=entry.endBytes;path.headerRequired=false; // Index offsets already exclude the file header.
    return true; // Reuse the existing bounded scanner for this block.
  } // No useful candidates remain.
  return false; // Resume directory listing.
}

static TrendSelection *findTrendHistorySelection(const char *device,size_t deviceLength,const char *metric,size_t metricLength); // Use the scanner lookup for the indexed path.
// The plot worker shares the sealed directory and selected frame order used by exact browser reads.
static uint32_t plotHourHits=0,plotHourWrites=0,plotHourRows=0,plotHourMisses=0; // Report the current graph separately from lifetime background saves.
static uint32_t plotHoursEligible=0,plotWriteFailures=0,plotPreparedRows=0,plotLiveRows=0,plotPreparationFailures=0; // Track source work even before the first chart opens.
static const char *plotFailureStage="none"; // Keep the last preparation fault visible while the next source runs.
static uint32_t plotFailureArchive=0,plotFailureOffset=0,plotReadBusy=0,plotStateRejects=0; // Distinguish missing files, storage admission and an incomplete state chain.
static uint32_t plotWritePauses=0,plotWriteSkipped=0; // Count yielded work and deliberately skipped windows independently of failed writes.
static const char *plotWriteIssue=""; // Last preparation failure remains visible across chart requests.
static int failedPlotWrite(const char *stage){ // Report a failed write or publication exactly once at its origin.
  ++plotWriteFailures; plotWriteIssue=stage; return -1; // Leave the source measurements available for later preparation.
} // End write failure accounting.
struct RecordedPlotHours { // One independent set of hourly measurements per source, regardless of chart order.
  static constexpr size_t capacity=160, maxBytes=4U*1024U*1024U; // Bound both external RAM and derived storage.
  static constexpr uint32_t span=96U*3600U; // Match the reducer's maximum recording span.
  struct Header { // This version replaces request-dependent .plot records.
    uint32_t hourEnd[96]{}; // Exclusive end of the last committed row in each hour. Empty hours stay zero.
    uint32_t sourceHash=2166136261U; // Stable content revision across ordinary reboots.
    uint32_t format=0x48523203U,sourceBytes=0,modified=0,cadence=0,first=0,last=0,count=0,bytes=0,directoryHash=0,checksum=0; // Bind the directory to an immutable source and sample cadence.
    uint32_t hash()const{return configurationBackupHash(2166136261U,reinterpret_cast<const uint8_t *>(this),offsetof(Header,checksum));} // Reject incomplete headers.
  } header; // The active log also uses this descriptor while it grows.
  struct Entry { // Fixed directory entries allow the reader to skip unselected measurements.
    char device[TREND_IDENTITY_KEY_BYTES]{},metric[TREND_IDENTITY_KEY_BYTES]{},unit[16]{}; // Store complete names without relying on hash equality.
    uint32_t gridBytes=0,dayHash=0,fiveHash=0,overflow=0; // Check the optional fixed tiers independently of the native hourly data.
    uint32_t rows=0,bytes=0,offset=0,checksum=0; // Each payload is checked independently.
  }; // End stored metadata.
  struct Series { // Only the worker owns the live reducer for an entry.
    TrendPlotReduction hours; // Reuse the normal reader's units, state changes, gaps and numeric rules.
    int16_t next=-1; // Chain colliding identities without dynamic map nodes.
  }; // End working series.
  struct Table { // The large directory and reducers must never occupy a task's stack.
    Entry entries[capacity];Series values[capacity];int16_t buckets[256]; // A bounded directory covers all logged devices.
    Table(){std::fill_n(buckets,256,int16_t(-1));} // Empty bucket chains end at -1.
  }; // End external table.
  struct Free {void operator()(Table *p)const{if(p){p->~Table();heap_caps_free(p);}}}; // Release each reducer before its table.
  std::unique_ptr<Table,Free> table; // Own the series until rotation, completion or a changed card.
  uint32_t generation=0; // An index may only serve the card it observed.
  const char *issue="row"; // Pinpoint an incomplete record, invalid timestamp or resource limit.
  bool failed=false; // Do not serve incomplete summaries.
  void reset(){table.reset();generation=0;header=Header{};failed=false;} // Forget the complete prefix on invalidation.
  static bool room(){return heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)>1536U*1024U;} // Preserve the working reserve.
  bool open(uint32_t gen,uint32_t cadence){ // Start with empty series, allocating bins only for recorded identities.
    reset();generation=gen;header.cadence=cadence; // Freeze the recording cadence for this source.
    void *memory=room()?heap_caps_malloc(sizeof(Table),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT):nullptr; // Keep large allocations out of internal RAM.
    if(!memory){failed=true;return false;} // The primary log remains usable.
    table.reset(new(memory)Table{});return true; // Construct each reducer before use.
  } // End allocation.
  static uint32_t hash(const void *data,size_t n){return configurationBackupHash(2166136261U,static_cast<const uint8_t *>(data),n);} // Check stored bytes before merging.
  static String pathFor(const char *raw){String name(raw);name.remove(name.length()-4);name+=".plot";return name;} // Reuse existing retention and restore cleanup.
  static uint32_t horizon(uint32_t first){const uint32_t base=first-first%3600U;return base>UINT32_MAX-(span-1U)?UINT32_MAX:base+span-1U;} // Keep the final hour inclusive.
  bool add(const char *line,size_t n){ // Only complete CSV records enter this calculation.
    char *end=nullptr;const auto stamp=strtoul(line,&end,10); // The CSV epoch ends at the first comma.
    if(end==line||end>=line+n||*end!=','||stamp>UINT32_MAX)return false; // Reject malformed chronology.
    const uint32_t epoch=static_cast<uint32_t>(stamp);if(!epoch)return true; // Zero cannot enter any timestamped chart.
    if(!header.first)header.first=epoch; // Anchor the segment to its first recorded hour.
    if(epoch<header.last||epoch>horizon(header.first)){issue=epoch<header.last?"order":"duration";return false;} // Leave out-of-order or oversized segments to the exact reader.
    char device[TREND_IDENTITY_KEY_BYTES]{},metric[TREND_IDENTITY_KEY_BYTES]{}; // Keep temporary keys local.
    if(!TrendIdentityBlockAccumulator::parseIdentity(line,n,device,metric))return false; // Share the same exact names as compressed history.
    const auto bucket=static_cast<uint8_t>(configurationBackupHash(hash(device,strlen(device)),reinterpret_cast<const uint8_t *>(metric),strlen(metric))); // Limit per-row lookup.
    int index=table->buckets[bucket]; // Compare names even after a hash match.
    while(index>=0&&(strcmp(table->entries[index].device,device)||strcmp(table->entries[index].metric,metric)))index=table->values[index].next; // Resolve collisions.
    if(index<0){ // A newly recorded measurement owns its own hourly timeline.
      if(header.count>=capacity||!room()){issue=header.count>=capacity?"count":"memory";return false;} // Never silently omit a configured series.
      index=header.count++;auto &series=table->values[index];auto &entry=table->entries[index]; // Claim the next slot.
      if(!series.hours.hours(header.first,horizon(header.first),1,header.cadence))return false;
      series.hours.enableRecording(); // Populate all levels during the same parse. // Reserve bounded state transitions as well as hours.
      memcpy(entry.device,device,sizeof(device));memcpy(entry.metric,metric,sizeof(metric)); // Preserve complete identity.
      series.next=table->buckets[bucket];table->buckets[bucket]=static_cast<int16_t>(index); // Publish only initialized slots.
    } // End first occurrence.
    if(!table->values[index].hours.retain(0,line,n,epoch,device,metric)){issue="reading";return false;} // Match the original measurements and validity rules.
    header.hourEnd[(epoch-header.first+header.first%3600U)/3600U]=header.sourceBytes+n+1; // Store the boundary only after reduction succeeds.
    ++table->entries[index].rows;header.last=epoch;return true; // Advance only after accounting for the row.
  } // End reduction.
  bool consume(const uint8_t *data,size_t bytes,bool finalBlock){ // A non-final block may end in the middle of a row.
    if(!table||failed||!bytes)return false; // Only a working index can advance.
    const char *p=reinterpret_cast<const char *>(data),*end=p+bytes,*start=p; // No copies or per-row string allocation.
    while(p<end){ // A short suffix is revisited at the next complete line boundary.
      const char *nl=static_cast<const char *>(memchr(p,'\n',end-p)); // Find the end inside the committed prefix.
      if(!nl){if(finalBlock||start==p)failed=true;break;} // An incomplete final record cannot certify the file.
      const size_t n=nl-p; // Exclude the newline like the live plot reducer.
      if(!trendColumnHeading(header.sourceBytes,p,n)&&!add(p,n)){failed=true;break;} // Never skip the first real sample.
      header.sourceHash=configurationBackupHash(header.sourceHash,reinterpret_cast<const uint8_t *>(p),n+1); // Bind cached segments to committed content.
      header.sourceBytes+=n+1;p=nl+1;++plotPreparedRows; // Track exactly the bytes folded into the summary.
    } // End source block.
    return !failed; // Failed segments remain readable through the original measurement path.
  } // End input.
  struct Window { // Keep two raw edge spans and the exclusive interval of complete hours.
    size_t first=0,after=0;uint32_t lower=0,begin=0,end=0,upper=0; // Byte offsets are relative to the original CSV.
  }; // End range metadata.
  bool window(const TrendHistoryJob &job,Window &w,bool growing=false)const{ // Plan raw edges and recorded hours before altering a visible graph.
    if(!table||failed||!header.first||header.last<header.first||header.cadence!=job.plotCadence)return false; // No partial working set.
    const uint32_t base=header.first-header.first%3600U; // Match the exact hour anchor used for reduction.
    uint32_t offset=0;bool selected=false; // Gaps have no CSV interval of their own.
    for(size_t h=0;h<96;++h){ // The directory is bounded independently of row count.
      const uint32_t next=header.hourEnd[h];if(!next)continue; // Skip empty hours.
      if(next<=offset||next>header.sourceBytes)return false; // Reject broken offsets before opening a raw edge.
      const uint64_t at=uint64_t(base)+h*3600ULL; // Keep the endpoint arithmetic defined near rollover.
      const auto first=max(at,uint64_t(header.first)),last=min(at+uint64_t(3599),uint64_t(header.last)); // The first and last recorded hour may be short.
      if(last>=job.fromEpoch&&first<=job.toEpoch){ // Ignore non-overlapping periods within this file.
        if(!selected){w.lower=offset;selected=true;}w.upper=next; // Bound the selected bytes, including the partial edges.
        if(first>=job.fromEpoch&&last<=job.toEpoch&&!(growing&&last==header.last&&w.after&&w.lower<w.begin)){ // Only complete coverage can replace original samples.
          if(!w.after){w.first=h;w.begin=offset;}w.after=h+1;w.end=next; // Range ends are exclusive.
        } // End complete interval.
      } // End intersecting interval.
      offset=next; // The next occupied hour begins here.
    } // End directory walk.
    return offset==header.sourceBytes&&w.after>w.first; // Short, unaligned selections stay on the original reader.
  } // End range planning.
  bool merge(TrendPlotReduction &target,uint32_t &reused,const Window &window){ // Restore the series in the caller's order, even for a new combination.
    size_t ordinal=0; // Empty series still occupy their requested ordinal.
    for(const auto &selection:trendHistoryScanner.selections){ // Never require a specific device or chart.
      for(size_t k=0;k<header.count;++k){ // Directory lookups cost no SD reads.
        const auto &entry=table->entries[k]; // Use full key equality.
        if(selection.device!=entry.device||selection.metric!=entry.metric)continue; // Ignore unrelated measurements.
        if(!target.mergeHours(table->values[k].hours,ordinal,window.first,window.after))return false; // Reject a unit change or malformed time sequence.
        if(window.begin==0&&window.end==header.sourceBytes)reused+=entry.rows;break; // Track readings whose text was never scanned.
      } // End measurement lookup.
      ++ordinal; // Preserve selections missing from this source.
    } // End chart selection.
    return true; // No selected rows is valid for a fully covered segment.
  } // End merge.
  bool prepareSave(uint32_t modified){ // Freeze offsets before opening the derived file.
    if(!modified||!table||failed||!header.count||!header.first)return false; // Require a dated, complete source.
    ++plotHoursEligible; // Admission precedes publication, so unfinished work cannot count as skipped.
    auto skip=[](const char *issue){++plotWriteSkipped;plotWriteIssue=issue;return false;}; // Reserve and size limits are distinct from a card write error.
    header.modified=modified;header.bytes=sizeof(Header)+header.count*sizeof(Entry); // Reserve the directory first.
    for(size_t k=0;k<header.count;++k){ // Compact unused trailing hours.
      auto &entry=table->entries[k];auto &series=table->values[k].hours; // Keep exact names in the checked directory.
      entry.bytes=series.recordedLength(header.last);entry.offset=header.bytes; // Only this series will be read for its selected graph.
      if(!entry.bytes||entry.bytes>maxBytes-header.bytes)return skip("size"); // Keep a fixed bound on card consumption.
      memcpy(entry.unit,series.unitData(),sizeof(entry.unit));entry.checksum=hash(series.bytes(),entry.bytes);header.bytes+=entry.bytes; // Verify data independently from its directory.
      if(series.transitionOverflow)return skip("transitions"); // Do not advertise an incomplete event stream.
      entry.overflow=0; // Never silently collapse a state change into an average.
      if(series.grid){ // Keep the compact daily section first for long-range requests.
        entry.gridBytes=sizeof(TrendPlotReduction::Grid);if(entry.gridBytes>maxBytes-header.bytes)return skip("size"); // Check all supplemental data against the same limit.
        entry.dayHash=hash(series.grid->day,sizeof(series.grid->day));entry.fiveHash=hash(series.grid->five,sizeof(series.grid->five)); // Protect both tiers independently.
        header.bytes+=entry.gridBytes; // Account for both levels in the existing card reserve.
      } // State-only entries need no extra payload.
    } // End offset assignment.
    header.directoryHash=hash(table->entries,header.count*sizeof(Entry));header.checksum=header.hash(); // Protect keys, lengths and source identity.
    if(generation!=plotBudgetGeneration||header.bytes>plotWriteBudget)return skip("reserve"); // Respect the measured card reserve.
    plotWriteBudget-=header.bytes;return true; // Count the whole extent even if writing is interrupted.
  } // End publication setup.
  int saveSlice(const char *path,uint32_t &cursor,const char *destination=nullptr,uint32_t baseOffset=0){ // One directory or a bounded group of payloads per idle pass, optionally inside a packed sidecar.
    if(!table||generation!=solsticeLogStorage.historyGeneration()||!solsticeLogStorage.isMicroSd())return -1; // Reject a replaced card.
    if(settingsStoragePriority()||cardMaintenanceBlocksWrites()){++plotWritePauses;return 0;} // Yield without losing the pending offset.
    const String target=destination&&destination[0]?String(destination):pathFor(path); // Keep legacy naming unless a caller supplies a packed destination.
    const uint64_t end=uint64_t(baseOffset)+header.bytes; // Check the outer offset before opening the card.
    if(end>UINT32_MAX)return -1; // Never wrap a checked inner extent.
    const bool append=cursor||baseOffset; // A nonzero base must preserve the already-written outer header.
    File out=solsticeLogStorage.metadataOpen(target.c_str(),append?FILE_APPEND:FILE_WRITE,true); // Open the derived file without changing raw logging.
    bool ok=bool(out)&&(!baseOffset||cursor||out.size()==baseOffset); // A new packed payload may begin only at its exact reserved offset.
    if(ok&&!cursor){ // Begin with the checked directory.
      const size_t bytes=header.count*sizeof(Entry); // The preceding pass bounded the number of measurements.
      ok=out.write(reinterpret_cast<const uint8_t *>(&header),sizeof(header))==sizeof(header)&&out.write(reinterpret_cast<const uint8_t *>(table->entries),bytes)==bytes; // Publish metadata first.
      if(ok)cursor=1; // Store the next payload index plus one.
    }else if(ok){ // Continue only from the exact committed offset.
      const uint32_t start=millis();size_t written=0; // Bound each pass by data volume and time.
      while(ok&&cursor<=header.count&&written<16384U&&millis()-start<12U){ // Let the logger run between slices.
        const size_t k=cursor-1;const auto &entry=table->entries[k]; // Preserve directory order.
        ok=(written||out.size()==uint64_t(baseOffset)+entry.offset)&&out.write(table->values[k].hours.bytes(),entry.bytes)==entry.bytes; // A short write or misplaced packed payload never counts as complete.
        if(ok&&entry.gridBytes)ok=out.write(reinterpret_cast<const uint8_t *>(table->values[k].hours.grid.get()),entry.gridBytes)==entry.gridBytes; // Append only to this checked sidecar.
        if(ok){written+=entry.bytes+entry.gridBytes;++cursor;} // Resume only after a full series.
      } // End write slice.
    } // End payload publication.
    if(out)out.close(); // Retain no removable-card handles between worker passes.
    if(!ok)return failedPlotWrite("write"); // The raw log remains intact.
    if(cursor<=header.count)return 0; // Continue when idle.
    ++plotHourWrites;plotWriteIssue="";return 1; // Report a completed file separately from a reader hit.
  } // End publication.
  static bool readHeader(File &in,Header &h,uint32_t source,uint32_t modified,uint32_t cadence,uint32_t baseOffset=0,uint32_t extent=0){ // Validate metadata at a legacy file start or a packed inner-file offset.
    if(!in||!modified||uint64_t(baseOffset)>in.size()||!in.seek(baseOffset)||in.read(reinterpret_cast<uint8_t *>(&h),sizeof(h))!=sizeof(h))return false; // Require all fields at the checked base.
    const uint64_t available=uint64_t(in.size())-baseOffset; // Measure the inner file without confusing it with the outer sidecar.
    if(available>UINT32_MAX)return false; // The legacy extent field is deliberately bounded to 32 bits.
    const uint32_t expected=extent?extent:static_cast<uint32_t>(available); // Default callers retain the complete legacy extent check.
    return h.format==Header{}.format&&h.hash()==h.checksum&&h.count&&h.count<=capacity&&h.bytes==expected&&uint64_t(baseOffset)+h.bytes<=in.size()&&h.bytes<=maxBytes&&h.bytes>=sizeof(Header)+h.count*sizeof(Entry)&&h.sourceBytes==source&&h.modified==modified&&h.cadence==cadence&&h.first&&h.last>=h.first&&h.last<=horizon(h.first); // Reject old, truncated, wrapped or stale summaries.
  } // End provenance check.
  static bool reusable(File &in,const Header &h){ // A correctly sized publication can still contain an old truncated state chain.
    const size_t bytes=h.count*sizeof(Entry); // readHeader already checked the entry count and file extent.
    std::unique_ptr<Entry,decltype(&free)> entries(static_cast<Entry*>(heap_caps_malloc(bytes,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)),&free); // Keep the directory off the History stack.
    if(!entries||in.read(reinterpret_cast<uint8_t*>(entries.get()),bytes)!=bytes||hash(entries.get(),bytes)!=h.directoryHash)return false; // Discard damaged summaries without touching original samples.
    for(size_t i=0;i<h.count;++i)if(entries.get()[i].overflow)return false; // Regenerate only segments with a missing transition.
    return true; // Preserve completed work across firmware upgrades.
  } // The wire format is unchanged.
  bool read(const char *path,uint32_t source,uint32_t modified,const TrendHistoryJob &job){ // Select only required series in a single file.
    File in=solsticeLogStorage.metadataOpen(pathFor(path).c_str(),FILE_READ,false);Header stored; // Avoid opening individual measurement files.
    if(!readHeader(in,stored,source,modified,job.plotCadence))return false; // File destruction closes a rejected read.
    if(stored.last<job.fromEpoch||stored.first>job.toEpoch||!open(solsticeLogStorage.historyGeneration(),job.plotCadence))return false; // Edge files use original timestamps.
    header=stored;const size_t bytes=header.count*sizeof(Entry); // Bind this reader to the stored date bounds.
    if(in.read(reinterpret_cast<uint8_t *>(table->entries),bytes)!=bytes||hash(table->entries,bytes)!=header.directoryHash)return false; // Validate every key before any merge.
    size_t offset=sizeof(Header)+bytes; // Require a contiguous payload.
    for(size_t k=0;k<header.count;++k){ // The whole selection must validate before the caller's graph is touched.
      auto &entry=table->entries[k]; // Identity strings must be terminated.
      if(!memchr(entry.device,0,sizeof(entry.device))||!memchr(entry.metric,0,sizeof(entry.metric))||!memchr(entry.unit,0,sizeof(entry.unit))||!entry.rows||entry.offset!=offset||!entry.bytes||entry.bytes>header.bytes-offset)return false; // Reject untrusted offsets.
      if((entry.gridBytes&&entry.gridBytes!=sizeof(TrendPlotReduction::Grid))||entry.gridBytes>header.bytes-offset-entry.bytes)return false; // Validate the associated display block.
      offset+=entry.bytes+entry.gridBytes; // Advance over unused series without decoding them.
      if(std::none_of(trendHistoryScanner.selections.begin(),trendHistoryScanner.selections.end(),[&](const auto &s){return s.device==entry.device&&s.metric==entry.metric;}))continue; // Read selected channels only.
      auto &series=table->values[k].hours; // Compact records use their actual span. Split records retain the full link indices.
      if(!series.hours(header.first,header.last,1,header.cadence))return false; // Bound the restored bin array.
      if(entry.bytes!=series.length()&&!series.hours(header.first,horizon(header.first),1,header.cadence))return false; // State transitions retain the full span.
      if(!series.restoreLength(entry.bytes)||!in.seek(entry.offset)||in.read(series.bytes(),entry.bytes)!=entry.bytes||hash(series.bytes(),entry.bytes)!=entry.checksum)return false; // Never merge damaged data.
      memcpy(series.unitData(),entry.unit,sizeof(entry.unit)); // Restore the checked physical units.
    } // End selected reads.
    in.close();return offset==header.bytes; // Account for every byte in the publication.
  } // End archive read.
}; // End per-source summary.
template<class T,size_t Maximum> class PlotExternalArray { // Keep bounded metadata outside networking RAM.
  T *items_=nullptr;size_t count_=0,capacity_=0; // Own one contiguous external allocation.
public:
  PlotExternalArray()=default;PlotExternalArray(const PlotExternalArray&)=delete;PlotExternalArray &operator=(const PlotExternalArray&)=delete; // Metadata ownership is never copied.
  ~PlotExternalArray(){clear();} // Release only this metadata allocation.
  void clear(){if(items_)heap_caps_free(items_);items_=nullptr;count_=capacity_=0;} // A changed card cannot retain old descriptors.
  size_t size()const{return count_;} // Report committed entries only.
  T *begin(){return items_;}const T *begin()const{return items_;} // Support bounded descriptor iteration.
  T *end(){return items_?items_+count_:nullptr;}const T *end()const{return items_?items_+count_:nullptr;} // Avoid arithmetic on a null allocation.
  T &operator[](size_t i){return items_[i];}const T &operator[](size_t i)const{return items_[i];} // Callers validate every index.
  T *data(){return items_;}const T *data()const{return items_;} // Read or seal checked contiguous bytes.
  bool reserve(size_t required){ // Preserve the prior buffer on allocation failure.
    if(required<=capacity_)return true;if(required>Maximum)return false; // Bound growth independently of file claims.
    const size_t next=min(Maximum,max(required,capacity_?capacity_*2U:size_t(64))); // Amortize directory growth without per-row allocation.
    if(heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)<=1536U*1024U+next*sizeof(T))return false; // Retain the existing live-work reserve.
    T *memory=static_cast<T*>(heap_caps_malloc(next*sizeof(T),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));if(!memory)return false; // Never spill into internal DMA RAM.
    for(size_t i=0;i<next;++i)new(memory+i)T{};if(count_)memcpy(memory,items_,count_*sizeof(T)); // Initialize every owned descriptor before use.
    if(items_)heap_caps_free(items_);items_=memory;capacity_=next;return true; // Publish only a complete replacement.
  } // End bounded growth.
  bool append(const T &value){if(!reserve(count_+1))return false;items_[count_++]=value;return true;} // A failed append never increases visible coverage.
  bool resize(size_t count){if(!reserve(count))return false;count_=count;return true;} // Load only a previously bounded on-card directory.
}; // Metadata contains only trivially copied numeric descriptors.
struct RecordedPlotPack { // One sidecar holds independently readable, bounded recording windows.
  static constexpr uint32_t format=0x48525001U; // Distinguish packed sources from unchanged legacy sidecars.
  static constexpr size_t maximumWindows=16384; // Bound directory RAM and validate corrupt counts before allocation.
  struct Header { // Seal the complete original source and the directory of inner windows.
    uint32_t magic=format,sourceBytes=0,modified=0,cadence=0,sourceHash=2166136261U; // Bind the immutable raw source.
    uint32_t first=0,last=0,count=0,indexOffset=0,bytes=0,indexHash=0,checksum=0; // Locate checked windows without reading original rows.
    uint32_t hash()const{return RecordedPlotHours::hash(this,offsetof(Header,checksum));} // Protect every directory bound and source field.
  } header; // An unsealed header has no valid extent or checksum.
  struct Item {uint32_t first=0,last=0,offset=0,bytes=0,revision=0,sourceBytes=0;}; // Keep all inner offsets relative to the packed file.
  PlotExternalArray<Item,maximumWindows> windows; // Retain only the small sealed window directory.
  String raw;uint32_t offset=sizeof(Header),directoryCursor=0;bool finalizing=false; // Keep no open FAT handle between worker slices.
  static String temporary(const char *path){return RecordedPlotHours::pathFor(path)+".tmp";} // Share ordinary derived-file cleanup.
  void reset(){windows.clear();raw="";header=Header{};offset=sizeof(Header);directoryCursor=0;finalizing=false;} // Forget uncommitted work on generation changes.
  static bool readHeader(File &in,Header &h,uint32_t source,uint32_t modified,uint32_t cadence){ // Admit only a complete matching publication.
    if(!in||!in.seek(0)||in.read(reinterpret_cast<uint8_t*>(&h),sizeof(h))!=sizeof(h))return false; // Never inspect a partial outer header.
    const uint64_t end=uint64_t(h.indexOffset)+uint64_t(h.count)*sizeof(Item); // Bound arithmetic before any allocation or seek.
    return h.magic==format&&h.hash()==h.checksum&&h.sourceBytes==source&&h.modified==modified&&modified&&h.cadence==cadence&&h.first&&h.last>=h.first&&h.count&&h.count<=maximumWindows&&h.indexOffset>=sizeof(Header)&&end==h.bytes&&h.bytes==in.size(); // A torn publication or changed source is not reusable.
  } // End outer provenance.
  bool begin(const char *path,uint32_t source,uint32_t modified,uint32_t cadence){ // Start an optional derived file without touching the raw archive.
    reset();raw=path;header.sourceBytes=source;header.modified=modified;header.cadence=cadence; // Capture the immutable source before scanning.
    File out=solsticeLogStorage.metadataOpen(temporary(path).c_str(),FILE_WRITE,true); // Replace only an earlier incomplete staging copy.
    if(out&&out.write(reinterpret_cast<const uint8_t*>(&header),sizeof(header))==sizeof(header))return true; // Reserve the header before the first window.
    failedPlotWrite("packed_open");return false; // The zero extent cannot be advertised as complete.
  } // End staging.
  int appendSlice(RecordedPlotHours &window,uint32_t &cursor){ // Serialize one existing-format reducer at its checked packed offset.
    if(raw.length()==0||finalizing||uint64_t(offset)+window.header.bytes>UINT32_MAX)return -1; // Reject inconsistent or overflowing publication state.
    const int result=window.saveSlice(raw.c_str(),cursor,temporary(raw.c_str()).c_str(),offset);if(result<=0)return result; // Preserve the writer's existing time and byte slices.
    const auto &h=window.header;if(!windows.append({h.first,h.last,offset,h.bytes,h.checksum,h.sourceBytes}))return -1; // Capacity failure cannot silently omit a window.
    header.first=header.first?min(header.first,h.first):h.first;header.last=max(header.last,h.last); // A clock correction can put the next ordered window inside the previous time span.
    offset+=h.bytes;return 1; // Byte order remains the original recording order.
  } // End one completed window.
  int sealSlice(uint32_t sourceHash){ // Write the bounded directory and then the final outer seal.
    if(!windows.size()||raw.length()==0)return -1; // A source without valid measured windows remains unavailable.
    if(!finalizing){ // Freeze the directory exactly once.
      header.count=windows.size();header.indexOffset=offset;const uint64_t end=uint64_t(offset)+windows.size()*sizeof(Item); // Include all sealed payloads.
      if(end>UINT32_MAX||sizeof(Header)+windows.size()*sizeof(Item)>plotWriteBudget)return -1; // Respect the existing derived-storage allowance.
      header.bytes=end;header.sourceHash=sourceHash;header.indexHash=RecordedPlotHours::hash(windows.data(),windows.size()*sizeof(Item)); // Bind complete input and descriptor bytes.
      plotWriteBudget-=sizeof(Header)+windows.size()*sizeof(Item);finalizing=true;directoryCursor=0; // Charge metadata once across retries.
    } // End directory capture.
    const size_t bytes=windows.size()*sizeof(Item),count=min(size_t(16384),static_cast<size_t>(bytes-directoryCursor)); // Bound each directory append.
    if(count){File out=solsticeLogStorage.metadataOpen(temporary(raw.c_str()).c_str(),FILE_APPEND,true);if(!out||out.size()!=uint64_t(header.indexOffset)+directoryCursor||out.write(reinterpret_cast<const uint8_t*>(windows.data())+directoryCursor,count)!=count)return failedPlotWrite("packed_directory");directoryCursor+=count;if(directoryCursor<bytes)return 0;} // Resume only after exact contiguous writes.
    header.checksum=header.hash();File out=solsticeLogStorage.metadataOpen(temporary(raw.c_str()).c_str(),"r+",false); // Seal after every payload and descriptor is complete.
    if(!out||out.size()!=header.bytes||!out.seek(0)||out.write(reinterpret_cast<const uint8_t*>(&header),sizeof(header))!=sizeof(header))return failedPlotWrite("packed_header");out.close(); // A short header write remains unpublishable.
    File checked=solsticeLogStorage.metadataOpen(temporary(raw.c_str()).c_str(),FILE_READ,false);Header actual; // Verify final metadata before replacing a derived publication.
    if(!readHeader(checked,actual,header.sourceBytes,header.modified,header.cadence)||actual.checksum!=header.checksum)return failedPlotWrite("packed_verify");checked.close(); // Do not rename a torn or wrong-source file.
    const String final=RecordedPlotHours::pathFor(raw.c_str());solsticeLogStorage.metadataRemove(final.c_str()); // Original measurements and other sidecars are untouched.
    return solsticeLogStorage.metadataRename(temporary(raw.c_str()).c_str(),final.c_str())?1:failedPlotWrite("packed_publish"); // Only the sealed final path enters the catalog.
  } // End complete-source publication.
  bool startLoad(const char *path,uint32_t source,uint32_t modified,uint32_t cadence){ // Reuse an existing packed source without replaying CSV.
    reset();File in=solsticeLogStorage.metadataOpen(RecordedPlotHours::pathFor(path).c_str(),FILE_READ,false);Header stored; // Read only the small outer seal.
    if(!readHeader(in,stored,source,modified,cadence)||!windows.resize(stored.count))return false; // Bound metadata before reading it.
    header=stored;raw=path;directoryCursor=0;return true; // Later idle turns validate directory chunks.
  } // End reusable publication open.
  int loadSlice(){ // Verify a sealed directory in bounded storage turns.
    if(raw.length()==0||!windows.size())return -1;File in=solsticeLogStorage.metadataOpen(RecordedPlotHours::pathFor(raw.c_str()).c_str(),FILE_READ,false); // Reopen only the prepared sidecar.
    Header actual;if(!readHeader(in,actual,header.sourceBytes,header.modified,header.cadence)||actual.checksum!=header.checksum)return -1; // Reject replacement during a multi-slice read.
    const size_t bytes=windows.size()*sizeof(Item),count=min(size_t(16384),static_cast<size_t>(bytes-directoryCursor)); // Never read a whole large directory in one turn.
    if(!in.seek(header.indexOffset+directoryCursor)||in.read(reinterpret_cast<uint8_t*>(windows.data())+directoryCursor,count)!=count)return failedPlotWrite("packed_directory");directoryCursor+=count;if(directoryCursor<bytes)return 0; // Resume only this verified extent.
    if(RecordedPlotHours::hash(windows.data(),bytes)!=header.indexHash)return -1; // A changed descriptor cannot redirect reads.
    uint32_t next=sizeof(Header),rawBytes=0,earliest=0,latest=0; // Validate complete physical extents independently of the clock.
    for(const auto &item:windows){ // Validate all inner ranges before publishing any source.
      if(!item.first||item.last<item.first||item.last>RecordedPlotHours::horizon(item.first)||!item.sourceBytes||item.offset!=next||item.bytes<sizeof(RecordedPlotHours::Header)||uint64_t(next)+item.bytes>header.indexOffset||uint64_t(rawBytes)+item.sourceBytes>header.sourceBytes)return -1; // No overlap, wrap or omitted source bytes.
      earliest=earliest?min(earliest,item.first):item.first;latest=max(latest,item.last); // The first and last physical records need not be clock extrema.
      next+=item.bytes;rawBytes+=item.sourceBytes; // Maintain exact, consecutive coverage in both files.
    } // End descriptor validation.
    return next==header.indexOffset&&rawBytes==header.sourceBytes&&earliest==header.first&&latest==header.last?1:-1; // The directory must account for the entire original source.
  } // End packed metadata reuse.
}; // Direct graph reads still consume unchanged single-window payloads.

static bool plotNeedsCatchup=false; // A new log may appear after the initial empty-card check.
static RecordedPlotHours livePlotHours; // The current segment is updated in RAM after each successful log append.
static bool recordedPlotBoundaryReached(uint32_t epoch){ // Start a new recording at a clock correction or the fixed time horizon.
  const auto &live=livePlotHours; // Reuse the most recent committed timestamp on this card.
  return epoch&&live.header.first&&(epoch<live.header.last||epoch>RecordedPlotHours::horizon(live.header.first)||(live.failed&&!strcmp(live.issue,"order"))); // Retire an older unsorted live file through the normal archival path.
} // Unsynchronized samples alone never trigger a rollover.
static void recordCommittedPlotSample(const uint8_t *data,size_t bytes,uint32_t start,bool fresh){ // Caller owns the same storage guard as the background reader.
  auto &live=livePlotHours; // Never let this optional update affect a queued raw write.
  if(fresh||!live.table){plotNeedsCatchup=true;return;} // Include the header of a newly created file.
  if(live.failed||live.generation!=solsticeLogStorage.historyGeneration()||live.header.sourceBytes!=start)return; // Startup, rotation and missed prefixes are caught up sequentially.
  if(live.consume(data,bytes,true))++plotLiveRows;else{++plotPreparationFailures;plotFailureArchive=0;plotFailureOffset=start;plotFailureStage=live.issue;} // Never serve an incomplete update.
} // End committed-sample observer.
struct RecordedPlotPreparation { // One bounded preparation job on the existing History task.
  RecordedPlotHours archive;RecordedPlotPack pack; // Keep live summaries independent of this archive's current window.
  String path;uint32_t generation=0,cadence=0,modified=0,size=0,cursor=0,rawOffset=0,rawHash=2166136261U; // Retain exact source and publication positions across slices.
  bool sealed=false,inventoried=false,packing=false,packingWindow=false,sealingPack=false,loadingPack=false,reusingPack=false; // Distinguish raw reduction, payload writes and validated reuse.
  size_t remaining=0;bool current=true,scheduled=false; // Prioritize the growing source before older files.
  std::unique_ptr<uint8_t,decltype(&free)> block{nullptr,&free}; // Reuse one external 16KiB read buffer.
  struct CatalogEntry { // Keep opaque wire identity separate from actual filenames and inner byte extents.
    uint64_t sequence=0;uint32_t start=0,end=0,stamp=0,bytes=0,revision=0,rawSequence=0,base=0,extent=0,packRevision=0,rawBytes=0; // Numeric descriptors are safe to copy into external RAM.
  }; // Legacy entries have base/extent/packRevision zero.
  PlotExternalArray<CatalogEntry,16384> ready;uint32_t completeArchives=0,catalogRevision=1; // Count raw completion independently of virtual window count.
  static uint64_t windowId(uint32_t sequence,uint16_t ordinal){return (1ULL<<52)+(uint64_t(sequence)<<16)+ordinal;} // Stay disjoint from legacy IDs and below JavaScript's exact integer limit.
  bool hasRaw(uint32_t seq)const{for(const auto &item:ready)if(item.rawSequence==seq)return true;return false;} // A sealed handoff can also appear in the later inventory.
  void noteCatalog(const CatalogEntry &item){ // Bind paging to the exact immutable directory, independently of new live samples.
    const uint32_t fields[]={uint32_t(item.sequence),uint32_t(item.sequence>>32),item.start,item.end,item.stamp,item.bytes,item.revision,item.rawSequence,item.base,item.extent,item.packRevision,item.rawBytes}; // Avoid architecture padding in the revision.
    catalogRevision=configurationBackupHash(catalogRevision,reinterpret_cast<const uint8_t*>(fields),sizeof(fields));if(!catalogRevision)catalogRevision=1; // Reserve zero for an initial unbound request.
  } // End directory revision.
  bool publish(const RecordedPlotHours::Header &h){ // Preserve an already prepared legacy source without scanning it again.
    const auto seq=trendArchiveSequence(path.c_str());if(!seq)return false;if(hasRaw(seq))return true; // Keep raw identity stable across reboot and inventory refresh.
    const CatalogEntry item{seq,h.first,h.last,h.modified,h.sourceBytes,h.checksum,seq,0,0,0,h.sourceBytes}; // Legacy source revisions retain their original checksums.
    if(!ready.append(item))return false;noteCatalog(item);++completeArchives;return true; // Capacity failure cannot masquerade as an empty source.
  } // End legacy publication.
  bool publishPack(){ // Publish all windows only after the complete outer directory has verified.
    const auto seq=trendArchiveSequence(path.c_str());if(!seq)return false;if(hasRaw(seq))return true; // Deduplicate complete raw sources only.
    if(!pack.windows.size()||pack.windows.size()>65536U||!ready.reserve(ready.size()+pack.windows.size()))return false; // Admit the entire source before making any window visible.
    for(size_t i=0;i<pack.windows.size();++i){ // Each window fits the unchanged binary graph page.
      const auto &window=pack.windows[i];const auto &h=pack.header; // Read only immutable validated descriptors.
      const CatalogEntry item{windowId(seq,static_cast<uint16_t>(i)),window.first,window.last,h.modified,window.sourceBytes,window.revision,seq,window.offset,window.bytes,h.checksum,h.sourceBytes}; // Do not derive a path from the opaque ID.
      if(!ready.append(item))return false;noteCatalog(item); // Reserved capacity makes this append nonallocating.
    } // End window admission.
    ++completeArchives;return true; // One long raw archive is one completed input.
  } // End packed publication.
  void schedule(){ // Snapshot only the generation and cadence owned by the existing storage worker.
    const uint32_t gen=solsticeLogStorage.historyGeneration(),interval=historySliceCadence; // Keep foreground and background formats aligned.
    if(!gen||!interval||!flashLoggingOnline||!solsticeLogStorage.isMicroSd())return; // Smaller recovery storage retains original API behavior.
    if(gen!=generation||interval!=cadence){ // A changed card or source inventory retires uncommitted work.
      if(!sealed||archive.generation!=gen||archive.header.cadence!=interval){archive.reset();pack.reset();path="";sealed=packing=packingWindow=sealingPack=loadingPack=reusingPack=false;cursor=rawOffset=0;} // Preserve only a complete rotation handoff.
      ready.clear();completeArchives=0;catalogRevision=gen?gen:1;livePlotHours.reset();cursor=0;generation=gen;cadence=interval;current=true;remaining=SIZE_MAX;inventoried=false; // Reuse checked sidecars while rebuilding their small directory.
    } // End generation change.
    if(plotNeedsCatchup){plotNeedsCatchup=false;current=true;} // Append-only live updates take priority without discarding archive progress.
    if(!current&&!path.length()&&!inventoried&&retainedTrendGeneration!=generation){ // Refresh once after a changed inventory.
      bool listed=false;retainedTrendPaths=archivedLogPaths("trends",&listed);inventoried=listed;retainedTrendGeneration=listed?generation:0; // Never use a partial listing.
    } // End inventory refresh.
    if(remaining==SIZE_MAX&&retainedTrendGeneration==generation)remaining=retainedTrendPaths.size(); // Capture each generation's raw source count.
    if(!current&&!path.length()&&remaining!=SIZE_MAX&&remaining&&retainedTrendGeneration==generation){ // Select at most one older archive per scheduling pass.
      if(remaining>retainedTrendPaths.size()){remaining=SIZE_MAX;return;} // A refreshed directory may shrink.
      const String &candidate=retainedTrendPaths[--remaining];const auto sequence=trendArchiveSequence(candidate.c_str());if(sequence&&!hasRaw(sequence))path=candidate; // Ignore unrelated files.
    } // End next source.
    scheduled=current||path.length(); // The unlocked phase is admitted only from the existing scheduler.
  } // End scheduling.
  void retire(bool error,const char *stage="storage"){ // Optional preparation cannot stop raw logging or equipment control.
    if(error){++plotPreparationFailures;plotFailureStage=stage;plotFailureArchive=current?0:trendArchiveSequence(path.c_str());plotFailureOffset=current?livePlotHours.header.sourceBytes:(packing?rawOffset:archive.header.sourceBytes);} // Keep the actual failed source and byte.
    if(current){if(error)livePlotHours.failed=true;current=false;} // Retain an archive job when only live catch-up finishes.
    else{archive.reset();pack.reset();path="";cursor=rawOffset=0;sealed=packing=packingWindow=sealingPack=loadingPack=reusingPack=false;} // Release only this source's working state.
    if(!remaining)block.reset(); // Finished inventory does not retain a read buffer.
  } // End source lifecycle.
  bool unchangedSource(){ // Recheck the original before a staged result becomes visible.
    File in=solsticeLogStorage.openCurrentReadOnly(path.c_str());return in&&in.size()==size&&static_cast<uint32_t>(in.getLastWrite())==modified; // A changed source cannot inherit prior coverage.
  } // End immutable source check.
  void stepPacked(){ // Scan a long source once, reducing and publishing one bounded window at a time.
    if(loadingPack){ // Reuse checked metadata without opening original sample rows.
      if(!unchangedSource()){retire(true,"identity");return;}const int result=pack.loadSlice(); // Each directory turn is bounded to16KiB.
      if(result<0){if(reusingPack){++plotPreparationFailures;plotFailureStage="packed_directory";plotFailureArchive=trendArchiveSequence(path.c_str());plotFailureOffset=0;pack.reset();archive.reset();rawOffset=0;rawHash=2166136261U;loadingPack=reusingPack=false;return;}retire(true,"packed_directory");return;}if(result>0){const bool ok=publishPack();retire(!ok,ok?"none":"catalog_capacity");}return; // Never publish a partial directory.
    } // End existing packed reuse.
    if(packingWindow){ // Finish this window before reading the boundary row into the next reducer.
      const int result=pack.appendSlice(archive,cursor);if(result<0){retire(true,"packed_write");return;}if(!result)return; // Retain cursor after partial publication.
      archive.reset();cursor=0;packingWindow=false;if(rawOffset==size)sealingPack=true;return; // Release the old reducer before allocating another.
    } // End payload write.
    if(sealingPack){ // Seal only a complete unchanged raw source.
      if(!unchangedSource()){retire(true,"identity");return;}const int result=pack.sealSlice(rawHash);if(result<0){retire(true,"packed_seal");return;}if(!result)return; // Raw storage remains authoritative after an interrupted write.
      sealingPack=false;loadingPack=true;pack.directoryCursor=0;return; // Verify the final directory before catalog publication.
    } // End final seal.
    File input=solsticeLogStorage.openCurrentReadOnly(path.c_str());if(!input){retire(true,"read");return;} // No FAT handles survive this worker turn.
    const uint32_t end=input.size(),stamp=static_cast<uint32_t>(input.getLastWrite()); // Freeze identity before accepting any row.
    if(!packing){ // Consult complete existing work before starting a new reduction.
      File saved=solsticeLogStorage.metadataOpen(RecordedPlotHours::pathFor(path.c_str()).c_str(),FILE_READ,false);RecordedPlotHours::Header legacy; // Preserve unchanged single-window files.
      if(RecordedPlotHours::readHeader(saved,legacy,end,stamp,cadence)&&RecordedPlotHours::reusable(saved,legacy)){const bool ok=publish(legacy);retire(!ok,ok?"none":"catalog_capacity");return;}saved.close(); // No CSV replay for a verified legacy publication.
      if(!RecordedPlotHours::room())return;size=end;modified=stamp; // Leave the source queued while foreground work owns memory.
      if(pack.startLoad(path.c_str(),size,modified,cadence)){packing=true;loadingPack=reusingPack=true;return;} // A long sealed source needs metadata reads only; one corrupt cached directory is rebuilt from originals.
      if(!stamp){retire(true,"identity");return;}packing=true;rawOffset=0;rawHash=2166136261U; // Begin one sequential reduction without replacing a valid short-source layout.
    } // End source setup.
    if(end!=size||!stamp||stamp!=modified||rawOffset>size){retire(true,"identity");return;} // Reject a source replaced during conversion.
    if(!archive.table){if(!RecordedPlotHours::room())return;if(!archive.open(generation,cadence)){retire(true,"open");return;}} // Allocate only the current96hour window.
    constexpr size_t chunk=16384U;if(!block)block.reset(static_cast<uint8_t*>(heap_caps_malloc(chunk,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT))); // Keep input off internal RAM and task stacks.
    const size_t count=min(chunk,static_cast<size_t>(size-rawOffset));const bool finalBlock=rawOffset+count==size; // Do not read beyond the captured source.
    if(!block||!count||!input.seek(rawOffset)||input.read(block.get(),count)!=count){retire(true,"read");return;} // Preserve original byte boundaries on retry.
    const char *p=reinterpret_cast<const char*>(block.get()),*limit=p+count;bool boundary=false; // Only accepted complete rows advance the global cursor.
    while(p<limit){ // Stop at a window boundary without consuming its first new row.
      const char *nl=static_cast<const char*>(memchr(p,'\n',limit-p));if(!nl){if(finalBlock||p==reinterpret_cast<const char*>(block.get())){retire(true,"row");return;}break;} // Revisit only an unfinished suffix on the next read.
      const size_t bytes=nl-p;const bool heading=trendColumnHeading(rawOffset,p,bytes);archive.issue="row"; // Preserve headerless data and classify only this row\'s boundary result.
      if(!heading&&!archive.add(p,bytes)){if(archive.header.last&&(!strcmp(archive.issue,"duration")||!strcmp(archive.issue,"order"))){boundary=true;break;}retire(true,archive.issue);return;} // A later window is distinct from malformed or reversed data.
      archive.header.sourceHash=configurationBackupHash(archive.header.sourceHash,reinterpret_cast<const uint8_t*>(p),bytes+1);rawHash=configurationBackupHash(rawHash,reinterpret_cast<const uint8_t*>(p),bytes+1); // Bind both this window and the complete original source.
      archive.header.sourceBytes+=bytes+1;rawOffset+=bytes+1;p=nl+1;++plotPreparedRows; // Process each complete source row once.
    } // End bounded reduction.
    if(!boundary&&rawOffset<size)return;input.close(); // Yield to logging and foreground reads between chunks.
    if(!pack.raw.length()&&!boundary){if(!archive.prepareSave(modified)){retire(true,plotWriteIssue[0]?plotWriteIssue:"save");return;}sealed=true;packing=false;cursor=0;return;} // Short new sources retain the original single-window layout.
    if(!pack.raw.length()&&!pack.begin(path.c_str(),size,modified,cadence)){retire(true,"packed_open");return;} // Create the packed container only when another window is actually required.
    if(!archive.prepareSave(modified)){retire(true,plotWriteIssue[0]?plotWriteIssue:"save");return;}packingWindow=true;cursor=0; // Freeze this complete window before allocating the next one.
  } // End packed-source advancement.
  void step(){ // Run only with serialized storage ownership and controller state released.
    scheduled=false;if(generation!=solsticeLogStorage.historyGeneration()||!solsticeLogStorage.isMicroSd())return; // A changed card cannot continue old work.
    if(!current&&!sealed){stepPacked();return;} // Existing packed sources and new conversions share one owner.
    if(!current&&cursor){const int result=archive.saveSlice(path.c_str(),cursor);if(result){const bool ok=result>0&&publish(archive.header);retire(!ok,result<0?"write":ok?"none":"catalog_capacity");}return;} // Preserve the original zero-replay rotation handoff.
    auto &index=current?livePlotHours:archive;const char *raw=current?"/trends.csv":path.c_str(); // Keep normal live behavior and the old format unchanged.
    File input=solsticeLogStorage.openCurrentReadOnly(raw);if(!input){retire(!current);return;} // A new card may not yet have live samples.
    const uint32_t end=input.size(),stamp=current?0:static_cast<uint32_t>(input.getLastWrite()); // Read identity under the same storage guard.
    if(!current&&sealed){if(index.header.sourceBytes!=end||!stamp){retire(true,"identity");return;}size=end;modified=stamp;} // A handed-off reducer must cover the entire renamed file.
    if(!index.table){if(!index.open(generation,cadence)){retire(true,"open");return;}} // Retain the proven live reducer allocation.
    if(index.failed||(!current&&(end!=size||!stamp||stamp!=modified))||end<index.header.sourceBytes){retire(true,"identity");return;} // Do not certify a partly replayed source.
    if(end>index.header.sourceBytes){ // Catch up only the live suffix not already committed.
      constexpr size_t chunk=16384U;if(!block)block.reset(static_cast<uint8_t*>(heap_caps_malloc(chunk,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT))); // Reuse one external read buffer.
      const size_t count=min(chunk,static_cast<size_t>(end-index.header.sourceBytes));const bool finalBlock=index.header.sourceBytes+count==end; // Bound one worker turn.
      if(!block||!input.seek(index.header.sourceBytes)||input.read(block.get(),count)!=count){retire(true,"read");return;} // Keep original read failures distinct from parser issues.
      if(!index.consume(block.get(),count,finalBlock)){retire(true,index.issue);return;}if(!finalBlock)return; // A foreground graph can run before another chunk.
    } // End live replay.
    input.close();if(current){retire(false);return;} // Live appends continue from the complete prefix.
    if(!archive.header.bytes&&!archive.prepareSave(modified)){retire(true,plotWriteIssue[0]?plotWriteIssue:"save");return;} // Keep the unchanged legacy payload for a complete handoff.
    const int result=archive.saveSlice(path.c_str(),cursor);if(result){const bool ok=result>0&&publish(archive.header);retire(!ok,result<0?"write":ok?"none":"catalog_capacity");} // Publish only a finished checked sidecar.
  } // End worker step.
}; // No new task, peripheral owner or controller-state lock.

static RecordedPlotPreparation recordedPlotPreparation; // No new thread or SD owner.
static void sealRecordedPlot(const char *path,uint32_t generation,uint32_t size){ // Called only after a successful card rename.
  auto &job=recordedPlotPreparation;auto &live=livePlotHours; // Both actors hold the serialized storage guard.
  job.inventoried=false;job.remaining=SIZE_MAX;retainedTrendGeneration=0; // Reinspect the renamed recording even if its live reducer was partial.
  if(job.path.length()||!live.table||live.failed||live.generation!=generation||live.header.sourceBytes!=size){ // Never replace an archive already being prepared.
    live.reset();plotNeedsCatchup=true;return; // Preserve the in-flight archive and let inventory pick up the just-closed file.
  } // Only hand off an exact live prefix to an idle archive worker.
  job.archive=std::move(live);job.archive.generation=solsticeLogStorage.historyGeneration(); // Transfer bin ownership without copying the payload.
  job.path=path;job.cursor=0;job.sealed=true;job.current=true; // The next idle turn resumes with the new live file.
  live.reset(); // No new row may enter the sealed segment.
} // End archival handoff.
static void prepareRecordedPlots(){recordedPlotPreparation.step();} // Called after releasing controller state.
static uint32_t plotIndexFiles=0,plotIndexFrames=0,plotIndexBytes=0,plotScanFiles=0; // Separate reduced reads from mixed-log scans in Health.
static uint32_t preparedGraphPages=0,preparedGraphSources=0,preparedGraphBytes=0; // Count only completed selections, separately from background CSV work.
struct DashboardHistoryBlocks { // Serve prepared series directly, without a scanner job or cumulative previews.
  using Source=RecordedPlotPreparation::CatalogEntry; // Refer to trusted archive sequences only.
  using Block=TrendPlotReduction::Block; // Fixed, versioned little-endian rows.
  using Grid=TrendPlotReduction::Grid; // Daily and recent five-minute measurements.
  using Store=RecordedPlotHours; // Share the writer's metadata and bounds.
  static constexpr size_t capacity=65536; // Limit each response and release the storage guard before TCP.
  static Source live(){ // A content revision survives a reboot with identical measurements.
    const auto &h=livePlotHours.header;return {0,h.first,h.last,0,h.sourceBytes,h.sourceHash}; // Mutable rows always carry their exact prefix hash.
  } // End live revision.
  static bool ready(){ // Never advertise a stale, partly replayed tail.
    auto &p=recordedPlotPreparation;return p.generation&&p.generation==solsticeLogStorage.historyGeneration()&&!p.current&&!plotNeedsCatchup&&livePlotHours.table&&!livePlotHours.failed; // Require one completed live replay.
  } // End readiness.
  static uint16_t catalog(String &out,uint32_t cursor=0,uint32_t revision=0,bool paged=true){ // Page the immutable directory independently of chart selection.
    HistoryStorageGuard lock(600);if(!lock.acquired()){++plotReadBusy;return 503;}if(!ready()||cardMaintenanceBlocksWrites())return 503; // Protect metadata while leaving controller state released.
    const auto &p=recordedPlotPreparation;if(!paged&&p.ready.size()>256)return 426;if(!paged&&cursor)return 400;if(cursor>p.ready.size()||(cursor&&!revision))return 400;if(revision&&revision!=p.catalogRevision)return 409; // Never join pages from different directories.
    const bool complete=!p.remaining&&!p.path.length()&&p.completeArchives==retainedTrendPaths.size(); // Count raw archives rather than their virtual windows.
    const size_t end=paged?min(p.ready.size(),size_t(cursor)+64U):p.ready.size();out="{\"version\":1,\"complete\":";out+=complete?"true":"false"; // Keep the existing catalog representation.
    out+=",\"revision\":"+String(p.catalogRevision)+",\"sources\":[";bool comma=false; // Bind the next page to these immutable entries.
    auto add=[&](const Source &part){if(comma)out+=',';comma=true;out+="["+String(part.sequence)+","+String(part.start)+","+String(part.end)+","+String(part.revision)+"]";}; // Opaque IDs remain exact JavaScript integers.
    if(!cursor&&livePlotHours.header.first)add(live());for(size_t i=cursor;i<end;++i)add(p.ready[i]); // The live prefix appears only on the first page.
    out+="],\"next_cursor\":";out+=end<p.ready.size()?String(static_cast<uint32_t>(end)):String("null");out+="}";return 200; // Every page advances or explicitly finishes.
  } // End paged snapshot directory.
  static uint16_t read(const String &pairs,const String &segments,uint32_t step,uint8_t *dst,size_t &used,unsigned &served){ // Return complete segments only.
    std::vector<TrendSelection> selection;String error;used=0;served=0; // Parse outside the shared storage lock.
    if(!dst||!segments.length()||segments.length()>768||(step!=300&&step!=3600&&step!=86400)||!parseTrendHistoryPairs(pairs,selection,error,TREND_FULL_RESOLUTION_MAX_METRICS)||selection.empty())return 400; // Reject unsupported shapes before reading metadata.
    HistoryStorageGuard lock(600);if(!lock.acquired()){++plotReadBusy;return 503;}if(!ready()||cardMaintenanceBlocksWrites()||settingsStoragePriority())return 503; // Give writes priority.
    const auto started=millis();const char *p=segments.c_str(); // Stop between sources at a short time budget.
    while(*p&&served<24){ // Limit worst-case file operations even on an empty series.
      char *end=nullptr;if(*p<'0'||*p>'9')return 400;const uint64_t seq=strtoull(p,&end,10);if(p==end||*end!=':'||seq>((1ULL<<53)-1))return 400;p=end+1; // Preserve every exact opaque ID without 32-bit truncation.
      if(*p<'0'||*p>'9')return 400;const uint64_t hash=strtoull(p,&end,10);if(p==end||hash>UINT32_MAX||(*end&&*end!=','))return 400;p=*end?end+1:end; // Validate the complete decimal revision before lookup.
      auto part=live();if(seq)for(const auto &item:recordedPlotPreparation.ready)if(item.sequence==seq){part=item;break;} // Require membership in the current validated set.
      if(part.sequence!=seq||part.revision!=hash)return 409; // The browser must renew the manifest.
      size_t checkpoint=used;auto status=append(part,step,selection,dst,used,served); // A reply never splits one source's checksum domain.
      if(status){used=checkpoint;if(status==413&&served)break;return status;} // Retry smaller series groups when necessary.
      ++served;if(millis()-started>=70U||settingsStoragePriority())break; // Release the card for sampling and commands.
    } // End page.
    return served?200:400; // Always advance a successful request.
  } // End block admission.
  static uint16_t append(const Source &part,uint32_t step,const std::vector<TrendSelection> &selection,uint8_t *dst,size_t &used,unsigned index){ // Read only the chosen series and level.
    File in;Store::Header h=livePlotHours.header;auto *entries=livePlotHours.table->entries; // Borrow live data only while holding the storage guard.
    std::unique_ptr<uint8_t,decltype(&free)> directory(nullptr,&free),scratch(nullptr,&free); // Keep temporary arrays out of internal RAM.
    if(part.sequence){ // Archive names are reconstructed from the verified catalog.
      char path[40];snprintf(path,sizeof(path),"/archive-%010lu-trends.plot",static_cast<unsigned long>(part.rawSequence)); // Only the validated raw archive determines the filename.
      in=solsticeLogStorage.metadataOpen(path,FILE_READ,false); // A direct lookup never opens the original CSV.
      if(part.extent){RecordedPlotPack::Header outer;if(!RecordedPlotPack::readHeader(in,outer,part.rawBytes,part.stamp,recordedPlotPreparation.cadence)||outer.checksum!=part.packRevision)return 409;} // Bind a virtual window to the sealed complete original source.
      if(!Store::readHeader(in,h,part.bytes,part.stamp,recordedPlotPreparation.cadence,part.base,part.extent)||h.checksum!=part.revision)return 409; // Verify the inner identity, checked extent and cadence.
      const size_t bytes=h.count*sizeof(Store::Entry);directory.reset(static_cast<uint8_t *>(ps_malloc(bytes)));if(!directory)return 503; // Allocate only the measured directory.
      if(in.read(directory.get(),bytes)!=bytes||Store::hash(directory.get(),bytes)!=h.directoryHash)return 409; // Check the selected offsets before seeking.
      entries=reinterpret_cast<Store::Entry *>(directory.get()); // Directory remains alive for the entire source.
    } // End immutable source open.
    for(size_t i=0;i<selection.size();++i){ // Emit pair ordinals rather than duplicating text on each point.
      size_t k=0;for(;k<h.count;++k){const auto &e=entries[k];if(!memchr(e.device,0,sizeof(e.device))||!memchr(e.metric,0,sizeof(e.metric)))return 409;if(selection[i].device==e.device&&selection[i].metric==e.metric)break;} // Compare checked, terminated names only.
      if(k==h.count)continue;const auto &e=entries[k]; // Missing measurements remain empty.
      TrendPlotReduction stored;const auto &series=part.sequence?stored:livePlotHours.table->values[k].hours; // Each temporary holds at most one restored series.
      const char *unit=part.sequence?e.unit:livePlotHours.table->values[k].hours.unitData(); // Units come from the recorded data.
      if(!memchr(unit,0,16))return 409; // Do not read an unbounded unit.
      if(used+20>capacity)return 413;const auto tag=used;used+=20; // Prefix each section with source, pair, row count and source unit.
      dst[tag]=index;dst[tag+1]=i;memcpy(dst+tag+4,unit,16); // Up to 24 sources and 16 pairs per request.
      auto emit=[&](const Block &row){if(!row.count)return true;if(used+sizeof(row)>capacity)return false;memcpy(dst+used,&row,sizeof(row));used+=sizeof(row);return true;}; // Compact away empty slots.
      const bool digital=!strcmp(unit,"bool")||!strcmp(unit,"cycles")||!strcmp(unit,"flags"); // Keep discrete intervals and exact transition timestamps.
      if(part.sequence&&(e.offset>h.bytes||e.bytes>h.bytes-e.offset||e.gridBytes>h.bytes-e.offset-e.bytes))return 409; // Never read beyond the validated file.
      if(step==3600||digital||!strcmp(e.metric,"heater_power")){ // The hourly records also carry split intervals.
        if(part.sequence){ // Restore only this measurement.
          if(e.overflow){++plotStateRejects;return 422;}if(!stored.hours(h.first,h.last,1,h.cadence))return 503; // Require original detail if the transition list overflowed.
          if(e.bytes!=stored.length()&&!stored.hours(h.first,Store::horizon(h.first),1,h.cadence))return 503; // Segmented hours use the original allocation geometry.
          if(!stored.restoreLength(e.bytes)||!in.seek(part.base+e.offset)||in.read(stored.bytes(),e.bytes)!=e.bytes||Store::hash(stored.bytes(),e.bytes)!=e.checksum)return 409; // Detect truncation or corrupted summaries.
        } // End selected archive read.
        if(!series.emitHours(emit)){if(series.transitionOverflow)++plotStateRejects;return series.transitionOverflow?422:413;} // No unverified prefix is cached.
      }else{ // Continuous measurements use the stored, fixed-resolution arrays.
        const bool fine=step==300;const size_t count=fine?Grid::minutes:Grid::days,bytes=count*sizeof(Block); // Daily overview stays small even on a phone.
        const Block *rows=nullptr; // No raw chart calculation happens in this handler.
        if(part.sequence&&e.gridBytes){ // Retrieve one contiguous data region.
          if(e.gridBytes!=sizeof(Grid))return 409; // Reject older layouts.
          if(!scratch)scratch.reset(static_cast<uint8_t *>(ps_malloc(bytes)));if(!scratch)return 503; // Reuse across all matching pairs.
          if(!in.seek(part.base+e.offset+e.bytes+(fine?offsetof(Grid,five):0))||in.read(scratch.get(),bytes)!=bytes||Store::hash(scratch.get(),bytes)!=(fine?e.fiveHash:e.dayHash))return 409; // Per-tier validation.
          rows=reinterpret_cast<const Block *>(scratch.get()); // Scratch space remains valid until the next pair.
        }else if(!part.sequence&&series.grid)rows=fine?series.grid->five:series.grid->day; // Live memory belongs to the logger.
        if(rows)for(size_t j=0;j<count;++j)if(!emit(rows[j]))return 413; // Sort by timestamp in the browser after ring wrap.
      } // End selected tier.
      const size_t count=(used-tag-20)/sizeof(Block);dst[tag+2]=count&255U;dst[tag+3]=count>>8; // Little-endian record count.
    } // End selected measurements.
    return 0; // Checked block complete.
  } // End direct reader.
}; // Existing History worker retains ownership of writes and archive preparation.
struct IndexedPlotReader { // One cursor belongs to the existing serialized History scanner.
  RecordedPlotHours::Window coverage;RecordedPlotHours *afterLeading=nullptr; // Only keep a pending merge while the first raw edge runs.
  bool applyHours(TrendHistoryPath &path,RecordedPlotHours &hours){ // Merge complete hours after the earlier raw readings.
    if(hours.generation!=trendHistoryScanner.generation||hours.failed||!hours.merge(trendHistoryScanner.plot,plotHourRows,coverage)){invalid=true;return false;} // A changed source may never mix with a partly rendered chart.
    ++plotHourHits;path.startBytes=coverage.end;path.endBytes=coverage.upper;path.headerRequired=false; // Leave only the final partial hour.
    return true; // A zero-length suffix needs no scan.
  } // End chronological replay.
  RecordedPlotHours summary; // Reuse one verified hourly record per complete source segment.
  TrendFastSession plan; // Use the existing range and measurement selector without reserving an HTTP session.
  static constexpr size_t blockBytes=16384U; // Read one contiguous compressed run at a time.
  struct Scratch { tinfl_decompressor decoder; uint8_t raw[TREND_IDENTITY_MAX_RAW_BYTES]; uint8_t block[blockBytes]; }; // Keep decompression off the task stack.
  std::unique_ptr<Scratch,decltype(&free)> scratch{nullptr,&free}; // Release with the scan on failure or cancellation.
  File input;uint32_t nextOffset=0;bool invalid=false; // Keep the current segment open between slices.
  size_t position=0,available=0; // Track unread compressed bytes between cooperative service calls.
  bool active=false; // A verified empty selection can skip a whole file.
  void reset(){ // Release cached pointers before a change of file or generation.
    if(input)input.close();nextOffset=0;invalid=false; // Release the segment on completion and cancellation.
    coverage={};afterLeading=nullptr;summary.reset();clearTrendFastSession(plan);scratch.reset();position=available=0;active=false; // Never use an old index after cancellation.
  } // Finish cursor disposal.
  void finish(){reset();} // Foreground graphs never calculate or publish archive indexes.
  bool begin(TrendHistoryPath &path,TrendHistoryJob &job,uint32_t modified){ // Select only frames intersecting this graph.
    reset(); // The last file is already complete.
    const bool archive=trendArchiveSequence(path.path)!=0; // The growing segment has a resident summary.
    if(job.plotMode&&trendHistoryScanner.plot.acceptsHours()){ // Use the prepared index for every aligned chart, including dense 24-hour selections.
      auto &hours=archive?summary:livePlotHours; // Resolve selection-independent measurements before opening compressed frames.
      const bool ready=archive?summary.read(path.path,path.endBytes,modified,job):(!strcmp(path.path,"/trends.csv")&&hours.table&&!hours.failed&&hours.generation==trendHistoryScanner.generation&&hours.header.sourceBytes<=path.endBytes); // Verify the prefix and card.
      if(ready&&hours.header.sourceBytes==path.endBytes&&hours.window(job,coverage,!archive)){ // Bound the two partial hours separately.
        if(coverage.lower<coverage.begin){ // Keep the original order for state changes across an hour boundary.
          afterLeading=&hours;path.startBytes=coverage.lower;path.endBytes=coverage.begin;path.headerRequired=false;return true; // The ordinary line reader consumes this short edge.
        } // No leading samples must be merged after the interior.
        applyHours(path,hours);active=true;return true; // Finish the scan or resume on the final raw edge.
      } // End verified summary.
      summary.reset();++plotHourMisses; // Release selected buffers before opening an original segment.
    } // End summary lookup.
    auto found=std::find_if(trendFastHistoryReady.begin(),trendFastHistoryReady.end(),[&](const TrendFastHistoryReady &item){return item.path==path.path&&item.generation==trendHistoryScanner.generation;}); // Exact frame directory for boundary files.
    const bool cold=found==trendFastHistoryReady.end(); // Closed files can load a single directory.
    if(cold?!archive:(!found->sourceBytes||found->sourceBytes>path.endBytes))return false; // The original scanner owns unindexed data.
    plan.frames=static_cast<TrendFastFrameReference *>(ps_malloc(sizeof(TrendFastFrameReference)*TREND_FAST_MAX_FRAMES)); // Use the same bounded directory plan as source exports.
    scratch.reset(static_cast<Scratch *>(ps_malloc(sizeof(Scratch)))); // Reserve the decoder before accepting any rows.
    if(!plan.frames||!scratch){reset();return false;} // Do not commit to an incomplete selection.
    plan.generation=trendHistoryScanner.generation;plan.fromEpoch=job.fromEpoch;plan.toEpoch=job.toEpoch; // Capture the immutable display window.
    plan.pairs.swap(trendHistoryScanner.selections); // Borrow the validated request without duplicating devices or strings.
    const bool ok=cold?selectClosedTrendFrames(plan,String(path.path)):appendTrendFastSessionSegment(plan,*found); // Validate the payload and seal against this file.
    plan.pairs.swap(trendHistoryScanner.selections); // Restore the existing reducer's series order.
    if(!ok){reset();return false;} // No graph values have been added at this point.
    path.startBytes=cold?path.endBytes:found->sourceBytes;path.headerRequired=false; // Resume the normal reader after the sealed prefix only.
    ++plotIndexFiles;active=true;return true; // Even a file with no matches is covered.
  } // Finish preparing one verified file.
  bool refill(){ // Group adjacent payloads into a single bounded SD read.
    const auto &first=plan.frames[plan.cursor];size_t span=first.length; // All entries refer to this segment.
    if(!span||span>blockBytes||plan.segments.empty())return false; // Reject impossible directory extents.
    for(size_t i=plan.cursor+1;i<plan.count;++i){const auto &entry=plan.frames[i];if(entry.offset!=first.offset+span||entry.length>blockBytes-span)break;span+=entry.length;} // Never cross an unselected series.
    const uint32_t start=micros(); // Attribute the entire physical read to storage.
    if(!input)input=solsticeLogStorage.metadataOpen(plan.segments[0].c_str(),FILE_READ,false); // Open each segment once.
    bool ok=input&&(first.offset==nextOffset||input.seek(first.offset))&&input.read(scratch->block,span)==span; // Seek only across unselected metrics.
    if(ok)nextOffset=first.offset+span; // Adjacent reads continue at the current cursor.
    ++historyReadCalls;historyReadWaitUs+=micros()-start; // Record storage wait separately from reduction.
    if(!ok)return false; // A truncated payload cannot produce a complete chart.
    position=0;available=span;plotIndexBytes+=span;return true; // Resume decoding from the new run.
  } // End a coalesced card read.
  bool reduce(TrendHistoryJob &job){ // Validate and process one independently compressed measurement frame.
    if(position==available&&!refill())return false; // Refill only when necessary.
    TrendIdentityFrameView frame; // Borrow validated input bytes for this call.
    if(!parseTrendIdentityFrame(scratch->block+position,available-position,frame)||frame.frameBytes!=plan.frames[plan.cursor].length)return false; // Verify size and compressed checksum.
    auto *series=findTrendHistorySelection(reinterpret_cast<const char *>(frame.device),frame.deviceBytes,reinterpret_cast<const char *>(frame.metric),frame.metricBytes); // Resolve the exact series once for all samples.
    if(!series)return false; // Never publish a different measurement.
    const size_t index=size_t(series-trendHistoryScanner.selections.data()); // Preserve the requested panel order.
    size_t input=frame.compressedBytes,output=sizeof(scratch->raw);tinfl_init(&scratch->decoder); // Reset the ROM zlib decoder for every record block.
    auto status=tinfl_decompress(&scratch->decoder,frame.compressed,&input,scratch->raw,scratch->raw,&output,TINFL_FLAG_PARSE_ZLIB_HEADER|TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF); // Inflate only selected samples.
    if(status!=TINFL_STATUS_DONE||input!=frame.compressedBytes||!verifyTrendIdentityRawPayload(frame,scratch->raw,output))return false; // Reject partial or damaged decompression.
    const char *row=reinterpret_cast<const char *>(scratch->raw),*end=row+output; // Restrict parsing to the checked raw extent.
    while(row<end){ // Encoded frames contain complete newline-delimited records.
      const char *nl=static_cast<const char *>(memchr(row,'\n',end-row));if(!nl)return false; // Refuse a torn row.
      uint32_t epoch=0;const char *p=row; // Decode time before parsing any numeric measurement.
      for(;p<nl&&*p>='0'&&*p<='9';++p){if(epoch>(UINT32_MAX-uint32_t(*p-'0'))/10U)return false;epoch=epoch*10U+uint32_t(*p-'0');} // Do not wrap invalid seconds.
      if(p==row||p>=nl||*p!=',')return false; // Only indexed measurement rows are expected here.
      if(epoch>=job.fromEpoch&&epoch<=job.toEpoch&&!trendHistoryScanner.plot.retain(index,row,nl-row,epoch,series->device.c_str(),series->metric.c_str()))return false; // Decode the CSV only once for both resolutions.
      ++historyRowsScanned;row=nl+1; // Count actual parsed records rather than all intervening log entries.
    } // Finish this exact identity.
    job.scannedRows=historyRowsScanned;position+=frame.frameBytes;++plan.cursor;++plotIndexFrames;return true; // Resume only after the entire block validates.
  } // End one cooperative reduction.
}; // The worker has one active graph at a time.
static IndexedPlotReader indexedPlot; // Never expose worker cursors to browser sessions.
static void resetIndexedPlot(){indexedPlot.reset();} // Release on normal finish, expiry, generation rollover and cancellation.

static bool snapshotTrendHistoryFile(const char *path, bool required) {
  if (!trendHistoryPathExists(path)) return !required;
  File source = openTrendHistoryFile(path);
  if (!source) return false;
  const uint32_t endBytes = trendHistoryFileSize(source);
  const uint32_t modified=(trendHistoryScanner.fullBatteryWeek||trendHistoryJobs[trendHistoryScanner.jobIndex].plotMode!=0)?static_cast<uint32_t>(source.getLastWrite()):0; // Read the timestamp from the already-open file.
  uint32_t firstEpoch=0; // A legacy index may have excluded the first reading as if it were a heading.
  if (trendArchiveSequence(path) && endBytes>=16) { // Inspect the open archive once without allocating another reader.
    char prefix[17]={}; if (source.read(reinterpret_cast<uint8_t *>(prefix),16)!=16) { closeTrendHistoryFile(source); return false; } // Do not trust an incomplete prefix.
    char *end=nullptr; unsigned long epoch=strtoul(prefix,&end,10); // Timestamp is the first CSV field.
    if (end!=prefix && *end==',' && epoch<=UINT32_MAX) firstEpoch=epoch; // Normal column headings stay at zero.
  }
  if (!strcmp(path, "/trends.csv")) trendHistoryScanner.cacheCurrentEnd = endBytes;
  closeTrendHistoryFile(source);
  if (!addTrendHistoryPath(path, endBytes)) return false;
  TrendHistoryPath &snapshot = trendHistoryScanner.activePath;
  auto &query=trendHistoryJobs[trendHistoryScanner.jobIndex]; // Both equipment and Trends select the same bounded display mode.
  if(query.plotMode&&trendHistoryScanner.microSd){ // Exact zoom and export retain their full data contract.
    if(indexedPlot.begin(snapshot,query,modified))return true; // The directory already excludes out-of-window frames.
    ++plotScanFiles; // Count only files still waiting for the prepared index.
  } // Keep the ordinary range reader for unprepared card data.
  snapshot.firstRecordedEpoch=firstEpoch; // Include the leading measurement in old block bounds.
  const TrendHistoryIndexStatus indexStatus = readTrendHistoryIndex(path, endBytes,
      trendHistoryJobs[trendHistoryScanner.jobIndex].fromEpoch,
      (trendHistoryScanner.cacheBuilding || trendHistoryScanner.fullBatteryWeek) ? 0 : trendHistoryJobs[trendHistoryScanner.jobIndex].toEpoch, snapshot, true);
  if(trendHistoryScanner.batteryDays.levelsOnly()){ // A corrupt index never authorizes a partial level scan.
    if(indexStatus!=TrendHistoryIndexStatus::VALID)trendHistoryScanner.indexEntries.clear(); // Rebuild against the original rows.
    else if(!snapshot.skip)snapshot.skip=!selectBatteryLevelBlock(); // Skip sealed blocks only when all its dates are covered.
  } // Other requests retain continuous ranges.
  if(trendHistoryScanner.fullBatteryWeek&&!snapshot.skip)trendHistoryScanner.positions.observe(trendArchiveSequence(path),endBytes,modified); // Missing range indexes still contribute full files.
  if (indexStatus == TrendHistoryIndexStatus::MISSING || indexStatus == TrendHistoryIndexStatus::INVALID) {
    if (indexStatus == TrendHistoryIndexStatus::MISSING) ++historyIndexMisses;
    snapshot.startBytes = 0; snapshot.endBytes = endBytes; snapshot.headerRequired = true;
    snapshot.indexUsed = false; snapshot.indexBackfill = true; snapshot.skip = false;
  }
  return true;
}

static void accountTrendHistoryReader() {
  if (!trendHistoryReader) return;
  const uint32_t readWaitUs = trendHistoryReader->readWaitUs();
  const uint32_t readCalls = trendHistoryReader->readCalls();
  historyReadWaitUs += readWaitUs - trendHistoryScanner.accountedReadWaitUs;
  historyReadCalls += readCalls - trendHistoryScanner.accountedReadCalls;
  trendHistoryScanner.accountedReadWaitUs = readWaitUs;
  trendHistoryScanner.accountedReadCalls = readCalls;
}

static void openTrendHistoryDirectRead(const char *path, uint32_t offset) {
  historyReadDirect = false;
  if (!trendHistoryScanner.microSd) return;
  char nativePath[80];
  snprintf(nativePath, sizeof(nativePath), "/sdcard%s", path);
  trendHistoryDirectDescriptor = ::open(nativePath, O_RDONLY);
  if (trendHistoryDirectDescriptor < 0) return; // The positioned File remains the safe fallback.
  if (::lseek(trendHistoryDirectDescriptor, offset, SEEK_SET) != static_cast<off_t>(offset)) {
    ::close(trendHistoryDirectDescriptor); trendHistoryDirectDescriptor = -1; return;
  }
  historyReadDirect = true;
}

static bool openTrendHistoryPath() {
  closeTrendHistoryReader();
  if (!trendHistoryScanner.hasActivePath) return false;
  const TrendHistoryPath &path = trendHistoryScanner.activePath;
  trendHistoryFile = openTrendHistoryFile(path.path);
  if (!trendHistoryFile) return false;
  if (!seekTrendHistoryFile(trendHistoryFile, path.startBytes)) { closeTrendHistoryFileHandle(); return false; }
  openTrendHistoryDirectRead(path.path, path.startBytes);
  ::new (static_cast<void *>(trendHistoryReaderStorage))
      HistoryLineReader(trendHistoryFile, true, path.endBytes, TREND_HISTORY_MAX_ROW_BYTES, path.startBytes, &trendHistoryDirectDescriptor);
  trendHistoryReader = reinterpret_cast<HistoryLineReader *>(trendHistoryReaderStorage);
  trendHistoryScanner.fileOpen = true;
  trendHistoryScanner.logicalCursor = path.startBytes;
  trendHistoryScanner.accountedReadWaitUs = 0; trendHistoryScanner.accountedReadCalls = 0;
  if (path.indexBackfill) {
    resetTrendHistoryIndexBuilder();
    trendHistoryScanner.indexBackfillActive = true;
    trendHistoryScanner.indexBackfillStartedMs = millis();
  } else {
    trendHistoryScanner.indexBackfillActive = false;
  }
  return true;
}

static bool reopenTrendHistoryFileAtPrefetchEnd() {
  if (!trendHistoryReader || trendHistoryScanner.fileOpen || !trendHistoryScanner.hasActivePath) return true;
  trendHistoryFile = openTrendHistoryFile(trendHistoryScanner.activePath.path);
  if (!trendHistoryFile) return false;
  if (trendHistoryFileSize(trendHistoryFile) < trendHistoryScanner.activePath.endBytes ||
      !seekTrendHistoryFile(trendHistoryFile, static_cast<uint32_t>(trendHistoryReader->physicalBytesRead()))) {
    closeTrendHistoryFileHandle(); return false;
  }
  openTrendHistoryDirectRead(trendHistoryScanner.activePath.path,
      static_cast<uint32_t>(trendHistoryReader->physicalBytesRead()));
  trendHistoryScanner.fileOpen = true;
  return true;
}

static void completeTrendHistoryPath() {
  const TrendHistoryPath completed = trendHistoryScanner.activePath;
  if (trendHistoryReader) {
    const uint64_t cursor = trendHistoryReader->physicalBytesRead();
    if (cursor > completed.startBytes) historyIndexBytesScanned += cursor - completed.startBytes;
  }
  accountTrendHistoryReader();
  closeTrendHistoryReader(); // Release the completed range before seeking another block.
  if(indexedPlot.afterLeading){ // The first partial hour has been consumed in timestamp order.
    auto &path=trendHistoryScanner.activePath;auto *hours=indexedPlot.afterLeading;indexedPlot.afterLeading=nullptr; // This completion can advance at most once.
    if(!indexedPlot.applyHours(path,*hours)){setTrendHistoryFailure(trendHistoryJobs[trendHistoryScanner.jobIndex],"Incompatible chart summary");return;} // Discard a failed merge.
    indexedPlot.finish();if(path.startBytes<path.endBytes)return; // Continue with the trailing partial hour only.
  } // End summary continuation.
  if(trendHistoryScanner.batteryDays.levelsOnly()&&completed.indexUsed&&selectBatteryLevelBlock())return; // Yield between non-contiguous ranges of one file.
  if (trendHistoryScanner.indexBackfillActive) {
    publishTrendHistoryIndex(completed);
    trendHistoryScanner.indexBackfillActive = false;
  }
  resetTrendHistoryIndexBuilder();
  trendHistoryScanner.hasActivePath = false;
  trendHistoryScanner.headerSkipped = false;
  ++trendHistoryScanner.filesScanned;
  trendHistoryScanner.phase = trendHistoryScanner.cacheTail ? TrendHistoryPhase::CACHED : TrendHistoryPhase::LISTING;
}

static void prepareTrendHistorySelections(TrendHistoryJob &job) {
  trendHistoryScanner.selections.clear();
  trendHistoryScanner.metricIndex.clear(); // Rebuild the index for this request's selected metrics.
  int start = 0;
  if (job.grouped) while (start < static_cast<int>(job.pairSpec.length()) && trendHistoryScanner.selections.size() < (job.exact ? TREND_FULL_RESOLUTION_MAX_METRICS : TREND_HISTORY_MAX_METRICS)) { // Decode each validated device and metric pair once.
    int end = job.pairSpec.indexOf('\n', start); if (end < 0) end = job.pairSpec.length(); // Locate the next bounded pair record.
    const String item = job.pairSpec.substring(start, end); const int separator = item.indexOf('\t'); // Separate its device and metric fields.
    if (separator > 0) { TrendSelection selection; selection.device = item.substring(0, separator); selection.metric = item.substring(separator + 1); trendHistoryScanner.selections.push_back(std::move(selection)); } // Assign an independent sampler to the exact pair.
    start = end + 1; // Advance to the following pair.
  }
  start = 0; // Start legacy single-device metric parsing from the beginning.
  while (!job.grouped && start < static_cast<int>(job.metrics.length()) && trendHistoryScanner.selections.size() < TREND_HISTORY_MAX_METRICS) {
    int end = job.metrics.indexOf(',', start); if (end < 0) end = job.metrics.length();
    String name = job.metrics.substring(start, end); name.trim();
    if (name.length() && std::none_of(trendHistoryScanner.selections.begin(), trendHistoryScanner.selections.end(),
        [&](const TrendSelection &item) { return item.metric == name; })) {
      TrendSelection selection; selection.device = job.deviceId; selection.metric = name; trendHistoryScanner.selections.push_back(selection);
    }
    start = end + 1;
  }
  const size_t pointBudget = max(static_cast<size_t>(150), TREND_HISTORY_PREFERRED_TOTAL_POINTS /
      max(static_cast<size_t>(1), trendHistoryScanner.selections.size()));
  if (job.preserveDeviceDensity && !job.exact) { // Recheck available memory when the queued request actually starts.
    size_t points = 0; for (const TrendSelection &series : trendHistoryScanner.selections) { size_t count = 0; for (const TrendSelection &other : trendHistoryScanner.selections) if (other.device == series.device) ++count; points += max(static_cast<size_t>(150), TREND_HISTORY_PREFERRED_TOTAL_POINTS / max(static_cast<size_t>(1), count)); } // Bound the complete retained per-device sample allocation.
    if (ESP.getFreePsram() < 2ULL * points * (TREND_ROW_PSRAM_RESERVE + sizeof(TrendPoint))) { setTrendHistoryFailure(job, "Combined History needs more memory; retry each device separately"); return; } // Fail safely so the UI can retry separate device requests.
  }
  for (TrendSelection &series : trendHistoryScanner.selections) {
    size_t sameDeviceCount = 0; if (job.preserveDeviceDensity) for (const TrendSelection &other : trendHistoryScanner.selections) if (other.device == series.device) ++sameDeviceCount; // Count only this device's selected metrics for its original density.
    series.pointBudget = job.preserveDeviceDensity ? max(static_cast<size_t>(150), TREND_HISTORY_PREFERRED_TOTAL_POINTS / max(static_cast<size_t>(1), sameDeviceCount)) : pointBudget; // Keep legacy group budgets unchanged and retain individual-device detail when requested.
    if (job.exact) continue; // Exact pages need identities, not a retained-row reservoir.
    series.randomState = trendSelectionSeed(series.device, series.metric);
    series.firstRow.reserve(TREND_ROW_PSRAM_RESERVE);
    series.lastRow.reserve(TREND_ROW_PSRAM_RESERVE);
    series.samples.reserve(series.pointBudget > 2 ? series.pointBudget - 2 : 0); // Allocate the same number of interior samples selected for this series.
  }
  trendHistoryScanner.metricIndex.reserve(trendHistoryScanner.selections.size()); // Bound the lookup to the requested metrics.
  for (size_t index = 0; index < trendHistoryScanner.selections.size(); ++index) { // Preserve each selection's original response position.
    TrendMetricLookupEntry entry; // Construct a lookup without duplicating sampling state.
    entry.device = trendHistoryScanner.selections[index].device; // Copy the exact device key used by retained rows.
    entry.metric = trendHistoryScanner.selections[index].metric; // Copy the metric name used by retained rows.
    entry.selectionIndex = index; // Retain the original selection index.
    trendHistoryScanner.metricIndex.push_back(std::move(entry)); // Add the metric to the bounded lookup.
  }
  std::sort(trendHistoryScanner.metricIndex.begin(), trendHistoryScanner.metricIndex.end(), // Sort lookup entries while leaving response order unchanged.
      [](const TrendMetricLookupEntry &left, const TrendMetricLookupEntry &right) { return left.metric.compareTo(right.metric) < 0; }); // Use the same case-sensitive ordering as the retained metric names.
}

static int compareTrendMetricText(const String &expected, const char *actual, size_t actualLength) { // Compare retained metric bytes without allocating another String.
  const size_t common = min(static_cast<size_t>(expected.length()), actualLength); // Compare only the shared prefix.
  const int prefix = common ? memcmp(expected.c_str(), actual, common) : 0; // Keep the existing case-sensitive metric order.
  if (prefix) return prefix; // Stop at the first differing byte.
  return expected.length() < actualLength ? -1 : expected.length() > actualLength ? 1 : 0; // Break matching prefixes by length.
}
static TrendSelection *findTrendHistorySelection(const char *device, size_t deviceLength, const char *metric, size_t metricLength) { // Find exact pairs without mixing same-name metrics.
  size_t lower = 0, upper = trendHistoryScanner.metricIndex.size(); // Search the existing sorted metric index.
  while (lower < upper) { const size_t middle = lower + (upper - lower) / 2; if (compareTrendMetricText(trendHistoryScanner.metricIndex[middle].metric, metric, metricLength) < 0) lower = middle + 1; else upper = middle; } // Find the first matching metric in logarithmic time.
  for (; lower < trendHistoryScanner.metricIndex.size(); ++lower) { // Inspect only entries sharing that exact metric.
    TrendMetricLookupEntry &entry = trendHistoryScanner.metricIndex[lower]; // Preserve the original sampler associated with this pair.
    if (compareTrendMetricText(entry.metric, metric, metricLength) != 0) break; // Stop as soon as the sorted metric changes.
    if (!entry.device.length() || (entry.device.length() == deviceLength && !memcmp(entry.device.c_str(), device, deviceLength))) return &trendHistoryScanner.selections[entry.selectionIndex]; // Retain legacy wildcard requests and exact grouped identity.
  }
  return nullptr; // An unrequested device or metric has no matching sampler.
}

#include "BatteryWeek.h" // Retain exact daily representatives with an append-only cursor.
static void finishTrendHistoryScan(); // Reuse normal serialization for prepared dates.
static void beginTrendHistoryJob(size_t index) {
  TrendHistoryJob &job = trendHistoryJobs[index];
  resetTrendHistoryScanner();
  trendHistoryScanner.active = true; trendHistoryScanner.jobIndex = index;
  trendHistoryScanner.startedMs = millis(); trendHistoryScanner.lastServiceMs = trendHistoryScanner.startedMs;
  trendHistoryScanner.generation = solsticeLogStorage.historyGeneration();
  trendHistoryScanner.microSd = solsticeLogStorage.isMicroSd();
  trendHistoryScanner.phase = TrendHistoryPhase::LISTING;
  trendHistoryScanner.archiveSequenceLimit = logArchiveSequence;
  job.state = TrendHistoryJobState::SCANNING; job.scannedRows = 0;
  if(job.plotMode){job.previewRows=job.previewMs=0;plotIndexFiles=plotIndexFrames=plotIndexBytes=plotScanFiles=0;plotHourHits=plotHourRows=plotHourMisses=0;} // Report the most recent plot separately from daily and export work.
  historyRowsScanned = 0; historyReadWaitUs = 0; historyReadCalls = 0; historySerializeMs = 0; historyLastPoints = 0;
  historyFileOpenCalls = 0; historyFileSeekCalls = 0; historyFileCloseCalls = 0; historyMetadataUs = 0;
  historyServiceUs = 0; historyProcessingUs = 0; historyServiceGapMs = 0; historyMaximumServiceGapMs = 0;
  historyIndexHits = 0; historyIndexMisses = 0; historyIndexInvalid = 0; historyIndexFilesSkipped = 0;
  historyIndexBlocksMatched = 0; historyIndexBytesSkipped = 0; historyIndexBytesScanned = 0;
  historyIndexBackfillFiles = 0; historyIndexBackfillMs = 0; historyIndexBackfillBlocks = 0;
  if (!job.batteryDays) trendHistoryScanner.indexEntries.reserve(256); // Allocate week backfill entries only if an index actually needs repair.
  if (job.exact) {
    job.result = "";
    if (!job.result.reserve(job.batteryDays?DailyBatteryTrendRows::maximumBytes:job.plotMode?8192U:TREND_EXACT_PAGE_BYTES)) { setTrendHistoryFailure(job, "History page allocation failed"); return; } // Do not reserve a full page for fourteen readings.
  }
  prepareTrendHistorySelections(job);
  if (job.state == TrendHistoryJobState::FAILED) return; // Leave a failed combined request available for the client's separate-device fallback.
  if(job.plotMode&&!trendHistoryScanner.plot.begin(job.fromEpoch,job.toEpoch,trendHistoryScanner.selections.size(),job.plotMode,job.plotCadence)){setTrendHistoryFailure(job,"Plot History memory unavailable");return;} // Allocate the bounded PSRAM statistics after the selected pair count is known.
  if (trendHistoryScanner.selections.empty()) { job.result = job.packed ? "{\"v\":1,\"devices\":[],\"metrics\":[],\"rows\":[]}" : "[]"; job.state = TrendHistoryJobState::COMPLETE; job.completedMs = millis(); resetTrendHistoryScanner(); return; } // Preserve the requested representation for an empty result.
  historyCacheHit = false; historyCacheTailBytes = 0;
  if(job.levelsOnly){ // Use the external calendar workspace instead of the paired weekly cache.
    if(!trendHistoryScanner.batteryDays.beginLevels(job.fromEpoch,job.toEpoch,job.prepareBatteryWeek))setTrendHistoryFailure(job,"Battery calendar allocation failed"); // Propagate allocation failures to Retry.
    else if (closedBatteryCalendar.serve(job,trendHistoryScanner.batteryDays)) { historyCacheHit=true; finishTrendHistoryScan(); } // A covered calendar has no raw file work.
    return; // Normal listing now selects the newest useful index blocks.
  } // Only weekly jobs can consume or refresh the weekly cache.
  if (job.batteryDays && trendHistoryScanner.microSd && systemEpoch()) { // Restrict incremental reuse to the configured reporting calendar.
    const uint32_t today = reportingDayStart(systemEpoch()); // Align with the same day boundary used by the idle worker.
    trendHistoryScanner.batterySamplesAtStart = trendSamplesSaved.load(std::memory_order_relaxed); // Bind freshness to writes committed before scanning.
    trendHistoryScanner.fullBatteryWeek = today >= 6U*86400U && job.fromEpoch == today-6U*86400U && job.toEpoch >= today; // Include every relevant block even when the browser's clock lags.
  } // Historical ranges keep their original index bounds.
  if (job.batteryDays && trendHistoryScanner.microSd && batteryWeek.resume(job,trendHistoryScanner)) return; // Only scan the committed suffix after the last reduced row.
  if (!job.grouped && trendHistoryScanner.microSd && historyDeviceCache.matches(job.deviceId, job.fromEpoch,
      trendHistoryScanner.generation, logArchiveSequence)) {
    File current = openTrendHistoryFile("/trends.csv");
    if (current) {
      const uint32_t end = trendHistoryFileSize(current); closeTrendHistoryFile(current);
      if (end >= historyDeviceCache.currentEnd) {
        historyCacheHit = true;
        historyCacheTailBytes = end - historyDeviceCache.currentEnd;
        trendHistoryScanner.cacheCurrentEnd = end;
        trendHistoryScanner.cacheTail = true;
        historyDeviceCache.ready = false; historyDeviceCache.building = true;
        if (historyCacheTailBytes) {
          addTrendHistoryPath("/trends.csv", end);
          trendHistoryScanner.activePath.startBytes = historyDeviceCache.currentEnd;
          trendHistoryScanner.activePath.headerRequired = historyDeviceCache.currentEnd == 0;
          trendHistoryScanner.phase = TrendHistoryPhase::SCANNING;
        } else trendHistoryScanner.phase = TrendHistoryPhase::CACHED;
        return;
      }
    }
  }
  const uint32_t nowEpoch=systemEpoch();
  const bool nearPresent=!job.toEpoch || !nowEpoch || job.toEpoch>=nowEpoch || nowEpoch-job.toEpoch<120;
  if (!job.grouped && trendHistoryScanner.microSd && nearPresent) trendHistoryScanner.cacheBuilding = historyDeviceCache.begin(
      job.deviceId, job.fromEpoch, trendHistoryScanner.generation, logArchiveSequence);
  else if (!trendHistoryScanner.microSd) historyDeviceCache.invalidate();
}

static bool addTrendHistorySelectionRow(TrendHistoryJob &job, const char *row, size_t length, uint32_t rowStart=0) { // Capture the CSV position before buffered read-ahead.
  ++historyRowsScanned; job.scannedRows = historyRowsScanned;
  const char *end=row+length, *cursor=row;
  for (unsigned i=0;i<3;++i) {
    const auto *separator=static_cast<const char *>(memchr(cursor,',',end-cursor));
    if (!separator) return true;
    cursor=separator+1;
  }
  const auto *deviceEnd=static_cast<const char *>(memchr(cursor,',',end-cursor));
  if (!deviceEnd) return true;
  const char *deviceStart = cursor; // Retain the exact device span before advancing to the metric field.
  const size_t deviceLength=deviceEnd-cursor;
  if (!job.grouped && job.deviceId.length() && (job.deviceId.length() != deviceLength ||
      memcmp(cursor, job.deviceId.c_str(), deviceLength) != 0)) return true;
  cursor=deviceEnd+1;
  const auto *metricEnd=static_cast<const char *>(memchr(cursor,',',end-cursor));
  if (!metricEnd) return true;
  const size_t metricLength=metricEnd-cursor;
  TrendSelection *selected = findTrendHistorySelection(deviceStart, deviceLength, cursor, metricLength); // Resolve this row using the exact pair lookup.
  if (!selected) return true; // Ignore metrics outside the requested selection.
  const uint32_t epoch=static_cast<uint32_t>(strtoul(row,nullptr,10));
  if (job.batteryDays && epoch > trendHistoryScanner.batteryLastEpoch) trendHistoryScanner.batteryLastEpoch = epoch; // Never reuse a summary that extends beyond the requested time.
  if ((job.fromEpoch && epoch<job.fromEpoch) || (job.toEpoch && epoch>job.toEpoch)) return true;
  const auto *valueEnd=static_cast<const char *>(memchr(metricEnd+1,',',end-metricEnd-1));
  if (valueEnd && memchr(valueEnd+1,',',end-valueEnd-1)) {
    if(job.plotMode)return trendHistoryScanner.plot.retain(static_cast<size_t>(selected-trendHistoryScanner.selections.data()),row,length,epoch); // Process every selected source record once into the display statistics.
    if(job.batteryDays){ // Keep the source position only for measurements the chart actually displays.
      uint8_t winner=255; // An ignored row never replaces a prior winner.
      if(!trendHistoryScanner.batteryDays.retain(row,length,job.fromEpoch,job.toEpoch,&winner))return false; // Preserve the existing validity and tie rules.
      auto &list=trendHistoryScanner.positions; // Only the full weekly reader can publish offsets.
      if(winner<14&&trendHistoryScanner.fullBatteryWeek&&list.count)list.rows[winner]={list.count-1U,rowStart,static_cast<uint32_t>(length),trendIdentityChecksum(reinterpret_cast<const uint8_t *>(row),length)}; // Bind the chosen raw measurement, including its timestamp.
      return true; // The reducer owns the selected rows.
    } // Detailed views continue to read all requested samples.
    if (job.exact) {
      // Reserve room for the largest next record before pausing; never consume a row that cannot be delivered.
      if (job.exactPageReady || job.result.length() + length + 1 > TREND_EXACT_PAGE_BYTES ||
          !job.result.concat(row, length) || !job.result.concat("\n", 1)) return false;
      ++job.exactRecords;
      if (job.result.length() >= TREND_EXACT_PAGE_BYTES - TREND_HISTORY_MAX_ROW_BYTES - 1) job.exactPageReady = true;
    } else retainTrendRow(*selected,row,length);
  }
  return true;
}

static void restartOrFailTrendHistoryJob(const char *reason) {
  if (!trendHistoryScanner.active) return;
  TrendHistoryJob &job = trendHistoryJobs[trendHistoryScanner.jobIndex];
  if (job.exact) { setTrendHistoryFailure(job, reason); return; } // Previously delivered pages cannot be replayed after a storage change.
  if (job.restartCount < 1) {
    ++job.restartCount; job.state = TrendHistoryJobState::QUEUED; job.scannedRows = 0;
    job.result = ""; resetTrendHistoryScanner(); return;
  }
  setTrendHistoryFailure(job, reason);
}

static void finishTrendHistoryScan() {
  if (trendHistoryScanner.cacheBuilding || trendHistoryScanner.cacheTail) {
    if (historyDeviceCache.building) {
      historyDeviceCache.currentEnd = trendHistoryScanner.cacheCurrentEnd;
      historyDeviceCache.ready = true; historyDeviceCache.building = false;
    }
    trendHistoryScanner.cacheBuilding = false; trendHistoryScanner.cacheTail = false;
  }
  TrendHistoryJob &job = trendHistoryJobs[trendHistoryScanner.jobIndex];
  historyLastPoints = 0;
  if (job.exact) { // The preceding pages already contain the original CSV. Publish the final page once.
    if(job.plotMode==3){ // All measurements are ready. Preserve bins across response acknowledgements.
      trendHistoryScanner.serializeSelection=0;trendHistoryScanner.phase=TrendHistoryPhase::SERIALIZING; // Start with the first chart.
      job.state=TrendHistoryJobState::SERIALIZING;job.exactRecords=0;return; // Serialize outside the final storage slice.
    } // End multi-page admission.
    if(job.plotMode&&!trendHistoryScanner.plot.finish(job.result,job.exactRecords)){setTrendHistoryFailure(job,"Plot History summary could not be allocated");return;} // A completed reduction is published through the normal verified page.
    if(job.prepareBatteryWeek&&job.levelsOnly) job.exactRecords=trendHistoryScanner.batteryDays.validDays(); // An internal index never needs a serialized reply.
    else if(job.batteryDays&&!trendHistoryScanner.batteryDays.finish(job.result,job.exactRecords)){setTrendHistoryFailure(job,"Battery History summary could not be allocated");return;} // Publish the original winning rows in one final checked response.
    if (job.batteryDays&&!job.levelsOnly) batteryWeek.publish(job,trendHistoryScanner); // Advance only after completing all selected files.
    if (job.levelsOnly) closedBatteryCalendar.publish(job,trendHistoryScanner); // Retain only a successfully serialized closed calendar.
    if (job.prepareBatteryWeek) { job = TrendHistoryJob{}; resetTrendHistoryScanner(); return; } // Internal requests have no browser to acknowledge them.
    historyLastPoints = job.exactRecords;
    historyLastQueryMs = millis() - trendHistoryScanner.startedMs;
    historyMaximumQueryMs = max(historyMaximumQueryMs, historyLastQueryMs);
    job.exactPageReady = true; job.state = TrendHistoryJobState::COMPLETE; job.completedMs = millis();
    resetTrendHistoryScanner(); return;
  }
  for (TrendSelection &series : trendHistoryScanner.selections) {
    std::sort(series.samples.begin(), series.samples.end(),
        [](const TrendPoint &left, const TrendPoint &right) { return left.ordinal < right.ordinal; });
    series.emitted = 0;
  }
  job.result = ""; // Reserve the bounded output before constructing either representation.
  if (!job.result.reserve(TREND_HISTORY_MAX_RESULT_BYTES)) {
    setTrendHistoryFailure(job, "Could not allocate the bounded History result buffer"); return;
  }
  if (job.packed) { // Emit each requested exact device and metric once rather than repeating them in every point.
    job.result = "{\"v\":1,\"devices\":["; // Start the versioned device dictionary.
    for (size_t i = 0; i < trendHistoryScanner.selections.size(); ++i) { if (i) job.result += ','; job.result += '\"'; job.result += escapedJson(trendHistoryScanner.selections[i].device); job.result += '\"'; } // Preserve the exact selected device names in selection order.
    job.result += "],\"metrics\":["; // Start the matching metric dictionary.
    for (size_t i = 0; i < trendHistoryScanner.selections.size(); ++i) { if (i) job.result += ','; job.result += '\"'; job.result += escapedJson(trendHistoryScanner.selections[i].metric); job.result += '\"'; } // Preserve exact metric names without losing duplicate identities.
    job.result += "],\"rows\":["; // Append points in the same order as the legacy serializer.
    if (job.result.length() + 2 > TREND_HISTORY_MAX_RESULT_BYTES) { setTrendHistoryFailure(job, "History result exceeds its 256 KiB response bound"); return; } // Reject an oversized header before publishing any rows.
  } else job.result = "["; // Keep both existing array representations unchanged.
  trendHistoryScanner.firstOutput = true; trendHistoryScanner.serializeSelection = 0;
  trendHistoryScanner.serializeRecord = 0; trendHistoryScanner.phase = TrendHistoryPhase::SERIALIZING;
  job.state = TrendHistoryJobState::SERIALIZING;
}

static void serviceTrendHistoryListing(TrendHistoryJob &job) {
  const uint32_t startedUs = micros(); uint8_t checked = 0;
  if (trendHistoryScanner.microSd && !trendHistoryScanner.directoryChecked) {
    trendHistoryScanner.directoryChecked=true;
    if (!retainedTrendGeneration || retainedTrendGeneration!=trendHistoryScanner.generation) {
      bool listed=false;
      retainedTrendPaths=archivedLogPaths("trends",&listed);
      retainedTrendGeneration=listed?trendHistoryScanner.generation:0;
    }
    trendHistoryScanner.useArchiveDirectory=retainedTrendGeneration!=0;
    if (archiveRangeGeneration!=trendHistoryScanner.generation) {
      recentArchiveRanges.clear(); archiveRangeGeneration=trendHistoryScanner.generation;
    }
  }
  while (checked < 16 && static_cast<uint32_t>(micros() - startedUs) < TREND_HISTORY_SLICE_US) {
    if (trendHistoryScanner.microSd && (trendHistoryScanner.useArchiveDirectory ?
        trendHistoryScanner.archivePosition<retainedTrendPaths.size() :
        trendHistoryScanner.nextArchiveSequence<=trendHistoryScanner.archiveSequenceLimit)) {
      char path[48];
      ++checked;
      uint32_t sequence=0;
      if (trendHistoryScanner.useArchiveDirectory) {
        strlcpy(path,retainedTrendPaths[trendHistoryScanner.archivePosition++].c_str(),sizeof(path));
        sequence=trendArchiveSequence(path); trendHistoryScanner.nextArchiveSequence=sequence+1;
      } else {
        sequence=trendHistoryScanner.nextArchiveSequence++;
        snprintf(path,sizeof(path),"/archive-%010lu-trends.csv",static_cast<unsigned long>(sequence));
        if (!trendHistoryPathExists(path)) continue;
      }
      const uint32_t upper=(trendHistoryScanner.cacheBuilding || trendHistoryScanner.fullBatteryWeek) ? 0 : job.toEpoch;
      auto known=std::find_if(recentArchiveRanges.begin(),recentArchiveRanges.end(),[&](const TrendArchiveRange &r){return r.sequence==sequence;});
      if (known!=recentArchiveRanges.end() && known->excludes(job.fromEpoch,upper)) {
        accountExcludedArchive(known->dataBytes); ++trendHistoryScanner.filesScanned; continue;
      }
      if (!snapshotTrendHistoryFile(path, true)) {
        restartOrFailTrendHistoryJob("History archive changed while the query was being listed"); return;
      }
      if (trendHistoryScanner.activePath.skip) { completeTrendHistoryPath(); continue; }
      trendHistoryScanner.phase = TrendHistoryPhase::SCANNING;
      return;
    }
    if (trendHistoryScanner.microSd) {
      if (!trendHistoryScanner.currentPathVisited) {
        trendHistoryScanner.currentPathVisited = true;
        if (!snapshotTrendHistoryFile("/trends.csv", false)) {
          restartOrFailTrendHistoryJob("Current microSD trend file changed while the query was being listed"); return;
        }
        if (trendHistoryScanner.hasActivePath) { trendHistoryScanner.phase = TrendHistoryPhase::SCANNING; return; }
      }
      finishTrendHistoryScan(); return;
    }
    if (trendHistoryScanner.fallbackPathIndex < 2) {
      const char *path = trendHistoryScanner.fallbackPathIndex++ == 0 ? "/trends.1.csv" : "/trends.csv";
      if (!snapshotTrendHistoryFile(path, false)) {
        restartOrFailTrendHistoryJob("LittleFS history changed while the query was being listed"); return;
      }
      if (trendHistoryScanner.hasActivePath) { trendHistoryScanner.phase = TrendHistoryPhase::SCANNING; return; }
      ++checked;
    } else {
      finishTrendHistoryScan(); return;
    }
  }
}

static void serviceTrendHistoryScan(TrendHistoryJob &job) {
  const uint32_t startedUs = micros(); uint16_t rows = 0;
  if(indexedPlot.active){ // Limit decompression to the same cooperative CPU budget as full scans.
    if(indexedPlot.invalid){setTrendHistoryFailure(job,"Incompatible chart summary");return;} // Never double-count samples after a failed merge.
    while(indexedPlot.plan.cursor<indexedPlot.plan.count){ // Keep an SD run buffered across worker slices.
      if(!indexedPlot.reduce(job)){setTrendHistoryFailure(job,"Indexed chart data failed verification");return;} // Do not mix partially reduced data with a raw retry.
      if(static_cast<uint32_t>(micros()-startedUs)>=TREND_HISTORY_SLICE_US)return; // Let controls and logging run between measured batches.
    } // All selected frame bytes have been checked.
    indexedPlot.finish(); // Publish a complete segment before reading the newest log rows.
    if(trendHistoryScanner.activePath.startBytes==trendHistoryScanner.activePath.endBytes)completeTrendHistoryPath(); // Only an appendable log can still have a suffix.
    return; // Resume the live suffix or next archive on the following pass.
  } // End indexed reduction.
  const uint64_t sliceStartBytes = trendHistoryReader ? trendHistoryReader->physicalBytesRead() : 0;
  if (trendHistoryReader && !reopenTrendHistoryFileAtPrefetchEnd()) {
    restartOrFailTrendHistoryJob("History file could not be reopened at its buffered read position"); return;
  }
  while (rows < TREND_HISTORY_SLICE_ROWS &&
         (rows == 0 || static_cast<uint32_t>(micros() - startedUs) < TREND_HISTORY_SLICE_US)) {
    if (!trendHistoryReader) {
      if (!trendHistoryScanner.hasActivePath) { trendHistoryScanner.phase = TrendHistoryPhase::LISTING; return; }
      if (trendHistoryScanner.activePath.skip) {
        completeTrendHistoryPath();
        return;
      }
      if (!openTrendHistoryPath()) { restartOrFailTrendHistoryJob("History files changed while the query was being read"); return; }
      trendHistoryScanner.headerSkipped = true;
    }
    char scratch[TREND_HISTORY_MAX_ROW_BYTES + 1]; const char *line = nullptr; size_t lineLength = 0; // Reuse buffered rows directly and retain a bounded fallback for split records.
    const uint32_t rowStart = trendHistoryReader ? static_cast<uint32_t>(trendHistoryReader->logicalPosition()) : 0;
    if (!trendHistoryReader->nextView(line, scratch, sizeof(scratch), lineLength)) { // Avoid a row copy while preserving the reader's existing fallback and errors.
      if (trendHistoryReader->failed()) { restartOrFailTrendHistoryJob("History read stopped before its captured file end"); return; }
      if (trendHistoryReader->overflowed()) { setTrendHistoryFailure(job, "History contains a row that exceeds the 512-byte scan bound"); return; }
      if (trendHistoryReader->eof()) {
        completeTrendHistoryPath(); return;
      }
      return;
    }
    const uint32_t rowEnd = static_cast<uint32_t>(trendHistoryReader->logicalPosition());
    if (rowEnd - rowStart != lineLength + 1 && (trendHistoryScanner.cacheBuilding || trendHistoryScanner.cacheTail))
      historyDeviceCache.invalidate(); // A later append could extend an unterminated row.
    ++rows;
    if (trendColumnHeading(rowStart,line,lineLength)) continue; // Skip an actual heading, never the first sample of a rotated file.
    recordTrendHistoryIndexRow(line, lineLength, rowStart, rowEnd);
    if (trendHistoryScanner.cacheBuilding || trendHistoryScanner.cacheTail) historyDeviceCache.append(line, lineLength);
    if (trendHistoryScanner.cacheTail) {
      if (!historyDeviceCache.building) { restartOrFailTrendHistoryJob("History cache filled while updating; retrying from logs"); return; }
    } else if (!addTrendHistorySelectionRow(job, line, lineLength, rowStart)) { setTrendHistoryFailure(job, "History scan failed"); return; }
    if (job.exact && job.exactPageReady) return; // Resume this same scan after the browser acknowledges the page.
    if (trendHistoryReader && trendHistoryReader->physicalBytesRead() - sliceStartBytes >= HISTORY_LARGE_READ_BYTES) return;
  }
  if (static_cast<uint32_t>(micros() - startedUs) >= TREND_HISTORY_SLICE_US) return;
}

static void serviceTrendHistoryCached(TrendHistoryJob &job) {
  const uint32_t startedUs = micros();
  while (trendHistoryScanner.cachePosition < historyDeviceCache.used &&
      static_cast<uint32_t>(micros() - startedUs) < TREND_HISTORY_SLICE_US) {
    const char *row = historyDeviceCache.data + trendHistoryScanner.cachePosition;
    const size_t remaining = historyDeviceCache.used - trendHistoryScanner.cachePosition;
    const char *end = static_cast<const char *>(memchr(row, '\n', remaining));
    if (!end) { restartOrFailTrendHistoryJob("History cache row is incomplete"); return; }
    const size_t length = end - row;
    char line[TREND_HISTORY_MAX_ROW_BYTES + 1];
    if (length > TREND_HISTORY_MAX_ROW_BYTES) { restartOrFailTrendHistoryJob("History cache row exceeds scan bound"); return; }
    memcpy(line, row, length); line[length] = 0;
    trendHistoryScanner.cachePosition += length + 1;
    if (!addTrendHistorySelectionRow(job, line, length)) { setTrendHistoryFailure(job, "History scan failed"); return; }
    if (job.exact && job.exactPageReady) return;
  }
  if (trendHistoryScanner.cachePosition == historyDeviceCache.used) finishTrendHistoryScan();
}

static void serviceTrendHistorySerialization(TrendHistoryJob &job) {
  if(job.plotMode==3){ // Emit at most one channel per turn so a wide chart cannot block controls.
    auto &scan=trendHistoryScanner;const size_t i=scan.serializeSelection; // Continue after the previous channel, without rereading the log.
    if(i>=scan.selections.size()||!scan.plot.finish(job.result,job.exactRecords,i,i+1,true)){setTrendHistoryFailure(job,"Chart page could not be prepared");return;} // Never publish a truncated channel.
    ++scan.serializeSelection;historyLastPoints=job.exactRecords; // Count each measurement exactly once.
    if(scan.serializeSelection<scan.selections.size()){ // An empty group needs no network acknowledgement.
      if(scan.serializeSelection%3U==0&&job.result.length())job.exactPageReady=true; // Three channels at 128 records of at most 169 bytes fit in 64 KiB.
      return; // Resume only when the browser acknowledges this page.
    } // End intermediate pages.
    historyLastQueryMs=millis()-scan.startedMs;historyMaximumQueryMs=max(historyMaximumQueryMs,historyLastQueryMs); // Include response queue time.
    job.exactPageReady=true;job.state=TrendHistoryJobState::COMPLETE;job.completedMs=millis(); // Only the final page is complete.
    resetTrendHistoryScanner();return; // Release all bins after the final response is owned by the job.
  } // End detailed display pages.
  const uint32_t startedUs = micros(); uint16_t records = 0;
  while (records < 48 && static_cast<uint32_t>(micros() - startedUs) < TREND_HISTORY_SLICE_US) {
    while (trendHistoryScanner.serializeSelection < trendHistoryScanner.selections.size()) {
      TrendSelection &series = trendHistoryScanner.selections[trendHistoryScanner.serializeSelection];
      const size_t total = !series.matched ? 0 : 1 + series.samples.size() + (series.matched > 1 ? 1 : 0);
      if (trendHistoryScanner.serializeRecord < total) {
        const String *record = nullptr;
        const size_t index = trendHistoryScanner.serializeRecord;
        if (index == 0) record = &series.firstRow;
        else if (index <= series.samples.size()) record = &series.samples[index - 1].row;
        else record = &series.lastRow;
        const bool appended = job.packed ? appendPackedTrendRecord(*record, trendHistoryScanner.serializeSelection, job.result, trendHistoryScanner.firstOutput, series.emitted, TREND_HISTORY_MAX_RESULT_BYTES) : // Encode selection identities once for packed requests.
            appendTrendRecordJson(*record, series.metric, job.result, trendHistoryScanner.firstOutput, series.emitted, TREND_HISTORY_MAX_RESULT_BYTES, job.compact); // Preserve existing object and compact responses.
        if (!appended) { // Fail instead of publishing a truncated graph.
          setTrendHistoryFailure(job, "History result exceeds its 256 KiB response bound"); return;
        }
        ++trendHistoryScanner.serializeRecord; ++records;
        break;
      }
      historyLastPoints += series.emitted;
      ++trendHistoryScanner.serializeSelection; trendHistoryScanner.serializeRecord = 0;
    }
    if (trendHistoryScanner.serializeSelection >= trendHistoryScanner.selections.size()) {
      if (job.result.length() + (job.packed ? 2 : 1) > TREND_HISTORY_MAX_RESULT_BYTES) { // Include both closing bytes for the packed envelope.
        setTrendHistoryFailure(job, "History result exceeds its 256 KiB response bound"); return;
      }
      trendHistoryScanner.serializationUs += micros() - startedUs;
      job.result += job.packed ? "]}" : "]"; job.state = TrendHistoryJobState::COMPLETE; job.completedMs = millis();
      historySerializeMs += static_cast<uint32_t>(trendHistoryScanner.serializationUs / 1000);
      historyLastQueryMs = millis() - trendHistoryScanner.startedMs;
      historyMaximumQueryMs = max(historyMaximumQueryMs, historyLastQueryMs);
      resetTrendHistoryScanner(); return;
    }
  }
  trendHistoryScanner.serializationUs += micros() - startedUs;
}

static bool historyClearPathAllowed(const String &path) { // Only known recorder names are eligible. No path comes from the browser.
  for (const char *fixed : {"/events.jsonl", "/events.1.jsonl", "/daily.csv", "/daily.1.csv", "/trends.week", "/daily-checkpoint.bin", "/private/Daily Archive.tmp"}) { // Include the private daily writer scratch file and persisted Battery week.
    if (path==fixed) return true; // Leave settings, lifetime totals, security material and UI assets intact.
  } // End of fixed recording names.
  const bool dated=path.startsWith("/archive-day-"); // Calendar exports and rotated segments use distinct prefixes.
  const bool archived=dated || path.startsWith("/archive-"); // Only allow exact zero-padded sequences.
  const unsigned start=dated ? 13U : 9U; // Start immediately after the expected prefix.
  if (archived) { // Validate all ten digits before comparing any suffix.
    if (path.length()<=start+10U || path[start+10U]!='-') return false; // Reject truncation and longer numeric identifiers.
    for (unsigned i=start;i<start+10U;++i) if (path[i]<'0' || path[i]>'9') return false; // Never accept user files with similar names.
    if (path.substring(start+10U)=="-daily.csv") return true; // Both daily record formats are generated by the logger.
    if (dated) return false; // Dated files never carry trend or event content.
    if (path.substring(start+10U)=="-events.jsonl") return true; // Match only the rotated event log.
  } // End of numbered recordings.
  const String stem=archived ? path.substring(start+10U) : path; // Match the entire remaining filename.
  const char *prefix=archived ? "-trends" : (stem.startsWith("/trends.1.") ? "/trends.1" : "/trends"); // Include the previous internal segment.
  if (!stem.startsWith(prefix)) return false; // Reject unrelated roots and directories.
  const String ext=stem.substring(strlen(prefix)); // Include the dot so another extension cannot sneak through.
  for (const char *known : {".csv",".idx",".rng",".plot",".plot.tmp",".cblk",".cdir",".cseal",".cblk.tmp",".cdir.tmp",".cseal.tmp"}) if (ext==known) return true; // Delete the raw trend and its generated indexes as a set.
  return false; // Future card content is protected by default.
} // End of the recording file policy.
static bool removeRecordingFiles(fs::FS &volume) { // Run only on the storage worker without the live-state mutex.
  constexpr size_t batchSize=24; // Limit temporary filename storage regardless of archive age.
  for (;;) { // Reopen the directory after each deletion batch so mutated FAT iterators cannot skip files.
    File root=volume.open("/"); // Restrict enumeration to the root.
    if (!root || !root.isDirectory()) return false; // An unavailable volume is not an empty one.
    String names[batchSize]; size_t count=0; // Never hold a directory entry open during removal.
    while (count<batchSize) { // Gather a bounded set of verified leaf names.
      File entry=root.openNextFile(); if (!entry) break; // The following empty pass verifies the result.
      if (!entry.isDirectory()) { // Never traverse user directories.
        String path=entry.name(); if (!path.startsWith("/")) path="/"+path; // Both supported filesystems return leaf names.
        if (historyClearPathAllowed(path)) names[count++]=path; // Make an owned copy before closing the entry.
      } // End of leaf classification.
      entry.close(); // Keep the open-file budget available for the other recording paths.
    } // End of selection.
    root.close(); // Release the directory before changing it.
    if (!count) break; // Complete only after a pass with no recordings.
    for (size_t i=0;i<count;++i) { // Delete only names that still meet the exact file policy.
      if (!historyClearPathAllowed(names[i]) || !volume.remove(names[i].c_str())) return false; // Never claim a partial reset succeeded.
      clearRemoved.fetch_add(1U,std::memory_order_relaxed); // Expose actual progress to the dashboard.
      if ((i&7U)==7U) delay(1); // Give unrelated work a turn even on a large card.
    } // End of batch.
  } // End of root verification.
  const char *scratch="/private/Daily Archive.tmp"; // Only this scratch file can be under a private directory.
  if (volume.exists(scratch)) { // Do not touch any other private record.
    if (!volume.remove(scratch)) return false; // A stranded daily archive must be reported.
    clearRemoved.fetch_add(1U,std::memory_order_relaxed); // Count this removal once.
  } // End of scratch cleanup.
  return true; // No matching file remains.
} // End of one mounted filesystem.
static void releaseRecordingReaders() { // Retire all readers and prepared state before changing any file.
  resetTrendHistoryScanner(); // Close the active reader and its indexed plot.
  for (auto &job:trendHistoryJobs) job=TrendHistoryJob{}; // Retire queued jobs and completed pages from the old recording.
  for (auto &session:trendFastSessions) clearTrendFastSession(session); // Dispose of compressed-frame sessions before their directories.
  resetTrendFastHistoryWriter(false); // Release in-progress compressor buffers.
  for (auto &item:trendFastHistoryReady) if (item.directory) heap_caps_free(item.directory); // Return each externally allocated directory once.
  trendFastHistoryReady.clear(); trendFastDirectoryMemory=0; trendFastHistoryPreparation=TrendFastHistoryPreparation{}; // Forget prepared frame references.
  resetTrendArchiveRangeWarmup(); resetTrendHistoryIndexBuilder(); verifiedTrendIndexEnd=0; // Prevent reusing offsets from a former active file.
  livePlotHours.reset(); recordedPlotPreparation.archive.reset(); recordedPlotPreparation.pack.reset(); // Release open plot sources.
  recordedPlotPreparation.generation=0; recordedPlotPreparation.ready.clear(); recordedPlotPreparation.sealed=false; // Require a fresh catalog before any new plots.
  historyDeviceCache.invalidate(); historyCacheHit=false; historyCacheTailBytes=0; // Clear the detail cache and read flags.
  retainedDailyPaths.clear(); retainedTrendPaths.clear(); retainedPolicyArchives.clear(); // Free root inventories derived from the old recording.
  retainedDailyGeneration=retainedTrendGeneration=0; // Repopulate inventories from the changed card.
  ++policyLogRevision; ++eventRotationGeneration; ++dailyFileRevision; // Invalidate event cursors and published calendars.
  chargeHistory.reset(); // Clear cached historical charge pauses without touching current charge control.
} // End of reader retirement.
static const char *clearRecordingFiles() { // Storage and checkpoint phase runs on the logger only.
  fs::FS *card=solsticeLogStorage.historyVolume(true); // Verify the requested device is still available.
  if (!card || solsticeLogStorage.historyGeneration()!=clearRecording) return "Recording changed. Open History again."; // Do not erase a newly inserted recording.
  releaseRecordingReaders(); // No pending writer may subsequently restore the old plot.
  std::vector<uint8_t> oldDailyPayload; uint32_t oldDailyGeneration=0,oldDailyThrough=0; // Keep a copy of the newest verified checkpoint until the empty replacement commits.
  if (clearBank>=0 && (readDailyCardBank(clearBank,oldDailyPayload,oldDailyGeneration,oldDailyThrough)!=1 || oldDailyGeneration!=clearBankGeneration)) return "Could not read current daily totals."; // Refuse to replace an unverified source checkpoint.
  const uint32_t header[]={0x53440101,sizeof(DailyAccumulator),clearDay,clearEpoch}; // Start an empty current day without changing lifetime counters.
  const auto *begin=reinterpret_cast<const uint8_t *>(header); // Use the standard daily payload format.
  const std::vector<uint8_t> payload(begin,begin+sizeof(header)); // An empty payload still has a verified day and epoch.
  const int originalBank=clearBank; // Retain the old bank identity for rollback if the second replacement fails.
  int preparedBank=clearBank; uint32_t preparedGeneration=clearBankGeneration; // Publish reset metadata only after both replacement writes verify.
  for (unsigned i=0;i<2U;++i) { // Replace the inactive bank first and verify both copies.
    const int bank=preparedBank==0 ? 1 : 0; // Preserve the newest verified checkpoint until its replacement succeeds.
    const uint32_t next=preparedGeneration+1U; // Maintain monotonic daily checkpoint sequencing.
    if (writeDailyBank(payload,clearEpoch-clearDay+1U,bank,next)) { // A failed write must leave the previous recording authoritative.
      if (originalBank>=0 && !oldDailyPayload.empty()) { // Restore the failed bank without ever overwriting the last verified copy on a first-write error.
        const uint32_t restoreGeneration=next+1U; // A sequence newer than the first replacement makes restored old data authoritative after reboot.
        if (!writeDailyBank(oldDailyPayload,oldDailyThrough,bank,restoreGeneration)) { // Verify a newer recovery checkpoint before publishing its location.
          clearBank=bank; clearBankGeneration=restoreGeneration; clearFailurePreservedOld=true; // Retain the RAM totals and the prior events.
          return "Could not reset daily totals. The previous totals were restored."; // No recording files have been removed.
        } // On a failed restore the previously verified replacement may now be the newest usable checkpoint.
      } // End rollback attempt.
      if (preparedGeneration!=clearBankGeneration) { clearBank=preparedBank; clearBankGeneration=preparedGeneration; } // Keep RAM at the latest verifiable checkpoint if media recovery failed too.
      return "Could not verify the new daily totals."; // Do not delete raw History after an empty commit failure.
    } // End failed replacement handling.
    preparedBank=bank; preparedGeneration=next; // Keep uncommitted progress local until both copies verify.
  } // End of daily reset.
  clearBank=preparedBank; clearBankGeneration=preparedGeneration; // Publish the empty checkpoint only after both banks verify.
  solsticeLogStorage.noteHistoryChange(); // Invalidate readers at the point where the new recording becomes authoritative.
  if (!removeRecordingFiles(*card)) return "Could not clear all SD recordings."; // Keep a partial reset visible.
  fs::FS *internal=solsticeLogStorage.historyVolume(false); // Limit legacy cleanup to an already available recovery volume.
  if (internal && !removeRecordingFiles(*internal)) return "Could not clear previous internal recordings."; // Avoid re-importing old segments after card recovery.
  Preferences legacy; // Prior installations can still have a checkpoint in this namespace.
  if (legacy.begin("solstice-daily",true)) { // A missing namespace is normal on a new controller.
    const bool retained=legacy.isKey("checkpoint"); legacy.end(); // Do not create or rewrite unrelated preferences.
    if (retained && (!legacy.begin("solstice-daily",false) || !legacy.remove("checkpoint"))) return "Could not clear previous daily totals."; // Delete exactly the superseded daily checkpoint.
    if (retained) legacy.end(); // Release the recording namespace.
  } // End of legacy checkpoint cleanup.
  return nullptr; // No settings or lifetime state was reset.
} // End of storage phase.
static void serviceHistoryClear() { // Called with storage ownership and no control-state lock.
  if (recorderClear.load(std::memory_order_acquire)!=RecorderClear::Queued) return; // Wait for the next locked state publication.
  if (millis()-clearStartedMs>15000U) clearFailure="Recorder busy. Try again."; // Leave the recording intact if outstanding work cannot drain.
  else if (solsticeLogStorage.historyGeneration()!=clearRecording) clearFailure="Recording changed. Open History again."; // Do not clear the event ring for another card.
  else { // Drain writes that were already queued before the owner confirmed.
    if (storageWritesPending() || !eventProducerMutex || xSemaphoreTake(eventProducerMutex,0)!=pdTRUE) return; // Retry only the pre-deletion drain.
    const bool drained=!storageWritesPending(); // Recheck while holding the short event producer lock.
    xSemaphoreGive(eventProducerMutex); // Never hold the event lock during filesystem operations.
    if (!drained) return; // Finish earlier events first.
    clearFailure=clearRecordingFiles(); // Perform the single authorized reset outside live-state ownership.
    if (!clearFailure) { portENTER_CRITICAL(&eventRecordsMux); eventCount=0; eventWriteIndex=0; portEXIT_CRITICAL(&eventRecordsMux); } // Retire the old event ring only after the empty checkpoint and recordings commit.
  } // End of worker transaction.
  recorderClear.store(RecorderClear::Finishing,std::memory_order_release); // Reconcile live totals under state ownership on the next tick.
} // End of logging worker request.
static void finishHistoryClearLocked() { // Called only with both state and recorder ownership.
  if (recorderClear.load(std::memory_order_acquire)!=RecorderClear::Finishing) return; // No filesystem work belongs here.
  if (clearFailurePreservedOld) { dailyCardGeneration=clearBankGeneration; dailyCardBank=clearBank; clearFailurePreservedOld=false; } // Keep RAM metadata aligned with the verified old-byte rollback.
  else if (clearBankGeneration!=dailyCardGeneration) { // Adopt the new day only when rollback did not preserve the old checkpoint.
    dailyArchivePhase.store(EnergySavePhase::Idle,std::memory_order_release); // Discard the prior day under both locks so it cannot reappear after a successful reset.
    daily.clear(); closedDaily.clear(); closedDailyDay=UINT32_MAX; // Release previous yields, coverage and pending daily exports.
    currentDay=clearDay; dailyRecordingStart=clearEpoch; previousDailyEpoch=0; previousDailyMs=millis(); // Never integrate across the reset boundary.
    dailyCardGeneration=clearBankGeneration; dailyCardBank=clearBank; dailyRecoveredThrough=clearEpoch-clearDay+1U; // Preserve the intentional start across same-day reboots.
    dailyBootStartedEmpty=false; dailyCheckpointOk=true; dailyArchiveOk=true; dailyCheckpointFailure="none"; dailyCheckpointEpoch=clearEpoch; // The new bank was read back and verified.
    resumeTrendSchedule=false;lastLogMs=millis()-controllerConfig.loggingIntervalSeconds*1000UL; // Seed the new recording now without carrying the previous schedule or counting cleared time.
  } // End of new daily state.
  recorderClear.store(clearFailure ? RecorderClear::Failed : RecorderClear::Done,std::memory_order_release); // Publish completion only after source totals and caches agree.
} // End of state publication.
void serviceHistoryJobs() {
  plotSliceScheduled=false; // A new foreground request takes precedence over background work.
  if (cardMaintenanceBlocksWrites() || settingsStoragePriority()) return; // Settings, backup and restore have priority over speculative readers.
  HistoryStorageGuard storageGuard(0); // Never wait for the card while holding the live control-state mutex.
  if (!storageGuard.acquired()) { ++historyStorageLockFailures; return; } // Keep the active reader untouched when storage ownership is busy.
  if (settingsStoragePriority() || cardMaintenanceBlocksWrites()) return; // Recheck at storage admission, not only before taking the lock.
  if (historyClearActive()) { serviceHistoryClear(); return; } // Finish the requested recording reset ahead of any chart work.
  if (!historyWorkerActive()) captureHistorySliceInputs(); // The cooperative fallback already owns state and has just acquired storage.
  batteryWeek.scheduleRestore(); // Capture the reporting date before the unlocked worker reads its originals.
  HistorySliceTimer sliceTimer;
  const uint32_t now = millis();
  bool foregroundWaiting = false; // A deliberate zoom or page request takes priority over speculative reads.
  for (const auto &job : trendHistoryJobs) { // Inspect the bounded request slots while holding the storage lock.
    if (job.state == TrendHistoryJobState::QUEUED && !job.prepareBatteryWeek) foregroundWaiting = true; // Preserve pending work from every browser.
  } // Decide whether to cancel a private scan before choosing the next job.
  for (size_t i = 0; i < trendHistoryJobs.size(); ++i) { // Discard only unpublished cache work.
    auto &job = trendHistoryJobs[i]; // Keep foreground results available for browser acknowledgement.
    if (!job.prepareBatteryWeek) continue; // Ordinary jobs retain their poll deadline.
    if (foregroundWaiting || job.state == TrendHistoryJobState::FAILED) { // Do not make a graph wait for an archive traversal.
      if (trendHistoryScanner.active && trendHistoryScanner.jobIndex == i) resetTrendHistoryScanner(); // Release the file before reusing the slot.
      job = TrendHistoryJob{}; // Idle service retries at its usual interval.
    } else job.lastPollMs = now; // Internal jobs have no browser heartbeat.
  } // All subsequent scheduling uses the existing single scanner.
  expireTrendHistoryJobs(now);
  if (!trendHistoryScanner.active) {
    size_t next = trendHistoryJobs.size(); uint32_t sequence = UINT32_MAX;
    for (size_t i = 0; i < trendHistoryJobs.size(); ++i)
      if (trendHistoryJobs[i].state == TrendHistoryJobState::QUEUED && trendHistoryJobs[i].sequence < sequence) {
        next = i; sequence = trendHistoryJobs[i].sequence;
      }
    if (next == trendHistoryJobs.size()) {
      if (historySliceIdleAllowed && !storageWritesPending() && energySavePhase.load(std::memory_order_acquire) != EnergySavePhase::Ready && !settingsStoragePriority()) {
        recordedPlotPreparation.schedule();plotSliceScheduled=recordedPlotPreparation.scheduled; // Select one source under storage ownership.
        if (batteryWeek.serviceIdle(now)) return;
        if (chargeHistory.pending()) return; // The worker reads decisions without the controller state lock.
        if (closedBatteryCalendar.prepare(now)) return; // Prepare the two long-range selectors once after the live week.
        static bool warmRanges = false;warmRanges=!warmRanges;
        if ((!warmRanges || !serviceTrendArchiveRangeWarmup()) && !settingsStoragePriority()) serviceTrendFastHistoryPreparation(); // Alternate bounded archive-range checks with index preparation, never delay the active index behind the entire archive list.
      }
      return; // Captured records always take precedence over derived indexes; requested History still receives bounded slices.
    }
    beginTrendHistoryJob(next);
    if (!trendHistoryScanner.active) return;
  }
  TrendHistoryJob &job = trendHistoryJobs[trendHistoryScanner.jobIndex];
  const uint32_t serviceMs = millis();
  if (trendHistoryScanner.lastServiceMs) {
    const uint32_t gapMs = static_cast<uint32_t>(serviceMs - trendHistoryScanner.lastServiceMs);
    historyServiceGapMs += gapMs;
    historyMaximumServiceGapMs = max(historyMaximumServiceGapMs, gapMs);
  }
  trendHistoryScanner.lastServiceMs = serviceMs;
  sliceTimer.beginActiveJob();
  if (trendHistoryScanner.generation != solsticeLogStorage.historyGeneration() ||
      trendHistoryScanner.microSd != solsticeLogStorage.isMicroSd()) {
    restartOrFailTrendHistoryJob("History storage changed during the query; retry after storage settles"); return;
  }
  if (job.exact && job.exactPageReady) return; // Keep the page immutable until acknowledged. Other control/logging services remain independent.
  if (trendHistoryScanner.phase == TrendHistoryPhase::LISTING) serviceTrendHistoryListing(job);
  else if (trendHistoryScanner.phase == TrendHistoryPhase::SCANNING) serviceTrendHistoryScan(job);
  else if (trendHistoryScanner.phase == TrendHistoryPhase::CACHED) serviceTrendHistoryCached(job);
  else if (trendHistoryScanner.phase == TrendHistoryPhase::SERIALIZING) serviceTrendHistorySerialization(job);
  if (trendHistoryScanner.active && trendHistoryScanner.phase == TrendHistoryPhase::SCANNING &&
      trendHistoryReader && trendHistoryScanner.fileOpen) {
    trendHistoryScanner.logicalCursor = trendHistoryReader->logicalPosition();
  }
}
