// Released under the BSD license - see LICENSE in the root.
// c++ -std=c++17 -Isrc tools/embedded_ui_drain_test.cc -o /tmp/embedded_ui_drain_test
#include <cassert>
#include <deque>
#include <functional>
#include <stdexcept>
#include <utility>
#include <vector>

#include "xenia/launcher/embedded_ui_drain.h"

struct Context {
  std::deque<std::function<void()>> pending;

  void ExecutePendingFunctionsFromUIThread() {
    while (!pending.empty()) {
      auto callback = std::move(pending.front());
      pending.pop_front();
      callback();
    }
  }
};

int main() {
  Context context;
  std::vector<int> order;
  assert(xe::launcher::DrainEmbeddedUIForShutdown(context));
  context.pending.emplace_back([&] {
    order.push_back(1);
    throw std::runtime_error("first callback");
  });
  context.pending.emplace_back([&] { order.push_back(2); });
  context.pending.emplace_back([&] {
    order.push_back(3);
    context.pending.emplace_back([&] { order.push_back(4); });
    throw std::runtime_error("last original callback");
  });
  assert(!xe::launcher::DrainEmbeddedUIForShutdown(context));
  assert((order == std::vector<int>{1, 2, 3, 4}));
  assert(context.pending.empty());
  assert(xe::launcher::DrainEmbeddedUIForShutdown(context));
}
