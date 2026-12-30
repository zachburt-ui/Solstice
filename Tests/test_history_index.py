"""Host coverage for the retained History index contract.

The ESP32 implementation is exercised separately by the production build and
installed endpoint trace. This test keeps the safety rules executable on the
workstation: block checksums, contiguous/full coverage, non-monotonic epoch
overlap, and conservative fallback for incomplete metadata.
"""

from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[1]
from test_firmware_contract import sketch_source
SOURCE = sketch_source("Flash_Logging.ino")
WEB = sketch_source("Web_Server.ino")


def checksum(start, end, minimum, maximum, rows):
    value = 2166136261
    for field in (start, end, minimum, maximum, rows):
        for shift in range(0, 32, 8):
            value ^= (field >> shift) & 0xFF
            value = (value * 16777619) & 0xFFFFFFFF
    return value


def valid_index(entries, csv_end):
    if not entries or entries[-1][1] != csv_end:
        return False
    previous_end = 0
    for start, end, minimum, maximum, rows, value in entries:
        if start == 0 or end <= start or end > csv_end or minimum > maximum:
            return False
        if previous_end and start != previous_end:
            return False
        if value != checksum(start, end, minimum, maximum, rows):
            return False
        previous_end = end
    return True


def selected_span(entries, csv_end, from_epoch, to_epoch):
    if not valid_index(entries, csv_end):
        return None
    selected = [entry for entry in entries
                if (not from_epoch or entry[3] >= from_epoch)
                and (not to_epoch or entry[2] <= to_epoch)]
    if not selected:
        return (csv_end, csv_end)
    return (min(entry[0] for entry in selected), max(entry[1] for entry in selected))


