// Tests of the file dialog slots (fragments/dialog.hpp) with a fake backend:
// no window, no GPU, no real dialog.

#define MM_UI_DIALOG
#include <mm/ui.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, char const* what) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

using namespace mm::ui;

dialog_result chosen(std::vector<std::string> paths, int filter = -1) {
  return {.status = dialog_status::chosen, .paths = std::move(paths), .filter = filter, .error = {}};
}

// A backend that keeps the answers for the test to give.
struct fake {
  std::vector<dialog_done> waiting;
  std::vector<dialog_request> seen;
  dialog_backend backend() {
    return [this](dialog_request const& request, dialog_done done) {
      seen.push_back(request);
      waiting.push_back(std::move(done));
    };
  }
};

void test_states() {
  file_dialogs dialogs;
  fake backend;
  dialogs.set_backend(backend.backend());
  int wakes = 0;
  dialogs.set_wake([&wakes] { ++wakes; });

  check(dialogs.status("a") == dialog_status::idle, "unknown id is idle");
  check(!dialogs.take("a").has_value(), "nothing to take from an unknown id");
  check(dialogs.start("a", {}), "start");
  check(dialogs.status("a") == dialog_status::pending, "pending after start");
  check(!dialogs.take("a").has_value(), "nothing to take while pending");
  check(backend.waiting.size() == 1U, "backend called once");
  check(dialogs.pending_count() == 1U, "one pending");

  backend.waiting[0](chosen({"/tmp/x.png"}, 1));
  check(wakes == 1, "wake on delivery");
  check(dialogs.status("a") == dialog_status::chosen, "chosen");
  auto const result = dialogs.take("a");
  check(result.has_value() && result->status == dialog_status::chosen, "take gives chosen");
  check(result.has_value() && result->paths.size() == 1U && result->paths[0] == "/tmp/x.png", "path");
  check(result.has_value() && result->filter == 1, "filter index");
  check(dialogs.status("a") == dialog_status::idle, "idle after take");
  check(!dialogs.take("a").has_value(), "no second take");
  check(dialogs.pending_count() == 0U, "none pending");
}

void test_kinds_and_options() {
  file_dialogs dialogs;
  fake backend;
  dialogs.set_backend(backend.backend());
  dialog_options options;
  options.filters = {{"Images", "png;jpg"}, {"All", "*"}};
  options.default_path = "/home/x";
  options.many = true;
  options.title = "Pick";
  options.accept = "Go";
  options.cancel = "No";
  int marker = 0;
  dialog_request save;
  save.kind = dialog_kind::save_file;
  save.options = options;
  save.parent_handle = &marker;
  (void)dialogs.start("o", save);
  auto const& request = backend.seen.at(0);
  check(request.kind == dialog_kind::save_file, "kind passed");
  check(request.options.filters.size() == 2U && request.options.filters[1].pattern == "*", "filters passed");
  check(request.options.default_path == "/home/x" && request.options.many, "path and many passed");
  check(request.options.title == "Pick" && request.options.accept == "Go" && request.options.cancel == "No",
        "labels passed");
  check(request.parent_handle == &marker, "parent passed");

  backend.waiting[0](chosen({"/a", "/b", "/c"}));
  auto const result = dialogs.take("o");
  check(result.has_value() && result->paths.size() == 3U && result->paths[2] == "/c", "many files in order");
}

