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
#include "http_winhttp.hpp"
#include "version.h"

namespace renodx::addons::dlss5::update {

struct Asset {
  std::string name;
  uint64_t size = 0;
  std::string url;
  uint64_t id = 0;
};

struct Release {
  std::string version;
  std::string tag;
  std::string published_at;
  std::string body;
  std::string html_url;
  std::optional<Asset> asset;
};

enum class CheckState { IDLE, CHECKING, UPDATE_AVAILABLE, UP_TO_DATE, AHEAD, FAILED };
enum class DownloadState { IDLE, DOWNLOADING, COMPLETED, FAILED };
enum class Error {
  NONE,
  THREAD_START,
  CANCELLED,
  INVALID_URL,
  NETWORK,
  HTTP_STATUS,
  RATE_LIMITED,
  NO_RELEASE,
  INVALID_RELEASE,
  RESPONSE_TOO_LARGE,
  REDIRECT,
  DIRECTORY_UNAVAILABLE,
  FILE_CONFLICT,
  FILE_IO,
  SIZE_MISMATCH,
  DIALOG,
  SHELL,
  INTERNAL,
};

struct Failure {
  Error code = Error::NONE;
  uint32_t os_code = 0;
  uint32_t http_status = 0;
};

inline int64_t UtcNow() {
  return std::chrono::duration_cast<std::chrono::seconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

namespace internal {

constexpr char LATEST_URL[] = "https://api.github.com/repos/williamstosh/DLSS5-NR-Nexus/releases/latest";
constexpr int64_t HOUR = 3600;
constexpr int64_t DAY = 24 * HOUR;
constexpr size_t MAX_RELEASE_BYTES = 1024 * 1024;
using TransferClock = std::chrono::steady_clock;

enum class StopReason { NONE, DETACH };
static thread_local const std::atomic_bool* active_picker_cancel = nullptr;

inline bool IsStopping(const std::atomic<StopReason>& stop) {
  return stop.load(std::memory_order_relaxed) != StopReason::NONE;
}

struct TransferTimeouts {
  TransferClock::duration check = std::chrono::seconds(60);
  TransferClock::duration download = std::chrono::minutes(15);
};

template <typename Integer, typename Character>
bool Decimal(std::basic_string_view<Character> text, Integer* number) {
  if (text.empty()) return false;
  Integer value = 0;
  for (const auto c : text) {
    if (c < '0' || c > '9') return false;
    const auto digit = static_cast<Integer>(c - '0');
    if (value > ((std::numeric_limits<Integer>::max)() - digit) / 10) return false;
    value = static_cast<Integer>(value * 10 + digit);
  }
  *number = value;
  return true;
}

struct Version {
  std::array<uint16_t, 3> core{};
  bool prerelease = false;
};

inline std::optional<Version> ParseVersion(std::string_view text) {
  Version version;
  const auto separator = text.find_first_of("-+");
  auto core = text.substr(0, separator);
  for (size_t i = 0; i < version.core.size(); ++i) {
    const auto dot = core.find('.');
    const auto part = core.substr(0, dot);
    if ((dot == core.npos) != (i + 1 == version.core.size())
        || (part.size() > 1 && part[0] == '0') || !Decimal(part, &version.core[i])) return {};
    if (dot != core.npos) {
      core.remove_prefix(dot + 1);
    }
  }
  if (separator == text.npos) return version;

  auto suffix = text.substr(separator);
  version.prerelease = suffix.front() == '-';
  if (version.prerelease) {
    suffix.remove_prefix(1);
  }
  const auto valid_identifiers = [](std::string_view ids, bool prerelease) {
    for (;;) {
      const auto dot = ids.find('.');
      const auto id = ids.substr(0, dot);
      if (id.empty()) return false;
      bool numeric = true;
      for (const char c : id) {
        if (c >= '0' && c <= '9') continue;
        numeric = false;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-')) return false;
      }
      if (prerelease && numeric && id.size() > 1 && id[0] == '0') return false;
      if (dot == ids.npos) return true;
      ids.remove_prefix(dot + 1);
    }
  };
  const auto build = suffix.find('+');
  if (version.prerelease && !valid_identifiers(suffix.substr(0, build), true)) return {};
  if (build != suffix.npos && !valid_identifiers(suffix.substr(build + 1), false)) return {};
  return version;
}

inline CheckState CompareVersions(const Version& local, const Version& latest) {
  if (local.core > latest.core) return CheckState::AHEAD;
  if (local.core < latest.core || local.prerelease) return CheckState::UPDATE_AVAILABLE;
  return CheckState::UP_TO_DATE;
}

enum class UrlUse { API, ASSET, REDIRECT, RELEASE_PAGE };

// A nonzero port belongs only to an explicitly constructed test service.
struct Origin {
  INTERNET_PORT loopback_port = 0;

  bool Allows(const http::Url& url, UrlUse use) const {
    if (loopback_port != 0) {
      return !url.secure && url.host == L"127.0.0.1" && url.port == loopback_port;
    }
    if (!url.secure || url.port != INTERNET_DEFAULT_HTTPS_PORT) return false;
    switch (use) {
      case UrlUse::API:
        return url.host == L"api.github.com";
      case UrlUse::ASSET:
        return url.host == L"github.com";
      case UrlUse::REDIRECT:
        return url.host == L"release-assets.githubusercontent.com" || url.host == L"objects.githubusercontent.com";
      case UrlUse::RELEASE_PAGE:
        return url.host == L"github.com"
            && url.path.starts_with(L"/williamstosh/DLSS5-NR-Nexus/releases/tag/");
    }
    return false;
  }
};

inline bool TrustedUrl(std::string_view url, const Origin& origin, UrlUse use, http::Url* parts) {
  if (url.size() > 8192 || !std::ranges::all_of(url, [](char c) { return c > ' ' && c <= '~'; })) return false;
  return http::ParseUrl(std::wstring(url.begin(), url.end()), parts) && origin.Allows(*parts, use);
}

inline std::optional<Release> ParseRelease(std::string_view input, const Origin& origin) {
  using Json = nlohmann::json;
  const auto json = Json::parse(input, nullptr, false);
  if (!json.is_object()) return {};
  const auto read_string = [](const Json& object, const char* key) -> const std::string* {
    const auto entry = object.find(key);
    if (entry == object.end()) return nullptr;
    return entry->get_ptr<const std::string*>();
  };
  const auto flag_is_false = [&](const char* key) {
    const auto entry = json.find(key);
    return entry != json.end() && entry->is_boolean() && !entry->get<bool>();
  };
  const auto* tag = read_string(json, "tag_name");
  const auto* published_at = read_string(json, "published_at");
  const auto* html_url = read_string(json, "html_url");
  const auto assets = json.find("assets");
  if (!flag_is_false("draft") || !flag_is_false("prerelease") || tag == nullptr
      || published_at == nullptr || published_at->empty() || html_url == nullptr
      || assets == json.end() || !assets->is_array()) return {};
  std::string_view version = *tag;
  if (version.starts_with('v')) {
    version.remove_prefix(1);
  }
  const auto parsed = ParseVersion(version);
  http::Url page;
  if (!parsed || parsed->prerelease || !TrustedUrl(*html_url, origin, UrlUse::RELEASE_PAGE, &page)) return {};
  const auto body = json.find("body");
  if (body != json.end() && !body->is_null() && !body->is_string()) return {};
  Release release = {.version = std::string(version),
                     .tag = *tag,
                     .published_at = *published_at,
                     .body = (body != json.end() && body->is_string() ? body->get<std::string>() : std::string{}),
                     .html_url = *html_url};
  const auto prefix = std::string("NR-Nexus-v") + release.version + "-";
  constexpr std::string_view suffix = "-windows-x64.zip";
  bool matched_name = false;
  for (const auto& entry : *assets) {
    if (!entry.is_object()) continue;
    const auto* name = read_string(entry, "name");
    const auto* state = read_string(entry, "state");
    if (name == nullptr || state == nullptr || *state != "uploaded"
        || !name->starts_with(prefix) || !name->ends_with(suffix)
        || name->size() < prefix.size() + suffix.size() + 8) continue;
    const auto sha = std::string_view(*name).substr(prefix.size(), name->size() - prefix.size() - suffix.size());
    if (!std::ranges::all_of(sha, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); })) continue;
    if (matched_name) {
      release.asset.reset();
      break;
    }
    matched_name = true;
    const auto* url = read_string(entry, "browser_download_url");
    const auto size = entry.find("size");
    const auto id = entry.find("id");
    http::Url download;
    if (url == nullptr || size == entry.end() || id == entry.end()
        || !size->is_number_unsigned() || !id->is_number_unsigned()
        || !TrustedUrl(*url, origin, UrlUse::ASSET, &download)) continue;
    if (size->get<uint64_t>() != 0 && id->get<uint64_t>() != 0) {
      release.asset = Asset{.name = *name, .size = size->get<uint64_t>(), .url = *url, .id = id->get<uint64_t>()};
    }
  }
  return release;
}

struct Response {
  http::Handle session;
  http::Handle connection;
  http::Handle request;
  DWORD status = 0;
  Failure error;

