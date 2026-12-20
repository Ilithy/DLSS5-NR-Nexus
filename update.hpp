/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>

#include <nlohmann/json.hpp>

#include "brand.h"
#include "update_release.hpp"
#include "preset_dialog.hpp"
#include "version.h"

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "uuid.lib")

namespace renodx::addons::dlss5::update {

struct Settings {
  bool auto_check = true;
  std::filesystem::path download_directory;
  int64_t next_auto_check_utc = 0;
};

struct Snapshot {
  Settings settings;
  std::filesystem::path addon_directory;
  std::shared_ptr<const Release> release;
  CheckState check_state = CheckState::IDLE;
  DownloadState download_state = DownloadState::IDLE;
  bool busy = false;
  bool stale = false;
  uint64_t downloaded_bytes = 0;
  uint64_t download_size = 0;
  std::filesystem::path completed_path;
  int64_t retry_after_utc = 0;
  Failure check_error;
  Failure download_error;
  Failure action_error;
};

namespace internal {

inline bool ValidDirectoryPath(const std::filesystem::path& path) {
  if (path.empty() || !path.is_absolute()
      || std::ranges::any_of(path.native(), [](wchar_t c) { return c < L' '; })
      || path.native().size() > 32'767) return false;
  return WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path.native().data(),
                             static_cast<int>(path.native().size()), nullptr, 0, nullptr, nullptr) > 0;
}

struct FileTransaction {
  HANDLE file = INVALID_HANDLE_VALUE;

  FileTransaction() = default;
  FileTransaction(const FileTransaction&) = delete;
  FileTransaction& operator=(const FileTransaction&) = delete;

  ~FileTransaction() { Discard(); }

  DWORD Discard() {
    if (file == INVALID_HANDLE_VALUE) return ERROR_SUCCESS;
    FILE_DISPOSITION_INFO disposition{.DeleteFile = TRUE};
    const auto marked = SetFileInformationByHandle(file, FileDispositionInfo, &disposition, sizeof(disposition));
    const DWORD error = (marked ? ERROR_SUCCESS : GetLastError());
    const bool closed = CloseHandle(std::exchange(file, INVALID_HANDLE_VALUE)) != FALSE;
    if (error != ERROR_SUCCESS) return error;
    return (closed ? ERROR_SUCCESS : GetLastError());
  }
};

struct TaskResult {
  Failure error;
  std::shared_ptr<const Release> release;
  CheckState check_state = CheckState::FAILED;
  std::wstring etag;
  std::filesystem::path path;
  int64_t retry_after_utc = 0;
};

enum class TaskKind { CHECK, DOWNLOAD, CHOOSE_DIRECTORY, OPEN_DIRECTORY, OPEN_RELEASE };

class Service {
 public:
  explicit Service(std::string endpoint = LATEST_URL, Origin origin = {}, TransferTimeouts timeouts = {})
      : endpoint_(std::move(endpoint)), origin_(origin), timeouts_(timeouts) {}

  ~Service() {
    if (state_.worker != nullptr) {
      CloseHandle(state_.worker);
    }
  }

  void Configure(const Settings& settings, const std::filesystem::path& addon_directory) {
    const auto directory = ValidDirectoryPath(addon_directory) ? addon_directory : std::filesystem::path{};
    auto loaded = settings;
    if (!ValidDirectoryPath(loaded.download_directory)) {
      loaded.download_directory.clear();
    }
    const std::unique_lock lock(state_.mutex);
    state_.snapshot.addon_directory = directory;
    if (!state_.settings_dirty) {
      if (state_.snapshot.check_state == CheckState::CHECKING) {
        loaded.next_auto_check_utc = state_.snapshot.settings.next_auto_check_utc;
      }
      state_.snapshot.settings = std::move(loaded);
    }
  }

  Snapshot GetSnapshot() const {
    const std::shared_lock lock(state_.mutex);
    auto snapshot = state_.snapshot;
    // The task publishes its result before it releases its DLL reference.
    snapshot.busy = state_.worker != nullptr && WaitForSingleObject(state_.worker, 0) != WAIT_OBJECT_0;
    return snapshot;
  }