class HistoryIndexTests(unittest.TestCase):
    def test_closed_battery_calendar(self):
        import shutil, subprocess, tempfile
        plots = (ROOT/'Firmware/HistoryPlots.h').read_text(encoding='utf-8-sig')
        calendar = (ROOT/'Firmware/BatteryWeek.h').read_text(encoding='utf-8-sig')
        code = r"""
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
using namespace std;
constexpr size_t TREND_HISTORY_MAX_ROW_BYTES=512;
void *ps_malloc(size_t bytes){return malloc(bytes);}
struct String:string {
 using string::string; using string::operator=;
 bool concat(const char *s,size_t n){append(s,n);return true;}
 bool concat(const String &s){append(s);return true;}
 bool concat(char c){push_back(c);return true;}
 bool reserve(size_t n){string::reserve(n);return true;}
};
""" + plots[plots.index('class DailyBatteryTrendRows {'):plots.index('\n};', plots.index('class DailyBatteryTrendRows {'))+3] + r"""
uint32_t today=1797746400,logArchiveSequence=23,trendHistoryNextSequence=0;
bool clockSynchronized=true,historyCacheHit=false,flashLoggingOnline=true;
uint32_t reportingDayStart(uint32_t d){return d;}
uint32_t systemEpoch(){return today;}
uint32_t millis(){return 32000;}
struct Storage {uint32_t gen=5;bool isMicroSd(){return true;} uint32_t historyGeneration(){return gen;}} solsticeLogStorage;
enum class TrendHistoryJobState {FREE,QUEUED};
struct TrendHistoryJob {
 bool levelsOnly=false,batteryDays=false,prepareBatteryWeek=false,grouped=false,exact=false;
 unsigned fromEpoch=0,toEpoch=0,scannedRows=0,exactRecords=0,sequence=0,queuedMs=0,lastPollMs=0;
 TrendHistoryJobState state=TrendHistoryJobState::FREE;String pairSpec;
};
TrendHistoryJob trendHistoryJobs[1];
struct TrendHistoryScanner {
 bool microSd=true;unsigned generation=5,archiveSequenceLimit=23,startedMs=1000;
 DailyBatteryTrendRows batteryDays;
};
""" + calendar[calendar.index('class ClosedBatteryCalendar {'):] + r"""
int main(){
 auto &calendar=closedBatteryCalendar;
 assert(calendar.prepare(17000));auto job=trendHistoryJobs[0];assert(job.levelsOnly&&job.prepareBatteryWeek);
 const auto first=today-89*86400, last=job.toEpoch;
 assert(job.fromEpoch==today%86400 && last==today-6*86400-1);
 TrendHistoryScanner scan;assert(scan.batteryDays.beginLevels(job.fromEpoch,last,true));
 const auto remote=today-480*86400+16;
 const auto archive=to_string(remote)+",1,synced,jbd,soc,47,%,fresh";
 assert(scan.batteryDays.retain(archive.c_str(),archive.size(),job.fromEpoch,last));
 string full,shorter;
 for(unsigned i=0;i<83;i++){
  if(i==7||i==40||i==67)continue;
  string row=to_string(first+i*86400+123)+",1,synced,jbd,soc,"+to_string(82-i)+",%,fresh";
  assert(scan.batteryDays.retain(row.c_str(),row.size(),job.fromEpoch,last));
  full+=row+"\n";if(i>=60)shorter+=row+"\n";
 }
 ++logArchiveSequence;calendar.publish(job,scan);assert(!calendar.ready());--logArchiveSequence;
 calendar.publish(job,scan);assert(calendar.ready());
 DailyBatteryTrendRows answer;String csv;uint32_t records=0;
 job.fromEpoch=today-500*86400;job.toEpoch=job.fromEpoch+90*86400-1;
 assert(answer.beginLevels(job.fromEpoch,job.toEpoch)&&calendar.serve(job,answer)&&answer.finish(csv,records)&&records==1&&csv==archive+"\n");
 job.fromEpoch=first;job.toEpoch=last;
 assert(answer.beginLevels(first,last)&&calendar.serve(job,answer)&&answer.finish(csv,records)&&csv==full&&records==80);
 job.fromEpoch+=60*86400;
 assert(answer.beginLevels(job.fromEpoch,last)&&calendar.serve(job,answer)&&answer.finish(csv,records)&&csv==shorter&&records==22);
 --job.toEpoch;assert(!calendar.serve(job,answer));++job.toEpoch;
 ++solsticeLogStorage.gen;assert(!calendar.ready());--solsticeLogStorage.gen;
 today+=86400;assert(!calendar.ready());
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            path=Path(tmp)/'calendar.cpp'
            path.write_text(code,encoding='utf8')
            run=subprocess.run([shutil.which('g++'),'-std=c++17',str(path),'-o',str(path.with_suffix('.exe'))],capture_output=True,text=True)
            self.assertEqual(run.returncode,0,run.stderr)
            subprocess.run([str(path.with_suffix('.exe'))],check=True,timeout=6)

    def test_legacy_prefix_and_charge_holds(self):
        import json, shutil, subprocess, tempfile
        history=(ROOT / 'Firmware' / 'HistoryReader.h').read_text(encoding='utf-8-sig')
        log=(ROOT / 'Firmware' / 'Flash_Logging.ino').read_text(encoding='utf-8-sig')
        evidence=ROOT/'Firmware/Documents/Commissioning Evidence/2026-12'
        row=json.loads((evidence/'trend-archive2-prefix-v369-20261220.json').read_text())[1]['line1']
        entries=json.loads((evidence/'solar-policy-evidence-v369-20261220.json').read_text())['events']
        self.assertEqual(len(row.encode()),69)
        header=history[history.index('static bool trendColumnHeading('):history.index('static bool serviceTrendIdentitySourceReader(')]
        clock=log[log.index('struct ChargeHistory {'):log.index('  void reset() {',log.index('struct ChargeHistory {'))]
        code=r"""
