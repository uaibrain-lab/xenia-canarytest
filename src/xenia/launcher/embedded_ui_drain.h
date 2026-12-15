// Released under the BSD license - see LICENSE in the root.
#ifndef XENIA_LAUNCHER_EMBEDDED_UI_DRAIN_H_
#define XENIA_LAUNCHER_EMBEDDED_UI_DRAIN_H_

namespace xe::launcher {

// WindowedAppContext removes each callback before invoking it. If one throws,
// resume draining while the objects referenced by later callbacks are alive.
template <typename Context>
bool DrainEmbeddedUIForShutdown(Context& context) {
  bool callbacks_succeeded = true;
  for (;;) {
    try {
      context.ExecutePendingFunctionsFromUIThread();
      return callbacks_succeeded;
    } catch (...) {
      callbacks_succeeded = false;
    }
  }
}

}  // namespace xe::launcher

#endif  // XENIA_LAUNCHER_EMBEDDED_UI_DRAIN_H_
