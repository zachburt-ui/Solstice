#pragma once
// Keep only the completed chart in RAM. The original CSV files survive restart and remain the source for zoom and export.
class BatteryWeek { // Owned by the History worker while the storage guard is held.
  std::unique_ptr<char, decltype(&free)> rows{nullptr, &free}; // Allocate the weekly copy once in external RAM.
  size_t used = 0; // Keep byte bounds independent of string terminators.
  uint32_t first = 0, last = 0, end = 0; // Reporting boundary, newest selected epoch and next unread byte.
  uint32_t savedSamples = 0; // Suppress idle card access only when the same week and committed samples are already present.
  uint32_t generation = 0, archive = 0, lastAttempt = 0; // Reject a changed card or rotated log and pace idle preparation.
  uint32_t attemptedSamples = 0, retainedPoints = 0; // Retry a changed log promptly and report the number of rows actually returned.
  WeekPositions positions; // Retain the active cursor and positions for append-only refresh.
  uint32_t requestedDay=0; // The state owner supplies a stable reporting date.
  bool pendingWrite=false; // Defer all weekly metadata I/O until after releasing state.
  bool triedRestore=false; // Open the persisted seek list at most once per boot.
  static constexpr const char *path="/trends.week"; // A single expendable metadata file beside the originals.
  static uint32_t checksum(const WeekPositions &list) { // Include the source descriptions and every offset.
    return trendIdentityChecksum(reinterpret_cast<const uint8_t *>(&list),offsetof(WeekPositions,checksum)); // Never use unchecked card positions.
  } // Invalid metadata always leaves the full CSV reader available.
  bool readPositions(uint32_t from,uint32_t through,WeekPositions &list,DailyBatteryTrendRows &days) { // Fetch the actual rows, never chart values stored in an index.
    File index=solsticeLogStorage.metadataOpen(path,FILE_READ,false); // No card writes while opening an existing week.
    if(!index)return false; // The first installation has no positions yet.
    const bool read=index.size()==sizeof(list)&&index.read(reinterpret_cast<uint8_t *>(&list),sizeof(list))==sizeof(list); // Reject short or foreign layouts.
    index.close(); // Release the descriptor before opening any source.
    if(!read||list.format!=0x574B5031||list.count==0||list.count>12||list.checksum!=checksum(list))return false; // Check the entire bounded list before indexing it.
    if(list.archive!=logArchiveSequence||list.first!=from||list.last>through||list.sources[list.count-1].number)return false; // Only resume this exact reporting week and active file.
    for(const auto &r:list.rows)if(r.length&&(r.source>=list.count||r.length>TREND_HISTORY_MAX_ROW_BYTES))return false; // No entry may reference an absent source.
    for(uint32_t i=0;i<list.count;++i){ // Open each source once for both daily statistics.
      const auto &s=list.sources[i]; // Source sequence zero is the live file.
      if(!s.size||!s.modified||(!s.number&&i+1!=list.count))return false; // Only the final source can be live.
      char name[48]="/trends.csv"; // Generate paths locally from numeric sequence IDs.
      if(s.number)snprintf(name,sizeof(name),"/archive-%010lu-trends.csv",static_cast<unsigned long>(s.number)); // Match the logger archive name.
      File f=solsticeLogStorage.openCurrentReadOnly(name); // This read is separate from the foreground scanner.
      if(!f)return false; // Missing originals require a fresh scan of retained files.
      bool ok=f.size()==s.size&&static_cast<uint32_t>(f.getLastWrite())==s.modified; // Reject truncation, edits and uncovered appends.
      char line[TREND_HISTORY_MAX_ROW_BYTES+2]; // Include CRLF without reading into a following sample.
      for(uint8_t slot=0;ok&&slot<14;++slot){ // All occupied slots must verify before publication.
        const auto &r=list.rows[slot]; // Slot order is day then measurement.
        if(!r.length||r.source!=i)continue; // Keep genuine gaps empty.
        const size_t n=r.length; // The upper bound was checked before the first seek.
        ok=r.offset<s.size&&s.size-r.offset>n&&f.seek(r.offset)&&f.read(reinterpret_cast<uint8_t *>(line),n+1)==n+1; // Check seek, row and terminator.
        if(ok&&line[n]=='\r')ok=f.read(reinterpret_cast<uint8_t *>(line+n),1)==1; // Normalize the trailing CR on older log files.
        uint8_t winner=255; // The original value must still qualify for its exact day and metric.
        ok=ok&&line[n]=='\n'&&trendIdentityChecksum(reinterpret_cast<const uint8_t *>(line),n)==r.hash&&days.retain(line,n,from,through,&winner)&&winner==slot; // Refuse changed or malformed rows.
      } // A single invalid row discards the complete reduction.
      f.close(); // Release the handle even on mismatch.
      if(!ok)return false; // Never promote a partial day set.
    } // Every indexed original passed validation.
    return true; // The caller still checks the active sample count and generation.
  } // The same validator checks first creation and reboot.
  void persist() { // Store a complete seek list after reducing all selected sources.
    if(!positions.format||!positions.count||positions.sources[positions.count-1].number||positions.sources[positions.count-1].size!=end)return; // Never checkpoint partial coverage.
    positions.first=first;positions.last=last;positions.archive=archive;positions.checksum=checksum(positions); // Bind positions to the reporting calendar.
    File out=solsticeLogStorage.metadataOpen(path,FILE_WRITE,true); // A torn overwrite loses only the optimization.
    if(!out)return; // The in-memory chart survives a metadata failure.
    const bool written=out.write(reinterpret_cast<const uint8_t *>(&positions),sizeof(positions))==sizeof(positions); // Refuse partial writes.
    out.close(); // Close the index before independent readback.
    if(!written||verified)return; // Exercise the reboot reader on the first successful publication.
    WeekPositions copy;DailyBatteryTrendRows checked;String result;uint32_t points=0; // Keep the proof independent of the displayed chart.
    const uint32_t started=millis(); // Time the actual card seeks.
    verified=readPositions(first,first+7U*86400U-1U,copy,checked)&&checked.finish(result,points)&&points==retainedPoints&&result.length()==used&&(!used||!memcmp(result.c_str(),rows.get(),used)); // Compare every byte of the reduction.
    verifyMs=millis()-started; // Report the elapsed validation time.
  } // The raw logs are never overwritten.
 public: // Only the guarded History worker calls these operations.
  bool restored=false,verified=false; // Distinguish a reboot restore from the first publication check.
  uint32_t verifyMs=0; // Time spent validating source metadata and original rows.
  uint32_t requestMs = 0, requestRows = 0, requestPoints = 0; // Keep the last weekly browser request separate from unrelated jobs.
  bool requestReused = false; // Distinguish incremental refresh from a full reduction.
  bool requestDirect = false; // Distinguish direct replies from completed worker jobs.
  void serviceStorage() { // The existing worker calls this only after releasing controller state.
    if((!pendingWrite&&!requestedDay)||settingsStoragePriority()||cardMaintenanceBlocksWrites())return; // Let settings and maintenance win admission.
    HistoryStorageGuard guard(0);if(!guard.acquired()||!solsticeLogStorage.isMicroSd())return; // Do not wait behind foreground card access.
    const uint32_t committed=trendSamplesSaved.load(std::memory_order_relaxed); // Observe only completed appends.
    if(pendingWrite){ // The in-memory chart was already returned before this write.
      pendingWrite=false; // A later append schedules its own complete checkpoint.
      if(savedSamples==committed&&generation==solsticeLogStorage.historyGeneration()&&archive==logArchiveSequence)persist(); // Never write a list for a changed card.
      return; // The index now describes the live chart.
    } // A first boot can have no file at all.
    const uint32_t start=requestedDay;requestedDay=0;triedRestore=true; // Bound cold index work to one attempt.
    if(end||!solsticeLogStorage.metadataExists(path))return; // A foreground reduction may already be complete.
    const uint32_t started=millis(),storage=solsticeLogStorage.historyGeneration(); // Bind the proof to the mounted generation.
    WeekPositions copy;DailyBatteryTrendRows checked;String result;uint32_t points=0; // Isolate tentative values from all readers.
    if(!readPositions(start,start+7U*86400U-1U,copy,checked)||!checked.finish(result,points))return; // A damaged or missing original requests full reduction.
    if(storage!=solsticeLogStorage.historyGeneration()||committed!=trendSamplesSaved.load(std::memory_order_relaxed)||copy.archive!=logArchiveSequence)return; // No concurrent source change may cross validation.
    if(result.length()&&!rows)rows.reset(static_cast<char *>(ps_malloc(DailyBatteryTrendRows::maximumBytes))); // Reuse the usual external chart buffer.
    if(result.length()&&!rows)return; // Leave the normal CSV path available under memory pressure.
    used=result.length();if(used)memcpy(rows.get(),result.c_str(),used); // Copy the measured rows only after a complete pass.
    positions=copy;first=start;last=copy.last;end=copy.sources[copy.count-1].size; // Enable exact and append-only foreground reads.
    retainedPoints=points;generation=storage;archive=copy.archive;savedSamples=committed; // Record the verified snapshot.
    restored=verified=true;verifyMs=millis()-started; // Publish the measured restore separately from a fresh reduction.
  } // No web or control task runs this operation.
  void scheduleRestore() { // Capture calendar state under the existing state lock.
    if(end||triedRestore||requestedDay||!flashLoggingOnline||!systemEpoch()||!solsticeLogStorage.isMicroSd())return; // Wait for a real reporting date.
    const uint32_t today=reportingDayStart(systemEpoch()); // Use the logger day boundary.
    if(today>6U*86400U)requestedDay=today-6U*86400U; // Preserve exact alignment with History.
  } // Card work runs on the worker after this call.
  bool ready(uint32_t from, uint32_t to, String &body) { // Return only the exact whole-week request already reduced by the worker.
    const uint32_t started = millis(); // Include time spent acquiring the storage lock.
    HistoryStorageGuard guard; // Exclude log rotation, buffered writes and worker publication until the copy is complete.
    if (!guard.acquired() || cardMaintenanceBlocksWrites() || !flashLoggingOnline || !systemEpoch() || !solsticeLogStorage.isMicroSd()) return false; // Preserve maintenance and storage checks.
    if (!end || !from || from != first || to < from || to - from >= 7U*86400U || to < last) return false; // Never include future samples or use a different reporting window.
    if (generation != solsticeLogStorage.historyGeneration() || archive != logArchiveSequence || savedSamples != trendSamplesSaved.load(std::memory_order_relaxed)) return false; // Reject changes even at the same file length.
    File source = solsticeLogStorage.openCurrentReadOnly("/trends.csv"); // Keep the other reader's cursor and diagnostics untouched.
    if (!source) return false; // A card loss cannot serve stale measurements.
    const bool exact = source.size() == end; // Recheck the committed end under the same guard as the writer.
    source.close(); // Release the handle before allocating response bytes.
    if (!exact) return false; // The worker can consume any newly written suffix.
    body = ""; // An empty week is still an exact response.
    if (used && (!body.concat(rows.get(),used) || body.length() != used)) { body = ""; return false; } // Never mark a partial copy complete.
    requestDirect = requestReused = true; // No job or release request belongs to this response.
    requestRows = 0; requestPoints = retainedPoints; requestMs = millis() - started; // Leave the active scan's accounting alone.
    return true; // The caller owns the bytes and releases this lock before HTTP transmission.
  }
  bool resume(const TrendHistoryJob &job,TrendHistoryScanner &scan) { // Reuse a result only for whole reporting days with compatible bounds.
    if (!end || generation != scan.generation || archive != logArchiveSequence) return false; // Replacement and rotation invalidate all prior offsets.
    if (job.fromEpoch < first || (job.fromEpoch - first) % 86400U || job.toEpoch < last) return false; // Earlier end times need their own exact extrema.
    File source = openTrendHistoryFile("/trends.csv"); // Account for the current log size even on a cache hit.
    if (!source) return false; // Defer unavailable storage to the normal reader.
    const uint32_t size = trendHistoryFileSize(source); // Freeze the suffix end for this job.
    const uint32_t modified=static_cast<uint32_t>(source.getLastWrite()); // Read the suffix timestamp before closing its handle.
    closeTrendHistoryFile(source); // No open descriptor is retained while reducing rows.
    if (size < end || (scan.fullBatteryWeek&&job.fromEpoch!=first))return false; // Never reuse a cursor past the end of a truncated log.
    for (size_t offset = 0; offset < used;) { // Restore only the previously selected readings.
      const char *row = rows.get() + offset; // Borrow a bounded line from the PSRAM copy.
      const auto *nl = static_cast<const char *>(memchr(row, '\n', used - offset)); // Reject torn rows.
      if (!nl || !scan.batteryDays.retain(row, nl - row, job.fromEpoch, job.toEpoch)) { // Respect the requested calendar and time.
        scan.batteryDays = DailyBatteryTrendRows{}; // Never mix partial cached rows into a fresh scan.
        return false; // Read the original rows if the reducer could not restore them.
      }
      offset += static_cast<size_t>(nl - row) + 1; // Advance over one complete measurement.
    }
    if(job.fromEpoch==first){ // Preserve offsets only in the original day slots.
      scan.positions=positions; // Leave the last complete copy intact during an aborted append.
      if(scan.positions.count)scan.positions.sources[scan.positions.count-1]={0,size,modified}; // Advance the active source description.
    }else scan.positions.format=0; // A narrower reporting period cannot seed the full week.
    if (size > end) { // Only records appended since the last completed reduction require parsing.
      addTrendHistoryPath("/trends.csv", size); // Start a bounded slice on the current file.
      scan.activePath.startBytes = end; // Continue after the last complete newline.
      scan.activePath.headerRequired = false; // The CSV header precedes this suffix.
      scan.phase = TrendHistoryPhase::SCANNING; // Let the normal worker enforce write priority and time limits.
    } // A file of unchanged size already has every requested sample.
    scan.directoryChecked = scan.useArchiveDirectory = scan.currentPathVisited = true; // The completed summary already covers archived readings.
    scan.archivePosition = retainedTrendPaths.size(); // Do not reopen historical files on refresh.
    scan.cacheCurrentEnd = size; // A successful tail reduction advances the cursor atomically.
    scan.batteryLastEpoch = last; // Carry the high-water mark across an unchanged read.
    historyCacheHit = true; // Expose reuse to the existing History diagnostics.
    historyCacheTailBytes = size - end; // Distinguish unchanged data from incremental reads.
    return true; // The worker still finalizes the exact response normally.
  }
  void publish(const TrendHistoryJob &job,const TrendHistoryScanner &scan) { // Called only after a complete reduction.
    if (!job.prepareBatteryWeek) { // Background preparation must not replace the foreground measurement.
      requestDirect = false; // An ordinary request completed through the worker.
      requestMs = millis() - job.queuedMs; // Include public queueing but exclude speculative work before a tap.
      requestRows = job.scannedRows; // Include any rows inherited from a promoted scan.
      requestPoints = job.exactRecords; // Record the actual number of selected readings.
      requestReused = historyCacheHit; // A cached result can still include an appended suffix.
    }
    if (!scan.fullBatteryWeek || !scan.cacheCurrentEnd || job.result.length() > DailyBatteryTrendRows::maximumBytes) return; // Narrow zooms cannot replace the full chart.
    if (generation == scan.generation && archive == logArchiveSequence && first == job.fromEpoch && end == scan.cacheCurrentEnd) { // An earlier scan may already include a concurrent append.
      savedSamples = scan.batterySamplesAtStart; // Remember the observed commit count even when no new bytes remain.
      return; // Keep the existing allocation and validated cursor.
    }
    if (scan.generation != solsticeLogStorage.historyGeneration() || scan.archiveSequenceLimit != logArchiveSequence) return; // A rotation requires a clean scan.
    if (scan.batteryLastEpoch > job.toEpoch) return; // A clipped response cannot represent every sample up to the captured offset.
    File source = openTrendHistoryFile("/trends.csv"); // Confirm the exact cursor is a record boundary.
    if (!source) return; // A transient card error leaves the last valid result alone.
    uint8_t boundary = 0; // Check the last committed byte without consuming the next sample.
    const bool complete = seekTrendHistoryFile(source,scan.cacheCurrentEnd-1U) && source.read(&boundary,1)==1 && boundary=='\n'; // Never advance into an unfinished row.
    closeTrendHistoryFile(source); // No SD handles remain open between requests.
    if (!complete) return; // Revisit the incomplete suffix when logging catches up.
    if (!rows && job.result.length()) { // Keep a legitimately empty week without allocating any storage.
      rows.reset(static_cast<char *>(ps_malloc(DailyBatteryTrendRows::maximumBytes))); // Use at most 7,182 bytes of external RAM per controller.
      if (!rows) return; // The completed response remains valid if caching is unavailable.
    }
    retainedPoints = job.exactRecords; // Associate the count with the same generation and byte boundary as the payload.
    used = job.result.length(); // Publish an empty week explicitly when no valid measurements exist.
    if (used) memcpy(rows.get(), job.result.c_str(), used); // Reuse the same allocation on each incremental refresh.
    first = job.fromEpoch; last = scan.batteryLastEpoch; end = scan.cacheCurrentEnd; // Commit the exact time and byte bounds.
    savedSamples = scan.batterySamplesAtStart; // Do not hide later writes by reading a newer counter at publication.
    generation = scan.generation; archive = scan.archiveSequenceLimit; // Tie every retained row to this boot and card.
    positions=scan.positions; // Advance the offsets with the same measurements.
    pendingWrite=true;requestedDay=0; // Only the unlocked worker may write or verify the SD positions.
  }
  bool serviceIdle(uint32_t now) { // A full rebuild is needed once when no valid index exists.
    if(!systemEpoch() || !flashLoggingOnline || !solsticeLogStorage.isMicroSd() || now<15000U)return false; // Keep boot and first control service ahead of optional work.
    const uint32_t committed = trendSamplesSaved.load(std::memory_order_relaxed); // A new sample can change the daily closing value or maximum.
    if(lastAttempt && now-lastAttempt<60000U && attemptedSamples==committed)return false; // Retry unchanged failures once a minute while immediately accepting new data.
    const uint32_t today=reportingDayStart(systemEpoch());if(today<6U*86400U)return false; // Require a valid reporting week.
    if (end && first == today - 6U*86400U && archive == logArchiveSequence && generation == solsticeLogStorage.historyGeneration() && // Only reuse a complete result from this exact card and calendar.
        savedSamples == trendSamplesSaved.load(std::memory_order_relaxed)) return false; // No new samples require an idle card read.
    for(auto &job:trendHistoryJobs)if(job.state==TrendHistoryJobState::FREE){ // Respect the same finite job pool as interactive requests.
      attemptedSamples=committed; // Coalesce multiple appends before the next idle slice.
      lastAttempt=now;job.pairSpec="jbd\tsoc\njbd\tcell_delta";if(job.pairSpec.length()!=22){job=TrendHistoryJob{};return false;} // Only the two documented battery metrics.
      job.fromEpoch=today-6U*86400U;job.toEpoch=today+86399U;job.batteryDays=job.prepareBatteryWeek=job.grouped=job.exact=true; // Scan the entire present day including any new committed suffix.
      job.sequence=trendHistoryNextSequence++;job.queuedMs=job.lastPollMs=now;job.state=TrendHistoryJobState::QUEUED;return true; // ID zero cannot be polled by a browser.
    } // Try later if an interactive request owns the available slots.
    return false; // Allow normal index maintenance.
  } // Background work is bounded by the existing time and read budgets.
}; // BatteryWeek contains no device commands or client-specific state.
static BatteryWeek batteryWeek; // Share the checked chart between the worker and foreground requests.
void serviceBatteryWeekStorage(){batteryWeek.serviceStorage();} // Execute card seeks outside controller ownership. // Shared across both phones and the laptop.