#include <cassert>
#include <algorithm>
#include <cstring>
#include <string>
#include <cstdint>
using namespace std;
struct String:std::string {
 using string::string;
 void trim(){if(!empty() && back()=='\r') pop_back();}
 int indexOf(const char *text)const { return int(find(text)); }
 bool endsWith(const char *t)const {size_t n=strlen(t);return n<=size() && !compare(size()-n,n,t);}
};
bool retainedEventLineValid(const String &s){return s.size() && s.back()=='}';}
"""+header+clock+"};\nint main(){\nChargeHistory h;\n"
        for epoch,reason in reversed(entries):
            line=json.dumps(dict(epoch=epoch,source='solar_policy',message=reason),separators=(',',':'))
            code+='h.observe('+json.dumps(line)+',false);\n'
        code+='assert(!trendColumnHeading(0,'+json.dumps(row)+',69));\n'
        code+=r"""
 assert(trendColumnHeading(0,"epoch,monotonic_ms",18));
 assert(!trendColumnHeading(1,"epoch,",6));
 assert(h.count && h.spans[0].from==1797355989 && h.spans[0].until==1797692852 && h.spans[0].reason==1);
 const string held=R"({"epoch":1797355989,"source":"solar_policy","message":"Storage waiting for its lower SOC threshold"})";
 const string resume=R"({"epoch":1797692852,"source":"solar_policy","message":"Storage charging to its upper SOC threshold"})";
 const string noise=string(380,'n')+"\n";
 const string small=R"({"epoch":1797802087,"source":"solar_policy","message":"Waiting for battery voltage to fall"})";
 const string later=R"({"epoch":1797802119,"source":"solar_policy","message":"Ready"})";
 for(int split=0;split<110;++split) {
   ChargeHistory page; string block;
   for(int j=0;j<86;j++) block+=noise;
   block+=string(33279-block.size()-split,'x')+"\n"+held+"\r\n";
   for(int j=0;j<83;j++) block+=noise;
   block+=resume+"\n"+small+"\n"+later+"\n";
   assert(block.size()<65999 && block.size()>64975);
   block+=string(65999-block.size(),'n')+"\n";
   uint32_t end=block.size();unsigned requests=0;
   assert(page.blockStart(end)==33280);
   while(end){
     const auto start=page.blockStart(end);
     assert(end-start<=32768 && start%512==0);
     const auto cursor=page.consume(block.data()+start,end-start,start);
     assert(cursor<end);end=cursor;++requests;
   }
   assert(requests==3 && page.count==1 && page.spans[0].from==1797355989 && page.spans[0].until==1797692852);
 }
 for(auto bad: {held+"\n"+resume,held+"\n"+string(1200,'x')+"\n"+resume+"\n"}){
   ChargeHistory page;page.consume(bad.data(),bad.size(),0);assert(!page.count);
 }
 ChargeHistory alone;alone.decision(20,1);assert(!alone.count);
 alone.decision(30,1);assert(!alone.count);
 alone.decision(19,0);alone.observe("bad",true);alone.decision(10,1);assert(!alone.count);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            cpp=Path(tmp)/'hold.cpp'
            cpp.write_text(code,encoding='utf8')
            built=subprocess.run([shutil.which('g++'),'-std=c++17',str(cpp),'-o',str(cpp.with_suffix('.exe'))],capture_output=True,text=True)
            self.assertEqual(built.returncode,0,built.stderr)
            subprocess.run([str(cpp.with_suffix('.exe'))],check=True,timeout=5)

    def test_compression_declines_fallback_or_low_stack(self):
        import shutil, subprocess, tempfile
        begin = SOURCE.index('static bool trendCompressionHasSafeStack()')
        guard = SOURCE[begin:SOURCE.index('\n}', begin)+2]
        code = r'''
#include <cassert>
bool worker=false;unsigned margin=0;bool historyWorkerActive(){return worker;}unsigned uxTaskGetStackHighWaterMark(void*){return margin;}
''' + guard + r'''
int main(){assert(!trendCompressionHasSafeStack());worker=true;margin=4095;assert(!trendCompressionHasSafeStack());margin=4096;assert(trendCompressionHasSafeStack());worker=false;margin=16384;assert(!trendCompressionHasSafeStack());}
'''
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / 'stack_guard.cpp'
            binary = Path(tmp) / 'stack_guard.exe'
            source.write_text(code, encoding='utf-8')
            subprocess.run([shutil.which('g++'), '-std=c++17', str(source), '-o', str(binary)], check=True, capture_output=True)
            subprocess.run([str(binary)], check=True, timeout=8)
        writer = SOURCE[SOURCE.index('static bool flushTrendFastHistoryFrame('):SOURCE.index('static bool beginTrendFastHistoryWriter(')]
        self.assertLess(writer.index('trendCompressionHasSafeStack()'), writer.index('tdefl_init('))

    def test_compressed_frame_directory_round_trip_and_corruption(self):
        import shutil, subprocess, tempfile
        begin = SOURCE.index('static constexpr uint16_t TREND_IDENTITY_FRAME_MAGIC')
        helpers = SOURCE[begin:SOURCE.index('static uint64_t configuredLogReserve()', begin)]
        code = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
