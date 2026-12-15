// Released under the BSD license - see LICENSE in the root.
#ifndef XENIA_HID_XINPUT_EMBEDDED_KEYSTROKE_GATE_H_
#define XENIA_HID_XINPUT_EMBEDDED_KEYSTROKE_GATE_H_

namespace xe::hid::xinput {

enum class KeystrokeDrainStatus { kEvent, kEmpty, kError };

// The caller serializes native queue reads and transitions. Never expose a
// queued event from a previous title or from the time the host owned input.
class EmbeddedKeystrokeGate {
 public:
  void RequireDrain() { pending_ = true; }

  template <typename Read>
  void TryDrain(Read read) {
    if (!pending_) return;
    // Keep UI and guest calls bounded if a device continuously emits events.
    for (unsigned i = 0; i < 64; ++i) {
      const auto status = read();
      if (status == KeystrokeDrainStatus::kEmpty) {
        pending_ = false;
        return;
      }
      if (status == KeystrokeDrainStatus::kError) return;
    }
  }

  template <typename Read>
  bool AllowRead(bool blocked, Read read) {
    if (blocked) return false;
    if (!pending_) return true;
    TryDrain(read);
    // This poll belongs to recovery, even if it observed an empty queue.
    return false;
  }

 private:
  bool pending_ = false;
};

}  // namespace xe::hid::xinput

#endif  // XENIA_HID_XINPUT_EMBEDDED_KEYSTROKE_GATE_H_
