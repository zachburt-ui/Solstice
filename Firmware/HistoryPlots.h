#pragma once
// Reduce daily battery rows and display samples on the existing History worker.
class DailyBatteryTrendRows {
  struct Day { uint32_t socEpoch=0; double spread=-1; String socRow,spreadRow; }; // Two measured representatives per reporting day.
  struct Level { uint32_t epoch; uint16_t length; char row[TREND_HISTORY_MAX_ROW_BYTES]; }; // Preserve the source record, including its actual timestamp.
  struct ReleaseLevels { // A pointer per calendar day keeps empty periods inexpensive.
    size_t count; // The allocated directory determines the cleanup bound.
    void operator()(Level **items) const { // The reducer can move its directory directly into the shared calendar.
      for(size_t i=0;i<count;++i)if(items[i])free(items[i]); // Only valid days own a row.
      free(items); // Release the external directory last.
    } // A new generation never shares old row storage.
  }; // Compatible with unique ownership during cancellation.
  std::unique_ptr<Level*,ReleaseLevels> levels_{nullptr,ReleaseLevels{0}}; // One pointer per possible date, including gaps.
  size_t validLevels_=0; // Keep the preparation count without serializing an unbounded response.
  Level *entry(size_t index) { // Called only after validating the reporting window.
    auto &p=levels_.get()[index]; // Missing dates do not allocate row storage.
    if(!p){p=static_cast<Level *>(ps_malloc(sizeof(Level)));if(p){p->epoch=0;++validLevels_;}} // Allocate only when a measurement exists.
    return p; // A failed allocation invalidates the complete job.
  } // Keep the exact source bytes and epoch together.
  size_t count_=0; // Limit allocation to the requested period.
  std::array<Day,7> days_{}; // Fixed seven-day capacity; no input-driven growth.
  static bool fieldEquals(const char *begin,const char *end,const char *value) { // Compare a complete CSV field.
    const size_t n=strlen(value);return end>=begin&&static_cast<size_t>(end-begin)==n&&!memcmp(begin,value,n); // Refuse prefix matches.
  }
public:
  bool levelsOnly() const {return levels_!=nullptr;} // The weekly reducer also computes peak cell spread.
  uint32_t validDays() const {return static_cast<uint32_t>(validLevels_);} // Report successful dates rather than elapsed calendar slots.
  bool beginLevels(uint32_t from,uint32_t to,bool prepareAll=false){ // Only an internal preparation may cover more than one page.
    if(!from||to<from||(!prepareAll&&to-from>=90U*86400U))return false; // Keep the public response bounded.
    levels_.reset();validLevels_=0;count_=(to-from)/86400U+1; // Reusing a reducer discards its prior directory.
    levels_.get_deleter().count=count_; // Destroy exactly the slots being allocated.
    auto **slots=static_cast<Level **>(ps_malloc(count_*sizeof(Level *))); // One pointer per date in external memory.
    if(!slots)return false; // Refuse a partial calendar.
    memset(slots,0,count_*sizeof(Level *)); levels_.reset(slots);return true; // Missing dates are null pointers.
  } // Source rows are allocated lazily.
  bool copyDays(const DailyBatteryTrendRows &calendar,size_t offset) { // Copy a bounded window of the stored calendar.
    if (!levels_ || !calendar.levels_ || offset>calendar.count_ || count_>calendar.count_-offset) return false; // Reject partial coverage.
    for(size_t i=0;i<count_;++i){ // At most 90 days in a public response.
      const Level *row=calendar.levels_.get()[offset+i];if(!row)continue; // Preserve holes.
      Level *out=entry(i);if(!out)return false; // Never mark an incomplete copy as a hit.
      out->epoch=row->epoch;out->length=row->length;memcpy(out->row,row->row,row->length); // Copy only measured bytes.
    } // The response does not retain pointers to mutable controller state.
    return true; // Keep the normal checksum and serialization path.
  } // No reconstruction or interpolation.
  bool needs(uint32_t from,uint32_t to,uint32_t lo,uint32_t hi) const { // Prove that skipping this block cannot hide a later reading.
    if(!levels_)return true; // Weekly spread must still see every candidate.
    lo=max(lo,from);hi=min(hi,to);if(lo>hi)return false; // Clip unknown and crossing timestamps to the requested dates.
    for(size_t d=(lo-from)/86400U;d<=(hi-from)/86400U;++d){ // A block can cross midnight or contain clock corrections.
      const uint64_t limit=static_cast<uint64_t>(from)+(d+1)*86400ULL-1; // Avoid wrap near the epoch limit.
      if(!levels_.get()[d]||levels_.get()[d]->epoch<=min(limit,static_cast<uint64_t>(hi)))return true; // Include ties and missing dates.
    } // Every candidate has an earlier timestamp than the retained rows.
    return false; // Skip only a validated block.
  }
  static constexpr size_t maximumBytes=14*(TREND_HISTORY_MAX_ROW_BYTES+1); // Keep one small checked final page.
  bool retain(const char *row,size_t length,uint32_t start,uint32_t endEpoch,uint8_t *winner=nullptr) { // Accept only valid recorded battery measurements in the requested interval.
    if(!row||!length||length>TREND_HISTORY_MAX_ROW_BYTES||!start||endEpoch<start)return true; // Ignore malformed input without inventing values.
    const char *fields[8]={row};const char *ends[8]={};const char *end=row+length; // Bound all parsing to the complete source row.
    if(end>row&&end[-1]=='\r')--end; // Accept historical CRLF log rows as well as LF.
    for(size_t i=0;i<7;++i){ends[i]=static_cast<const char*>(memchr(fields[i],',',end-fields[i]));if(!ends[i])return true;fields[i+1]=ends[i]+1;}ends[7]=end; // Require the existing eight-column trend shape.
    if(!fieldEquals(fields[3],ends[3],"jbd")||fieldEquals(fields[2],ends[2],"unsynced"))return true; // Preserve the configured battery logger identity and time-validity rule.
    if(!fieldEquals(fields[7],end,"fresh")&&!fieldEquals(fields[7],end,"measured"))return true; // Reject stale and unavailable observations.
    const bool soc=fieldEquals(fields[4],ends[4],"soc"),spread=fieldEquals(fields[4],ends[4],"cell_delta"); // Separate the two statistics.
    if((!soc&&!spread)||(soc&&!fieldEquals(fields[6],ends[6],"%"))||(spread&&!fieldEquals(fields[6],ends[6],"mV")))return true; // Never mix units or measurements.
    if(fields[0]==ends[0])return true;uint64_t rawEpoch=0; // Decode the bounded original epoch without accepting overflow or a malformed timestamp.
    for(const char *p=fields[0];p<ends[0];++p){if(*p<'0'||*p>'9')return true;rawEpoch=rawEpoch*10+static_cast<unsigned>(*p-'0');if(rawEpoch>UINT32_MAX)return true;}
    if(rawEpoch<start||rawEpoch>endEpoch)return true;const size_t index=static_cast<size_t>((rawEpoch-start)/86400U);if(index>=(levels_?count_:days_.size()))return true; // Group by the same day boundary requested by the dashboard.
    char *numberEnd=nullptr;const double value=strtod(fields[5],&numberEnd); // The following comma bounds the numeric conversion.
    if(numberEnd==fields[5]||numberEnd!=ends[5]||!isfinite(value)||value<0||(soc&&value>100))return true; // Keep genuine zero readings and reject impossible SOC.
    if(levels_){ // The History summary only displays the daily closing percentage.
      if(!soc)return true; // Spread belongs only to the weekly reducer.
      Level *slot=entry(index);if(!slot)return false; // Skip no valid measurement on allocation failure.
      if(rawEpoch>slot->epoch){ // Keep the last valid measurement of the reporting day.
        slot->epoch=static_cast<uint32_t>(rawEpoch);slot->length=static_cast<uint16_t>(end-row); // Preserve the actual sample timestamp.
        memcpy(slot->row,row,slot->length); // Zoom and export retain the original bytes.
      } // An earlier observation cannot overwrite a later one.
      return true; // Invalid or earlier samples leave the winner intact.
    } // Continue through the original weekly path.
    Day &day=days_[index];String &record=soc?day.socRow:day.spreadRow; // Retain the actual latest SOC or greatest spread.
    if((soc&&day.socEpoch>rawEpoch)||(spread&&day.spread>=value))return true; // Ignore older SOC or smaller spread, regardless of source order.
    const size_t used=static_cast<size_t>(end-row);if(!record.reserve(used))return false;record="";if(!record.concat(row,used)||record.length()!=used)return false; // Refuse allocation failure rather than publish a partial summary.
    if(winner)*winner=static_cast<uint8_t>(index*2U+(soc?0U:1U)); // Associate a source offset only after its reading wins the daily comparison.
    if(soc)day.socEpoch=static_cast<uint32_t>(rawEpoch);else day.spread=value;return true; // Update the winning statistic only after retaining its row.
  }
  bool finish(String &out,uint32_t &records) const { // Emit only the measured winning rows through the established checked CSV page.
    if(levels_){ // A maximum of 90 original rows fits one checked 64 KiB response.
      records=0;out=""; // Never include bytes left over from another job.
      for(size_t i=0;i<count_;++i){ // Return increasing reporting dates even when reading backwards.
        const auto *slot=levels_.get()[i];if(!slot)continue; // Missing dates have no synthetic rows.
        if(!out.concat(slot->row,slot->length)||!out.concat('\n'))return false; // Refuse partial output.
        ++records; // Count only measured days.
      }
      return true; // Empty is a valid recorded result.
    } // The paired weekly response remains unchanged.
    records=0;out="";for(const Day &day:days_)for(const String *row:{&day.socRow,&day.spreadRow}){if(!row->length())continue;if(out.length()+row->length()+1>maximumBytes||!out.concat(*row)||!out.concat('\n'))return false;++records;}return true; // Empty days remain absent, never zero-filled.
  }
};