void *heap_caps_malloc(size_t size,int){return malloc(size);}
void heap_caps_free(void *value){free(value);}
size_t heap_caps_get_largest_free_block(int){return 1024*1024;}
''' + helpers + r'''
int main(){const char *device="battery",*metric="voltage";const uint8_t raw[]="sample\n",compressed[]={0x78,0x9c,0,0,0,0};uint8_t frame[256],copy[256];size_t n=0;assert(encodeTrendIdentityFrame(device,7,metric,7,raw,sizeof(raw)-1,compressed,sizeof(compressed),frame,sizeof(frame),n));TrendIdentityFrameView decoded;assert(parseTrendIdentityFrame(frame,n,decoded)&&decoded.frameBytes==n);TrendIdentityRequest request;request.device=device;request.deviceBytes=7;request.metric=metric;request.metricBytes=7;size_t written=0,matched=0;assert(selectTrendIdentityFrames(frame,n,&request,1,copy,sizeof(copy),written,matched)&&written==n&&matched==1);frame[n-1]^=1;assert(!parseTrendIdentityFrame(frame,n,decoded));frame[n-1]^=1;TrendIdentityDirectory directory;assert(beginTrendIdentityDirectory(directory,1024));assert(appendTrendIdentityDirectoryEntry(directory,0,0,n,device,7,metric,7,10,100));uint8_t image[1024];size_t imageBytes=0;assert(serializeTrendIdentityDirectory(directory,image,sizeof(image),imageBytes));TrendIdentityDirectoryView view;assert(parseTrendIdentityDirectory(image,imageBytes,view));size_t next=0;bool found=false;uint32_t offset=0,length=0,sequence=0;assert(nextTrendIdentityDirectoryMatch(view,request,n,0,next,found,offset,length,sequence)&&found&&offset==0&&length==n);assert(!parseTrendIdentityDirectory(image,imageBytes+1,view));image[imageBytes-1]^=1;assert(!parseTrendIdentityDirectory(image,imageBytes,view));releaseTrendIdentityDirectory(directory);}
'''
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / 'frames.cpp'
            binary = Path(tmp) / 'frames.exe'
            source.write_text(code, encoding='utf-8')
            subprocess.run([shutil.which('g++'), '-std=c++17', str(source), '-o', str(binary)], check=True, capture_output=True)
            subprocess.run([str(binary)], check=True, timeout=20)

    def test_compressed_runs_keep_each_series_in_order_and_bound_card_reads(self):
        import shutil, subprocess, tempfile
        helpers = SOURCE[SOURCE.index('static constexpr uint16_t TREND_IDENTITY_FRAME_MAGIC'):SOURCE.index('static uint64_t configuredLogReserve()')]
        identity = SOURCE[SOURCE.index('  static bool parseIdentity('):SOURCE.index(' private:',SOURCE.index('  static bool parseIdentity('))]
        reader = SOURCE[SOURCE.index('static size_t selectTrendTailRows('):SOURCE.index('static void releaseTrendFastSession(')]
        node = SOURCE[SOURCE.index('struct TrendCompressedRun {'):SOURCE.index('struct TrendFastHistoryWriter {')]
        operations = SOURCE[SOURCE.index('static bool writeTrendCompressedRun('):SOURCE.index('static bool flushTrendFastHistoryFrame(')]
        code = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <new>
#include <string>
#include <vector>
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define FILE_APPEND "a"
void *heap_caps_malloc(size_t n,int){return malloc(n);}
void *heap_caps_realloc(void *p,size_t n,int){return realloc(p,n);}
void heap_caps_free(void *p){free(p);}
size_t heap_caps_get_largest_free_block(int){return 1024*1024;}
''' + helpers + node + r'''
std::vector<uint8_t> disk;
unsigned opens=0,physicalReads=0;
struct File{size_t pos=0;explicit operator bool()const{return true;}size_t position(){return pos;}bool seek(size_t n){pos=n;return pos<=disk.size();}size_t read(uint8_t*p,size_t n){++physicalReads;if(pos+n>disk.size())return 0;memcpy(p,disk.data()+pos,n);pos+=n;return n;}size_t size(){return disk.size();}size_t write(const uint8_t*p,size_t n){disk.insert(disk.end(),p,p+n);return n;}void close(){}};
File openTrendHistoryMetadataForWrite(const char*,const char*){return {};}
uint32_t configurationBackupHash(uint32_t h,const uint8_t*p,size_t n){while(n--)h=(h^*p++)*16777619U;return h;}
struct TrendFastHistoryWriter{TrendCompressedRun*runs=nullptr;size_t runCapacity=0;std::string payloadTemp;TrendIdentityDirectory directory;uint8_t frame[800];uint32_t payloadBytes=0,payloadChecksum=2166136261U;};
''' + operations + r'''
#define FILE_READ "r"
struct TrendSelection{std::string device,metric;};
struct TrendFastFrameReference{uint32_t offset,length;uint16_t segment;};
struct TrendFastSession{uint32_t id=1,generation=1,lastUse=0;size_t cursor=0,count=0;std::vector<TrendSelection> pairs;std::vector<std::string> segments;std::vector<TrendFastFrameReference> frames;struct Tail{bool streamed=false;unsigned end=0,cursor=0;}tail;};
std::vector<TrendFastSession> trendFastSessions(1);
struct HistoryStorageGuard{bool acquired(){return true;}};
struct {File metadataOpen(const char*,const char*,bool){++opens;return {};}uint32_t historyGeneration(){return 1;}}solsticeLogStorage;
unsigned millis(){return 1;}constexpr unsigned TREND_HISTORY_ABANDON_MS=60000;
bool cardMaintenanceBlocksWrites(){return false;}void clearTrendFastSession(TrendFastSession&s){s.id=0;}
unsigned micros(){return 1;}
constexpr size_t TREND_IDENTITY_KEY_BYTES=64;
struct TrendIdentityBlockAccumulator{
''' + identity + r'''
};
std::string pending(10,'*');
bool readTrendFastHistoryTail(TrendFastSession::Tail&t,uint8_t*p,size_t cap,size_t&w,bool&done){
 w=std::min<size_t>(cap,t.end-t.cursor);memcpy(p,pending.data()+t.cursor,w);t.cursor+=w;done=t.cursor==t.end;return true;
}
''' + reader + r'''
int main(){
 TrendFastHistoryWriter w;assert(beginTrendIdentityDirectory(w.directory,512*1024));uint8_t raw[]={65,10},compressed[300]={0x78,0x9c};
 for(unsigned round=0;round<90;round++)for(unsigned i=0;i<70;i++){
  auto device=std::to_string(i);compressed[2]=round;size_t length=0;
  assert(encodeTrendIdentityFrame(device.c_str(),device.size(),"voltage",7,raw,2,compressed,sizeof(compressed),w.frame,sizeof(w.frame),length));
  assert(queueTrendCompressedFrame(w,device.c_str(),"voltage",length,round+1,round+2));assert(w.runCapacity<=768*1024);
 }
 for(auto*r=w.runs;r;r=r->next)assert(writeTrendCompressedRun(w,*r));
 assert(w.runCapacity==0&&w.payloadBytes==disk.size()&&w.payloadChecksum==configurationBackupHash(2166136261U,disk.data(),disk.size()));
 std::map<std::string,unsigned> next;unsigned runs=0;std::string prev;
 for(size_t pos=0;pos<disk.size();){TrendIdentityFrameView f;assert(parseTrendIdentityFrame(disk.data()+pos,disk.size()-pos,f));std::string d((const char*)f.device,f.deviceBytes);assert(next[d]++==f.compressed[2]);if(d!=prev){++runs;prev=d;}pos+=f.frameBytes;}
 assert(next.size()==70&&w.directory.entries==6300&&runs<1400);for(auto&item:next)assert(item.second==90);
 auto &session=trendFastSessions[0];session.segments={"test.cblk"};session.pairs={{"0","voltage"}};
 unsigned expectedReads=0;size_t lastEnd=SIZE_MAX;
 for(size_t pos=0;pos<disk.size();){TrendIdentityFrameView f;assert(parseTrendIdentityFrame(disk.data()+pos,disk.size()-pos,f));if(f.deviceBytes==1&&f.device[0]=='0'){if(lastEnd!=pos)++expectedReads;lastEnd=pos+f.frameBytes;session.frames.push_back({(uint32_t)pos,(uint32_t)f.frameBytes,0});}pos+=f.frameBytes;}
 session.count=session.frames.size();std::vector<uint8_t> out(65536);size_t n=0,frameBytes=0;bool tail=false,done=false;uint32_t spans=0;
 assert(session.count==90&&readTrendFastSession(1,out.data(),out.size(),n,tail,done,spans,false,frameBytes)==200);assert(!tail&&opens==1&&spans==expectedReads&&physicalReads==expectedReads&&physicalReads<20&&session.cursor==90);
 for(size_t pos=0,i=0;pos<n;++i){TrendIdentityFrameView f;assert(parseTrendIdentityFrame(out.data()+pos,n-pos,f)&&f.compressed[2]==i);pos+=f.frameBytes;}
 session.cursor=0;session.tail.end=10;assert(readTrendFastSession(1,out.data(),out.size(),n,tail,done,spans,true,frameBytes)==200&&done&&!tail&&frameBytes+10==n&&out.back()==0&&out[n-1]==42);
 pending.clear();std::string expected,filtered;
 for(unsigned i=0;i<2400;++i){ // Put the selected measurement across multiple 64 KiB boundaries.
  auto epoch=std::to_string(1700000000U+i);
  auto row=epoch+",1,synced,0,voltage,12,V,fresh\n";
  pending+=epoch+",1,synced,1,current,9,A,fresh\n"+row;expected+=row;
 }
 session.tail={};session.tail.end=pending.size();done=false;
 for(unsigned retry=0;!done&&retry<10;++retry){ // Exercise the real cursor and partial-row rewind.
  assert(readTrendFastSession(1,out.data(),out.size(),n,tail,done,spans,true,frameBytes)==200&&tail&&frameBytes==0);
  filtered.append(reinterpret_cast<char*>(out.data()),n);
 }
 assert(done&&filtered==expected);
 uint32_t low=0,high=0;const char* rows="33,x\n10,x\n22,x\n";trendFrameEpochRange((const uint8_t*)rows,strlen(rows),low,high);assert(low==10&&high==33);
 const char* unknown="12,x\n4294967296,x\n";trendFrameEpochRange((const uint8_t*)unknown,strlen(unknown),low,high);assert(!low&&!high);
 session.cursor=0;disk[session.frames[0].offset]^=255;assert(readTrendFastSession(1,out.data(),out.size(),n,tail,done,spans,false,frameBytes)==409&&n==0);
 while(w.runs){auto*r=w.runs;w.runs=r->next;heap_caps_free(r);}releaseTrendIdentityDirectory(w.directory);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            source, binary = Path(tmp)/'runs.cpp', Path(tmp)/'runs.exe'
            source.write_text(code, encoding='utf-8')
            compiled = subprocess.run([shutil.which('g++'), '-std=c++17', str(source), '-o', str(binary)], capture_output=True, text=True)
            self.assertEqual(compiled.returncode, 0, compiled.stderr)
            subprocess.run([str(binary)], check=True, timeout=12)

    def test_compressed_accumulator_preserves_many_devices_and_rows(self):
        import shutil, subprocess, tempfile
        begin = SOURCE.index('static constexpr size_t TREND_IDENTITY_KEY_BYTES')
        accumulator = SOURCE[begin:SOURCE.index('struct TrendIdentitySourceReaderState', begin)]
        code = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <new>
#include <string>
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
void *heap_caps_malloc(size_t size,int){return malloc(size);}
void heap_caps_free(void *value){free(value);}
size_t strlcpy(char *out,const char *in,size_t size){size_t n=strlen(in),copy=std::min(n,size-1);memcpy(out,in,copy);out[copy]=0;return n;}
using TrendIdentityAccumulatorFlush = bool (*)(const char *, const char *, const uint8_t *, size_t, bool);
''' + accumulator + r'''
std::map<std::string,std::string> expected,actual;
bool store(const char *device,const char *metric,const uint8_t *bytes,size_t length,bool){actual[std::string(device)+"/"+metric].append(reinterpret_cast<const char *>(bytes),length);return true;}
int main(){TrendIdentityBlockAccumulator grouped;assert(grouped.begin(1024*1024));for(int row=0;row<130;row++)for(int device=0;device<89;device++){std::string name="device"+std::to_string(device),key=name+"/voltage",line=std::to_string(row)+",1,synced,"+name+",voltage,12,V,measured\n";expected[key]+=line;assert(grouped.addLine(line.data(),line.size(),store));}bool done=false;for(int n=0;!done&&n<1000;n++)assert(grouped.finishNext(store,done));assert(done&&expected==actual);TrendIdentityBlockAccumulator small;assert(!small.begin(1));TrendIdentityBlockAccumulator malformed;assert(malformed.begin(8192));assert(!malformed.addLine("invalid\n",8,store));}
'''
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / 'accumulator.cpp'
            binary = Path(tmp) / 'accumulator.exe'
            source.write_text(code, encoding='utf-8')
            subprocess.run([shutil.which('g++'), '-std=c++17', str(source), '-o', str(binary)], check=True, capture_output=True)
            subprocess.run([str(binary)], check=True, timeout=20)

    def test_idle_range_warmup_checks_identity_and_advances_once(self):
        import shutil, subprocess, tempfile
        begin = SOURCE.index('struct TrendArchiveRangeWarmupState {')
        warmup = SOURCE[begin:SOURCE.index('static TrendHistoryIndexStatus readTrendHistoryIndex(', begin)]
        code = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
