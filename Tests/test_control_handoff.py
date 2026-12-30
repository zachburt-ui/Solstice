"""Final-handoff checks. Production ATS functions execute against simulated I/O.

This is not physical ATS, mains wiring or installed-image verification.
"""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1] / 'Firmware'


def read(name):
    from test_firmware_contract import sketch_source
    return sketch_source(name)


def storage_entry_policy():
    sketch=(ROOT/'Firmware.ino').read_text(encoding='utf-8-sig')
    return sketch[sketch.index('struct StorageEntry {'):sketch.index('enum class GeneratorInterface')]


def relay_runtime():
    fw=read('Firmware.ino')
    return '\n#include <cstring>\n'+fw[fw.index('struct RelayOverrides {'):fw.index('static void serviceRelayOverrides(')]+'\n'

def source_handler(source):
    return source[source.index('static ControlResult selectTransferSource('):source.index('static ControlResult temporaryRelayCommand(')]

class FinalHandoff(unittest.TestCase):

    def test_relay_page_session(self):
        # Exercise the firmware switch handler, expiry sweep and transfer selection using host I/O.
        fw,state=map(read,('Firmware.ino','State_Control.ino'))
        handlers=state[state.index('static String relayViewId(){'):state.index('ControlResult submitControlCommand(const String &body) {')]
        self.assertNotIn('writeRelayLatch(',handlers)
        declarations=fw[fw.index('enum class TransferDesign'):fw.index('struct ControllerConfiguration {')]
        harness=r'''
#include <atomic>
#include <cstdint>
#include <cassert>
#include <string>
#include <map>
struct String:std::string{
  using std::string::string;
  using std::string::operator=;
  String(const std::string&s):std::string(s){}
  String(uint32_t n):std::string(std::to_string(n)){}
  String operator+(uint8_t ch)const{return String(std::string(*this)+std::to_string(ch));}
};
''' + relay_runtime() + declarations + r'''
uint32_t nowMs=0,fanPolicyLastServiceMs=0,FAN_POLICY_SAMPLE_MS=1000;
uint32_t millis(){return nowMs;}
std::atomic<bool> morningstarPolicyDue{};
String firmwareBootIdentity(){return "boot";}
struct ControlResult{bool accepted=false,acknowledged=false,readbackMatched=false;int settingsSaved=-1;String message,settingsError;};
enum class InverterRemoteMode{MAINTAINED,PULSE_TOGGLE}; // Distinguish a steady output from the driver's short pulse.
namespace PinMap{constexpr bool OUTPUT_ACTIVE_HIGH=true;} // Mirror the eight active-high outputs.
struct{const char *manualReason="Inside sensor needed";}cabinCycle; // The real thermostat is exercised in the climate fixture.
struct{bool outputLatchHigh[8]{},outputPinHigh[8]{};}localIoState; // Each switch must reach its own output.
bool readings=true,stuck=false,canHeat=true; // Inject feedback and equipment restrictions independently.
bool configuredOutputActiveHigh(uint8_t){return true;} // All current roles use active high in this test.
bool sampleRelayOutputs(){return readings;} // Require fresh readback before reporting success.
void drive(uint8_t ch,bool on){localIoState.outputLatchHigh[ch-1]=on;if(!stuck)localIoState.outputPinHigh[ch-1]=on;} // Model physical terminal levels.
struct Config{
 struct{InverterRemoteMode mode=InverterRemoteMode::MAINTAINED;}inverterRemote; // The remote owns the signal independently from the transfer contactor.
 TransferHardware transfer{TransferDesign::DUAL,2,3,false};
 uint8_t inverterOutputChannel=1,acChargerOutputChannel=8,renogyOutputChannel=6,camperDcMasterOutputChannel=4;
 uint8_t fanOutputChannel=5,atsTransferAssistOutputChannel=0,generatorOutputChannel=0,spareOutputChannel=0;
 struct{uint8_t outputChannel=7;}furnace;
}controllerConfig;
void serviceCamperDcLoadsPolicy(){drive(4,relayOverrides.mode(4)>0);} // The command must apply the override before evaluating DC demand.
void writeFanCommand(bool on){assert((relayOverrides.mode(5)>0)==on);drive(5,on);} // The fan does not wait on a periodic temperature update.
void serviceCabinHeat(uint32_t){drive(7,canHeat&&relayOverrides.mode(7)>0);} // A missing sensor must prevent a delayed start.
struct Device{const char*type;uint8_t channel;bool used=true,enabled=true;}modularDevices[]={{"AC Charger",8},{"Renogy",6}};
bool localDeviceChannels(const Device&d,uint8_t&,uint8_t&o){o=d.channel;return true;}
bool chargerOk=true; // Test the dispatch result separately from the full meter and pin fixture.
bool localDeviceOutputActiveHigh(const Device&){return true;} // All eight outputs in this fixture are active high at the terminal.
bool applyManualCharger(uint8_t ch,bool on,bool high,bool line,ControlResult&){ // Model the driver's completion at the command boundary.
 assert(high && ch==(line?8:6) && relayOverrides.mode(ch)==(on?1:-1));return chargerOk; // Check the assigned channel and direction seen by the driver.
} // End test charger driver.
enum class AtsSource{OFF,AUTO,LINE_POWER,INVERTER};
struct ContactorSequence{
 enum class Step{FAULT,SUPPLY};
 Step step=Step::SUPPLY;AtsSource command=AtsSource::LINE_POWER,request=AtsSource::AUTO;
 bool inverterRunRequested=false,restartSaveFailed=false;
};
struct{bool releaseUnverified=false;ContactorSequence pair;}atsState;
struct{bool tripped=false;}linePowerControl;
struct{bool valid()const{return true;}}installedTransferTiming;
int writes=0,direct=0,power=0;int8_t boardOutputModes[8]{};
int boardOutputMode(uint8_t ch){return boardOutputModes[ch-1];}
bool setBoardOutputMode(uint8_t ch,int8_t mode,String&){direct++;if(mode)drive(ch,mode>0);boardOutputModes[ch-1]=mode;return true;}
bool requestInverterRemotePower(bool on,ControlResult&out,bool){power=on?1:-1;drive(1,on);return out.accepted=out.readbackMatched=true;} // Keep AC acknowledgement independent of the remote terminal.
template<typename... T> void logEvent(T...){}
template<typename... T> bool saveUnifiedControlSetting(T...){writes++;return true;}
bool boardOutputExpanderOnline(){return true;}
bool validIoAssignmentChannels(const Config&c){return c.transfer.valid();}
std::map<std::string,String> fields;
String controlJsonField(const String&,const char*k){return fields[k];}
''' + handlers + r'''
const String one="0123456789abcdef01234567",two="111111111111111111111111";
ControlResult send(int ch,const String&v,const String&id=one){
 fields={{"role",relayAssignment(ch)},{"session",id},{"view",relayViewId()},{"channel",std::to_string(ch)}};
 return temporaryRelayCommand("",{},"temporary",v);
}
bool page(const String&op,const String&id=one){fields["session"]=id;return temporaryRelayCommand("",{},op,"").accepted;}
int main(){
 auto& session=relayOverrides;auto& pair=atsState.pair;
 for(int ch=1;ch<=8;++ch){
  auto started=send(ch,"on");assert(started.accepted&&started.readbackMatched&&session.mode(ch)==1); // Every assigned or unassigned row reaches its own direct output.
  assert(localIoState.outputPinHigh[ch-1]); // The physical output follows the direct On command.
  assert(send(ch,"off").accepted&&session.mode(ch)==-1&&!localIoState.outputPinHigh[ch-1]); // Off holds that channel low independently.
  assert(send(ch,"auto").accepted&&!session.mode(ch)&&!boardOutputMode(ch)); // Auto releases only the selected row.
 }
 assert(writes==0&&direct>=24&&power==0&&morningstarPolicyDue); // Relay switches do not save settings or request equipment actions.
 assert(!send(8,"on","").accepted&&!send(8,"on","not-a-valid-view-id").accepted);
 assert(send(2,"on").accepted&&send(3,"on").accepted&&session.mode(2)==1&&session.mode(3)==1); // Both contactor rows remain independent in Manual.
 assert(localIoState.outputPinHigh[1]&&localIoState.outputPinHigh[2]&&pair.request==AtsSource::AUTO); // Manual never routes through source selection.
 assert(send(8,"on",two).accepted&&session.rows[7].ownedBy(two.c_str())); // A separate page can own another output.
 assert(page("release")&&!session.mode(2)&&!session.mode(3)&&session.mode(8)==1); // Closing one page releases only its own rows.
 assert(page("release",two)&&!session.mode(8)); // The second page then releases its independent row.
 assert(send(5,"off",one).accepted&&send(6,"on",two).accepted); // Manual commands ignore device-specific Automatic conditions.
 assert(page("release",two)&&session.mode(5)==-1); // The first page keeps its row until its own close.
 assert(page("release")&&!session.mode(5)); // The first page's close returns its row to Auto.
 fields={{"session",one},{"role","ac-charger-enable"},{"channel","8"},{"view",relayViewId()}};
 assert(page("release")&&!temporaryRelayCommand("",{},"temporary","on").accepted);
 nowMs=UINT32_MAX-3000;assert(send(8,"on").accepted&&send(2,"on").accepted); // Start two page-owned requests near timer wrap.
 nowMs+=4000;assert(page("renew"));nowMs+=RelayOverrides::timeoutMs-1;serviceRelayOverrides(nowMs,nullptr);assert(session.mode(8)==1); // A renewed session remains active through the original deadline.
 ++nowMs;assert(!page("renew")&&!session.mode(8)&&!session.mode(2)); // The controller releases outputs when their page session expires.
 pair.step=ContactorSequence::Step::FAULT;linePowerControl.tripped=true;assert(send(3,"on").accepted&&send(8,"off").accepted); // Manual remains available when Auto reports faults or restrictions.
 assert(session.mode(3)==1&&session.mode(8)==-1);assert(page("release")&&!session.mode(3)&&!session.mode(8)); // Closing returns those rows to Auto without clearing the fault.
 assert(pair.request==AtsSource::AUTO&&linePowerControl.tripped&&writes==0&&direct>=40); // No source request, saved mode or fault reset occurred.
}
'''
        with tempfile.TemporaryDirectory(prefix='solstice-relays-') as root:
            src,exe=Path(root)/'controls.cpp',Path(root)/'controls.exe'
            src.write_text(harness,encoding='utf8')
            for cmd in ([shutil.which('g++'),'-std=c++17',str(src),'-o',str(exe)],[str(exe)]):
                result=subprocess.run(cmd,text=True,capture_output=True,timeout=40)
                self.assertEqual(result.returncode,0,(result.stdout+result.stderr)[:2500])

    def test_equipment_icons_is_accepted_without_changing_existing_choices(self):
        validator = re.search(r'static bool validDeviceIcon\(const String &icon\) \{[^}]+\}', read('Board_Network.ino')).group(0)
        source = '#include <string>\n#include <cassert>\nusing String=std::string;\n' + validator + """
int main(){
 for(const char* icon:{"","charger","inverter","solar","battery","loads","truck","line_power","generator","system"})assert(validDeviceIcon(icon));
 for(const char* icon:{"unknown","Inverter","<svg>"})assert(!validDeviceIcon(icon));
}
"""
        compiler = shutil.which('g++')
        self.assertIsNotNone(compiler)
        with tempfile.TemporaryDirectory(prefix='solstice-icon-') as temporary:
            folder = Path(temporary)
            cpp, executable = folder / 'icon.cpp', folder / 'icon.exe'
            cpp.write_text(source, encoding='utf-8')
            subprocess.run([compiler, '-std=c++17', str(cpp), '-o', str(executable)], check=True, capture_output=True)
            subprocess.run([str(executable)], check=True, capture_output=True)

    def test_battery_heat_status_independent_of_line_charger(self):
        # Run the shared decision and event emitter with the timed reply seen on the camper.
        fw, jbd, state = map(read, ('Firmware.ino', 'JBD_BMS.ino', 'State_Control.ino'))
        feedback = fw[fw.index('  bool heaterFeedbackFresh('):fw.index('  float maximumCellV() const;')]
        reply = jbd[jbd.index('bool BatteryState::timedHeatAccepted('):jbd.index('const char *automaticHeaterStopReason(){')]
        window = re.search(r'static constexpr uint32_t JBD_TIMED_HEATER_WINDOW_MS = [0-9]+UL;', jbd).group()
        decision = state[state.index('struct LineChargeDecision {'):state.index('String lineChargeStatusJson() {')]
        events = state[state.index('void recordLineChargeTransitions() {'):state.index('void serviceAtsController() {')]
        fixture = r'''
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
using String=std::string;
using std::max;
using std::isfinite;
uint32_t nowMs=32000;
uint32_t millis(){return nowMs;}
std::vector<String> heaterEvents;
void logEvent(const char*,const char* id,const String& value){if(!strcmp(id,"jbd_heater"))heaterEvents.push_back(value);}
struct JbdSession { '''+window+r''' };
constexpr uint32_t BATTERY_STALE_MS=15000;
struct BatteryState {
  bool fresh=true,hardwareIdLive=true,heaterTimedRequested=true,heaterTimedWaiting=false,heaterEnergyAccepted=true;
  bool heaterOn=false,heaterStateKnown=true,heaterTimedWindowOpen=true,heaterCommandRetrySuppressed=false,discharge=true;
  uint32_t heaterSampleMs=31800,heaterEnergyTxMs=31200,heaterTimedLastAckMs=31400;
  bool jbdFresh() const{return fresh;}
  bool dischargeAllowed() const{return discharge;}
  float maximumTemperatureC() const{return 8.5f;}
  bool timedHeatAccepted(uint32_t) const;
'''+feedback+r'''
} batteryState;
'''+reply+r'''
enum class OperatingMode {ACTIVE,STORAGE};
enum class BatteryHeaterMode {OFF,AUTOMATIC,ON};
struct {
  struct {float preheatTargetC=12,lineChargerA=30;bool adaptive()const{return true;}} chargeCurrentLimit;
  float batteryHeaterTargetC=10,batteryHeaterMaximumC=35,batteryHeaterStopC=15;
  bool batteryHeaterControlEnabled=true;
  BatteryHeaterMode batteryHeaterMode=BatteryHeaterMode::AUTOMATIC;
  OperatingMode operatingMode=OperatingMode::ACTIVE;
  uint8_t acChargerOutputChannel=8;
} controllerConfig;
struct {bool tripped=false;const char* reason="Set full AC draw";} linePowerControl;
struct BatteryBankReading {float amps=-8.31f;bool usableSoc() const{return true;}bool canCharge()const{return true;}static BatteryBankReading read(){return {};}};
float reservedChargeA=0;bool startupCheck=false; // Model the independent charger reason paths.
struct {float controllingC=7,soc=60,limitA=55.2;bool coolingNeeded=false,warmingNeeded=true;} chargeWindow;
struct Device {bool used=true,enabled=true;const char* type="AC Charger";int controlMode=0;} modularDevices[1];
struct {bool outputRequestedHigh[8]{},outputLatchHigh[8]{},outputPinHigh[8]{},outputLatchKnown=true,outputPinsKnown=true;uint32_t relaySampleMs=31999;} localIoState;
bool heatingForCharge=true,heaterPolicyTargetKnown=false,heaterPolicyTargetOn=false,requestedBeforeLimits=true;
struct {bool covered=false;}activeSolarLoad; // Model separate direct solar and heater evidence.
bool chargeLimitFeedbackFresh=true,chargeLimitHolding=false,lineAvailable=true,capacity=false;
bool chargePreheatRequested(){return heatingForCharge;}
float jbdPreheatTemperatureC(){return batteryState.fresh?7.0f:NAN;}
bool localDeviceChannels(const Device&,uint8_t&,uint8_t& out){out=8;return true;}
bool localDeviceOutputActiveHigh(const Device&){return true;}
bool acInputFresh(bool,uint32_t,uint32_t){return true;}
bool acChargerCapacityPermitted(){return capacity&&!linePowerControl.tripped;}
bool acChargerSourcePermitted(){return lineAvailable;}
bool acChargerBatteryPermitted(){return !chargeWindow.warmingNeeded;}
bool lineChargerRatingPermitted(){return true;}
bool adaptiveChargerAllowed(uint8_t){return !chargeWindow.warmingNeeded && !reservedChargeA;}
int boardOutputMode(uint8_t){return 0;}
bool batteryChargeVoltageBlocked(){return startupCheck;}
const char *chargeVoltageWaitReason(){return "Checking battery voltage";}
bool batteryChargeProtectionLatched(){return false;}
''' + relay_runtime() + decision+events+r'''
int main(){
 auto sample=[](){LineChargeDecision v;v.read(nowMs);recordLineChargeTransitions();nowMs+=220;return v;};
 auto v=sample();
 assert(!v.permission&&v.heatRequested&&v.heatAccepted&&!v.heatKnown&&!v.heating&&v.heaterC==7&&v.heatTargetC==12);
 assert(!strcmp(v.reason,"Set full AC draw")&&!strcmp(v.heatReason,"Heat requested"));
 for(auto reason:{"Appliances using Line Power","Line Power overload"}){
  linePowerControl.reason=reason;linePowerControl.tripped=strstr(reason,"overload")!=nullptr;
  v=sample();assert(!v.permission&&!strcmp(v.reason,reason)&&!strcmp(v.heatReason,"Heat requested"));
 }
 linePowerControl.tripped=false;lineAvailable=false;v=sample();
 assert(!strcmp(v.reason,"Line Power unavailable")&&heaterEvents.size()==1&&heaterEvents.back()=="Battery accepted heat request");
 lineAvailable=capacity=true;batteryState.heaterOn=true;v=sample();
 assert(v.heatKnown&&v.heating&&!strcmp(v.reason,"Heating battery")&&heaterEvents.back()=="Heater confirmed");
 batteryState.heaterSampleMs=1;v=sample();assert(!v.heating&&!v.heatKnown);
 batteryState.heaterOn=false;batteryState.heaterTimedWaiting=true;v=sample();
 assert(!v.heatAccepted&&!strcmp(v.heatReason,"Waiting for battery"));
 batteryState.heaterTimedWaiting=false;nowMs=batteryState.heaterEnergyTxMs+JbdSession::JBD_TIMED_HEATER_WINDOW_MS;
 assert(!sample().heatAccepted);
 batteryState.discharge=false;assert(!strcmp(sample().heatReason,"Battery protection"));
 batteryState.discharge=true;batteryState.fresh=false;assert(!strcmp(sample().heatReason,"Waiting for temperatures"));
 batteryState.fresh=true;heatingForCharge=batteryState.heaterTimedRequested=false;v=sample();
 assert(!v.heatRequested&&!v.heatAccepted&&!v.heatKnown&&v.heatTargetC==10&&!strcmp(v.heatReason,"Stopping"));
 batteryState.heaterTimedWindowOpen=false;chargeWindow.warmingNeeded=false;v=sample();
 assert(v.permission&&!strcmp(v.heatReason,"Standby"));
 startupCheck=true;assert(!strcmp(sample().reason,"Checking battery voltage"));startupCheck=false; // The AC charger reports the shared recovery reason.
 reservedChargeA=40;assert(!strcmp(sample().reason,"Charge current limit"));reservedChargeA=0; // A reservation is not remaining battery capacity.
 requestedBeforeLimits=false;activeSolarLoad.covered=true;v=sample();assert(!v.requested&&!strcmp(v.reason,"Solar is supplying the measured load"));
 activeSolarLoad.covered=false;requestedBeforeLimits=true; // Keep existing heater coverage independent of the charger request.
 controllerConfig.acChargerOutputChannel=0;batteryState.heaterTimedRequested=true;v=sample();
 assert(!v.installed&&v.heatRequested&&!v.heatAccepted&&!v.heating);
}
'''
        with tempfile.TemporaryDirectory(prefix='solstice-heat-') as directory:
            folder = Path(directory)
            cpp, exe = folder/'heat.cpp', folder/'heat.exe'
            cpp.write_text(fixture, encoding='utf-8')
            result = subprocess.run(['g++', '-std=c++17', str(cpp), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            result = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_charge_profile_roundtrip(self):
        """Use actual SD and web codecs with the installed ArduinoJson version."""
        library=Path.home()/'Documents/Arduino/libraries/ArduinoJson-7.4.3/src'
        fw,storage,web=map(read,['Firmware.ino','SettingsValues.h','Web_Server.ino'])
        code=r'''
#include <cassert>
#include <cmath>
#include <string>
#include <ArduinoJson.h>
using namespace std;
using String=std::string;
size_t strlcpy(char*d,const char*s,size_t n){size_t len=strlen(s);if(n){strncpy(d,s,n-1);d[n-1]=0;}return len;}
struct SettingsPsramAllocator:ArduinoJson::Allocator{void*allocate(size_t n)override{return malloc(n);}void deallocate(void*p)override{free(p);}void*reallocate(void*p,size_t n)override{return realloc(p,n);}};
enum class ModularDeviceFamily{PZEM_AC};
struct Meter{bool enabled=true;ModularDeviceFamily family=ModularDeviceFamily::PZEM_AC;}meter;
Meter*findModularDevice(const char *id){return !strcmp(id,"combined")?&meter:nullptr;}
''' + fw[fw.index('struct ChargeCurrentLimitSettings {'):fw.index('struct LinePowerControl {')] + storage[storage.index('class SettingsValueCodec {'):storage.index('class SettingsControlCodec {')] + '\nclass SettingsControlCodec { public:\n' + storage[storage.index('  static bool writeCells('):storage.index('  static bool writeInverterSoc(')] + '\n};\n' + web[web.index('static bool applyChargeProfileFields('):web.index('static String settingsJson() {')] + r'''
int main(){
 using C=SettingsControlCodec;using Policy=ChargeCurrentLimitSettings;
 auto cycle=[](const Policy &p){JsonDocument doc;assert(C::writeChargeCurrent(doc.to<JsonObject>(),p));string text;serializeJson(doc,text);
  JsonDocument restored;assert(!deserializeJson(restored,text));Policy result;assert(C::readChargeCurrent(restored.as<JsonObjectConst>(),result));return result;};
 Policy p;string error;assert(!cycle(p).lineConfigured);
 auto put=[&](string text){Policy next=p;bool ok=applyChargeProfileFields(text,next,error)&&next.valid();if(ok)p=cycle(next);return ok;};
 assert(!put(R"({"charge_limit_profile":"custom"})"));
 p.lf230=p.configured=p.overrideManual=true;p.ceilingA=300;p.minimumOffMs=30000;p.lineChargerA=30;
 assert(cycle(p).lineChargerA==30&&cycle(p).lf230);
 for(int n:{15,20,30,50}){
   assert(put("{\"line_supply_a\":"+to_string(n)+"}")&&p.line.supplyA==unsigned(n)&&p.lineConfigured);
 }
 assert(!put(R"({"line_supply_a":22})")&&!put(R"({"line_supply_a":"30"})")&&p.line.supplyA==50);
 assert(put(R"({"line_meter_id":"combined","line_supply_a":15,"line_full_draw_a":5.5,"line_reserve_a":1,"line_restart_ms":30000})"));
 assert(!strcmp(p.lineMeterId,"combined")&&p.line.fullDrawA==5.5f&&p.line.supplyA==15&&p.lineChargerA==30);
 assert(!put(R"({"line_meter_id":"other"})")&&!put(R"({"line_full_draw_a":-1})"));
 assert(put(R"({"charge_limit_profile":"custom","charge_limit_cells":{"mid_pct":45,"high_pct":93,"through_c":47,"bands":[{"from_c":-10,"above":false,"rates":[0,0,0]},{"from_c":1,"above":false,"rates":[0.5,0.4,0.1]},{"from_c":44,"above":true,"rates":[0.2,0,0]}]}})"));
 assert(!p.lf230&&p.custom&&p.cells().rate(-11,10)==0&&p.cells().rate(1,45)==.5f&&p.cells().rate(1,46)==.4f);
 assert(p.cells().rate(44,34)==.5f&&p.cells().rate(44.5,34)==.2f&&p.cells().rate(47,34)==.2f&&p.cells().rate(48,34)==0);
 assert(put(R"({"charge_limit_profile":"lf230"})")&&p.cells().rate(1,10)==0&&p.cells().rate(45,70)==1);
 assert(put(R"({"charge_limit_profile":"fixed"})")&&!p.adaptive());
 assert(put(R"({"charge_limit_profile":"custom"})")&&p.cells().rate(1,45)==.5f);
 for(int error=0;error<6;++error){
   auto bad=p;
   if(error==0)bad.savedCells.bands[2].fromC=1;
   if(error==1)bad.savedCells.bands[2].fromC=0;
   if(error==2)bad.savedCells.bands[0].rates[0]=-1;
   if(error==3)bad.savedCells.bands[1].rates[1]=NAN;
   if(error==4)bad.savedCells.bands[0].above=true;
   if(error==5)bad.savedCells.highPct=bad.savedCells.midPct;
   assert(!bad.valid());
 }
 assert(!put(R"({"charge_limit_cells":{"bands":[]}})")&&p.cells().rate(1,45)==.5f);
}'''
        with tempfile.TemporaryDirectory() as folder:
            source=Path(folder)/'profile.cpp'; exe=source.with_suffix('.exe')
            source.write_text(code,encoding='utf-8')
            for command in [[shutil.which('g++'),'-std=c++17','-Wno-deprecated-declarations','-I'+str(library),str(source),'-o',str(exe)],[str(exe)]]:
                result=subprocess.run(command,capture_output=True,text=True)
                self.assertEqual(result.returncode,0,result.stdout+result.stderr)

    def test_line_current_priority(self):
        """Run the same line-budget decision used by serviceLineCurrent, using synthetic readings only."""
        fw=read('Firmware.ino')
        code=r'''
#include <cmath>
#include <cstdint>
#include <cassert>
#include <initializer_list>
#include <cstring>
using std::isfinite;
''' + fw[fw.index('struct ChargeCurrentLimitSettings {'):fw.index('struct ChargeVoltageSettings {')] + r'''
int main(){
  ChargeCurrentLimitSettings config;
  auto &s=config.line;
  assert(s.supplyA==15&&s.fullDrawA==0&&s.valid());
  for(auto limit:{15,20,30,50}){
    s.supplyA=limit;assert(s.valid());LinePowerControl p;
    auto point=[&](unsigned t,float a,bool on=false,bool off=true,bool alarm=false){
      return p.observe(s,t,true,on,!on&&off,t,a,alarm);
    };
    s.fullDrawA=0;point(1000,1);point(2000,1);assert(!p.allowed(2000));
    s.fullDrawA=100;point(2300,0.028f);assert(!p.allowed(2300)&&!strcmp(p.reason,"Charger and reserve exceed supply")); // A large setting cannot be blamed on a running appliance.
    p=LinePowerControl{};s.fullDrawA=0;point(2400,1);point(2500,1); // Start the next case without inheriting a restart delay.
    s.fullDrawA=6;s.reserveA=1;s.restartMs=5000;
    point(3000,limit-7);assert(p.allowed(3000));
    point(4000,limit-1,true);assert(p.allowed(4000));
    point(5000,limit-0.5f,true);assert(!p.allowed(5000)&&!p.tripped);
    point(5100,1);assert(!p.allowed(5100)); // The last on-load sample cannot authorize an off-load start.
    for(unsigned t=6000;t<11000;t+=1000){point(t,1);assert(!p.allowed(t));}
    point(11000,limit-6);assert(!p.allowed(11000));
    point(12000,1,false,false);assert(!p.allowed(12000));
    for(unsigned t=13000;t<18000;t+=1000){point(t,1);assert(!p.allowed(t));assert(p.restartSeconds(s.restartMs,t)==(18000-t)/1000);} // Follow actual fresh samples down to one second.
    point(18000,1);assert(p.allowed(18000)&&!p.allowed(20201));
    assert(!p.restartSeconds(s.restartMs,18000)); // A qualified start has no stale countdown.
    point(19000,NAN,true);assert(!p.allowed(19000));
    point(20000,-1);assert(!p.allowed(20000));
    point(21000,1,false,true,true);assert(!p.allowed(21000));
    point(22000,limit+2);p.observe(s,23999,true,false,true,22000,limit+2,false);assert(!p.tripped);
    point(24000,limit-1);assert(!p.tripped);
    point(25000,limit+1);point(26000,limit+1);assert(!p.tripped);
    assert(point(27000,limit+1)&&p.tripped&&!p.allowed(27000));
    point(28000,0);assert(p.tripped&&!p.allowed(28000)); // Only the normal ATS reset clears a shutdown.
  }
  s.supplyA=15; s.fullDrawA=6;s.restartMs=30000;LinePowerControl p;
  auto line=[&](uint32_t t,float a,bool on=false){p.observe(s,t,true,on,!on,t,a,false);return p.allowed(t);};
  assert(!line(100,0)&&!line(1100,12.5f)); // A 12.5 A load precedes a request on a 15 A connection.
  for(int t=2100;t<32100;t+=1000)assert(!line(t,1.25f)); // Wait through the entire selected interval.
  assert(line(32100,1.25f)&&line(33100,7.25f,true));
  assert(!line(34100,19.75f,true)&&!p.tripped); // A new appliance sheds the charger first.
  for(int t=35100;t<74100;t+=1000)assert(!line(t,13.75f)&&!p.tripped); // A charger-off current drop still leaves insufficient room.
  for(int t=74100;t<104100;t+=1000)assert(!line(t,1.25f));
  assert(line(104100,1.25f)); // Spare capacity persisted for 30 s.
  p.observe(s,105100,false,true,false,105100,0,false);assert(!p.allowed(105100)); // An inverter cannot feed the AC charger.
  s.fullDrawA=14.6f;s.reserveA=0;s.restartMs=5000;p=LinePowerControl{}; // Final design, steady resistive appliance, no inrush.
  assert(!line(200,0)&&line(400,0.4f)); // One independent off reading establishes exactly 15 A of combined demand.
  assert(line(600,14.6f,true)&&line(800,15.0f,true)); // The running meter already includes the charger.
  assert(!line(1000,14.6f+200.0f/120.0f,true)&&!p.tripped); // First high reading drops charging without dropping the camper.
  for(int t=1200;t<=7200;t+=200)assert(!line(t,200.0f/120.0f)); // The charger must stay off while the appliance draws too much.
  for(int t=7400;t<11400;t+=200)assert(!line(t,0.15f)); // The first load has switched off.
  assert(!line(11400,1.0f)); // A second appliance interrupts the countdown before restart.
  for(int t=11600;t<16600;t+=200)assert(!line(t,0.15f)); // Require a new five seconds of uninterrupted spare capacity.
  assert(line(16600,0.15f)&&line(16800,13.2f,true)&&line(17000,14.9f,true)); // Tapered charging and another load can coexist.
  assert(!line(17200,15.001f,true)&&!p.tripped); // Even a small excess sheds on the first sample.
  p=LinePowerControl{};s.reserveA=1;assert(!line(200,0)&&!line(400,0)); // The current 1 A reserve would block this future rating.
  s.supplyA=16;assert(!s.valid());
}'''
        with tempfile.TemporaryDirectory() as folder:
            source=Path(folder)/'line.cpp'; exe=source.with_suffix('.exe')
            source.write_text(code,encoding='utf-8')
            for command in [[shutil.which('g++'),'-std=c++17',str(source),'-o',str(exe)],[str(exe)]]:
                result=subprocess.run(command,capture_output=True,text=True)
                self.assertEqual(result.returncode,0,result.stdout+result.stderr)

    def test_temperature_aware_charging(self):
        """Run the release allocator and automatic heater against timely and delayed feedback."""
        fw,solar,jbd=map(read,['Firmware.ino','Solar_Automation.ino','JBD_BMS.ino'])
        def span(text,left,right):
            start=text.index(left)
            return text[start:text.index(right,start)]
        harness=r'''
#include <cassert>
#include <string>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>
#include <algorithm>
using std::isfinite;using std::max;using std::min;using String=std::string;
uint32_t now=100000;
uint32_t millis(){return now;}
constexpr uint32_t BATTERY_STALE_MS=15000,CONTROLLER_STALE_MS=60000;
enum class ChargerKind{TRISTAR60,PROSTAR40,SMARTSOLAR30,SUNSAVER_MPPT};
enum class ModularDeviceFamily{JBD_BATTERY,LOCAL_IO,SOLAR};
enum class BatteryHeaterMode{OFF,AUTOMATIC,ON};
namespace PinMap{constexpr bool OUTPUT_ACTIVE_HIGH=true;}
''' + span(fw,'struct ChargeCurrentLimitSettings {','struct ChargeVoltageSettings {') + r'''
struct {
 ChargeCurrentLimitSettings chargeCurrentLimit;
 const char*batteryChemistry="lifepo4";float batteryCapacityAh=460,criticalLoadShedSocPct=5;
 bool inverterShuntEnabled=true; // Read the selected inverter branch independently of the DC meter.
 bool batteryHeaterControlEnabled=true;BatteryHeaterMode batteryHeaterMode=BatteryHeaterMode::AUTOMATIC;
 float batteryHeaterStartC=5,batteryHeaterTargetC=10,batteryHeaterStopC=15;
}controllerConfig;
struct ModularDeviceRecord{
 const char*id; const char*type; ModularDeviceFamily family;uint8_t output=0;
 bool used=true,enabled=true;int controlMode=0;const char*jbdHardwareId="abc";
};
std::vector<ModularDeviceRecord>modularDevices={
 {"pack","JBD",ModularDeviceFamily::JBD_BATTERY},{"line","AC Charger",ModularDeviceFamily::LOCAL_IO,3},{"truck","Renogy",ModularDeviceFamily::LOCAL_IO,6},
 {"a","TriStar",ModularDeviceFamily::SOLAR},{"b","ProStar",ModularDeviceFamily::SOLAR},{"c","SmartSolar",ModularDeviceFamily::SOLAR}};
const auto*findModularDevice(const char*id){for(auto &v:modularDevices)if(!strcmp(id,v.id))return &v;return (ModularDeviceRecord*)nullptr;}
struct Sample{float value;bool current=true;uint32_t sampleMs=0;bool fresh(uint32_t)const{return current;}}; // Invalidate measurements independently of the transport.
struct Branch{float w=NAN;float powerW()const{return w;}}dcLoadMeterState,inverterLoadMeterState;
enum class AcTransferPosition{INVERTER,LINE_POWER,UNKNOWN};
AcTransferPosition observed=AcTransferPosition::INVERTER;
AcTransferPosition observedAtsSupply(){return observed;}
struct AcMeter{Sample activePowerW{171.8f};}ac;
bool connected=true;
const AcMeter *freshConfiguredPzemAcMeter(){return connected?&ac:nullptr;}
struct Solar{ChargerKind kind;bool enabled=true,controlOnline=true,safetyInhibited=false;int faultBits=0;uint32_t lastSeenMs=now;Sample pvVoltageV{21},chargePowerW{0},chargeCurrentA{0};bool on=false,known=true;const char *id="a";};
Solar solar[3]={{ChargerKind::TRISTAR60},{ChargerKind::PROSTAR40},{ChargerKind::SMARTSOLAR30}};
auto &controllers=solar; // The production solar sum walks the configured controllers.
Solar *findController(const char*id){return solar+id[0]-'a';}
bool measuredSolarControl(const Solar&s,bool&on){on=s.on;return s.known;}
float cold=7,hot=8;
struct{float temperaturesC[3]{};bool hardwareIdKnown=true,hardwareIdLive=true,fresh=true,heaterTimedRequested=false;const char*hardwareId="abc";float nominalCapacityAh=460,jbdSocPct=66;bool jbdFresh()const{return fresh;}float maximumTemperatureC()const{return hot;}}batteryState;
auto*jbdReadingFor(const char*){return &batteryState;}
struct BatteryBankReading{
 float amps=-1,volts=13.2f,soc=66;uint32_t ampsMs=now;
 bool usableSoc()const{return isfinite(soc);}
 static float currentValue(float v){return v;}
 float compensationC(int n)const{return n>0?cold:hot;}
}bank;
bool source=true,stopConfirmed=true,isHouse=true,jbdAutomaticHeatCycle=false;
bool acChargerSourcePermitted(){return source;}
LinePowerControl linePowerControl;
bool capacity=true;
bool acChargerCapacityPermitted(){return capacity&&!linePowerControl.tripped;}
bool localDeviceChannels(const ModularDeviceRecord&d,uint8_t&i,uint8_t&o){i=1;o=d.output;return !!o;}
bool localDeviceInputActiveLow(const ModularDeviceRecord&){return false;}
bool chargerHigh=true;int heldChannel=0,heldSelection=0; // Vary wiring and the logical selection independently.
bool localDeviceOutputActiveHigh(const ModularDeviceRecord&){return chargerHigh;} // Use the same polarity when the planner reads the output.
int boardOutputMode(uint8_t ch){return ch==heldChannel?heldSelection:0;} // Hold one charger while the other stays in Auto.
struct{bool inputDebouncedKnown[8]={true},inputDebouncedHigh[8]={true},outputLatchKnown=true,outputPinsKnown=true;uint32_t relaySampleMs=now;bool outputLatchHigh[8]{},outputPinHigh[8]{};}localIoState;
bool chargeLimitHolding=false,chargeLimitManualExcluded=false,chargeLimitFeedbackFresh=false,chargeLimitStopsConfirmed=false;
uint32_t chargeLimitStoppedSinceMs=0;const char*chargeLimitReason="";
bool commandConfiguredLocalChargers(bool on,bool stop){assert(!on&&stop);return stopConfirmed;}
bool commandConfiguredSolar(bool on,bool stop){assert(!on&&stop);return stopConfirmed;}
bool serviceChargeCurrentLimit(){return false;}
bool jbdOvervoltageHolding(){return false;}
bool batteryChargeVoltageBlocked(){return false;}
float jbdPreheatTemperatureC(){return cold;}
''' + relay_runtime() + span(solar,'struct CellCurrentWindow {','String chargeCurrentLimitJson()') + span(solar,'struct SolarControllerCommand {','struct PreparedSolarCommands') + span(solar,'static bool freshSolarTotal(float &watts) {','void beginSolarAutomation()') + span(solar,'struct ActiveSolarLoad {','String solarPolicyJson()') + span(solar,'struct ChargeAllocation {','bool solarManualStartAllowed()') + span(solar,'static bool serviceAdaptiveCharging(','void serviceSolarAutomation()') + span(jbd,'const char *automaticHeaterStopReason()','bool jbdTimedHeaterReady(') + r'''
unsigned disconnectedMask=0; // Keep polling peers while individual controllers stop responding.
bool tick(bool demand=true,unsigned ms=5001,bool blocked=false){
 batteryState.temperaturesC[0]=35;batteryState.temperaturesC[1]=cold;batteryState.temperaturesC[2]=hot;
 now+=ms;localIoState.relaySampleMs=bank.ampsMs=now;for(auto&s:solar)if(!(disconnectedMask&(1u<<(&s-solar))))s.lastSeenMs=s.chargePowerW.sampleMs=now;
 return serviceAdaptiveCharging(bank,demand,blocked,true);
}
int main(){
 auto&l=controllerConfig.chargeCurrentLimit;
 assert(l.valid()&&!l.adaptive());
 l.configured=l.overrideManual=l.lf230=l.preheat=true;l.ceilingA=300;l.minimumOffMs=30000;l.lineChargerA=80;l.vehicleChargerA=60;
 for(bool high:{false,true})for(int channel:{3,6})for(int selection:{-1,1}){ // Exercise both chargers and both ways of wiring an output.
   chargerHigh=high;heldChannel=channel;heldSelection=selection; // Set a logical selection and keep the electrical level separate.
   relayOverrides.set(channel,selection,channel==3?"ac-charger-enable":"renogy-enable","0123456789abcdef01234567",now); // Attach the request to one page.
   ChargeAllocation plan;plan.available=300; // Both charger ratings fit without changing any production check.
   plan.selectLocal(true,channel==3,true);plan.selectLocal(true,channel==3,false); // Process Manual and normal equipment demand in priority order.
   assert(plan.localSelected==(selection>0?(1U<<(channel-1)):0)); // Off must never look like a demand for current.
   assert(plan.available==300-(selection>0?(channel==3?80:60):0)); // Reserve the selected rating once, regardless of wiring.
   relayOverrides.set(channel,0,"",nullptr,now); // Return the tested channel to Auto.
 } // End the wiring matrix.
 chargerHigh=true;heldChannel=heldSelection=0; // Restore the automatic device fixture.
 for(auto id:{"a","b","c"}){solarControllerCommands.emplace_back();solarControllerCommands.back().id=id;}
 solar[1].id="b";solar[2].id="c"; // Keep all three physical owners distinct.

 assert(!tick(false)&&!chargePreheatRequested()&&automaticHeaterStopReason());
 assert(tick()&&chargePreheatRequested()&&!automaticHeaterStopReason()&&!chargeOutputs&&!reservedChargeA);
 assert(tick(true,5001,true)&&!chargePreheatRequested()&&automaticHeaterStopReason());
 assert(tick()&&chargePreheatRequested());
 cold=10;hot=11;assert(!tick()&&chargePreheatRequested()&&fabs(chargeWindow.limitA-170.2)<.01&&reservedChargeA==0&&solarControllerCommands[0].budgeted); // Zero measured solar is not a 60 A draw.
 assert(!tick(true,2500)&&reservedChargeA==0&&!chargeOutputs); // Keep staged starts after a new grant.
 tick();tick();assert(solarControllerCommands[1].budgeted&&solarControllerCommands[2].budgeted&&!chargeOutputs); // Non-Active starts still stage all available solar first.
 tick();tick();assert(reservedChargeA==140&&adaptiveChargerAllowed(3)&&adaptiveChargerAllowed(6)); // An 80 A charger and a 60 A vehicle charger fit alongside zero measured solar.
 cold=12;hot=13;tick();assert(!chargePreheatRequested()&&automaticHeaterStopReason());
 cold=hot=25;tick();tick();assert(reservedChargeA==140&&chargeWindow.limitA==300&&adaptiveChargerAllowed(6));
 batteryState.jbdSocPct=95;tick();assert(chargeWindow.limitA==230&&reservedChargeA<=230);
 cold=10;hot=11;tick();assert(fabs(chargeWindow.limitA-55.2)<.01&&reservedChargeA<=55.2);
 batteryState.fresh=false;assert(tick()&&!reservedChargeA&&!chargePreheatRequested());
 batteryState.fresh=true;hot=56;assert(tick()&&chargeWindow.limitA==0);
 cold=hot=25;batteryState.jbdSocPct=100;assert(tick()&&!reservedChargeA);
 batteryState.jbdSocPct=66;
 for(int i=0;i<6;i++)tick();
 assert(reservedChargeA==140);bank.amps=303;assert(tick()&&chargeLimitHolding&&!chargeOutputs);
 bank.amps=0;stopConfirmed=false;assert(tick(true,31000)&&chargeLimitHolding);
 stopConfirmed=true;assert(tick()&&tick(true,29999));tick();tick();
 for(int i=0;i<5;i++)tick();
 assert(!chargeLimitHolding&&reservedChargeA>0&&reservedChargeA<140);
 source=false;tick();assert(!adaptiveChargerAllowed(3));
 cold=7;hot=9;localIoState.inputDebouncedHigh[0]=false;for(auto&s:solar)s.pvVoltageV.value=0;
 assert(tick()&&!chargePreheatRequested());
 source=true;hot=15;assert(tick()&&!chargePreheatRequested());
 cold=hot=4;assert(!automaticHeaterStopReason());
 l.savedCells=l.cells();l.lf230=false;l.custom=true;l.savedCells.bands[0].fromC=-5;l.savedCells.bands[1].fromC=10;l.savedCells.bands[0].rates[0]=.1f;
 cold=0;hot=1;source=true;capacity=false;assert(l.valid());tick();assert(fabs(chargeWindow.limitA-46)<.01&&chargePreheatRequested()&&!adaptiveChargerAllowed(3));
 linePowerControl.tripped=true;source=false;tick();assert(chargePreheatRequested()&&!adaptiveChargerAllowed(3));
 linePowerControl.tripped=false;source=true;capacity=true;tick();assert(!adaptiveChargerAllowed(3));
 l.lineChargerA=30;tick();tick();assert(adaptiveChargerAllowed(3));
 cold=hot=52;l.savedCells.bands[2].rates[0]=0;tick();assert(!adaptiveChargerAllowed(3)&&chargeWindow.coolingNeeded&&!chargePreheatRequested());
 cold=hot=-6;tick();assert(chargeWindow.limitA==0&&!adaptiveChargerAllowed(3));
  l.custom=false;l.lf230=true;l.lineChargerA=30;cold=11.8f;hot=11.9f;source=false;capacity=false; // Reproduce the owner's inverter, dark arrays and unpowered truck input.
  for(auto&s:solar){s.pvVoltageV.value=1;s.chargePowerW.value=0;s.on=true;} // Enabled solar controllers were idle at the time of the failed click.
  for(int i=0;i<4;++i)tick(); // Let automatic scheduling settle before the manual operation.
  assert(reservedChargeA==0&&solarOutputKnown&&!solarOutputA&&!adaptiveChargerAllowed(6)); // Automatic Renogy must still wait for vehicle power.
  relayOverrides.set(6,1,"renogy-enable","0123456789abcdef01234567",now); // Operate the enable terminal only while on the relay page.
  tick(true,1);assert(adaptiveChargerAllowed(6)&&reservedChargeA<=chargeWindow.limitA&&!chargePreheatRequested()); // Reserve the full 60 A on the first press without faking truck power.
  tick();assert(adaptiveChargerAllowed(6)); // Ordinary scheduling cannot undo the held manual selection.
  localIoState.inputDebouncedKnown[0]=false;tick();assert(!adaptiveChargerAllowed(6)); // Missing input evidence remains distinct from a known low reading.
  localIoState.inputDebouncedKnown[0]=true;relayOverrides.set(6,0,"",nullptr,now);tick();assert(!adaptiveChargerAllowed(6)); // Automatic control resumes on exit.
  cold=hot=4;source=capacity=true; // Preserve the fixed-limit transition exercise.
 l.lf230=false;l.recoveryA=5;tick();assert(!chargePreheatRequested()&&adaptiveChargerAllowed(3));
 // Replay the owner's inverter test with the DC meter absent and discrepant input and AC readings.
 l.lf230=true;l.recoveryA=0;l.custom=false;l.lineChargerA=30;l.vehicleChargerA=60;cold=11.55f;hot=11.65f;bank.soc=batteryState.jbdSocPct=90;
 assert(l.valid()&&l.adaptive()); // Use the installed cell profile after the separate fixed-current case.
 source=false;localIoState.inputDebouncedHigh[0]=false;bank.amps=-18.47f;inverterLoadMeterState.w=9.86f;
 for(auto&s:solar){s.pvVoltageV.value=0;s.chargePowerW.value=0;s.on=false;}
 solar[0].pvVoltageV.value=78.97f;solar[2].pvVoltageV.value=13.30f;bank.volts=13.29f;
 activeSolarLoad.update(true);assert(activeSolarLoad.watts==171.8f&&!activeSolarLoad.covered);
 assert(!tick()&&solarControllerCommands[0].budgeted&&!solarControllerCommands[2].daylight&&!chargeOutputs);
 assert(fabs(chargeWindow.limitA-170.2f)<.01f); // The first upstream grant needs no dwell timer.
 solar[0].on=true;solar[0].chargePowerW.value=38.56f;bank.amps=2;activeSolarLoad.update(true);
 assert(!activeSolarLoad.covered&&activeSolarLoad.supplement(true)); // A positive bank reading cannot hide real inverter demand.
 localIoState.inputDebouncedHigh[0]=true;tick(true,200);assert(!adaptiveChargerAllowed(6)); // Wait for the configured stage and new current reading.
 tick();assert(adaptiveChargerAllowed(6)&&!adaptiveChargerAllowed(3)); // Vehicle power is available, Line Power is not.
 solar[0].chargePowerW.value=175;bank.amps=-24;batteryState.heaterTimedRequested=true;
 activeSolarLoad.update(true);tick();assert(activeSolarLoad.covered&&!activeSolarLoad.supplement(true)&&!chargeOutputs); // Battery heating never creates an extra load request.
 dcLoadMeterState.w=20;activeSolarLoad.update(true);assert(!activeSolarLoad.covered&&fabs(activeSolarLoad.watts-191.8f)<.01f);
 ac.activePowerW.current=false;activeSolarLoad.update(true);assert(fabs(activeSolarLoad.watts-29.86f)<.01f); // Discard stale output.
 ac.activePowerW.current=true;observed=AcTransferPosition::LINE_POWER;activeSolarLoad.update(true);
 assert(fabs(activeSolarLoad.watts-29.86f)<.01f&&activeSolarLoad.covered); // Line Power output does not feed back as inverter load.
 source=true;tick();assert(!chargeOutputs); // No automatic supplements when the solar measurement covers the branches.
 solar[0].chargePowerW.value=10;activeSolarLoad.update(true);tick();assert(adaptiveChargerAllowed(3)); // Respect the configured supply.
 tick();assert(adaptiveChargerAllowed(6)&&adaptiveChargerAllowed(3)); // Both sources may cover a shortfall when the ratings fit.
 solar[0].chargePowerW.value=180;solar[1].chargePowerW.current=false;activeSolarLoad.update(true);assert(activeSolarLoad.covered&&!activeSolarLoad.complete&&activeSolarLoad.solarW>=180); // A reporting panel alone can cover the measured load.
 solar[1].chargePowerW.current=true;inverterLoadMeterState.w=dcLoadMeterState.w=NAN;activeSolarLoad.update(true);
 assert(!isfinite(activeSolarLoad.watts)&&!activeSolarLoad.covered); // Heater-only bank discharge cannot manufacture a camper measurement.
 observed=AcTransferPosition::INVERTER;activeSolarLoad.update(false);assert(!activeSolarLoad.priority&&!activeSolarLoad.covered&&!isfinite(activeSolarLoad.watts)); // Storage clears load priority.
 // A 200 W refrigerator starts while the battery heater is already drawing power.
 source=false;inverterLoadMeterState.w=9.8f;localIoState.inputDebouncedHigh[0]=false;
 bank.amps=-24.91f;ac.activePowerW.value=200;solar[0].chargePowerW.value=25;solar[1].pvVoltageV.value=13.38f;solar[1].chargePowerW.value=.3f;
 activeSolarLoad.update(true);tick();tick();assert(activeSolarLoad.watts==200&&!activeSolarLoad.covered&&!chargeOutputs);
 assert(solarControllerCommands[0].budgeted&&solarControllerCommands[1].budgeted&&!solarControllerCommands[2].daylight); // Use both viable arrays.
 localIoState.inputDebouncedHigh[0]=true;tick();tick();assert(adaptiveChargerAllowed(6)&&!adaptiveChargerAllowed(3)); // Vehicle comes online. No VEVOR on inverter.
 assert(fabs(reservedChargeA-(60.0f+25.3f/bank.volts))<.01f&&reservedChargeA<=chargeWindow.limitA); // Count solar output plus full switched current.
 solar[0].chargePowerW.value=202;activeSolarLoad.update(true);tick();assert(activeSolarLoad.covered&&!chargeOutputs&&solarControllerCommands[0].budgeted); // Heater discharge cannot hold Renogy on.
 solar[0].chargePowerW.value=25;activeSolarLoad.update(true);tick();tick();assert(adaptiveChargerAllowed(6)&&!adaptiveChargerAllowed(3));
 localIoState.inputDebouncedHigh[0]=false;tick(true,1);assert(!chargeOutputs); // Losing vehicle power immediately takes back the grant.

 activeSolarLoad.update(true);cold=4;assert(tick()&&!chargeOutputs&&!reservedChargeA); // Even a real load cannot permit cold charging.
 cold=11.55f;assert(!tick(true,5001,true)&&!chargeOutputs&&!reservedChargeA); // Keep the pack voltage stop.
 batteryState.fresh=false;assert(tick()&&!chargeOutputs&&!reservedChargeA); // Missing pack evidence removes permission.
 // Reproduce Line Power, weak combined solar, 91 percent, 55.2 A allowed and a 30 A VEVOR.
 batteryState.fresh=true;source=capacity=true;observed=AcTransferPosition::LINE_POWER;
 bank.soc=batteryState.jbdSocPct=91;bank.amps=-1.18f;bank.volts=13.41f;inverterLoadMeterState.w=9.7f;dcLoadMeterState.w=NAN;
 for(auto &s:solar){s.on=false;s.known=true;s.pvVoltageV.value=0;s.chargePowerW.value=0;s.chargePowerW.current=true;}
 solar[1].on=true;solar[1].chargePowerW.value=.12f;solar[1].pvVoltageV.value=14.1f;
 activeSolarLoad.update(true);assert(!activeSolarLoad.covered);tick();assert(fabs(chargeWindow.limitA-55.2f)<.01f);
 assert(adaptiveChargerAllowed(3)&&solarControllerCommands[1].budgeted); // 0.12 W and 30 A both fit.
 solar[1].known=false;solar[1].chargePowerW.value=0;tick();assert(adaptiveChargerAllowed(3)); // A fresh measured zero does not become a 40 A reservation.
 solar[0].pvVoltageV.value=74.5;solar[0].chargePowerW.value=5.2f;solar[0].chargeCurrentA.value=.40f;
 activeSolarLoad.update(true);tick();tick();tick();
 assert(adaptiveChargerAllowed(3)&&fabs(reservedChargeA-30.4f)<.01f&&fabs(solarOutputA-.4f)<.01f); // Replay the measured TriStar and 30 A VEVOR.
 for(const auto &slot:solarControllerCommands)assert(slot.budgeted); // All three solar chargers remain eligible.
 solar[1].chargeCurrentA.value=.04f;solar[2].chargeCurrentA.value=.12f;tick();assert(fabs(solarOutputA-.56f)<.001f);
 solar[2].chargeCurrentA.value=solar[1].chargeCurrentA.value=0;solar[0].chargeCurrentA.value=0;solar[0].chargePowerW.value=0;
 solar[1].known=true;solar[1].on=true;activeSolarLoad.update(true);
 capacity=false;tick();assert(!adaptiveChargerAllowed(3));tick();assert(solarControllerCommands[1].budgeted); // Other AC appliances keep priority.
 capacity=true;source=false;observed=AcTransferPosition::INVERTER;tick();assert(!adaptiveChargerAllowed(3)); // No self-charging.
 source=true;observed=AcTransferPosition::LINE_POWER;solar[1].on=true;solar[1].chargePowerW.value=15;activeSolarLoad.update(true);tick();
 assert(!adaptiveChargerAllowed(3)&&solarControllerCommands[1].budgeted); // Sufficient solar still takes the whole load.
 solar[1].chargePowerW.value=.1f;activeSolarLoad.update(true);bank.soc=batteryState.jbdSocPct=90;tick();tick();
 assert(adaptiveChargerAllowed(3)&&solarControllerCommands[1].budgeted); // When both fit, keep both.
 tick(true,5001,true);assert(!chargeOutputs&&!reservedChargeA); // The voltage guard still stops all chargers.
 solar[1].known=false;solar[1].chargePowerW.current=false;activeSolarLoad.update(true);tick();tick();
 assert(!solarOutputKnown&&adaptiveChargerAllowed(3)&&!solarControllerCommands[1].budgeted); // An unavailable solar peer no longer prevents a Line Power start.
 solar[1].chargePowerW.current=true; // Exercise transport loss with the last power value still present.
 for(unsigned mask=1;mask<=7;++mask){ // Each controller alone, each pair and all three absent.
  disconnectedMask=0;source=false;localIoState.inputDebouncedHigh[0]=false;bank.amps=-1; // Remove both local supplies.
  for(auto &s:solar){s.on=true;s.known=true;s.chargePowerW.value=0;s.chargeCurrentA.value=0;s.pvVoltageV.value=0;} // Fresh zero output is valid.
  tick();activeSolarLoad.update(true);tick(); // Give all solar sources a valid grant before loss.
  disconnectedMask=mask; // Keep the old samples, including previously enabled sources.
  for(int i=0;i<3;++i)if(mask&(1u<<i)){solar[i].chargePowerW.value=1300;solar[i].chargeCurrentA.value=90;} // Never reuse a disconnected reading.
  tick(true,CONTROLLER_STALE_MS+1);activeSolarLoad.update(true); // Only responding devices acquire new samples.
  assert(!activeSolarLoad.complete&&!activeSolarLoad.covered&&std::isfinite(activeSolarLoad.solarW)==(mask!=7)); // Empty coverage is unknown.
  source=true;tick();assert(adaptiveChargerAllowed(3)&&!solarOutputKnown&&solarOutputA==0); // A new AC grant works even with the entire solar bus absent.
  for(int i=0;i<3;++i)assert(solarControllerCommands[i].budgeted==!(mask&(1u<<i))); // Keep healthy solar operating.
  capacity=false;tick();assert(!adaptiveChargerAllowed(3)); // The actual Line Power meter remains required.
  localIoState.inputDebouncedHigh[0]=true;tick();assert(adaptiveChargerAllowed(6)); // Vehicle charging remains independent of a Line Power hold.
  localIoState.inputDebouncedHigh[0]=false;capacity=true;bank.amps=150;tick();assert(!chargeOutputs); // Net current leaves less than the 30 A required for a start.
  bank.amps=-1;tick();assert(adaptiveChargerAllowed(3)); // Release the load and re-evaluate fresh bank data.
  for(auto &s:solar){s.chargePowerW.value=0;s.chargeCurrentA.value=0;} // Do not reintroduce a stale sample.
  disconnectedMask=0;solar[0].chargeCurrentA.value=2;tick();assert(solarOutputKnown&&solarOutputA==2&&adaptiveChargerAllowed(3)); // Rejoin and count real production immediately.
 }
 solar[0].chargeCurrentA.value=0; // Return to the original low-output case.
 solar[1].chargePowerW.current=true;solar[1].known=true;solar[0].chargePowerW.value=5.0f;bank.soc=batteryState.jbdSocPct=91;
 activeSolarLoad.update(false);for(int i=0;i<6;i++)tick();
 assert(solarOutputKnown&&adaptiveChargerAllowed(3)&&reservedChargeA<31); // Storage and recovery also use delivered solar.
 bank.amps=56;assert(tick()&&chargeLimitHolding&&!chargeOutputs); // Real bank current still preempts every allocation.


}
'''
        with tempfile.TemporaryDirectory() as folder:
            src,binary=Path(folder)/'charging.cpp',Path(folder)/'charging.exe'
            src.write_text(harness,encoding='utf8')
            for cmd in [[shutil.which('g++'),'-std=c++17',str(src),'-o',str(binary)],[str(binary)]]:
                run=subprocess.run(cmd,capture_output=True,text=True)
                self.assertEqual(run.returncode,0,run.stdout+run.stderr)

    def test_ac_charger_supply_gate_and_raw_override(self):
        solar, io = read('Solar_Automation.ino'), read('Local_IO.ino')
        policy = solar[solar.index('bool acChargerBatteryPermitted()'):solar.index('static bool serviceChargeCurrentLimit')]
        start = io.index('  // Battery protection applies to normal charger operation')
        clamp = io[start:io.index('  const int8_t manualFan=', start)]
        harness = r'''
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
using String=std::string;using std::isfinite;
constexpr uint32_t BATTERY_STALE_MS=30000;
template<class T>void logEvent(const char*,const char*,const T&){}
enum class ModularDeviceFamily{LOCAL_IO};
struct Record{bool enabled=true;ModularDeviceFamily family=ModularDeviceFamily::LOCAL_IO;const char*type="AC Charger";const char*id="charger";int controlMode=0;bool high=true;};
std::vector<Record>modularDevices={Record{}};
struct{bool outputRequestedHigh[8]={},outputLatchHigh[8]={},outputLatchKnown=true,inputDebouncedKnown[8]={},inputDebouncedHigh[8]={};}localIoState;
struct{struct{float value=10;bool fresh(uint32_t)const{return true;}}jbdSocPct,jbdCurrentA;bool jbdFresh()const{return true;}bool chargeAllowed()const{return true;}}batteryState;
struct BatteryBankReading{float soc,amps;static BatteryBankReading read(){return {batteryState.jbdSocPct.value,batteryState.jbdCurrentA.value};}bool canCharge()const{return batteryState.jbdFresh()&&batteryState.chargeAllowed();}bool usableSoc()const{return batteryState.jbdFresh();}}; // The fixture uses the configured BMS as the selected bank.
bool chargeLimitHolding=false,chargeLimitManualExcluded=false,sourcePermitted=false,protection=false;int raw=0;
bool batteryChargeVoltageBlocked(){return false;}
bool batteryChargeProtectionLatched(){return protection;}
struct{struct{bool dual()const{return false;}}transfer;}controllerConfig;
bool acChargerSourcePermitted(){return sourcePermitted;}
bool capacity=true,rated=true;
bool acChargerCapacityPermitted(){return capacity;}
bool lineChargerRatingPermitted(){return rated;}
bool localDeviceChannels(const Record&r,uint8_t&i,uint8_t&o){i=!strcmp(r.type,"Renogy")?5:0;o=3;return true;}
bool localDeviceOutputActiveHigh(const Record&r){return r.high;}
bool localDeviceInputActiveLow(const Record&){return true;}
int boardOutputMode(uint8_t){return raw;}
namespace PinMap{constexpr bool OUTPUT_ACTIVE_HIGH=true;} // Match the relay's unconfigured polarity.
bool grant=true;bool adaptiveChargerAllowed(uint8_t){return grant;} // Exercise the final grant check independently of scheduling.
int modeWrites=0; // An already inactive relay needs no second write.
bool setBoardOutputMode(uint8_t ch,int8_t value,String&){++modeWrites;raw=value;localIoState.outputLatchHigh[ch-1]=(value>0)==modularDevices[0].high;return true;} // Mirror the board driver's logical-to-electrical conversion.
bool readBoardOutput(uint8_t ch,bool&high){high=localIoState.outputLatchHigh[ch-1];return true;}
bool writeBoardOutput(uint8_t ch,bool on,bool high){localIoState.outputLatchHigh[ch-1]=localIoState.outputRequestedHigh[ch-1]=on==high;return true;}
''' + relay_runtime() + policy + '\nvoid clampOutputs(){\n' + clamp + r'''
}
int main(){
 for(bool high:{false,true})for(int mode:{-1,0,1})for(bool allow:{false,true}){
  auto&r=modularDevices[0];r.high=high;r.controlMode=mode;raw=0;sourcePermitted=false;
  writeBoardOutput(3,true,high);commandConfiguredLocalChargers(allow);assert(localIoState.outputLatchHigh[2]!=high);
  sourcePermitted=true;commandConfiguredLocalChargers(allow);bool expected=mode>0||(mode==0&&allow);assert((localIoState.outputLatchHigh[2]==high)==expected);
  sourcePermitted=false;writeBoardOutput(3,true,high);clampOutputs();assert(localIoState.outputLatchHigh[2]!=high);
  for(int overrideMode:{-1,1}){
   raw=overrideMode;bool level=(overrideMode>0)==high;localIoState.outputLatchHigh[2]=level; // Test the real electrical level for the configured polarity.
   commandConfiguredLocalChargers(true);clampOutputs();assert(localIoState.outputLatchHigh[2]==level);
  }
 }
 raw=0;auto&r=modularDevices[0];r.high=true;r.controlMode=0;sourcePermitted=true;chargeLimitHolding=true;
 commandConfiguredLocalChargers(true);assert(!localIoState.outputLatchHigh[2]);chargeLimitHolding=false;
 commandConfiguredLocalChargers(false);assert(!localIoState.outputLatchHigh[2]);
 commandConfiguredLocalChargers(true);assert(localIoState.outputLatchHigh[2]);
  grant=false;commandConfiguredLocalChargers(true);assert(!localIoState.outputLatchHigh[2]); // Losing a grant stops the charger.
 for(const char*type:{"Renogy","AC Charger"})for(bool high:{false,true})for(int selection:{-1,1}){ // Model a withdrawn allowance for both charging outputs.
   r.type=type;r.high=high;raw=selection;modeWrites=0;writeBoardOutput(3,selection>0,high); // Begin with a known terminal state.
   for(int pass=0;pass<2;pass++){ // A current stop may observe Manual but must never change it.
     chargeLimitManualExcluded=false;
     assert(commandConfiguredLocalChargers(true,true)==(selection<0));
     clampOutputs();assert(raw==selection&&!modeWrites&&localIoState.outputLatchHigh[2]==((selection>0)==high));
     assert(chargeLimitManualExcluded==(selection>0));
   }
   raw=0;assert(commandConfiguredLocalChargers(true,true)&&localIoState.outputLatchHigh[2]!=high); // Auto resumes normal stopping.
 } // End the two-polarity check.
 raw=0;r.high=true;grant=true;commandConfiguredLocalChargers(true); // Resume the original Auto checks with the AC charger selected.
 protection=true;clampOutputs();assert(!localIoState.outputLatchHigh[2]);protection=false;
 capacity=false;r.controlMode=1;commandConfiguredLocalChargers(true);assert(!localIoState.outputLatchHigh[2]);
 capacity=true;rated=false;commandConfiguredLocalChargers(true);assert(!localIoState.outputLatchHigh[2]);
 rated=true;commandConfiguredLocalChargers(false);assert(localIoState.outputLatchHigh[2]);
 capacity=false;clampOutputs();assert(!localIoState.outputLatchHigh[2]);capacity=true;r.controlMode=0;
 r.type="Renogy";sourcePermitted=false;localIoState.inputDebouncedKnown[4]=true;localIoState.inputDebouncedHigh[4]=false;
 commandConfiguredLocalChargers(true);clampOutputs();assert(localIoState.outputLatchHigh[2]);
 localIoState.inputDebouncedHigh[4]=true;commandConfiguredLocalChargers(true);assert(!localIoState.outputLatchHigh[2]);
}
'''
        with tempfile.TemporaryDirectory(prefix='solstice-charger-gate-') as folder:
            source, binary = Path(folder)/'charger.cpp', Path(folder)/'charger.exe'
            source.write_text(harness, encoding='utf-8')
            built = subprocess.run([shutil.which('g++'), '-std=c++17', str(source), '-o', str(binary)], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            result = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_retain_only_a_running_line_on_software_restart(self):
        # Test actual initialization including fallback and every output register write.
        io, fw = read('Local_IO.ino'), read('Firmware.ino')
        self.assertIn('beginLocalIo(!linePowerControl.tripped && settingsStartup == 1 && esp_reset_reason() == ESP_RST_SW)',fw)
        self.assertIn('if (!lineRetained) beginAtsController();',fw)
        types = fw[fw.index('struct ContactorSequence {'):fw.index('struct InverterRemoteState {')]
        enums = '\n'.join(re.findall(r'enum class (?:AtsSource|AtsPhase)[^;]*;', fw))
        wiring = fw[fw.index('enum class TransferDesign'):fw.index('struct ControllerConfiguration {')]
        control = read('State_Control.ino')
        methods = control[control.index('inline void ContactorSequence::enter'):control.index('void serviceInverterRemotePolicy()')]
        signals = io[io.index('struct TransferTrace {'):io.index('static void recordPairWrite(')]
        init = io[io.index('static bool initializeTca9554()'):io.index('bool boardOutputExpanderOnline()')]
        sample = io[io.index('static bool sampleLocalDigitalInputs()'):io.index('void serviceLocalIo()')]
        boot = io[io.index('static bool readRunningRelayBank('):io.index('static bool sampleLocalDigitalInputs()')]
        harness = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <vector>
#include <array>
using std::isfinite;
enum { HIGH=1,INPUT_PULLUP=2,TCA9554_INPUT_REGISTER=0,TCA9554_OUTPUT_REGISTER=1,TCA9554_POLARITY_REGISTER=2,TCA9554_CONFIG_REGISTER=3 };
struct Bus {void begin(int,int,int){}} Wire;
namespace PinMap{constexpr int I2C_SDA=42,I2C_SCL=41; int inputGpio(int i){return i-1;}}
void pinMode(int,int){}
template<class... Args> void logEvent(Args...){}
void strlcpy(char* b,const char* t,size_t n){strncpy(b,t,n-1);b[n-1]=0;}
uint32_t nowMs=250,localIoLastServiceMs=0;
constexpr uint32_t DIGITAL_INPUT_SAMPLE_MS=50;
uint8_t raw=0,change=0,delayExtra=0;
void delay(uint32_t n){nowMs+=n+delayExtra;raw^=change;}
int digitalRead(int i){return (raw>>i)&1U;}
uint32_t millis(){return nowMs;}
uint64_t esp_timer_get_time(){return uint64_t(millis())*1000;}
''' + enums + wiring + types + methods + r'''
AtsState atsState;
struct Config {
 TransferHardware transfer{TransferDesign::DUAL,2,3};
 uint8_t aAcPresentInputChannel=1,bAcPresentInputChannel=2,camperAcPresentInputChannel=3,atsPositionAInputChannel=5,atsPositionBInputChannel=4;
 bool aAcPresentInputActiveLow=true,bAcPresentInputActiveLow=true,camperAcPresentInputActiveLow=true,atsPositionAInputActiveLow=true,atsPositionBInputActiveLow=true;
}controllerConfig;
struct Io {
 bool inputDebouncedKnown[8]{},inputDebouncedHigh[8]{},inputRawHigh[8]{},inputCandidateHigh[8]{};
 bool outputRequestedHigh[8]{},outputLatchHigh[8]{},outputPinHigh[8]{};
 unsigned inputStableSamples[8]{}; uint32_t relaySampleMs=0;
 bool outputLatchKnown=false,outputPinsKnown=false,vehiclePowerAvailableKnown=false,generatorRunningKnown=false;
}localIoState;
bool mapOk=true,tca9554Online=false;
int overridePin=0,failRead=0,nRead=0;
int boardOutputMode(int n){return n==overridePin;}
bool validIoAssignmentChannels(const Config& c){return mapOk&&c.transfer.valid();}
uint8_t inactive=0,tca9554OutputLatch=0,bank=0,direction=0,polarity=0,pinError=0;
bool configuredOutputActiveHigh(int ch){return !(inactive&(1U<<(ch-1)));}
std::vector<uint8_t> writes;
bool tca9554ReadRegister(int reg,uint8_t& v){
 if(++nRead==failRead)return false;
 v=reg==TCA9554_CONFIG_REGISTER?direction:reg==TCA9554_POLARITY_REGISTER?polarity:reg==TCA9554_INPUT_REGISTER?bank^pinError:bank;
 return true;
}
bool tca9554WriteRegister(int reg,uint8_t v){
 if(reg==TCA9554_CONFIG_REGISTER){direction=v;return true;}
 assert(reg==TCA9554_OUTPUT_REGISTER);writes.push_back(v);bank=v;return true;
}
void resetLocalIoInputEvidence(){atsState.pair.inputs={};}
''' + sample + signals + init + boot + r'''
int main(){
 auto reset=[](){
   controllerConfig=Config{};atsState=AtsState{};localIoState=Io{};resetTransferTrace();writes.clear();
   bank=4;raw=uint8_t(~14U);localIoLastServiceMs=0;mapOk=true;tca9554Online=false;
   inactive=direction=polarity=pinError=delayExtra=change=overridePin=nRead=failRead=0;
 };
 auto release=[](bool soft=true){assert(!beginLocalIo(soft));assert(bank==inactive&&!lineRetainedAtBoot);
   for(auto word:writes)assert((word&6)==0);assert(atsState.pair.command==AtsSource::OFF);};
 reset();assert(beginLocalIo(true)&&writes.empty()&&tca9554Online&&lineRetainedAtBoot);
 auto& p=atsState.pair;using S=AtsSource;using Step=ContactorSequence::Step;
 assert(p.inputs.ready()&&p.step==Step::SUPPLY&&p.confirmed==S::LINE_POWER&&p.command==S::LINE_POWER&&p.request==S::AUTO);
 assert(atsState.outputAcValid&&localIoState.outputPinHigh[2]&&!localIoState.outputPinHigh[1]);
 ContactorSequence::Sample ok{true,false,true,false,true,true,true,false,0,false,true};
 p.advance(nowMs,ok,installedTransferTiming);assert(p.command==S::LINE_POWER&&p.step==Step::SUPPLY);
 ok.linePower=false;p.advance(nowMs+100,ok,installedTransferTiming);assert(p.command==S::OFF&&p.step==Step::OPENING);
 reset();bank=0x8c;assert(beginLocalIo(true)&&writes.size()==1&&writes[0]==4&&tca9554OutputLatch==4);
 reset();inactive=0x80;assert(beginLocalIo(true)&&writes.size()==1&&writes[0]==0x84);
 reset();raw^=1;assert(beginLocalIo(true)&&writes.empty()); // Both sources present with only B connected.
 reset();controllerConfig.transfer.linePower=6;bank=32;assert(beginLocalIo(true)&&writes.empty()); // Configurable driver.
 reset();release(false);
 reset();controllerConfig.transfer.keepOffOnRestart=true;release();
 reset();controllerConfig.transfer.design=TransferDesign::LEGACY;release();
 reset();mapOk=false;release();
 reset();overridePin=3;release();
 reset();direction=0xff;release();
 reset();polarity=1;release();
 reset();pinError=4;release();
 reset();delayExtra=200;release();
 for(auto v:{0,2,6}){reset();bank=v;release();} // Open, inverter-only, both.
 for(auto v:{2,4,8,16}){reset();raw^=v;release();} // Source, output and each independent position.
 for(auto v:{1,2,4,8,16}){reset();change=v;release();} // Reject any changing input.
 for(int i=1;i<=12;++i){reset();failRead=i;release();} // Failed reads before and after unrelated latch changes.
}
'''
        with tempfile.TemporaryDirectory() as folder:
            source, binary = Path(folder)/'line.cpp', Path(folder)/'line.exe'
            source.write_text(harness, encoding='utf-8')
            built = subprocess.run([shutil.which('g++'), '-std=c++17', str(source), '-o', str(binary)], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(binary)], capture_output=True, text=True,timeout=10)
            self.assertEqual(ran.returncode, 0, ran.stderr)

    def test_transfer_observations(self):
        """Run the production recorder and JSON formatter with mock GPIO, time and I2C."""
        import json
        io = read("Local_IO.ino")
        capture = io[io.index("struct TransferTrace {"):io.index("void resetLocalIoInputEvidence()")]
        start = io.index('static bool initializeTca9554() {')
        init = io[start:io.index('\n}',start)+2]  # Use the actual latch and direction sequence.
        writer = io[io.index("bool writeContactorPair("):io.index("static bool writeRelayLatch(")]
        fw = read("Firmware.ino")
        seq = fw[fw.index("struct ContactorSequence {"):fw.index("static constexpr ContactorSequence::Timing")]
        harness = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>
struct String : std::string {
 using std::string::string; using std::string::operator+=; using std::string::operator=;
 String(uint64_t n):std::string(std::to_string(n)){}
 bool reserve(size_t n){std::string::reserve(n);return true;}
 String& operator+=(uint32_t n){append(std::to_string(n));return *this;}
};
enum class AtsSource{OFF,AUTO,INVERTER,LINE_POWER};
enum{HIGH=1,TCA9554_OUTPUT_REGISTER=1,TCA9554_INPUT_REGISTER=0,TCA9554_CONFIG_REGISTER=3}; // Model the expander registers.
uint8_t inactive=0; // Fixture electrical pattern for inactive outputs.
bool configuredOutputActiveHigh(int i){return !(inactive&(1U<<(i-1)));} // Include mixed-polarity startup tests.
struct {struct{bool dual()const{return true;}bool valid()const{return true;}int inverter=2,linePower=3;}transfer;
 uint8_t aAcPresentInputChannel=8,bAcPresentInputChannel=2,camperAcPresentInputChannel=3,atsPositionAInputChannel=4,atsPositionBInputChannel=5;
 bool aAcPresentInputActiveLow=false,bAcPresentInputActiveLow=true,camperAcPresentInputActiveLow=true,atsPositionAInputActiveLow=true,atsPositionBInputActiveLow=true;
}controllerConfig;
struct {bool inputDebouncedKnown[8]{},inputDebouncedHigh[8]{},outputRequestedHigh[8]{},outputLatchHigh[8]{},outputPinHigh[8]{};
 unsigned inputStableSamples[8]{};uint32_t relaySampleMs=0;bool outputLatchKnown=false,outputPinsKnown=false;}localIoState;
namespace PinMap{int inputGpio(int channel){return channel-1;}}
int raw[8]={1,1,1,1,1,1,1,0};
int digitalRead(int i){return raw[i];}
uint64_t clockUs=4294967200ULL;
uint64_t esp_timer_get_time(){return clockUs;}
uint32_t millis(){return clockUs/1000;}
''' + seq + r'''
struct{ContactorSequence pair;}atsState;
ContactorSequence::Timing installedTransferTiming{1000,1000,1000,1000,5000}; // Use the same intervals as the controller.
struct{bool updateActive=false;}otaDiagnostics;
bool tca9554Online=true,failWrite=false,badPins=false; // Simulate transport errors separately from a disagreement at a physical pin.
uint8_t tca9554OutputLatch=8,bank=8; // Retained expander and local intent start with an unrelated relay active.
int failRead=0,readNumber=0,wrongRead=0,directions=0; // Count the pre-enable read and all three post-enable checks.
bool failDirection=false,verifiedInactive=false; // Distinguish an unconfirmed direction write from a wrong latch.
template<class T>bool validIoAssignmentChannels(const T&){return true;} // Keep this fixture focused on driver verification.
int boardOutputMode(int){return 0;} // All outputs use their ordinary equipment owner.
bool tca9554WriteRegister(int reg,uint8_t value){ // Fail a direction write independently of the initial output write.
 clockUs+=60;if(failWrite){tca9554Online=false;return false;} // A missing device cannot prove that retained outputs released.
 if(reg==TCA9554_CONFIG_REGISTER){ // Record whether the initializer enabled output mode prematurely.
   ++directions;assert(verifiedInactive&&bank==inactive&&value==0);return !failDirection; // Verify order and polarity.
 } // End direction request.
 assert(reg==TCA9554_OUTPUT_REGISTER);bank=value;return true; // Apply the simulated latch update.
} // End expander write.
bool tca9554ReadRegister(int reg,uint8_t &value){ // Allow an independent failure on each required read.
 clockUs+=20;if(++readNumber==failRead){tca9554Online=false;return false;} // Model a missing response.
 value=reg==TCA9554_CONFIG_REGISTER?0:bank; // Direction is output after successful setup.
 if((reg==TCA9554_INPUT_REGISTER&&badPins)||readNumber==wrongRead)value^=2; // Flip an inverter bit in the returned byte.
 if(reg==TCA9554_OUTPUT_REGISTER&&value==inactive)verifiedInactive=true; // Record proof obtained before enabling directions.
 return true; // Ordinary reads never restore readiness.
} // End simulated register read.
''' + init + '\n' + capture + writer + r'''
int main(){ // Include an ESP-only reboot with a powered expander.
 auto before=clockUs; // Preserve the recorder rollover scenario.
 auto resetBank=[&](uint8_t old){ // Keep the fake physical bank independent of cached state.
   bank=old;directions=readNumber=wrongRead=failRead=0;failWrite=failDirection=verifiedInactive=false; // Select a fresh startup scenario.
 }; // End setup.
 for(uint8_t pattern:{0U,0x81U}){ // Mixed polarity must work alongside the all-active-high installation.
   inactive=pattern; // Bits zero and seven may drive active-low equipment.
   for(int previous=0;previous<256;++previous){ // Cover every retained latch after an ESP-only reset.
     resetBank(previous);assert(initializeTca9554()&&bank==inactive&&directions==1&&readNumber==4&&tca9554Online); // Check order and bank value.
     assert(localIoState.outputLatchKnown&&localIoState.outputPinsKnown&&localIoState.relaySampleMs); // A complete observation must be published.
   } // End retained bank sweep.
 } // End polarity sweep.
 inactive=0; // Restore this installation's ordinary electrical polarity.
 for(int fault=0;fault<10;++fault){ // Two failed writes plus a missing or wrong byte on each of four reads.
   resetBank(0xff);failWrite=fault==0;failDirection=fault==1; // Start from a retained energized pattern.
   if(fault>=2&&fault<6)failRead=fault-1;else if(fault>=6)wrongRead=fault-5; // Corrupt exactly one transaction.
   assert(!initializeTca9554()&&!tca9554Online&&!localIoState.outputLatchKnown&&!localIoState.outputPinsKnown&&!localIoState.relaySampleMs); // Never retain stale readiness.
   if(!fault||failRead==1||wrongRead==1)assert(!directions); // No direction write without an independently verified inactive latch.
   resetBank(bank);assert(writeContactorPair(AtsSource::OFF)&&!tca9554Online&&bank==0); // A successful release must not hide failed setup.
   atsState.pair.step=ContactorSequence::Step::PICKUP;atsState.pair.command=AtsSource::INVERTER; // Exercise the normal activation preconditions.
   assert(!writeContactorPair(AtsSource::INVERTER)&&!bank); // A partial recovery cannot issue a pickup.
   resetBank(bank);assert(initializeTca9554()&&tca9554Online); // Normal reinitialization recovers automatically.
 } // End failed setup cases.
 resetBank(8);clockUs=before;tca9554OutputLatch=bank;resetTransferTrace(); // Keep test-only fault observations out of the timing fixture.
 observeTransferInputs(false); observeTransferInputs(true);
 atsState.pair.step=ContactorSequence::Step::PICKUP;
 clockUs+=200;observeTransferInputs(false);assert(transferTrace.count==2);
 for(auto side:{AtsSource::LINE_POWER,AtsSource::INVERTER}){
  bool linePower=side==AtsSource::LINE_POWER;
  raw[linePower?1:7]=linePower?0:1;clockUs+=350000;observeTransferInputs(false);
  atsState.pair.command=side;assert(writeContactorPair(side));assert(bank==(linePower?12:10));
  raw[linePower?4:3]=0;clockUs+=7000;observeTransferInputs(false);
  raw[2]=0;clockUs+=2000;observeTransferInputs(false);
  for(int i=0;i<8;i++){localIoState.inputDebouncedKnown[i]=true;localIoState.inputDebouncedHigh[i]=raw[i];localIoState.inputStableSamples[i]=3;}
  clockUs+=100000;observeTransferInputs(true);
  assert(writeContactorPair(AtsSource::OFF));assert(bank==8);
  raw[2]=raw[linePower?4:3]=1;clockUs+=9000;observeTransferInputs(false);
 }
 bank=tca9554OutputLatch=10;failWrite=true;assert(!writeContactorPair(AtsSource::OFF)); // Lose the release write while a request was present.
 assert(bank==10&&tca9554OutputLatch==8&&!tca9554Online); // The physical latch is unknown to the driver, but withdrawn intent cannot be replayed.
 failWrite=false;badPins=true;assert(!writeContactorPair(AtsSource::OFF));
 puts(transferTimingJson().c_str());
 resetTransferTrace();assert(!transferTrace.count);
 for(int i=0;i<40;i++){clockUs+=1000;raw[2]=i%2;observeTransferInputs(false);}
 puts(transferTimingJson().c_str());
}
'''
        with tempfile.TemporaryDirectory() as folder:
            source, binary = Path(folder)/'capture.cpp', Path(folder)/'capture.exe'
            source.write_text(harness, encoding='utf-8')
            result = subprocess.run([shutil.which('g++'), '-std=c++17', str(source), '-o', str(binary)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            initial, wrapped = map(json.loads, subprocess.check_output([str(binary)], text=True).splitlines())
        events = initial['events']
        self.assertEqual(events[0]['inverter'], 0)
        self.assertIsNone(events[1]['line_power'])
        self.assertEqual(events[2]['gap_us'], 350000)
        self.assertEqual(events[2]['line_power'], 1)
        self.assertGreater(events[2]['at_us'], 2**32)
        self.assertEqual([e['target'] for e in events if e['event']=='driver_confirmed'],['line_power','off','inverter','off'])
        self.assertEqual([e['event'] for e in events[-4:]], ['requested','driver_failed']*2)
        self.assertEqual([e['output'] for e in events if e['event']=='qualified'],[None,1,1])
        self.assertEqual((len(wrapped['events']),wrapped['overwritten']),(32,8))
        stamps = [e['at_us'] for e in wrapped['events']]
        self.assertEqual(stamps,sorted(set(stamps)))

    def test_storage_inverter_policy(self):
        control, firmware = read('State_Control.ino'), read('Firmware.ino')
        state = firmware[firmware.index('struct InverterRemoteState {'):firmware.index('/* Direct charger commands')]
        policy = control[control.index('void serviceInverterRemotePolicy()'):control.index('String inverterRemoteStatusJson()')]
        hardware = firmware[firmware.index('enum class TransferDesign'):firmware.index('struct ControllerConfiguration {')]
        sequence = firmware[firmware.index('struct ContactorSequence {'):firmware.index('struct AtsState {')]  # Use the actual release type and timings.
        sequence += control[control.index('inline void ContactorSequence::enter'):control.index('void serviceInverterRemotePolicy()')]  # Run the actual transfer sequence before the remote policy.
        start = control.index('static bool inverterStartAllowedByTransfer()')
        request = control[start:control.index('inline void ContactorSequence::enter', start)]
        dc_start = control.index('void serviceCamperDcLoadsPolicy() {')
        dc_policy = control[dc_start:control.index('\n}', dc_start)+2]
        selection = control[control.index('void applyOperatingModeSelection('):control.index('bool translateAtsSourceCommand(')]
        boot = control[control.index('void initializeControlModes()'):control.index('void applyOperatingModeSelection(')]
        hold = control[control.index('static void retainInverterTargetWithoutAuto()'):control.index('void initializeControlModes()')]
        source_start=control.index('  if(target=="ats" && operation=="source" && controllerConfig.transfer.design')  # Both selectors use the production transfer handler.
        select_source = control[source_start:control.index('  const String sourceSelection =', source_start)]  # No legacy translation in the dual fixture.
        harness = r'''
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
struct String:std::string{using std::string::string;String(float v,int):std::string(std::to_string(v)){}};
using std::isfinite;
size_t strlcpy(char*d,const char*s,size_t n){size_t len=strlen(s);if(n){strncpy(d,s,n-1);d[n-1]=0;}return len;}
template<class T> void logEvent(const char*,const char*,const T&){}
uint32_t clockMs=100;uint32_t millis(){return clockMs;}
constexpr uint32_t BATTERY_STALE_MS=30000;
constexpr uint32_t CONTROLLER_STALE_MS=30000;
enum class OperatingMode {ACTIVE,STORAGE};
enum class InverterRemoteMode {UNCONFIGURED,MAINTAINED,PULSE_TOGGLE};
enum class AtsSource{AUTO,INVERTER,LINE_POWER,OFF};
''' + sequence.replace('installedTransferTiming','hostTiming') + r'''
struct{bool updateActive=false;}otaDiagnostics; // No real OTA in a simulation.
auto installedTransferTiming=hostTiming; // Change only the simulated invalid timer in negative cases.
''' + hardware + r'''
struct Config {
 TransferHardware transfer{TransferDesign::LEGACY,0,0};
 bool validTransferMap()const{return transfer.valid();}
 uint8_t inverterOutputChannel=1,fanOutputChannel=5,generatorOutputChannel=0;
 struct {uint8_t outputChannel=0;} furnace; // Optional heat request remains unassigned in this installation.
 OperatingMode operatingMode=OperatingMode::ACTIVE;int inverterManualMode=1;
 bool generatorAutomaticEnabled=false;int generatorManualMode=-1;
 int camperDcMode=1;uint8_t camperDcMasterOutputChannel=4,acChargerOutputChannel=3,renogyOutputChannel=6;
 bool camperDcMasterOutputActiveHigh=true,acChargerOutputActiveHigh=true,automationOutputsActiveHigh=true;
 float criticalLoadRestoreSocPct=10,criticalLoadShedSocPct=2;
 struct {bool automaticSocEnabled=false,selected=true;InverterRemoteMode mode=InverterRemoteMode::MAINTAINED;uint32_t feedbackTimeoutMs=5000,pulseDurationMs=100;bool configured()const{return selected && valid();} bool valid()const{return mode!=InverterRemoteMode::UNCONFIGURED;}}inverterRemote;
 struct {float cutoffPct=2,restartPct=50,reservePct=2;bool valid()const{return true;}}inverterSoc;
}controllerConfig;
using ControllerConfiguration=Config; // Bind the shared startup policy to the isolated configuration.
struct{bool returnToBFailed=false,returnToBPending=false,releaseUnverified=false; ContactorSequence pair;}atsState;
struct{bool bAcPresentKnown=true,bAcPresent=true;uint32_t bAcPresentSampleMs=100;bool vehiclePowerAvailableKnown=false,vehiclePowerAvailable=false;uint32_t vehiclePowerSampleMs=0;}localIoState;
struct{struct Value{float value=75;bool fresh(uint32_t)const{return true;}}jbdSocPct,jbdCurrentA;bool jbdFresh()const{return true;}bool dischargeAllowed()const{return true;}}batteryState;
struct BatteryBankReading{float soc,amps;static BatteryBankReading read(){return {batteryState.jbdSocPct.value,batteryState.jbdCurrentA.value};}bool canDischarge()const{return usableSoc()&&batteryState.dischargeAllowed();}bool usableSoc()const{return batteryState.jbdFresh();}bool canCharge()const{return usableSoc();}}; // Use current SOC and permission for inverter cutoff and restart.
struct{struct{float value=0;bool fresh(uint32_t)const{return false;}}directSolarPowerW;}powerBalanceState;
struct ModularDeviceRecord{}device;
struct ControlResult{bool acknowledged=false,accepted=false,readbackMatched=false;String message,settingsError;int settingsSaved=-1;}; // Distinguish accepted stop from card status.
bool saveUnifiedControlSetting(uint8_t key,int value,String&){assert(key==3);controllerConfig.transfer.keepOffOnRestart=value!=0;return true;} // Save only transfer intent in this inverter fixture.
bool relay=true,dcRelay=true,feedback=true;int rawMode=0,requests=0;
int boardOutputMode(uint8_t){return rawMode;}
bool boardOutputLogicalEnabled(uint8_t ch,bool,bool&known){known=true;return ch==4?dcRelay:false;}
bool inverterRemoteGate(const ModularDeviceRecord*&r,uint8_t&i,uint8_t&o,String&){r=&device;i=o=1;return controllerConfig.inverterRemote.selected;}
bool localDeviceOutputActiveHigh(const ModularDeviceRecord&){return true;}
bool readBoardOutput(uint8_t,bool&value){value=relay;return true;}
bool writeBoardOutput(uint8_t ch,bool value,bool){if(ch==4)dcRelay=value;else relay=value;return true;}
''' + state + r'''
InverterRemoteState inverterRemoteState;
bool inverterAcFeedbackFresh(){inverterRemoteState.feedbackOn=feedback;return true;}
''' + request.replace('requestInverterRemotePower(', 'directInverterRequest(') + r'''
bool requestInverterRemotePower(bool on,ControlResult& result,bool switching){if(!rawMode)++requests;return directInverterRequest(on,result,switching);} // Count attempts while running the real protection and output logic.
void releaseRelayRequest(uint8_t,bool){} // No temporary owner in this persisted-mode fixture.
''' + relay_runtime() + source_handler(control) + r'''
ControlResult selectSource(String value){ // Drive the source handler against the same remote state used by policy.
 String target="ats",operation="source";ControlResult result; // Use the values delivered by both dashboard selectors.
''' + select_source + r'''
 return result; // Unrecognized targets have no effect.
} // Only mock the physical pins and feedback.
''' + policy + dc_policy + hold + boot + storage_entry_policy() + selection + r'''
void reset(){controllerConfig=Config{};atsState={};relay=dcRelay=feedback=true;rawMode=requests=0;clockMs=100;localIoState={true,true,100};inverterRemoteState=InverterRemoteState{};}
int main(){
 for(bool priorOn:{false,true}) {
  reset();dcRelay=priorOn;controllerConfig.camperDcMode=2;
  serviceCamperDcLoadsPolicy();assert(dcRelay==priorOn);
  controllerConfig.operatingMode=OperatingMode::STORAGE;serviceCamperDcLoadsPolicy();assert(dcRelay==priorOn);
  controllerConfig.inverterRemote.automaticSocEnabled=false;controllerConfig.inverterManualMode=0;
  relay=priorOn;serviceInverterRemotePolicy();assert(relay==priorOn&&requests==0);
  initializeControlModes();assert(controllerConfig.operatingMode==OperatingMode::STORAGE);
  assert(controllerConfig.camperDcMode==0&&controllerConfig.inverterManualMode==0);
  assert(controllerConfig.inverterRemote.automaticSocEnabled&&controllerConfig.generatorAutomaticEnabled&&controllerConfig.generatorManualMode==0);
 }
 reset();controllerConfig.inverterRemote.selected=false;initializeControlModes();assert(!controllerConfig.inverterRemote.automaticSocEnabled);
 for(int source=0;source<3;++source){
  reset();localIoState.bAcPresent=source==1;localIoState.bAcPresentKnown=source!=2;
  applyOperatingModeSelection(OperatingMode::STORAGE);
  assert(!controllerConfig.inverterManualMode&&controllerConfig.inverterRemote.automaticSocEnabled);
  assert(controllerConfig.camperDcMode==0);serviceCamperDcLoadsPolicy();assert(!dcRelay);
  serviceInverterRemotePolicy();assert(!relay&&requests==1);
  atsState.returnToBFailed=true;for(int i=0;i<100;++i)serviceInverterRemotePolicy();assert(!relay&&requests==1);
 }
 reset();clockMs=2000;applyOperatingModeSelection(OperatingMode::STORAGE);serviceInverterRemotePolicy();assert(!relay); // Stale B cannot hold inverter on.
 reset();applyOperatingModeSelection(OperatingMode::STORAGE);rawMode=1;serviceInverterRemotePolicy();serviceCamperDcLoadsPolicy();assert(relay&&dcRelay&&requests==0); // Raw controls preserved.
 rawMode=0;serviceInverterRemotePolicy();serviceCamperDcLoadsPolicy();assert(!relay&&!dcRelay);
 reset();localIoState.bAcPresent=false;applyOperatingModeSelection(OperatingMode::STORAGE);serviceInverterRemotePolicy();assert(!relay);
 applyOperatingModeSelection(OperatingMode::ACTIVE);serviceInverterRemotePolicy();serviceCamperDcLoadsPolicy();assert(relay&&dcRelay); // Auto, not the old manual overrides.
 localIoState.bAcPresent=true;serviceInverterRemotePolicy();assert(!relay);
 controllerConfig.inverterRemote.automaticSocEnabled=false;controllerConfig.inverterManualMode=1;serviceInverterRemotePolicy();assert(relay); // Later explicit manual control works.
 applyOperatingModeSelection(OperatingMode::STORAGE);serviceInverterRemotePolicy();assert(!relay);
 controllerConfig.inverterRemote.automaticSocEnabled=false;controllerConfig.inverterManualMode=1;serviceInverterRemotePolicy();assert(relay); // Not a permanent manual-control ban.
 controllerConfig.camperDcMode=1;serviceCamperDcLoadsPolicy();assert(dcRelay);applyOperatingModeSelection(OperatingMode::STORAGE);serviceCamperDcLoadsPolicy();assert(!dcRelay);
 reset();controllerConfig.inverterRemote.selected=false;applyOperatingModeSelection(OperatingMode::STORAGE);assert(!controllerConfig.inverterRemote.automaticSocEnabled);serviceInverterRemotePolicy();assert(requests==0);
 reset();controllerConfig.inverterRemote.automaticSocEnabled=true;inverterRemoteState.targetKnown=true;inverterRemoteState.targetOn=true;
 retainInverterTargetWithoutAuto();assert(relay&&requests==0&&controllerConfig.inverterManualMode==1);
 controllerConfig.inverterRemote.automaticSocEnabled=false;serviceInverterRemotePolicy();assert(relay&&requests==0);
 batteryState.jbdSocPct.value=2;serviceInverterRemotePolicy();assert(!relay&&requests==1); // Auto-off retains normal battery protection.
 batteryState.jbdSocPct.value=75;
 reset();
 using Step=ContactorSequence::Step;
 controllerConfig.transfer={TransferDesign::DUAL,2,3};
 controllerConfig.acChargerOutputChannel=8;
 for(uint8_t ch=1;ch<=8;++ch)assert(controllerConfig.transfer.owns(ch)==(ch==2||ch==3)); // The Auto pair owns only its configured contactors.
 for(auto mode:{InverterRemoteMode::MAINTAINED,InverterRemoteMode::PULSE_TOGGLE}){
  controllerConfig.inverterRemote.mode=mode;
  relay=feedback=false;
  for(int cause:{0,1,2,4,5,6}){ // Include startup before the first confirmed release.
   installedTransferTiming=hostTiming;if(!cause)installedTransferTiming.releaseLimit=0; // Invalid deadlines must block remote startup.
   atsState.pair.step=cause==1?Step::LOCKED:cause==2?Step::FAULT:cause==6?Step::OPENING:Step::OPEN; // A boot-time release check is distinct from handback.
   otaDiagnostics.updateActive=true; // Electrical and feedback faults still take priority throughout a download.
   atsState.releaseUnverified=cause==4;
   controllerConfig.transfer.linePower=cause==5?2:3;
   inverterRemoteState={};ControlResult blocked;
   assert(!directInverterRequest(true,blocked,false)&&!blocked.accepted&&!relay);
   assert(!inverterRemoteState.targetKnown&&!inverterRemoteState.pulseActive);
   serviceInverterRemotePolicy();assert(!relay);
  }
 }
 controllerConfig.transfer.linePower=3;atsState.pair.step=Step::OPEN; // Restore the installation with confirmed initial release.
 controllerConfig.inverterRemote.mode=InverterRemoteMode::MAINTAINED;
 assert(otaDiagnostics.updateActive); // Upload traffic alone must leave a healthy remote available.
  ControlResult ok;assert(directInverterRequest(true,ok,false)&&relay);
 atsState.pair.request=AtsSource::LINE_POWER;
 controllerConfig.inverterManualMode=1;
 serviceInverterRemotePolicy();assert(relay&&atsState.pair.request==AtsSource::LINE_POWER&&atsState.pair.command==AtsSource::OFF);
 controllerConfig.inverterManualMode=-1;
 atsState.pair.request=atsState.pair.command=AtsSource::INVERTER;
 feedback=true;serviceInverterRemotePolicy();assert(!relay);
 int stopped=requests;serviceInverterRemotePolicy();assert(!relay&&requests==stopped);
 atsState.pair.command=AtsSource::OFF;feedback=false;localIoState.bAcPresent=false; // Start with neither AC source available.
 assert(selectSource("source-a").accepted&&atsState.pair.inverterRunRequested&&!relay); // Selection requests startup through policy, never by writing the output directly.
 serviceInverterRemotePolicy();assert(relay&&requests==stopped+1&&controllerConfig.inverterManualMode==-1); // Start once, preserving saved Off.
 serviceInverterRemotePolicy();assert(requests==stopped+1); // No repeat startup request on the next loop.
 assert(inverterRemoteState.feedbackWaitActive);clockMs+=5000; // The real maintained remote started its own confirmation timer.
 serviceInverterRemotePolicy();assert(inverterRemoteState.feedbackFailureNotified&&requests==stopped+1); // No extra command after timeout.
 feedback=true;serviceInverterRemotePolicy();assert(!inverterRemoteState.feedbackFailureNotified);
 atsState.pair.inverterRunRequested=false;serviceInverterRemotePolicy();assert(!relay); // A subsequent independent Off supersedes selection.
 atsState.pair.inverterRunRequested=true;batteryState.jbdSocPct.value=1;serviceInverterRemotePolicy();assert(!relay); // Low battery still takes priority.
 batteryState.jbdSocPct.value=80;atsState.pair.request=AtsSource::OFF;serviceInverterRemotePolicy();assert(!relay&&!atsState.pair.inverterRunRequested); // No restart after cancellation.
 atsState.pair.request=AtsSource::INVERTER;atsState.pair.inverterRunRequested=true;applyOperatingModeSelection(OperatingMode::STORAGE);
 assert(!atsState.pair.inverterRunRequested&&atsState.pair.request==AtsSource::AUTO); // Storage abandons an unfinished startup.
 controllerConfig.operatingMode=OperatingMode::ACTIVE;atsState.pair.request=AtsSource::INVERTER;localIoState.bAcPresentSampleMs=clockMs;
 controllerConfig.inverterRemote.automaticSocEnabled=true;
 serviceInverterRemotePolicy();assert(relay);
 localIoState.bAcPresentKnown=false;
 atsState.pair.step=Step::LOCKED;
 serviceInverterRemotePolicy();assert(!relay);
 ControlResult off;assert(directInverterRequest(false,off,false)&&!relay);
 { // Simulate one full maintained-remote startup and handback with actual release logic.
   reset();controllerConfig.transfer={TransferDesign::DUAL,2,3};controllerConfig.acChargerOutputChannel=8; // Model the installed assignments.
   controllerConfig.inverterRemote.automaticSocEnabled=true;controllerConfig.inverterManualMode=0; // Maintained with automatic start.
   assert(controllerConfig.inverterRemote.mode==InverterRemoteMode::MAINTAINED); // A pulse remote is a different case.
   auto &pair=atsState.pair;relay=feedback=false; // Start with no command and no AC.
   auto pass=[&](bool linePower,bool ac,bool a,bool b,bool output){ // Independently supply position and power readings.
     clockMs+=100;localIoState.bAcPresent=linePower;localIoState.bAcPresentSampleMs=clockMs;feedback=ac; // Fresh simulated samples.
     pair.advance(clockMs,{true,ac,linePower,a,b,output,true,false,0,true,true},hostTiming); // One production transfer decision.
     serviceInverterRemotePolicy();assert(!inverterRemoteState.pulseActive&&pair.step!=Step::FAULT); // The maintained remote never pulses.
   }; // End one policy pass.
   pass(false,false,true,false,true);assert(!relay&&pair.command==AtsSource::OFF); // A retained position on entry must not initiate startup.
   pass(false,false,false,false,false);assert(relay&&pair.command==AtsSource::OFF); // Start only after the release sample.
   for(int n=0;n<50;++n){pass(false,true,false,false,false);assert(relay&&pair.command==AtsSource::OFF);} // No pickup during inverter qualification.
   for(int n=0;n<15&&pair.command==AtsSource::OFF;++n)pass(false,true,false,false,false); // Finish qualification and the open interval.
   assert(pair.command==AtsSource::INVERTER&&relay);pass(false,true,true,false,true); // Position and output must follow the request.
   assert(pair.confirmed==AtsSource::INVERTER); // Prove simulated delivery.
   for(int n=0;n<15&&pair.command==AtsSource::INVERTER;++n){pass(true,true,true,false,true);assert(relay);} // Qualify returning Line Power.
   assert(pair.command==AtsSource::OFF); // Open before issuing the other command.
   for(int n=0;n<15&&pair.command==AtsSource::OFF;++n){pass(true,true,false,false,false);assert(relay);} // Maintain the remote through the gap.
   assert(pair.command==AtsSource::LINE_POWER);pass(true,true,false,true,true); // Confirm incoming position and output.
   assert(pair.confirmed==AtsSource::LINE_POWER&&!relay); // Drop transfer-owned demand only after delivery.
 } // End combined remote and transfer simulation.
 for(bool automatic:{false,true}){ // Exercise the actual remote output policy with independent contactor state.
   reset();controllerConfig.transfer={TransferDesign::DUAL,2,3};controllerConfig.acChargerOutputChannel=8; // Use the isolated pin fixture.
   controllerConfig.inverterManualMode=-1;controllerConfig.inverterRemote.automaticSocEnabled=automatic; // Preserve an independently saved Off.
   auto &pair=atsState.pair;pair.step=Step::OPEN;relay=false;feedback=true; // Both external AC indicators are already present at boot.
   serviceInverterRemotePolicy();assert(!relay&&!inverterRemoteState.targetOn); // Neither an external inverter nor Line Power detection should issue a start.
   feedback=false;assert(selectSource("source-a").accepted);serviceInverterRemotePolicy();assert(relay); // A deliberate request owns the start.
   feedback=true;pair.command=pair.confirmed=AtsSource::INVERTER;pair.step=Step::SUPPLY;serviceInverterRemotePolicy(); // The inverter is now delivering AC.
   assert(selectSource("source-b").accepted);pair.pending=AtsSource::LINE_POWER;pair.step=Step::QUALIFY;serviceInverterRemotePolicy();assert(relay); // Keep the inverter during qualification.
   pair.command=pair.confirmed=AtsSource::OFF; // Simulate the transfer controller releasing its outgoing contactor.
   for(auto step:{Step::OPENING,Step::DEAD,Step::PICKUP}){ // Command release is not proof of incoming power.
     pair.step=step;if(step==Step::PICKUP)pair.command=AtsSource::LINE_POWER; // The incoming command alone cannot certify delivery.
     serviceInverterRemotePolicy();assert(relay&&inverterRemoteState.targetOn); // No early shutdown in either control mode.
   } // Complete the transfer with an independent position and output confirmation.
   pair.pending=AtsSource::OFF;pair.confirmed=AtsSource::LINE_POWER;pair.step=Step::SUPPLY;serviceInverterRemotePolicy(); // Return to the configured policy.
   assert(!relay&&!pair.inverterRunRequested&&controllerConfig.inverterManualMode==-1); // Do not persist the temporary demand.
   feedback=false;assert(selectSource("source-a").accepted);serviceInverterRemotePolicy();assert(relay); // Begin another cold start before cancellation.
   localIoState.bAcPresentKnown=false;assert(selectSource("off").accepted);serviceInverterRemotePolicy();assert(!relay); // Stale Line Power cannot stall Off.
 } // Keep the remaining timing and legacy tests isolated.
 reset();installedTransferTiming={}; // No intervals were supplied by this invalid fixture.
 controllerConfig.inverterRemote.automaticSocEnabled=true;
 localIoState.bAcPresentKnown=false;assert(strstr(inverterStatusReason(),"Line Power sensor"));
 localIoState.bAcPresentKnown=true;assert(!strstr(inverterStatusReason(),"Line Power sensor"));
 controllerConfig.transfer={TransferDesign::DUAL,2,3};
 assert(strstr(inverterStatusReason(),"timing")); // Describe the missing timing, not a general commissioning label.
 localIoState.bAcPresent=false;assert(strstr(inverterStatusReason(),"timing")); // A change of supply does not repair invalid timing.
 atsState.releaseUnverified=true;assert(strstr(inverterStatusReason(),"feedback"));
 reset();
 assert(!controllerConfig.transfer.owns(1));relay=false;ControlResult legacy;
 assert(directInverterRequest(true,legacy,false)&&relay);
}
'''
        with tempfile.TemporaryDirectory() as folder:
            source, binary = Path(folder)/'storage.cpp', Path(folder)/'storage.exe'
            source.write_text(harness, encoding='utf-8')
            compiled = subprocess.run([shutil.which('g++'), '-std=c++17', str(source), '-o', str(binary)], capture_output=True, text=True)
            self.assertEqual(compiled.returncode, 0, compiled.stderr)
            result = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_storage_mode_selection_persists_override_reset(self):
        board = read('Board_Network.ino')
        body = board[board.index('bool persistOperatingMode('):board.index('bool persistGeneratorAutomatic(')]
        harness = r'''
#include <cassert>
#include <cstdint>
#include <map>
#include <string>
using String=std::string;using esp_err_t=int;using nvs_handle_t=int;
constexpr int ESP_OK=0,NVS_READWRITE=1;constexpr char SETTINGS_NAMESPACE[]="solstice";
enum class OperatingMode:uint8_t{ACTIVE,STORAGE};
struct{OperatingMode operatingMode=OperatingMode::ACTIVE;struct{bool selected=true;bool configured()const{return selected && valid();} bool valid()const{return true;}}inverterRemote;}controllerConfig;
bool cardActive=false,cardWritable=true;int cardWrites=0,cardMode=-1;
bool settingsHasUnifiedGeneration(){return cardActive;}
bool saveUnifiedControlSetting(int key,int value,String&){assert(key==0);++cardWrites;cardMode=value;return cardWritable;}
std::map<std::string,int> values;int step=0,failStep=0,closed=0;
bool fail(){return ++step==failStep;}
const char*esp_err_to_name(int){return "NVS error";}
int nvs_open(const char*,int,int*h){*h=1;return fail()?1:0;}
int nvs_set_u8(int,const char*k,uint8_t v){if(fail())return 1;values[k]=v;return 0;}
int nvs_set_i8(int h,const char*k,int8_t v){return nvs_set_u8(h,k,v);}
int nvs_commit(int){return fail()?1:0;}
int nvs_get_u8(int,const char*k,uint8_t*v){if(fail())return 1;*v=values[k];return 0;}
int nvs_get_i8(int h,const char*k,int8_t*v){uint8_t value=0;int result=nvs_get_u8(h,k,&value);*v=value;return result;}
void nvs_close(int){++closed;}
''' + storage_entry_policy() + body + r'''
int main(){String error;
 for(failStep=0;failStep<=10;++failStep){step=closed=0;values={{"inv_manual",1},{"inv_auto_soc",0},{"camper_dc_mode",1}};bool ok=persistOperatingMode(OperatingMode::STORAGE,error);assert(ok==(failStep==0));assert(closed==(failStep==1?0:1));if(ok){assert(values["mode"]==1&&values["inv_manual"]==0&&values["inv_auto_soc"]==1&&values["camper_dc_mode"]==0);}}
 failStep=step=0;values={{"inv_manual",-1},{"inv_auto_soc",0},{"camper_dc_mode",-1}};assert(persistOperatingMode(OperatingMode::ACTIVE,error));assert(values["inv_manual"]==-1&&values["inv_auto_soc"]==0&&values["camper_dc_mode"]==-1);
 controllerConfig.inverterRemote.selected=false;step=0;assert(persistOperatingMode(OperatingMode::STORAGE,error));assert(values["inv_auto_soc"]==0);
 cardActive=true;step=0;assert(persistOperatingMode(OperatingMode::STORAGE,error)&&cardMode==1&&cardWrites==1&&step==0);
 cardWritable=false;assert(!persistOperatingMode(OperatingMode::ACTIVE,error)&&cardMode==0&&cardWrites==2&&step==0);
}
'''
        with tempfile.TemporaryDirectory() as folder:
            source, binary = Path(folder)/'mode.cpp', Path(folder)/'mode.exe'
            source.write_text(harness, encoding='utf-8')
            compiled = subprocess.run([shutil.which('g++'), '-std=c++17', str(source), '-o', str(binary)], capture_output=True, text=True)
            self.assertEqual(compiled.returncode, 0, compiled.stderr)
            result = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
        control = read('State_Control.ino')
        block = control[control.index('if (target == "system" && operation == "mode")'):control.index('if (target == "generator")', control.index('if (target == "system" && operation == "mode")'))]
        self.assertLess(block.index('persistOperatingMode('), block.index('applyOperatingModeSelection('))
        self.assertIn('applyOperatingModeSelection(OperatingMode::STORAGE)', read('Web_Server.ino'))

    def test_storage_entry_and_repeat_across_card_routes(self):
        web=read('Web_Server.ino')
        state=read('State_Control.ino')
        quick=web[web.index('bool saveUnifiedControlSetting(uint8_t setting, int value, String &error) {'):]
        settings=web[web.index('const bool enteringStorage = StorageEntry::starts(::controllerConfig.operatingMode'):]
        def statement(source,start):
            return next(line.split(' //')[0].strip() for line in source.splitlines() if line.strip().startswith(start))
        transactions=read('SettingsTransactions.h')
        apply_storage=statement(transactions,'if (enteringStorage) applyOperatingModeSelection').split(';')[0]+';'
        self.assertIn('edit->applyLiveLocked(error)',quick)
        selection=state[state.index('void applyOperatingModeSelection(OperatingMode mode) {'):state.index('bool translateAtsSourceCommand(')]
        normal=settings[settings.index('if (enteringStorage)\n'):settings.index('if (!saveConfiguration())')]
        harness=r'''
#include <cassert>
#include <map>
#include <string>
enum class OperatingMode { ACTIVE, STORAGE };
enum class AtsSource { AUTO, INVERTER }; // Simulate the manual source that Storage must release.
struct ControllerConfiguration {
 struct {bool dual()const{return true;}} transfer; // Exercise the installed dual-contactor policy.
 OperatingMode operatingMode=OperatingMode::ACTIVE;
 int camperDcMode=1,inverterManualMode=-1;
 struct {bool automaticSocEnabled=false,selected=true;bool configured()const{return selected && valid();} bool valid()const{return true;}} inverterRemote;
} controllerConfig;
struct {bool targetKnown=true,feedbackFailureNotified=true;} inverterRemoteState;
struct {bool returnToBPending=true,returnToBFailed=true;struct {bool inverterRunRequested=true;AtsSource request=AtsSource::INVERTER;} pair;} atsState; // Simulate a maintained inverter request.
struct Field { int value=0;Field& operator[](const char*){return *this;}void operator=(int v){value=v;}void operator=(const char*){} };
'''+storage_entry_policy()+selection+r'''
void quickSave(int value){
 int setting=0;std::map<std::string,Field> controller;
 controller["Camper DC manual mode"]=controllerConfig.camperDcMode;
 controller["Inverter manual mode"]=controllerConfig.inverterManualMode;
 controller["Inverter remote interface"]=controllerConfig.inverterRemote.automaticSocEnabled;
'''+statement(quick,'const bool enteringStorage')+'\n'+statement(quick,'const bool storageInverterAuto')+'\n'+statement(quick,'if (setting == 0) { controller["Operating mode"]')+r'''
 controllerConfig.camperDcMode=controller["Camper DC manual mode"].value;
 controllerConfig.inverterManualMode=controller["Inverter manual mode"].value;
 controllerConfig.inverterRemote.automaticSocEnabled=controller["Inverter remote interface"].value;
 controllerConfig.operatingMode=static_cast<OperatingMode>(value);
}
void save(int route){
 if(route==0){quickSave(static_cast<int>(OperatingMode::STORAGE));return;}
 ControllerConfiguration candidateConfiguration=::controllerConfig;
 auto &controllerConfig=candidateConfiguration;
 controllerConfig.operatingMode=OperatingMode::STORAGE;
'''+statement(settings,'const bool enteringStorage')+r'''
 if(route==1){
'''+statement(settings,'if (enteringStorage) StorageEntry::release(candidateConfiguration)')+r'''
  ::controllerConfig=candidateConfiguration;
 }else{
  ::controllerConfig=candidateConfiguration;
'''+normal+r'''
 }
}
int main(){
 for(int route=0;route<3;route++)for(bool confirmed:{false,true}){
  controllerConfig=ControllerConfiguration{};controllerConfig.inverterRemote.selected=confirmed;
  atsState.pair={}; // Start each entry or repeat with an explicit inverter request.
  bool enteringStorage=StorageEntry::starts(controllerConfig.operatingMode,OperatingMode::STORAGE); // Observe the pre-save state independently.
  save(route);
  if(route!=2){ // The unified card applies its candidate through SettingsTransactions after the save.
'''+apply_storage+r'''
  }
  assert(atsState.pair.inverterRunRequested==!enteringStorage); // Release only when entering Storage, preserving subsequent manual choices.
  assert(atsState.pair.request==(enteringStorage?AtsSource::AUTO:AtsSource::INVERTER)); // Re-saving must not change a later transfer selection.
  assert(controllerConfig.operatingMode==OperatingMode::STORAGE);
  assert(!controllerConfig.camperDcMode&&!controllerConfig.inverterManualMode);
  assert(controllerConfig.inverterRemote.automaticSocEnabled==confirmed&&StorageEntry::matches(controllerConfig)); // The card verifier accepts the effective choice.
  controllerConfig.camperDcMode=-1;controllerConfig.inverterManualMode=1;controllerConfig.inverterRemote.automaticSocEnabled=false;
  atsState.pair={}; // Start each entry or repeat with an explicit inverter request.
  enteringStorage=StorageEntry::starts(controllerConfig.operatingMode,OperatingMode::STORAGE); // Observe the pre-save state independently.
  save(route);
  if(route!=2){ // The unified card applies its candidate through SettingsTransactions after the save.
'''+apply_storage+r'''
  }
  assert(atsState.pair.inverterRunRequested==!enteringStorage); // Release only when entering Storage, preserving subsequent manual choices.
  assert(atsState.pair.request==(enteringStorage?AtsSource::AUTO:AtsSource::INVERTER)); // Re-saving must not change a later transfer selection.
  assert(controllerConfig.camperDcMode==-1&&controllerConfig.inverterManualMode==1&&!StorageEntry::matches(controllerConfig)); // Later manual choices are valid only after entry.
  assert(!controllerConfig.inverterRemote.automaticSocEnabled);
 }
}
'''
        with tempfile.TemporaryDirectory() as temp:
            source=Path(temp)/'storage.cpp'
            exe=source.with_suffix('.exe')
            source.write_text(harness,encoding='utf8')
            subprocess.run([shutil.which('g++'),'-std=c++17',str(source),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=8)

    def test_device_display_order_persistence(self):
        board = read('Board_Network.ino')
        helper = board[board.index('bool setDeviceDisplayOrder('):board.index('bool updateModularDevice(')]
        harness = r'''
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>
#include <map>
struct String:std::string{using std::string::string;String(std::string s):std::string(s){};String operator+(size_t n)const{return String(std::string(*this)+std::to_string(n));}};
struct ModularDeviceRecord{bool used=true;String id;uint16_t displayOrder=UINT16_MAX;};
std::vector<ModularDeviceRecord> modularDevices={{true,"first"},{true,"second"}};
bool cardActive=false, cardWritable=true;int invalidations=0, cardWrites=0;
bool settingsHasUnifiedGeneration(){return cardActive;}
void invalidateMorningstarRegistryEpoch(){++invalidations;}
bool saveConfiguration(){++cardWrites;return cardWritable;}
constexpr const char* SETTINGS_NAMESPACE="solstice";
struct Preferences {static inline bool fail=false,open=false;static inline std::map<std::string,uint16_t> values;
bool begin(const char*,bool){open=true;return true;}
void end(){open=false;}
size_t putUShort(const char*k,uint16_t v){if(fail||!open)return 0;values[k]=v;return 2;}
bool isKey(const char*k){return values.count(k);}
uint16_t getUShort(const char*k,uint16_t d){return isKey(k)?values[k]:d;}} preferences;
''' + helper + r'''
int main(){String error;
assert(setDeviceDisplayOrder("second","4",error));assert(modularDevices[1].displayOrder==4&&preferences.values["order_1"]==4);
assert(!preferences.open);
assert(modularDevices[0].displayOrder==UINT16_MAX&&modularDevices[0].id=="first");
for(const char*v:{"","-1","65536","1.5","abc"})assert(!setDeviceDisplayOrder("second",v,error));
assert(!setDeviceDisplayOrder("missing","1",error));preferences.fail=true;
assert(!setDeviceDisplayOrder("second","9",error)&&modularDevices[1].displayOrder==4);
assert(!preferences.open);
cardActive=true;assert(setDeviceDisplayOrder("second","12",error));assert(modularDevices[1].displayOrder==12&&cardWrites==1);
cardWritable=false;assert(!setDeviceDisplayOrder("second","13",error));assert(modularDevices[1].displayOrder==12&&cardWrites==2);
assert(preferences.values["order_1"]==4&&invalidations==3); // The card owns changes after migration and a failed save restores the last accepted order.
}
'''
        with tempfile.TemporaryDirectory() as folder:
            source=Path(folder)/'order.cpp'; binary=Path(folder)/'order.exe'
            source.write_text(harness, encoding='utf-8')
            compiled=subprocess.run([shutil.which('g++'),'-std=c++17',str(source),'-o',str(binary)],capture_output=True,text=True)
            self.assertEqual(compiled.returncode,0,compiled.stderr)
            subprocess.run([str(binary)],check=True,capture_output=True,text=True)
        self.assertIn('record.displayOrder = preferences.getUShort',board)
        self.assertIn('"ats_a_priority"',board)

    def test_ats_source_commands_use_protected_inverter_path(self):
        control = read('State_Control.ino')
        start = control.index('bool translateAtsSourceCommand(')
        # Stop at the command entry point's preceding helper boundary. saveChargerChoice was inserted between these functions.
        helper = control[start:control.index('static bool saveChargerChoice', start)]
        start = control.index('  if (target == "inverter" && (operation == "power"')
        request = control[start:control.index('  if (target == "inverter" && operation == "automatic")', start)]
        harness = r'''
#include <cassert>
#include <cstdint>
#include <string>
using String=std::string;
uint32_t clockMs=100;
uint32_t millis(){return clockMs;}
struct {bool bAcPresentKnown=true,bAcPresent=true;uint32_t bAcPresentSampleMs=100;}localIoState;
String configurationSaveFailure; struct ControlResult{bool accepted=false;String message,settingsError;int settingsSaved=-1;};
struct{struct{bool automaticSocEnabled=true;}inverterRemote;int inverterManualMode=0;struct{bool paired=false;bool dual()const{return paired;}}transfer;}controllerConfig;
struct{bool attemptUsed=false,assistAttempted=false,returnToBFailed=false,fault=false;struct{bool inverterRunRequested=false;}pair;}atsState;
bool commandAllowed=true,saveOk=true;
bool saveConfiguration(){return saveOk;}
void requestInverterRemotePower(bool,ControlResult&r,bool){r.accepted=commandAllowed;r.message=commandAllowed?"Detailed inverter feedback":"Battery protection active";}
void logEvent(const char*,const char*,const String&){}
''' + helper + r'''
ControlResult select(String target,String operation,String value){
 ControlResult result;const String sourceSelection=target=="ats"&&operation=="source"?value:String();
 if(!translateAtsSourceCommand(target,operation,value,result.message))return result;
''' + request + r'''
 return result;
}
bool check(const char* input,const char* expectedOperation,const char* expectedValue){
 String target="ats",operation="source",value=input,error;
 bool accepted=translateAtsSourceCommand(target,operation,value,error);
 if(expectedOperation){assert(accepted);assert(target=="inverter");assert(operation==expectedOperation);assert(value==expectedValue);}
 else {assert(!accepted);assert(target=="ats");assert(!error.empty());}
 return accepted;
}
int main(){
 assert(select("ats","source","source-a").message=="Switching to Source A");
 assert(select("ats","source","source-b").message=="Switching to Source B");
 assert(select("inverter","power","on").message=="Detailed inverter feedback");
 controllerConfig.transfer.paired=true;atsState.fault=true;
 atsState.pair.inverterRunRequested=true;commandAllowed=false; // A rejected direct command must not mutate transfer state.
 assert(!select("inverter","power","off").accepted&&atsState.pair.inverterRunRequested);
 commandAllowed=true; // Accept the independent Off on the next attempt.
 assert(select("inverter","power","off").accepted&&controllerConfig.inverterManualMode==-1&&atsState.fault);
 assert(!atsState.pair.inverterRunRequested); // A later accepted Off cancels the transfer's pending run demand.
 controllerConfig.transfer.paired=false;
 saveOk=false;assert(select("ats","source","source-a").message=="Switching to Source A; applied in memory; settings save failed");saveOk=true;
 commandAllowed=false;assert(select("ats","source","source-a").message=="Battery protection active");commandAllowed=true;
 localIoState.bAcPresent=false;auto rejected=select("ats","source","source-b");assert(!rejected.accepted&&rejected.message.find("Switching")==String::npos);localIoState.bAcPresent=true;
 check("source-a","power","on");check("source-b","power","off");check("auto","automatic","true");
 check("invalid",nullptr,nullptr);
 localIoState.bAcPresent=false;check("source-b",nullptr,nullptr);check("source-a","power","on");
 localIoState.bAcPresent=true;localIoState.bAcPresentKnown=false;check("source-b",nullptr,nullptr);
 localIoState.bAcPresentKnown=true;clockMs=2000;check("source-b",nullptr,nullptr);check("auto","automatic","true");
}
'''
        with tempfile.TemporaryDirectory() as folder:
            source=Path(folder)/'ats_commands.cpp'; binary=Path(folder)/'ats_commands.exe'
            source.write_text(harness, encoding='utf-8')
            compiled=subprocess.run([shutil.which('g++'),'-std=c++17',str(source),'-o',str(binary)],capture_output=True,text=True)
            self.assertEqual(compiled.returncode, 0, compiled.stderr[-2500:])  # Surface the actual compiler error if a fixture stops matching the control path.
            subprocess.run([str(binary)],check=True,capture_output=True,text=True)

    def test_compact_records_roundtrip_and_bounds(self):
        board = read('Board_Network.ino')
        record = board[board.index('struct ModularDevicePersistedRecord {'):board.index('static uint32_t nextWifiRetryMs')]
        harness = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
static constexpr uint8_t MODULAR_RECORD_SCHEMA=2;
''' + record + r'''
int main(){
 ModularDevicePersistedRecord original{},decoded{};
 original.used=1;original.enabled=1;original.family=4;original.transport=3;
 strcpy(original.id,"ac_charger");strcpy(original.name,"VEVOR AC Charger");
 strcpy(original.type,"AC Charger");strcpy(original.role,"AC battery charging");
 strcpy(original.address,"board");strcpy(original.serial,"0,3,1,1");
 uint8_t bytes[sizeof(original)]{};
 size_t n=encodeModularRecord(original,bytes,sizeof(bytes));
 assert(n>0 && n<sizeof(original) && bytes[0]==3);
 assert(decodeModularRecord(bytes,n,decoded));assert(!memcmp(&original,&decoded,sizeof(original)));
 for(size_t cut=0;cut<n;++cut)assert(!decodeModularRecord(bytes,cut,decoded));
 assert(!encodeModularRecord(original,bytes,5));
 n=encodeModularRecord(original,bytes,sizeof(bytes));bytes[5]=255;assert(!decodeModularRecord(bytes,n,decoded));
 n=encodeModularRecord(original,bytes,sizeof(bytes));bytes[6]=0;assert(!decodeModularRecord(bytes,n,decoded));
 assert(decodeModularRecord(reinterpret_cast<uint8_t*>(&original),FIXED_DEVICE_BYTES,decoded));
 assert(!memcmp(&original,&decoded,sizeof(original)));
 char *fields[]={original.id,original.name,original.type,original.role,original.address,original.keyHex,original.serial};
 const size_t sizes[]={sizeof(original.id),sizeof(original.name),sizeof(original.type),sizeof(original.role),sizeof(original.address),sizeof(original.keyHex),sizeof(original.serial)};
 for(int i=0;i<7;++i){memset(fields[i],'x',sizes[i]-1);fields[i][sizes[i]-1]=0;}
 n=encodeModularRecord(original,bytes,sizeof(bytes));assert(n==FIXED_DEVICE_BYTES && n==246);
 assert(decodeModularRecord(bytes,n,decoded));assert(!memcmp(&original,&decoded,sizeof(original)));
 original.id[sizeof(original.id)-1]='x';assert(!encodeModularRecord(original,bytes,sizeof(bytes)));
 original=ModularDevicePersistedRecord{};strcpy(original.type,"SmartShunt");original.used=1;
 const float rating=500.0f;memcpy(original.meter,&rating,sizeof(rating));original.meter[sizeof(float)]=1;
 n=encodeModularRecord(original,bytes,sizeof(bytes));assert(n>0 && bytes[0]==4);
 assert(decodeModularRecord(bytes,n,decoded) && !memcmp(&original,&decoded,sizeof(original)));
 assert(!encodeModularRecord(original,bytes,n-1));
 for(size_t cut=0;cut<n;++cut)assert(!decodeModularRecord(bytes,cut,decoded));
 bytes[n-1]=2;assert(!decodeModularRecord(bytes,n,decoded));bytes[n-1]=1;
 bytes[0]=3;assert(!decodeModularRecord(bytes,n,decoded));
 assert(decodeModularRecord(bytes,n-sizeof(original.meter),decoded));
 for(auto b:decoded.meter)assert(!b);
 strcpy(original.type,"AC Charger");assert(!encodeModularRecord(original,bytes,sizeof(bytes)));
}
'''
        compiler = shutil.which('g++')
        self.assertIsNotNone(compiler)
        with tempfile.TemporaryDirectory(prefix='solstice-compact-') as directory:
            source=Path(directory)/'records.cpp'; binary=Path(directory)/'records.exe'
            source.write_text(harness,encoding='utf-8')
            result=subprocess.run([compiler,'-std=c++17',str(source),'-o',str(binary)],capture_output=True,text=True)
            self.assertEqual(result.returncode,0,result.stderr)
            subprocess.run([str(binary)],check=True,capture_output=True)
        save=board[board.index('bool saveConfiguration()'):]
        self.assertLess(save.index('backupConfigurationBeforeCompactMigration'),save.index('preferences.putUInt'))
        logging=read('Flash_Logging.ino')
        backup=logging[logging.index('bool backupConfigurationBeforeCompactMigration'):logging.index('// History indexes')]
        self.assertIn('verify(temporary,true)',backup)
        self.assertIn('verify(path,false)',backup)
        self.assertNotIn('nvs_erase',backup)

    def test_backup_failure_paths(self):
        logging = read('Flash_Logging.ino')
        implementation = logging[logging.index('static uint32_t configurationBackupHash'):logging.index('// History indexes')]
        harness = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>
using String=std::string;using std::min;
constexpr int ESP_OK=0,ESP_PARTITION_TYPE_DATA=1,ESP_PARTITION_SUBTYPE_DATA_NVS=2;
constexpr int FILE_READ=0,FILE_WRITE=1;
bool sdCardOnline=true,busy=false,locked=false,missingPartition=false;
bool failOpen=false,failWrite=false,failRead=false,failSeek=false,failRename=false,failFlash=false,mutateFlash=false,failMkdir=false;
bool cardMaintenanceBlocksWrites(){return busy;}
struct HistoryStorageGuard{bool acquired(){return !locked;}};
struct esp_partition_t {uint32_t address=0x9000,size=20480;} partition;
std::vector<uint8_t> flash(partition.size,0xA5);
const esp_partition_t* esp_partition_find_first(int,int,const char*){return missingPartition?nullptr:&partition;}
int esp_partition_read(const esp_partition_t*,size_t offset,uint8_t*data,size_t count){
 if(failFlash)return -1;memcpy(data,flash.data()+offset,count);return ESP_OK;
}
std::map<std::string,std::vector<uint8_t>> files;
struct File {
 std::vector<uint8_t>*data=nullptr;size_t pos=0;
 explicit operator bool()const{return data!=nullptr;}
 size_t size(){return data?data->size():0;}
 size_t read(uint8_t*to,size_t count){if(!data||failRead)return 0;count=min(count,data->size()-pos);memcpy(to,data->data()+pos,count);pos+=count;return count;}
 size_t write(const uint8_t*from,size_t count){if(!data||failWrite)return 0;if(pos+count>data->size())data->resize(pos+count);memcpy(data->data()+pos,from,count);pos+=count;return count;}
 bool seek(size_t target){if(failSeek)return false;pos=target;return true;}
 void flush(){if(mutateFlash)flash[100]^=1;}
 void close(){data=nullptr;}
};
struct {
 bool exists(const char*p){return files.count(p)!=0;}
 bool mkdir(const char*p){if(failMkdir)return false;files[p]={};return true;}
 File open(const char*p,int mode){if(failOpen)return {};if(mode==FILE_WRITE)files[p].clear();if(!exists(p))return {};return {&files[p]};}
 bool rename(const char*from,const char*to){if(failRename)return false;files[to]=files.at(from);files.erase(from);return true;}
}SD_MMC;
template<class...T>void logEvent(T...){}
''' + implementation + r'''
int main(){
 String error;const char*name="/.solstice-private/nvs-before-compact-v3.bin";
 assert(backupConfigurationBeforeCompactMigration(error));
 assert(files.at(name).size()==partition.size+16);
 assert(!memcmp(files.at(name).data()+16,flash.data(),flash.size()));
 const auto original=files.at(name);flash[30]^=1;
 assert(backupConfigurationBeforeCompactMigration(error));assert(files.at(name)==original);
 files.at(name)[100]^=1;const auto corrupt=files.at(name);
 assert(!backupConfigurationBeforeCompactMigration(error));assert(files.at(name)==corrupt);
 for(bool*failure:{&busy,&locked,&missingPartition,&failMkdir,&failOpen,&failWrite,&failRead,&failSeek,&failRename,&failFlash,&mutateFlash}){
  files.clear();*failure=true;assert(!backupConfigurationBeforeCompactMigration(error));*failure=false;
  assert(!files.count(name));assert(!error.empty());
 }
 files.clear();sdCardOnline=false;assert(!backupConfigurationBeforeCompactMigration(error));assert(files.empty());
}
'''
        compiler = shutil.which('g++')
        self.assertIsNotNone(compiler)
        with tempfile.TemporaryDirectory(prefix='solstice-backup-') as directory:
            source=Path(directory)/'backup.cpp'; binary=Path(directory)/'backup.exe'
            source.write_text(harness,encoding='utf-8')
            result=subprocess.run([compiler,'-std=c++17',str(source),'-o',str(binary)],capture_output=True,text=True)
            self.assertEqual(result.returncode,0,result.stderr)
            result=subprocess.run([str(binary)],capture_output=True,text=True)
            self.assertEqual(result.returncode,0,result.stderr)

    def test_settings_keys_fit_nvs_limit(self):
        board = read('Board_Network.ino')
        for key in re.findall(r'preferences\.(?:put|get)\w+\("([^"]+)"', board):
            self.assertLessEqual(len(key), 15, key)
        self.assertIn('getFloat("load_rec_soc"', board)
        self.assertIn('putFloat("load_rec_soc"', board)

    def test_explicit_checkpoint_discard_is_key_scoped(self):
        source = read('Flash_Logging.ino')
        start = source.index('if (operation == "discard_legacy_daily_checkpoint")')
        body = source[start:source.index('if (operation == "pause")', start)]
        self.assertIn('nvs_open("solstice-daily", NVS_READWRITE', body)
        self.assertIn('nvs_erase_key(handle, "checkpoint")', body)
        self.assertIn('nvs_get_blob(handle, "checkpoint"', body)
        self.assertIn('nvs_commit(handle)', body)
        self.assertNotIn('nvs_erase_all', body)
        self.assertNotIn('nvs_flash_erase', body)
        self.assertNotIn('Preferences', body)

    def test_fast_input_debounce_runs_actual_sampler(self):
        source = read('Local_IO.ino')
        start = source.index('static bool sampleLocalDigitalInputs()')
        body = source[start:source.index('\nvoid serviceLocalIo()', start)]
        constants = '\n'.join(re.findall(r'static constexpr uint32_t (?:DIGITAL_INPUT_SAMPLE_MS|OUTPUT_READBACK_SAMPLE_MS|FAN_POLICY_SAMPLE_MS)[^;]*;', source))
        harness = r'''
#include <array>
#include <cassert>
#include <cstdint>
uint32_t clockMs=0,localIoLastServiceMs=0;
uint32_t millis(){return clockMs;}
constexpr int HIGH=1;
std::array<int,8> pins{};
int digitalRead(int pin){return pins[pin-1];}
namespace PinMap {int inputGpio(int channel){return channel;}}
struct {std::array<bool,8> inputRawHigh{},inputCandidateHigh{},inputDebouncedHigh{},inputDebouncedKnown{};
std::array<uint8_t,8> inputStableSamples{};}localIoState;
''' + constants + body + r'''
int main(){
 assert(DIGITAL_INPUT_SAMPLE_MS==50 && OUTPUT_READBACK_SAMPLE_MS==100 && FAN_POLICY_SAMPLE_MS==1000);
 pins.fill(HIGH);
 clockMs=49;assert(!sampleLocalDigitalInputs());
 clockMs=50;assert(sampleLocalDigitalInputs());assert(!localIoState.inputDebouncedKnown[0]);
 clockMs=100;assert(sampleLocalDigitalInputs());assert(!localIoState.inputDebouncedKnown[0]);
 clockMs=150;assert(sampleLocalDigitalInputs());
 for(int i=0;i<8;++i)assert(localIoState.inputDebouncedKnown[i]&&localIoState.inputDebouncedHigh[i]);
 pins[0]=0;clockMs=200;sampleLocalDigitalInputs();assert(localIoState.inputDebouncedHigh[0]);
 pins[0]=HIGH;clockMs=250;sampleLocalDigitalInputs();assert(localIoState.inputDebouncedHigh[0]);
 pins[0]=0;clockMs=300;sampleLocalDigitalInputs();clockMs=350;sampleLocalDigitalInputs();
 assert(localIoState.inputDebouncedHigh[0]);clockMs=400;sampleLocalDigitalInputs();
 assert(!localIoState.inputDebouncedHigh[0]&&localIoState.inputDebouncedHigh[1]);
 localIoLastServiceMs=UINT32_MAX-20;clockMs=49;assert(sampleLocalDigitalInputs());
}
'''
        compiler = shutil.which('g++')
        self.assertIsNotNone(compiler)
        with tempfile.TemporaryDirectory(prefix='solstice-fast-di-') as directory:
            path = Path(directory)
            (path/'inputs.cpp').write_text(harness, encoding='utf-8')
            subprocess.run([compiler, '-std=c++17', str(path/'inputs.cpp'), '-o', str(path/'inputs.exe')], check=True, capture_output=True)
            subprocess.run([str(path/'inputs.exe')], check=True, capture_output=True)

    def test_map_and_removed_controls(self):
        pins = read('PinMap.h')
        outputs = ['INVERTER_REMOTE', 'ATS_B_TO_A_TRANSFER_ASSIST', 'AC_CHARGER_SSR_ENABLE',
                   'CAMPER_DC_MASTER', 'CABINET_FAN', 'RENOGY_ENABLE', 'GENERATOR_START', 'SPARE_OUTPUT']
        inputs = ['A_AC_PRESENT', 'B_AC_PRESENT', 'ATS_POSITION_A', 'ATS_POSITION_B',
                  'VEHICLE_POWER_AVAILABLE', 'GENERATOR_FEEDBACK', 'SPARE_INPUT_1', 'SPARE_INPUT_2']
        for names, bank in [(outputs, 'DO'), (inputs, 'DI')]:
            for channel, name in enumerate(names, 1):
                self.assertIn(f'{name} = {bank}{channel};', pins)
        for retired in ['ATS_SHORE', 'ATS_INVERTER', 'SHORE_ENABLE', 'SURPLUS_HEATING']:
            self.assertNotIn(retired, pins)
        self.assertIn('enum class OperatingMode : uint8_t { ACTIVE, STORAGE }', read('Firmware.ino'))

    def test_usb_recovery_and_modular_ownership(self):
        usb = read('USB.ino')
        self.assertIn('usbHostRecoveryHold = usbHostMarkerPersisted', usb)
        self.assertIn('if (usbHostMarkerPersisted) usbHostStartAuthorized = true', usb)
        gate = usb.index('usbHostStartAuthorized && wifiOnline && otaDiagnostics.serviceOnline && !otaDiagnostics.updateActive')
        self.assertLess(gate, usb.index('if (!ftdiUsbBegin())',gate))
        self.assertIn('ftdiUsbBegin()', usb)
        for vendor in ['Victron.ino', 'Morningstar.ino']:
            self.assertNotIn('ftdiUsbBegin()', read(vendor))

    def test_ui_pair_and_full_body_timeout(self):
        import hashlib
        receipt=read('Dashboard/Dashboard.sha256').strip()
        preview = read('Dashboard/Dashboard.html')
        self.assertEqual(hashlib.sha256((ROOT/'Dashboard/Dashboard.html').read_bytes()).hexdigest(), receipt)
        self.assertIn('refreshInFlight', preview)
        self.assertNotIn('await Promise.all([loadSettings(),loadEvents()])', preview)
        timeout = preview[preview.index('async function fetchWithTimeout'):]
        self.assertLess(timeout.index('await response.text()'), timeout.index('clearTimeout'))

    def test_dual_transfer_restart_card(self):
        library = Path.home() / 'Documents/Arduino/libraries/ArduinoJson-7.4.3/src'
        compiler = shutil.which('g++')
        if not compiler or not (library / 'ArduinoJson.h').is_file():
            self.skipTest('Requires the commissioned ArduinoJson headers and host compiler')
        firmware, codec, web = (read(name) for name in ('Firmware.ino', 'SettingsValues.h', 'Web_Server.ino'))
        hardware = firmware[firmware.index('enum class TransferDesign'):firmware.index('struct ControllerConfiguration {')]
        scalar = codec[codec.index('class SettingsValueCodec {'):codec.index('  static bool writeCentivolts(')]
        choice = codec[codec.index('  static bool readChoice('):codec.index('class SettingsControlCodec {')]
        writer = codec[codec.index('    if (!value.transfer.valid())'):codec.index('    out["Transfer assist output channel"]')]
        reader = codec[codec.index('    value.transfer = TransferHardware{};'):codec.index('    if (!in.containsKey("Charge voltage"))')]
        edit = next(line for line in web.splitlines() if 'controller["Transfer hardware"]["Keep off on restart"]' in line)
        harness = r'''
#include <ArduinoJson.h> // Exercise the same JSON types and conversions as the SD card.
#include <cassert> // Stop on a mismatched setting.
#include <cstring> // Use the production decoder's exact string comparisons.
#include <string> // Serialize through bytes rather than sharing an object across startup.
''' + hardware + scalar + choice + r'''
struct Config{ TransferHardware transfer; }; // This check isolates transfer settings from unrelated controller fields.
bool encode(JsonObject out,const Config &value){ // Use the actual controller writer section.
''' + writer + r'''
 return true; } // The isolated section must produce a complete record.
bool decode(JsonObjectConst in, Config &value){ // Use the actual controller reader section.
 const bool hasHardware=in.containsKey("Transfer hardware"); // Other controller fields are outside this fixture.
''' + reader + r'''
 return true; } // All design, type and channel checks passed.
void editStartup(JsonObject controller, int setting, int value){ // Use the actual control edit.
 if(setting!=3)assert(false); // Restrict the harness to the transfer key.
''' + edit + r'''
} // End of the isolated edit.
int main(){ // Read an old dual record, then save a stop and reboot.
 Config before{{TransferDesign::DUAL,2,3}},after;JsonDocument card;auto data=card.to<JsonObject>(); // A pre-existing two-output installation.
 assert(encode(data,before)&&data["Transfer hardware"].size()==3); // Auto preserves the old record.
 data["Inverter manual mode"]=-1;editStartup(data,3,1); // Transfer Off must leave the independent remote alone.
 std::string bytes;serializeJson(card,bytes);JsonDocument boot;assert(!deserializeJson(boot,bytes)); // Recreate the startup input from the serialized card.
 assert(decode(boot.as<JsonObjectConst>(),after)&&after.transfer.keepOffOnRestart&&boot["Inverter manual mode"]==-1); // Recover the saved stop from bytes.
 JsonDocument copy;assert(encode(copy.to<JsonObject>(),after)&&copy["Transfer hardware"]["Keep off on restart"].as<bool>()); // Unrelated later saves retain the choice.
 editStartup(data,3,0);assert(decode(data,after)&&!after.transfer.keepOffOnRestart); // Explicit Auto.
 auto h=data["Transfer hardware"].as<JsonObject>();h.remove("Keep off on restart");after.transfer.keepOffOnRestart=true; // Reuse a dirty candidate to check stale state.
 assert(decode(data,after)&&!after.transfer.keepOffOnRestart); // Older cards retain their previous startup.
 assert(h["Line Power output"]==3);h["Shore output"]=3;assert(!decode(data,after)); // Reject ambiguous duplicate assignments.
 h.remove("Line Power output");assert(decode(data,after)&&after.transfer.linePower==3); // Load the installed pre-rename card without changing the output.
 h.remove("Shore output");h["Line Power output"]=3; // Continue testing the current schema.
 h["Keep off on restart"]="false";assert(!decode(data,after)); // Text must never coerce to a Boolean.
 h["Keep off on restart"]=1;assert(!decode(data,after)); // Neither may a number.
 h["Keep off on restart"]=nullptr;assert(!decode(data,after)); // An explicit null is not an old installation.
 h["Keep off on restart"]=true;h["Unexpected"]=1;assert(!decode(data,after)); // Exact keys only.
 h.remove("Unexpected");h["Design"]="Senway B/CENYB";h["Inverter output"]=0;h["Line Power output"]=0;assert(!decode(data,after)); // Legacy equipment has no dual restart policy.
 h.remove("Keep off on restart");assert(decode(data,after)&&!after.transfer.dual()); // Legacy format still opens.
} // End card round-trip checks.
'''
        with tempfile.TemporaryDirectory() as folder:
            source, binary = Path(folder)/'restart.cpp', Path(folder)/'restart.exe'
            source.write_text(harness, encoding='utf-8')
            result = subprocess.run([compiler, '-std=c++17', '-I', str(library), str(source), '-o', str(binary)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            result = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_production_ats_sequences(self):
        compiler = shutil.which('g++')
        self.assertIsNotNone(compiler, 'A host compiler is required; this check must not silently skip.')
        firmware = read('Firmware.ino')
        enums = '\n'.join(re.findall(r'enum class (?:AtsSource|AtsPhase|AcTransferPosition)[^;]*;', firmware))
        sequence = firmware[firmware.index('struct ContactorSequence {'):firmware.index('static constexpr ContactorSequence::Timing')]
        timing = firmware[firmware.index('static constexpr ContactorSequence::Timing'):firmware.index('struct AtsState {')]
        sequence += timing.replace('installedTransferTiming', 'productionTiming')  # Use the real release values independently of simulated field timings.
        hardware = firmware[firmware.index('enum class TransferDesign'):firmware.index('struct ControllerConfiguration {')]
        start = firmware.index('struct AtsState')
        state_type = firmware[start:firmware.index('};', start)+2]
        control = read('State_Control.ino')
        start = control.index('static bool acInputFresh')
        sequence += control[control.index('inline void ContactorSequence::enter'):control.index('void serviceInverterRemotePolicy()')]
        sensing = control[start:control.index('static bool writeTransferAssist', start)]
        start = control.index('static bool writeTransferAssist')
        driver = control[start:control.index('String atsStatusJson', start)]
        driver=driver[:driver.index('struct LineChargeDecision {')]+driver[driver.index('void serviceAtsController() {'):]  # Exercise the complete control path without JSON-only operating status.
        budgets=firmware[firmware.index('struct ChargeCurrentLimitSettings {'):firmware.index('struct ChargeVoltageSettings {')]
        at = control.index('  if (target == "ats" && operation == "reset_transfer")')  # Compile the reset and all source requests in the same fixture.
        select_source = control[at:control.index('  const String sourceSelection =', at)]  # Keep the legacy translation out of this fixture.
        status = control[control.index('const char *atsSourceText('):control.index('bool isAtsOutputChannel(')]  # Include actual source and phase names.
        status += control[control.index('String atsStatusJson() {'):control.index('String acPowerFlowJson() {')]  # Exercise the transfer object used by both responses.
        io = read('Local_IO.ino')  # Exercise the actual driver and input code without opening a hardware transport.
        writer = io[io.index('bool writeContactorPair('):io.index('static bool writeRelayLatch(')]
        record = io[io.index('struct TransferTrace {'):io.index('static String transferTimingJson()')]
        sampler = io[io.index('static bool sampleLocalDigitalInputs()'):io.index('void serviceLocalIo()')]
        roles = io[io.index('  auto updateDebouncedInputRole ='):io.index('  for (const auto &record : modularDevices)',io.index('  auto updateDebouncedInputRole ='))]
        cadence = re.search(r'static constexpr uint32_t DIGITAL_INPUT_SAMPLE_MS = [^;]+;',io).group()
        harness = r'''
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <cstdio>
struct String : std::string {
 using std::string::string;
 String(float value,int):std::string(std::to_string(value)){}
 String(const std::string& text):std::string(text){} // Allow the host library to return joined strings.
};
using std::isfinite;
size_t strlcpy(char*d,const char*s,size_t n){size_t len=strlen(s);if(n){strncpy(d,s,n-1);d[n-1]=0;}return len;}
template<class T> void logEvent(const char*,const char*,const T&){}
uint32_t clockMs=100;
uint32_t millis(){return clockMs;}
enum class OperatingMode {ACTIVE,STORAGE};
''' + enums + budgets + hardware + sequence + r'''
LinePowerControl linePowerControl;
#include <cerrno>
#include <sys/stat.h>
struct HistoryStorageGuard{
  static inline bool busy=false;
  explicit HistoryStorageGuard(int){}
  bool acquired(){return !busy;}
};
using nvs_handle_t=int; using esp_err_t=int;
constexpr int ESP_OK=0,ESP_ERR_NVS_NOT_FOUND=1,NVS_READONLY=0,NVS_READWRITE=1;
int legacyValue=-1,legacyWrites=0;
int nvs_open(const char *ns,int mode,int *handle){
 assert(!strcmp(ns,"solstice-trip")); *handle=1;
 if(mode==NVS_READWRITE){ ++legacyWrites; if(legacyValue<0)return 2; }
 return legacyValue==-1?ESP_ERR_NVS_NOT_FOUND:legacyValue==-2?2:ESP_OK;
}
int nvs_get_u8(int,const char*,uint8_t *value){*value=legacyValue;return ESP_OK;}
void nvs_close(int){}
int nvs_erase_key(int,const char*){legacyValue=-1;return ESP_OK;}
int nvs_commit(int){return ESP_OK;}
#include <atomic>
std::atomic<bool> morningstarPolicyDue{false};
ContactorSequence::Timing installedTransferTiming=productionTiming; // The fixture may change timing only inside this host executable.
struct {bool updateActive=false;}otaDiagnostics;
bool tca9554Online=true; // Simulate the physical bus only, never the paired write decision.
bool boardOutputExpanderOnline(){return tca9554Online;} // Preserve offline status after a failed verification.
AtsSource driven=AtsSource::OFF; // Decode this from the actual bytes written to the fake register.
struct Config {
 ChargeCurrentLimitSettings chargeCurrentLimit;
 TransferHardware transfer{TransferDesign::LEGACY,0,0};
 bool validTransferMap()const{return transfer.valid();}
 uint8_t acChargerOutputChannel=0,inverterOutputChannel=1; // Keep the remote separate from the inverter contactor.
 bool acChargerOutputActiveHigh=true;
 uint8_t atsTransferAssistOutputChannel=2;
 uint8_t aAcPresentInputChannel=1,bAcPresentInputChannel=2,atsPositionAInputChannel=5,atsPositionBInputChannel=4; // Owner identified the left inverter and right Line Power positions independently.
 bool aAcPresentInputActiveLow=true,bAcPresentInputActiveLow=true,camperAcPresentInputActiveLow=true,atsPositionAInputActiveLow=true,atsPositionBInputActiveLow=true; // Inputs are isolated active-low contacts.
 bool atsUseOutputVoltageFeedback=false;
 bool atsAutomaticAPriority=false;
 uint8_t camperAcPresentInputChannel=0;
 bool atsTransferAssistOutputActiveHigh=true;
 uint32_t atsTransferTimeoutMs=1000,atsNaturalTransferGraceMs=200;
 OperatingMode operatingMode=OperatingMode::ACTIVE;
 int inverterManualMode=0;
 struct{bool automaticSocEnabled=true;}inverterRemote;
 struct{float cutoffPct=10,reservePct=5;bool configured=true;bool valid()const{return configured;}}inverterSoc; // Distinguish configured cutoff from the emergency reserve.
}controllerConfig;
struct Feedback {
 bool inputDebouncedKnown[8]{},inputDebouncedHigh[8]{},inputRawHigh[8]{},inputCandidateHigh[8]{}; // Storage for the production debounce routine.
 uint8_t inputStableSamples[8]{}; // Require the complete series of independent observations.
 bool outputRequestedHigh[8]={},outputLatchHigh[8]={},outputPinHigh[8]={},outputLatchKnown=true,outputPinsKnown=true;
 uint32_t relaySampleMs=100;
 bool aAcPresentKnown=true,bAcPresentKnown=true,atsPositionAKnown=true,atsPositionBKnown=true;
 bool aAcPresent=false,bAcPresent=false,atsPositionA=false,atsPositionB=true;
 uint32_t aAcPresentSampleMs=100,bAcPresentSampleMs=100,atsPositionASampleMs=100,atsPositionBSampleMs=100;
 bool camperAcPresentKnown=true,camperAcPresent=false;
 uint32_t camperAcPresentSampleMs=100;
}localIoState;
struct{bool targetKnown=true,targetOn=true,feedbackFailureNotified=false,lowSocHeld=false,outputRequestedOn=false,pulseActive=false,pulseAwaitingFeedback=false;}inverterRemoteState; // Keep remote activity independent of sensed AC.
struct ModularDeviceRecord{}; // Supply an enrolled remote for the production acknowledgement path.
bool inverterRemoteGate(const ModularDeviceRecord *&record,uint8_t &input,uint8_t &output,String&){static ModularDeviceRecord remote;record=&remote;input=1;output=1;return true;} // Simulate a valid, maintained remote.
bool localDeviceOutputActiveHigh(const ModularDeviceRecord &){return true;} // The fixture uses active high outputs.
String firmwareBootIdentity(){return "host-boot";} // Keep stale request tests independent of the physical boot.
constexpr uint32_t BATTERY_STALE_MS=30000; // The harness toggles freshness independently of SOC.
struct{struct{float value=80;bool recent=true;bool fresh(uint32_t)const{return recent;}}jbdSocPct; // Inject measured battery state.
 bool allow=true,online=true;bool dischargeAllowed()const{return allow;}bool jbdFresh()const{return online;}}batteryState; // Model permission and data loss separately.
struct BatteryBankReading{float soc;static BatteryBankReading read(){return {batteryState.jbdSocPct.value};}bool canDischarge()const{return std::isfinite(soc)&&batteryState.jbdFresh()&&batteryState.jbdSocPct.fresh(BATTERY_STALE_MS)&&batteryState.dischargeAllowed();}}; // Preserve stale and inhibited battery scenarios in the transfer trace.
int rawMode=0,onEdges=0,heldRelay=0,heldMode=0; // Exercise one real assignment at a time.
bool relay=false,failOff=false,meterKnown=false,meterValid=false;
int boardOutputMode(uint8_t ch){return heldRelay==ch?heldMode:rawMode;}
int chargerStops=0;
bool writeBoardOutput(uint8_t ch,bool on,bool high){if(!on&&failOff)return false;if(ch==8&&!on){++chargerStops;localIoState.outputRequestedHigh[7]=!high;}if(on&&!relay)++onEdges;relay=(on==high);return true;}
bool readBoardOutput(uint8_t,bool&value){value=relay;return true;}
constexpr uint32_t CONTROLLER_STALE_MS=30000;
struct PzemAcMeterState{struct {float value=0;bool valid=false;uint32_t sampleMs=0;bool fresh(uint32_t)const{return true;}}voltageV,currentA;bool connected=false,alarmKnown=true,alarmStatus=false;uint32_t lastResponseMs=0;}acMeter;
PzemAcMeterState *linePowerMeter(){return &acMeter;}
const PzemAcMeterState* freshConfiguredPzemAcMeter(){if(acMeter.connected)return &acMeter;acMeter.voltageV.value=meterValid?120.0f:0.0f;return meterKnown?&acMeter:nullptr;}
''' + state_type + '\nAtsState atsState;\n' + cadence + r'''
enum{HIGH=1,TCA9554_OUTPUT_REGISTER=1,TCA9554_INPUT_REGISTER=0}; // Match only the two register IDs used by the real writer.
uint8_t tca9554OutputLatch=8,bank=8,closedInputs=0,pinError=0; // An unrelated relay is already on and must be preserved.
uint32_t localIoLastServiceMs=0; // Simulated time advances only in the fixture.
namespace PinMap{int inputGpio(int channel){return channel-1;}} // Use array indexes instead of GPIO.
int digitalRead(int index){return !(closedInputs&(1U<<index));} // Translate independent contact state to active-low wiring.
uint64_t esp_timer_get_time(){return uint64_t(clockMs)*1000;} // Provide a common time base for the recorder.
bool validIoAssignmentChannels(const Config &c){return c.validTransferMap();} // Reuse the fixture map validity check.
bool tca9554WriteRegister(int reg,uint8_t value){ // A fake bus is the only sink for these output bytes.
 assert(reg==TCA9554_OUTPUT_REGISTER&&(value&6)!=6&&(value&~6)==8); // No overlapping commands or changes to other relays.
 assert(!(bank&6)||!(value&6)||(heldMode>0&&(value&6)==(bank&6)&&(value&6)==(1U<<(heldRelay-1)))); // A held bit may be preserved. A reversal remains forbidden.
 bank=value;driven=(value&2)?AtsSource::INVERTER:(value&4)?AtsSource::LINE_POWER:AtsSource::OFF;return true; // Track the bank independently of position.
} // End simulated output register.
bool tca9554ReadRegister(int reg,uint8_t &v){v=reg==TCA9554_INPUT_REGISTER?bank^pinError:bank;tca9554Online=true;return true;} // Allow a latch and pin mismatch.
''' + relay_runtime() + record + writer + sampler + '\nvoid sampleRoles(){\n' + roles + '\n}\n' + sensing + driver + r'''
void tick(uint32_t ms=100){clockMs+=ms;localIoState.aAcPresentSampleMs=localIoState.bAcPresentSampleMs=localIoState.atsPositionASampleMs=localIoState.atsPositionBSampleMs=localIoState.camperAcPresentSampleMs=clockMs;serviceAtsController();}
void reset(){controllerConfig=Config{};localIoState=Feedback{};rawMode=0;relay=false;failOff=false;meterKnown=false;meterValid=false;inverterRemoteState.targetKnown=true;inverterRemoteState.targetOn=true;inverterRemoteState.feedbackFailureNotified=false;onEdges=0;beginAtsController();tick();}
void sourceA(){localIoState.aAcPresent=true;tick();tick(300);}
void voltageMode(){reset();controllerConfig.atsUseOutputVoltageFeedback=true;controllerConfig.camperAcPresentInputChannel=3;localIoState.atsPositionAKnown=false;localIoState.atsPositionBKnown=false;tick();}
std::string operator+(const std::string& left,uint8_t value){return left+std::to_string(value);} // Arduino formats channel indices as decimal.
std::string jsonEscape(const char *value){return value;} // The fixture reasons contain ordinary ASCII.
''' + status + r'''
struct SelectionResult { bool accepted=false, acknowledged=false, readbackMatched=false; std::string message,settingsError; int settingsSaved=-1; }; // Report live and saved outcomes independently.
int cardWrites=0,cardFailure=0; // Simulate errors before live apply and after the in-memory exchange.
bool saveUnifiedControlSetting(uint8_t key,int value,std::string &error){ // Only the SD transaction is simulated in the command fixture.
 assert(key==3);++cardWrites; // Transfer startup must never overwrite inverter Auto.
 if(value)assert(atsState.pair.request==AtsSource::OFF&&!atsState.pair.inverterRunRequested); // Cancel before releasing the control lock to write.
 if(cardFailure==3){clockMs+=400;controllerConfig.transfer.keepOffOnRestart=value!=0;return true;} // No control samples during the simulated storage operation.
 if(cardFailure!=1)controllerConfig.transfer.keepOffOnRestart=value!=0; // A late failure leaves a changed in-memory candidate.
 if(cardFailure){error="Card write failed";return false;} // Simulate an unconfirmed write.
 return true; // Confirm the saved preference.
} // End of simulated settings exchange.
void releaseRelayRequest(uint8_t,bool){} // The release path has its own timing and ownership fixture.
''' + source_handler(control).replace('ControlResult','SelectionResult').replace('String &value','std::string &value') + r'''
SelectionResult selectSource(const std::string &value,const std::string &operation="source"){ // Submit the production source and recovery commands.
 const std::string target="ats";SelectionResult result; // Use the production target and operation.
''' + select_source + r'''
 return result; // Reject unmatched operations.
} // The command handler cannot write to the test output bank.
int main(){ // Run legacy and dual sequences in a host process.
  loadLineOverload();assert(!linePowerControl.tripped&&legacyWrites==0&&cardLineTrip()==0);
  legacyValue=-2;loadLineOverload();assert(linePowerControl.tripped&&linePowerControl.memoryFault&&!linePowerControl.stored);
  assert(!storeLineOverload(false)&&cardLineTrip()==0);
  legacyValue=1;linePowerControl=LinePowerControl{};loadLineOverload();assert(linePowerControl.tripped&&linePowerControl.stored);
  assert(storeLineOverload(false)&&legacyWrites==1&&legacyValue==-1);
  linePowerControl=LinePowerControl{};loadLineOverload();assert(!linePowerControl.tripped);
  HistoryStorageGuard::busy=true;assert(!storeLineOverload(true));HistoryStorageGuard::busy=false;
  puts("HOST Clean startup on full legacy storage, storage error, saved legacy shutdown, verified reset and busy card");
 reset(); for(int i=0;i<30;++i)tick(1000); assert(!relay&&onEdges==0); // No A: never switch hoping for power.
 inverterRemoteState.feedbackFailureNotified=true;tick();assert(atsState.fault&&!relay);
 sourceA();assert(relay&&onEdges==1); // Actual AC returning permits one attempt.
 tick(1100);assert(!relay&&atsState.fault&&atsState.attemptUsed);
 for(int i=0;i<120;++i)tick(1000);assert(onEdges==1&&!relay); // No timed retry, even two minutes later.
 localIoState.aAcPresent=false;tick();sourceA();assert(onEdges==1&&!relay); // A glitch never rearms an attempted transfer.
 reset();sourceA();
 localIoState.atsPositionA=true;localIoState.atsPositionB=false;tick();assert(!relay&&atsState.phase==AtsPhase::CONFIRMED&&!atsState.outputAcValid); // Missing meter does not block position completion.
 reset();sourceA();meterKnown=true;meterValid=false;localIoState.atsPositionA=true;localIoState.atsPositionB=false;tick();assert(!relay&&atsState.fault);for(int i=0;i<10;++i)tick(1000);assert(onEdges==1); // On A + dead output must not retrigger.
 reset();sourceA();failOff=true;tick(1100);assert(relay&&atsState.assistReleasePending);tick();assert(atsState.assistReleasePending);failOff=false;tick();assert(!relay&&!atsState.assistReleasePending);
 reset();sourceA();localIoState.bAcPresent=true;tick();assert(!relay); // B return releases assist immediately.
 reset();localIoState.atsPositionA=true;sourceA();assert(!relay&&atsState.fault); // Both contacts high is invalid.
 reset();localIoState.atsPositionAKnown=false;sourceA();assert(!relay&&onEdges==0);
 reset();rawMode=1;relay=true;for(int i=0;i<20;++i)tick(1000);assert(relay&&atsState.rawAssistOverride);rawMode=0;tick();assert(!relay); // Raw RO2 stays held beyond timeout, Auto releases.
 reset();controllerConfig.inverterRemote.automaticSocEnabled=false;controllerConfig.inverterManualMode=1;sourceA();assert(relay); // Normal manual On still permits assist.
 controllerConfig.inverterManualMode=-1;tick();assert(!relay);
 reset();localIoState.bAcPresent=true;localIoState.atsPositionB=false;localIoState.atsPositionA=true;inverterRemoteState.targetOn=false;tick();tick(1100);assert(atsState.returnToBFailed);for(int i=0;i<10;++i)tick(1000);assert(atsState.returnToBFailed); // Failed return is latched, not bouncing.
 reset();controllerConfig.operatingMode=OperatingMode::STORAGE;sourceA();assert(!relay&&onEdges==0);
 reset();sourceA();assert(relay);controllerConfig.operatingMode=OperatingMode::STORAGE;tick();assert(!relay&&onEdges==1); // Mode entry releases an already active assist.
 for(int i=0;i<30;++i)tick(1000);assert(!relay&&onEdges==1);
 reset();sourceA();controllerConfig.operatingMode=OperatingMode::STORAGE;rawMode=1;tick();assert(relay);rawMode=0;tick();assert(!relay); // Raw remains held; Auto hands back to Storage.
 reset();controllerConfig.operatingMode=OperatingMode::STORAGE;localIoState.bAcPresent=true;localIoState.atsPositionA=true;localIoState.atsPositionB=false;inverterRemoteState.targetOn=false;tick();tick(1100);assert(atsState.returnToBFailed&&strstr(atsState.reason,"Storage keeps inverter OFF"));
 voltageMode();sourceA();assert(relay&&onEdges==1); // No ATS contacts required.
 localIoState.camperAcPresent=true;tick();assert(!relay&&atsState.confirmedSource==AtsSource::INVERTER);
 tick();assert(!strstr(atsState.reason,"without Transfer Assist")); // Later cycles cannot rewrite the actual assisted history.
 assert(observedAtsPosition()==AcTransferPosition::UNKNOWN&&std::isnan(atsState.outputVoltageV)); // Relay does not create volts or position.
 voltageMode();localIoState.camperAcPresent=true;sourceA();assert(!relay&&onEdges==0&&atsState.confirmedSource==AtsSource::INVERTER);
 voltageMode();localIoState.bAcPresent=true;localIoState.camperAcPresent=true;tick();assert(!relay&&atsState.confirmedSource==AtsSource::LINE_POWER);
 localIoState.aAcPresent=true;tick();assert(atsState.confirmedSource==AtsSource::OFF&&atsState.outputAcValid); // Both live: source unknown, output live.
 assert(atsState.phase==AtsPhase::OPENING&&strstr(atsState.reason,"supplying source unknown"));
 localIoState.bAcPresent=false;localIoState.atsPositionAKnown=localIoState.atsPositionBKnown=true;localIoState.atsPositionA=localIoState.atsPositionB=true;tick();assert(!atsState.fault&&atsState.confirmedSource==AtsSource::INVERTER); // Test contacts cannot cause a position fault.
 voltageMode();localIoState.camperAcPresentKnown=false;sourceA();assert(!relay&&onEdges==0);
 voltageMode();sourceA();localIoState.aAcPresent=false;tick();assert(!relay);sourceA();assert(!relay&&onEdges==1);
 voltageMode();sourceA();localIoState.camperAcPresentKnown=false;tick();assert(!relay);localIoState.camperAcPresentKnown=true;tick();assert(!relay&&onEdges==1);
 voltageMode();sourceA();tick(1100);for(int i=0;i<60;++i)tick(1000);assert(!relay&&onEdges==1);
 localIoState.bAcPresent=true;tick();localIoState.bAcPresent=false;tick();tick(300);assert(relay&&onEdges==2); // A new B cycle can arm one attempt.
 voltageMode();sourceA();tick(1100);rawMode=-1;tick();rawMode=0;tick();tick(300);assert(relay&&onEdges==2); // Explicit Auto retries.
 voltageMode();localIoState.camperAcPresent=true;sourceA();clockMs+=1600;assert(observedAtsSupply()==AcTransferPosition::UNKNOWN); // Stale relay/sources are not proof.
 tick();assert(!relay&&!atsState.assistActive&&!atsState.assistReleasePending); // A stale Source A input must release the transfer assist rather than preserve an asserted pulse.
 voltageMode();rawMode=1;relay=true;for(int i=0;i<20;++i)tick(1000);assert(relay); // Raw Controls override remains unrestricted.
 voltageMode();localIoState.aAcPresent=true;localIoState.bAcPresent=true;localIoState.camperAcPresent=true;tick();
 bool calculated=true;
 assert(supplyingAtsSource(calculated)==AtsSource::OFF&&!calculated); // No installation assumption.
 controllerConfig.atsAutomaticAPriority=true;
 assert(supplyingAtsSource(calculated)==AtsSource::OFF&&!calculated); // Both inputs live without position feedback leaves source unknown even with A priority.
 assert(observedAtsSupply()==AcTransferPosition::UNKNOWN&&observedAtsPosition()==AcTransferPosition::UNKNOWN);
 assert(!relay&&onEdges==0); // A display calculation never commands the assist.
 localIoState.aAcPresent=false;tick();assert(supplyingAtsSource(calculated)==AtsSource::LINE_POWER&&!calculated);
 localIoState.aAcPresent=true;localIoState.bAcPresent=false;tick();assert(supplyingAtsSource(calculated)==AtsSource::INVERTER&&!calculated);
 localIoState.bAcPresent=true;localIoState.camperAcPresent=false;tick();assert(supplyingAtsSource(calculated)==AtsSource::OFF&&!calculated);
 localIoState.camperAcPresent=true;tick();clockMs+=1600;assert(supplyingAtsSource(calculated)==AtsSource::OFF&&!calculated);
 voltageMode();localIoState.bAcPresent=true;localIoState.camperAcPresent=true;tick();assert(acChargerSourcePermitted());
 localIoState.aAcPresent=true;tick();assert(!acChargerSourcePermitted()); // Both live: never allow Vevor on calculated A.
 controllerConfig.atsAutomaticAPriority=true;assert(!acChargerSourcePermitted());
 localIoState.bAcPresent=false;tick();assert(!acChargerSourcePermitted());
 localIoState.aAcPresent=false;localIoState.bAcPresent=true;tick();assert(acChargerSourcePermitted());
 localIoState.camperAcPresent=false;tick();assert(!acChargerSourcePermitted());
 localIoState.camperAcPresent=true;tick();clockMs+=1600;assert(!acChargerSourcePermitted());
 tick();localIoState.bAcPresentKnown=false;assert(!acChargerSourcePermitted());
 reset();localIoState.bAcPresent=true;meterKnown=meterValid=true;tick();assert(acChargerSourcePermitted());
 localIoState.atsPositionA=true;tick();assert(!acChargerSourcePermitted()); // Conflict is not permission.
 localIoState.atsPositionB=false;tick();assert(!acChargerSourcePermitted()); // Actual position A, even with B present.
 // Durations below are synthetic and are never copied into the installed timing profile.
 using Seq=ContactorSequence; using Phase=Seq::Step; using Src=AtsSource;
 const Seq::Timing t{200,700,300,500,200}; // Short intervals for rapid simulated fault sequences.
 static_assert(productionTiming.inverterStabilize==5000UL&&productionTiming.stabilize==1000UL&&productionTiming.releaseLimit==1000UL&&productionTiming.openInterval==500UL&&productionTiming.pickupLimit==1000UL,"Five seconds of inverter AC, one-second deadlines and a half-second open hold");
 constexpr auto deadline=productionTiming; // Every full-length test uses the release object unchanged.
 static_assert(deadline.valid(),"Release intervals must be valid"); // Reject an incomplete release profile.
 for(auto slot:{&Seq::Timing::releaseLimit,&Seq::Timing::pickupLimit,&Seq::Timing::openInterval,&Seq::Timing::stabilize,&Seq::Timing::inverterStabilize}){ // Exercise each field independently.
   auto incomplete=deadline;incomplete.*slot=0;assert(!incomplete.valid()); // No zero-length transfer stage.
   incomplete.*slot=0xffffffffU;assert(!incomplete.valid()); // Reject a wrapped duration.
 } // End negative timing cases.
 for(Src source:{Src::INVERTER,Src::LINE_POWER}){ // Exercise cancellation during each phase for both commands.
   for(Phase phase:{Phase::QUALIFY,Phase::DEAD,Phase::PICKUP,Phase::SUPPLY}){ // Include stopping a healthy supply.
     Seq stop;stop.step=phase;stop.request=Src::OFF;stop.pending=stop.pickupRequest=source; // An operator chooses Off.
     const bool active=phase==Phase::PICKUP||phase==Phase::SUPPLY; // A real command requires release proof.
     if(active)stop.confirmed=stop.command=source; // Seed the previously driven contactor.
     Seq::Sample sensed{true,true,true,active&&source==Src::INVERTER,active&&source==Src::LINE_POWER,active,true,false,0,true,true}; // An available source cannot undo Off.
     stop.advance(10,sensed,deadline);assert(stop.command==Src::OFF&&stop.pending==Src::OFF&&stop.confirmed==Src::OFF); // No residual demand.
     assert(stop.step==(active?Phase::OPENING:Phase::OPEN)); // Require release when the driver was active.
     if(active){Seq stuck=stop;stuck.advance(909,sensed,deadline);stuck.advance(1010,sensed,deadline);assert(stuck.step==Phase::FAULT);} // Repeated Off cannot postpone failure.
     sensed.outputLive=sensed.linePowerClosed=sensed.inverterClosed=false; // Supply and contacts now both indicate release.
     stop.advance(40,sensed,deadline);stop.advance(4000,sensed,deadline);assert(stop.step==Phase::OPEN&&stop.command==Src::OFF); // Remain stopped with both supplies present.
     stop.request=Src::AUTO;stop.advance(4010,sensed,deadline);assert(stop.step==Phase::QUALIFY&&stop.pending==Src::LINE_POWER&&stop.command==Src::OFF); // Handback starts from qualification.
   } // End cancellation phase.
 } // End source pair.
 for(bool inverter:{true,false}){ // Check both source selections against the actual four configured values.
   Seq start;start.command=start.pending=inverter?Src::INVERTER:Src::LINE_POWER;start.request=start.pickupRequest=start.command; // Begin with one exclusive selection.
   start.enter(Phase::PICKUP,0xffffff00U,"Timing test"); // Exercise unsigned millisecond rollover within the deadline.
   Seq::Sample proof{true,true,true,inverter,!inverter,true,true,false,0,true,true}; // Simultaneous source indications, one matching position and output AC.
   for(uint32_t elapsed:{100U,999U,1000U,1001U}){ // Do not impose a fixed one-second wait on quick feedback.
     Seq q=start;q.advance(uint32_t(start.since+elapsed),proof,deadline); // Exercise the actual expiry comparison.
     if(elapsed<1000U)assert(q.step==Phase::SUPPLY&&q.confirmed==start.command); // Allow proof on an early pass.
     else assert(q.step==Phase::FAULT&&q.command==Src::OFF&&q.confirmed==Src::OFF); // Expiry wins over a late success indication.
   } // End early and late proof checks.
   proof.outputLive=false;start.advance(uint32_t(start.since+999U),proof,deadline);assert(start.step==Phase::PICKUP); // A position by itself cannot confirm.
   start.advance(uint32_t(start.since+1000U),proof,deadline);assert(start.step==Phase::FAULT&&start.command==Src::OFF); // Missing voltage expires at the same instant.
   proof.inverterClosed=proof.linePowerClosed=false; // Simulate release with neither contact nor output present.
   Seq opening;opening.request=opening.pending=start.request;opening.enter(Phase::OPENING,0xffffff00U,"Release"); // Cross tick rollover on release too.
   Seq expired=opening;expired.advance(uint32_t(expired.since+1000U),proof,deadline);assert(expired.step==Phase::FAULT); // Proof at expiry is too late.
   opening.advance(uint32_t(opening.since+999U),proof,deadline);assert(opening.step==Phase::DEAD); // A timely release starts the separation clock.
   opening.advance(uint32_t(opening.since+499U),proof,deadline);assert(opening.command==Src::OFF); // Never round the minimum interval down.
   opening.advance(uint32_t(opening.since+500U),proof,deadline);assert(opening.command==opening.request); // The qualified contactor can be selected at the boundary.
   Seq stable;stable.request=stable.pending=start.request;stable.enter(Phase::QUALIFY,0xffffff00U,"Incoming"); // Confirm both edges of the stability test.
   const uint32_t duration=inverter?5000U:1000U; // Exercise both incoming sources through clock wrap.
   stable.advance(uint32_t(stable.since+duration-1),proof,deadline);assert(stable.step==Phase::QUALIFY);
   stable.advance(uint32_t(stable.since+duration),proof,deadline);assert(stable.step==Phase::OPENING);
 }
 {
   Seq q;q.step=Phase::SUPPLY;q.command=q.confirmed=Src::LINE_POWER;q.request=Src::INVERTER;
   Seq::Sample s{true,false,true,false,true,true,true,false,0,true,true};
   q.advance(0,s,deadline);q.advance(5900,s,deadline);assert(q.command==Src::LINE_POWER&&q.step==Phase::SUPPLY); // Startup time is not AC presence.
   s.inverter=true;q.advance(6000,s,deadline);assert(q.step==Phase::QUALIFY&&q.confirmed==Src::LINE_POWER);
   for(int drop=0;drop<3;++drop){
     Seq copy=q;auto interrupted=s;
     if(drop==0)interrupted.unsettled=1;else if(drop==1)interrupted.inverter=false;else interrupted.inverterPermitted=false;
     copy.advance(10999,interrupted,deadline);assert(copy.command==Src::LINE_POWER&&copy.step==Phase::SUPPLY);
     copy.advance(11000,s,deadline);copy.advance(15999,s,deadline);assert(copy.step==Phase::QUALIFY&&copy.command==Src::LINE_POWER);
     copy.advance(16000,s,deadline);assert(copy.step==Phase::OPENING&&copy.command==Src::OFF); // Restart the entire five-second check.
   }
   q.request=Src::LINE_POWER;q.advance(11000,s,deadline);assert(q.step==Phase::SUPPLY&&q.confirmed==Src::LINE_POWER); // Cancellation never interrupts healthy Line Power.
 }
 for(bool reverse:{false,true}){
   Seq q; Seq::Sample s{true,true,true,false,false,false,true,false,0,true,true}; // Two available sources, battery allowed and charger off.
   Src first=reverse?Src::INVERTER:Src::LINE_POWER, second=reverse?Src::LINE_POWER:Src::INVERTER;
   q.request=first; q.advance(10,s,{});assert(q.step==Phase::LOCKED&&q.command==Src::OFF);
   q.advance(20,s,t);q.advance(30,s,t);q.advance(230,s,t);q.advance(250,s,t);
   q.advance(549,s,t);assert(q.command==Src::OFF);
   for(uint8_t bit:{1,2,4,8,16}){
     Seq interrupted=q;auto noisy=s;
     auto &w=interrupted.inputs;
     w.observe(false,3,31);w.observe(true,3,31);w.take();assert(w.take()==0);
     w.observe(false,3^bit,31);w.observe(false,3,31);noisy.unsettled=w.take();
     assert(noisy.unsettled==bit&&!w.ready());
     interrupted.advance(550,noisy,t);assert(interrupted.step==Phase::OPEN&&interrupted.command==Src::OFF);
     interrupted.advance(551,s,t);assert(interrupted.step==Phase::QUALIFY);
     interrupted.advance(751,s,t);interrupted.advance(752,s,t);
     interrupted.advance(1051,s,t);assert(interrupted.command==Src::OFF);
     interrupted.advance(1052,s,t);assert(interrupted.command==first);
   }
   q.advance(550,s,t);assert(q.command==first&&q.confirmed==Src::OFF);
   Seq noPickup=q;noPickup.advance(1050,s,t);assert(noPickup.step==Phase::FAULT&&noPickup.command==Src::OFF);
   s.inverterClosed=reverse;s.linePowerClosed=!reverse;s.outputLive=true;
   Seq cancelled=q;cancelled.request=second;cancelled.advance(650,s,t); // Match the old source just as the operator changes selection.
   assert(cancelled.step==Phase::OPENING&&cancelled.command==Src::OFF&&cancelled.confirmed==Src::OFF); // A stale pickup cannot claim delivery.
   Seq chatter=q;auto unsettled=s;unsettled.unsettled=4;
   chatter.advance(1049,unsettled,t);assert(chatter.confirmed==Src::OFF);
   chatter.advance(1050,unsettled,t);assert(chatter.step==Phase::FAULT&&chatter.command==Src::OFF);
   q.advance(650,s,t);assert(q.confirmed==first);
   Seq held=q;auto blocked=s;blocked.inverterPermitted=false;held.request=Src::INVERTER;held.advance(670,blocked,t); // Leave both AC indications asserted through a cutoff.
   assert(held.command==(reverse?Src::OFF:Src::LINE_POWER)); // Release an unsafe inverter load, preserve good Line Power.
   assert(held.confirmed==held.command); // A voltage input alone cannot retain inverter confirmation.
   if(!reverse){ // A planned departure from Line Power needs an independent charger-off observation.
     Seq planned=q;auto charging=s;charging.chargerReleased=false;planned.request=Src::INVERTER; // Simulate a live charger at the start of qualification.
     planned.advance(700,charging,t);planned.advance(900,charging,t);assert(planned.command==Src::LINE_POWER); // Keep Line Power while the charger is stopping.
     Seq failed=planned;failed.advance(1600,charging,t);assert(failed.step==Phase::FAULT&&failed.command==Src::OFF); // A stuck output blocks pickup.
     Seq lost=planned;auto missing=charging;missing.linePower=false;lost.advance(901,missing,t);assert(lost.command==Src::OFF); // Emergency loss never waits on the charger.
     planned.advance(950,s,t);assert(planned.step==Phase::OPENING&&planned.command==Src::OFF); // A later verified off sample allows normal release.
   } // End charger release checks.
   for(int failure=0;failure<6;failure++){
     Seq fail=q;auto bad=s;
     if(failure==0)bad.fresh=false;
     if(failure==1)bad.inverterClosed=bad.linePowerClosed=true;
     if(failure==2)bad.relayMatches=false;
     if(failure==3)bad.inhibit=true;
     if(failure==4)bad.inverter=bad.linePower=false;
     if(failure==5)bad.outputLive=false;
     fail.advance(675,bad,t);assert(fail.command==Src::OFF&&fail.confirmed==Src::OFF);
   }
   q.request=second;q.advance(700,s,t);assert(q.command==first);
   s.inverter=reverse;s.linePower=!reverse;q.advance(905,s,t);assert(q.command==first);
   s.inverter=s.linePower=true;q.advance(950,s,t);q.advance(1150,s,t);assert(q.command==Src::OFF);
   Seq stuck=q;stuck.advance(1850,s,t);assert(stuck.step==Phase::FAULT&&stuck.command==Src::OFF);
   s.inverterClosed=s.linePowerClosed=false;q.advance(1200,s,t);assert(q.step==Phase::OPENING);
   Seq loss=q;auto transient=s;transient.outputLive=false;transient.unsettled=reverse?2:1;
   loss.advance(1250,transient,t);assert(loss.pending==Src::OFF&&loss.step==Phase::OPENING);
   transient.unsettled=0;loss.advance(1251,transient,t);assert(loss.step==Phase::OPEN);
   Seq release=q;transient.unsettled=8;release.advance(1849,transient,t);assert(release.step==Phase::OPENING);
   release.advance(1850,transient,t);assert(release.step==Phase::FAULT);
   s.outputLive=false;q.advance(1300,s,t);q.advance(1599,s,t);assert(q.command==Src::OFF);
   Seq bounce=q;auto flicker=s;flicker.outputLive=true;bounce.advance(1600,flicker,t);assert(bounce.step==Phase::FAULT);
   q.advance(1600,s,t);assert(q.command==second);
   s.inverterClosed=!reverse;s.linePowerClosed=reverse;s.outputLive=true;q.advance(1700,s,t);assert(q.confirmed==second);
 }
 reset();controllerConfig.transfer={TransferDesign::DUAL,2,3};controllerConfig.atsTransferAssistOutputChannel=0;
 controllerConfig.acChargerOutputChannel=8;controllerConfig.camperAcPresentInputChannel=3;
 localIoState.bAcPresent=localIoState.camperAcPresent=true;
 installedTransferTiming={}; // Exercise a deliberately unavailable fixture independently of the real release.
 beginAtsController();tick();assert(!acChargerSourcePermitted()&&!relay&&driven==Src::OFF);
 assert(!selectSource("source-b").accepted&&!selectSource("source-a").accepted&&!selectSource("auto").accepted); // These rejections apply only to the negative test.
 assert(selectSource("off").accepted&&atsState.pair.request==Src::OFF&&!selectSource("bad").accepted); // An unknown value cannot silently choose Auto.
 assert(controllerConfig.transfer.keepOffOnRestart&&cardWrites==1);beginAtsController(); // Reconstruct the sequencer from the saved preference.
 assert(atsState.pair.request==Src::OFF&&!selectSource("auto").accepted&&cardWrites==1); // A rejected Auto must not change restart behavior.
 installedTransferTiming=t; // Next cases cover running commands with valid simulated timings.
 assert(selectSource("source-a").accepted&&cardWrites==1);beginAtsController(); // Manual selection is temporary.
 assert(atsState.pair.request==Src::OFF&&!atsState.pair.inverterRunRequested); // No inverter start may be replayed.
 for(int failure:{1,2}){ // Check early and late publication failure.
   cardFailure=failure;auto denied=selectSource("auto"); // A failed save cannot resume the stopped installation.
   assert(!denied.accepted&&denied.settingsSaved==0&&atsState.pair.request==Src::OFF); // No demand on failed resume.
   cardFailure=0;auto resumed=selectSource("auto");assert(resumed.accepted&&resumed.settingsSaved==1); // Retry even if memory already changed.
   assert(selectSource("source-b").accepted);beginAtsController();assert(atsState.pair.request==Src::AUTO); // No manual Line Power replay.
   cardFailure=failure;auto stop=selectSource("off"); // Apply stop before attempting to save.
   assert(stop.accepted&&stop.settingsSaved==0&&!stop.settingsError.empty()&&atsState.pair.request==Src::OFF); // Preserve the live stop and expose the failure.
   cardFailure=0;assert(selectSource("off").settingsSaved==1);int writes=cardWrites; // Confirm a retry updates storage.
   assert(selectSource("off").accepted&&cardWrites==writes); // Repeated stops do not wear the card.
 } // End publication failures.
 assert(selectSource("auto").accepted&&!controllerConfig.transfer.keepOffOnRestart); // Restore the fixture's original automatic startup.
 installedTransferTiming=t;atsState.pair.request=Src::AUTO;atsState.pair.command=atsState.pair.confirmed=Src::LINE_POWER;atsState.pair.step=Phase::SUPPLY; // Simulated Line Power delivery.
 localIoState.relaySampleMs=clockMs;localIoState.outputLatchHigh[2]=localIoState.outputPinHigh[2]=true;
 auto &w=atsState.pair.inputs;w.observe(false,22,31);w.observe(true,22,31);
 assert(!acChargerSourcePermitted());w.take();w.take();assert(acChargerSourcePermitted());
 w.observe(false,18,31);w.observe(false,22,31);assert(!acChargerSourcePermitted());
 w.take();assert(!acChargerSourcePermitted());w.take();assert(acChargerSourcePermitted());
 assert(selectSource("off").accepted&&!acChargerSourcePermitted()); // No extra charger cycle after the operator stops the transfer.
 assert(selectSource("auto").accepted&&acChargerSourcePermitted()); // Restore the fixture before simulating a planned transfer.
 assert(acChargerSourcePermitted());atsState.pair.step=Phase::QUALIFY;assert(!acChargerSourcePermitted());
 atsState.pair.step=Phase::SUPPLY;localIoState.atsPositionA=true;assert(!acChargerSourcePermitted());
 localIoState.atsPositionA=false;localIoState.camperAcPresent=false;assert(!acChargerSourcePermitted());
 localIoState.camperAcPresent=true;otaDiagnostics.updateActive=true;assert(acChargerSourcePermitted()); // A verified external supply remains eligible during an upload.
 localIoState.atsPositionA=true;assert(!acChargerSourcePermitted());localIoState.atsPositionA=false; // Conflicting contacts still prohibit charging.
 otaDiagnostics.updateActive=false;localIoState=Feedback{};localIoState.atsPositionB=false; // Start from neither contact indicated and no camper voltage.
 localIoState.aAcPresent=localIoState.bAcPresent=true; // Replay both measured inputs independently of the preceding charger test.
 inverterRemoteState.targetOn=false;installedTransferTiming={};beginAtsController(); // Exercise missing timing data independently of the release.
 auto cycle=[&](){ // Couple simulated coil readback to the production service without inventing contact movement.
   auto &io=localIoState;io.relaySampleMs=clockMs+100; // Fresh board readback for the next service pass.
   io.outputPinHigh[1]=io.outputLatchHigh[1]=driven==Src::INVERTER; // Acknowledge inverter command only at the relay driver.
   io.outputPinHigh[2]=io.outputLatchHigh[2]=driven==Src::LINE_POWER; // The separate position contacts are driven by the scenario.
   uint8_t mask=io.aAcPresent|io.bAcPresent<<1|io.camperAcPresent<<2|io.atsPositionA<<3|io.atsPositionB<<4; // Use the same five logical input roles as the board sampler.
   auto &inputs=atsState.pair.inputs;inputs.observe(false,mask,31);inputs.observe(true,mask,31);tick(); // Feed both raw and qualified evidence.
   assert(!inverterRemoteState.targetOn); // Transfer selection has no ownership of the inverter remote.
 }; // End production service sample.
 auto run=[&](int count){while(count-->0)cycle();}; // Supply independent service passes without sleeping.
 run(12);assert(atsState.pair.step==Phase::LOCKED&&driven==Src::OFF); // No unqualified pickup, even with both sources present.
 installedTransferTiming=t;localIoState.camperAcPresent=true;run(8);assert(atsState.fault&&driven==Src::OFF); // Unexplained live output at startup prevents pickup.
 localIoState.camperAcPresent=false;beginAtsController();run(9);assert(driven==Src::LINE_POWER&&atsState.pair.confirmed==Src::OFF); // Simulated restart with open output and host-only timing.
 localIoState.atsPositionB=true;run(2);assert(atsState.pair.confirmed==Src::OFF); // Position alone is insufficient.
 localIoState.camperAcPresent=true;run(2);assert(atsState.pair.confirmed==Src::LINE_POWER); // Matching downstream voltage completes proof.
 atsState.pair.request=Src::INVERTER; // Exercise the same handoff with live AC but disabled discharge.
 for(int block=0;block<8;++block){ // Test each permission independently while keeping the incoming AC live.
   batteryState.allow=block!=0;batteryState.online=block!=1;batteryState.jbdSocPct.recent=block!=2; // Separate battery permission from data age.
   batteryState.jbdSocPct.value=block==3?10.0f:block==4?NAN:80.0f; // Equality is a cutoff and nonfinite samples never qualify.
   controllerConfig.inverterSoc.configured=block!=5;inverterRemoteState.lowSocHeld=block==6; // Respect configuration and hysteresis.
   controllerConfig.inverterRemote.automaticSocEnabled=block!=7;controllerConfig.inverterManualMode=block==7?-1:0; // Manual Off remains independent of the physical switch.
   run(5);assert(driven==Src::LINE_POWER&&atsState.pair.confirmed==Src::LINE_POWER); // A blocked replacement must not interrupt Line Power.
 } // End blocked selection matrix.
 controllerConfig.inverterRemote.automaticSocEnabled=true;controllerConfig.inverterManualMode=0; // Permit the requested change.
 run(3);assert(driven==Src::OFF);localIoState.atsPositionB=false;localIoState.camperAcPresent=false; // Simulate outgoing release and loss of camper voltage.
 run(4);assert(driven==Src::OFF);cycle();assert(driven==Src::INVERTER); // Enforce the open interval after the qualified sample.
 localIoState.atsPositionA=localIoState.camperAcPresent=true;run(2);assert(atsState.pair.confirmed==Src::INVERTER); // Verify the inverter path with Line Power still sensed.
 batteryState.allow=false;cycle();assert(driven==Src::OFF&&atsState.pair.confirmed==Src::OFF&&localIoState.aAcPresent); // Disconnect the load despite sustained input voltage.
 localIoState.atsPositionA=localIoState.camperAcPresent=false;atsState.pair.request=Src::AUTO;run(9);assert(driven==Src::LINE_POWER); // Only qualified Line Power may recover.
 localIoState.atsPositionB=localIoState.camperAcPresent=true;run(2);assert(atsState.pair.confirmed==Src::LINE_POWER); // Check the recovered source.
 batteryState.allow=true;controllerConfig.operatingMode=OperatingMode::STORAGE;localIoState.bAcPresent=false;cycle(); // Losing Line Power in Storage must not feed an unintended inverter load.
 localIoState.atsPositionB=localIoState.camperAcPresent=false;run(12);assert(driven==Src::OFF&&!atsState.fault); // The externally running inverter is still present.
 controllerConfig.operatingMode=OperatingMode::ACTIVE; // Return to the installed active-mode scenario.
 constexpr uint8_t inverterContact=1U<<4,linePowerContact=1U<<3; // Physical DI5 and DI4 from the ordered field capture, independent of the decoder configuration.
 auto observe=[&](int count,uint8_t bits){ // Only the five physical input levels are supplied by this model.
   closedInputs=bits; // The simulated coil command cannot set its own feedback.
   for(int i=0;i<count;++i){ // Keep individual input samples separate from transfer decisions.
     clockMs+=DIGITAL_INPUT_SAMPLE_MS;observeTransferInputs(false);assert(sampleLocalDigitalInputs()); // Capture actual debounce history.
     observeTransferInputs(true);sampleRoles(); // Apply configured channels and polarities with the production decoder.
     localIoState.relaySampleMs=clockMs; // Read back the simulated physical bank independently of the requested command.
     for(int k=0;k<8;++k){localIoState.outputPinHigh[k]=((bank^pinError)>>k)&1;localIoState.outputLatchHigh[k]=(bank>>k)&1;} // Preserve any injected disagreement.
     serviceAtsController();assert(!inverterRemoteState.targetOn); // Run the real controller and real paired writer.
   } // End system sample.
 }; // End isolated test driver.
 for(int channel:{2,3}){ // A paired release cannot change the selected Manual level on either physical terminal.
   installedTransferTiming=productionTiming;localIoState=Feedback{};beginAtsController();observe(12,0);
   heldRelay=channel;heldMode=1;bank=tca9554OutputLatch=8|(1U<<(channel-1));localIoState.outputRequestedHigh[channel-1]=true;
   assert(writeContactorPair(Src::OFF)&&bank==(8|(1U<<(channel-1)))&&localIoState.outputRequestedHigh[channel-1]);
   observe(12,0);assert(bank==(8|(1U<<(channel-1)))&&!atsState.fault);
   heldMode=0;relayOverrides.contactorReturned=true;observe(15,0);assert(bank==8&&!atsState.fault);
 }
 heldRelay=0;localIoState=Feedback{};beginAtsController();observe(12,0);
 assert(selectSource("source-b").accepted);observe(48,2);observe(6,2|4|linePowerContact);assert(driven==Src::LINE_POWER&&!atsState.fault);
 heldRelay=2;heldMode=-1;observe(10,2|4|linePowerContact);assert(driven==Src::LINE_POWER&&!atsState.fault); // Preserve healthy Auto while its peer is held Off.
 observe(6,4|linePowerContact);assert(driven==Src::OFF&&heldMode==-1&&!atsState.fault); // Source loss still withdraws the automatic coil.
 observe(6,0);heldRelay=heldMode=0;relayOverrides.contactorReturned=true;observe(14,0);assert(!atsState.fault);
 heldRelay=8;heldMode=-1;assert(transferChargerReleased(true)); // A measured Manual Off is an actual release.
 heldMode=1;localIoState.outputRequestedHigh[7]=localIoState.outputPinHigh[7]=localIoState.outputLatchHigh[7]=true;
 const int stopsBefore=chargerStops;assert(!transferChargerReleased(true)&&chargerStops==stopsBefore); // A held On cannot be stopped or treated as released.
 heldRelay=heldMode=0;localIoState=Feedback{};beginAtsController();observe(12,0);
 for(const char *choice:{"auto","source-b","source-a","cold-inverter"}){ // These observations always use the unmodified production profile.
   const bool cold=std::string(choice)=="cold-inverter"; // Match the owner's request with both source indications inactive.
   const bool inverter=cold||std::string(choice)=="source-a"; // Check both inverter selections.
   installedTransferTiming=productionTiming;localIoState=Feedback{};beginAtsController(); // Start a separate controller instance for each selection.
   observe(12,0);auto response=selectSource(cold?"source-a":choice); // No source is required to ask for inverter startup.
   if(cold)observe(120,0); // An absent source must never trigger a contactor, even after five seconds.
   assert(driven==Src::OFF); // No selection may bypass startup, qualification or release.
   const bool demand=atsState.pair.inverterRunRequested; // Distinguish remote demand from acceptance of the source request.
   const uint8_t inputs=cold?1:3; // Supply the selected input only after observing startup intent.
   observe(inverter?128:48,inputs); // Wait through debounce, qualification, release and the full both-open period.
   const Src expected=inverter?Src::INVERTER:Src::LINE_POWER; // Auto prefers Line Power with both indications available.
   const bool commanded=driven==expected; // Check the simulated register before returning any contact feedback.
   if(commanded)observe(4,inputs|4|(inverter?inverterContact:linePowerContact)); // Only return a matching position after a paired command.
   const bool delivered=commanded&&atsState.pair.confirmed==expected&&atsState.pair.step==Phase::SUPPLY; // Require the actual controller to recognize supply.
   const bool service=response.accepted&&(!inverter||demand)&&delivered; // Rejection is never evidence of operation.
   printf("RELEASE %s %s accepted=%d demand=%d pickup=%d confirmed=%d reason=%s\n",choice,service?"SIMULATED":"BLOCKED",response.accepted,demand,commanded,delivered,atsState.pair.reason); // Report independent outcomes.
   assert(service); // A release must actually deliver each requested supply on matching simulated hardware.
 } // Never carry synthetic feedback into the fault-injection cases.
 for(bool inverter:{true,false}){ // Exercise each field path independently, with only its own source indicated.
   const Src side=inverter?Src::INVERTER:Src::LINE_POWER; // Compare physical driver selection with the requested source.
   const uint8_t source=inverter?1U:2U,position=inverter?inverterContact:linePowerContact; // Inverter uses DI1 and DI5, Line Power DI2 and DI4.
   for(unsigned evidence:{3U,0U,1U,2U}){ // Supply both feedback signals, neither, position alone or camper AC alone.
     installedTransferTiming=productionTiming;controllerConfig.transfer.keepOffOnRestart=true; // Start a distinct case with saved Off.
     localIoState=Feedback{};beginAtsController();observe(12,0); // Establish released positions before source selection.
     assert(selectSource(inverter?"source-a":"source-b").accepted); // Use the dashboard selection path.
     const uint32_t start=clockMs; // Measure simulated qualification from first availability of the selected input.
     while(driven==Src::OFF&&clockMs-start<8000U)observe(1,source); // Stop at the first request to the simulated output bank.
     assert(driven==side&&(bank&6U)==(inverter?2U:4U)&&!acChargerSourcePermitted()); // Exactly one output, no charger before proof.
     const uint32_t pickup=clockMs; // Measure feedback deadline from the actual driver request.
     const uint8_t levels=source|((evidence&1U)?position:0U)|((evidence&2U)?4U:0U); // Independent stimulus for DI3 and the position contact.
     if(evidence==3U){ // Only matching position and output may sustain the simulated supply.
       observe(5,levels);const uint32_t proved=clockMs; // Let the production debounce qualify the supplied inputs.
       while(clockMs-proved<30000U){ // Check every cycle throughout a 30-second confirmed interval.
         observe(1,levels);assert(!atsState.fault&&atsState.pair.confirmed==side&&driven==side); // Any interruption fails the case.
         assert((bank&6U)==(inverter?2U:4U)&&acChargerSourcePermitted()==!inverter); // Preserve mutual exclusion and Line Power-only charger permission.
       } // End continuous observation.
       assert(selectSource("off").accepted);observe(1,levels); // The position signal trails the stop request.
       assert(driven==Src::OFF&&!acChargerSourcePermitted());observe(10,source); // Simulate normal physical release with source still present.
       assert(atsState.pair.step==Phase::OPEN&&!atsState.fault); // Confirm the return to Off.
       printf("HOST %s matched position and AC, 30 s stable, released to Off, source permission %s\n",inverter?"RO2 DI5":"RO3 DI4",inverter?"off":"linePower"); // Never label fixture output as field evidence.
     }else{ // Missing either signal must never confirm the requested supply.
       while(!atsState.fault&&clockMs-pickup<1500U){ // Stop at the production pickup deadline.
         observe(1,levels);assert(atsState.pair.confirmed==Src::OFF&&!acChargerSourcePermitted()); // Partial feedback cannot authorize charging.
       } // End failure observation.
       assert(atsState.fault&&driven==Src::OFF&&!(bank&6U)&&clockMs-pickup==productionTiming.pickupLimit); // Both requests must drop on time.
       assert(atsState.pair.missedSource==side&&atsState.pair.missedEvidence==evidence); // Keep the diagnosis tied to this attempt.
       printf("HOST %s position=%u AC=%u released at %u ms, no charger\n",inverter?"RO2 DI5":"RO3 DI4",evidence&1U,evidence>>1,clockMs-pickup); // Emit separate evidence for each fault case.
     } // End one feedback combination.
   } // End feedback coverage.
   controllerConfig.transfer.keepOffOnRestart=false; // Leave the subsequent independent fixture in its original state.
 } // End isolated host tests.
 { // Replay the installed sequence with the actual source selector and production timing.
   installedTransferTiming=productionTiming;controllerConfig.transfer.keepOffOnRestart=true; // The card held Off during the observed attempt.
   localIoState=Feedback{};beginAtsController();observe(12,0); // Begin with both position indications and camper AC inactive.
   assert(selectSource("source-a").accepted);observe(128,1); // Inverter AC is present without contact or output proof.
   assert(driven==Src::INVERTER&&!acChargerSourcePermitted()); // Only the inverter driver may be asserted.
   observe(22,1);assert(atsState.fault&&driven==Src::OFF); // The missed pickup must release the paired outputs.
   assert(std::string(atsState.pair.reason)=="Pickup not confirmed"); // Require the specific field failure rather than a generic inhibit.
   observe(12,0);observe(52,2); // Inverter AC clears and Line Power becomes the only available input.
   auto rejected=selectSource("source-b");observe(60,2); // Exercise normal manual Line Power with the same outstanding fault.
   assert(!rejected.accepted&&atsState.fault&&driven==Src::OFF&&!acChargerSourcePermitted()); // No source or charger may silently retry.
   puts("HOST inverter pickup missing, then Line Power only: selection rejected, both drivers and charger off"); // This result is simulated.
   const std::string beforeEdit=transferResetId(); // Preserve the old page token before a real settings-path reinitialization.
   controllerConfig.transfer.keepOffOnRestart=false;applyAtsWiringChange(); // Exercise an edit with a saved Auto preference.
   assert(atsState.fault&&atsState.pair.request==Src::OFF&&driven==Src::OFF&&!transferResetReady()); // Saving a different map cannot retry the pickup.
   assert(!selectSource(beforeEdit,"reset_transfer").accepted);observe(32,2); // No reuse of the prior map or its evidence.
   assert(atsState.fault&&driven==Src::OFF&&!acChargerSourcePermitted()); // Line Power availability must never clear this fault.
   controllerConfig.transfer.keepOffOnRestart=true; // Continue the exact saved Off path below.
   const std::string id=transferResetId();assert(!id.empty()&&transferResetReady()); // The stopped fixture has a full interval of matched feedback.
   auto ack=[&](){return selectSource(id,"reset_transfer");}; // Never send a source selection as a reset.
   assert(selectSource("off").accepted&&atsState.fault&&!selectSource("auto").accepted); // A plain stop cancels demand but keeps the fault.
   assert(!selectSource(id+"stale","reset_transfer").accepted&&atsState.fault); // An old page cannot clear the current trip.
   assert(strstr(atsStatusJson().c_str(),"\"last_missed_pickup\":{\"source\":\"source-a\",\"position_seen\":false,\"output_seen\":false}")); // The owner can inspect the command after it drops.
   const auto original=atsState;atsState.pair.trip(millis(),"Unexpected contactor closed"); // A subsequent fault invalidates the original identity.
   assert(!ack().accepted&&transferResetId()!=id&&!transferResetReady());atsState=original; // Restore the original fixture for independent rejection cases.
   localIoState.outputPinHigh[1]=true;assert(!ack().accepted);localIoState.outputPinHigh[1]=false; // Relay mismatch.
   localIoState.atsPositionB=true;assert(!ack().accepted);localIoState.atsPositionB=false; // Independent position.
   localIoState.camperAcPresent=true;assert(!ack().accepted);localIoState.camperAcPresent=false; // Live output.
   inverterRemoteState.targetOn=true;assert(!ack().accepted);inverterRemoteState.targetOn=false; // No pending inverter target.
   controllerConfig.inverterRemote.automaticSocEnabled=false;controllerConfig.inverterManualMode=1;assert(!ack().accepted); // A retained Manual On could otherwise start.
   controllerConfig.inverterRemote.automaticSocEnabled=true;controllerConfig.inverterManualMode=0; // Return to transfer-owned Auto.
   otaDiagnostics.updateActive=true; // Continue to require real release and durable Off through an upload.
   observe(4,0);observe(8,2);assert(!ack().accepted);observe(26,2); // A source edge restarts the continuous stopped interval.
   controllerConfig.transfer.keepOffOnRestart=false;cardFailure=2;assert(!ack().accepted&&atsState.fault&&atsState.pair.restartSaveFailed); // A late SD failure must not clear the fault.
   cardFailure=3;assert(!ack().accepted&&atsState.fault);cardFailure=0; // Reject stale readings on return from a successful transaction.
   observe(30,2);const auto resetResult=ack();assert(resetResult.accepted&&resetResult.acknowledged&&resetResult.readbackMatched&&resetResult.settingsSaved==1&&!atsState.fault&&atsState.pair.request==Src::OFF&&controllerConfig.transfer.keepOffOnRestart); // Deliberately reset only to saved Off.
   otaDiagnostics.updateActive=false; // The completed reset must remain Off after the session ends.
   assert(!ack().accepted);observe(160,2);assert(driven==Src::OFF&&!atsState.pair.inverterRunRequested&&!acChargerSourcePermitted()); // Replay and input availability cannot restart.
   assert(atsState.pair.missedSource==Src::INVERTER&&atsState.pair.missedEvidence==0); // Preserve the missed pickup until restart or a new failure.
   assert(selectSource("source-b").accepted);observe(38,2);assert(driven==Src::LINE_POWER&&!acChargerSourcePermitted()); // Only a subsequent explicit selection may begin normal qualification.
   observe(4,6|linePowerContact);assert(atsState.pair.confirmed==Src::LINE_POWER&&acChargerSourcePermitted()); // A matching position and AC input/output are still required.
   assert(selectSource("off").accepted);observe(8,2);assert(driven==Src::OFF); // Ensure the fixture stops before reboot.
   puts("HOST deliberate pickup reset: stale, unsafe, replay and save failures rejected, saved Off idle then independent Line Power confirmed"); // Distinguish the host result from physical acceptance.
   localIoState=Feedback{};beginAtsController();observe(12,2); // Independent healthy fixture with the same saved Off and only Line Power present.
   assert(driven==Src::OFF&&selectSource("source-b").accepted);observe(38,2); // A manual Line Power choice must work without inverter AC.
   assert(driven==Src::LINE_POWER&&!acChargerSourcePermitted()); // The driver alone is insufficient evidence of a supply.
   observe(4,2|linePowerContact);assert(!acChargerSourcePermitted()&&atsState.pair.confirmed==Src::OFF); // DI2 and DI4 without output AC cannot qualify.
   observe(4,6|linePowerContact);assert(atsState.pair.confirmed==Src::LINE_POWER&&acChargerSourcePermitted()); // DI2, DI4 and DI3 together permit the source side of charging.
   puts("HOST healthy Line Power only: requested, contact proved, output proved, source permission true"); // Battery permission is evaluated independently.
   controllerConfig.transfer.keepOffOnRestart=false; // Preserve the next independent fixture's startup policy.
 } // No live output or controller state was accessed.
 for(bool inverterFirst:{false,true}){ // Both selections run on the same service profile.
   installedTransferTiming=deadline;localIoState=Feedback{};beginAtsController(); // Simulated operating equipment, separate from the actual timing record.
   assert(atsState.pair.request==Src::AUTO&&driven==Src::OFF); // Startup requests the policy before applying any outputs.
   assert(selectSource("off").accepted);observe(72,3); // Choose Off while both inputs are available.
   assert(driven==Src::OFF&&atsState.pair.request==Src::OFF&&atsState.pair.step==Phase::OPEN); // Auto cannot override an explicit stop.
   auto selection=selectSource(inverterFirst?"source-a":"source-b");assert(selection.accepted&&selection.acknowledged&&driven==Src::OFF); // The handler never operates a coil directly.
   assert(atsState.pair.inverterRunRequested==inverterFirst);
   if(inverterFirst){
     observe(120,0);assert(driven==Src::OFF&&atsState.pair.step==Phase::OPEN); // Neither source present for six seconds.
     inverterRemoteState.targetOn=true;assert(strstr(atsStatusJson().c_str(),"\"inverter_starting\":true")); // The policy has started the remote.
     inverterRemoteState.feedbackFailureNotified=true;assert(strstr(atsStatusJson().c_str(),"\"inverter_start_timeout\":true"));
     inverterRemoteState.targetOn=inverterRemoteState.feedbackFailureNotified=false;
     observe(6,1);assert(strstr(atsStatusJson().c_str(),"\"inverter_starting\":true")); // The same status covers qualification.
     observe(94,1);assert(driven==Src::OFF&&strstr(atsStatusJson().c_str(),"\"inverter_starting\":true")); // The check still runs without showing a timer.
     observe(18,1);
   }else observe(46,3);
   assert(driven==(inverterFirst?Src::INVERTER:Src::LINE_POWER)&&atsState.pair.confirmed==Src::OFF);
   observe(4,7|(inverterFirst?inverterContact:linePowerContact));assert(atsState.pair.confirmed==driven); // Only matching contact plus output can identify the new supply.
   puts(atsStatusJson().c_str()); // Emit the complete supplied-source response for the JSON decoder.
   assert(selectSource("off").accepted);observe(2,7|(inverterFirst?inverterContact:linePowerContact));assert(driven==Src::OFF); // Stop the commanded side.
   puts(atsStatusJson().c_str()); // Demonstrate that Off is reported before the contact signal clears.
   observe(10,3);assert(atsState.pair.step==Phase::OPEN); // Verify the normal release path.
   assert(selectSource("auto").accepted);observe(46,3);assert(driven==Src::LINE_POWER); // Return to automatic source preference.
   observe(4,7|linePowerContact);assert(atsState.pair.confirmed==Src::LINE_POWER); // Establish actual fixture delivery.
   observe(4,31);assert(atsState.fault&&driven==Src::OFF&&!selectSource("source-a").accepted); // Reject the conflict.
   assert(selectSource("off").accepted);observe(4,3);assert(atsState.fault&&driven==Src::OFF); // Off does not reset a fault.
   localIoState.atsPositionASampleMs-=1600;localIoState.atsPositionBSampleMs-=1600;atsState.outputSampleMs-=1600; // Age the three observations without changing the service cadence.
   puts(atsStatusJson().c_str()); // The reported contact and output fields must expire independently of the phase.
   controllerConfig.transfer.keepOffOnRestart=false; // The next independent installation uses a card without a saved stop.
 } // No hardware is involved.
 { // Reboot with Line Power already present and a saved Off before a single uninterrupted automatic round trip.
   installedTransferTiming=productionTiming;controllerConfig.transfer.keepOffOnRestart=true; // Use the retained release profile and the installed restart setting.
   localIoState=Feedback{};beginAtsController(); // Initialise the actual transfer owner against the simulated output register.
   for(uint8_t levels:{2,0,1,3,2}){ // Replay Line Power, no AC, inverter, both and Line Power again without a user command.
     for(int sample=0;sample<155;++sample){ // Exceed the longest qualification plus the break interval in every case.
       observe(1,levels);assert(atsState.pair.request==Src::OFF&&!atsState.pair.inverterRunRequested); // Saved Off cannot acquire a source or request inverter startup.
       assert(driven==Src::OFF&&!acChargerSourcePermitted()&&!atsState.fault); // Pin readback and charger permission stay off on every observation.
     } // End this source pattern.
   } // End saved Off simulation.
   assert(selectSource("auto").accepted);observe(38,2); // A separate Auto request may qualify Line Power.
   assert(driven==Src::LINE_POWER&&!acChargerSourcePermitted()); // Neither driver selection nor source voltage proves delivered power.
   observe(5,6|linePowerContact);assert(atsState.pair.confirmed==Src::LINE_POWER&&acChargerSourcePermitted()); // DI4 and output feedback establish Line Power delivery.
   observe(5,0);assert(driven==Src::OFF&&!acChargerSourcePermitted()&&!atsState.fault); // Loss of Line Power, output and position must retire Line Power permission.
   observe(90,1);assert(driven==Src::OFF); // DI1 alone is insufficient before the five-second qualification.
   observe(38,1);assert(driven==Src::INVERTER&&!acChargerSourcePermitted()); // The source becomes eligible after settling and the open interval.
   observe(5,5|inverterContact);assert(atsState.pair.confirmed==Src::INVERTER&&!acChargerSourcePermitted()); // DI5 and camper AC prove inverter supply in the fixture.
   observe(18,7|inverterContact);assert(driven==Src::INVERTER); // A short Line Power return cannot interrupt the inverter.
   observe(10,5|inverterContact);assert(driven==Src::INVERTER); // Reject the interrupted qualification without a manual selection.
   observe(27,7|inverterContact);assert(driven==Src::OFF&&!acChargerSourcePermitted()); // A sustained Line Power return first opens the inverter.
   observe(5,3);assert(atsState.pair.step==Phase::DEAD);const auto bothOpen=atsState.pair.since; // Independently remove output voltage and DI5.
   observe(10,3);assert(driven==Src::LINE_POWER&&atsState.pair.since-bothOpen>=productionTiming.openInterval); // Only a full observed break may pick up Line Power.
   observe(5,3|linePowerContact);assert(!acChargerSourcePermitted()); // The position alone must not restart charging.
   observe(5,7|linePowerContact);assert(atsState.pair.confirmed==Src::LINE_POWER&&acChargerSourcePermitted()&&!atsState.fault); // Require DI3 as well as the new DI4.
   assert(selectSource("off").accepted);observe(8,2);assert(driven==Src::OFF&&!acChargerSourcePermitted()); // Finish in verified stopped service.
   assert(selectSource("auto").accepted&&!controllerConfig.transfer.keepOffOnRestart); // Persist Auto without issuing a manual supply request.
   for(bool linePowerAtBoot:{true,false}){ // Reconstruct the transfer controller from that preference with each possible upstream source.
     localIoState=Feedback{};beginAtsController();assert(atsState.pair.request==Src::AUTO&&driven==Src::OFF); // No stored contactor closure at restart.
     observe(12,linePowerAtBoot?2:0);assert(driven==Src::OFF&&!acChargerSourcePermitted()); // Startup must first observe release and AC availability.
     observe(linePowerAtBoot?26:118,linePowerAtBoot?2:1); // Simulate steady Line Power or independent inverter voltage after a delay.
     const Src bootSource=linePowerAtBoot?Src::LINE_POWER:Src::INVERTER; // Auto follows available Line Power before an eligible inverter.
     assert(driven==bootSource&&atsState.pair.confirmed==Src::OFF&&!acChargerSourcePermitted()); // Driver command cannot prove a supply.
     observe(5,linePowerAtBoot?(6|linePowerContact):(5|inverterContact)); // Apply separate DI3 and physical position observations.
     assert(atsState.pair.confirmed==bootSource&&acChargerSourcePermitted()==linePowerAtBoot); // Charging permission follows only observed Line Power.
     assert(selectSource("off").accepted);observe(8,linePowerAtBoot?2:0);assert(driven==Src::OFF); // Finish the simulated restart with both drivers off.
     assert(selectSource("auto").accepted&&!controllerConfig.transfer.keepOffOnRestart); // Restore the saved Auto preference for the next controller.
   } // End the saved Auto restart scenarios.
   puts("HOST saved Auto restart with linePower and with delayed inverter AC passed"); // No actual relay or inverter is being operated.
   puts("HOST saved Off with all source combinations, Auto linePower loss, inverter, interrupted then stable linePower return and charger permission passed"); // Host evidence only.
 } // No equipment was addressed.
 for(bool receiving:{false,true})for(bool inverterFirst:{false,true}){ // Require a complete handoff in both directions.
   otaDiagnostics.updateActive=receiving; // Exercise the same paired transfer in both directions with and without a firmware session.
   Src first=inverterFirst?Src::INVERTER:Src::LINE_POWER,second=inverterFirst?Src::LINE_POWER:Src::INVERTER; // Exercise manual choice and automatic Line Power priority.
   uint8_t a=inverterFirst?inverterContact:linePowerContact,b=inverterFirst?linePowerContact:inverterContact; // These are independently simulated position inputs.
   localIoState=Feedback{};beginAtsController();atsState.pair.request=inverterFirst?first:Src::AUTO; // Start each timed loss case from a clean controller.
   installedTransferTiming={};observe(60,3);assert(driven==Src::OFF&&!atsState.fault); // Check inhibition explicitly without assuming that the production profile is inhibited.
   installedTransferTiming=deadline;observe(inverterFirst?126:46,3);assert(driven==first&&!atsState.fault); // Use the production deadlines and half-second open hold in both directions.
   observe(4,3|a);assert(atsState.pair.confirmed==Src::OFF); // Three stable position samples alone cannot prove power.
   observe(4,7|a);assert(atsState.pair.confirmed==first); // Camper voltage must also settle.
   atsState.pair.request=second;observe(inverterFirst?20:100,7|a);assert(driven==first); // Preserve working power during qualification.
   observe(2,7|a);assert(driven==Src::OFF);const uint32_t releasedAt=clockMs; // Start the simulated command gap.
   observe(4,7);assert(driven==Src::OFF); // Both position relays have dropped but output voltage persists.
   observe(4,3);assert(atsState.pair.step==Phase::DEAD);const uint32_t openAt=atsState.pair.since; // Start the interval at observed release.
   observe(8,3);assert(driven==Src::OFF); // The pair must stay off through the last service pass before the half-second deadline.
   observe(2,3);const uint32_t pickedAt=atsState.pair.since; // Use the actual pickup edge rather than the end of this sampling block.
   assert(driven==second&&atsState.pair.step==Phase::PICKUP&&pickedAt-openAt==500U&&clockMs-pickedAt<DIGITAL_INPUT_SAMPLE_MS*2); // No early or late pickup even after simulated scheduling skew.
   observe(4,7|b);assert(atsState.pair.confirmed==second&&!atsState.fault); // Require mechanically independent feedback for the new side.
   printf("HOST %s: release proof %u ms, open hold %u ms, commands off %u ms, new supply proof %u ms after pickup\n",inverterFirst?"inverter to linePower":"linePower to inverter",openAt-releasedAt,pickedAt-openAt,pickedAt-releasedAt,clockMs-pickedAt); // These are fixture readings only.
 } // End paired transfer integration.
 otaDiagnostics.updateActive=false; // A cancelled upload does not affect the next transfer.
 for(int fault=0;fault<4;++fault){ // Test interlock refusal, swapped feedback, both contacts and a faulty driver.
   localIoState=Feedback{};beginAtsController();observe(50,3);assert(driven==Src::LINE_POWER); // Both sources present with neither contact indicated.
   pinError=fault==3?4:0;observe(22,fault==1?(7|inverterContact):fault==2?31:3); // A blocked coil never moves. A wiring mismatch returns the wrong side.
   assert(atsState.fault&&driven==Src::OFF&&atsState.pair.confirmed==Src::OFF); // All four failures must remove both requests.
   assert(!selectSource(transferResetId(),"reset_transfer").accepted&&atsState.fault); // The driver or the inverter input is still active.
   pinError=0;observe(20,3);assert(atsState.fault&&driven==Src::OFF); // Releasing the interlock must never cause an automatic retry.
   observe(32,2);const String token=transferResetId();if(!transferResetReady())fprintf(stderr,"fault=%d issue=%s\n",fault,transferResetIssue());assert(token.length()&&transferResetReady()); // Release inputs settle with the Line Power source still present.
   assert(selectSource(token,"reset_transfer").accepted&&!atsState.fault&&atsState.pair.request==Src::OFF); // One control recovers each resolved fault to Off.
   observe(50,2);assert(driven==Src::OFF&&!acChargerSourcePermitted()&&!selectSource(token,"reset_transfer").accepted); // Never replay or pick up automatically.
   controllerConfig.transfer.keepOffOnRestart=false; // The next independent Auto fixture starts from its own preference.
 } // End injected failures.
 for(int scenario:{0,1,2}){ // Exercise the original disabled and enabled scenarios plus a new appliance step.
   const bool enabled=scenario!=0; // The third scenario begins with the AC charger running.
   controllerConfig.transfer.keepOffOnRestart=false;controllerConfig.acChargerOutputChannel=8;
   controllerConfig.chargeCurrentLimit.line.fullDrawA=6;linePowerControl=LinePowerControl{};
   localIoState=Feedback{};beginAtsController();observe(50,2);observe(8,6|linePowerContact);
   assert(atsState.pair.confirmed==Src::LINE_POWER&&acChargerSourcePermitted());
   auto readCurrent=[&](float amps){
     acMeter.connected=true;acMeter.lastResponseMs=clockMs;
     acMeter.voltageV={120,true,clockMs};acMeter.currentA={amps,true,clockMs};
     observe(2,6|linePowerContact);
   };
   readCurrent(2);assert(acChargerCapacityPermitted());
   localIoState.outputRequestedHigh[7]=localIoState.outputLatchHigh[7]=enabled;chargerStops=0;
   if(scenario==2){ // Exercise the real automatic output and first high reply between two 100 ms transfer ticks.
     controllerConfig.chargeCurrentLimit.line.reserveA=0;controllerConfig.chargeCurrentLimit.line.fullDrawA=14.6f; // Match the final design.
     acMeter.lastResponseMs=++clockMs;acMeter.currentA={14.6f+200.0f/120.0f,true,clockMs};acMeter.voltageV={120,true,clockMs}; // Any outlet can add the same load.
     serviceAtsController();assert(chargerStops>0&&!localIoState.outputRequestedHigh[7]&&!atsState.fault&&driven==Src::LINE_POWER); // The first control pass requests release and keeps the camper supplied.
     controllerConfig.chargeCurrentLimit.line.reserveA=1;controllerConfig.chargeCurrentLimit.line.fullDrawA=6; // Restore the original independent overload exercise.
   } // Both enabled and disabled paths still have to trip on sustained overload.
   readCurrent(18);assert(!atsState.fault&&!acChargerCapacityPermitted());
   if(enabled)assert(chargerStops>0&&!localIoState.outputRequestedHigh[7]);
   observe(18,6|linePowerContact);assert(!atsState.fault);
   readCurrent(17);observe(18,6|linePowerContact);assert(!atsState.fault);
   const int before=chargerStops;readCurrent(16);
   assert(atsState.fault&&driven==Src::OFF&&linePowerControl.tripped&&chargerStops>before&&cardLineTrip()==1);
   assert(linePowerControl.opening==LinePowerControl::Opening::REQUESTED&&!transferResetReady());
   assert(!selectSource("auto").accepted&&!selectSource("source-a").accepted);
   if(enabled){
     observe(50,6|linePowerContact);
     assert(linePowerControl.opening==LinePowerControl::Opening::FAILED&&!transferResetReady());
   }
   acMeter.connected=false;observe(40,2);
   assert(atsState.fault&&linePowerControl.opening==LinePowerControl::Opening::OPEN&&transferResetReady());
   linePowerControl=LinePowerControl{};loadLineOverload();beginAtsController();observe(40,2);
   assert(linePowerControl.tripped&&atsState.fault&&driven==Src::OFF);
   assert(selectSource(transferResetId(),"reset_transfer").accepted&&cardLineTrip()==0);
   observe(60,2);assert(!linePowerControl.tripped&&!atsState.fault&&driven==Src::OFF&&!acChargerCapacityPermitted());
 }
 puts("HOST Line Power overload with charger on and off, explicit shed, release failure, saved trip, reboot and reset to Off");
 puts("SIMULATION: sampled input to relay register, two directions and four injected faults");
 puts("SIMULATION: dual contactors both directions, qualification, lock, loss, bounce, SSR gating and timeouts");
 puts("SIMULATION: legacy ATS no-power, timeout, no-repeat, source-change, position, missing meter, release failure, raw override, B-return and Storage sequences");
}
'''
        with tempfile.TemporaryDirectory(prefix='solstice-final-ats-') as temp:
            source, binary = Path(temp)/'ats.cpp', Path(temp)/'ats.exe'
            source.write_text(harness.replace('/sdcard/private', '.'), encoding='utf-8')  # Use the same file operations in the test directory.
            compiled = subprocess.run([compiler, '-std=c++17', str(source), '-o', str(binary)], capture_output=True, text=True)
            self.assertEqual(compiled.returncode, 0, compiled.stderr[-7000:])
            result = subprocess.run([str(binary)], cwd=temp, capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            import json
            samples = [json.loads(line) for line in result.stdout.splitlines() if line.startswith('{')]  # Parse the wire response without tolerating malformed separators.
            self.assertEqual(len(samples), 6)
            for i, source in enumerate(('source-b', 'source-a')):
                supplied, stop, stale = samples[i*3:i*3+3]
                self.assertEqual((supplied['position_a_di'], supplied['position_b_di']), (5, 4))  # Verify the on-wire roles as well as physical input decoding.
                self.assertEqual((supplied['requested'], supplied['effective'], supplied['confirmed']), (source, source, source))
                self.assertEqual((stop['requested'], stop['off_supported'], stop['inverter_command'], stop['line_power_command']), ('off', True, False, False))
                self.assertTrue(stop['output_ac_valid'])  # Dropping a request is different from observing the voltage disappear.
                self.assertTrue(all(stale[name] is None for name in ('position_a','position_b','contact_a','contact_b','output_ac_valid')))
            print('\n'.join(line for line in result.stdout.splitlines() if not line.startswith('{')))
            release = [line for line in result.stdout.splitlines() if line.startswith('RELEASE ')]  # Separate service observations from injected test states.
            self.assertEqual([line.split()[1] for line in release], ['auto', 'source-b', 'source-a', 'cold-inverter'])  # No missing entry point.
            with self.subTest(profile='unchanged release', workflow='source selection and delivery'):
                blocked = [line.split()[1] for line in release if ' BLOCKED ' in line]  # Explain which requests cannot reach service.
                self.assertFalse(blocked, 'Unchanged release cannot deliver ' + ', '.join(blocked))  # Report a failed service result even if every injected scenario worked.



class DecemberControlRecovery(unittest.TestCase):
    def test_external_charger_cutoff_and_verified_recovery(self):
        import json
        source=(ROOT/'JBD_BMS.ino').read_text(encoding='utf-8-sig')
        session_policy_start=source.index('  struct PackChargeGuard {')
        session_policy_end=source.index('  PackChargeGuard packGuard{*this};',session_policy_start)
        policy=source[session_policy_start:session_policy_end]
        manual=source[source.index('bool requestJbdFets('):source.index('void recordJbdHeaterPreconditionFailure')]
        control=read('State_Control.ino')
        latch=control[control.index('bool batteryChargeProtectionLatched()'):control.index('\n',control.index('bool batteryChargeProtectionLatched()'))]
        protection=control[control.index('static bool isChargeProtectionActive('):control.index('static void serviceBalancePolicy()')]
        reset=control[control.index('bool acknowledgeSafetyLatch('):control.index('static String controlJsonField')]
        self.assertIn('!packGuard.cellsPermitCharge()',manual)  # Manual enables must use the scoped session guard.
        self.assertIn('owner.jbdDisconnectEpoch',policy)  # The guard must bind evidence to its owning JBD session.
        self.assertIn('const char *block = packGuard.releaseReason()',manual)  # Manual restore must share the guard policy.
        record=json.loads((ROOT/'Documents/Commissioning Evidence/2026-12/battery-peak-20261215.json').read_text())
        samples=','.join(str(r['battery_voltage']) for _,r in sorted(record['extended'].items()))
        case=r'''
#include <atomic> // Simulate transport generation.
#include <cassert> // Require each transition.
#include <cstdint> // Match the target clock.
#include <cstring> // Keep the real identity check.
#include <cmath> // Use production rounding.
#include <string> // Preserve the actual reset and manual command messages.
#include <cstddef> // Supply size_t to the scoped session fixture.
#include <climits> // Match the invalid-cell sentinel.
#include <new> // Recreate one scoped guard between independent cases.
using String=std::string; // Support only the String operations exercised by these functions.
using std::isfinite; // Reject invalid voltages.
constexpr uint32_t CONTROLLER_STALE_MS=12000,BATTERY_STALE_MS=15000; // Record the installed freshness bounds.
void delay(uint32_t duration); // Declare the simulated clock before the pack methods.
uint32_t tick=100000; // Control time explicitly.
uint32_t millis(){return tick;} // Never wait on a wall clock.
std::atomic<uint32_t> jbdDisconnectEpoch{0}; // Interrupt a confirmed stop with a new session.
bool identity=true,jbdConnectionRefreshRequested=false,jbdHeatTestMustStop=false; // No competing commands.
unsigned controllerCount=1,stops=0,resumes=0; // Count transmitted decisions.
bool chargeProtectionLatched=false,lowTemperatureInhibit=false;bool &blocked=chargeProtectionLatched; // Exercise independent real control holds.
String safetyReason; // Capture acknowledgement status without changing outputs.
constexpr uint16_t JBD_CHARGE_BLOCK_FLAGS=0x2D35; // Match the native charge-protection mask.
void logEvent(const char*,const char*,const String&){} // No card access.
struct Reading{float value=13;bool ok=true;bool fresh(uint32_t)const{return ok;}}; // Independent voltage samples.
struct Terminal{bool enabled=true;Reading batteryVoltageV;}controllers[2]; // Model charger-side telemetry.
struct Limits{bool enabled=true;int resumeCv=1350,pauseCv=1420;bool valid() const{return true;}}; // Settings read back from the controller.
struct Config{Limits chargeVoltage;}controllerConfig; // Use the current installation window.
struct BatteryState{char hardwareId[32]="verified";unsigned softwareVersion=98,protectionFlags=0;uint32_t jbdSampleMs=1;bool jbdConnected=true,hardwareIdLive=true,hardwareIdKnown=true; // Bind telemetry to the scoped identity.
 bool chargeFet=true,dischargeFet=true;Reading jbdVoltageV;size_t cellCount=4;unsigned cellMv[4]={3300,3300,3300,3300}; // Keep discharge independent.
 bool jbdFresh(){return jbdVoltageV.ok;} // Bind reset eligibility to the same simulated basic reading.
 bool validCells=true;bool cellsFresh(){return validCells;}bool temperaturesFresh(){return true;}float minimumTemperatureC(){return 9;}float maximumTemperatureC(){return 17;} // Meet release checks.
}batteryState; // Detached battery.
bool requestedChargeOn=false; // Supply independent readback only to an explicit manual command.
''' + latch + '\n' + protection + reset + r'''
struct JbdSession { // Keep every guard and control identity inside one configured pack session.
 BatteryState &batteryState;std::atomic<uint32_t> &jbdDisconnectEpoch;char deviceId[32]="house";char jbdHardwareId[32]="verified";uint8_t jbdSoftwareVersion=98; // Bind the owner record.
 bool jbdConnectionRefreshRequested=false;uint32_t nextJbdQueryMs=0,lastJbdControlMs=0;bool jbdCellQueryNext=false; // Match the session command fields.
 uint8_t jbdControlRegister=0xFB,jbdControlStatus=0;bool jbdControlResponse=false;uint32_t jbdControlResponseMs=0; // Keep replies on this session.
 uint8_t jbdHeatTestPhase=0;bool jbdHeatTestMustStop=false; // Preserve diagnostic ownership guards.
 static constexpr char VERIFIED_JBD_HARDWARE_ID[]="verified"; // Match the scoped commissioned identity.
 explicit JbdSession(BatteryState &state):batteryState(state),jbdDisconnectEpoch(::jbdDisconnectEpoch){} // Bind one live pack.
 bool jbdConsoleIdentityReady(){return identity&&!jbdConnectionRefreshRequested&&batteryState.jbdConnected&&batteryState.jbdFresh()&&batteryState.hardwareIdLive&&batteryState.hardwareIdKnown&&!strcmp(batteryState.hardwareId,jbdHardwareId)&&batteryState.softwareVersion==jbdSoftwareVersion;} // Require this session's live identity tuple.
 bool jbdTimedHeaterBusy(){return false;}bool jbdConsoleBusy(){return false;} // Isolate the charge owner.
 bool sendJbdPayload(int action,int reg,const uint8_t *p,size_t n){ // No actual BLE write.
  assert(action==0x5A&&reg==0xFB&&n==2&&p[0]==1&&p[1]<=1); // Only the charge selector is permitted.
  requestedChargeOn=!p[1];if(p[1])++stops;else ++resumes;return true; // Record requests without generating an implicit reply.
 }
 bool waitJbdResponse(int reg,uint32_t timeout,uint8_t &status){assert(reg==0xFB&&timeout==1500);status=0;return true;} // A transport acknowledgement is distinct from the next sample.
 void serviceJbdBms(){++tick;batteryState.jbdSampleMs=tick;batteryState.chargeFet=requestedChargeOn;if(requestedChargeOn)batteryState.protectionFlags&=~0x1000U;} // Simulate a fresh matching charge-only readback.
''' + policy + r'''
  PackChargeGuard packGuard{*this}; // Keep the actual nested guard scoped to this session.
''' + manual + r'''
}; // End the synthetic single-pack JbdSession.
void delay(uint32_t duration){tick+=duration;} // Keep any retry loop bounded without sleeping.
int main(){ // Replay the historical voltage, then the observed switch feedback separately.
 JbdSession house(batteryState);BatteryState auxiliaryState;JbdSession auxiliary(auxiliaryState);strcpy(auxiliary.deviceId,"auxiliary");assert(strcmp(house.deviceId,auxiliary.deviceId)!=0&&(&house.packGuard.owner!=&auxiliary.packGuard.owner));auto &g=house.packGuard;JbdSession::PackChargeGuard heat(house);assert(!heat.chargeSwitch(false,true,4096)); // Capture the first idle charge stop in the scoped session.
 assert(!heat.chargeSwitch(true,true,4096)&&heat.rawChargeOn&&heat.chargeLocked); // Replay the measured 7.79 A pulse.
 assert(!heat.chargeSwitch(false,true,4096)&&!heat.owned); // A previously locked pack never grants automatic authority.
 assert(heat.chargeSwitch(true,true,0)&&!heat.chargeLocked); // The manual unlock clears the software lock.
 heat.expectLock=true;assert(!heat.chargeSwitch(true,true,4096));heat.expectLock=false; // A new lock can confirm a charge-only stop under load.
 heat.owned=true;heat.expectLock=true;++jbdDisconnectEpoch;assert(heat.chargeSwitch(true,true,4096)); // The first callback invalidates only its own evidence.
 assert(heat.owned&&!heat.chargeLocked);heat.observeSession(jbdDisconnectEpoch);assert(!heat.owned&&!heat.expectLock); // Only control discards command ownership.
 jbdDisconnectEpoch=0; // Never carry an unlock permit across a reconnect.
 assert(heat.chargeSwitch(true,false,4096)); // A discharge stop is independent.
 auto step=[&](float v){tick+=2000;batteryState.jbdSampleMs=tick;batteryState.jbdVoltageV.value=v;g.service();}; // Poll in two-second steps.
 auto ack=[&](bool on){house.jbdControlResponse=true;house.jbdControlResponseMs=tick;g.service();assert(g.pending);batteryState.chargeFet=on;step(13.4f);}; // Reply and independent later report.
 step(14.60f);assert(!stops);identity=false;step(14.87f);assert(!stops);identity=true; // An unconfirmed identity cannot receive a write.
 double trace[]={SAMPLES};for(double v:trace){step(v);if(v>14.60){assert(g.pending&&stops==1);break;}assert(!stops);} // First high reading only.
 ack(false);assert(g.owned&&g.holding&&!g.pending&&g.verifiedStops==1); // Require actual reported charge Off.
 batteryState.protectionFlags=0x1001;for(int i=0;i<21;++i)step(13.34f);assert(!resumes); // A software lock never suppresses a real fault.
 batteryState.protectionFlags=0x1000;batteryState.chargeFet=g.chargeSwitch(false,true,4096); // Reproduce the BMS response to the verified charge stop.
 controllers[0].batteryVoltageV.value=14.87f;for(int i=0;i<25;++i)step(13.4f);assert(!resumes); // Manual charger remains connected.
 controllers[0].batteryVoltageV.value=13.4f;controllers[0].batteryVoltageV.ok=false;for(int i=0;i<20;++i)step(13.4f);assert(!resumes); // External evidence missing.
 controllerCount=2;controllers[1].batteryVoltageV.value=14.5f;for(int i=0;i<20;++i)step(13.4f);assert(!resumes); // A high second terminal vetoes release after a stale first peer.
 controllers[1].batteryVoltageV.ok=false; // Reproduce the unavailable ProStar alongside a healthy peer.
 controllers[0].batteryVoltageV.ok=true;for(int i=0;i<14;++i)step(13.4f);blocked=true;step(13.4f);blocked=false; // Another control hold resets time.
 for(int i=0;i<15;++i){batteryState.chargeFet=g.chargeSwitch(i%4!=0,true,4096);step(13.5f);assert(g.owned);}assert(!resumes);step(13.5f);assert(resumes==1&&g.pending);batteryState.protectionFlags=0;ack(true);assert(!g.holding&&g.verifiedResumes==1); // Only a continuous low interval releases.
 batteryState.chargeFet=false;step(14.87f);for(int i=0;i<20;++i)step(13.2f);assert(stops==1&&resumes==1); // Manual stop has no automatic release.
 batteryState.chargeFet=true;step(14.61f);ack(false);++jbdDisconnectEpoch;for(int i=0;i<20;++i)step(13.2f);assert(!g.owned&&resumes==1); // Link loss revokes ownership.
 batteryState.chargeFet=true;step(14.87f);for(int i=0;i<4;++i)step(14.87f);assert(stops==3&&g.failures==1);step(14.87f);assert(stops==4); // Missing acknowledgement retries at ten seconds.
 batteryState.dischargeFet=false;ack(false);assert(!g.owned);for(int i=0;i<20;++i)step(13.2f);assert(resumes==1); // Mismatched discharge never grants recovery.
 g.~PackChargeGuard();new(&g) JbdSession::PackChargeGuard(house);batteryState=BatteryState{};stops=resumes=0; // Begin a fresh session after exercising pack-only failures.
 batteryState.cellMv[2]=3649;step(14.19f);assert(!stops&&g.cellsPermitCharge()); // The first group just below the limit is valid.
 batteryState.cellMv[2]=3650;batteryState.validCells=false;step(14.19f);assert(!stops&&!g.cellsPermitCharge()); // Never trust a stale high sample.
 batteryState.validCells=true;batteryState.cellCount=3;step(14.19f);assert(!stops&&!g.cellsPermitCharge()); // Reject an incomplete frame.
 batteryState.cellCount=4;batteryState.cellMv[0]=0;step(14.19f);assert(!stops&&!g.cellsPermitCharge()); // An empty reading cannot authorize charging.
 batteryState.cellMv[0]=3513;identity=false;step(14.19f);assert(!stops);identity=true; // Keep writes pinned to the commissioned BMS.
 for(int i=0;i<4;i++){ // A high group in any position can reach the limit before the pack does.
  for(auto &mv:batteryState.cellMv)mv=3510; // Construct a measured total of 14.18 or 14.19 volts.
  batteryState.cellMv[i]=3650+i%2*10;step(14.18f+i%2*.01f); // Cover both equality and overshoot.
  assert(!g.cellsPermitCharge()&&g.pending&&g.holding&&stops==unsigned(i+1)); // The independent stop cannot wait for normal pause.
  ack(false);assert(g.owned&&g.holding&&batteryState.dischargeFet); // Require a subsequent switch read without losing discharge.
  for(int j=0;j<18;++j)step(13.4f);assert(resumes==unsigned(i)); // A high group vetoes restart even after pack recovery.
  for(auto &mv:batteryState.cellMv)mv=3350; // Return to a balanced 13.4 V.
  for(int j=0;j<14;++j)step(13.4f);batteryState.validCells=false;step(13.4f); // One stale frame resets the recovery interval.
  batteryState.validCells=true;for(int j=0;j<15;++j)step(13.4f);assert(resumes==unsigned(i)); // Twenty-eight seconds is insufficient.
  step(13.4f);assert(g.pending&&resumes==unsigned(i+1));ack(true);assert(!g.holding&&batteryState.dischargeFet); // Thirty seconds plus readback.
 }
 batteryState.validCells=false;step(14.61f);assert(stops==5&&g.pending);ack(false); // Losing the cell report must never mask a high pack.
 for(int i=0;i<20;++i)step(13.4f);assert(resumes==4); // Keep the charge FET off through missing cell data.
 batteryState.validCells=true;for(int i=0;i<16;++i)step(13.4f);assert(g.pending&&g.releasing); // Begin a qualified recovery.
 batteryState.cellMv[3]=3650;step(14.18f);assert(!g.owned&&g.holding&&!g.pending); // A high group cancels the pending release.
 batteryState.chargeFet=true;step(14.18f);assert(stops==6&&g.pending&&!g.releasing); // Stop a late switch-on immediately.

 g.~PackChargeGuard();new(&g) JbdSession::PackChargeGuard(house);batteryState=BatteryState{};controllerCount=1;controllers[0]=Terminal{};controllers[0].batteryVoltageV.value=13.2f; // Begin the actual reset-to-manual-restore path.
 chargeProtectionLatched=true;batteryState.chargeFet=false;batteryState.protectionFlags=0x1000;const auto beforeStops=stops,beforeResumes=resumes;String message; // Reproduce the circular dependency with only the software lock.
 assert(g.releaseReason()!=nullptr&&!house.requestJbdFets(true,true,message)&&resumes==beforeResumes); // A real control latch still blocks charge restore before reset.
 batteryState.jbdVoltageV.ok=false;assert(!acknowledgeSafetyLatch(message)&&chargeProtectionLatched);batteryState.jbdVoltageV.ok=true; // Stale readings cannot clear the latch.
 batteryState.protectionFlags=1;assert(!acknowledgeSafetyLatch(message)&&chargeProtectionLatched);batteryState.protectionFlags=0x1000; // Native charge faults remain independent.
 assert(acknowledgeSafetyLatch(message)&&!chargeProtectionLatched&&!batteryState.chargeFet&&batteryState.dischargeFet); // Reset works while charge is Off and changes neither FET.
 assert(stops==beforeStops&&resumes==beforeResumes); // Acknowledgement itself never transmits a command.
 lowTemperatureInhibit=true;assert(g.releaseReason()!=nullptr&&!house.requestJbdFets(true,true,message));lowTemperatureInhibit=false; // Independent low-temperature recovery cannot be bypassed.
 step(13.4f);assert(!house.requestJbdFets(true,true,message)&&resumes==beforeResumes); // Reset does not skip the thirty-second qualification.
 for(int i=0;i<15;++i)step(13.4f);assert(g.releaseReady()&&!g.owned&&resumes==beforeResumes); // Fresh safe samples accumulate without adopting or automatically undoing a manual stop.
 assert(house.requestJbdFets(true,true,message)&&batteryState.chargeFet&&batteryState.dischargeFet&&resumes==beforeResumes+1); // The deliberate charge-only restore now completes through the actual command and readback path.
 assert(stops==beforeStops); // Reset and restore never send a stop or touch discharge.
} // End simulated replay.
'''.replace('SAMPLES',samples)
        with tempfile.TemporaryDirectory() as folder:
            cpp=Path(folder)/'charge_limit.cpp'
            cpp.write_text(case,encoding='utf8')
            subprocess.run([shutil.which('g++'),'-std=c++17',str(cpp),'-o',str(cpp.with_suffix('.exe'))],check=True)
            subprocess.run([str(cpp.with_suffix('.exe'))],check=True)

    def test_cold_clearance_restarts_after_stale_gap(self):
        control = read('State_Control.ino')
        engine = control[control.index('void serviceControlEngine()'):control.index('void serviceCamperDcLoadsPolicy()')]
        clear_ms = int(re.search(r'LOW_TEMPERATURE_CLEAR_MS = (\d+)', control).group(1))
        self.assertEqual(clear_ms, 60000)
        self.assertIn('if (!batteryState.jbdFresh()) lowTemperatureClearSinceMs = 0;', engine)
        self.assertIn('if (millis() - lowTemperatureClearSinceMs >= LOW_TEMPERATURE_CLEAR_MS)', engine)

        def cold_pass(now_ms, fresh, flags, inhibited, since_ms):
            # Mirror the production low-temperature branch without compiling or touching hardware.
            if not fresh:
                since_ms = 0
            if fresh:
                if flags & 0x0020:
                    inhibited, since_ms = True, 0
                elif inhibited:
                    if not since_ms:
                        since_ms = now_ms
                    if now_ms - since_ms >= clear_ms:
                        inhibited = False
            return inhibited, since_ms

        inhibited, since = cold_pass(1000, True, 0x0020, False, 0)
        self.assertTrue(inhibited)
        inhibited, since = cold_pass(30000, True, 0, inhibited, since)
        self.assertTrue(inhibited)
        inhibited, since = cold_pass(30001, False, 0, inhibited, since)
        self.assertTrue(inhibited)
        self.assertEqual(since, 0)
        inhibited, since = cold_pass(30002, True, 0, inhibited, since)
        self.assertTrue(inhibited)
        inhibited, since = cold_pass(90001, True, 0, inhibited, since)
        self.assertTrue(inhibited)
        inhibited, since = cold_pass(90002, True, 0, inhibited, since)
        self.assertFalse(inhibited)

    def test_charger_save_blocks_uncommitted_release(self):
        main = read("Firmware.ino")
        code = read("State_Control.ino")
        selection = main[main.index("struct ChargerSelection {"):main.index("/* Secret-free Wi-Fi lifecycle")]
        save = code[code.index("static bool saveChargerChoice("):code.index("ControlResult submitControlCommand(",code.index("static bool saveChargerChoice("))]
        fixture = r'''
#include <cassert> // Execute real state transitions.
#include <cstdint> // Match the firmware mode representation.
#include <cstring> // Match device identifiers.
#include <string> // Provide the captured messages.
#include <vector> // Force the registry to move during a transaction.
using String=std::string; // Only length and assignment are required.
struct ModularDeviceRecord {bool used=true,enabled=true;char id[24]="one";int8_t controlMode=-1;}; // Match the real permission fields.
std::vector<ModularDeviceRecord> modularDevices(2); // The second device must never change.
bool configurationLoadCompleted=true,registryLastWriteOk=true,configurationSaveAttempted=false; // Start with a verified card.
String configurationSaveFailure; // Capture the returned error.
void strlcpy(char *a,const char *b,size_t n){assert(strlen(b)<n);strcpy(a,b);} // Check bounded IDs.
const auto *findModularDevice(const char *id){for(auto &d:modularDevices)if(d.used&&!strcmp(d.id,id))return &d;return (ModularDeviceRecord*)nullptr;} // Find by identity.
bool settingsHasUnifiedGeneration(){return true;} // Use the current card route.
bool saveConfiguration(){assert(modularDevices.front().controlMode==-1);return false;} // A stop must precede even a failed write.
''' + selection + r'''
int outcome=0; // Simulate failure, success and a conflicting change.
bool saveChargerSelectionToCard(const ChargerSelection &choice,String &error){ // The caller has released the control lock here.
  auto copy=modularDevices;assert(choice.stage(copy)&&copy.front().controlMode==0); // Only the detached candidate allows automatic operation.
  assert(modularDevices.front().controlMode==-1&&copy.back().controlMode==-1); // Live policy must still see a hold.
  assert(!choice.stage(copy));copy=modularDevices;copy[0].used=false;assert(!choice.stage(copy)); // Reject replaced or removed holds.
  copy=modularDevices;copy[0].enabled=false;assert(!choice.stage(copy)); // Reject a newly disabled device.
  modularDevices.reserve(modularDevices.capacity()+2); // Invalidate captured pointers.
  if(outcome==2)modularDevices[0].enabled=false; // Simulate a concurrent edit after card verification.
  if(!outcome)error="failed";return outcome!=0; // Control applies the result by ID.
} // End card simulation.
''' + save + r'''
int main(){ // Exercise every local and remote charger choice using the common transaction.
  strcpy(modularDevices[1].id,"two"); // Keep another independent hold.
  for(auto id:{"ac_charger","renogy","TriStar60","ProStar40","SmartSolar30"}){ // No real hardware writes.
    auto &device=modularDevices[0];device.enabled=true;strcpy(device.id,id); // Choose the currently tested device.
    outcome=0;assert(!saveChargerChoice(id,0)&&modularDevices.front().controlMode==-1); // Card failed.
    outcome=1;assert(saveChargerChoice(id,0)&&modularDevices.front().controlMode==0); // Retry succeeded.
    assert(!saveChargerChoice(id,-1)&&modularDevices.front().controlMode==-1); // Off remains immediate.
    outcome=2;assert(!saveChargerChoice(id,0)&&modularDevices.front().controlMode==-1); // Stale completion cannot enable.
    assert(modularDevices.back().controlMode==-1); // Other devices retain their selections.
  } // End installed profile matrix.
} // End simulated control checks.
'''
        with tempfile.TemporaryDirectory() as folder:
            cpp=Path(folder)/'hold.cpp'
            cpp.write_text(fixture,encoding='utf8')
            subprocess.run([shutil.which('g++'),'-std=c++17',str(cpp),'-o',str(cpp.with_suffix('.exe'))],check=True)
            subprocess.run([str(cpp.with_suffix('.exe'))],check=True)

    def test_recovery_never_writes_start(self):
        control=read('State_Control.ino')
        release=control[control.index('if (!controller.safetyInhibited ||'):control.index('serviceBatteryHeater();',control.index('if (!controller.safetyInhibited ||'))]
        self.assertNotIn('setInstalledChargerChargeEnabled(',release)
        self.assertIn('controller.safetyInhibited = false',release)
        self.assertIn('if (!batteryState.jbdFresh()) lowTemperatureClearSinceMs = 0',control)

    def test_jbd_current_reports_between_cell_surveys(self):
        src=read("JBD_BMS.ino")
        start=src.index("    if (static_cast<int32_t>(millis() - nextJbdQueryMs) < 0) return;")
        timing=src[start:src.index("  /* JBD documented protocol MOS control",start)]
        convert=src[src.index("      const uint8_t mosStatus = data[20]"):src.index("      batteryState.jbdSocPct.set(")]
        code=r"""
#include <cassert> // Compare register units and poll timing.
#include <cmath> // Allow float rounding at the measurement boundary.
#include <cstdint> // Match the controller's signed and unsigned widths.
uint32_t now=0,nextJbdQueryMs=0,nextJbdIdentityQueryMs=0; // Simulate the monotonic timer.
bool jbdIdentityQueryDue=true,jbdCellQueryNext=false,jbdExtraBasicNext=false,ok=true; // Start with a newly connected pack.
int sent=0;uint32_t millis(){return now;} // Record each request that reaches the wire.
bool sendJbd(int prefix,int reg,int,bool){assert(prefix==0xA5);sent=reg;return ok;} // No control writes allowed.
void step(){ // Use the actual firmware query schedule.
""" + timing + r"""
uint16_t readBe16(const uint8_t *p){return uint16_t(p[0])<<8|p[1];} // Simulate the two wire bytes.
int16_t readBeS16(const uint8_t *p){return int16_t(readBe16(p));} // Preserve negative discharge.
struct Sample{float value;void set(float v){value=v;}}; // Capture only measurements from the production parser.
struct {Sample jbdVoltageV,jbdCurrentA,remainingAh,nominalCapacityAh,jbdPowerW;int16_t jbdCurrentCounts;uint8_t jbdMaPerCount;} batteryState; // Mirror the telemetry fields.
void parse(uint8_t *data){ // Execute the production unit and watt conversion.
""" + convert + r"""
} // End decode.
int main(){ // Exercise initial identity, failure, long service pauses and rollover.
 for(unsigned i=0;i<4301;i++){now=i;sent=0;step();if(sent==5)jbdIdentityQueryDue=false;assert(sent==(i==0?5:(i==300||i==1300||i==2300||i==3300||i==4300)?3:(i==600||i==2600)?4:0));} // One new basic request per second, two seconds per cell set.
 now=8700;ok=false;step();assert(sent==4&&jbdCellQueryNext);ok=true;step();assert(sent==4&&nextJbdQueryMs==9400); // Retain the failed request and never catch up in a burst.
 nextJbdQueryMs=now=0xfffffffeu;step();assert(sent==3&&nextJbdQueryMs==998);now=999;step();assert(sent==3&&nextJbdQueryMs==1299); // Respect modular timer arithmetic.
 uint8_t data[23]={0x05,0x37,0xff,0xbc};parse(data);assert(batteryState.jbdCurrentCounts==-68&&batteryState.jbdMaPerCount==10&&fabs(batteryState.jbdPowerW.value+9.078f)<.001f); // Negative signed sample.
 data[2]=data[3]=0;parse(data);assert(batteryState.jbdPowerW.value==0);data[3]=1;parse(data);assert(batteryState.jbdPowerW.value>.13f); // No dead zone in software.
 data[20]=128;parse(data);assert(batteryState.jbdMaPerCount==100&&fabs(batteryState.jbdPowerW.value-1.335f)<.001f); // Alternate unit.
} // End replay.
"""
        with tempfile.TemporaryDirectory() as tmp:
            binary=Path(tmp)/'battery.exe'
            subprocess.run(['g++','-std=c++17','-x','c++','-','-o',str(binary)],input=code,text=True,check=True)
            subprocess.run([str(binary)],check=True)

    def test_jbd_incomplete_cell_reply_invalidates_previous_pack(self):
        import shutil, subprocess, tempfile
        compiler = shutil.which("g++")
        self.assertIsNotNone(compiler)
        source=read("JBD_BMS.ino")
        self.assertIn("struct JbdSession",source)  # Cell freshness belongs to the configured session, not a global pack.
        self.assertIn("batteryState.cellCount = 0; batteryState.jbdCellSampleMs = 0",source)  # Incomplete replies must retire this session's prior cells.
        begin=source.index("      if (!dataLength || (dataLength & 1)",source.index("  void handleJbdFrame("))
        production_logic=source[begin:source.index("  } else if (reg == 0x05",begin)]
        harness = r"""
#include <cassert> // Require incomplete replies to invalidate old cells.
#include <cstdint> // Match the JBD wire widths.
#include <cstddef> // Supply size_t to the extracted production branch.
constexpr size_t MAX_CELLS=16; // Match the firmware's bounded cell array.
uint32_t clockMs=1000; // Keep sample timestamps deterministic.
uint32_t millis(){return clockMs;} // Supply the production clock.
uint16_t readBe16(const uint8_t *data){return static_cast<uint16_t>(data[0]<<8U|data[1]);} // Decode the JBD big-endian cell value.
struct Battery { size_t cellCount=4; uint8_t reportedCellCount=4; uint16_t cellMv[16]={3300,3301,3302,3303}; uint32_t jbdCellSampleMs=900; } batteryState; // Preserve a previously valid four-cell pack.
uint32_t jbdFirstCellsMs=900; // Preserve the first valid-cell marker.
void applyCellReply(uint8_t dataLength,const uint8_t *data){ // Execute the current 0x04 production branch.
PRODUCTION_LOGIC
}
int main(){
  // A short even reply must clear the old pack instead of exposing a partial sample.
  const uint8_t incomplete[]={0x0c,0xe4,0x0c,0xe5,0x0c,0xe6};
  applyCellReply(sizeof(incomplete),incomplete);
  assert(batteryState.cellCount==0 && batteryState.jbdCellSampleMs==0);
  // A changed advertised pack size is rejected even when the reply is otherwise shaped like cells.
  batteryState.cellCount=4; batteryState.jbdCellSampleMs=clockMs; batteryState.reportedCellCount=5;
  const uint8_t fourCells[]={0x0c,0xe4,0x0c,0xe5,0x0c,0xe6,0x0c,0xe7};
  applyCellReply(sizeof(fourCells),fourCells);
  assert(batteryState.cellCount==0 && batteryState.jbdCellSampleMs==0);
  // A complete reply matching the advertised count restores all values and freshness.
  batteryState.reportedCellCount=4; clockMs=2000; applyCellReply(sizeof(fourCells),fourCells);
  assert(batteryState.cellCount==4 && batteryState.jbdCellSampleMs==2000);
  assert(batteryState.cellMv[0]==3300 && batteryState.cellMv[3]==3303);
}
""".replace("PRODUCTION_LOGIC", production_logic)
        with tempfile.TemporaryDirectory(prefix="solstice-jbd-cells-") as folder:
            cpp = Path(folder) / "jbd_cells.cpp"
            binary = Path(folder) / "jbd_cells.exe"
            cpp.write_text(harness, encoding="utf-8")
            built = subprocess.run([compiler, "-std=c++17", str(cpp), "-o", str(binary)], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            subprocess.run([str(binary)], check=True)

    def test_sunsaver_poll_gate_survives_millis_wrap(self):
        import shutil, subprocess, tempfile
        source = read("Morningstar.ino")
        self.assertIn("static_cast<int32_t>(now - runtime.nextAttemptMs) < 0", source)
        gate = next(line.strip().split(" continue;")[0] for line in source.splitlines() if "now - runtime.nextAttemptMs" in line and "runtime.lastPollMs < 2000UL" in line)
        harness = r"""
#include <cassert> // Verify due and not-due transitions around rollover.
#include <cstdint> // Match firmware timer widths.
bool sunSaverDue(uint32_t now, uint32_t lastPoll, uint32_t nextAttempt) {
  struct Runtime { uint32_t nextAttemptMs, lastPollMs, pollPhase; } runtime{nextAttempt,lastPoll,0};
  GATE return false; // Run the exact production polling gate.
  return true;
}
int main() {
  // A phase-zero SunSaver poll remains blocked until the full interval across wrap.
  assert(!sunSaverDue(0x000006CFu,0xFFFFFF00u,0));
  assert(sunSaverDue(0x000006D0u,0xFFFFFF00u,0));
  // A future retry deadline remains blocked across wrap, then becomes due.
  assert(!sunSaverDue(0x00000100u,0x00000000u,0x00000700u));
  assert(sunSaverDue(0x00000800u,0x00000000u,0x00000700u));
}
""".replace("GATE",gate)
        with tempfile.TemporaryDirectory(prefix="solstice-sunsaver-wrap-") as folder:
            cpp = Path(folder) / "sunsaver_wrap.cpp"
            binary = Path(folder) / "sunsaver_wrap.exe"
            cpp.write_text(harness, encoding="utf-8")
            built = subprocess.run([shutil.which("g++"), "-std=c++17", str(cpp), "-o", str(binary)], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            subprocess.run([str(binary)], check=True)

    def test_vedirect_checksum_accepts_only_complete_valid_frames(self):
        import shutil, subprocess, tempfile
        source=read("Victron.ino")
        start=source.index("static void feedVeDirectBytes(")
        feed=source[start:source.index("static bool isMk3Product",start)]
        harness = r"""
#include <cassert> // Require checksum acceptance and rejection.
#include <cmath> // Supply finite-value checks used by the parser.
#include <cstdint> // Match wire-byte types.
#include <string> // Model the bounded text line.
using std::isfinite;
struct String : std::string { using std::string::string; String()=default; String(const char *s):std::string(s){} String& operator+=(char c){append(1,c);return *this;} };
struct VeDirectPort { String line; uint8_t frameSum=0; float frameVoltage=NAN,framePower=NAN; };
int committed=0;
void resetFrame(VeDirectPort *port){port->line="";port->frameSum=0;port->frameVoltage=NAN;port->framePower=NAN;}
void parseTextLine(VeDirectPort *port,String line){if(line=="V\t13200")port->frameVoltage=13.2f;}
void commitTextFrame(VeDirectPort *){++committed;}
FEED
int main(){
  // Text fields establish a value, then a checksum byte completing sum zero commits it.
  VeDirectPort port; uint8_t good[]={ 'V','\t','1','3','2','0','0','\r','\n','C','h','e','c','k','s','u','m','\t',0 };
  for(size_t i=0;i<sizeof(good)-1;i++)good[sizeof(good)-1]-=good[i]; // Supply the correct checksum of these exact bytes.
  feedVeDirectBytes(&port,good,sizeof(good)-1);assert(committed==0); // A partial packet cannot update telemetry.
  feedVeDirectBytes(&port,good+sizeof(good)-1,1); assert(committed==1&&port.frameSum==0);
  // The same frame with a nonzero checksum is discarded without publication.
  auto bad=good;bad[sizeof(good)-1]^=1; // Corrupt only the checksum byte.
  feedVeDirectBytes(&port,bad,sizeof(good)); assert(committed==1&&port.frameSum==0);
}
""".replace("FEED", feed)
        with tempfile.TemporaryDirectory(prefix="solstice-vedirect-checksum-") as folder:
            cpp = Path(folder) / "vedirect_checksum.cpp"
            binary = Path(folder) / "vedirect_checksum.exe"
            cpp.write_text(harness, encoding="utf-8")
            built = subprocess.run([shutil.which("g++"), "-std=c++17", str(cpp), "-o", str(binary)], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            subprocess.run([str(binary)], check=True)


    def test_equipment_fault_resets(self):
        # Execute the actual eligibility and reset functions with simulated feedback.
        control = read('State_Control.ino')
        generator = read('GeneratorPolicy.h')
        battery_checks = control[control.index('bool batteryChargeProtectionLatchActive()'):control.index('static void serviceBalancePolicy()')]
        battery_reset = control[control.index('bool acknowledgeSafetyLatch('):control.index('static String controlJsonField')]
        generator_reset = generator[generator.index('bool generatorFaultResetReady('):generator.index('bool requestGeneratorStart(')]
        automatic_mode = control[control.index('static void setGeneratorAutomaticMode('):control.index('static const char *inverterRemoteModeText')]
        command = control[control.index('  if (operation == "acknowledge_safety")'):control.index('  if (target == "inverter" && (operation == "power"')]
        route = control[control.index('    else if (operation == "reset_fault")'):control.index('    else if (operation == "automatic")',control.index('    else if (operation == "reset_fault")'))]
        self.assertLess(route.index('persistGeneratorAutomatic(false'), route.index('resetGeneratorFault('))
        self.assertIn('controllerConfig.generatorManualMode = 0', route)
        harness = r'''
#include <cassert> // Keep failed acceptance conditions visible in the host fixture.
#include <array> // Use the production eight-channel shape.
#include <cstdint> // Match elapsed-time arithmetic.
#include <string> // Model only the String operations used by these functions.
using String=std::string; // Keep messages intact without Arduino runtime dependencies.
uint32_t nowMs=10000,CONTROLLER_STALE_MS=3000; // Control the exact freshness boundary.
uint32_t millis(){return nowMs;} // Execute the production unsigned age calculation.
bool chargeProtectionLatched=true;String safetyReason; // Keep the real battery latch independently observable.
struct Battery{bool fresh=true,chargeFet=true,dischargeFet=true;uint16_t protectionFlags=0;bool jbdFresh(){return fresh;}}batteryState; // Simulate independent battery telemetry.
bool isChargeProtectionActive(uint16_t flags){return flags!=0;} // All nonzero fixture flags represent charge-blocking conditions.
void logEvent(const char*,const char*,const String&){} // No hardware or durable logging occurs in a host check.
enum class GeneratorPhase{FAULT,OFF,COOLDOWN,STOPPING}; // These are the only phases used by the extracted reset functions.
struct Generator{bool fault=true,pulseActive=false,commandOn=false,automaticRequest=true,manualRequest=true,acSourceUnavailable=true,recoveryTargetReached=false;GeneratorPhase phase=GeneratorPhase::FAULT;uint32_t lastStoppedMs=123,runtimeMs=456;}generatorState; // Preserve timing values through reset.
struct Config{bool generatorInstalled=true,generatorCommandActiveHigh=true,generatorAutomaticEnabled=false;uint8_t generatorOutputChannel=2;}controllerConfig; // Use a configured ordinary active-high output.
struct Io{bool generatorRunningKnown=true,generatorRunning=false,outputLatchKnown=true,outputPinsKnown=true;uint32_t generatorSampleMs=10000,relaySampleMs=10000;std::array<bool,8>outputLatchHigh{},outputPinHigh{};}localIoState; // Keep feedback timestamped independently of commands.
int overrideMode=0,latchReads=0;bool readOk=true,physicalHigh=false; // Distinguish cached feedback from the command-boundary read.
int boardOutputMode(uint8_t){return overrideMode;} // Represent the existing relay ownership mode.
bool readBoardOutput(uint8_t,bool&level){++latchReads;level=physicalHigh;return readOk;} // Count the independent read without a write API.
struct Result{bool accepted=false,acknowledged=false,readbackMatched=false;String message;}; // Preserve command outcome semantics.
''' + battery_checks + battery_reset + generator_reset + automatic_mode + '\nResult acknowledge(String target,String value){Result result;String operation="acknowledge_safety";\n' + command + '\nreturn result;}\n' + r'''
int main(){ // Exercise allowed, stale, continuing and changed-readback cases.
 setGeneratorAutomaticMode(true);assert(generatorState.fault&&generatorState.phase==GeneratorPhase::FAULT&&controllerConfig.generatorAutomaticEnabled);setGeneratorAutomaticMode(false); // Auto ownership changes cannot hide an existing fault.
 String reason;assert(batteryChargeProtectionResetReady(reason)); // Resolved fresh evidence permits acknowledgement.
 assert(!acknowledge("generator","").accepted&&chargeProtectionLatched); // An unrelated target cannot clear the battery latch.
 assert(!acknowledge("jbd","on").accepted&&chargeProtectionLatched); // Reset never accepts a power value.
 batteryState.fresh=false;assert(!acknowledge("jbd","").accepted);batteryState.fresh=true; // Stale measurements cannot clear protection.
 batteryState.protectionFlags=1;assert(!acknowledge("jbd","").accepted);batteryState.protectionFlags=0; // A continuing protection stays latched.
 batteryState.chargeFet=false;assert(acknowledge("jbd","").accepted&&!chargeProtectionLatched&&!batteryState.chargeFet&&batteryState.dischargeFet); // A reset clears the software latch while both switch states stay unchanged.
 chargeProtectionLatched=true;batteryState.chargeFet=true;assert(acknowledge("jbd","").accepted&&!chargeProtectionLatched&&batteryState.chargeFet&&batteryState.dischargeFet); // The same acknowledgement works when the charge FET is already On.
 assert(!batteryChargeProtectionResetReady(reason)); // No latch means no reset action.
 assert(generatorFaultResetReady(reason)&&latchReads==0); // Public readiness never reads I2C.
 localIoState.generatorSampleMs=nowMs-CONTROLLER_STALE_MS-1;assert(!generatorFaultResetReady(reason));localIoState.generatorSampleMs=nowMs; // Cached runningKnown cannot hide expired feedback.
 localIoState.generatorRunning=true;assert(!generatorFaultResetReady(reason));localIoState.generatorRunning=false; // Running equipment cannot be reset as stopped.
 localIoState.relaySampleMs=nowMs-CONTROLLER_STALE_MS-1;assert(!generatorFaultResetReady(reason));localIoState.relaySampleMs=nowMs; // Output evidence has its own freshness limit.
 overrideMode=1;assert(!generatorFaultResetReady(reason));overrideMode=0; // Preserve manual output ownership.
 generatorState.pulseActive=true;assert(!generatorFaultResetReady(reason));generatorState.pulseActive=false; // Never reset an unfinished pulse.
 generatorState.commandOn=true;assert(!generatorFaultResetReady(reason));generatorState.commandOn=false; // Reset is not a stop command.
 localIoState.outputPinHigh[1]=true;assert(!generatorFaultResetReady(reason));localIoState.outputPinHigh[1]=false; // Cached latch alone cannot mask an active pin.
 physicalHigh=true;assert(!resetGeneratorFault(reason)&&generatorState.fault);physicalHigh=false; // A changed live latch refuses the final reset.
 readOk=false;assert(!resetGeneratorFault(reason)&&generatorState.fault);readOk=true; // Missing readback preserves the fault.
 const auto stopped=generatorState.lastStoppedMs,runtime=generatorState.runtimeMs; // Retain restart and runtime accounting.
 assert(resetGeneratorFault(reason)&&!generatorState.fault&&generatorState.phase==GeneratorPhase::OFF); // Clear the verified stopped fault.
 assert(!generatorState.manualRequest&&!generatorState.automaticRequest&&!generatorState.commandOn); // No start request survives the reset.
 assert(generatorState.lastStoppedMs==stopped&&generatorState.runtimeMs==runtime); // Reset cannot shorten restart timing.
 generatorState.fault=true;generatorState.phase=GeneratorPhase::FAULT;controllerConfig.generatorCommandActiveHigh=false;physicalHigh=true;localIoState.outputPinHigh[1]=localIoState.outputLatchHigh[1]=true; // Exercise the inactive high level for active-low hardware.
 assert(resetGeneratorFault(reason)); // The same stopped reset works with the saved polarity.
 return 0; // No output write function exists in this executable.
} // End the host-only equipment reset scenario.
'''
        compiler = shutil.which('g++')
        self.assertIsNotNone(compiler)
        with tempfile.TemporaryDirectory(prefix='solstice-fault-reset-') as folder:
            cpp, binary = Path(folder)/'reset.cpp', Path(folder)/'reset.exe'
            cpp.write_text(harness, encoding='utf-8')
            built = subprocess.run([compiler,'-std=c++17',str(cpp),'-o',str(binary)],capture_output=True,text=True)
            self.assertEqual(built.returncode,0,built.stderr)
            ran = subprocess.run([str(binary)],capture_output=True,text=True)
            self.assertEqual(ran.returncode,0,ran.stdout+ran.stderr)

    def test_generator_command_polarity_and_readback_trace(self):
        source = (ROOT/'GeneratorPolicy.h').read_text(encoding='utf-8-sig')
        command = source[source.index("static bool setGeneratorCommand(bool desired)"):
                         source.index("static bool generatorSocBand", source.index("static bool setGeneratorCommand(bool desired)"))]
        release_start = source.index("  if (generatorState.pulseActive && generatorAge(generatorState.pulseSinceMs) >= 1000UL)")
        release = source[release_start:source.index("  if (!controllerConfig.generatorInstalled)", release_start)]
        harness = r'''
#include <cassert> // Check every command result and physical level.
#include <cstdint> // Match the firmware channel and clock types.
#include <cstring> // Provide the production string copy helper.
enum class GeneratorInterface { CONTACT, PULSE, LATCHED }; // Reproduce the configured interface choices.
struct Config { uint8_t generatorOutputChannel=3; GeneratorInterface generatorInterface=GeneratorInterface::CONTACT; bool generatorCommandActiveHigh=true; } controllerConfig; // Hold only command settings.
struct State { bool pulseActive=false, commandOn=false; uint32_t pulseSinceMs=0; } generatorState; // Hold the production command state.
uint32_t clockMs=1000; // Keep the trace deterministic.
uint32_t millis() { return clockMs; } // Supply the production clock.
static uint32_t generatorAge(uint32_t startMs) { return static_cast<uint32_t>(millis() - startMs); } // Reproduce wrap-safe elapsed time.
int mode=0; // Model the raw Controls override mode.
bool writeResult=true, readResult=true, latchedLevel=false; // Inject board write/read outcomes.
int writes=0; bool lastPhysicalRequest=false; // Capture the transmitted physical level.
int boardOutputMode(uint8_t) { return mode; } // Expose the raw override gate used by neighboring policy.
bool writeBoardOutput(uint8_t channel, bool level, bool activeHigh) { assert(channel==3); ++writes; lastPhysicalRequest=(level==activeHigh); if(writeResult) latchedLevel=lastPhysicalRequest; return writeResult; } // Simulate the output driver and configured polarity.
bool readBoardOutput(uint8_t channel, bool &level) { assert(channel==3); level=latchedLevel; return readResult; } // Simulate latch readback.
''' + command + r'''
void servicePulseRelease() {
''' + release + r'''
}
int main() {
  // Maintained active-high ON writes a physical high and accepts matching readback.
  controllerConfig.generatorInterface=GeneratorInterface::CONTACT; controllerConfig.generatorCommandActiveHigh=true; latchedLevel=false; writes=0; writeResult=readResult=true;
  assert(setGeneratorCommand(true)); assert(lastPhysicalRequest && latchedLevel && generatorState.commandOn && writes==1);
  // Maintained active-low ON writes a physical low and still accepts the logical command.
  controllerConfig.generatorCommandActiveHigh=false; latchedLevel=true; writes=0; generatorState.commandOn=false;
  assert(setGeneratorCommand(true)); assert(!lastPhysicalRequest && !latchedLevel && generatorState.commandOn && writes==1);
  // Maintained active-low OFF writes the inactive physical high level.
  assert(setGeneratorCommand(false)); assert(lastPhysicalRequest && latchedLevel && !generatorState.commandOn);
  // A failed write never commits the logical command.
  generatorState.commandOn=true; writeResult=false; writes=0; assert(!setGeneratorCommand(false)); assert(generatorState.commandOn && writes==1);
  // A mismatched latch readback never commits the logical command.
  writeResult=true; readResult=false; latchedLevel=true; assert(!setGeneratorCommand(false)); assert(generatorState.commandOn);
  // A pulse command is physically asserted, marked active before I/O, and remains logically on until release service.
  readResult=true; controllerConfig.generatorInterface=GeneratorInterface::PULSE; controllerConfig.generatorCommandActiveHigh=true; generatorState={}; latchedLevel=false; writes=0; assert(setGeneratorCommand(true)); assert(lastPhysicalRequest && generatorState.pulseActive && generatorState.commandOn && generatorState.pulseSinceMs==clockMs);
  // A maintained pulse releases after one second and confirms the inactive latch.
  clockMs+=1000; servicePulseRelease(); assert(!generatorState.pulseActive && writes==2 && !lastPhysicalRequest && !latchedLevel);
  // A failed release remains active so the next service can retry it.
  generatorState.pulseActive=true; generatorState.pulseSinceMs=clockMs-1000; writeResult=false; servicePulseRelease(); assert(generatorState.pulseActive);
}
'''
        compiler = shutil.which("g++")
        self.assertIsNotNone(compiler)
        with tempfile.TemporaryDirectory(prefix="solstice-generator-polarity-") as folder:
            cpp = Path(folder) / "generator_polarity.cpp"
            binary = Path(folder) / "generator_polarity.exe"
            cpp.write_text(harness, encoding="utf-8")
            built = subprocess.run([compiler, "-std=c++17", str(cpp), "-o", str(binary)], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)


    def test_timed_fan_and_generator_trace(self):
        io=read('Local_IO.ino')
        policy=io[io.index('  bool desired = cabinet && localIoState.fanCommandOn;'):io.index('  if (!localIoState.fanPinKnown || desired !=')]
        self.assertNotIn('setFanMode(',io)
        generator=read('GeneratorPolicy.h')
        demand=generator[generator.index('  if (!generatorState.commandOn || generatorState.manualRequest'):generator.index('  generatorState.automaticRequest = automaticNeed;')]
        source=r'''
#include <cassert>
#include <cstdint>
struct { bool fanCommandOn=false,fanPinKnown=true; } localIoState;
struct { float fanOnC=45,fanOffC=38;bool generatorAutomaticEnabled=true; } controllerConfig;
struct { bool commandOn=false,manualRequest=false,recoveryTargetReached=false; } generatorState;
struct { struct { float value; } jbdSocPct; } batteryState;
bool fan(float temperature, uint32_t elapsed,bool fresh=true,bool cabinet=true){
  struct {struct {float value;} temperatureC;} reading{{temperature}};
  const auto *sample=cabinet&&fresh?&reading:nullptr;
'''+policy+'''
return localIoState.fanCommandOn=desired;}
bool demand(float soc,bool automaticPolicyReady=true){
batteryState.jbdSocPct.value=soc;struct {float soc;} bank{soc};float lowSoc=25,highSoc=85;bool automaticStartConditions=automaticPolicyReady;
'''+demand+'''
return automaticNeed;}
int main(){
 assert(!fan(44.9f,0)); assert(fan(45,0)); assert(fan(38,119000)); assert(fan(38,120000,false)); assert(!fan(38,120000));
 assert(!fan(55,0,false)&&!fan(55,0,true,false));
 assert(fan(55,0)&&fan(40,150000)&&!fan(55,151000,true,false));
 assert(demand(25));assert(!demand(26));generatorState.commandOn=true;assert(demand(84.9));assert(!demand(85));assert(!demand(84));generatorState.commandOn=false;assert(demand(24));
}
'''
        with tempfile.TemporaryDirectory() as directory:
            src=Path(directory)/'policy.cpp'
            src.write_text(source,encoding='utf-8')
            binary=src.with_suffix('.exe')
            subprocess.run(['g++','-std=c++17',str(src),'-o',str(binary)],check=True)
            subprocess.run([str(binary)],check=True,timeout=10)


    def test_charger_voltage_peak_provenance_actual_functions(self):
        source = read('DailyAccounting.h')  # Compile the exact integrated production functions.
        start = source.index('struct ChargerVoltagePeakProvenance')  # Locate the bounded provenance implementation.
        end = source.index('static void updateDaily()', start)  # Compile the adjacent provenance helpers without unrelated accounting.
        production = source[start:end]  # Preserve the implementation rather than reproducing its logic in the test.
        harness = r'''
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
using std::isfinite;
struct String : std::string {
 using std::string::string;
 String(const char* value):std::string(value){}
 String(float value,int precision):std::string(std::to_string(value)){}
 String(uint32_t value):std::string(std::to_string(value)){}
 String operator+(const String& other)const{String result(*this);result+=other;return result;}
 String operator+(const char* other)const{String result(*this);result+=other;return result;}
};
static uint32_t nowMs=0;
uint32_t millis(){return nowMs;}
void strlcpy(char* destination,const char* source,size_t length){if(length){std::strncpy(destination,source,length-1);destination[length-1]=0;}}
struct TimedValue {float value=NAN;uint32_t sampleMs=0;bool valid=false;bool fresh(uint32_t age)const{return valid&&nowMs-sampleMs<=age;}};
struct ControllerState {char id[24]{};bool enabled=true;TimedValue batteryVoltageV;};
ControllerState controllers[4];size_t controllerCount=0;
struct {TimedValue jbdVoltageV;} batteryState;
constexpr uint32_t BATTERY_STALE_MS=30000;
constexpr uint32_t CONTROLLER_STALE_MS=30000;
std::vector<std::string> events;
void logEvent(const char*,const char* source,const String& message){events.emplace_back(std::string(source)+":"+message);}
''' + production + r'''
void observe(const char* id,float voltage,uint32_t limit){ControllerState state{};std::strncpy(state.id,id,sizeof(state.id)-1);state.enabled=true;state.batteryVoltageV={voltage,nowMs-100,true};observeChargerVoltageMaximum(state,voltage,limit,1700000000,nowMs);}
void observeStale(const char* id,float voltage,uint32_t limit){ControllerState state{};std::strncpy(state.id,id,sizeof(state.id)-1);state.enabled=true;state.batteryVoltageV={voltage,nowMs-40000,true};observeChargerVoltageMaximum(state,voltage,limit,1700000000,nowMs);}
void observeDisabled(const char* id,float voltage,uint32_t limit){ControllerState state{};std::strncpy(state.id,id,sizeof(state.id)-1);state.enabled=false;state.batteryVoltageV={voltage,nowMs-100,true};observeChargerVoltageMaximum(state,voltage,limit,1700000000,nowMs);}
int main(){
 controllerCount=1;std::strcpy(controllers[0].id,"tri");controllers[0].enabled=true;
 nowMs=1000;batteryState.jbdVoltageV={13.02f,900,true};observe("tri",13.4f,1460);observe("tri",14.60f,1460);observe("tri",15.0f,0);observe("unregistered",21.22f,1460);assert(events.empty()&&chargerVoltagePeakProvenance.empty()); // Ordinary, boundary, unconfigured and unowned readings produce no event.
 observe("tri",14.70f,1460);assert(events.size()==1&&events[0].find("jbd_voltage_v=13.020")!=std::string::npos);
 observeStale("tri",15.00f,1460);observeDisabled("tri",15.10f,1460);assert(events.size()==1);
 nowMs=1100;observe("tri",14.80f,1460);assert(events.size()==1);flushChargerVoltageProvenance(false,nowMs);assert(events.size()==1);
 nowMs=61000;flushChargerVoltageProvenance(false,nowMs);assert(events.size()==2&&events[1].find("charger_sample_ms=1000")!=std::string::npos&&events[1].find("charger_age_ms=100")!=std::string::npos&&events[1].find("observed_epoch=1700000000")!=std::string::npos&&events[1].find("14.800")!=std::string::npos); // Coalescing retains the winning observation metadata rather than flush time.
 nowMs=62000;observe("tri",14.90f,1460);assert(events.size()==2);flushChargerVoltageProvenance(true,nowMs);assert(events.size()==3&&events[2].find("jbd_voltage_v=unavailable")!=std::string::npos);
 nowMs=63000;observe("tri",15.00f,0);assert(events.size()==3);controllers[0].enabled=false;retireChargerVoltageProvenance();assert(chargerVoltagePeakProvenance.empty());
 nowMs=64000;controllers[0].enabled=true;observe("tri",15.10f,1460);assert(events.size()==4);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            src = Path(directory) / 'charger_peak.cpp'  # Keep the host artifact outside the repository.
            src.write_text(harness, encoding='utf-8')  # Materialize the exact-function fixture for the compiler.
            binary = src.with_suffix('.exe')  # Use a disposable host executable name.
            subprocess.run(['g++','-std=c++17',str(src),'-o',str(binary)],check=True)  # Compile coverage without touching firmware tooling.
            subprocess.run([str(binary)],check=True,timeout=10)  # Exercise normal, throttled, rollover, disabled and unconfigured cases.


if __name__ == '__main__':
    unittest.main()