void test_cancel_and_error() {
  file_dialogs dialogs;
  fake backend;
  dialogs.set_backend(backend.backend());
  (void)dialogs.start("c", {});
  backend.waiting[0]({.status = dialog_status::cancelled, .paths = {}, .filter = -1, .error = {}});
  check(dialogs.status("c") == dialog_status::cancelled, "cancelled");
  auto const cancelled = dialogs.take("c");
  check(cancelled.has_value() && cancelled->status == dialog_status::cancelled && cancelled->paths.empty(),
        "cancel has no paths");

  (void)dialogs.start("e", {});
  backend.waiting[1]({.status = dialog_status::failed, .paths = {}, .filter = -1, .error = "no portal"});
  auto const failed = dialogs.take("e");
  check(failed.has_value() && failed->status == dialog_status::failed && failed->error == "no portal",
        "failed keeps the text");

  (void)dialogs.start("bad", {});
  backend.waiting[2]({.status = dialog_status::pending, .paths = {}, .filter = -1, .error = {}});
  auto const bad = dialogs.take("bad");
  check(bad.has_value() && bad->status == dialog_status::failed, "a bad status becomes failed");

  file_dialogs none;
  (void)none.start("n", {});
  auto const missing = none.take("n");
  check(missing.has_value() && missing->status == dialog_status::failed, "no backend is a failure");

  file_dialogs throwing;
  throwing.set_backend([](dialog_request const&, dialog_done) { throw std::runtime_error{"boom"}; });
  (void)throwing.start("t", {});
  auto const thrown = throwing.take("t");
  check(thrown.has_value() && thrown->status == dialog_status::failed && thrown->error == "boom",
        "a throwing backend is a failure");
}

void test_sync_backend() {
  file_dialogs dialogs;
  int calls = 0;
  dialogs.set_backend([&calls](dialog_request const&, dialog_done done) {
    ++calls;
    done(chosen({"/sync"}));
  });
  check(dialogs.start("s", {}), "sync start");
  check(dialogs.status("s") == dialog_status::chosen, "sync answer is there at once");
  check(dialogs.take("s").has_value(), "sync take");
  check(calls == 1, "one call");
}

void test_duplicates_and_reuse() {
  file_dialogs dialogs;
  fake backend;
  dialogs.set_backend(backend.backend());
  check(dialogs.start("d", {}), "first start");
  check(!dialogs.start("d", {}), "second start while pending is refused");
  check(!dialogs.start("d", {}), "third start while pending is refused");
  check(backend.waiting.size() == 1U, "backend called once for three starts");
  check(dialogs.start("other", {}), "another id is independent");
  check(backend.waiting.size() == 2U, "another id calls the backend");

  auto const first = backend.waiting[0];
  first(chosen({"/one"}));
  check(dialogs.status("other") == dialog_status::pending, "the other stays pending");
  check(dialogs.take("d").has_value(), "take one");

  check(dialogs.start("d", {}), "reuse of the id after the take");
  check(dialogs.status("d") == dialog_status::pending, "pending again");
  first(chosen({"/late"}));
  check(dialogs.status("d") == dialog_status::pending, "a late answer of the old request is ignored");
  check(dialogs.ignored_count() == 1U, "counted as ignored");
  backend.waiting[2](chosen({"/two"}));
  auto const second = dialogs.take("d");
  check(second.has_value() && second->paths.at(0) == "/two", "the new answer arrives");

  check(dialogs.start("d", {}), "start");
  backend.waiting[3](chosen({"/three"}));
  check(dialogs.start("d", {}), "start again with an answer that nobody took");
  check(dialogs.status("d") == dialog_status::pending && !dialogs.take("d").has_value(),
        "the old answer is dropped");
}

void test_no_double_delivery() {
  file_dialogs dialogs;
  fake backend;
  dialogs.set_backend(backend.backend());
  int wakes = 0;
  dialogs.set_wake([&wakes] { ++wakes; });
  (void)dialogs.start("x", {});
  auto const done = backend.waiting[0];
  done(chosen({"/first"}));
  done(chosen({"/second"}));
  done({.status = dialog_status::cancelled, .paths = {}, .filter = -1, .error = {}});
  check(dialogs.delivery_count() == 1U, "one delivery");
  check(dialogs.ignored_count() == 2U, "two ignored");
  check(wakes == 1, "one wake");
  auto const result = dialogs.take("x");
  check(result.has_value() && result->paths.at(0) == "/first", "the first answer stays");
  done(chosen({"/after take"}));
  check(dialogs.status("x") == dialog_status::idle, "an answer after the take does not come back");
}