using String=std::string;
size_t strlcpy(char *dst,const char *src,size_t cap){size_t n=strlen(src);if(cap){size_t m=std::min(n,cap-1);memcpy(dst,src,m);dst[m]=0;}return n;}
struct TrendArchiveRange {uint32_t format=1,sequence=0,dataBytes=0,indexBytes=0,first=1,last=9,checksum=0;uint32_t hash()const{return format^sequence^dataBytes^indexBytes^first^last;}};
struct File {int kind=0;explicit operator bool()const{return kind!=0;}size_t size()const{return sizeof(TrendArchiveRange);}size_t read(uint8_t *p,size_t n);void close(){kind=0;}};
uint32_t generation=1;bool online=true,flashLoggingOnline=true;int dataOpens=0;
std::vector<String> retainedTrendPaths={"a","b","c"};uint32_t retainedTrendGeneration=1,archiveRangeGeneration=0;std::vector<TrendArchiveRange> recentArchiveRanges;
TrendArchiveRange fixture;
size_t File::read(uint8_t *p,size_t n){if(n!=sizeof(fixture))return 0;memcpy(p,&fixture,n);return n;}
struct Storage {uint32_t historyGeneration(){return generation;}bool isMicroSd(){return online;}File metadataOpen(const char*,const char*,bool){return File{3};}} solsticeLogStorage;
uint32_t trendArchiveSequence(const char *p){return *p=='a'?1:*p=='b'?2:3;}
bool trendHistoryIndexPathForData(const char *p,char *out,size_t n){return strlcpy(out,p,n)<n && strlcpy(out,"x.idx",n)<n;}
bool rawTrendHistoryMetadataExists(const char*){return true;}
File openTrendHistoryFile(const char *p){if(strlen(p)==1){++dataOpens;return File{1};}return File{2};}
uint32_t trendHistoryFileSize(File f){return f.kind==1?100:50;}
void closeTrendHistoryFile(File &f){f.close();}
void rememberArchiveRange(const TrendArchiveRange &r){recentArchiveRanges.push_back(r);}
#define FILE_READ "r"
''' + warmup + r'''
int main(){
 fixture.sequence=1;fixture.dataBytes=100;fixture.indexBytes=50;fixture.checksum=fixture.hash();
 serviceTrendArchiveRangeWarmup();assert(dataOpens==1&&recentArchiveRanges.size()==1);
 fixture.sequence=2;fixture.checksum=0;serviceTrendArchiveRangeWarmup();assert(dataOpens==2&&recentArchiveRanges.size()==1);
 fixture.sequence=3;fixture.checksum=fixture.hash();serviceTrendArchiveRangeWarmup();assert(dataOpens==3&&recentArchiveRanges.size()==2);
 serviceTrendArchiveRangeWarmup();assert(dataOpens==3);
 ++generation;retainedTrendGeneration=generation;fixture.sequence=1;fixture.checksum=fixture.hash();serviceTrendArchiveRangeWarmup();assert(dataOpens==4&&recentArchiveRanges.size()==1);
 online=false;serviceTrendArchiveRangeWarmup();assert(dataOpens==4);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            cpp = Path(tmp) / 'warmup.cpp'; exe = Path(tmp) / 'warmup.exe'; cpp.write_text(code)
            subprocess.run([shutil.which('g++'), '-std=c++17', str(cpp), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=5)

    def test_immutable_archive_summary_inclusive_bounds_and_identity(self):
        import shutil, subprocess, tempfile
        check=SOURCE[SOURCE.index('struct TrendArchiveRange {'):SOURCE.index('static std::vector<TrendArchiveRange>')]
        ident=SOURCE[SOURCE.index('static uint32_t trendArchiveSequence('):SOURCE.index('static void accountExcludedArchive(')]
        code=r'''
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <cstdlib>
#include <cassert>
static uint32_t configurationBackupHash(uint32_t h,const uint8_t*b,size_t n){while(n--)h=(h^*b++)*16777619u;return h;}
''' + check + ident + r'''
int main(){
  assert(trendArchiveSequence("/archive-0000000023-trends.csv")==23);
  assert(!trendArchiveSequence("/trends.csv") && !trendArchiveSequence("/archive-xxxx000023-trends.csv"));
  TrendArchiveRange r;r.sequence=23;r.dataBytes=65536;r.indexBytes=108;r.first=300;r.last=900;
  assert(r.excludes(901,1000) && r.excludes(250,299) && !r.excludes(900,1000) && !r.excludes(250,300));
  assert(!r.excludes(0,0));r.checksum=r.hash();++r.dataBytes;assert(r.checksum!=r.hash());
  --r.dataBytes; ++r.indexBytes;assert(r.checksum!=r.hash());r.first=0;r.last=UINT32_MAX;assert(!r.excludes(950,1000));
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            cpp=Path(tmp)/'range.cpp';exe=Path(tmp)/'range.exe';cpp.write_text(code)
            subprocess.run([shutil.which('g++'),'-std=c++17',str(cpp),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)

    def test_source_has_versioned_index_and_safe_fallback_contract(self):
        for token in (
            'TREND_HISTORY_INDEX_HEADER = "HIDX1"',
            "TREND_HISTORY_INDEX_BLOCK_BYTES = 64 * 1024",
            "readTrendHistoryIndex",
            "TrendHistoryIndexStatus::MISSING",
            "TrendHistoryIndexStatus::INVALID",
            "snapshot.indexBackfill = true",
            "publishTrendHistoryIndex",
            "moveTrendHistoryIndexForRotation",
            "invalidateTrendHistoryIndexes",
        ):
            self.assertIn(token, SOURCE)
        for token in (
            "index_hits", "index_invalid", "index_files_skipped",
            "index_bytes_skipped", "index_bytes_scanned", "index_backfill_ms",
        ):
            self.assertIn(token, WEB)

    def test_non_monotonic_clock_block_is_selected_by_conservative_range(self):
        entries = [
            (32, 96, 1000, 1020, 3, checksum(32, 96, 1000, 1020, 3)),
            # The rows inside this block are intentionally clock-corrected.
            (96, 160, 700, 1300, 3, checksum(96, 160, 700, 1300, 3)),
            (160, 224, 1400, 1420, 3, checksum(160, 224, 1400, 1420, 3)),
        ]
        self.assertEqual(selected_span(entries, 224, 750, 800), (96, 160))
        self.assertEqual(selected_span(entries, 224, 0, 0), (32, 224))

    def test_torn_gap_or_stale_covered_end_forces_complete_scan(self):
        complete = [
            (32, 96, 1000, 1020, 3, checksum(32, 96, 1000, 1020, 3)),
            (96, 160, 1030, 1050, 3, checksum(96, 160, 1030, 1050, 3)),
        ]
        self.assertTrue(valid_index(complete, 160))
        self.assertIsNone(selected_span(complete, 192, 1000, 1050))

        gap = [complete[0], (100, 160, 1030, 1050, 3, checksum(100, 160, 1030, 1050, 3))]
        self.assertFalse(valid_index(gap, 160))
        self.assertIsNone(selected_span(gap, 160, 1000, 1050))

        torn = complete[:-1]
        self.assertFalse(valid_index(torn, 160))

    def test_live_zero_row_count_is_valid_metadata_not_a_skip_signal(self):
        entry = (32, 128, 2000, 2000, 0, checksum(32, 128, 2000, 2000, 0))
        self.assertTrue(valid_index([entry], 128))
        self.assertEqual(selected_span([entry], 128, 2000, 2000), (32, 128))


if __name__ == "__main__":
    unittest.main()
