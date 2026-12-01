#pragma once

// System file dialogs (opt-in, MM_UI_DIALOG, implied by MM_UI_GUI). A wrapper of
// the SDL3 file dialogs for an immediate loop. A dialog is async: the system
// calls back from any thread. So a call starts a request once, and the answer
// waits in a slot until the loop takes it, once, in a later frame.
//
// The slots live in a shared core. A callback holds the core, not the program
// that asked, so a dialog that is still open when the program ends is safe.
// `detach` removes the wake function under the same mutex that a callback uses.
//
// The SDL call is a `dialog_backend`, so a test can give a fake one.

#include <SDL3/SDL.h>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace mm::ui {

enum class dialog_kind : std::uint8_t { open_file, save_file, open_folder };

enum class dialog_status : std::uint8_t { idle, pending, chosen, cancelled, failed };

// `pattern` is what SDL takes: extensions without dots, split by ';' ("png;jpg"),
// or "*" for all files.
struct file_filter {
  std::string name;
  std::string pattern;
};

struct dialog_options {
  std::vector<file_filter> filters{};
  std::string default_path{};
  bool many{false};
  std::string title{};
  std::string accept{};
  std::string cancel{};
  std::string parent{};  // id of a window of the program; empty: none
};

struct dialog_request {
  dialog_kind kind{dialog_kind::open_file};
  dialog_options options;
  void* parent_handle{nullptr};  // SDL_Window*, from `options.parent`
};

struct dialog_result {
  dialog_status status{dialog_status::idle};
  std::vector<std::string> paths;
  int filter{-1};  // index in the filters, -1: none or unknown
  std::string error;
};

using dialog_done = std::function<void(dialog_result)>;
using dialog_backend = std::function<void(dialog_request const&, dialog_done)>;

namespace detail {

struct dialog_slot {
  dialog_status status{dialog_status::idle};
  std::uint64_t generation{0};
  dialog_result result;
};

struct dialog_core {
  std::mutex mutex;
  std::unordered_map<std::string, dialog_slot> slots;
  std::function<void()> wake;
  std::uint64_t next_generation{1};
  std::size_t deliveries{0};
  std::size_t ignored{0};
};

// The answer of the system, by the rules of SDL: a null list is an error, an
// empty list is a cancel.
MM_UI_INLINE dialog_result dialog_result_from_sdl(char const* const* list, int filter);
#ifdef MM_UI_BODIES
MM_UI_INLINE dialog_result dialog_result_from_sdl(char const* const* list, int filter) {
  dialog_result result;
  if (list == nullptr) {
    char const* const text = SDL_GetError();
    result.status = dialog_status::failed;
    result.error = text != nullptr && *text != '\0' ? text : "the dialog failed";
    return result;
  }
  for (char const* const* entry = list; *entry != nullptr; ++entry) {
    result.paths.emplace_back(*entry);
  }
  result.status = result.paths.empty() ? dialog_status::cancelled : dialog_status::chosen;
  result.filter = filter;
  return result;
}
#endif

struct sdl_dialog_call {
  dialog_done done;
  std::vector<std::string> names;
  std::vector<std::string> patterns;
  std::vector<SDL_DialogFileFilter> filters;
};

MM_UI_INLINE void SDLCALL sdl_dialog_callback(void* userdata, char const* const* list, int filter);
#ifdef MM_UI_BODIES
MM_UI_INLINE void SDLCALL sdl_dialog_callback(void* userdata, char const* const* list, int filter) {
  std::unique_ptr<sdl_dialog_call> const call{static_cast<sdl_dialog_call*>(userdata)};
  call->done(dialog_result_from_sdl(list, filter));
}
#endif

}  // namespace detail

// The backend that shows the real system dialog. Call it from the thread of the
// loop (SDL asks for the main thread).
MM_UI_INLINE dialog_backend sdl_dialog_backend();
#ifdef MM_UI_BODIES
MM_UI_INLINE dialog_backend sdl_dialog_backend() {
  return [](dialog_request const& request, dialog_done done) {
    auto call = std::make_unique<detail::sdl_dialog_call>();
    call->done = std::move(done);
    auto const& options = request.options;
    for (auto const& entry : options.filters) {
      call->names.push_back(entry.name);
      call->patterns.push_back(entry.pattern);
    }
    for (std::size_t index = 0; index < call->names.size(); ++index) {
      call->filters.push_back({call->names[index].c_str(), call->patterns[index].c_str()});
    }
    SDL_PropertiesID const props = SDL_CreateProperties();
    if (props == 0U) {
      call->done({.status = dialog_status::failed, .paths = {}, .filter = -1, .error = "no properties"});
      return;
    }
    if (request.kind != dialog_kind::open_folder && !call->filters.empty()) {
      SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_FILTERS_POINTER, call->filters.data());
      SDL_SetNumberProperty(props, SDL_PROP_FILE_DIALOG_NFILTERS_NUMBER,
                            static_cast<Sint64>(call->filters.size()));
    }
    if (request.parent_handle != nullptr) {
      SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_WINDOW_POINTER, request.parent_handle);
    }
    if (!options.default_path.empty()) {
      SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_LOCATION_STRING, options.default_path.c_str());
    }
    SDL_SetBooleanProperty(props, SDL_PROP_FILE_DIALOG_MANY_BOOLEAN, options.many);
    if (!options.title.empty()) {
      SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_TITLE_STRING, options.title.c_str());
    }
    if (!options.accept.empty()) {
      SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_ACCEPT_STRING, options.accept.c_str());
    }
    if (!options.cancel.empty()) {
      SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_CANCEL_STRING, options.cancel.c_str());
    }
    SDL_FileDialogType const type = request.kind == dialog_kind::open_file   ? SDL_FILEDIALOG_OPENFILE
                                    : request.kind == dialog_kind::save_file ? SDL_FILEDIALOG_SAVEFILE
                                                                             : SDL_FILEDIALOG_OPENFOLDER;
    SDL_ShowFileDialogWithProperties(type, detail::sdl_dialog_callback, call.release(), props);
    SDL_DestroyProperties(props);
  };
}
#endif