  std::optional<Settings> TakeSettingsUpdate() {
    const std::unique_lock lock(state_.mutex);
    ReapWorker();
    if (!state_.settings_dirty) return {};
    const auto settings = state_.snapshot.settings;
    state_.settings_dirty = false;
    return settings;
  }

  void SetAutoCheck(bool enabled) {
    const std::unique_lock lock(state_.mutex);
    if (state_.snapshot.settings.auto_check != enabled) {
      state_.snapshot.settings.auto_check = enabled;
      state_.settings_dirty = true;
    }
  }

  bool SetDownloadDirectory(const std::filesystem::path& path, const std::atomic_bool* cancelled = nullptr) {
    if (!path.empty() && !ValidDirectoryPath(path)) return false;
    const std::unique_lock lock(state_.mutex);
    if (cancelled != nullptr && cancelled->load()) return false;
    if (state_.snapshot.settings.download_directory != path) {
      state_.snapshot.settings.download_directory = path;
      state_.settings_dirty = true;
    }
    return true;
  }

  void Shutdown() noexcept { stop_.store(StopReason::DETACH, std::memory_order_relaxed); }

  void OnHostUnload() {
    HANDLE worker = nullptr;
    {
      const std::unique_lock lock(state_.mutex);
      ReapWorker();
      if (state_.worker == nullptr || state_.worker_kind != TaskKind::CHOOSE_DIRECTORY) return;
      state_.picker_cancel->store(true);
      // Retain this thread's identity while posting the close request. Reaping
      // the original handle or a later task must not redirect it to another picker.
      if (!DuplicateHandle(GetCurrentProcess(), state_.worker, GetCurrentProcess(), &worker,
                           0, FALSE, DUPLICATE_SAME_ACCESS)) return;
    }
    EnumThreadWindows(GetThreadId(worker), +[](HWND window, LPARAM param) -> BOOL {
      const auto thread = reinterpret_cast<HANDLE>(param);
      if (WaitForSingleObject(thread, 0) != WAIT_TIMEOUT) return FALSE;
      if (GetWindowThreadProcessId(window, nullptr) == GetThreadId(thread)) {
        PostMessageW(window, WM_CLOSE, 0, 0);
      }
      return TRUE;
    }, reinterpret_cast<LPARAM>(worker));
    CloseHandle(worker);
  }