// Hold one original SOC row per closed reporting day. The weekly reader continues to own today's live data.
class ClosedBatteryCalendar { // One worker publishes and serves the same closed reporting days.
  DailyBatteryTrendRows days; // Winning rows stay in their original PSRAM allocation.
  uint32_t start=0, until=0, generation=0, archive=0, attempted=0; // The end is exclusive.
  static constexpr uint32_t day=86400U; // The first positive reporting midnight determines the slot origin.
  static uint32_t origin(uint32_t stop) { return stop%day ? stop%day : day; } // Accept every retained reporting date.
  static uint32_t boundary() { // Keep this calendar independent of the browser's clock.
    if (!systemEpoch()) return 0; // Never publish a relative date without a trustworthy clock.
    const uint32_t today=reportingDayStart(systemEpoch()); // Use the same offset as the weekly reducer.
    return today>=89U*day?today-6U*day:0U; // The week starts at the first excluded midnight.
  } // No day is shared by both readers.
 public:
  uint32_t hits=0, buildMs=0, rowsRead=0, points=0; // Separate preparation from browser work.
  bool ready() const { // Eligibility is checked on every request.
    return until && until==boundary() && generation==solsticeLogStorage.historyGeneration() && archive==logArchiveSequence && solsticeLogStorage.isMicroSd(); // Never reuse another volume or date range.
  } // Every eligible row covers a closed date.
  bool serve(const TrendHistoryJob &job,DailyBatteryTrendRows &result) { // Only complete reporting dates can reuse a closing reading.
    if (!ready() || job.fromEpoch<start || job.toEpoch>=until || job.toEpoch<job.fromEpoch) return false; // Leave exact partial intervals to the source reader.
    if ((job.fromEpoch-start)%day || (job.toEpoch+1U-start)%day) return false; // Both endpoints must align to day boundaries.
    if (!result.copyDays(days,(job.fromEpoch-start)/day)) return false; // Preserve empty slots in their original position.
    ++hits; return true; // The existing serializer and checksum still own the response.
  } // No source opens or seeks are needed.
  void publish(const TrendHistoryJob &job,TrendHistoryScanner &scan) { // Publish only a complete, successful scan of the correct source.
    const uint32_t stop=boundary(); // A scan can cross a reporting midnight.
    if (!stop || job.fromEpoch!=origin(stop) || job.toEpoch!=stop-1U || !scan.microSd || historyCacheHit) return; // A served request has no new data.
    if (scan.generation!=solsticeLogStorage.historyGeneration() || scan.archiveSequenceLimit!=logArchiveSequence) return; // Discard invalidated work.
    days=std::move(scan.batteryDays); start=job.fromEpoch; until=stop; // Transfer the external slots without another allocation.
    generation=scan.generation; archive=scan.archiveSequenceLimit; // Pin the source identity until the next rotation.
    buildMs=millis()-scan.startedMs; rowsRead=job.scannedRows; points=job.exactRecords; // Only count verified published records.
  } // No additional SD files or writes.
  bool prepare(uint32_t now) { // Run behind live readings, charge decisions, settings and foreground charts.
    if (!flashLoggingOnline || !solsticeLogStorage.isMicroSd() || now<15000U || ready() || (attempted && now-attempted<60000U)) return false; // Bound retries after preemption.
    const uint32_t stop=boundary(); if (!stop) return false; // Wait for valid reporting dates.
    for (auto &job:trendHistoryJobs) if (job.state==TrendHistoryJobState::FREE) { // Use the existing preemptible History queue.
      attempted=now; job.pairSpec="jbd\tsoc"; // Use the exact metric selected on the dashboard.
      if (job.pairSpec.length()!=7) { job=TrendHistoryJob{}; return false; } // Never queue an empty selector.
      job.fromEpoch=origin(stop); job.toEpoch=stop-1U; // Always stop before the verified live week.
      job.levelsOnly=job.batteryDays=job.prepareBatteryWeek=job.grouped=job.exact=true; // Share the indexed reader and its preemption policy.
      job.sequence=trendHistoryNextSequence++; job.queuedMs=job.lastPollMs=now; job.state=TrendHistoryJobState::QUEUED; // Publish last.
      return true; // A matching browser request can take ownership of this exact scan.
    } // Do not evict any outstanding user work.
    return false; // Existing requests retain priority.
  } // Only the History worker calls prepare.
}; // Scope the calendar to the controller's own History storage.
static ClosedBatteryCalendar closedBatteryCalendar; // One calendar shared across all browsers.