  std::wstring Header(DWORD query, const wchar_t* name = WINHTTP_HEADER_NAME_BY_INDEX) const {
    DWORD bytes = 0;
    if (WinHttpQueryHeaders(request.get(), query, name, nullptr, &bytes, WINHTTP_NO_HEADER_INDEX)
        || GetLastError() != ERROR_INSUFFICIENT_BUFFER || bytes > 8193 * sizeof(wchar_t)) return {};
    std::wstring value(bytes / sizeof(wchar_t), L'\0');
    if (!WinHttpQueryHeaders(request.get(), query, name, value.data(), &bytes, WINHTTP_NO_HEADER_INDEX)) return {};
    value.resize(bytes / sizeof(wchar_t));
    return value;
  }

  int64_t RetryAfter(int64_t now_utc) const {
    if (status != 403 && status != 429) return 0;
    const auto retry = Header(WINHTTP_QUERY_RETRY_AFTER);
    const bool exhausted = Header(WINHTTP_QUERY_CUSTOM, L"X-RateLimit-Remaining") == L"0";
    if (status == 403 && retry.empty() && !exhausted) return 0;
    int64_t seconds = 0;
    if (Decimal(std::wstring_view(retry), &seconds) && seconds > 0
        && now_utc <= (std::numeric_limits<int64_t>::max)() - seconds) return now_utc + seconds;
    SYSTEMTIME utc{};
    FILETIME timestamp{};
    if (!retry.empty() && WinHttpTimeToSystemTime(retry.c_str(), &utc) && SystemTimeToFileTime(&utc, &timestamp)) {
      ULARGE_INTEGER ticks{};
      ticks.LowPart = timestamp.dwLowDateTime;
      ticks.HighPart = timestamp.dwHighDateTime;
      const auto epoch = static_cast<int64_t>(ticks.QuadPart / 10'000'000) - 11'644'473'600;
      if (epoch > now_utc) return epoch;
    }
    const auto reset = Header(WINHTTP_QUERY_CUSTOM, L"X-RateLimit-Reset");
    if (Decimal(std::wstring_view(reset), &seconds) && seconds > now_utc) return seconds;
    return now_utc + 60;
  }
};

inline Response OpenResponse(const Origin& origin, std::string_view url, bool download,
                             const std::wstring& etag, const std::atomic<StopReason>& stop,
                             TransferClock::time_point deadline) {
  Response response;
  const auto fail = [&](Error code, DWORD os_code = 0) {
    response.error = {.code = code, .os_code = os_code, .http_status = response.status};
    return std::move(response);
  };
  http::Url parts;
  if (!TrustedUrl(url, origin, (download ? UrlUse::ASSET : UrlUse::API), &parts)) return fail(Error::INVALID_URL);
  if (IsStopping(stop)) return fail(Error::CANCELLED);
  DWORD os_code = 0;
  response.session = http::OpenSession(L"" NR_NEXUS_NAME L"/" NR_NEXUS_VERSION, parts.loopback, &os_code);
  if (!response.session) return fail(Error::NETWORK, os_code);
  if (!WinHttpSetTimeouts(response.session.get(), 5'000, 10'000, 15'000, 15'000)) {
    return fail(Error::NETWORK, GetLastError());
  }
  std::wstring headers;
  if (!download) {
    headers = L"Accept: application/vnd.github+json\r\nX-GitHub-Api-Version: 2022-11-28\r\n";
    if (!etag.empty()) {
      headers += L"If-None-Match: " + etag + L"\r\n";
    }
  }
  for (int hops = 0;; ++hops) {
    response.status = 0;
    if (IsStopping(stop)) return fail(Error::CANCELLED);
    if (TransferClock::now() >= deadline) return fail(Error::NETWORK, ERROR_WINHTTP_TIMEOUT);
    response.connection.reset(WinHttpConnect(response.session.get(), parts.host.c_str(), parts.port, 0));
    if (!response.connection) return fail(Error::NETWORK, GetLastError());
    response.request.reset(WinHttpOpenRequest(response.connection.get(), L"GET", parts.path.c_str(), nullptr,
                                               WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                               parts.secure ? WINHTTP_FLAG_SECURE : 0));
    if (!response.request || !http::DisableAmbientFeatures(response.request.get())
        || !WinHttpSendRequest(response.request.get(), headers.c_str(), static_cast<DWORD>(headers.size()),
                               WINHTTP_NO_REQUEST_DATA, 0, 0, 0)
        || !WinHttpReceiveResponse(response.request.get(), nullptr)
        || !http::QueryStatus(response.request.get(), &response.status)) return fail(Error::NETWORK, GetLastError());
    if (TransferClock::now() >= deadline) return fail(Error::NETWORK, ERROR_WINHTTP_TIMEOUT);
    if (response.status < 300 || response.status >= 400 || response.status == 304) return response;
    if (!download || hops == 5
        || (response.status != 301 && response.status != 302 && response.status != 303
            && response.status != 307 && response.status != 308)) return fail(Error::REDIRECT);

    auto location = response.Header(WINHTTP_QUERY_LOCATION);
    if (location.empty()) return fail(Error::REDIRECT);
    if (location.find(L"://") == location.npos || location.starts_with(L"//")) {
      std::wstring target = (parts.secure ? L"https://" : L"http://");
      if (location.starts_with(L"//")) {
        target += location.substr(2);
      } else {
        target += parts.host;
        if (!parts.secure || parts.port != INTERNET_DEFAULT_HTTPS_PORT) {
          target += L":" + std::to_wstring(parts.port);
        }
        if (!location.starts_with(L'/')) {
          const auto path = parts.path.substr(0, parts.path.find(L'?'));
          target += path.substr(0, location.starts_with(L'?') ? path.size() : path.rfind(L'/') + 1);
        }
        target += location;
      }
      location = std::move(target);
    }
    if (!http::ParseUrl(location, &parts) || !origin.Allows(parts, UrlUse::REDIRECT)) return fail(Error::REDIRECT);
    response.request.reset();
  }
}

template <typename Sink>
Failure ReadBody(const Response& response, uint64_t limit, Error limit_error, const std::atomic<StopReason>& stop,
                 TransferClock::time_point deadline, Sink sink) {
  std::array<char, 64 * 1024> chunk;
  uint64_t received = 0;
  for (;;) {
    if (IsStopping(stop)) return {.code = Error::CANCELLED};
    if (TransferClock::now() >= deadline) {
      return {.code = Error::NETWORK, .os_code = ERROR_WINHTTP_TIMEOUT, .http_status = response.status};
    }
    DWORD bytes = 0;
    if (!WinHttpReadData(response.request.get(), chunk.data(), static_cast<DWORD>(chunk.size()), &bytes)) {
      return {.code = Error::NETWORK, .os_code = GetLastError(), .http_status = response.status};
    }
    if (IsStopping(stop)) return {.code = Error::CANCELLED};
    if (TransferClock::now() >= deadline) {
      return {.code = Error::NETWORK, .os_code = ERROR_WINHTTP_TIMEOUT, .http_status = response.status};
    }
    if (bytes == 0) return {};
    if (bytes > limit - received) return {.code = limit_error, .http_status = response.status};
    if (const auto result = sink(chunk.data(), bytes); result.code != Error::NONE) return result;
    received += bytes;
  }
}

}  // namespace internal
}  // namespace renodx::addons::dlss5::update