// The slots of the dialogs of one program, by id.
class file_dialogs {
public:
  file_dialogs();

  file_dialogs(file_dialogs const&) = delete;
  file_dialogs& operator=(file_dialogs const&) = delete;
  file_dialogs(file_dialogs&&) = delete;
  file_dialogs& operator=(file_dialogs&&) = delete;

  ~file_dialogs() { detach(); }

  // Called under the mutex of a callback, from any thread: keep it short.
  void set_wake(std::function<void()> wake);

  // After this no callback touches anything of the program. The slots stay.
  void detach();

  void set_backend(dialog_backend backend) { _backend = std::move(backend); }

  [[nodiscard]] bool has_backend() const { return static_cast<bool>(_backend); }

  // Starts a dialog. False when one with this id is pending (nothing happens).
  // A result that nobody took is dropped. A backend that is missing or throws
  // gives `failed`, which the loop takes like any other answer.
  bool start(std::string const& id, dialog_request request);

  // idle (also an unknown id), pending, or the answer that waits to be taken.
  [[nodiscard]] dialog_status status(std::string const& id) const;

  // The answer, once: the slot is idle afterwards.
  [[nodiscard]] std::optional<dialog_result> take(std::string const& id);

  [[nodiscard]] std::size_t pending_count() const;

  [[nodiscard]] std::size_t delivery_count() const;

  [[nodiscard]] std::size_t ignored_count() const;

private:
  static void _deliver(detail::dialog_core& core, std::string const& id, std::uint64_t generation,
                       dialog_result result);

  std::shared_ptr<detail::dialog_core> _core;
  dialog_backend _backend;
};

#ifdef MM_UI_BODIES
MM_UI_INLINE file_dialogs::file_dialogs() : _core{std::make_shared<detail::dialog_core>()} {}

MM_UI_INLINE void file_dialogs::set_wake(std::function<void()> wake) {
  std::scoped_lock const lock{_core->mutex};
  _core->wake = std::move(wake);
}

MM_UI_INLINE void file_dialogs::detach() {
  std::scoped_lock const lock{_core->mutex};
  _core->wake = nullptr;
}

MM_UI_INLINE bool file_dialogs::start(std::string const& id, dialog_request request) {
  std::uint64_t generation = 0;
  {
    std::scoped_lock const lock{_core->mutex};
    auto& slot = _core->slots[id];
    if (slot.status == dialog_status::pending) {
      return false;
    }
    generation = _core->next_generation++;
    slot.status = dialog_status::pending;
    slot.generation = generation;
    slot.result = {};
  }
  auto done = [core = _core, id, generation](dialog_result result) {
    _deliver(*core, id, generation, std::move(result));
  };
  if (!_backend) {
    done({.status = dialog_status::failed, .paths = {}, .filter = -1, .error = "no dialog backend"});
    return true;
  }
  try {
    _backend(request, done);
  } catch (std::exception const& problem) {
    done({.status = dialog_status::failed, .paths = {}, .filter = -1, .error = problem.what()});
  } catch (...) {
    done({.status = dialog_status::failed, .paths = {}, .filter = -1, .error = "the dialog failed"});
  }
  return true;
}

MM_UI_INLINE auto file_dialogs::status(std::string const& id) const -> dialog_status {
  std::scoped_lock const lock{_core->mutex};
  auto const found = _core->slots.find(id);
  return found == _core->slots.end() ? dialog_status::idle : found->second.status;
}

MM_UI_INLINE auto file_dialogs::take(std::string const& id) -> std::optional<dialog_result> {
  std::scoped_lock const lock{_core->mutex};
  auto const found = _core->slots.find(id);
  if (found == _core->slots.end() || found->second.status == dialog_status::idle ||
      found->second.status == dialog_status::pending) {
    return std::nullopt;
  }
  auto result = std::move(found->second.result);
  result.status = found->second.status;
  found->second.status = dialog_status::idle;
  found->second.result = {};
  return result;
}

MM_UI_INLINE std::size_t file_dialogs::pending_count() const {
  std::scoped_lock const lock{_core->mutex};
  std::size_t count = 0;
  for (auto const& entry : _core->slots) {
    count += entry.second.status == dialog_status::pending ? 1U : 0U;
  }
  return count;
}

MM_UI_INLINE std::size_t file_dialogs::delivery_count() const {
  std::scoped_lock const lock{_core->mutex};
  return _core->deliveries;
}

MM_UI_INLINE std::size_t file_dialogs::ignored_count() const {
  std::scoped_lock const lock{_core->mutex};
  return _core->ignored;
}

MM_UI_INLINE void file_dialogs::_deliver(
    detail::dialog_core& core,
    std::string const& id,
    std::uint64_t generation,
    dialog_result result) {
  std::scoped_lock const lock{core.mutex};
  auto const found = core.slots.find(id);
  if (found == core.slots.end() || found->second.status != dialog_status::pending ||
      found->second.generation != generation) {
    ++core.ignored;
    return;
  }
  if (result.status == dialog_status::idle || result.status == dialog_status::pending) {
    result.status = dialog_status::failed;
    result.error = "bad answer";
  }
  found->second.status = result.status;
  found->second.result = std::move(result);
  ++core.deliveries;
  if (core.wake) {
    core.wake();
  }
}
#endif

}  // namespace mm::ui
