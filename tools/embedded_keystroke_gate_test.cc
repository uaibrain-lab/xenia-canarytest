// Released under the BSD license - see LICENSE in the root.
#include <cassert>
#include <iostream>
#include "embedded_keystroke_gate.h"

using xe::hid::xinput::EmbeddedKeystrokeGate;
using xe::hid::xinput::KeystrokeDrainStatus;

int main() {
  EmbeddedKeystrokeGate gate;
  int queued = 2, reads = 0;
  bool fail = false;
  auto read = [&]() {
    ++reads;
    if (fail) return KeystrokeDrainStatus::kError;
    if (!queued) return KeystrokeDrainStatus::kEmpty;
    --queued;
    return KeystrokeDrainStatus::kEvent;
  };
  // New title: discard earlier title's queued presses before the first poll.
  gate.RequireDrain();
  gate.TryDrain(read);
  assert(queued == 0 && reads == 3 && gate.AllowRead(false, read));
  // Menu owns the controller, and new events accumulate during guest pause.
  gate.RequireDrain();
  queued = 3;
  assert(!gate.AllowRead(true, read) && reads == 3);
  gate.TryDrain(read);
  assert(queued == 0 && gate.AllowRead(false, read));
  // Backlog above the per-call budget stays quarantined across polls.
  gate.RequireDrain();
  queued = 130;
  gate.TryDrain(read);
  assert(queued == 66);
  assert(!gate.AllowRead(false, read) && queued == 2);
  assert(!gate.AllowRead(false, read) && queued == 0);
  assert(gate.AllowRead(false, read));
  // Native error cannot accidentally open the queue.
  gate.RequireDrain();
  queued = 1;
  fail = true;
  gate.TryDrain(read);
  assert(!gate.AllowRead(false, read) && queued == 1);
  fail = false;
  assert(!gate.AllowRead(false, read) && queued == 0);
  assert(gate.AllowRead(false, read));
  std::cout << "PASS: new title, paused input, bounded backlog, native error recovery\n";
}