// Legacy plots use 384 bins. Paged plots use at most 128 per measurement in external RAM. The checked response
// uses the request's pair ordinal rather than repeating long device names.
// It is explicitly a plot representation, not an export of individual samples.
class TrendPlotReduction {
  struct Bin { double sum=0,minimum=0,maximum=0,lastValue=0; uint64_t times=0; uint32_t first=0,last=0,count=0; uint16_t next=0; bool gap=false; uint8_t switchKind=0; double firstValue=0; }; // Actual per-bin statistics and observed coverage.
  struct Previous { double value=0; uint32_t epoch=0; }; // Consecutive valid yield readings only.
  struct Free { void operator()(Bin *p) const {if(p)heap_caps_free(p);} }; // Move-only owner of the PSRAM allocation.
  std::unique_ptr<Bin,Free> bins_; std::array<Previous,16> previous_{}; char units_[16][16]{}; // No internal-RAM reservoir or additional task.
  std::array<uint16_t,16> splits_{}; // Bound each series independently so a cycling heater cannot exhaust the other plots.
  size_t limit_=384; // Permit extra working bins only while creating an hourly archive record.
  uint32_t anchor_=0; // Align long windows so the same hour can be shared across date ranges.
  uint32_t start_=0,end_=0,width_=0,cadence_=60;size_t series_=0,per_=0,used_=0;uint8_t mode_=0; // Explicit bounded request geometry.
  static bool equal(const char *a,const char *b,const char *v){return static_cast<size_t>(b-a)==strlen(v)&&!memcmp(a,v,b-a);} // Compare complete fields.
public:
  struct Block { // Fixed 40-byte browser record, with absolute timestamps and no pointers.
    double sum=0; // Keep the weighted sum precise across log rotation.
    float firstValue=0,low=0,high=0,lastValue=0; // Source readings have single precision on the controller.
    unsigned first=0,last=0,count=0,flags=0; // Preserve actual measurement times, gaps and discrete states.
    void add(unsigned t,double v,unsigned cadence){ // Update one stored interval per committed reading.
      if(!count){first=t;firstValue=low=high=static_cast<float>(v);} // Begin at the first measured sample.
      else if(t>last&&t-last>max(cadence+5U,cadence*7U/4U))flags|=1U; // A discontinuity must survive display reduction.
      last=t;lastValue=static_cast<float>(v);low=min(low,lastValue);high=max(high,lastValue);sum+=v;++count; // Never average existing averages.
    } // End fixed interval update.
  }; // Discrete series retain the original transition list instead.
  static_assert(sizeof(Block)==40,"History block layout changed"); // The browser reads explicit little-endian offsets.
  struct Grid { // Keep the latest rolling day plus a boundary margin for each source.
    static constexpr size_t days=5,minutes=312; // A 96-hour archive can overlap five reporting dates.
    Block day[days]{},five[minutes]{}; // One bounded allocation outside internal memory.
    void add(unsigned t,double v,unsigned cadence){ // Roll only the slot that has actually expired.
      auto &shortBin=five[(t/300U)%minutes]; // Index aligned five-minute measurements in constant time.
      if(shortBin.count&&shortBin.first/300U!=t/300U)shortBin=Block{}; // Forget the previous turn of the ring.
      shortBin.add(t,v,cadence); // Preserve the last 26 hours for rolling detail.
      day[(reportingDayStart(t)/86400U)%days].add(t,v,cadence); // Use the same reporting day as Energy.
    } // End graph summary update.
  }; // Retained independently of the panel selection.
  struct FreeGrid {void operator()(Grid *g)const{if(g){g->~Grid();heap_caps_free(g);}}}; // Release external memory on generation changes.
  std::unique_ptr<Grid,FreeGrid> grid; // Only the one-pass writer owns supplementary levels.
  bool recording=false,transitionOverflow=false; // A truncated state list cannot be advertised as exact.
  bool enableRecording(){recording=true;return true;} // Allocate only for actual continuous readings.
  bool digital()const{return !strcmp(units_[0],"bool")||!strcmp(units_[0],"flags")||!strcmp(units_[0],"cycles");} // State changes must preserve their timestamps.
  template<class Emit> bool emitHours(Emit emit)const{ // Export verified hourly segments in observation order.
    if(!bins_||series_!=1||width_!=3600U||transitionOverflow)return false; // Never export a partly restored series.
    for(size_t j=0;j<per_;++j){ // Each hour can have multiple disjoint states.
      for(size_t k=j;;){ // Check every stored link before traversal.
        const Bin &v=bins_.get()[k]; // This source has no cross-series links.
        if(v.count){ // Keep empty slots out of the response.
          Block out{v.sum,static_cast<float>(v.firstValue),static_cast<float>(v.minimum),static_cast<float>(v.maximum),static_cast<float>(v.lastValue),static_cast<unsigned>(v.first),static_cast<unsigned>(v.last),static_cast<unsigned>(v.count),static_cast<unsigned>(v.gap)|(static_cast<unsigned>(v.switchKind)<<1)}; // Convert private bins to the stable wire format.
          if(!emit(out))return false; // Propagate the response limit to the caller.
        } // End nonempty segment.
        if(!v.next)break; // Last linked segment in this hour.
        if(v.next<=k||v.next>=used_)return false;k=v.next; // Reject damaged offsets.
      } // End segment chain.
    } // End hourly directory.
    return true; // All segments were checked.
  } // End block traversal.
  static double reading(const char *begin,const char *end,char **parsed){ // The logger writes short fixed-point decimals in almost every row.
    const char *p=begin;const bool neg=p!=end&&*p=='-';if(neg)++p; // Keep the sign out of the integer accumulator.
    uint32_t digits=0,scale=1;bool fractional=false;unsigned count=0; // Nine decimal digits fit without wrapping.
    for(;p<end;++p){ // Accept the logger's normal numeric representation directly.
      if(*p=='.'&&!fractional){fractional=true;continue;} // Record the decimal point once.
      if(*p<'0'||*p>'9'||count>=9)return strtod(begin,parsed); // Preserve support for scientific and older numeric records.
      digits=digits*10U+static_cast<unsigned>(*p-'0');if(fractional)scale*=10U;++count; // Count only actual decimal digits.
    } // Stop at the known field boundary.
    *parsed=const_cast<char *>(count?end:begin);const double result=scale==1?double(digits):double(digits)/scale;return neg?-result:result; // Empty numeric fields remain invalid.
  } // End the bounded numeric decoder.
  static constexpr size_t maximumBins=384, maximumBytes=TREND_EXACT_PAGE_BYTES; // One checked response, irrespective of the number of source rows.
  bool begin(uint32_t from,uint32_t to,size_t count,uint8_t mode,uint32_t cadence){ // Allocate only the actual selected geometry.
    if(!from||to<from||!count||count>16||mode<1||mode>3)return false; // Reject invalid requests before touching storage.
    const bool detailed=mode==3; // Detailed clients consume several checked pages from the same reduction.
    mode_=detailed?1:mode;start_=from;end_=to;series_=count;cadence_=max(uint32_t(10),cadence); // Preserve the actual logger cadence for gap handling.
    const uint32_t span=to-from+1U;const size_t target=detailed?96:min(size_t(96),(mode==1?maximumBins-(count>=8?144:72):maximumBins)/count); // Keep the display response bounded across comparisons.
    width_=mode==2?7200U:max(uint32_t(60),static_cast<uint32_t>(((span+target-1)/target+59U)/60U*60U)); // Minute-aligned analog windows or the existing two-hour solar bins.
    anchor_=start_;limit_=detailed?128U*count:maximumBins; // Keep short windows and yield increments exact.
    if(mode_==1&&(span>=6U*86400U||(span>=86400U&&width_>=3600U))){ // Only long-range display plots consume hourly statistics.
      anchor_-=anchor_%3600U; // The first visible interval can be shorter than its neighbours.
      width_=((to-anchor_)/target/3600U+1U)*3600U; // No hour may straddle display bins.
    } // Original rows remain available for detailed views.
    return allocate(); // Use the same accounting on fresh and archived readings.
  } // Finish the requested display grid.
  bool allocate(){ // Bound the allocation before touching external RAM.
    per_=(end_-anchor_)/width_+1U;if(!per_||per_*series_>limit_)return false; // Reject inconsistent dimensions.
    splits_.fill(0);used_=per_*series_;memset(units_,0,sizeof(units_));previous_.fill({}); // Never reuse a previous request's units or counter baseline.
    Bin *buffer=static_cast<Bin*>(heap_caps_malloc(limit_*sizeof(Bin),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));if(!buffer)return false; // Leave internal DMA memory alone.
    for(size_t i=0;i<used_;++i)new(&buffer[i]) Bin{};bins_.reset(buffer);return true; // Start with no samples.
  } // End grid initialization.
  bool hours(uint32_t first,uint32_t last,size_t count,uint32_t cadence){ // Build the reusable representation only for measured hours.
    if(!count||count>16||!first||last<first||last-first>=96U*3600U)return false; // Reject an invalid or oversized archive range.
    start_=anchor_=first-first%3600U;end_=last;series_=count;cadence_=cadence;width_=3600U;mode_=1; // Keep UTC alignment independent of the viewer.
    limit_=count*((last-anchor_)/3600U+1U+32U);return allocate(); // Keep room for state edges and recording breaks per series.
  } // End hourly grid setup.
  size_t length() const {return used_*sizeof(Bin);} // Persist only initialized bins.
  uint8_t *bytes(){return reinterpret_cast<uint8_t *>(bins_.get());} // Card data never contains pointers.
  char *unitData(){return &units_[0][0];} // Store the unit alongside its ordered measurement.
  bool reserveHours(size_t count){ // Only a single recorded measurement can grow beyond its initial scratch space.
    if(count<=limit_)return true; // Most measurements never need more than the original allocation.
    if(!bins_||series_!=1||width_!=3600U||count>1536U)return false; // Fit the worst individual stream in one 64 KiB response.
    const size_t capacity=(count+63U)&~size_t(63U); // Add slots only for the measurements that change often.
    const size_t bytes=capacity*sizeof(Bin); // Keep the old allocation valid until the replacement is ready.
    if(heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)<=1536U*1024U+bytes)return false; // Reserve memory for the controller and live traffic.
    auto *next=static_cast<Bin*>(heap_caps_malloc(bytes,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));if(!next)return false; // Never spill into DMA memory.
    for(size_t i=0;i<used_;++i)new(&next[i]) Bin(bins_.get()[i]); // Links are indices and survive relocation.
    bins_.reset(next);limit_=capacity;return true; // Replace the buffer only after copying all active entries.
  } // Keep the archive and live representations identical.
  bool restoreLength(size_t n){ // Reject malformed chains before iterating them.
    if(n%sizeof(Bin)||n/sizeof(Bin)<per_*series_||!reserveHours(n/sizeof(Bin)))return false; // Check the payload extent first.
    used_=n/sizeof(Bin);return true; // The caller checks the payload before merging.
  } // End record bounds check.
  bool acceptsHours()const{return mode_==1&&width_>=3600U&&width_%3600U==0&&anchor_%3600U==0;} // Only merge hourly bins that fit the requested resolution.
  size_t recordedLength(uint32_t last)const{ // Omit unused future hours from the single-series record.
    if(!bins_||last<anchor_||last>end_||series_!=1||width_!=3600U)return 0; // Only hourly records can be shortened.
    return used_==per_?((last-anchor_)/3600U+1U)*sizeof(Bin):length(); // Keep every linked transition and its original index.
  } // End serialization size.
  bool mergeHours(const TrendPlotReduction &src,size_t target=SIZE_MAX,size_t beginHour=0,size_t endHour=SIZE_MAX){ // Map a single recorded measurement to the caller’s requested series.
    const bool one=target!=SIZE_MAX; // A whole group is still supported by the reducer. // Combine disjoint hours using sample counts instead of averaging averages.
    if(mode_!=1||(one?(target>=series_||src.series_!=1):series_!=src.series_)||src.width_!=3600U||width_%3600U||anchor_%3600U)return false; // Only compatible grids can be composed.
    for(size_t k=0;k<src.series_;++k){ // Visit each source once.
      const size_t i=one?target:k; // Keep the chosen order independent of storage order. // Match the same device and metric order validated by the reader.
      const char *unit=src.units_[k];if(!memchr(unit,0,16))return false; // Reject unterminated units.
      if(*unit&&*units_[i]&&strcmp(unit,units_[i]))return false; // Never mix unit changes into one number.
      if(*unit)memcpy(units_[i],unit,16); // Adopt the verified source unit.
      for(size_t j=beginHour;j<src.per_&&j<endHour;++j){ // Cut hours are read directly and must never be counted twice. // Read the intervals for one series in time order.
        size_t index=k*src.per_+j; // Each hour owns its own transition chain.
        for(;;){ // Merge individual transitions while display room remains.
          const Bin &v=src.bins_.get()[index]; // Borrow an already checked interval.
          if(v.count){ // Ignore empty hours without inventing zero readings.
            if(v.first<start_||v.last>end_||v.last<v.first||(v.first-anchor_)/width_!=(v.last-anchor_)/width_)return false; // Never clip a statistic at an unknown sample.
            Bin *dest=segmentFor(i,v.first,v.firstValue,v.switchKind); // Preserve a state edge at an hour boundary.
            if(!dest)return false; // Reject invalid bucket arithmetic.
            if(!dest->count){bool gap=dest->gap;*dest=v;dest->gap|=gap;dest->next=0;} // Keep chains local to this plot.
            else{ // Weight adjacent hours by their actual sampling frequency.
              dest->minimum=min(dest->minimum,v.minimum);dest->maximum=max(dest->maximum,v.maximum); // Retain both extrema.
              dest->sum+=v.sum;dest->times+=v.times;dest->count+=v.count;dest->gap|=v.gap; // Carry coverage and measured breaks.
              if(v.last>=dest->last){dest->last=v.last;dest->lastValue=v.lastValue;} // Digital readouts always show the latest measurement.
              dest->first=min(dest->first,v.first); // Preserve actual coverage.
            } // End accumulation.
          }else if(v.gap){ // A whole hour of rejected readings still interrupts a trace.
            const uint32_t t=src.anchor_+j*3600U;if(t>=anchor_&&t<=end_)bins_.get()[i*per_+(t-anchor_)/width_].gap=true; // Record missing data.
          } // End empty hour handling.
          if(!v.next)break; // No later state in this hour.
          if(v.next<=index||v.next>=src.used_)return false;index=v.next; // Reject cycles and out-of-bounds links.
        } // End transitions.
      } // End source hours.
    } // End selected series.
    return true; // Every included hour was merged exactly once.
  } // End hourly merge.
  Bin *segmentFor(size_t series,uint32_t epoch,double value,uint8_t kind){ // Share transition and gap logic with original rows.
    const size_t bucket=(epoch-anchor_)/width_;if(bucket>=per_)return nullptr; // Keep all writes inside this series.
    Bin *segment=&bins_.get()[series*per_+bucket];while(segment->next)segment=&bins_.get()[segment->next]; // Locate the latest state.
    const bool change=segment->count&&((kind==1&&value!=segment->lastValue)||(kind==2&&((value>0)!=(segment->lastValue>0)))); // Compare flags and heater activity correctly.
    const bool separated=segment->count&&epoch>segment->last&&epoch-segment->last>max(cadence_+5U,cadence_*7U/4U); // A real sampling gap breaks the trace.
    const bool split=mode_==1&&segment->count&&(epoch>segment->last||(recording&&epoch==segment->last&&change))&&(change||separated); // Preserve transitions that share a timestamp too.
    if(recording&&split&&used_==limit_){ // Grow only the exhausted stream while recording.
      const size_t tail=segment-bins_.get(); // No pointer into the previous allocation survives growth.
      if(reserveHours(used_+1U))segment=&bins_.get()[tail]; // Restore the chain tail before appending the new interval.
    } // The ordinary query reducer remains fixed in size.
    if(split&&used_<limit_&&splits_[series]<limit_/series_-per_){ // Share the spare capacity fairly.
      ++splits_[series];segment->next=static_cast<uint16_t>(used_++);segment=new(&bins_.get()[segment->next]) Bin{}; // Preserve transition time.
    }else if(recording&&change){transitionOverflow=true;segment->gap=true;} // Mark unrepresentable transitions for original-detail retrieval.
    else if(mode_==1&&(separated||(segment->count&&epoch<segment->last)))segment->gap=true; // Never conceal missing coverage.
    if(!segment->count){segment->firstValue=value;segment->switchKind=kind;}return segment; // Record the starting state for later merging.
  } // End segment selection.
  bool retain(size_t series,const char *row,size_t length,uint32_t epoch,const char *expectedDevice=nullptr,const char *expectedMetric=nullptr,TrendPlotReduction *also=nullptr){ // The caller has already selected the precise recorded pair.
    if(!bins_||series>=series_||epoch<start_||epoch>end_||!length)return false; // Fail rather than publish an incomplete summary.
    const char *field[8]={row},*end[8]={};const char *stop=row+length;if(stop>row&&stop[-1]=='\r')--stop; // Bound parsing to this original CSV row.
    for(size_t i=0;i<7;++i){end[i]=static_cast<const char*>(memchr(field[i],',',stop-field[i]));if(!end[i])return true;field[i+1]=end[i]+1;}end[7]=stop; // Reject truncated records.
    if(expectedDevice&&(!expectedMetric||!equal(field[3],end[3],expectedDevice)||!equal(field[4],end[4],expectedMetric)))return false; // Validate frame ownership in the same pass that locates the value.
    if(field[0]==end[0])return true;uint64_t parsed=0;for(const char *c=field[0];c<end[0];++c){if(*c<'0'||*c>'9')return true;parsed=parsed*10+static_cast<unsigned>(*c-'0');if(parsed>UINT32_MAX)return true;}if(parsed!=epoch)return true; // Reject partially parsed timestamps before accumulating.
    const size_t unitBytes=end[6]-field[6]; // Power factor is a ratio and the logger intentionally leaves the unit empty.
    if(unitBytes>=sizeof(units_[0])||(!unitBytes&&!equal(field[4],end[4],"power_factor")))return false; // Keep the bound and require units for dimensional measurements.
    if(units_[series][0]){if(strlen(units_[series])!=unitBytes||memcmp(units_[series],field[6],unitBytes))return false;}else{memcpy(units_[series],field[6],unitBytes);units_[series][unitBytes]=0;}
    char *numberEnd=nullptr;double value=reading(field[5],end[5],&numberEnd); // The comma at the field boundary stops conversion.
    const bool valid=numberEnd!=field[5]&&numberEnd==end[5]&&isfinite(value)&&isfinite(static_cast<float>(value))&&!equal(field[2],end[2],"unsynced")&&field[7]!=end[7]&&!equal(field[7],end[7],"stale")&&!equal(field[7],end[7],"unknown")&&!equal(field[7],end[7],"invalid")&&!equal(field[7],end[7],"unavailable")&&!equal(field[7],end[7],"unsynced"); // Match the existing graph validity filter, including explicitly labelled estimates and configured values.
    const bool discrete=equal(field[6],end[6],"bool")||equal(field[6],end[6],"cycles")||equal(field[6],end[6],"flags"); // Report digital states by latest value.
    const bool heater=equal(field[4],end[4],"heater_power")&&equal(field[6],end[6],"W"); // Split an actual heater transition.
    const uint8_t kind=discrete?1:heater?2:0; // Distinguish a step change from ordinary power variation.
    if(also){ // Reuse the validated row while materializing a segment for the first time.
      if(!also->units_[series][0])memcpy(also->units_[series],units_[series],16); // Both grids use the same checked unit.
      if(!also->observe(series,epoch,value,valid,kind))return false; // Never parse an original twice.
    } // End first-time materialization.
    return observe(series,epoch,value,valid,kind); // Update the display at the same time.
  } // End single-pass parsing.
  bool observe(size_t series,uint32_t epoch,double value,bool valid,uint8_t kind){ // Incorporate one decoded sample.
    if(epoch<start_||epoch>end_||series>=series_)return false; // Keep corrupt frame limits out of the plot.
    if(mode_==2){ // Convert observed counter movement into actual increments.
      if(strcmp(units_[series],"kWh"))return false; // Match the expected cumulative unit.
      auto &prev=previous_[series];if(!valid||value<0){prev={};return true;}if(prev.epoch&&epoch<prev.epoch)return false; // Restart the baseline across unusable observations.
      const bool increment=prev.epoch&&epoch>prev.epoch&&epoch-prev.epoch<=7200U&&value>=prev.value;const double delta=value-prev.value;prev={value,epoch};if(!increment)return true;value=delta; // Exclude counter resets.
    } // End yield conversion.
    if(!valid){ // Mark a gap without introducing a state transition.
      Bin *gap=&bins_.get()[series*per_+(epoch-anchor_)/width_];while(gap->next)gap=&bins_.get()[gap->next];gap->gap=true;return true; // No invented zero.
    } // End quality gate.
    if(recording&&kind!=1){ // Do not allocate analog grids for discrete series.
      if(!grid){ // Allocate once after a validated sample and respect external memory headroom.
        if(heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)<=1536U*1024U+sizeof(Grid))return false; // Preserve work space for controls and readers.
        auto *memory=heap_caps_malloc(sizeof(Grid),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);if(!memory)return false; // Never fall back to small internal RAM.
        grid.reset(new(memory) Grid{}); // Start with no measured buckets.
      } // The live and archive writers use identical arithmetic.
      grid->add(epoch,value,cadence_); // No additional CSV parse or chart-triggered scan.
    } // End fixed-resolution preparation.
    auto *segment=segmentFor(series,epoch,value,kind);if(!segment)return false; // Preserve transitions within available bins.
    Bin &bin=*segment; // Retain the real endpoints, range and mean on each side separately.
    if(!bin.count){bin.minimum=bin.maximum=value;bin.first=bin.last=epoch;bin.lastValue=value;} // Initialize from a real measurement, including zero.
    if(epoch>=bin.last){bin.last=epoch;bin.lastValue=value;}bin.first=min(bin.first,epoch);bin.minimum=min(bin.minimum,value);bin.maximum=max(bin.maximum,value);bin.sum+=value;bin.times+=epoch;++bin.count;return isfinite(bin.sum); // Keep actual extrema, sample count, average and last value.
  }
  bool finish(String &out,uint32_t &records,size_t firstSeries=0,size_t pastSeries=SIZE_MAX,bool append=false) const { // Publish a compact numeric row per nonempty bucket; no source points are invented.
    if(!append){records=0;out="";}if(!bins_)return false; // Only a successfully allocated reduction may publish.
    for(size_t i=firstSeries;i<min(series_,pastSeries);++i)for(size_t b=0;b<per_;++b){ // Emit every surviving segment in reporting order.
      for(const Bin *item=&bins_.get()[i*per_+b];item;item=item->next?&bins_.get()[item->next]:nullptr){ // Bound traversal by the allocated bins.
      const Bin &v=*item;if(!v.count)continue; // Omit empty intervals. // Entirely missing intervals are represented by absent buckets.
      char row[170];const uint32_t epoch=static_cast<uint32_t>(v.times/v.count),bucketStart=item==&bins_.get()[i*per_+b]?max(start_,static_cast<uint32_t>(anchor_+b*width_)):v.first; // Preserve the mean timestamp and the reporting window.
      const int n=snprintf(row,sizeof(row),"P,%u,%lu,%lu,%lu,%lu,%lu,%.9g,%.9g,%.9g,%.9g,%lu,%u,%s\n",static_cast<unsigned>(i),static_cast<unsigned long>(epoch),static_cast<unsigned long>(v.first),static_cast<unsigned long>(v.last),static_cast<unsigned long>(bucketStart),static_cast<unsigned long>(width_),mode_==2?v.sum:(!strcmp(units_[i],"bool")||!strcmp(units_[i],"cycles")||!strcmp(units_[i],"flags"))?v.lastValue:v.sum/v.count,v.minimum,v.maximum,v.lastValue,static_cast<unsigned long>(v.count),v.gap?1U:0U,units_[i]); // Use the sum for solar increments and exact measured statistics for analog plots.
      if(n<=0||static_cast<size_t>(n)>=sizeof(row)||out.length()+static_cast<size_t>(n)>maximumBytes||!out.concat(row,static_cast<unsigned>(n)))return false;++records; // Refuse allocation or size failure; never deliver a truncated chart as complete.
      }
    }return true; // Publish a fully bounded response, including a valid empty selection.
  }
};