  bool Start(TaskKind kind, int64_t now_utc = UtcNow(), bool automatic = false, bool completed = false) {
    const std::unique_lock lock(state_.mutex);
    auto& snapshot = state_.snapshot;
    ReapWorker();
    if (IsStopping(stop_)) return false;
    auto& next_auto_check = snapshot.settings.next_auto_check_utc;
    if (automatic) {
      if (state_.startup_seen) return false;
      state_.startup_seen = true;
      if (next_auto_check < 0 || (next_auto_check > now_utc && next_auto_check - now_utc > DAY)) {
        next_auto_check = 0;
        state_.settings_dirty = true;
      }
      if (!snapshot.settings.auto_check || next_auto_check > now_utc) return false;
    }
    if (state_.worker != nullptr || (kind == TaskKind::CHECK && snapshot.retry_after_utc > now_utc)) return false;
    const auto& directory = (snapshot.settings.download_directory.empty()
                                 ? snapshot.addon_directory
                                 : snapshot.settings.download_directory);
    auto task = std::make_unique<Task>(Task{.service = this,
                                           .kind = kind,
                                           .now_utc = now_utc,
                                           .release = snapshot.release});
    switch (kind) {
      case TaskKind::CHECK:
        task->etag = state_.etag;
        break;
      case TaskKind::DOWNLOAD:
        if (!snapshot.release || !snapshot.release->asset) return false;
        task->directory = directory;
        task->retry_after_utc = snapshot.retry_after_utc;
        break;
      case TaskKind::CHOOSE_DIRECTORY:
        task->directory = directory;
        task->fallback_directory = snapshot.addon_directory;
        task->picker_cancel = std::make_shared<std::atomic_bool>(false);
        break;
      case TaskKind::OPEN_DIRECTORY:
        if (completed && snapshot.completed_path.empty()) return false;
        task->directory = (completed ? snapshot.completed_path.parent_path() : directory);
        break;
      case TaskKind::OPEN_RELEASE:
        if (!snapshot.release) return false;
        break;
    }

    DWORD os_code = 0;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                            reinterpret_cast<LPCWSTR>(&Worker), &task->module)) {
      os_code = GetLastError();
    } else {
      if (const HANDLE thread = create_thread(nullptr, 0, &Worker, task.get(), 0, nullptr)) {
        state_.picker_cancel = task->picker_cancel;
        task.release();
        state_.worker = thread;
        state_.worker_kind = kind;
      } else {
        os_code = GetLastError();
        FreeLibrary(task->module);
      }
    }
    const bool started = task == nullptr;
    const Failure error = (started ? Failure{} : Failure{.code = Error::THREAD_START, .os_code = os_code});
    switch (kind) {
      case TaskKind::CHECK:
        next_auto_check = now_utc + HOUR;
        state_.settings_dirty = true;
        snapshot.check_state = (started ? CheckState::CHECKING : CheckState::FAILED);
        snapshot.check_error = error;
        if (!started) {
          snapshot.stale = snapshot.release != nullptr;
        }
        break;
      case TaskKind::DOWNLOAD:
        snapshot.download_state = (started ? DownloadState::DOWNLOADING : DownloadState::FAILED);
        snapshot.download_error = error;
        snapshot.downloaded_bytes = 0;
        snapshot.download_size = snapshot.release->asset->size;
        snapshot.completed_path.clear();
        break;
      default:
        snapshot.action_error = error;
        break;
    }
    return started;
  }

  // Same worker entry and network path are exercised by the independent CPU suite.
  decltype(&CreateThread) create_thread = CreateThread;

 private:
  struct State {
    mutable std::shared_mutex mutex;
    Snapshot snapshot;
    std::wstring etag;
    HANDLE worker = nullptr;
    TaskKind worker_kind = TaskKind::CHECK;
    std::shared_ptr<std::atomic_bool> picker_cancel;
    bool settings_dirty = false;
    bool startup_seen = false;
  };

  struct Task {
    Service* service;
    TaskKind kind;
    int64_t now_utc;
    std::shared_ptr<const Release> release;
    std::wstring etag;
    std::filesystem::path directory;
    std::filesystem::path fallback_directory;
    std::shared_ptr<std::atomic_bool> picker_cancel;
    int64_t retry_after_utc = 0;
    HMODULE module = nullptr;
    TransferClock::time_point started_at = TransferClock::now();

    int64_t CurrentUtc() const {
      const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(TransferClock::now() - started_at);
      return now_utc + elapsed.count();
    }
  };

  State state_;
  const std::string endpoint_;
  const Origin origin_;
  const TransferTimeouts timeouts_;
  std::atomic<StopReason> stop_{StopReason::NONE};

  // The caller owns the state lock. Completion includes release of the worker's DLL reference.
  void ReapWorker() {
    if (state_.worker != nullptr && WaitForSingleObject(state_.worker, 0) == WAIT_OBJECT_0) {
      CloseHandle(std::exchange(state_.worker, nullptr));
      state_.picker_cancel.reset();
    }
  }

