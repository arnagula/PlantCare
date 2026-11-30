#include <cassert>
#include "../firmware/shared/BottomWatering.h"

using namespace plantcare;

struct Relay : Hardware {
 bool high = false, canSave = true, canStart = true;
 unsigned pulses = 0;
 Marker marker;
 bool save(const Marker &next) override {
  if (!canSave) return false;
  marker = next;
  return true;
 }
 bool start(uint32_t duration) override {
  assert(marker.active && duration == 5000);
  if (!canStart) return false;
  ++pulses;
  high = true;
  return true;
 }
 void stop() override { high = false; }
};

int main() {
 Relay relay;
 BottomWatering cycle(relay, "boot-water", false);
 for (uint64_t ms=1000; ms<=9000; ms+=1000)
  assert(cycle.sample(ms,true,679).status.empty());
 assert(cycle.sample(10000,true,680).status.empty());
 for (uint64_t ms=11000; ms<=19000; ms+=1000)
  assert(cycle.sample(ms,true,670).status.empty());
 assert(cycle.sample(22000,true,670).status.empty()); // Missed sampling resets the count.
 for (uint64_t ms=23000; ms<=30000; ms+=1000) cycle.sample(ms,true,670);
 assert(cycle.sample(31000,true,670).status=="started" && relay.high);
 assert(cycle.tick(35999,false,0).status.empty());
 assert(cycle.tick(36010,true,36000).duration==5000 && !relay.high);
 assert(cycle.state()=="soaking" && !relay.marker.active);
 cycle.sample(37000,true,820);
 cycle.sample(38000,true,820);
 cycle.sample(39000,true,820);
 assert(cycle.state()=="soaking"); // Three wet samples cannot bypass the minimum.
 cycle.sample(40000,true,819);
 cycle.sample(41000,true,820);
 cycle.sample(42000,false,820);
 cycle.sample(43000,true,820);
 cycle.sample(44000,true,820);
 assert(cycle.state()=="soaking");
 cycle.sample(45000,true,820);
 assert(cycle.state()=="complete");
 for (uint64_t ms=46000; ms<=56000; ms+=1000) cycle.sample(ms,true,670);
 assert(relay.pulses==1);

 BottomWatering timeout(relay,"timeout-water",false);
 for (uint64_t ms=1000; ms<=10000; ms+=1000) timeout.sample(ms,true,679);
 assert(timeout.tick(15000,false,0).status=="completed");
 timeout.tick(74999,false,0);
 assert(timeout.state()=="soaking");
 timeout.tick(75000,false,0);
 assert(timeout.state()=="insufficient_moisture");
 for (uint64_t ms=76000; ms<=86000; ms+=1000) timeout.sample(ms,true,679);
 assert(relay.pulses==2 && !relay.high);

 BottomWatering faulty(relay,"next-water",false);
 for (uint64_t ms=1000; ms<=10000; ms+=1000) faulty.sample(ms,true,670);
 assert(faulty.sample(11000,true,65535).status=="aborted");
 assert(!relay.high && relay.marker.active);
 BottomWatering locked(relay,"locked-water",relay.marker.active);
 for (uint64_t ms=1000; ms<=10000; ms+=1000) locked.sample(ms,true,670);
 assert(!relay.high && locked.state()=="fault");

 BottomWatering stopped(relay,"stop-water",false);
 for (uint64_t ms=1000; ms<=10000; ms+=1000) stopped.sample(ms,true,670);
 assert(stopped.stop(10400).reason=="local_stop");
 assert(!relay.high && stopped.state()=="stopped");
 Relay failed;
 failed.canSave=false;
 BottomWatering storageFailure(failed,"storage-water",false);
 for (uint64_t ms=1000; ms<=10000; ms+=1000) storageFailure.sample(ms,true,670);
 assert(failed.pulses==0 && storageFailure.state()=="fault");
}