void test_threads() {
  file_dialogs dialogs;
  std::atomic<int> wakes{0};
  dialogs.set_wake([&wakes] { ++wakes; });
  std::vector<std::thread> workers;
  dialogs.set_backend([&workers](dialog_request const& request, dialog_done done) {
    auto const text = request.options.title;
    workers.emplace_back([done = std::move(done), text] {
      std::this_thread::yield();
      done(chosen({text}));
    });
  });
  int const rounds = 3000;
  int taken = 0;
  for (int round = 0; round < rounds; ++round) {
    auto const id = std::string{"t"} + std::to_string(round % 7);
    auto const title = std::to_string(round);
    dialog_request request;
    request.options.title = title;
    if (!dialogs.start(id, request)) {
      continue;
    }
    for (int spin = 0;; ++spin) {
      if (auto const result = dialogs.take(id); result.has_value()) {
        check(result->paths.size() == 1U && result->paths[0] == title, "the thread answer is the right one");
        ++taken;
        break;
      }
      if (spin > 50000000) {
        check(false, "the answer of a thread did not arrive");
        break;
      }
    }
  }
  for (auto& worker : workers) {
    worker.join();
  }
  check(taken == rounds, "every round was answered");
  check(wakes.load() == rounds, "one wake per answer");
  check(dialogs.delivery_count() == static_cast<std::size_t>(rounds), "deliveries counted");

  // Many threads answer the same request at once: one wins.
  file_dialogs race;
  race.set_backend([&workers](dialog_request const&, dialog_done done) {
    workers.clear();
    for (int index = 0; index < 4; ++index) {
      workers.emplace_back([done, index] { done(chosen({std::to_string(index)})); });
    }
  });
  for (int round = 0; round < 500; ++round) {
    (void)race.start("r", {});
    while (race.status("r") == dialog_status::pending) {
      std::this_thread::yield();
    }
    for (auto& worker : workers) {
      worker.join();
    }
    workers.clear();
    auto const result = race.take("r");
    check(result.has_value() && result->paths.size() == 1U, "one winner");
  }
  check(race.delivery_count() == 500U, "one delivery per race");
  check(race.ignored_count() == 1500U, "three ignored per race");
}

void test_destruction_while_pending() {
  std::atomic<int> wakes{0};
  dialog_done survivor;
  {
    file_dialogs dialogs;
    dialogs.set_wake([&wakes] { ++wakes; });
    dialogs.set_backend([&survivor](dialog_request const&, dialog_done done) { survivor = std::move(done); });
    (void)dialogs.start("p", {});
  }
  std::thread late{[&survivor] { survivor(chosen({"/late"})); }};
  late.join();
  check(wakes.load() == 0, "no wake after the destruction");

  file_dialogs detached;
  detached.set_wake([&wakes] { ++wakes; });
  detached.set_backend([&survivor](dialog_request const&, dialog_done done) { survivor = std::move(done); });
  (void)detached.start("q", {});
  detached.detach();
  survivor(chosen({"/x"}));
  check(wakes.load() == 0, "no wake after detach");
  check(detached.take("q").has_value(), "the answer is still kept after detach");
}

void test_sdl_answer() {
  using detail::dialog_result_from_sdl;
  auto const failed = dialog_result_from_sdl(nullptr, -1);
  check(failed.status == dialog_status::failed && !failed.error.empty(), "null list is an error");
  char const* const empty[] = {nullptr};
  auto const cancelled = dialog_result_from_sdl(empty, 0);
  check(cancelled.status == dialog_status::cancelled && cancelled.paths.empty(), "empty list is a cancel");
  char const* const two[] = {"/a b", "/c", nullptr};
  auto const ok = dialog_result_from_sdl(two, 2);
  check(ok.status == dialog_status::chosen && ok.paths.size() == 2U && ok.paths[0] == "/a b" && ok.filter == 2,
        "list is the paths");
}

}  // namespace

int main() {
  test_states();
  test_kinds_and_options();
  test_cancel_and_error();
  test_sync_backend();
  test_duplicates_and_reuse();
  test_no_double_delivery();
  test_threads();
  test_destruction_while_pending();
  test_sdl_answer();
  if (g_failures != 0) {
    std::fprintf(stderr, "%d failures\n", g_failures);
    return 1;
  }
  std::puts("test_dialog: ok");
  return 0;
}