  static DWORD WINAPI Worker(void* parameter) {
    HMODULE module = nullptr;
    {
      // Wait for Start to finish publishing the task before taking its ownership.
      auto* work = static_cast<Task*>(parameter);
      auto& service = *work->service;
      {
        const std::shared_lock lock(service.state_.mutex);
      }
      const std::unique_ptr<Task> task(work);
      module = task->module;
      TaskResult result;
      try {
        if (IsStopping(service.stop_)) {
          result.error.code = Error::CANCELLED;
        } else {
          result = [&]() -> TaskResult {
            namespace dialogs = presets::dialogs;
            switch (task->kind) {
              case TaskKind::CHECK: {
                const auto deadline = TransferClock::now() + service.timeouts_.check;
                const auto response = OpenResponse(service.origin_, service.endpoint_, false, task->etag, service.stop_, deadline);
                if (response.error.code != Error::NONE) return {.error = response.error};
                if (const auto retry = response.RetryAfter(task->CurrentUtc()); retry != 0) {
                  return {.error = {.code = Error::RATE_LIMITED, .http_status = response.status}, .retry_after_utc = retry};
                }
                TaskResult result;
                switch (response.status) {
                  case 200: {
                    std::string body;
                    result.error = ReadBody(response, MAX_RELEASE_BYTES, Error::RESPONSE_TOO_LARGE, service.stop_, deadline,
                                            [&](const char* data, DWORD bytes) -> Failure {
                                              body.append(data, bytes);
                                              return {};
                                            });
                    if (result.error.code != Error::NONE) return result;
                    auto release = ParseRelease(body, service.origin_);
                    if (release) {
                      result.release = std::make_shared<const Release>(std::move(*release));
                      result.etag = response.Header(WINHTTP_QUERY_ETAG);
                      auto tag = std::wstring_view(result.etag);
                      if (tag.starts_with(L"W/")) {
                        tag.remove_prefix(2);
                      }
                      DWORD next_header = 1;
                      DWORD unused_bytes = 0;
                      // Multiple ETag fields and lists cannot identify one cached representation.
                      if (tag.size() < 2 || tag.front() != L'"' || tag.back() != L'"'
                          || !std::ranges::all_of(tag.substr(1, tag.size() - 2), [](wchar_t c) {
                               return c >= L'!' && c <= L'~' && c != L'"';
                             })
                          || WinHttpQueryHeaders(response.request.get(), WINHTTP_QUERY_ETAG, WINHTTP_HEADER_NAME_BY_INDEX,
                                                 nullptr, &unused_bytes, &next_header)
                          || GetLastError() != ERROR_WINHTTP_HEADER_NOT_FOUND) {
                        result.etag.clear();
                      }
                    }
                    break;
                  }
                  case 304:
                    if (!task->etag.empty()) {
                      result.release = task->release;
                      result.etag = task->etag;
                    }
                    break;
                  case 404:
                    return {.error = {.code = Error::NO_RELEASE, .http_status = response.status}};
                  default:
                    return {.error = {.code = Error::HTTP_STATUS, .http_status = response.status}};
                }
                const auto local = ParseVersion(NR_NEXUS_VERSION);
                if (!result.release || !local) return {.error = {.code = Error::INVALID_RELEASE, .http_status = response.status}};
                result.check_state = CompareVersions(*local, *ParseVersion(result.release->version));
                return result;
              }
              case TaskKind::DOWNLOAD: {
                const auto& asset = *task->release->asset;
                const auto fail_file = [](Error error, DWORD os_code) -> TaskResult {
                  return {.error = {.code = error, .os_code = os_code}};
                };
                if (task->directory.empty()) return fail_file(Error::DIRECTORY_UNAVAILABLE, ERROR_PATH_NOT_FOUND);
                const DWORD attributes = GetFileAttributesW(task->directory.c_str());
                if (attributes == INVALID_FILE_ATTRIBUTES) return fail_file(Error::DIRECTORY_UNAVAILABLE, GetLastError());
                if (!(attributes & FILE_ATTRIBUTE_DIRECTORY)) return fail_file(Error::DIRECTORY_UNAVAILABLE, ERROR_DIRECTORY);
                const auto final_path = task->directory / std::wstring(asset.name.begin(), asset.name.end());
                enum class Existing { ABSENT, MATCH, CONFLICT, UNREADABLE };
                const auto existing = [&](DWORD* os_code) {
                  WIN32_FILE_ATTRIBUTE_DATA data{};
                  if (!GetFileAttributesExW(final_path.c_str(), GetFileExInfoStandard, &data)) {
                    *os_code = GetLastError();
                    if (*os_code == ERROR_FILE_NOT_FOUND) return Existing::ABSENT;
                    return Existing::UNREADABLE;
                  }
                  if ((data.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0) {
                    return Existing::CONFLICT;
                  }
                  ULARGE_INTEGER size{};
                  size.LowPart = data.nFileSizeLow;
                  size.HighPart = data.nFileSizeHigh;
                  return size.QuadPart == asset.size ? Existing::MATCH : Existing::CONFLICT;
                };
                const auto complete = [&]() -> TaskResult {
                  const std::unique_lock lock(service.state_.mutex);
                  service.state_.snapshot.downloaded_bytes = asset.size;
                  return {.path = final_path};
                };
                DWORD os_code = 0;
                switch (existing(&os_code)) {
                  case Existing::MATCH: return complete();
                  case Existing::CONFLICT: return fail_file(Error::FILE_CONFLICT, ERROR_FILE_EXISTS);
                  case Existing::UNREADABLE: return fail_file(Error::FILE_IO, os_code);
                  case Existing::ABSENT: break;
                }

                if (task->retry_after_utc > task->now_utc) return {.error = {.code = Error::RATE_LIMITED}};
                GUID id{};
                wchar_t suffix[40];
                const HRESULT id_status = CoCreateGuid(&id);
                if (FAILED(id_status)) return fail_file(Error::FILE_IO, static_cast<DWORD>(id_status));
                if (StringFromGUID2(id, suffix, static_cast<int>(std::size(suffix))) == 0) {
                  return fail_file(Error::FILE_IO, ERROR_INSUFFICIENT_BUFFER);
                }
                const auto part_path = final_path.native() + L"." + suffix + L".nr-nexus.part";
                FileTransaction temporary;
                // Hold one exclusive handle through rename and obtain cleanup rights before writing.
                temporary.file = CreateFileW(part_path.c_str(), GENERIC_WRITE | FILE_READ_ATTRIBUTES | DELETE,
                                             0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (temporary.file == INVALID_HANDLE_VALUE) return fail_file(Error::FILE_IO, GetLastError());

                const auto deadline = TransferClock::now() + service.timeouts_.download;
                const auto response = OpenResponse(service.origin_, asset.url, true, {}, service.stop_, deadline);
                if (response.error.code != Error::NONE) return {.error = response.error};
                if (const auto retry = response.RetryAfter(task->CurrentUtc()); retry != 0) {
                  return {.error = {.code = Error::RATE_LIMITED, .http_status = response.status}, .retry_after_utc = retry};
                }
                if (response.status != 200) return {.error = {.code = Error::HTTP_STATUS, .http_status = response.status}};
                uint64_t written = 0;
                const auto error = ReadBody(response, asset.size, Error::SIZE_MISMATCH, service.stop_, deadline,
                                            [&](const char* data, DWORD bytes) -> Failure {
                                              DWORD count = 0;
                                              if (!WriteFile(temporary.file, data, bytes, &count, nullptr)) {
                                                return {.code = Error::FILE_IO, .os_code = GetLastError()};
                                              }
                                              if (count != bytes) return {.code = Error::FILE_IO, .os_code = ERROR_WRITE_FAULT};
                                              written += count;
                                              const std::unique_lock lock(service.state_.mutex);
                                              service.state_.snapshot.downloaded_bytes = written;
                                              return {};
                                            });
                if (error.code != Error::NONE) return {.error = error};
                if (IsStopping(service.stop_)) return {.error = {.code = Error::CANCELLED}};
                LARGE_INTEGER file_size{};
                if (!GetFileSizeEx(temporary.file, &file_size)) return fail_file(Error::FILE_IO, GetLastError());
                if (static_cast<uint64_t>(file_size.QuadPart) != asset.size) {
                  return {.error = {.code = Error::SIZE_MISMATCH, .http_status = response.status}};
                }
                if (!FlushFileBuffers(temporary.file)) return fail_file(Error::FILE_IO, GetLastError());
                if (IsStopping(service.stop_)) return {.error = {.code = Error::CANCELLED}};

                const auto& destination = final_path.native();
                const auto name_bytes = destination.size() * sizeof(wchar_t);
                const auto rename_bytes = sizeof(FILE_RENAME_INFO) + name_bytes;
                const auto rename_buffer = std::make_unique<std::byte[]>(rename_bytes);
                auto* rename = reinterpret_cast<FILE_RENAME_INFO*>(rename_buffer.get());
                rename->ReplaceIfExists = FALSE;
                rename->RootDirectory = nullptr;
                rename->FileNameLength = static_cast<DWORD>(name_bytes);
                std::memcpy(rename_buffer.get() + offsetof(FILE_RENAME_INFO, FileName),
                            destination.c_str(), name_bytes + sizeof(wchar_t));
                if (SetFileInformationByHandle(temporary.file, FileRenameInfo, rename, static_cast<DWORD>(rename_bytes))) {
                  if (!CloseHandle(std::exchange(temporary.file, INVALID_HANDLE_VALUE))) {
                    return fail_file(Error::FILE_IO, GetLastError());
                  }
                  return complete();
                }
                const DWORD move_error = GetLastError();
                switch (existing(&os_code)) {
                  case Existing::MATCH:
                    if (const DWORD cleanup_error = temporary.Discard(); cleanup_error != ERROR_SUCCESS) {
                      return fail_file(Error::FILE_IO, cleanup_error);
                    }
                    return complete();
                  case Existing::CONFLICT: return fail_file(Error::FILE_CONFLICT, move_error);
                  default: return fail_file(Error::FILE_IO, move_error);
                }
              }
              case TaskKind::CHOOSE_DIRECTORY: {
                if (task->picker_cancel->load()) return {};
                active_picker_cancel = task->picker_cancel.get();
                const auto release_hook = +[](HHOOK hook) {
                  UnhookWindowsHookEx(hook);
                  active_picker_cancel = nullptr;
                };
                // Cancellation belongs to this task, including the interval before
                // Show creates a window. The hook is limited to this pinned worker.
                std::unique_ptr<std::remove_pointer_t<HHOOK>, decltype(release_hook)> picker_hook(
                    SetWindowsHookExW(WH_CBT, +[](int code, WPARAM window, LPARAM data) -> LRESULT {
                      if (code >= 0 && active_picker_cancel != nullptr && active_picker_cancel->load()) {
                        bool close = code == HCBT_ACTIVATE;
                        if (code == HCBT_CREATEWND) {
                          const auto* created = reinterpret_cast<const CBT_CREATEWNDW*>(data);
                          close = (created->lpcs->style & (WS_CHILD | WS_VISIBLE)) == WS_VISIBLE;
                        }
                        if (close) {
                          PostMessageW(reinterpret_cast<HWND>(window), WM_CLOSE, 0, 0);
                        }
                      }
                      return CallNextHookEx(nullptr, code, window, data);
                    }, nullptr, GetCurrentThreadId()), release_hook);
                if (!picker_hook) {
                  active_picker_cancel = nullptr;
                  return {.error = {.code = Error::DIALOG, .os_code = GetLastError()}};
                }
                const auto available = [](const std::filesystem::path& path) {
                  std::error_code error;
                  return !path.empty() && std::filesystem::is_directory(path, error);
                };
                auto initial = task->directory;
                if (!available(initial)) {
                  initial = task->fallback_directory;
                  if (!available(initial)) {
                    initial.clear();
                  }
                }
                if (task->picker_cancel->load()) return {};
                auto chosen = dialogs::Choose(dialogs::Kind::FOLDER, initial);
                if (chosen.cancelled || task->picker_cancel->load()) return {};
                if (!chosen.error.empty() || chosen.path.empty()) return {.error = {.code = Error::DIALOG}};
                return {.path = std::move(chosen.path)};
              }
              case TaskKind::OPEN_DIRECTORY: {
                std::error_code error;
                if (!ValidDirectoryPath(task->directory) || !std::filesystem::is_directory(task->directory, error)) {
                  return {.error = {.code = Error::DIRECTORY_UNAVAILABLE, .os_code = static_cast<uint32_t>(error.value())}};
                }
                if (!dialogs::OpenFolder(task->directory, nullptr)) return {.error = {.code = Error::SHELL}};
                return {};
              }
              case TaskKind::OPEN_RELEASE: {
                http::Url parts;
                if (!TrustedUrl(task->release->html_url, service.origin_, UrlUse::RELEASE_PAGE, &parts)) {
                  return {.error = {.code = Error::INVALID_URL}};
                }
                const std::wstring url(task->release->html_url.begin(), task->release->html_url.end());
                dialogs::internal::Apartment apartment;
                if (FAILED(apartment.status)) {
                  return {.error = {.code = Error::SHELL, .os_code = static_cast<uint32_t>(apartment.status)}};
                }
                const auto shell_status = reinterpret_cast<INT_PTR>(
                    dialogs::internal::shell_execute(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
                if (shell_status <= 32) return {.error = {.code = Error::SHELL, .os_code = static_cast<uint32_t>(shell_status)}};
                return {};
              }
            }
            return {.error = {.code = Error::INTERNAL}};
          }();
        }
        if (task->kind == TaskKind::CHOOSE_DIRECTORY && !result.path.empty()
            && !IsStopping(service.stop_)
            && !service.SetDownloadDirectory(result.path, task->picker_cancel.get())) {
          if (!task->picker_cancel->load()) {
            result.error.code = Error::DIALOG;
          }
        }
      } catch (...) {
        result.error.code = Error::INTERNAL;
      }
      const std::unique_lock lock(service.state_.mutex);
      auto& snapshot = service.state_.snapshot;
      if (result.retry_after_utc > snapshot.retry_after_utc) {
        snapshot.retry_after_utc = result.retry_after_utc;
      }
      switch (task->kind) {
        case TaskKind::CHECK:
          snapshot.check_error = result.error;
          if (result.error.code == Error::NONE) {
            snapshot.release = std::move(result.release);
            service.state_.etag = std::move(result.etag);
            snapshot.settings.next_auto_check_utc = task->CurrentUtc() + DAY;
            service.state_.settings_dirty = true;
          }
          snapshot.check_state = result.check_state;
          snapshot.stale = result.error.code != Error::NONE && snapshot.release != nullptr;
          break;
        case TaskKind::DOWNLOAD:
          snapshot.download_error = result.error;
          snapshot.download_state = (result.error.code == Error::NONE ? DownloadState::COMPLETED : DownloadState::FAILED);
          snapshot.completed_path = std::move(result.path);
          break;
        default:
          snapshot.action_error = result.error;
          break;
      }
    }
    FreeLibraryAndExitThread(module, 0);
  }
};

inline Service service;

}  // namespace internal

inline void Configure(const Settings& settings, const std::filesystem::path& addon_directory) {
  internal::service.Configure(settings, addon_directory);
}
inline Snapshot GetSnapshot() { return internal::service.GetSnapshot(); }
inline std::optional<Settings> TakeSettingsUpdate() { return internal::service.TakeSettingsUpdate(); }
inline void SetAutoCheck(bool enabled) { internal::service.SetAutoCheck(enabled); }
inline bool SetDownloadDirectory(const std::filesystem::path& path) { return internal::service.SetDownloadDirectory(path); }
inline bool OnStartup(int64_t now_utc = UtcNow()) { return internal::service.Start(internal::TaskKind::CHECK, now_utc, true); }
inline bool StartCheck(int64_t now_utc = UtcNow()) { return internal::service.Start(internal::TaskKind::CHECK, now_utc); }
inline bool StartDownload() { return internal::service.Start(internal::TaskKind::DOWNLOAD); }
inline bool ChooseDirectory() { return internal::service.Start(internal::TaskKind::CHOOSE_DIRECTORY); }
inline bool OpenDirectory(bool completed) { return internal::service.Start(internal::TaskKind::OPEN_DIRECTORY, UtcNow(), false, completed); }
inline bool OpenRelease() { return internal::service.Start(internal::TaskKind::OPEN_RELEASE); }
inline void OnHostUnload() { internal::service.OnHostUnload(); }
inline void Shutdown() noexcept { internal::service.Shutdown(); }

}  // namespace renodx::addons::dlss5::update
