/*
 * SPDX-License-Identifier: MIT
 */
#include <iostream>
#include "update_release.hpp"

namespace backend = renodx::addons::dlss5::update::internal;
namespace update = renodx::addons::dlss5::update;
using Json = nlohmann::json;

int main(int argc, char**) {
  const auto unavailable = [](const char* why) {
    std::cout << Json({{"status", "Unavailable"}, {"reason", why}}).dump() << '\n';
    return 0;
  };
  try {
    if (argc != 1) return unavailable("This tool accepts only a JSON version array on stdin.");
    std::string input;
    for (char c; std::cin.get(c);) {
      if (input.size() >= backend::MAX_RELEASE_BYTES) return unavailable("Version list too large.");
      input += c;
    }
    const auto versions = Json::parse(input, nullptr, false);
    if (!versions.is_array() || !std::ranges::all_of(versions, [](const Json& v) { return v.is_string(); }))
      return unavailable("Expected a JSON array of version strings.");
    const std::atomic<backend::StopReason> stop{backend::StopReason::NONE};
    const auto deadline = backend::TransferClock::now() + backend::TransferTimeouts{}.check;
    const auto response = backend::OpenResponse({}, backend::LATEST_URL, false, {}, stop, deadline);
    if (response.error.code != update::Error::NONE)
      return unavailable("Unable to reach the official release API.");
    if (response.RetryAfter(update::UtcNow()) != 0)
      return unavailable("GitHub API rate limit. Try again later.");
    if (response.status != 200) return unavailable("Official release API returned an unsuccessful HTTP status.");
    std::string body;
    const auto error = backend::ReadBody(response, backend::MAX_RELEASE_BYTES, update::Error::RESPONSE_TOO_LARGE,
        stop, deadline, [&](const char* data, DWORD bytes) -> update::Failure {
          body.append(data, bytes);
          return {};
        });
    if (error.code != update::Error::NONE) return unavailable("Unable to read release metadata.");
    const auto release = backend::ParseRelease(body, {});
    if (!release) return unavailable("Official release metadata was invalid.");
    const auto latest = backend::ParseVersion(release->version);
    Json comparisons = Json::object();
    for (const auto& v : versions) {
      const auto& local = v.get_ref<const std::string&>();
      const auto parsed = backend::ParseVersion(local);
      const char* state = "Unknown";
      if (parsed && latest) {
        switch (backend::CompareVersions(*parsed, *latest)) {
          case update::CheckState::UPDATE_AVAILABLE: state = "Update"; break;
          case update::CheckState::UP_TO_DATE: state = "Current"; break;
          case update::CheckState::AHEAD: state = "Ahead"; break;
          default: break;
        }
      }
      comparisons[local] = state;
    }
    std::cout << Json({{"status", "Ready"}, {"version", release->version}, {"tag", release->tag},
        {"published", release->published_at}, {"page", release->html_url}, {"notes", release->body},
        {"comparisons", comparisons}}).dump() << '\n';
    return 0;
  } catch (const std::exception&) {
    return unavailable("Unable to process release metadata.");
  }
}
