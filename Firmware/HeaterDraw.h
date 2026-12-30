#pragma once // Share the same step calculation with the host replay.
#include <stdint.h> // The controller clock wraps at 32 bits.
#include <math.h> // Missing measurements remain nonnumeric.

struct HeaterDraw { // Compare one house pack with its own recent unheated readings.
  struct Samples { // Five independent current reports bound the influence of a late solar frame.
    float values[5]={}; // Never count an empty slot as zero.
    uint8_t next=0,count=0; // Reuse a fixed buffer without allocating on the control loop.
    void push(float w){values[next]=w;next=(next+1)%5;if(count<5)++count;} // Retain only the latest reports.
    float middle() const { // Use the middle observation so one transient cannot set the estimate.
      if(count<3)return NAN; // A lone observation is not a stable comparison.
      float sorted[5]={}; // Keep the insertion order of the actual samples.
      for(uint8_t i=0;i<count;++i){ // Sort at most five values.
        uint8_t j=i; // Insert the next observation into the ordered prefix.
        while(j && sorted[j-1]>values[i]){sorted[j]=sorted[j-1];--j;} // Move larger entries one slot.
        sorted[j]=values[i]; // Save the original measured value.
      } // End bounded sort.
      return (sorted[(count-1)/2]+sorted[count/2])*0.5f; // Treat even and odd sample counts consistently.
    } // End median.
  }; // End sample buffer.
  Samples samples; // One window is either heating or at rest.
  uint32_t stamp=0; // Count each bank report once.
  float baseline=NAN,estimate=NAN; // Never substitute an equipment rating for missing evidence.
  bool mixed=false; // Distinguish a working but unmetered charger from a lost sensor.
  bool heating=false,dcMeter=false; // A meter joining the comparison changes the boundary.
  void reset(){*this=HeaterDraw{};} // Forget a replaced pack and any interrupted comparison.
  float watts(uint32_t now) const {return heating && now-stamp<=3000UL ? estimate : NAN;} // Expire a stopped telemetry stream.
  void observe(uint32_t at,bool active,bool metered,float residual,bool charger=false){ // Residual equals solar minus metered loads minus signed bank power.
    if(!at||!isfinite(residual)){reset();return;} // Missing evidence breaks the paired observation.
    if(stamp && (at-stamp>3500UL || metered!=dcMeter))reset(); // Reject a connection gap or a different set of branches.
    if(stamp==at)return; // Screen refreshes and service loops cannot create more samples.
    if(active!=heating || charger!=mixed){ // Change windows at either physical transition.
      samples=Samples{};estimate=NAN;heating=active;mixed=charger; // A charger transition cannot erase a clean preheat comparison.
    } // Keep the reference only while observed reports remain continuous for the same pack and metering.
    stamp=at;dcMeter=metered; // Every interval still requires actual pack data.
    if(mixed)return; // Never assign unmetered charger input to the heater.
    samples.push(residual); // Correct for changing solar and measured load in each sample.
    if(!active){ // Learn only the normal panel draw while both the charger and heater are off.
      if(samples.count>=3)baseline=samples.middle(); // Replace the reference only with a complete independent window.
      return; // Unheated draw is not a heater estimate.
    } // Observe the rising edge independently of a preceding charger stop.
    const float rise=samples.middle()-baseline; // Leave the panel's prior consumption outside the heater estimate.
    estimate=isfinite(rise)&&rise>0 && residual>baseline?rise:NAN; // A missing or reversed step supplies no heater wattage.
  } // End change in draw.
}; // No value from this class participates in charger decisions or heater commands.
