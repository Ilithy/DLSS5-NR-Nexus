/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

// Included inside main after the shared production frame/click/mesh helpers.
// Preview invokes this before the matrix; the legacy doc opt-in invokes it after regression.
if (std::getenv("NR_NEXUS_UI_SNAPSHOTS") != nullptr || std::getenv("NR_NEXUS_DOC_CAPTURES") != nullptr) {
  namespace profile = runtime::profile_ui;
  namespace manager = runtime::preset_ui;
  namespace fg_panel = ui::independent_fg_panel;
  const char* mode_environment = std::getenv("NR_NEXUS_UI_SNAPSHOTS");
  const std::string snapshot_mode = (mode_environment == nullptr ? "Quick" : mode_environment);
  check(snapshot_mode == "Quick" || snapshot_mode == "Full", "unknown UI snapshot mode");
  const bool docs_only = mode_environment == nullptr;
  const bool include_docs = docs_only || std::getenv("NR_NEXUS_UI_DOCS") != nullptr;
  struct Scenario {
    std::string id;
    int page = 0;
    std::string action = "expanded";
    ui::ThemeId theme = ui::ThemeId::CYBER_NEON;
    int language = 14;
    float width = 827.f;
    float font = 18.f;
    std::string doc_role;
    unsigned passes = 2;
    int selected_pass = 0;
    unsigned monitor_passes = 1;
    float monitor_width = 480.f;
    bool monitor_detailed = false;
    bool monitor_trends = false;
    float monitor_opacity = .8f;
  };
  const char* pages[] = {"quality", "multipass", "diagnostics", "advanced", "frame-generation"};
  std::vector<Scenario> scenarios;
  if (!docs_only) {
    for (const char* action : {"updates-checking", "updates-available", "updates-error",
                               "updates-downloading", "updates-complete"}) {
      scenarios.push_back({.id = action, .page = 3, .action = action});
    }
    for (int language : {1, 14}) {
      const std::string suffix = (language == 14 ? "-zh" : "-en");
      scenarios.push_back({.id = "dlss-sr" + suffix, .action = "r7-dlss-sr", .language = language,
                           .width = (language == 14 ? 620.f : 760.f), .font = 22.f, .passes = 1});
      scenarios.push_back({.id = "video-sr" + suffix, .action = "r7-video-sr", .language = language,
                           .width = (language == 14 ? 620.f : 760.f), .font = 22.f, .passes = 2});
      scenarios.push_back({.id = "frame-generation" + suffix, .page = static_cast<int>(fg_panel::Page::FRAME_GENERATION),
                           .action = "frame-generation-restart", .language = language,
                           .width = (language == 14 ? 620.f : 760.f), .font = 24.f});
      scenarios.push_back({.id = "frame-generation-vfg" + suffix, .page = static_cast<int>(fg_panel::Page::FRAME_GENERATION),
                           .action = "frame-generation-vfg", .language = language,
                           .width = (language == 14 ? 620.f : 760.f), .font = 24.f});
      scenarios.push_back({.id = "frame-generation-dlss-mfg" + suffix, .page = static_cast<int>(fg_panel::Page::FRAME_GENERATION),
                           .action = "frame-generation-dlss-mfg", .language = language,
                           .width = (language == 14 ? 620.f : 760.f), .font = 24.f});
      scenarios.push_back({.id = "frame-generation-dlss-mfg-vfg" + suffix, .page = static_cast<int>(fg_panel::Page::FRAME_GENERATION),
                           .action = "frame-generation-dlss-mfg-vfg", .language = language,
                           .width = (language == 14 ? 620.f : 760.f), .font = 24.f});
      scenarios.push_back({.id = "frame-generation-f11" + suffix, .page = static_cast<int>(fg_panel::Page::FRAME_GENERATION),
                           .action = "frame-generation-f11", .language = language});
      scenarios.push_back({.id = "motion-estimator" + suffix, .action = "motion-estimator", .language = language,
                           .width = (language == 14 ? 665.f : 760.f), .font = 24.f});
      scenarios.push_back({.id = "amd-flow-feedback" + suffix, .action = "amd-flow-feedback", .language = language,
                           .width = 480.f});
    }
    scenarios.push_back({.id = "updates-available-en", .page = 3, .action = "updates-available",
                         .language = 1, .width = 450.f});
    scenarios.push_back({.id = "updates-complete-en", .page = 3, .action = "updates-complete", .language = 1});
    scenarios.push_back({.id = "adaptive-resolution", .action = "adaptive-resolution", .language = 1});
    scenarios.push_back({.id = "adaptive-resolution-zh", .action = "adaptive-resolution", .language = 14});
    for (int language : {1, 14}) {
      scenarios.push_back({.id = (language == 1 ? "edit-reuse-enabled-en" : "edit-reuse-enabled-zh"),
                           .action = "edit-reuse-enabled", .language = language, .width = 450.f, .passes = 1});
    }
    for (float width : {450.f, 600.f}) {
      scenarios.push_back({.id = "r7-quality-" + std::to_string(static_cast<int>(width)) + "-common",
                           .action = "r7-common", .width = width});
    }
    scenarios.push_back({.id = "r7-quality-expanded", .action = "r7-expanded", .language = 1});
    scenarios.push_back({.id = "r7-control-mask-depth-fine", .action = "r7-depth-fine", .language = 1});
    scenarios.push_back({.id = "control-mask-depth-zh", .action = "r7-depth-fine", .width = 600.f});
    scenarios.push_back({.id = "r7-quality-collapsed", .action = "r7-collapsed"});
    for (unsigned count = 1; count <= 4; ++count) {
      scenarios.push_back({.id = "r7-pass" + std::to_string(count) + (count == 2 ? "-p2" : ""),
                           .page = 1, .action = "r7-expanded", .passes = count,
                           .selected_pass = static_cast<int>(count - 1)});
    }
    scenarios.push_back({.id = "r7-pass2-p1", .page = 1, .action = "r7-expanded"});
    scenarios.push_back({.id = "r7-pass2-narrow-p1", .page = 1, .action = "r7-expanded", .width = 450.f});
    scenarios.push_back({.id = "r7-pass2-narrow-p2", .page = 1, .action = "r7-expanded", .width = 450.f, .selected_pass = 1});
    scenarios.push_back({.id = "r7-pass4-narrow", .page = 1, .action = "r7-expanded", .width = 450.f,
                         .passes = 4, .selected_pass = 3});
    scenarios.push_back({.id = "r7-pass4-collapsed", .page = 1, .action = "r7-collapsed", .width = 600.f,
                         .passes = 4, .selected_pass = 2});
    scenarios.push_back({.id = "r7-results-expanded", .page = 1, .action = "r7-results",
                         .language = 1, .width = 600.f, .selected_pass = 1});
    if (snapshot_mode == "Full") {
      unsigned theme_index = 0;
      for (const auto& theme : ui::kThemes) {
        scenarios.push_back({.id = std::string("r7-quality-") + theme.slug, .action = "r7-expanded",
                             .theme = theme.id, .language = (theme_index % 2 == 0 ? 14 : 1), .width = 600.f});
        scenarios.push_back({.id = std::string("r7-pass-") + theme.slug, .page = 1, .action = "r7-expanded",
                             .theme = theme.id, .language = (theme_index++ % 2 == 0 ? 1 : 14),
                             .width = 600.f, .passes = 4, .selected_pass = 3});
      }
      scenarios.push_back({.id = "r7-quality-dpi24-en", .action = "r7-expanded",
                           .language = 1, .width = 450.f, .font = 24.f});
      scenarios.push_back({.id = "r7-pass-dpi24-long", .page = 1, .action = "r7-results",
                           .language = 4, .width = 600.f, .font = 24.f, .passes = 3, .selected_pass = 2});
    }
    for (unsigned count = 1; count <= 4; ++count) {
      for (bool narrow : {false, true}) {
        const std::string id = "r5-monitor-" + std::to_string(count) + (narrow ? "-narrow" : "-wide");
        scenarios.push_back({.id = id, .action = "r5-monitor", .language = (narrow ? 14 : 1), .width = 2100.f,
                             .monitor_passes = count, .monitor_width = (narrow ? 360.f : 1100.f),
                             .monitor_detailed = count >= 3, .monitor_trends = count == 2});
      }
    }
    scenarios.push_back({.id = "foveated-monitor-en", .action = "r5-monitor-foveated-center", .language = 1,
                         .width = 2100.f, .monitor_passes = 1, .monitor_width = 520.f, .monitor_detailed = true});
    scenarios.push_back({.id = "foveated-monitor-zh", .action = "r5-monitor-foveated-retry", .language = 14,
                         .width = 2100.f, .monitor_passes = 1, .monitor_width = 520.f, .monitor_detailed = true});
    for (float opacity : {0.f, 1.f}) {
      scenarios.push_back({.id = opacity == 0.f ? "r5-monitor-opacity0" : "r5-monitor-opacity100",
                           .action = "r5-monitor", .width = 2100.f, .monitor_passes = 2,
                           .monitor_width = 900.f, .monitor_trends = true, .monitor_opacity = opacity});
    }
    scenarios.push_back({.id = "r5-monitor-trends-detailed", .action = "r5-monitor", .language = 1, .width = 2100.f,
                         .monitor_passes = 4, .monitor_width = 1100.f, .monitor_detailed = true, .monitor_trends = true});
    for (int language : {1, 14}) {
      scenarios.push_back({.id = (language == 1 ? "r6-monitor-position-en" : "r6-monitor-position-zh"),
          .action = "r5-monitor-position", .language = language, .width = 2100.f,
          .monitor_passes = 2, .monitor_width = 640.f});
    }
    if (snapshot_mode == "Full") {
      unsigned index = 0;
      for (const auto& theme : ui::kThemes) {
        scenarios.push_back({.id = std::string("r5-monitor-") + theme.slug + "-long-scale",
                             .action = "r5-monitor-long", .theme = theme.id,
                             .language = (index++ % 2 == 0 ? 2 : 14), .width = 2400.f, .font = 24.f,
                             .monitor_passes = 3, .monitor_width = 1100.f, .monitor_detailed = true,
                             .monitor_trends = true});
      }
    }
    for (const int language : {1, 14}) {
      const std::string suffix = (language == 1 ? "-en" : "-zh");
      for (const char* action : {"a-stage-preview", "a-stage-cancel", "a-stage-confirm", "a-stage-direct", "a-stage-escape", "a-stage-reentry",
                                 "a-stage-return-render", "a-stage-return-upscaled",
                                 "a-f6-on", "a-f6-off", "a-checking", "a-active"}) {
        scenarios.push_back({.id = std::string(action) + suffix, .page = 1, .action = action,
                             .language = language, .width = 1100.f});
      }
    }
    scenarios.push_back({.id = "a-stage-narrow", .page = 1, .action = "a-stage-preview", .width = 600.f, .font = 24.f});
    for (const int language : {1, 14}) {
      const std::string suffix = language == 1 ? "-en" : "-zh";
      for (const char* action : {"b-hud-compact", "b-hud-detailed", "b-hud-edit", "b-hud-hidden", "b-hud-keep", "b-hud-menuclose"}) {
        scenarios.push_back({.id = std::string(action) + suffix, .action = action, .language = language, .width = 1500.f});
      }
    }
    scenarios.push_back({.id = "b-hud-narrow", .action = "b-hud-compact", .width = 620.f, .font = 24.f});
    scenarios.push_back({.id = "b-hud-dpi", .action = "b-hud-detailed", .width = 1800.f, .font = 30.f});
    for (const int language : {1, 14}) {
      const std::string suffix = language == 1 ? "-en" : "-zh";
      scenarios.push_back({.id = "c-hud-single" + suffix, .action = "c-hud-single", .language = language, .width = 1500.f});
      scenarios.push_back({.id = "c-hud-pair" + suffix, .action = "c-hud-pair", .language = language, .width = 1500.f});
      scenarios.push_back({.id = "c-quality-narrow" + suffix, .action = "viewport", .language = language, .width = 640.f, .font = 24.f});
    }
    for (const char* action : {"r3-normal", "r3-yellow", "r3-pending", "r3-recovered",
                               "r3-pass1", "r3-pass2", "r3-pass4", "r3-monitor-open", "r3-monitor-close"}) {
      scenarios.push_back({.id = action, .action = action, .width = 1600.f});
    }
    scenarios.push_back({.id = "r3-monitor-narrow", .action = "r3-monitor-narrow", .width = 700.f});
    scenarios.push_back({.id = "r3-invalid-combination", .page = 1, .action = "cross-stage-backward"});
    scenarios.push_back({.id = "r3-hotkey", .page = 3, .action = "r3-hotkey"});
    scenarios.push_back({.id = "r3-fixed-scale", .action = "r3-fixed-scale"});
    scenarios.push_back({.id = "r3-custom-scale", .page = 1, .action = "r3-custom-scale"});
    for (const auto& theme : ui::kThemes) {
      for (const char* state : {"r3-normal", "r3-yellow", "r3-pending"}) {
        scenarios.push_back({.id = std::string(state) + "-" + theme.slug, .action = state,
                             .theme = theme.id, .width = 1600.f});
      }
    }
    scenarios.push_back({.id = "r2-quality", .action = "r2-quality"});
    scenarios.push_back({.id = "r2-quality-wide-en", .action = "r2-quality", .language = 1, .width = 1400.f});
    scenarios.push_back({.id = "r2-quality-follow", .action = "r2-follow"});
    scenarios.push_back({.id = "r2-pass1", .page = 1, .action = "r2-pass1"});
    scenarios.push_back({.id = "r2-pass2", .page = 1, .action = "r2-pass2"});
    scenarios.push_back({.id = "r2-pass3", .page = 1, .action = "r2-pass3"});
    scenarios.push_back({.id = "r2-pass4-blocked", .page = 1, .action = "r2-pass4"});
    for (const auto& theme : ui::kThemes) {
      scenarios.push_back({.id = std::string("r2-") + theme.slug + "-narrow", .action = "r2-follow",
                           .theme = theme.id, .width = 450.f});
    }
    for (int page : {0, 1, 3}) {
      scenarios.push_back({.id = std::string("r2-reset-") + pages[page], .page = page, .action = "r2-reset-confirm"});
    }
    scenarios.push_back({.id = "restore-all-confirmation", .page = 3, .action = "restore-all-confirmation"});
    scenarios.push_back({.id = "restore-all-confirmation-en-narrow", .page = 3,
                         .action = "restore-all-confirmation", .language = 1, .width = 450.f});
    scenarios.push_back({.id = "quality-viewport", .action = "viewport"});
    scenarios.push_back({.id = "status-details", .action = "status-details"});
    for (const char* action : {"slot-context", "official-context", "slot-rename", "slot-copy", "slot-export", "slot-import", "slot-clear"}) {
      scenarios.push_back({.id = action, .action = action});
    }
    for (const int language : {1, 14}) {
      const std::string suffix = language == 1 ? "-en" : "-zh";
      scenarios.push_back({.id = "c-slot-context-narrow" + suffix, .action = "slot-context", .language = language, .width = 640.f, .font = 24.f});
      scenarios.push_back({.id = "c-slot-rename-wide" + suffix, .action = "slot-rename", .language = language, .width = 1600.f});
    }
    for (int page = 0; page < 4; ++page) {
      for (const char* state : {"expanded", "collapsed"}) {
        scenarios.push_back({.id = std::string(pages[page]) + "-" + state, .page = page, .action = state});
      }
    }
    for (const auto& [id, page] : {std::pair{"model-dropdown", 0}, {"model-tooltip", 0},
                                  {"preset-library", 0}, {"preset-save", 0}, {"preset-import", 0},
                                  {"preset-export", 0}, {"preset-import-preview", 0},
                                  {"auxiliary-context", 0}, {"auxiliary-tooltip", 0},
                                  {"restore-confirmation", 0}, {"custom-slot-create", 0},
                                  {"pass-independent", 1}, {"pass-first", 1},
                                  {"diagnostics-normal", 2}, {"diagnostics-warning", 2}, {"diagnostics-error", 2}}) {
      scenarios.push_back({.id = id, .page = page, .action = id});
    }
    scenarios.push_back({.id = "pass-render-a-upscaled-b", .page = 1,
                         .action = "cross-stage", .language = 1});
    scenarios.push_back({.id = "pass-render-a-upscaled-b-zh", .page = 1,
                         .action = "cross-stage", .language = 14});
    scenarios.push_back({.id = "pass-resolution-67", .page = 1,
                         .action = "cross-stage-resolution", .language = 1});
    scenarios.push_back({.id = "pass-resolution-67-zh", .page = 1,
                         .action = "cross-stage-resolution", .language = 14});
    scenarios.push_back({.id = "same-stage-resolution", .page = 1,
                         .action = "same-stage-resolution", .language = 1});
    scenarios.push_back({.id = "same-stage-resolution-zh", .page = 1,
                         .action = "same-stage-resolution", .language = 14});
    scenarios.push_back({.id = "render-stage-resolution", .page = 1,
                         .action = "render-stage-resolution", .language = 1});
    scenarios.push_back({.id = "render-stage-resolution-zh", .page = 1,
                         .action = "render-stage-resolution", .language = 14});
    scenarios.push_back({.id = "present-stage-resolution", .page = 1,
                         .action = "present-stage-resolution", .language = 1});
    scenarios.push_back({.id = "present-stage-resolution-zh", .page = 1,
                         .action = "present-stage-resolution", .language = 14});
    scenarios.push_back({.id = "present-resolution-confirm", .page = 0,
                         .action = "present-resolution-confirm", .language = 1});
    scenarios.push_back({.id = "present-resolution-confirm-zh", .page = 0,
                         .action = "present-resolution-confirm", .language = 14});
    scenarios.push_back({.id = "present-passes-confirm", .page = 1,
                         .action = "present-passes-confirm", .language = 1});
    scenarios.push_back({.id = "present-passes-confirm-zh", .page = 1,
                         .action = "present-passes-confirm", .language = 14});
    scenarios.push_back({.id = "gpu-pass-diagnostics", .page = 2,
                         .action = "gpu-pass-diagnostics", .language = 1});
    scenarios.push_back({.id = "gpu-pass-diagnostics-zh", .page = 2,
                         .action = "gpu-pass-diagnostics", .language = 14});
    scenarios.push_back({.id = "gpu-comparison", .page = 2,
                         .action = "gpu-comparison", .language = 1, .doc_role = "gpu-comparison"});
    scenarios.push_back({.id = "gpu-comparison-zh", .page = 2,
                         .action = "gpu-comparison", .language = 14, .doc_role = "gpu-comparison"});
    if (snapshot_mode == "Full") {
      scenarios.push_back({.id = "status-details-narrow", .action = "status-details", .width = 450.f});
      scenarios.push_back({.id = "pass-cross-stage-collapsed-zh", .page = 1, .action = "cross-stage-collapsed"});
      scenarios.push_back({.id = "pass-render2-upscaled2-zh", .page = 1, .action = "cross-stage-four"});
      scenarios.push_back({.id = "pass-backward-stage-zh", .page = 1, .action = "cross-stage-backward"});
      scenarios.push_back({.id = "pass-mixed-present-zh", .page = 1, .action = "cross-stage-present"});
      for (const char* id : {"preset-selected", "preset-rename", "preset-delete-confirmation",
                             "preset-custom-slots", "preset-import-scope", "preset-import-scope-confirmed",
                             "preset-export-actions"}) {
        scenarios.push_back({.id = id, .action = id});
      }
      scenarios.push_back({.id = "issue-report-description", .page = 2, .action = "issue-report-description"});
      // Orthogonal additions reuse the same runner instead of multiplying every axis.
      for (const auto& theme : ui::kThemes) {
        scenarios.push_back({.id = std::string(theme.slug) + "-slot-hover", .action = "slot-hover", .theme = theme.id});
        for (int page = 0; page < 4; ++page) {
          scenarios.push_back({.id = std::string(theme.slug) + "-" + pages[page], .page = page, .theme = theme.id});
        }
      }
      // Render all five design directions through the same production fixture.
      // Three are already public themes; Ivory Studio and Crimson Noir remain
      // offline candidates until a product review promotes them.
      for (const auto& theme : ui::kDesignCandidates) {
        scenarios.push_back({.id = std::string(theme.slug) + "-slot-hover", .action = "slot-hover", .theme = theme.id});
        for (const char* action : {"restore-all-confirmation", "model-tooltip", "preset-import-scope", "preset-import-scope-confirmed"}) {
          scenarios.push_back({.id = std::string(theme.slug) + "-" + action,
                               .page = (std::string_view(action) == "restore-all-confirmation" ? 3 : 0),
                               .action = action, .theme = theme.id});
        }
        for (int page = 0; page < 4; ++page) {
          scenarios.push_back({.id = std::string(theme.slug) + "-" + pages[page], .page = page, .theme = theme.id});
        }
        scenarios.push_back({.id = std::string(theme.slug) + "-monitor", .action = "r5-monitor-long", .theme = theme.id,
                             .language = 1, .width = 2100.f, .monitor_passes = 3, .monitor_width = 1100.f,
                             .monitor_detailed = true, .monitor_trends = true});
      }
      for (int language : {1, 4}) {
        for (int page = 0; page < 4; ++page) {
          scenarios.push_back({.id = std::string(ui::kLanguages[language - 1].code) + "-" + pages[page],
                               .page = page, .language = language});
        }
      }
      for (int page = 0; page < 4; ++page) {
        scenarios.push_back({.id = std::string(pages[page]) + "-narrow", .page = page, .width = 450.f});
        scenarios.push_back({.id = std::string(pages[page]) + "-scaled", .page = page, .width = 1200.f, .font = 26.f});
        scenarios.push_back({.id = std::string(pages[page]) + "-viewport-narrow", .page = page,
                             .action = "viewport", .width = 450.f});
      }
    }
  }
  if (include_docs) {
    for (int language : {1, 14}) {
      const std::string suffix = (language == 14 ? "-zh" : "");
      scenarios.push_back({.id = "doc-dlss-sr" + suffix, .action = "r7-dlss-sr",
                           .language = language, .doc_role = "dlss-sr", .passes = 1});
      scenarios.push_back({.id = "doc-video-sr" + suffix, .action = "r7-video-sr",
                           .language = language, .doc_role = "video-sr", .passes = 2});
      scenarios.push_back({.id = "doc-updates" + suffix, .page = 3, .action = "updates-complete",
                           .language = language, .doc_role = "updates"});
      for (const auto& [role, page] : {std::pair{"quality", 0}, {"multipass", 1}, {"results", 0},
                                     {"diagnostics", 2}, {"advanced", 3}, {"presets", 0}}) {
        scenarios.push_back({.id = std::string("doc-") + role + suffix, .page = page,
                             .action = (std::string_view(role) == "presets" ? "preset-save"
                                        : std::string_view(role) == "results" ? "expanded" : "doc-default"),
                             .language = language, .width = (page == 1 ? 1400.f : 827.f), .doc_role = role});
      }
      for (const auto& theme : ui::kThemes) {
        scenarios.push_back({.id = std::string("doc-theme-") + theme.slug + suffix,
                             .action = "doc-default", .theme = theme.id, .language = language,
                             .doc_role = std::string("theme-") + theme.slug});
      }
    }
  }
  std::vector<std::string> filters;
  if (const char* filter = std::getenv("NR_NEXUS_UI_SCENARIOS")) {
    std::string remaining(filter);
    while (!remaining.empty()) {
      const auto comma = remaining.find(',');
      std::string token = remaining.substr(0, comma);
      const auto first = token.find_first_not_of(" \t");
      if (first != std::string::npos) {
        token = token.substr(first, token.find_last_not_of(" \t") - first + 1);
        check(std::ranges::any_of(scenarios, [&](const auto& scenario) {
          return scenario.id == token || pages[scenario.page] == token;
        }), "unknown UI snapshot scenario filter");
        filters.push_back(token);
      }
      if (comma == std::string::npos) break;
      remaining.erase(0, comma + 1);
    }
  }
  Json registry{{"schema", "nr-nexus-ui-captures/1"}, {"mode", snapshot_mode},
                {"synthetic", true}, {"expected", Json::array()}, {"captures", Json::array()},
                {"limitations", {"Synthetic fixture, not a game runtime or GPU validation.",
                                  "Fixture system fonts do not include the ReShade icon font; icon glyph fidelity is not certified.",
                                  "Native file dialogs, compatibility editor and IME candidates require their existing native tests.",
                                  "Rename is an inline editor and delete uses an inline consent checkbox; neither is a modal in the production UI.",
                                  "Snapshot scenarios do not execute file rename/delete, preset apply, or custom-slot writes.",
                                  "Reset confirmations are production modals; the report description wizard remains inline.",
                                  "Report collection, screenshot capture, attachments, ZIP saving, upload and browser submission are not executed or captured."}}};
  for (const auto& scenario : scenarios) {
    if (filters.empty() || std::ranges::any_of(filters, [&](const auto& filter) {
      return filter == scenario.id || filter == pages[scenario.page];
    })) registry["expected"].push_back(scenario.id);
  }
  check(!registry["expected"].empty(), "UI snapshot selection is empty");
  runtime::ui_classic_layout = false;
  ui::expand_all_sections = false;
  runtime::hook_point = runtime::kHookPresent;
  runtime::stack_passes = 4;
  runtime::pass_follow[0] = false;
  runtime::pass_look_result[0].follow = false;
  runtime::pass_look_result[0].mode = true;
  runtime::look_mode = true;
  const auto drain_workers = [&]() {
    const auto deadline = GetTickCount64() + 10000;
    for (;;) {
      profile::Tick();
      manager::Pump();
      bool preset_busy;
      {
        std::shared_lock lock(manager::worker.mutex);
        preset_busy = manager::worker.busy;
      }
      if (!profile::Busy() && !preset_busy) break;
      check(GetTickCount64() < deadline, "snapshot fixture workers did not finish");
      Sleep(1);
    }
    check(!renodx::addons::dlss5::unicode_input::Busy(), "snapshot must not launch native input worker");
  };
  const auto settle = [&]() { frame(); frame(); frame(); };
  const auto custom_slot_button = [&](int slot) {
    const auto* window = find("open_presets").window;
    const auto scope = ImHashStr("nr_profiles", 0, ImHashStr("presets", 0, window->ID));
    const auto id = ImHashStr("##custom_slot", 0, ImHashData(&slot, sizeof(slot), scope));
    check(items.contains(id), "snapshot requires the actual fixed-ID custom slot");
    return Item(items.at(id));
  };
  for (const auto& scenario : scenarios) {
    if (std::find(registry["expected"].begin(), registry["expected"].end(), scenario.id)
        == registry["expected"].end()) continue;
    const bool round_seven = scenario.action.starts_with("r7-");
    const bool sr_snapshot = scenario.action == "r7-dlss-sr";
    const bool video_sr_snapshot = scenario.action == "r7-video-sr";
    namespace video = renodx::addons::dlss5::sr::video;
    const auto saved_video = (video_sr_snapshot ? video::Snapshot() : video::Observation{});
    const auto saved_vulkan_present = runtime::vulkan_present_seen.load();
    const auto saved_vulkan_ready = runtime::temporal_vulkan_present_ready.load();
    const bool edit_reuse_snapshot = scenario.action == "edit-reuse-enabled";
    const bool updates_snapshot = scenario.action.starts_with("updates-");
    const bool fg_panel_snapshot = scenario.action == "frame-generation-restart";
    const bool fg_mfg_vfg_snapshot = scenario.action == "frame-generation-dlss-mfg-vfg";
    const bool fg_dlss_mfg_snapshot = fg_mfg_vfg_snapshot || scenario.action == "frame-generation-dlss-mfg";
    const bool fg_vfg_snapshot = scenario.action == "frame-generation-vfg";
    const bool fg_monitor_snapshot = scenario.action == "frame-generation-f11";
    const bool fg_motion_snapshot = scenario.action == "motion-estimator";
    const bool amd_flow_snapshot = scenario.action == "amd-flow-feedback";
    namespace temporal_client = renodx::addons::dlss5::temporal_backend::client;
    std::shared_ptr<temporal_client::Module> saved_amd_flow_module;
    update::Snapshot update_evidence;
    if (updates_snapshot) {
      update_evidence.addon_directory = LR"(C:\Example Game\Addons)";
      if (scenario.action == "updates-checking") {
        update_evidence.check_state = update::CheckState::CHECKING;
        update_evidence.busy = true;
      } else if (scenario.action == "updates-error") {
        update_evidence.settings.auto_check = false;
        update_evidence.check_state = update::CheckState::FAILED;
        update_evidence.check_error = {.code = update::Error::NETWORK, .os_code = 12007};
      } else {
        update_evidence.release = UpdateUiRelease();
        update_evidence.check_state = update::CheckState::UPDATE_AVAILABLE;
        update_evidence.settings.download_directory = LR"(C:\Downloads\NR Nexus)";
        if (scenario.action == "updates-downloading") {
          update_evidence.download_state = update::DownloadState::DOWNLOADING;
          update_evidence.downloaded_bytes = 1966080;
          update_evidence.download_size = update_evidence.release->asset->size;
          update_evidence.busy = true;
        } else if (scenario.action == "updates-complete") {
          update_evidence.download_state = update::DownloadState::COMPLETED;
          update_evidence.completed_path = update_evidence.settings.download_directory / update_evidence.release->asset->name;
          update_evidence.settings.download_directory = LR"(C:\Next Download)";
        }
      }
      update_fixture = &update_evidence;
    }
    const bool saved_adaptive_enabled = runtime::nr_adaptive_enabled.load();
    const float saved_adaptive_target = runtime::nr_adaptive_target_fps.load();
    const float saved_adaptive_minimum = runtime::nr_adaptive_min_scale.load();
    const uint32_t saved_adaptive_levels = runtime::nr_adaptive_selected_levels.load();
    const bool saved_adaptive_limited = runtime::nr_adaptive_limited_residency.load();
    const uint32_t saved_adaptive_strategy = runtime::adaptive_feature_mode.load();
    const bool motion_snapshot = scenario.action == "r7-depth-fine";
    const bool saved_motion_enabled = runtime::control_mask_motion_enabled.load();
    const float saved_motion_start = runtime::control_mask_motion_start.load();
    const float saved_motion_end = runtime::control_mask_motion_end.load();
    std::vector<std::pair<const runtime::Setting*, float>> round_seven_restore;
    if (round_seven || edit_reuse_snapshot) {
      for (const runtime::SettingGroup group : {runtime::SettingGroup(runtime::kCoreSettings),
               runtime::SettingGroup(runtime::kStrengthSettings),
               runtime::SettingGroup(runtime::kLookSettings), runtime::SettingGroup(runtime::kLookResultSettings),
               runtime::SettingGroup(runtime::kPassLookResultSettings), runtime::SettingGroup(runtime::kHookPointSettings),
               runtime::SettingGroup(runtime::kDlssSrSettings),
               runtime::SettingGroup(runtime::kPerformanceSettings), runtime::SettingGroup(runtime::kStackingSettings)}) {
        for (const auto* setting : group) {
          round_seven_restore.emplace_back(setting, setting->Get());
          setting->Store(setting->fallback);
        }
      }
    }
    const auto profile_state_before = profile::state;
    monitor_fixture = nullptr;
    hud_fixture = false;
    independent_hud_fixture = false;
    runtime::monitor_requested = false;
    runtime::monitor_snapshot = {};
    runtime::monitor_observation_epoch.fetch_add(1);
    runtime::stage_edit::pending = false;
    runtime::stage_edit::error.clear();
    runtime::stage_edit::notice.clear();
    runtime::stage_edit::undo.clear();
    runtime::resolution_edit::Cancel();
    runtime::resolution_edit::undo.clear();
    runtime::resolution_edit::redo.clear();
    runtime::resolution_edit_request = renodx::addons::dlss5::presets::Json::object();
    synthetic_monitor_state = {};
    runtime::ui_runtime_monitor_state.open = false;
    if (!ImGui::GetCurrentContext()->OpenPopupStack.empty()) ImGui::ClosePopupToLevel(0, true);
    io.AddMousePosEvent(-100.f, -100.f);
    runtime::ui_theme_choice = scenario.theme;
    runtime::ui_language_choice = scenario.language;
    runtime::RefreshUiLanguage();
    runtime::ui_menu_page = (fg_panel_snapshot ? static_cast<int>(fg_panel::Page::QUALITY) : scenario.page);
    struct UnboundDxgiChain final : IDXGISwapChain {
      unsigned live_rate_reads = 0;
      std::optional<renodx::addons::dlss5::temporal_backend::dlss_mfg::LiveRateStatus> rate;
      HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (out == nullptr) return E_POINTER;
        *out = nullptr;
        if (iid != __uuidof(IUnknown) && iid != __uuidof(IDXGIObject) && iid != __uuidof(IDXGIDeviceSubObject)
            && iid != __uuidof(IDXGISwapChain)) return E_NOINTERFACE;
        *out = static_cast<IDXGISwapChain*>(this);
        AddRef();
        return S_OK;
      }
      ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
      ULONG STDMETHODCALLTYPE Release() override { return 1; }
      HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
      HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
      HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID key, UINT* bytes, void* data) override {
        if (key == renodx::addons::dlss5::temporal_backend::dlss_mfg::LIVE_RATE_DXGI) {
          ++live_rate_reads;
          if (rate && data && bytes && *bytes >= sizeof(*rate)) {
            *bytes = sizeof(*rate);
            std::memcpy(data, &*rate, sizeof(*rate));
            return S_OK;
          }
        }
        return DXGI_ERROR_NOT_FOUND;
      }
      HRESULT STDMETHODCALLTYPE GetParent(REFIID, void**) override { return E_NOTIMPL; }
      HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void**) override { return E_NOTIMPL; }
      HRESULT STDMETHODCALLTYPE Present(UINT, UINT) override { return E_NOTIMPL; }
      HRESULT STDMETHODCALLTYPE GetBuffer(UINT, REFIID, void**) override { return E_NOTIMPL; }
      HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL, IDXGIOutput*) override { return E_NOTIMPL; }
      HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL*, IDXGIOutput**) override { return E_NOTIMPL; }
      HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC*) override { return E_NOTIMPL; }
      HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT, UINT, UINT, DXGI_FORMAT, UINT) override { return E_NOTIMPL; }
      HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC*) override { return E_NOTIMPL; }
      HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput**) override { return E_NOTIMPL; }
      HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS*) override { return E_NOTIMPL; }
      HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT*) override { return E_NOTIMPL; }
    };
    std::optional<UnboundDxgiChain> fg_native;
    std::optional<OutputRuntimeFixture> fg_runtime;
    fg_panel::Settings saved_fg_confirmation;
    decltype(runtime::independent_fg_saved.parameters) saved_fg_parameters;
    decltype(runtime::independent_fg_saved.expected) saved_fg_disk_expected;
    int64_t saved_fg_disk_check_ns = 0;
    bool saved_fg_disk_observed = false;
    const auto wait_for_fg_disk = [&](std::optional<uint32_t> expected = std::nullopt,
                                     fg_panel::SettingState fg_panel::Settings::* field = &fg_panel::Settings::engine) {
      for (int attempt = 0; attempt < 250; ++attempt) {
        {
          std::shared_lock lock(runtime::independent_fg_saved.mutex);
          const auto& saved = runtime::independent_fg_saved.values.*field;
          if (expected ? (saved.confirmed == expected && !saved.awaiting_disk && !saved.save_failed)
                       : !runtime::independent_fg_saved.disk_check_running) {
            return true;
          }
        }
        if (expected) {
          // The test shim writes synchronously; exercise the real observer
          // without sleeping through its production cadence on a stale read.
          runtime::ObserveIndependentFgConfigurationFile(runtime::SteadyNowNs() + 1'100'000'000);
        }
        Sleep(2);
      }
      if (expected) {
        std::shared_lock lock(runtime::independent_fg_saved.mutex);
        const auto& saved = runtime::independent_fg_saved.values.*field;
        const auto confirmed = (saved.confirmed ? std::to_string(*saved.confirmed) : "none");
        std::fprintf(stderr, "%s INI confirmation: expected=%u confirmed=%s awaiting=%d failed=%d worker=%d\n",
                     scenario.id.c_str(), *expected, confirmed.c_str(), saved.awaiting_disk, saved.save_failed,
                     runtime::independent_fg_saved.disk_check_running);
      }
      return false;
    };
    constexpr std::array fg_settings{&runtime::kSetIndependentFg, &runtime::kSetIndependentDxgiBackend,
                                     &runtime::kSetMotionEstimator, &runtime::kSetNvofInputWidth,
                                     &runtime::kSetNvofAnalysisSize, &runtime::kSetNvofSourcePercent,
                                     &runtime::kSetTemporalGuideEstimation,
                                     &runtime::kSetIndependentVfgMultiplier, &runtime::kSetIndependentVfgModel,
                                     &runtime::kSetIndependentVfgDynamic, &runtime::kSetIndependentVfgDynamicMaximum,
                                     &runtime::kSetIndependentFgDynamicTarget,
                                     &runtime::kSetIndependentXeFGDynamic, &runtime::kSetIndependentXeFGDynamicMaximum,
                                     &runtime::kSetIndependentVfgTargetLimit, &runtime::kSetIndependentXeFGTargetLimit,
                                     &runtime::kSetXeFGTensorCore, &runtime::kSetXeFGStreamline,
                                     &runtime::kSetFgInput, &runtime::kSetNativeReflexToXeLL,
                                     &runtime::kSetDlssMfgModel, &runtime::kSetDlssMfgMultiplier, &runtime::kSetAmdFlowRefinement};
    const size_t fg_setting_count = fg_settings.size() - (amd_flow_snapshot ? 0 : 1);
    const bool nvof_requested = fg_panel_snapshot && scenario.language == 1;
    const float fixture_engine = (fg_monitor_snapshot ? static_cast<float>(fg_panel::Engine::INTEL_XEFG)
        : fg_dlss_mfg_snapshot ? static_cast<float>(fg_panel::Engine::NVIDIA_DLSS_MFG)
        : fg_vfg_snapshot ? static_cast<float>(fg_panel::Engine::NVIDIA_VFG) : static_cast<float>(fg_panel::Engine::AMD_FSR));
    const std::array requested_fg_settings{1.f, fixture_engine, (nvof_requested ? 1.f : 0.f), 960.f, 0.f, 50.f,
                                          (fg_panel_snapshot || fg_vfg_snapshot || fg_mfg_vfg_snapshot ? 0.f : 1.f),
                                          runtime::kSetIndependentVfgMultiplier.fallback, runtime::kSetIndependentVfgModel.fallback,
                                          0.f, runtime::kSetIndependentVfgDynamicMaximum.fallback, 0.f,
                                          0.f, runtime::kSetIndependentXeFGDynamicMaximum.fallback, 0.f, 0.f,
                                          0.f, 0.f, 0.f, 0.f, 0.f, 3.f, 0.f};
    std::array<float, fg_settings.size()> saved_fg_settings{};
    std::array<std::array<char, 32>, fg_settings.size()> saved_fg_ini{};
    std::optional<std::string> saved_xefg_multiplier_ini;
    std::optional<std::string> saved_xefg_high_multiplier_pacing_ini;
    float saved_xefg_multiplier = 1.f;
    float saved_xefg_high_multiplier_pacing = 0.f;
    if (fg_panel_snapshot || fg_vfg_snapshot || fg_dlss_mfg_snapshot || fg_monitor_snapshot || fg_motion_snapshot || amd_flow_snapshot) {
      check(wait_for_fg_disk(), "wait for the prior snapshot's settings reader");
      {
        std::shared_lock lock(runtime::independent_fg_saved.mutex);
        saved_fg_confirmation = runtime::independent_fg_saved.values;
        saved_fg_parameters = runtime::independent_fg_saved.parameters;
        saved_fg_disk_expected = runtime::independent_fg_saved.expected;
        saved_fg_disk_check_ns = runtime::independent_fg_saved.next_disk_check_ns.load();
        saved_fg_disk_observed = runtime::independent_fg_saved.initial_disk_observed;
      }
      for (size_t index = 0; index < fg_setting_count; ++index) {
        const auto* setting = fg_settings[index];
        saved_fg_settings[index] = setting->Get();
        auto& value = saved_fg_ini[index];
        GetPrivateProfileStringA(runtime::kConfigSection, setting->key, "", value.data(),
                                 static_cast<DWORD>(value.size()), ".\\ReShade.ini");
        setting->Store(requested_fg_settings[index]);
        setting->Persist();
      }
      if (fg_dlss_mfg_snapshot) {
        fg_native.emplace();
      }
      fg_runtime.emplace(true, fg_native ? &*fg_native : nullptr);
      overlay_runtime_fixture = &*fg_runtime;
      check(static_cast<bool>(fg_runtime->output), "FG UI fixture resolves the current mock output");
      const auto now = runtime::SteadyNowNs();
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        const auto [entry, inserted] = runtime::present_streams.try_emplace(
            reinterpret_cast<const void*>(fg_runtime->output.swapchain));
        check(inserted, "FG snapshot must own its synthetic stream");
        auto& stream = entry->second;
        stream.application_output = fg_runtime->output;
        stream.temporal_fg_owner = true;
        if (fg_monitor_snapshot) stream.temporal_registered_frontend = fg_runtime->output.swapchain;
        stream.temporal_fg_status = renodx::addons::dlss5::temporal_backend::WindowResult::WARMING;
        stream.temporal_fg_status_ns = now;
        stream.temporal_fg_ui = {.current_output = true, .owner = fg_panel::Owner::NEXUS_FSR,
                                 .availability = fg_panel::Availability::ATTACHED,
                                 .installed_engine = fg_panel::Engine::AMD_FSR, .enabled = true};
        if (fg_dlss_mfg_snapshot) {
          stream.temporal_fg_ui.owner = fg_panel::Owner::NEXUS_DLSS_MFG;
          stream.temporal_fg_ui.installed_engine = fg_panel::Engine::NVIDIA_DLSS_MFG;
          stream.temporal_fg_ui.dlss = fg_panel::DlssMfgChoice{0, 3};
        }
        if (fg_vfg_snapshot) {
          stream.temporal_fg_ui.owner = fg_panel::Owner::NEXUS_VFG;
          stream.temporal_fg_ui.installed_engine = fg_panel::Engine::NVIDIA_VFG;
          stream.temporal_fg_ui.vfg_loaded_model = 1u;
          stream.temporal_fg_ui.vfg_applied_multiplier = 2u;
        }
        if (fg_monitor_snapshot) {
          namespace backend = renodx::addons::dlss5::temporal_backend;
          stream.temporal_fg_ui.owner = fg_panel::Owner::NEXUS_XEFG;
          stream.temporal_fg_ui.installed_engine = fg_panel::Engine::INTEL_XEFG;
          stream.temporal_xefg_ui.emplace().pacing_owner = backend::PacingOwner::NEXUS;
        }
        if (fg_motion_snapshot || amd_flow_snapshot) {
          namespace temporal = renodx::addons::dlss5::temporal_backend;
          // The active grid requires a current guide receipt. No GPU work is submitted.
          struct MotionReceiptFence final : ID3D12Fence {
            ULONG references = 1;
            HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
            ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
            ULONG STDMETHODCALLTYPE Release() override {
              const ULONG remaining = --references;
              if (remaining == 0) delete this;
              return remaining;
            }
            HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE SetName(LPCWSTR) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE GetDevice(REFIID, void**) override { return E_NOTIMPL; }
            UINT64 STDMETHODCALLTYPE GetCompletedValue() override { return 1; }
            HRESULT STDMETHODCALLTYPE SetEventOnCompletion(UINT64, HANDLE) override { return E_NOTIMPL; }
            HRESULT STDMETHODCALLTYPE Signal(UINT64) override { return E_NOTIMPL; }
          };
          stream.temporal_epoch = 1;
          stream.temporal_source.pair.current.source.sequence = 1;
          auto& delivery = stream.temporal_delivery;
          delivery.fence.Attach(new MotionReceiptFence);
          delivery.value = 1;
          delivery.guides = {.result = temporal::Result::READY, .source_generation = 1, .source_sequence = 1, .motion_ready = true};
          if (amd_flow_snapshot) {
            delivery.motion_source = temporal::MotionSourceDx12::AMD_ESTIMATED;
            delivery.amd_analysis = {.grid = {960, 544}, .x = 8, .y = 16, .width = 1904, .height = 1048};
          } else {
            delivery.motion_source = temporal::MotionSourceDx12::NV_ESTIMATED;
            delivery.nvof = {.result = temporal::Result::READY};
            delivery.nvof_settings = {.supported_grids = 4 | 2 | 1, .initialized_grid = 4, .input = {960, 544}};
          }
        }
      }
      if (fg_monitor_snapshot) {
        // The application cadence is available while the owner's accepted rate is still warming up.
        for (int index = 96; index >= 0; --index) {
          fixture_rate::ObservePresent(fg_runtime->output, now - index * 22'222'222LL);
        }
        independent_hud_fixture = true;
        runtime::monitor_requested = true;
        runtime::hud_overlay_open = false;
        runtime::profile_feedback_until_ns = 0;
      }
    }
    runtime::ui_selected_pass = ((scenario.action == "pass-first" || scenario.action == "r2-pass1") ? 0 : 1);
    runtime::hook_point = runtime::kHookPresent;
    runtime::stack_passes = 4;
    runtime::preset = 0;
    renodx::addons::dlss5::gpu_timers::comparison.Reset();
    renodx::addons::dlss5::gpu_timers::comparison_result = {};
    if (scenario.action == "gpu-comparison") {
      runtime::hook_point = runtime::kHookUpscaled;
      runtime::stack_passes = 2;
      runtime::vulkan_present_seen = false;
      runtime::stage_source_rr = false;
    }
    if (scenario.action == "gpu-pass-diagnostics" || scenario.action == "status-details") {
      namespace timers = renodx::addons::dlss5::gpu_timers;
      for (auto& timing : timers::stage_stats) timing = {};
      auto& sample = timers::stage_stats[1];
      sample.total_us = 1500;
      sample.eval_us = 1000;
      sample.own_us = 500;
      sample.width = 3840;
      sample.height = 2160;
      sample.valid = true;
      sample.state = timers::SampleState::VALID;
      sample.samples = 4;
      sample.measured_ns = timers::NowNs();
      sample.passes[0] = {.id = 0, .model = 1, .width = 3840, .height = 2160,
          .output_width = 3840, .output_height = 2160, .encode_us = 60, .eval_us = 750,
          .resolve_us = 100, .look_us = 40, .total_us = 930, .look_measured = true,
          .state = timers::SampleState::VALID};
      sample.passes[1] = {.id = 1, .model = 2, .width = 2573, .height = 1447,
          .output_width = 2573, .output_height = 1447, .encode_us = 30, .eval_us = 250,
          .resolve_us = 80, .total_us = 380, .state = timers::SampleState::VALID};
      sample.passes[2].id = 2;  // Planned but not executed: never draw a zero timing.
      timers::stage_stats[2].state = timers::SampleState::REPLAYED;
      timers::stats = {};
    }
    for (uint32_t pass = 0; pass < 3; ++pass) {
      runtime::pass_stage[pass] = 0;
      runtime::pass_preset[pass] = 0;
      runtime::pass_resolution_mode[pass] = 0;
      runtime::pass_resolution_scale[pass] = 1.f;
    }
    const bool resolution_confirmation = scenario.action == "present-resolution-confirm"
        || scenario.action == "present-passes-confirm";
    if (resolution_confirmation) {
      runtime::d3d12_present_seen = true;
      runtime::native_fg_declaration = runtime::NativeFgDeclaration::kOn;
      runtime::native_fg_public_off = false;
      runtime::native_fg_owns = true;
      runtime::auto_fg_fallback_active = false;
      runtime::experimental_native_prefg_resolution = false;
      runtime::experimental_present_chain = false;
      runtime::direct_runtime_requirements.dual_models = true;
      runtime::hook_point = runtime::kHookPresent;
      runtime::stack_passes = (scenario.page == 0 ? 2u : 1u);
      runtime::nr_follow_input_res = false;
      runtime::nr_resolution_scale = (scenario.page == 0 ? 1.f : .67f);
      runtime::pass_stage[0] = 3;
      runtime::pass_resolution_mode[0] = 2;
      runtime::pass_resolution_scale[0] = 1.f;
      runtime::stage_telemetry[2].width = 1920;
      runtime::stage_telemetry[2].height = 1080;
    }
    if (round_seven) {
      runtime::hook_point = (video_sr_snapshot ? runtime::kHookPresent : runtime::kHookRender);
      runtime::preset = 1;
      runtime::stack_passes = scenario.passes;
      runtime::ui_selected_pass = scenario.selected_pass;
      runtime::look_mode = scenario.action != "r7-common";
      if (scenario.action == "r7-depth-fine") {
        runtime::control_mask_enabled = true;
        runtime::control_mask_mode = runtime::kControlMaskDepthFar;
        runtime::control_mask_depth_near = 0.99989f;
        runtime::control_mask_depth_far = 0.99997f;
        runtime::control_mask_motion_enabled = true;
        runtime::control_mask_motion_start = 2.f;
        runtime::control_mask_motion_end = 16.f;
      }
      for (unsigned pass = 0; pass < 3; ++pass) {
        runtime::pass_follow[pass] = true;
        runtime::pass_look_result[pass].follow = scenario.action != "r7-results";
        runtime::pass_look_result[pass].mode = true;
      }
      if (scenario.action == "r7-results") {
        runtime::kLookResult[scenario.selected_pass].halo.Store(.7f);
        runtime::kLookResult[scenario.selected_pass].accumulation_mode.Store(2.f);
      }
    }
    if (scenario.action.starts_with("a-")) {
      runtime::d3d12_swapchain_seen = true;
      runtime::d3d11_swapchain_seen = false;
      runtime::vulkan_present_seen = false;
      runtime::stage_source_rr = false;
      runtime::native_fg_declaration = runtime::NativeFgDeclaration::kOff;
      runtime::native_fg_public_off = true;
      runtime::direct_runtime_requirements.dual_models = true;
      runtime::hook_point = runtime::kHookRender;
      runtime::stack_passes = 2;
      runtime::pass_stage[0] = 2;
      runtime::ui_selected_pass = 0;
      runtime::nr_follow_input_res = false;
      runtime::nr_resolution_scale = 1.f;
      if (scenario.action == "a-stage-reentry") {
        runtime::hook_point = runtime::kHookPresent;
        runtime::stack_passes = 1;
        runtime::pass_stage[0] = 2;
      }
    }
    if (scenario.action.starts_with("r2-")) {
      runtime::nr_follow_input_res = scenario.action == "r2-follow";
      runtime::nr_resolution_scale = .67f;
      runtime::hook_point = runtime::kHookRender;
      for (auto& observed : runtime::stage_telemetry) observed = {};
      for (auto& timing : renodx::addons::dlss5::gpu_timers::stage_stats) timing = {};
      if (scenario.action == "r2-pass2" || scenario.action == "r2-pass4") {
        runtime::pass_stage[0] = 2;
        runtime::pass_resolution_mode[0] = 2;
        runtime::pass_resolution_scale[0] = .58f;
      }
      if (scenario.action == "r2-pass4") {
        runtime::ui_selected_pass = 3;
        auto& observed = runtime::stage_telemetry[1];
        observed.groups = 1;
        observed.pass_begin = 1;
        observed.pass_count = 3;
        observed.width = 3840;
        observed.height = 2160;
        observed.resolution_blocked = true;
        observed.pass_resolutions[3].requested_width = 2573;
        observed.pass_resolutions[3].requested_height = 1447;
      }
      if (scenario.action == "r2-pass3") {
        runtime::ui_selected_pass = 2;
      }
    }
    if (scenario.action == "adaptive-resolution") {
      runtime::nr_adaptive_enabled = true;
      runtime::nr_adaptive_target_fps = 120.f;
      runtime::nr_adaptive_min_scale = .67f;
      runtime::nr_adaptive_selected_levels = 6;
      runtime::nr_adaptive_limited_residency = false;
      runtime::adaptive_feature_mode = runtime::AdaptiveFeatureMode::OFF;
    }
    if (edit_reuse_snapshot) {
      runtime::hook_point = runtime::kHookUpscaled;
      runtime::stack_passes = 1;
      runtime::preset = 2;
      runtime::nr_follow_input_res = false;
      runtime::nr_resolution_scale = 1.f;
      runtime::look_mode = false;
      runtime::look_accumulation_mode = 0;
      runtime::control_mask_enabled = false;
      runtime::nr_adaptive_enabled = false;
      runtime::edit_reuse_enabled = false;
    }
    const bool render_stage_resolution = scenario.action == "render-stage-resolution";
    const bool present_stage_resolution = scenario.action == "present-stage-resolution";
    const bool same_stage_resolution = scenario.action == "same-stage-resolution"
        || render_stage_resolution || present_stage_resolution;
    const bool cross_stage = scenario.action.starts_with("cross-stage") || same_stage_resolution;
    const bool collapsed = scenario.action == "collapsed" || scenario.action.ends_with("-collapsed")
        || scenario.action.starts_with("preset-") || scenario.action.starts_with("auxiliary-");
    if (cross_stage) {
      runtime::hook_point = runtime::kHookRender;
      runtime::stack_passes = 2;
      runtime::preset = 1;
      runtime::pass_stage[0] = 2;
      runtime::pass_preset[0] = 2;
      if (scenario.action == "cross-stage-resolution" || same_stage_resolution) {
        runtime::pass_resolution_mode[0] = 2;
        runtime::pass_resolution_scale[0] = .67f;
      }
      if (same_stage_resolution) {
        runtime::hook_point = (render_stage_resolution ? runtime::kHookRender : runtime::kHookUpscaled);
        if (present_stage_resolution) runtime::hook_point = runtime::kHookPresent;
        runtime::pass_stage[0] = 0;
        runtime::nr_follow_input_res = false;
        runtime::nr_resolution_scale = 1.f;
      }
      if (scenario.action == "cross-stage-four") {
        runtime::stack_passes = 4;
        runtime::pass_stage[0] = 0;
        runtime::pass_stage[1] = 2;
        runtime::pass_preset[1] = 1;
        runtime::pass_preset[2] = 2;
        runtime::ui_selected_pass = 2;
      } else if (scenario.action == "cross-stage-backward") {
        runtime::hook_point = runtime::kHookUpscaled;
        runtime::pass_stage[0] = 1;
      } else if (scenario.action == "cross-stage-present") {
        runtime::hook_point = runtime::kHookUpscaled;
        runtime::pass_stage[0] = 3;
      }
      const auto plan = runtime::RequestedStagePlan();
      namespace stages = renodx::addons::dlss5::stage_plan;
      if (scenario.action == "cross-stage-backward" || scenario.action == "cross-stage-present") {
        check(!plan.valid && plan.reason == (scenario.action == "cross-stage-backward"
                  ? stages::Reason::BACKWARD_STAGE : stages::Reason::MIXED_PRESENT),
              "unsupported snapshot plan must preserve and explain the requested configuration");
      } else if (same_stage_resolution) {
        check(plan.valid && !plan.mixed && plan.group_count == 1 && plan.groups[0].count == 2,
              "same-stage resolution snapshot keeps one group and two logical passes");
        const auto expected_stage = (present_stage_resolution ? stages::Stage::PRESENT
            : (render_stage_resolution ? stages::Stage::RENDER : stages::Stage::UPSCALED));
        check(plan.groups[0].stage == expected_stage,
              "same-stage resolution editor preserves the requested stage");
      } else {
        check(plan.valid && plan.mixed && plan.group_count == 2,
              "representative cross-stage snapshot requires a valid two-stage plan");
        if (scenario.action == "cross-stage-four") {
          check(plan.groups[0].count == 2 && plan.groups[1].count == 2,
                "four-pass snapshot must show two Render and two Upscaled passes");
        }
      }
    }
    profile::active = -1;
    ui::MonitorInputs window_evidence;
    const bool round_five_monitor = scenario.action.starts_with("r5-monitor");
    auto window_history = (round_five_monitor ? std::make_unique<ui::MonitorHistory>() : nullptr);
    const bool synthetic_window = round_five_monitor || (scenario.action.starts_with("r3-")
        && scenario.action != "r3-hotkey" && scenario.action != "r3-fixed-scale" && scenario.action != "r3-custom-scale");
    if (synthetic_window) {
      window_evidence.card = {.tone = ui::CardTone::kGood, .glyph = ui::CardGlyph::kCheck,
                              .title = "Neural Rendering is on"};
      window_evidence.current_conclusion = "Synthetic clean window";
      window_evidence.recent = {.available = true, .ready = true, .eligible = 120, .injected = 120,
                                .last_sample_ns = 1'000'000'000LL};
      window_evidence.now_ns = 1'500'000'000LL;
      window_evidence.pass_count = (scenario.action == "r3-pass1" ? 1u : (scenario.action == "r3-pass4" ? 4u : 2u));
      if (round_five_monitor) {
        window_evidence.pass_count = scenario.monitor_passes;
      }
      runtime::hook_point = runtime::kHookRender;
      runtime::stack_passes = window_evidence.pass_count;
      runtime::preset = 2;
      runtime::nr_follow_input_res = false;
      runtime::nr_resolution_scale = .67f;
      for (unsigned index = 0; index < window_evidence.pass_count; ++index) {
        auto& pass = window_evidence.passes[index];
        const char* stage = ui::StageDisplayName(index == 0
            ? renodx::addons::dlss5::stage_plan::Stage::RENDER
            : renodx::addons::dlss5::stage_plan::Stage::UPSCALED);
        const char* model = (index == 0 ? "B" : "A");
        if (index != 0) {
          runtime::pass_stage[index - 1] = 2;
          runtime::pass_preset[index - 1] = 1;
        }
        pass = {.requested_stage = stage, .effective_stage = stage,
                .execution_proof = "Synthetic completed submission", .requested_model = model,
                .created_model_request = model, .requested_size = "67%",
                .actual_size = "2560x1440", .gpu_cost = "1.2 ms", .gpu_state = ui::MonitorGpuState::CURRENT};
      }
      if (scenario.action.starts_with("r5-monitor-foveated-")) {
        const bool centered = scenario.action == "r5-monitor-foveated-center";
        runtime::hook_point = runtime::kHookUpscaled;
        runtime::nr_foveated_enabled = true;
        runtime::look_upsample = renodx::addons::dlss5::look::kUpsampleClassic;
        runtime::look_mode = false;
        auto& pass = window_evidence.passes.front();
        pass.requested_stage = pass.effective_stage = ui::StageDisplayName(renodx::addons::dlss5::stage_plan::Stage::UPSCALED);
        pass.execution_confirmed = true;
        pass.spatial_layout = ui::Tr(centered ? "Center-prioritized layout" : "Regular layout");
        pass.spatial_layout += (centered ? "  |  1.403 ms" : "  |  1.632 ms");
        pass.spatial_reason = (centered ? "" : ui::Tr("The compact NR model is temporarily unavailable."));
        pass.actual_size = (centered ? "1199 x 664 (47%)" : "1715 x 965 (67%)");
      }
      window_evidence.gpu_scope = "Synthetic completed submission; not a performance measurement";
      window_evidence.current_limit = "Synthetic window evidence only; no game or GPU inference";
      if (scenario.action == "r3-yellow") {
        window_evidence.card.tone = ui::CardTone::kWarn;
        window_evidence.card.glyph = ui::CardGlyph::kWarning;
        window_evidence.recent.partial = true;
        window_evidence.recent.injected = 80;
        window_evidence.recent.gaps = 40;
        window_evidence.current_conclusion = "Synthetic partial window";
      } else if (scenario.action == "r3-pending") {
        window_evidence.card.tone = ui::CardTone::kIdle;
        window_evidence.recent = {};
        window_evidence.current_conclusion = "Synthetic pending window";
        for (auto& pass : window_evidence.passes) {
          pass.effective_stage.clear();
          pass.execution_proof.clear();
          pass.created_model_request.clear();
          pass.actual_size.clear();
          pass.gpu_cost.clear();
          pass.gpu_state = ui::MonitorGpuState::UNAVAILABLE;
        }
      }
      monitor_fixture = &window_evidence;
      synthetic_monitor_state.open = true;
      if (round_five_monitor) {
        window_evidence.hotkey = "F11";
        window_evidence.current_conclusion = (scenario.action == "r5-monitor-long"
            ? "Synthetic evidence: a deliberately long status for testing wrapping at a larger UI scale"
            : "Synthetic monitor — layout preview");
        window_evidence.now_ns = 60'000'000'000LL;
        window_evidence.summary = {.resolution = "Synthetic global dimensions (raw evidence only)",
            .gpu = "3.6 ms", .fps = "60.0", .fg = "Off", .gpu_reference = true};
        for (unsigned metric = 0; metric < 7; ++metric) {
          auto& series = window_history->series[metric];
          for (int tick = 0; tick < 600; ++tick) {
            const int64_t time = 100'000'000LL * (tick + 1);
            const bool valid = tick < 440 || tick > 460;
            const float value = (metric == 0 ? 60.f : (metric == 1 ? 16.7f : 1.f + metric * .25f))
                * (1.f + .12f * std::sin(tick * .12f));
            series.Add(time, value, valid, metric == 2 && tick < 400);
            if (tick % 63 == 0 && valid) {
              series.Add(time + 10'000'000LL, value * 1.7f, true, metric == 2 && tick < 400);
            }
          }
        }
        window_evidence.history = window_history.get();
        for (auto& pass : window_evidence.passes) {
          pass.execution_confirmed = true;
        }
        synthetic_monitor_state = {.open = true,
            .geometry = {.position = ImVec2(690.f, 30.f), .size = ImVec2(scenario.monitor_width, 1000.f),
                         .ui_scale = scenario.font / 13.f, .valid = true},
            .detailed = scenario.monitor_detailed, .background_opacity = scenario.monitor_opacity,
            .trends = scenario.monitor_trends, .history_seconds = 30, .apply_geometry = true, .fit_content = true};
      }
    } else if (scenario.action == "r3-fixed-scale") {
      runtime::nr_follow_input_res = false;
      runtime::nr_resolution_scale = .58f;
    } else if (scenario.action == "r3-custom-scale") {
      runtime::hook_point = runtime::kHookRender;
      runtime::stack_passes = 2;
      runtime::pass_stage[0] = 2;
      runtime::nr_follow_input_res = false;
      runtime::nr_resolution_scale = .67f;
      runtime::pass_resolution_mode[0] = 2;
      runtime::pass_resolution_scale[0] = .63f;
    }
    panel_width = scenario.width;
    panel_height = (round_five_monitor ? 1800.f : (scenario.action == "viewport" ? 900.f : 1100.f));
    font_size = scenario.font;
    io.DisplaySize = ImVec2(panel_width, panel_height);
    for (auto* window : ImGui::GetCurrentContext()->Windows) {
      window->StateStorage.Clear();
      ImGui::SetScrollY(window, 0.f);
    }
    for (auto& scope : ui::fold_scopes) scope = {};
    settle();
    drain_workers();
    if (scenario.action != "doc-default" && scenario.action != "r7-common"
        && !edit_reuse_snapshot && !synthetic_window && !updates_snapshot && !fg_runtime) {
      // The manager inherits the page's fold scope; keep its custom tools folded until explicitly clicked.
      click(find(collapsed ? "collapse_all" : "expand_all"));
    }
    settle();
    const bool long_page = scenario.action == "expanded" || scenario.action == "collapsed"
        || scenario.action == "pass-independent" || scenario.action == "pass-first" || scenario.action == "doc-default"
        || cross_stage || scenario.action == "gpu-pass-diagnostics" || scenario.action == "gpu-comparison"
        || round_seven || edit_reuse_snapshot || fg_motion_snapshot || amd_flow_snapshot
        || scenario.action == "adaptive-resolution"
        || (scenario.action.starts_with("r2-") && scenario.action != "r2-reset-confirm");
    if (scenario.action == "cross-stage-resolution" || same_stage_resolution) {
      check(items.contains(find("##pass_resolution_scale").id), "independent pass resolution slider is drawn");
      check(runtime::pass_resolution_mode[0].load() == 2
                && std::abs(runtime::pass_resolution_scale[0].load() - .67f) < .0001f,
            "drawing the resolution editor preserves its independent mode and scale");
      check(runtime::pass_stage[0].load() == (same_stage_resolution ? 0u : 2u) && runtime::pass_preset[0].load() == 2,
            "resolution editor preserves Stage and Model selection");
    }
    std::array<ImGuiID, 5> spatial_slider_ids{};
    if (scenario.action == "adaptive-resolution") {
      check(items.contains(find("##adaptive_minimum").id), "adaptive minimum control is drawn when enabled");
      check(runtime::nr_adaptive_target_fps.load() == 120.f && runtime::nr_adaptive_min_scale.load() == .67f,
            "drawing adaptive controls preserves the target and relative minimum");
      const auto& windows = ImGui::GetCurrentContext()->Windows;
      const auto quality_window = std::find_if(windows.begin(), windows.end(), [](const ImGuiWindow* window) {
        return window->Active && std::strstr(window->Name, "/##nr_settings_") != nullptr;
      });
      check(quality_window != windows.end(), "foveated control uses the production quality settings child");
      auto* const foveated_window = *quality_window;
      const auto table_scope = ImHashStr("##quality_columns", 0, foveated_window->ID);
      const auto foveated_scope = ImHashStr(runtime::kSetFoveatedEnabled.key, 0, table_scope);
      const auto foveated_switch = ImHashStr("##value", 0, foveated_scope);
      check(items.contains(foveated_switch), "foveated request switch is drawn alongside adaptive resolution");
      const auto foveated_pos = items.at(foveated_switch).rect.GetCenter();
      io.AddMousePosEvent(foveated_pos.x, foveated_pos.y);
      for (int tick = 0; tick < 40; ++tick) frame();
      check(std::ranges::any_of(tooltip_text, [&](const std::string& line) {
        return line.find(ui::Tr("Classic")) != std::string::npos
            && line.find(scenario.language == 14 ? "常规布局" : "regular layout") != std::string::npos;
      }), "hover names the Classic requirement and the regular-layout fallback");
      const auto original_upsample = runtime::look_upsample.load();
      const auto original = profile::Snapshot();
      check(!runtime::nr_foveated_enabled.load(), "foveated request starts off");
      click(items.at(foveated_switch));
      bool persisted_foveated = false;
      reshade::get_config_value(nullptr, runtime::kConfigSection, runtime::kSetFoveatedEnabled.key, persisted_foveated);
      check(runtime::nr_foveated_enabled.load() && persisted_foveated && profile::Snapshot() == original
                && runtime::look_upsample.load() == original_upsample,
            "enabling foveated NR preserves upsampling, global resolution and adaptive profile");
      for (size_t index = 0; index < std::size(runtime::kFoveatedLayoutSettings); ++index) {
        const auto* setting = runtime::kFoveatedLayoutSettings[index];
        spatial_slider_ids[index] = ImHashStr("##value", 0, ImHashStr(setting->key, 0, table_scope));
        check(items.contains(spatial_slider_ids[index]), "all spatial controls are drawn under the same production switch");
      }
      const auto drag_layout = [&](const runtime::Setting& setting, bool toward_high) {
        const auto slider_id = ImHashStr("##value", 0, ImHashStr(setting.key, 0, table_scope));
        for (int attempt = 0; attempt < 4; ++attempt) {
          const auto& slider = items.at(slider_id);
          const float y = slider.rect.GetCenter().y;
          if (y >= foveated_window->InnerClipRect.Min.y + 1.f && y < foveated_window->InnerClipRect.Max.y - 1.f) break;
          ImGui::SetScrollY(slider.window, slider.window->Scroll.y + y - foveated_window->InnerClipRect.GetCenter().y);
          frame();
          frame();
        }
        const auto track = items.at(slider_id).rect;
        auto expected = runtime::ReadFoveatedLayout();
        const auto old_value = expected.*setting.spatial_field;
        const auto old_config = runtime::configuration_generation.load();
        const auto old_persisted = runtime::ReadPresentRestoreRaw(setting.key);
        io.AddMousePosEvent(track.GetCenter().x, track.GetCenter().y);
        frame();
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMousePosEvent(toward_high ? track.Max.x - 8.f : track.Min.x + 8.f, track.GetCenter().y);
        frame();
        const auto preview = runtime::deferred_slider_edit.preview;
        check(runtime::deferred_slider_edit.setting == &setting && std::lround(preview) != old_value
                  && runtime::ReadFoveatedLayout() == expected
                  && runtime::ReadPresentRestoreRaw(setting.key) == old_persisted
                  && runtime::configuration_generation.load() == old_config,
              "dragging each spatial parameter only previews its value");
        expected.*setting.spatial_field = static_cast<uint32_t>(std::lround(preview));
        io.AddMouseButtonEvent(0, false);
        settle();
        uint32_t persisted = 0;
        reshade::get_config_value(nullptr, runtime::kConfigSection, setting.key, persisted);
        check(persisted == expected.*setting.spatial_field && runtime::ReadFoveatedLayout() == expected
                  && runtime::configuration_generation.load() == old_config + 1u && profile::Snapshot() == original,
              "release changes just the selected layout parameter, saves it and refreshes once");
      };
      drag_layout(runtime::kSetFoveatedCenterSize, true);
      drag_layout(runtime::kSetFoveatedCenterX, false);
      drag_layout(runtime::kSetFoveatedTransitionWidth, false);
      drag_layout(runtime::kSetFoveatedCenterY, true);
      drag_layout(runtime::kSetFoveatedOuterDensity, false);
      const auto old_config = runtime::configuration_generation.load();
      click(find(ui::Tr("Restore default spatial layout")));
      check(runtime::ReadFoveatedLayout() == renodx::addons::dlss5::foveated_nr::kDefaultLayout
                && runtime::nr_foveated_enabled.load() && runtime::configuration_generation.load() == old_config + 1u
                && profile::Snapshot() == original,
            "one real reset restores all spatial controls together and keeps the effect enabled");
      click(items.at(foveated_switch));
      reshade::get_config_value(nullptr, runtime::kConfigSection, runtime::kSetFoveatedEnabled.key, persisted_foveated);
      check(!runtime::nr_foveated_enabled.load() && !persisted_foveated && profile::Snapshot() == original,
            "disabling foveated NR restores the previous profile");
      click(find("##adaptive_levels"));
      click(find("2###adaptive_level_2"));
      check(runtime::nr_adaptive_selected_levels.load() == 2,
            "the real level-count control commits two selected levels");
      click(find("##adaptive_levels"));
      click(find("6###adaptive_level_6"));
      check(runtime::nr_adaptive_selected_levels.load() == 6
                && runtime::nr_adaptive_target_fps.load() == 120.f,
            "changing the selected count preserves the independent FPS target");
      click(find(ui::Tr("On-demand (experimental)")));
      check(runtime::nr_adaptive_limited_residency.load() && runtime::nr_adaptive_selected_levels.load() == 6
                && runtime::nr_adaptive_target_fps.load() == 120.f,
            "the real preparation-mode choice preserves the six logical levels and target in both snapshot languages");
      const auto* strategy_name = ui::Tr("Upper capacity on demand");
      if (std::ranges::none_of(items, [&](const auto& entry) { return entry.second.label == strategy_name; })) {
        const auto& windows = ImGui::GetCurrentContext()->Windows;
        const auto quality_window = std::find_if(windows.begin(), windows.end(), [](const ImGuiWindow* window) {
              return window->Active && std::strstr(window->Name, "/##nr_settings_") != nullptr;
            });
        check(quality_window != windows.end(), "adaptive strategy snapshot uses the production settings child");
        const auto scope = ImHashStr(runtime::kSetAdaptiveResourceStrategy.key, 0,
            ImHashStr("##quality_columns", 0, (*quality_window)->ID));
        const auto combo_id = ImHashStr("##value", 0, scope);
        check(items.contains(combo_id), "adaptive resource strategy dropdown is drawn");
        click(items.at(combo_id));
      }
      click(find(strategy_name));
      uint32_t persisted_strategy = 0;
      reshade::get_config_value(nullptr, runtime::kConfigSection, runtime::kSetAdaptiveResourceStrategy.key, persisted_strategy);
      check(runtime::adaptive_feature_mode.load() == runtime::AdaptiveFeatureMode::UPPER_CAPACITY_ON_DEMAND
                && persisted_strategy == 3 && runtime::nr_adaptive_selected_levels.load() == 6 && runtime::nr_adaptive_limited_residency.load(),
            "the real strategy control changes only the resource strategy, preserving previous residency and level count");
      click(items.at(foveated_switch));
      check(runtime::nr_foveated_enabled.load() && items.contains(spatial_slider_ids[0]),
            "the combined settings preview shows the spatial controls");
    }
    ImGuiID edit_reuse_toggle_id = 0;
    if (edit_reuse_snapshot) {
      ImGuiWindow* quality_window = nullptr;
      for (auto* window : ImGui::GetCurrentContext()->Windows) {
        if (window->Active && std::strstr(window->Name, "/##nr_settings_") != nullptr
            && std::strstr(window->Name, "/gpu_comparison_") == nullptr) {
          quality_window = window;
        }
      }
      check(quality_window != nullptr, "x2 snapshot requires the production settings child");
      const auto scope = ImHashStr("NREditReuse", 0, ImHashStr("##quality_columns", 0, quality_window->ID));
      edit_reuse_toggle_id = ImHashStr("##value", 0, scope);
      check(items.contains(edit_reuse_toggle_id), "snapshot requires the production x2 request switch");
      auto expected = profile::Snapshot();
      expected["NREditReuse"] = true;
      click(items.at(edit_reuse_toggle_id));
      check(runtime::edit_reuse_enabled.load() && profile::Snapshot() == expected,
            "the real x2 snapshot switch changes only its requested setting");
    }
    ImGuiWindow* settings = nullptr;
    const auto fit_settings_page = [&]() {
      bool fitted = false;
      for (int attempt = 0; attempt < 12; ++attempt) {
        settle();
        for (auto* window : ImGui::GetCurrentContext()->Windows) {
          if (window->Active && std::strstr(window->Name, "/##nr_settings_") != nullptr
              && std::strstr(window->Name, "/gpu_comparison_") == nullptr) settings = window;
        }
        check(settings != nullptr, "snapshot production settings child missing");
        // Measure the host's complete chrome budget, including spacing below BeginChild.
        const float desired = std::ceil(panel_height - settings->InnerRect.GetHeight()
                                       + settings->ContentSize.y + settings->WindowPadding.y * 2.f + font_size);
        check(desired < 24000.f, "snapshot content exceeds bounded virtual viewport");
        if (std::abs(panel_height - desired) < 2.f && settings->ScrollMax.y <= 1.f) {
          fitted = true;
          break;
        }
        panel_height = desired;
        io.DisplaySize = ImVec2(panel_width, panel_height);
        ImGui::SetScrollY(settings, 0.f);
      }
      check(fitted && settings->Scroll.y <= 1.f, "full-height snapshot did not settle without scrolling");
      check(settings->DC.CursorMaxPos.y <= settings->InnerRect.Max.y + 1.f, "snapshot bottom controls are clipped");
    };
    if (long_page && !fg_motion_snapshot && !amd_flow_snapshot) {
      fit_settings_page();
      unsigned fold_count = 0;
      for (const auto& [id, item] : items) {
        if ((item.status & ImGuiItemStatusFlags_Openable) == 0) continue;
        // This technical disclosure intentionally does not follow parameter folds.
        if (item.label == "##Recorded working sizes") continue;
        ++fold_count;
        if (scenario.action != "doc-default" && scenario.action != "r7-common" && !edit_reuse_snapshot) {
          check(((item.status & ImGuiItemStatusFlags_Opened) != 0) == !collapsed,
                "snapshot tree/header disagrees with real expand/collapse command");
        }
      }
      const int scope = scenario.page * 8 + (scenario.page == 0 ? static_cast<int>(runtime::hook_point.load())
                                           : scenario.page == 1 ? runtime::ui_selected_pass : 0);
      if (scenario.action != "doc-default" && scenario.action != "r7-common" && !edit_reuse_snapshot) {
        check(ui::fold_scopes[scope].target == !collapsed, "snapshot fold scope target mismatch");
      }
      std::printf("snapshot %s height=%.0f fold_nodes=%u\n", scenario.id.c_str(), panel_height, fold_count);
    }
    if (scenario.action == "viewport") {
      bool scroller = false;
      for (auto* window : ImGui::GetCurrentContext()->Windows) {
        if (window->Active && std::strstr(window->Name, "/##nr_settings_") != nullptr
            && std::strstr(window->Name, "/gpu_comparison_") == nullptr) {
          scroller = window->ScrollbarY && window->ScrollMax.y > 0.f;
        }
      }
      check(scroller, "fixed viewport must expose the production vertical scroller");
    }
    std::string interaction = (scenario.action == "doc-default" ? "production default folds" : "real expand_all/collapse_all button");
    const auto restart_line = std::string(ui::Tr("Restart required")) + ": " + ui::Tr("FG engine");
    const auto shows_temporal_text = [&](const std::string& phrase) {
      return std::ranges::any_of(rendered_text, [&](const auto& text) { return text.text == phrase; });
    };
    const auto setting_value_id = [](const ImGuiWindow* window, const runtime::Setting& setting) {
      return ImHashStr("##value", 0, ImHashStr(setting.key, 0, window->ID));
    };
    const auto choose_setting = [&](const ImGuiWindow* window, const runtime::Setting& setting,
                                    const char* label, const char* following = nullptr) {
      const auto value_id = setting_value_id(window, setting);
      const bool dropdown = items.contains(value_id);
      if (dropdown) {
        const Item target = items.at(value_id);
        click(target);
      }
      const auto option_item = [&](const char* name) -> Item {
        if (dropdown) return find(ui::Tr(name));
        // Clipped segment buttons still emit ItemAdd, but not their label.
        const auto option = items.find(ImHashStr(ui::Tr(name), 0, value_id));
        check(option != items.end(), "the production option exists before scrolling it into view");
        return option->second;
      };
      const auto choice = option_item(label);
      if (following != nullptr) {
        const auto next = option_item(following);
        check(choice.window == next.window && (dropdown ? choice.rect.Min.y < next.rect.Min.y
                                                        : choice.rect.Min.x < next.rect.Min.x),
              "the first production option is displayed before the second");
      }
      check(!choice.disabled, "the production option is enabled");
      click(choice);
    };
    if (sr_snapshot) {
      namespace sr = renodx::addons::dlss5::sr;
      const auto& toggle = runtime::kSetUnifiedDlssSr;
      const auto& preset = runtime::kSetDlssSrPreset;
      const auto& quality = runtime::kSetDlssSrQuality;
      const auto initial = profile::Snapshot();
      const auto toggle_id = ImHashStr("##value", 0, ImHashStr(toggle.key, 0, settings->ID));
      check(items.contains(toggle_id) && !items.at(toggle_id).disabled, "the SR switch is available on Quality");
      click(items.at(toggle_id));
      fit_settings_page();
      check(sr::enabled.load() && shows_temporal_text(ui::Tr("Waiting for a successful DLSS SR call."))
                && !shows_temporal_text(ui::Tr("DLSS SR version"))
                && !shows_temporal_text(ui::Tr("NGX preset report")),
            "an SR request alone does not claim a successful evaluation");
      choose_setting(settings, preset, "K");
      choose_setting(settings, quality, "Balanced");
      const auto& per_mode = runtime::kSetDlssSrRatios[static_cast<size_t>(sr::GameMode::BALANCED)];
      choose_setting(settings, per_mode, "66.67%");
      check(sr::ReadSettings() == sr::Settings{.enabled = true, .preset = 11}
                && runtime::ReadPresentRestoreRaw(toggle.key) == "1" && runtime::ReadPresentRestoreRaw(preset.key) == "11"
                && runtime::ReadPresentRestoreRaw(quality.key) == "2" && profile::Snapshot() == initial
                && runtime::ReadPresentRestoreRaw(per_mode.key) == "6667" && !sr::unified_ratio
                && !sr::ResolveRatio(sr::GameMode::QUALITY).basis_points,
            "the production ratio control changes Balanced without changing Quality or the model");
      const auto scope_id = ImHashStr("##value", 0, ImHashStr(runtime::kSetDlssSrUnifiedRatio.key, 0, settings->ID));
      click(items.at(scope_id));
      fit_settings_page();
      choose_setting(settings, runtime::kSetDlssSrGlobalRatio, "50.00%");
      check(sr::unified_ratio && sr::ResolveRatio(sr::GameMode::QUALITY).basis_points == 5000
                && !shows_temporal_text(ui::Tr("Game mode to edit"))
                && shows_temporal_text(ui::Tr("Global render ratio")) && per_mode.Get() == 6667.f,
            "the explicit global control replaces the editor and keeps per-mode settings");
      click(items.at(scope_id));
      fit_settings_page();
      check(!sr::unified_ratio && sr::ResolveRatio(sr::GameMode::BALANCED).basis_points == 6667
                && shows_temporal_text(ui::Tr("Render ratio (Balanced)")) && !shows_temporal_text(ui::Tr("Global render ratio")),
            "turning off unified ratio restores the per-mode controls");
      const bool fsr = scenario.doc_role.empty() && scenario.language == 14;
      sr::Binding binding{.token = 1, .source = (fsr ? sr::Source::FFX : sr::Source::XESS),
                          .requested = sr::ReadSettings(), .create_preset = 11,
                          .create_quality = sr::QualityFromDimensions(2560, 1440, 3840, 2160),
                          .render_width = 3840, .render_height = 2160, .output_width = 3840, .output_height = 2160,
                          .game_mode = (fsr ? sr::GameMode::UNKNOWN : sr::GameMode::BALANCED)};
      const auto evaluate = [&](uint32_t width, uint32_t height) {
        renodx::addons::dlss5::bridge::OwnedParameters input;
        input.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, width);
        input.Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, height);
        sr::ObserveEvaluation(binding, &input, NVSDK_NGX_Result_Success);
      };
      binding.runtime = {.major = 310, .minor = 9, .patch = 16};
      const auto report_row = [&](const char* label, const std::string& value) {
        const auto row = std::ranges::find_if(rendered_text, [&](const auto& text) {
          return text.window == settings && text.text == ui::Tr(label);
        });
        return row != rendered_text.end() && std::next(row) != rendered_text.end()
            && std::next(row)->window == settings && std::next(row)->text == value;
      };
      sr::ObserveEvaluation(binding, nullptr, NVSDK_NGX_Result_Success);
      fit_settings_page();
      check(!sr::Snapshot().render_confirmed && !shows_temporal_text(ui::Tr("Target render size")),
            "a create maximum is not presented as an evaluated image");
      evaluate(2561, 1439);
      auto& cache = sr::internal::driver_cache;
      check(cache.Begin(cache.next_query_ms), "synthetic SR evaluation requests driver feedback");
      cache.Publish({.available = true, .evaluated = true, .preset = 11});
      fit_settings_page();
      check(report_row("DLSS SR version", ui::Tr("Not reported"))
                && !shows_temporal_text(ui::Tr("Target render size")),
            "a version without runtime evidence stays unknown and one-pixel rounding does not flag a mismatch");
      check(report_row("NGX preset report", ui::Tr("Not reported"))
                && report_row("Driver report", std::string(ui::Tr("DLSS SR preset")) + " K")
                && !shows_temporal_text(ui::Tr("Driver override")),
            "the driver cannot supply a missing per-feature NGX report");
      sr::RequestDriverRefresh();
      check(cache.Begin(cache.next_query_ms), "the driver can select a runtime independently of the preset");
      cache.Publish({.available = true, .evaluated = true, .dll_loaded = true, .dll_selected = true});
      fit_settings_page();
      check(shows_temporal_text(ui::Tr("Driver selected the DLSS SR runtime."))
                && !shows_temporal_text(ui::Tr("No driver override reported."))
                && !shows_temporal_text(ui::Tr("Driver override")),
            "DLL selection alone reports neither a preset override nor a conflicting negative message");
      ++binding.token;
      binding.ngx_preset = 11;
      binding.runtime.evidence = sr::RuntimeEvidence::FEATURE_IMAGE;
      binding.runtime.revision = 7;
      binding.create_quality = sr::QualityFromDimensions(1920, 1080, 3840, 2160);
      if (!fsr) {
        sr::RecordSizeQuery(sr::Source::XESS, 102, sr::ResolveRatio(sr::GameMode::BALANCED),
                            {3840, 2160}, {1920, 1080}, {2560, 1440}, {1920, 1080}, {3840, 2160});
      }
      evaluate(1920, 1080);
      check(cache.Begin(cache.next_query_ms), "the driver can report a mode-only override");
      cache.Publish({.available = true, .evaluated = true, .quality_overridden = true, .preset = 13, .quality = 2});
      fit_settings_page();
      check(report_row("DLSS SR version", "310.9.16.7")
                && (fsr ? !shows_temporal_text(ui::Tr("Target render size"))
                        : report_row("Target render size", std::string("2560x1440 · ") + ui::Tr("Actual size differs")))
                && shows_temporal_text(fsr
                    ? "DX12 · FSR -> DLSS SR · 1920x1080 -> 3840x2160"
                    : "DX12 · XeSS -> DLSS SR · 1920x1080 -> 3840x2160"),
            "a different target never replaces the actual render size or asserts why it differs");
      check(fsr ? !shows_temporal_text(ui::Tr("Last size query"))
                : report_row("Last size query", "1920x1080 -> 2560x1440"),
            "only a known game mode can associate a mismatched input with a size recommendation");
      check(report_row("NGX preset report", "K")
                && shows_temporal_text(ui::Tr("NGX and the driver reported different presets."))
                && report_row("Driver report", std::string(ui::Tr("DLSS SR preset")) + " M")
                && report_row("Driver override", std::string(ui::Tr("DLSS SR mode")) + " " + ui::Tr("Quality")),
            "a quality override neither hides the reported preset nor marks it as overridden");
      ++binding.token;
      binding.ngx_preset = 13;
      binding.ngx_preset_override = true;
      binding.runtime.evidence = sr::RuntimeEvidence::NGX_LOG;
      binding.runtime.revision = 0;
      binding.create_quality = sr::QualityFromDimensions(2560, 1440, 3840, 2160);
      evaluate(2560, 1440);
      check(cache.Begin(cache.next_query_ms), "the driver feedback can refresh");
      cache.Publish({.available = true, .evaluated = scenario.language != 14, .preset_overridden = true, .preset = 13});
      fit_settings_page();
      check(shows_temporal_text(fsr
                ? "DX12 · FSR -> DLSS SR · 2560x1440 -> 3840x2160"
                : "DX12 · XeSS -> DLSS SR · 2560x1440 -> 3840x2160"),
            "the SR source and dimensions use arrows supported by the default font");
      check(report_row("DLSS SR version", "310.9.16")
                && !shows_temporal_text(ui::Tr("Target render size")),
            "the confirmed SR runtime omits its zero revision and the actual size matches the requested target");
      check(report_row("NGX preset report", std::string("M · ") + ui::Tr("Override applied"))
                && !shows_temporal_text(ui::Tr("NGX and the driver reported different presets."))
                && report_row("Driver override", std::string(ui::Tr("DLSS SR preset")) + " M")
                && report_row("At creation", std::string("K · ") + ui::Tr("Quality"))
                && (fsr ? !shows_temporal_text(ui::Tr("Game mode in use"))
                        : report_row("Game mode in use", ui::Tr("Balanced"))),
            "the application mode, translated DLSS mode and driver preset have independent evidence");
      interaction = "real SR switch, preset and mode controls with a synthetic driver override";
    }
    const bool deblur = video_sr_snapshot && scenario.doc_role.empty() && scenario.language == 14;
    const auto* video_sr_receipt = (deblur ? "1920x1080 -> 1920x1080 · NR x1 -> VSR -> NR x1"
                                          : "1920x1080 -> 3840x2160 · NR x1 -> VSR -> NR x1");
    if (video_sr_snapshot) {
      const auto initial = profile::Snapshot();
      const auto mode = (deblur ? video::Mode::ENHANCE : video::Mode::FIT);
      const bool vulkan = !scenario.doc_role.empty() || deblur;
      runtime::vulkan_present_seen = vulkan;
      runtime::temporal_vulkan_present_ready = false;
      choose_setting(settings, runtime::kSetVideoSrMode, deblur ? "Deblur only" : "Fit window or screen");
      fit_settings_page();
      check(shows_temporal_text(ui::Tr("Vulkan input scale")) == (vulkan && !deblur),
            "the optional Vulkan input scale appears only for fitting a Vulkan window");
      if (vulkan && !deblur) {
        click(items.at(setting_value_id(settings, runtime::kSetVideoSrVulkanInput)));
        const auto percent = video::RequestedVulkanInputPercent();
        check(percent > 25u && percent < 100u
                  && runtime::ReadPresentRestoreRaw("NRVideoSRVulkanInput") == std::to_string(percent),
              "the Vulkan input slider saves a game-specific percentage");
        runtime::kSetVideoSrVulkanInput.Commit(50.f);
        fit_settings_page();
      }
      check(shows_temporal_text(ui::Tr("VSR is not attached. Restart the game to enable it."))
                && !runtime::kSetUnifiedDlssSr.Get(),
            "VSR can be requested on its own without reporting an active output");
      choose_setting(settings, runtime::kSetVideoSrQuality, "3");
      choose_setting(settings, runtime::kSetVideoSrPassesBefore, "1");
      // Start away from the midpoint so the click exercises persistence.
      runtime::kSetVideoSrStrength.Commit(75.f);
      const auto slider = items.at(setting_value_id(settings, runtime::kSetVideoSrStrength));
      click(slider);
      const auto strength = video::strength.load();
      check(runtime::ReadPresentRestoreRaw("NRVideoSRMode") == (deblur ? "2" : "1")
                && runtime::ReadPresentRestoreRaw("NRVideoSRQuality") == "3"
                && runtime::ReadPresentRestoreRaw("NRVideoSRPassesBefore") == "1"
                && strength == 50u
                && runtime::ReadPresentRestoreRaw("NRVideoSRStrength") == std::to_string(strength)
                && profile::Snapshot() == initial,
            "VSR mode, quality, strength and order persist independently of profile slots");
      {
        // A Vulkan window accepting both Present passes has registered its NR route.
        runtime::temporal_vulkan_present_ready = vulkan;
        std::unique_lock lock(video::output.mutex);
        video::output.latest = {.state = video::State::ACTIVE, .mode = mode,
            .input_width = 1920, .input_height = 1080,
            .output_width = (deblur ? 1920u : 3840u), .output_height = (deblur ? 1080u : 2160u),
            .level = video::QualityLevel(!deblur, 3), .before = 1, .after = 1, .accepted = 73};
      }
      fit_settings_page();
      check(shows_temporal_text(video_sr_receipt)
                && !shows_temporal_text(ui::Tr("Restart the game to change the VSR output mode.")),
            "the VSR receipt shows actual dimensions and the successful passes on either side");
      interaction = "real VSR controls with a synthetic two-pass Present receipt";
    }
    ImGuiID fg_switch_id = 0;
    ImRect motion_bounds;
    const auto multiplier_option_id = [&](const ImGuiWindow* window, const runtime::Setting& setting, const char* label) {
      return ImHashStr(ui::Tr(label), 0, setting_value_id(window, setting));
    };
    const auto current_pacing_is = [&](const ImGuiWindow* window, const char* value) {
      const auto label = std::ranges::find_if(rendered_text, [&](const auto& item) {
        return item.window == window && item.text == ui::Tr("Current pacing");
      });
      return label != rendered_text.end() && std::next(label) != rendered_text.end()
          && std::next(label)->window == window && std::next(label)->text == value;
    };
    if (fg_vfg_snapshot || fg_dlss_mfg_snapshot) {
      const auto wait_for_driver = [&]() {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        do {
          frame();
          std::this_thread::yield();
        } while (ui::driver_settings::state.Busy() && std::chrono::steady_clock::now() < deadline);
        check(!ui::driver_settings::state.Busy(), "the mocked driver profile worker publishes its result");
        fit_settings_page();
      };
      fit_settings_page();
      wait_for_driver();
      check(items.contains(ImHashStr("##driver_vsync", 0, settings->ID))
                && items.contains(ImHashStr("##driver_fps", 0, settings->ID))
                && items.contains(ImHashStr("##driver_gsync", 0, settings->ID)),
            "every FG backend exposes all three per-game driver controls");
      check(shows_temporal_text(ui::Tr("For smoother frame pacing, enable G-SYNC and driver V-Sync, then set a driver FPS limit here."))
                == fg_dlss_mfg_snapshot,
            "the DLSS MFG recommendation is visible only for the DLSS MFG backend");
      if (fg_dlss_mfg_snapshot && !fg_mfg_vfg_snapshot) {
        const auto original_cap = runtime::kSetIndependentFgOutputFps.Get();
        const auto original_xefg_cap = runtime::kSetIndependentXeFGTargetLimit.Get();
        const auto original_vfg_cap = runtime::kSetIndependentVfgTargetLimit.Get();
        const auto select_driver = [&](const char* id, const char* label) {
          click(items.at(ImHashStr(id, 0, settings->ID)));
          click(find(ui::Tr(label)));
          wait_for_driver();
        };
        const unsigned prior_writes = driver_fixture_writes;
        check(driver_fixture.vsync.inherited && driver_fixture.fps.inherited && driver_fixture.gsync.inherited,
              "opening the driver settings does not change any profile setting");
        select_driver("##driver_gsync", "Disabled");
        check(driver_fixture.gsync.value == driver::kGsyncDisabled && !driver_fixture.gsync.inherited,
              "the production G-SYNC combo explicitly disables G-SYNC");
        select_driver("##driver_gsync", "Enabled");
        check(driver_fixture.gsync.value == driver::kGsyncEnabled && driver_fixture.gsync.inherited,
              "the production G-SYNC combo enables G-SYNC and reads back the profile");
        select_driver("##driver_vsync", "Force on");
        check(driver_fixture.vsync.value == driver::kVsyncOn && !driver_fixture.vsync.inherited,
              "the production V-Sync combo explicitly forces on and reads back the game profile");
        select_driver("##driver_fps", "116 FPS (120 Hz)");
        check(driver_fixture.fps.value == 116 && !driver_fixture.fps.inherited,
              "the production FPS combo writes the 120 Hz VRR cap and reads it back");
        select_driver("##driver_fps", "Custom");
        const auto custom_id = ImHashStr("##driver_custom_fps", 0, settings->ID);
        check(items.contains(custom_id), "selecting Custom opens the real numeric FPS field");
        click(items.at(custom_id));
        io.AddKeyEvent(ImGuiMod_Ctrl, true);
        io.AddKeyEvent(ImGuiKey_A, true);
        frame();
        io.AddKeyEvent(ImGuiKey_A, false);
        io.AddKeyEvent(ImGuiMod_Ctrl, false);
        frame();
        io.AddInputCharactersUTF8("111");
        frame();
        frame();
        click(find("driver_apply"));
        wait_for_driver();
        check(driver_fixture.fps.value == 111 && !driver_fixture.fps.inherited,
              "custom FPS is written through the actual input and Apply button");
        select_driver("##driver_fps", "Global");
        select_driver("##driver_vsync", "Global");
        check(driver_fixture.vsync.inherited && driver_fixture.fps.inherited && driver_fixture.gsync.inherited
                  && driver_fixture_writes == prior_writes + 7
                  && runtime::kSetIndependentFgOutputFps.Get() == original_cap
                  && runtime::kSetIndependentXeFGTargetLimit.Get() == original_xefg_cap
                  && runtime::kSetIndependentVfgTargetLimit.Get() == original_vfg_cap,
              "Global restores inheritance without modifying the independent FG limit or target linkage");
      }
    }

    if (fg_panel_snapshot) {
      const auto& shows = shows_temporal_text;
      const auto* cap_guidance = ui::Tr(
          "For the best experience, set the frame rate limit in your graphics driver or RTSS to 3–4 FPS below your display refresh rate and enable VSync.");
      const auto* vfg_guidance = ui::Tr(
          "For NVIDIA VFG, turn off in-game VSync and use the FG output FPS limit below "
          "instead of limiting FPS in the graphics driver or RTSS.");
      const auto* vfg_driver_guidance = ui::Tr(
          "For NVIDIA VFG driver pacing, turn off in-game VSync. To cap FPS, use the NVIDIA Control Panel "
          "and set the Nexus limit to 0.");
      const auto select_page = [&](fg_panel::Page page) {
        const bool dropdown = std::ranges::any_of(items, [](const auto& item) { return item.second.label == "##nr_pages"; });
        if (dropdown) click(find("##nr_pages"));
        std::optional<float> previous_position;
        for (const char* name : {"Quality", "Multi-Pass", "Frame generation", "Diagnostics", "Advanced"}) {
          const Item item = find(ui::Tr(name));
          const float position = dropdown ? item.rect.Min.y : item.rect.Min.x;
          check(!item.disabled && (!previous_position || *previous_position < position),
                "production navigation shows all five pages in order");
          previous_position = position;
        }
        click(find(ui::Tr(fg_panel::kPageNames[fg_panel::PagePosition(page)])));
        settle();
        check(runtime::ui_menu_page == static_cast<int>(page), "FG snapshot navigation uses stable production page IDs");
      };
      const auto engine_line = [](const char* selected) {
        return std::string(ui::Tr("Requested")) + ": " + ui::Tr(selected)
            + " | " + ui::Tr("Saved") + ": " + ui::Tr(selected)
            + " | " + ui::Tr("This window") + ": " + ui::Tr("AMD FSR");
      };
      const auto choose_engine = [&](fg_panel::Engine engine, const char* following = nullptr) {
        choose_setting(find("open_fg_diagnostics").window,
                       runtime::kSetIndependentDxgiBackend, fg_panel::EngineLabel(engine), following);
        check(wait_for_fg_disk(static_cast<uint32_t>(engine)), "the worker has seen the engine in the isolated INI");
        settle();
        uint32_t saved = UINT32_MAX;
        check(runtime::kSetIndependentDxgiBackend.Get() == static_cast<float>(engine)
                  && reshade::get_config_value(nullptr, runtime::kConfigSection, runtime::kSetIndependentDxgiBackend.key, saved)
                  && saved == static_cast<uint32_t>(engine),
              "actual engine control persists through the isolated ReShade.ini writer");
        check(shows(engine_line(fg_panel::EngineLabel(engine))), "saved engine and current-window engine are rendered separately");
      };
      const ImVec2 quality_switch_size = find("##nr_enable").rect.GetSize();
      const auto toggle_fg = [&](bool enabled) {
        const auto& setting = runtime::kSetIndependentFg;
        const auto* window = find("open_fg_diagnostics").window;
        fg_switch_id = ImHashStr("##value", 0, ImHashStr(setting.key, 0, window->ID));
        check(items.contains(fg_switch_id) && !items.at(fg_switch_id).disabled, "the actual FG switch is available");
        const Item toggle = items.at(fg_switch_id);
        check(std::abs(toggle.rect.GetWidth() - quality_switch_size.x) <= 1.f
                  && std::abs(toggle.rect.GetHeight() - quality_switch_size.y) <= 1.f,
              "the FG control has the same switch shape as the Quality toggle");
        const bool nr_enabled = runtime::enabled.load();
        const float engine = runtime::kSetIndependentDxgiBackend.Get();
        click(toggle);
        check(setting.Get() == (enabled ? 1.f : 0.f)
                  && runtime::ReadPresentRestoreRaw(setting.key) == (enabled ? "1" : "0")
                  && runtime::enabled.load() == nr_enabled && runtime::kSetIndependentDxgiBackend.Get() == engine,
              "clicking the FG switch saves NRIndependentFG without changing NR or the selected engine");
      };

      select_page(fg_panel::Page::FRAME_GENERATION);
      check(shows(ui::Tr("Driver V-Sync")) && shows(ui::Tr("Driver FPS limit")) && shows(ui::Tr("Driver G-SYNC"))
                && !shows(ui::Tr("For smoother frame pacing, enable G-SYNC and driver V-Sync, then set a driver FPS limit here.")),
            "the initial AMD FSR page has all three driver controls without the DLSS recommendation");
      check(wait_for_fg_disk(0u), "the worker has seen the initial AMD engine in the isolated INI");
      settle();
      if (scenario.language == 14) {
        check(std::string_view(ui::Tr("Frame generation")) == "补帧", "the FG page uses its Simplified Chinese translation");
        check(std::string_view(ui::Tr("Nexus pacing")) == "Nexus 排帧", "all XeFG multipliers use the same short Nexus label");
        check(std::string_view(cap_guidance)
                  == "建议在显卡驱动或 RTSS 中将帧率上限设为比显示器刷新率低 3–4 FPS，并开启垂直同步，以获得最佳体验",
              "XeSS-FG guidance uses its Simplified Chinese translation");
        check(std::string_view(vfg_guidance)
                  == "使用 NVIDIA VFG 时，建议关闭游戏内垂直同步，并用下方的「补帧输出上限（FPS）」限帧，不要用显卡驱动或 RTSS 锁帧。",
              "VFG guidance recommends disabling in-game VSync and using the Simplified Chinese output limit");
      }
      const auto* fg_window = find("open_fg_diagnostics").window;
      const auto toggle_id = [&](const runtime::Setting& setting) {
        return ImHashStr("##value", 0, ImHashStr(setting.key, 0, fg_window->ID));
      };
      check(!items.at(toggle_id(runtime::kSetIndependentFg)).disabled
                && shows(ui::Tr("Optical flow estimation"))
                && !shows(ui::Tr("Depth estimator"))
                && !shows(cap_guidance) && !shows(vfg_guidance)
                && shows(ui::Tr("With estimation off, only frames with game motion and depth can generate extra frames.")),
            "without estimation the player can explicitly request native-only FG");
      {
        namespace input = renodx::addons::dlss5::fg::input;
        const auto prior = input::available.load();
        input::Expose(input::Source::DLSS_G);
        const bool hooks = runtime::hooks_enabled.exchange(true);
        const bool sl = runtime::streamline_hooks_enabled.exchange(false);
        const bool automatic = runtime::streamline_escalation_allowed.exchange(true);
        settle();
        check(runtime::AllowsFgInput(input::Source::DLSS_G) && !shows(ui::Tr("DLSS-G")),
              "the AMD FSR engine does not expose a detected native input");
        choose_engine(fg_panel::Engine::INTEL_XEFG);
        runtime::streamline_escalation_allowed = false;
        settle();
        check(!runtime::AllowsFgInput(input::Source::DLSS_G) && runtime::AllowsFgInput(input::Source::NEXUS)
                  && !shows(ui::Tr("DLSS-G")),
              "explicit NGX-only mode does not offer DLSS-G conversion when its options are detectable");
        runtime::streamline_escalation_allowed = true;
        settle();
        choose_setting(fg_window, runtime::kSetFgInput, "DLSS-G");
        settle();
        check(runtime::kSetFgInput.Get() == 1.f
                  && runtime::kSetIndependentDxgiBackend.Get() == static_cast<float>(fg_panel::Engine::INTEL_XEFG)
                  && !items.contains(multiplier_option_id(fg_window, runtime::kSetIndependentDxgiBackend, "AMD FSR"))
                  && !items.contains(multiplier_option_id(fg_window, runtime::kSetIndependentDxgiBackend, "NVIDIA VFG"))
                  && shows(std::string(ui::Tr("Restart required")) + ": " + ui::Tr("FG input"))
                  && input::route.Selected() == input::Source::NEXUS,
              "a native request is separate from the engine and does not transfer the live swap chain");
        fit_settings_page();
        const auto reflex_toggle = toggle_id(runtime::kSetNativeReflexToXeLL);
        check(runtime::kSetNativeReflexToXeLL.fallback == 0.f && runtime::kSetNativeReflexToXeLL.Get() == 0.f
                  && items.contains(reflex_toggle) && shows(ui::Tr("Use XeLL instead of Reflex (experimental)")),
              "DLSS-G conversion offers the default-off experimental XeLL option");
        click(items.at(reflex_toggle));
        fit_settings_page();
        check(runtime::kSetNativeReflexToXeLL.Get() == 1.f
                  && !renodx::addons::dlss5::fg::native_reflex::active.load(),
              "the menu saves the new choice without changing the live input wait");
        click(items.at(reflex_toggle));
        fit_settings_page();
        check(runtime::kSetNativeReflexToXeLL.Get() == 0.f, "the XeLL choice is reversible");
        choose_setting(fg_window, runtime::kSetFgInput, "Nexus FG");
        input::available.store(prior);
        runtime::streamline_escalation_allowed = automatic;
        runtime::streamline_hooks_enabled = sl;
        runtime::hooks_enabled = hooks;
        settle();
        check(runtime::kSetFgInput.Get() == 0.f && shows(ui::Tr("Optical flow estimation")) && !items.contains(reflex_toggle),
              "switching back to Nexus FG restores independent controls and hides native Reflex translation");
        choose_engine(fg_panel::Engine::AMD_FSR);
      }
      const auto match_id = ImHashStr("##value", 0, ImHashStr("NRNativeGuideSingleView", 0, fg_window->ID));
      check(!items.contains(match_id) && !shows(ui::Tr("Match single-view guides")),
            "standalone FSR does not offer manual guide matching");
      {
        choose_engine(fg_panel::Engine::NVIDIA_VFG, "AMD FSR");
        const auto& pacing = runtime::kSetVfgPreferDriver;
        const auto& multiplier = runtime::kSetIndependentVfgMultiplier;
        const auto driver_option = multiplier_option_id(fg_window, pacing, "Prefer NVIDIA driver");
        check(!items.at(toggle_id(runtime::kSetIndependentFg)).disabled && shows(restart_line)
                  && shows(ui::Tr(fg_panel::OwnerLabel(fg_panel::Owner::NEXUS_FSR)))
                  && shows(ui::Tr("NVIDIA VFG supports DirectX 12 with SDR, HDR10 or scRGB."))
                  && !shows(ui::Tr("Depth estimator")) && shows(ui::Tr("FG output FPS limit"))
                  && shows(vfg_guidance) && !shows(cap_guidance) && shows(ui::Tr("Frame pacing"))
                  && shows(ui::Tr("Nexus pacing")) && !items.contains(driver_option) && !items.contains(toggle_id(pacing)),
              "fixed VFG 2x shows its Nexus pacing and advice even when AMD still owns the window");
        choose_setting(fg_window, multiplier, "4x");
        settle();
        check(!items.contains(multiplier_option_id(fg_window, pacing, "Intel SDK")),
              "VFG offers only its own pacing providers");
        choose_setting(fg_window, pacing, "Prefer NVIDIA driver", "Nexus pacing");
        settle();
        check(shows(vfg_driver_guidance) && !shows(vfg_guidance) && !shows(cap_guidance)
                  && runtime::ReadPresentRestoreRaw(pacing.key) == "1",
              "VFG driver priority uses the original stored choice and driver cap advice");
        choose_setting(fg_window, multiplier, "2x");
        settle();
        check(shows(vfg_guidance) && !shows(vfg_driver_guidance) && shows(ui::Tr("Nexus pacing"))
                  && !items.contains(driver_option) && !items.contains(toggle_id(pacing))
                  && runtime::ReadPresentRestoreRaw(pacing.key) == "1",
              "fixed VFG 2x uses Nexus pacing without erasing the higher multiplier preference");
        choose_setting(fg_window, multiplier, "4x");
        settle();
        check(shows(vfg_driver_guidance), "returning to a higher fixed VFG multiplier restores the driver preference");
        choose_setting(fg_window, pacing, "Nexus pacing");
        settle();
        check(runtime::ReadPresentRestoreRaw(pacing.key) == "0" && shows(vfg_guidance),
              "selecting Nexus pacing retains the original saved format and cap advice");
        choose_setting(fg_window, multiplier, "2x");
        settle();
        toggle_fg(false);
        toggle_fg(true);
        choose_engine(fg_panel::Engine::AMD_FSR);
        check(!runtime::RequestedIndependentFgEnabled(), "the VFG request does not opt into native-only AMD FG");
        click(items.at(toggle_id(runtime::kSetIndependentFg)));
        check(runtime::RequestedIndependentFgEnabled() && !runtime::TemporalGuideEstimationEnabled()
                  && runtime::ReadPresentRestoreRaw("NRIndependentFG") == "2",
              "the FG switch requests game motion and depth without enabling estimation");
      }
      click(items.at(toggle_id(runtime::kSetTemporalGuideEstimation)));
      settle();
      check(runtime::EffectiveIndependentFgEnabled() && !items.at(toggle_id(runtime::kSetIndependentFg)).disabled,
            "enabling estimation preserves the native-capable independent FG request");
      check(shows(engine_line("AMD FSR")) && !shows(restart_line) && shows(ui::Tr("FG output FPS limit")),
            "the installed AMD engine shows the shared output cap");
      toggle_fg(false);
      check(shows(ui::Tr(fg_panel::ProgressLabel(fg_panel::Progress::STOPPING)))
                && !shows(cap_guidance) && !shows(vfg_guidance),
            "the attached AMD window reports stopping without showing another engine's guidance");
      toggle_fg(true);
      check(shows(ui::Tr(fg_panel::ProgressLabel(fg_panel::Progress::PREPARING))),
            "the attached window reports its existing preparing state when the request is turned On");
      if (nvof_requested) {
        if (!shows(ui::Tr("Pacing safety margin (ms)"))) {
          click(find("independent_ffx_pacing"));
          settle();
        }
        check(shows(ui::Tr("Pacing safety margin (ms)")) && shows(ui::Tr("Pacing variance factor"))
                  && shows(ui::Tr("Allow hybrid sleep")) && shows(ui::Tr("Use fence event waits")),
              "the AMD-owned DXGI window exposes its actual advanced pacing controls");
      }
      check(!shows("Depth estimator") && !shows("深度估算器") && !shows("DA2 input resolution") && !shows("DA2 推理分辨率"),
            "the generation page omits the retired depth estimator controls");
      choose_engine(fg_panel::Engine::INTEL_XEFG, "NVIDIA VFG");
      check(!items.contains(match_id) && !shows(ui::Tr("Match single-view guides")),
            "standalone XeFG does not offer manual guide matching");
      check(shows(restart_line) && shows(cap_guidance) && !shows(vfg_guidance),
            "selecting XeSS-FG shows its driver cap tip and the visible restart warning");
      click(find("open_motion_settings"));
      settle();
      check(runtime::ui_menu_page == static_cast<int>(fg_panel::Page::QUALITY),
            "Frame generation links back to the common motion settings");
      check(!shows("Depth estimator") && !shows("深度估算器") && !shows("DA2 input resolution") && !shows("DA2 推理分辨率"),
            "the quality page also omits the retired controls");
      check(shows(ui::Tr("Motion vectors"))
                && shows(std::string(ui::Tr("Independent frame generation")) + ": " + ui::Tr("Unconfirmed")),
            "the motion settings show their consumer separately without counting the selected estimator as use");
      select_page(fg_panel::Page::FRAME_GENERATION);
      check(shows(engine_line("Intel XeSS-FG")) && shows(restart_line),
            "navigation retains the real saved value and its restart warning without changing the owner");
      choose_engine(fg_panel::Engine::AMD_FSR);
      check(!shows(restart_line), "returning to the current engine clears this restart warning");
      choose_engine(fg_panel::Engine::INTEL_XEFG);
      check(shows(restart_line) && shows(ui::Tr("Unmeasured")) && shows(ui::Tr("FG output FPS limit")),
            "the Intel selection keeps the shared output cap and the pending output rate unmeasured");
      fit_settings_page();
      const auto& multiplier = runtime::kSetXeFGInterpolations;
      const auto xefg_combo_id = setting_value_id(fg_window, multiplier);
      const auto fixed_choice_id = multiplier_option_id(fg_window, multiplier, "2x");
      const auto multiplier_id = items.contains(xefg_combo_id) ? xefg_combo_id : fixed_choice_id;
      check(items.contains(multiplier_id) && !items.at(multiplier_id).disabled
                && shows(ui::Tr("FG output FPS limit")) && shows(ui::Tr("FG engine"))
                && !items.contains(ImHashStr("independent_ffx_pacing", 0, fg_window->ID)),
            "selecting Intel exposes its settings while AMD still owns the current window");
      check(shows(ui::Tr("If frame pacing is uneven or camera movement stutters, try switching this setting on or off and restarting the game.")),
            "the XeSS-FG pacing guidance is visible without a tooltip");
      const auto& high_multiplier_pacing = runtime::kSetXeFGHighMultiplierPacing;
      saved_xefg_multiplier = multiplier.Get();
      saved_xefg_multiplier_ini = runtime::ReadPresentRestoreRaw(multiplier.key);
      saved_xefg_high_multiplier_pacing = high_multiplier_pacing.Get();
      saved_xefg_high_multiplier_pacing_ini = runtime::ReadPresentRestoreRaw(high_multiplier_pacing.key);
      multiplier.Store(multiplier.fallback);
      settle();
      const auto saved_pacing = runtime::kSetXeFGPresentPacing.Get();
      const auto pacing_scope = ImHashStr(high_multiplier_pacing.key, 0, fg_window->ID);
      const auto pacing_value = ImHashStr("##value", 0, pacing_scope);
      const auto explicit_driver = ImHashStr(ui::Tr("NVIDIA driver"), 0, pacing_value);
      check(shows(ui::Tr("Frame pacing")) && shows(ui::Tr("Current pacing")) && shows(ui::Tr("Nexus pacing"))
                && !items.contains(pacing_value) && !items.contains(explicit_driver),
            "2x presents a read-only Nexus mode and a separate actual pacing row");
      runtime::kSetXeFGPresentPacing.Commit(0.f);
      multiplier.Commit(2.f);
      settle();
      choose_setting(find("open_fg_diagnostics").window, high_multiplier_pacing, "Intel SDK");
      check(high_multiplier_pacing.Get() == 1.f && runtime::ReadPresentRestoreRaw(high_multiplier_pacing.key) == "1",
            "3x can select Intel SDK with the legacy 2x switch Off");
      choose_setting(find("open_fg_diagnostics").window, high_multiplier_pacing, "NVIDIA driver");
      check(high_multiplier_pacing.Get() == 2.f && runtime::ReadPresentRestoreRaw(high_multiplier_pacing.key) == "2"
                && !items.contains(toggle_id(runtime::kSetXeFGPresentPacing)),
            "3x saves the strict NVIDIA driver choice without rendering the legacy 2x switch");
      multiplier.Commit(1.f);
      settle();
      check(!items.contains(pacing_value) && !items.contains(explicit_driver) && high_multiplier_pacing.Get() == 2.f,
            "returning to 2x leaves the stored high-multiplier choice dormant");
      multiplier.Commit(2.f);
      settle();
      check(high_multiplier_pacing.Get() == 2.f && runtime::ReadPresentRestoreRaw(high_multiplier_pacing.key) == "2",
            "returning to 3x retains the strict NVIDIA driver choice");
      choose_setting(find("open_fg_diagnostics").window, high_multiplier_pacing, "Prefer NVIDIA driver");
      check(high_multiplier_pacing.Get() == 0.f && runtime::ReadPresentRestoreRaw(high_multiplier_pacing.key) == "0",
            "the default high-multiplier choice is available and persists");
      multiplier.Commit(3.f);
      settle();
      choose_setting(find("open_fg_diagnostics").window, high_multiplier_pacing, "Nexus pacing");
      check(high_multiplier_pacing.Get() == 3.f && runtime::ReadPresentRestoreRaw(high_multiplier_pacing.key) == "3",
            "4x saves the explicit Nexus pacing preference");
      multiplier.Commit(1.f);
      runtime::kSetXeFGPresentPacing.Commit(saved_pacing);
      settle();
      check(!items.contains(pacing_value) && !items.contains(explicit_driver) && high_multiplier_pacing.Get() == 3.f,
            "2x retains its read-only pacing row and preserves the higher-multiplier Nexus preference");
      const auto& dynamic = runtime::kSetIndependentXeFGDynamic;
      const auto manual_cap_id = ImHashStr("##independent_fg_output_fps", 0, fg_window->ID);
      const auto auto_target_id = ImHashStr("##independent_fg_dynamic_target", 0, fg_window->ID);
      choose_setting(fg_window, multiplier, "Dynamic");
      settle();
      check(dynamic.Get() == 1.f && multiplier.Get() == 1.f && shows(ui::Tr("Maximum FG multiplier"))
                && shows(ui::Tr("Target output FPS")) && shows(ui::Tr("Pending confirmation"))
                && items.contains(toggle_id(runtime::kSetXeFGPresentPacing)) && high_multiplier_pacing.Get() == 3.f,
            "XeFG Auto displays its separate maximum and soft target without changing saved 2x or high-multiplier owner");
      const auto xe_limit = toggle_id(runtime::kSetIndependentXeFGTargetLimit);
      check(items.contains(auto_target_id) && !items.contains(manual_cap_id) && items.contains(xe_limit)
                && runtime::kSetIndependentXeFGTargetLimit.Get() == 0.f,
            "XeFG Auto offers one FPS input and the default-off Nexus link");
      const auto auto_fps_width = items.at(auto_target_id).rect.GetWidth();
      click(items.at(xe_limit));
      settle();
      check(runtime::kSetIndependentXeFGTargetLimit.Get() == 1.f && runtime::kSetIndependentVfgTargetLimit.Get() == 0.f,
            "the production link is saved only for the selected backend");
      choose_setting(fg_window, multiplier, "2x");
      settle();
      check(dynamic.Get() == 0.f && !shows(ui::Tr("Maximum FG multiplier")) && multiplier.Get() == 1.f
                && items.contains(manual_cap_id) && !items.contains(auto_target_id) && !items.contains(xe_limit),
            "the existing fixed choice restores the original independent FPS input and hides the Auto link");
      check(auto_fps_width <= 8.f * scenario.font + 1.f && std::abs(items.at(manual_cap_id).rect.GetWidth() - auto_fps_width) <= 1.f,
            "the XeFG target and fixed limit have the same compact input width");
      const char* priority_combo = "##independent_xefg_display_queue_priority";
      const auto& copy_order = runtime::kSetXeFGDx11CopyOrder;
      const auto copy_order_id = ImHashStr("##value", 0, ImHashStr(copy_order.key, 0, find(priority_combo).window->ID));
      check(shows(ui::Tr("DX11 copy ordering (experimental)")), "the DX11 copy ordering label retains the experimental notice");
      check(shows(ui::Tr("Requires XeSS-FG 2x with experimental pacing on DX11 Bridge. Frame pacing and camera response can vary by game. "
                         "Restart the game after changing this setting."))
                && items.at(copy_order_id).disabled == (saved_pacing == 0.f) && copy_order.Get() == 0.f,
            "the copy ordering switch starts Off, requires pacing, and shows its scope without a tooltip");
      check(shows(ui::Tr("XeSS-FG display queue priority"))
                && find(priority_combo).disabled == (saved_pacing == 0.f)
                && runtime::kSetXeFGDisplayQueuePriority.Get() == 0.f,
            "the actual XeFG panel starts at Normal and gates the combo on async pacing");
      runtime::kSetXeFGPresentPacing.Commit(1.f);
      settle();
      check(!items.at(copy_order_id).disabled, "copy ordering can be selected at 2x with experimental pacing");
      click(items.at(copy_order_id));
      check(copy_order.Get() == 1.f && runtime::ReadPresentRestoreRaw(copy_order.key) == "1",
            "the copy ordering control saves On");
      multiplier.Commit(2.f);
      settle();
      check(items.at(copy_order_id).disabled && copy_order.Get() == 1.f,
            "3x keeps the saved copy ordering choice dormant");
      multiplier.Commit(1.f);
      settle();
      click(items.at(copy_order_id));
      check(copy_order.Get() == 0.f && runtime::ReadPresentRestoreRaw(copy_order.key) == "0",
            "the copy ordering control saves Off again");
      click(find(priority_combo));
      click(find(ui::Tr("High priority")));
      check(runtime::kSetXeFGDisplayQueuePriority.Get() == 1.f
                && runtime::ReadPresentRestoreRaw(runtime::kSetXeFGDisplayQueuePriority.key) == "1",
            "the actual display queue priority combo saves High");
      click(find(priority_combo));
      click(find(ui::Tr("Normal priority")));
      check(runtime::kSetXeFGDisplayQueuePriority.Get() == 0.f
                && runtime::ReadPresentRestoreRaw(runtime::kSetXeFGDisplayQueuePriority.key) == "0",
            "the actual display queue priority combo saves Normal again");
      runtime::kSetXeFGPresentPacing.Commit(saved_pacing);
      settle();
      const auto window = reinterpret_cast<const void*>(fg_runtime->output.swapchain);
      fg_panel::Runtime previous;
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& actual = runtime::present_streams.at(window).temporal_fg_ui;
        previous = actual;
        actual.owner = fg_panel::Owner::EXTERNAL_XEFG;
        actual.installed_engine.reset();
      }
      settle();
      check(shows(ui::Tr(fg_panel::OwnerLabel(fg_panel::Owner::EXTERNAL_XEFG)))
                && shows(ui::Tr("Provide inputs to external FG"))
                && runtime::kSetIndependentDxgiBackend.Get() == 1,
            "the actual external owner is rendered without changing the saved Intel engine");
      check(!items.contains(xefg_combo_id) && !items.contains(fixed_choice_id)
                && !shows(ui::Tr("FG multiplier")) && shows(ui::Tr("FG output FPS limit"))
                && !items.contains(match_id)
                && !items.contains(copy_order_id) && !shows(ui::Tr("XeSS-FG display queue priority"))
                && !items.contains(toggle_id(runtime::kSetXeFGTensorCore)) && !items.contains(toggle_id(runtime::kSetXeFGStreamline))
                && !shows(ui::Tr("FG engine")),
            "external frame generation hides saved Intel controls and the independent engine summary");
      toggle_fg(false);
      toggle_fg(true);
      namespace xefg = renodx::addons::dlss5::temporal_backend::standalone_xefg;
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& stream = runtime::present_streams.at(window);
        stream.temporal_fg_ui = previous;
        stream.temporal_fg_ui.owner = fg_panel::Owner::NEXUS_XEFG;
        stream.temporal_fg_ui.installed_engine = fg_panel::Engine::INTEL_XEFG;
        stream.temporal_xefg_ui.emplace();
        stream.temporal_xefg_ui->settings = {.requested = {.interpolations = 1},
                                            .device_max_interpolations = 1, .initialized_max_interpolations = 1,
                                            .applied_interpolations = 1, .interpolation_state = xefg::SettingState::APPLIED,
                                            .last_sdk_count_valid = true, .last_sdk_interpolations = 1};
      }
      fit_settings_page();
      check(multiplier.Get() == 1.f && runtime::RequestedStandaloneXeFGSettings().interpolations == 1u,
            "the live multiplier starts at 2x in the fixture");
      check(shows(std::string(ui::Tr("Generated frames reported by SDK")) + ": 1"),
            "the matching Intel receipt still displays its SDK diagnostic");
      const auto current_prefix = std::string(ui::Tr("This window")) + ": ";
      for (const uint32_t count : {4u, 5u, 3u, 1u, 2u}) {
        const auto label = std::to_string(count + 1u) + "x";
        choose_setting(fg_window, multiplier, label.c_str(), count == 4u ? "6x" : nullptr);
        check(multiplier.Get() == static_cast<float>(count)
                  && runtime::ReadPresentRestoreRaw(multiplier.key) == std::to_string(count)
                  && runtime::RequestedStandaloneXeFGSettings().interpolations == count,
               "clicking a multiplier with unchanged stock capacity saves and updates the actual frontend request");
        check(!shows(ui::Tr("Restart required")) && !shows(current_prefix + "2x")
                  && !shows(current_prefix + ui::Tr("Unconfirmed")),
              "the live multiplier has no restart warning or separate current multiplier row");
      }
      check(shows(ui::Tr("Pending confirmation")), "the old 2x receipt leaves the selected 3x multiplier pending");
      const auto* base_only = ui::Tr("The selected pacing provider is unavailable. Only base frames are displayed.");
      const auto set_pacing_receipt = [&](uint32_t interpolations, xefg::PacingMode mode, xefg::SettingState state,
                                          bool unavailable) {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& receipt = *runtime::present_streams.at(window).temporal_xefg_ui;
        receipt.settings.requested = {.interpolations = interpolations, .pacing_mode = mode};
        receipt.settings.applied_interpolations = interpolations;
        receipt.settings.interpolation_state = state;
        receipt.settings.pacing_unavailable = unavailable;
        receipt.pacing_owner = renodx::addons::dlss5::temporal_backend::PacingOwner::NEXUS;
      };
      high_multiplier_pacing.Store(2.f);
      set_pacing_receipt(3u, xefg::PacingMode::NVIDIA_DRIVER, xefg::SettingState::APPLIED, true);
      settle();
      check(current_pacing_is(fg_window, ui::Tr("Pending confirmation")), "a stale pacing receipt for another multiplier stays pending");
      set_pacing_receipt(2u, xefg::PacingMode::INTEL_SDK, xefg::SettingState::APPLIED, true);
      settle();
      check(current_pacing_is(fg_window, ui::Tr("Pending confirmation")), "a stale pacing receipt for another choice stays pending");
      set_pacing_receipt(2u, xefg::PacingMode::NVIDIA_DRIVER, xefg::SettingState::APPLIED, true);
      settle();
      check(current_pacing_is(fg_window, base_only), "a matching base-only receipt replaces a previous pacing owner");
      set_pacing_receipt(2u, xefg::PacingMode::NVIDIA_DRIVER, xefg::SettingState::RECREATE_REQUIRED, false);
      settle();
      check(shows(ui::Tr("Frame generation needs to be rebuilt for this window.")) && !shows(base_only),
            "a matching rebuild-required receipt reports the window rebuild separately");
      choose_setting(find("open_fg_diagnostics").window, high_multiplier_pacing, "Nexus pacing");
      check(high_multiplier_pacing.Get() == 3.f && runtime::ReadPresentRestoreRaw(high_multiplier_pacing.key) == "3"
                && current_pacing_is(fg_window, ui::Tr("Pending confirmation")),
            "selecting Nexus at 3x saves the choice while actual pacing awaits a matching submission");
      set_pacing_receipt(2u, xefg::PacingMode::NEXUS_SOFTWARE, xefg::SettingState::APPLIED, false);
      settle();
      check(current_pacing_is(fg_window, ui::Tr("Nexus pacing")), "a matching Nexus submission supplies the short current pacing label");
      {
        using renodx::addons::dlss5::temporal_backend::PacingOwner;
        const auto& tensor = runtime::kSetXeFGTensorCore;
        const auto& streamline = runtime::kSetXeFGStreamline;
        click(items.at(toggle_id(tensor)));
        settle();
        click(items.at(toggle_id(streamline)));
        fit_settings_page();
        const auto restart_prefix = std::string(ui::Tr("Restart required")) + ": ";
        const auto tensor_restart = restart_prefix + ui::Tr("Tensor Core acceleration (experimental)");
        const auto streamline_restart = restart_prefix + ui::Tr("Streamline pacing (experimental)");
        check(runtime::ReadPresentRestoreRaw(tensor.key) == "1" && runtime::ReadPresentRestoreRaw(streamline.key) == "1"
                  && shows(tensor_restart) && shows(streamline_restart) && high_multiplier_pacing.Get() == 3.f
                  && current_pacing_is(fg_window, ui::Tr("Nexus pacing")),
              "requesting both startup options keeps this window's actual pacing until restart");
        const auto report = [&](bool requested, bool accelerated, bool hosted, PacingOwner owner) {
          renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
          auto& receipt = *runtime::present_streams.at(window).temporal_xefg_ui;
          receipt.tensor_requested = requested;
          receipt.tensor_active = accelerated;
          receipt.streamline_requested = requested;
          receipt.streamline_hosted = hosted;
          receipt.pacing_owner = owner;
        };
        report(true, false, false, PacingOwner::NEXUS);
        fit_settings_page();
        check(!shows(tensor_restart) && !shows(streamline_restart) && shows(ui::Tr("Streamline is unavailable in this window."))
                  && shows(ui::Tr("No Tensor Core activity detected in this window."))
                  && current_pacing_is(fg_window, ui::Tr("Nexus pacing")),
              "the panel distinguishes an unavailable host and an unconfirmed Tensor request from actual use");
        report(true, true, true, PacingOwner::UNCONFIRMED);
        settle();
        check(shows(ui::Tr("Tensor Cores used in this window.")) && shows(ui::Tr("Fallback pacing"))
                  && shows(ui::Tr("Streamline connected. The XeLL frame limit is off."))
                  && !shows(cap_guidance) && current_pacing_is(fg_window, ui::Tr("Pending confirmation")),
              "hosting Streamline alone does not confirm presentation");
        report(true, true, true, PacingOwner::STREAMLINE);
        settle();
        check(current_pacing_is(fg_window, ui::Tr("Streamline")), "only the matching delivery confirms Streamline pacing");
        report(false, false, false, PacingOwner::NEXUS);
        tensor.Commit(0.f);
        streamline.Commit(0.f);
      }
      const auto saved_dynamic = runtime::kSetIndependentXeFGDynamic.Get();
      runtime::kSetIndependentXeFGDynamic.Store(1.f);
      high_multiplier_pacing.Store(2.f);
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& receipt = *runtime::present_streams.at(window).temporal_xefg_ui;
        receipt.dynamic = {.intent = 3, .desired = 3, .last_confirmed = 2, .accepted_mask = 1u,
                           .delivery = xefg::DynamicDelivery::BASE_ONLY};
      }
      set_pacing_receipt(2u, xefg::PacingMode::NVIDIA_DRIVER, xefg::SettingState::APPLIED, false);
      fit_settings_page();
      check(current_pacing_is(fg_window, ui::Tr("Pending confirmation")), "Auto with a warming base-only source has no pacing denial");
      set_pacing_receipt(3u, xefg::PacingMode::NVIDIA_DRIVER, xefg::SettingState::APPLIED, true);
      settle();
      check(current_pacing_is(fg_window, ui::Tr("Pending confirmation")), "Auto does not use a pacing refusal for another multiplier");
      set_pacing_receipt(2u, xefg::PacingMode::INTEL_SDK, xefg::SettingState::APPLIED, true);
      settle();
      check(current_pacing_is(fg_window, ui::Tr("Pending confirmation")), "Auto does not use a pacing refusal for another provider");
      set_pacing_receipt(2u, xefg::PacingMode::NVIDIA_DRIVER, xefg::SettingState::APPLIED, true);
      settle();
      check(current_pacing_is(fg_window, base_only) && shows(current_prefix + ui::Tr("Base frames only")),
            "Auto shows the matching strict pacing refusal and the real base-only delivery");
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& receipt = *runtime::present_streams.at(window).temporal_xefg_ui;
        receipt.dynamic.applied = 3;
        receipt.dynamic.accepted_mask = 7u;
        receipt.dynamic.delivery = xefg::DynamicDelivery::CONFIRMED;
        receipt.dynamic.first_owner = renodx::addons::dlss5::temporal_backend::PacingOwner::NVIDIA_DRIVER;
      }
      settle();
      check(current_pacing_is(fg_window, ui::Tr("NVIDIA driver")) && !shows(base_only),
            "Auto restores its confirmed pacing owner on its own interpolated delivery");
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& receipt = *runtime::present_streams.at(window).temporal_xefg_ui;
        receipt.streamline_requested = receipt.streamline_hosted = true;
        receipt.settings.pacing_unavailable = false;
        receipt.dynamic.accepted_mask = 1u;
        receipt.dynamic.streamline_presented = 3;
        receipt.dynamic.evidence = renodx::addons::dlss5::temporal_backend::dynamic_fg::Evidence::STREAMLINE_REPORTED;
        receipt.dynamic.physical_fps = 115.;
        receipt.dynamic.first_owner = renodx::addons::dlss5::temporal_backend::PacingOwner::STREAMLINE;
      }
      fit_settings_page();
      check(current_pacing_is(fg_window, ui::Tr("Streamline")) && shows(current_prefix + "3x")
                && shows(std::string(ui::Tr("Streamline reported FPS")) + ": 115.0"),
            "Auto distinguishes the Streamline group from a base-only physical mask and labels its reported rate");
      set_pacing_receipt(2u, xefg::PacingMode::STREAMLINE, xefg::SettingState::APPLIED, true);
      settle();
      check(current_pacing_is(fg_window, base_only) && shows(ui::Tr("Streamline is unavailable in this window.")),
            "a failed provider supersedes its previous successful group");
      runtime::kSetIndependentXeFGDynamic.Store(saved_dynamic);
      high_multiplier_pacing.Store(3.f);
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& stream = runtime::present_streams.at(window);
        stream.temporal_fg_ui = previous;
        stream.temporal_xefg_ui.reset();
      }
      fit_settings_page();
      interaction = "production OnOverlay, ImGui navigation, FG switch, engine and live multiplier, isolated INI readback; "
                    "synthetic AMD-owned DX12 window, no generation or display evidence";
    } else if (fg_mfg_vfg_snapshot) {
      fit_settings_page();
      const auto* window = find("open_fg_diagnostics").window;
      choose_setting(window, runtime::kSetDlssMfgModel, "NVIDIA VFG");
      fit_settings_page();
      check(wait_for_fg_disk(2u, &fg_panel::Settings::dlss_model)
                && !runtime::TemporalGuideEstimationEnabled() && runtime::RequestedIndependentFgEnabled()
                && shows_temporal_text(ui::Tr("NVIDIA VFG model")) && !shows_temporal_text(ui::Tr("Frame pacing"))
                && !shows_temporal_text(ui::Tr("Maximum FG multiplier")) && !shows_temporal_text(ui::Tr("FG output FPS limit")),
            "DLSS MFG exposes VFG quality without standalone pacing, dynamic multiplier or Nexus cap settings");
      choose_setting(window, runtime::kSetDlssMfgMultiplier, "6x");
      choose_setting(window, runtime::kSetIndependentVfgModel, "High");
      check(wait_for_fg_disk(2u, &fg_panel::Settings::vfg_model)
                && wait_for_fg_disk(6u, &fg_panel::Settings::dlss_multiplier)
                && runtime::kSetIndependentVfgMultiplier.Get() == 2.f,
            "changing VFG quality preserves both independent multiplier settings");
      {
        namespace backend = renodx::addons::dlss5::temporal_backend;
        const auto* key = reinterpret_cast<const void*>(fg_runtime->output.swapchain);
        const auto current = std::string(ui::Tr("NVIDIA VFG")) + " · 4x · Streamline";
        {
          renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
          auto& stream = runtime::present_streams.at(key);
          auto& active = stream.temporal_fg_ui;
          active.dlss = fg_panel::DlssMfgChoice{fg_panel::kDlssMfgVfgModel, 3};
          active.first_color_read_submitted = active.generation_scheduled = active.generated_submitted = true;
          active.consumed_input = renodx::addons::dlss5::fg::input::Source::NEXUS;
          active.vfg_loaded_model = 2;
          active.vfg_applied_multiplier = 4;
          stream.temporal_fg_status_ns = runtime::SteadyNowNs();
        }
        fg_native->rate = backend::dlss_mfg::LiveRateStatus{.delivered = 4, .refused = 6};
        fit_settings_page();
        check(!shows_temporal_text(current), "a multiplier alone cannot confirm Streamline pacing");
        {
          renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
          auto& stream = runtime::present_streams.at(key);
          stream.temporal_vfg_pacing = {.generation = 1, .owner = backend::PacingOwner::STREAMLINE};
          stream.temporal_fg_status_ns = runtime::SteadyNowNs();
        }
        settle();
        check(shows_temporal_text(current)
                  && shows_temporal_text(std::string(ui::Tr("FG multiplier")) + " 6x: " + ui::Tr("Unsupported")),
              "the panel shows the confirmed VFG group while reporting a higher refused request");
        choose_setting(window, runtime::kSetDlssMfgMultiplier, "4x");
        fg_native->rate->refused = 0;
        check(wait_for_fg_disk(4u, &fg_panel::Settings::dlss_multiplier), "DLSS MFG VFG saves the supported multiplier");
        fit_settings_page();
        check(shows_temporal_text(current), "the active Streamline VFG group remains visible after the multiplier change");
      }
      interaction = "DLSS MFG VFG, estimation Off, High quality and 4x saved, synthetic Streamline group";
    } else if (fg_dlss_mfg_snapshot) {
      fit_settings_page();
      check(fg_native && fg_native->live_rate_reads != 0,
            "the private DLSS MFG window queries an actual DXGI interface with no live-rate provider");
      const auto* window = find("open_fg_diagnostics").window;
      choose_setting(window, runtime::kSetDlssMfgMultiplier, "6x");
      check(wait_for_fg_disk(6u, &fg_panel::Settings::dlss_multiplier), "DLSS-G can request 6x");
      choose_setting(window, runtime::kSetDlssMfgModel, "XeSS-FG");
      check(wait_for_fg_disk(1u, &fg_panel::Settings::dlss_model)
                && wait_for_fg_disk(6u, &fg_panel::Settings::dlss_multiplier),
            "switching to XeSS-FG preserves the saved 6x request");
      choose_setting(window, runtime::kSetDlssMfgMultiplier, "5x");
      check(wait_for_fg_disk(5u, &fg_panel::Settings::dlss_multiplier), "MFG XeSS-FG can request 5x");
      choose_setting(window, runtime::kSetDlssMfgMultiplier, "6x");
      check(wait_for_fg_disk(6u, &fg_panel::Settings::dlss_multiplier), "MFG XeSS-FG can request 6x");
      settle();
      interaction = "DLSS MFG: XeSS-FG 6x saved, synthetic DLSS-G 3x window";
    } else if (fg_vfg_snapshot) {
      const auto& shows = shows_temporal_text;
      fit_settings_page();
      const auto* window = find("open_fg_diagnostics").window;
      const auto fixed_fps_width = items.at(ImHashStr("##independent_fg_output_fps", 0, window->ID)).rect.GetWidth();
      choose_setting(window, runtime::kSetIndependentVfgMultiplier, "4x");
      choose_setting(window, runtime::kSetIndependentVfgModel, "High");
      check(wait_for_fg_disk(4u, &fg_panel::Settings::vfg_multiplier)
                && wait_for_fg_disk(2u, &fg_panel::Settings::vfg_model),
            "the production controls save both VFG choices with estimation Off");
      settle();
      const auto setting_line = [](const char* requested, const char* current) {
        return std::string(ui::Tr("Requested")) + ": " + ui::Tr(requested)
            + " | " + ui::Tr("Saved") + ": " + ui::Tr(requested)
            + " | " + ui::Tr("This window") + ": " + ui::Tr(current);
      };
      check(!shows(restart_line) && !runtime::TemporalGuideEstimationEnabled()
                && shows(ui::Tr(fg_panel::OwnerLabel(fg_panel::Owner::NEXUS_VFG)))
                && shows(setting_line("4x", "2x")) && shows(setting_line("High", "Medium"))
                && shows(ui::Tr("Pending confirmation")),
            "a VFG window displays its last loaded values separately from the saved ones");
      choose_setting(window, runtime::kSetIndependentVfgMultiplier, "Dynamic");
      fit_settings_page();
      check(runtime::kSetIndependentVfgDynamic.Get() == 1.f && runtime::kSetIndependentVfgMultiplier.Get() == 4.f
                && shows(ui::Tr("Maximum FG multiplier")) && shows(ui::Tr("Target output FPS")),
            "the shared multiplier row enters Dynamic without overwriting VFG's fixed choice");
      const auto target_fps_width = items.at(ImHashStr("##independent_fg_dynamic_target", 0, window->ID)).rect.GetWidth();
      check(target_fps_width <= 8.f * scenario.font + 1.f && std::abs(target_fps_width - fixed_fps_width) <= 1.f,
            "the VFG target and fixed limit have the same compact input width");
      choose_setting(window, runtime::kSetIndependentVfgMultiplier, "4x");
      fit_settings_page();
      check(runtime::kSetIndependentVfgDynamic.Get() == 0.f && !shows(ui::Tr("Maximum FG multiplier")),
            "selecting the saved fixed choice leaves Dynamic and hides only its controls");
      const auto* stream_key = reinterpret_cast<const void*>(fg_runtime->output.swapchain);
      const auto fsr_pacing_id = ImHashStr("independent_ffx_pacing", 0, window->ID);
      fg_panel::Runtime loaded_window;
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& actual = runtime::present_streams.at(stream_key).temporal_fg_ui;
        loaded_window = actual;
      }
      const auto select_engine = [&](fg_panel::Engine engine) {
        choose_setting(window, runtime::kSetIndependentDxgiBackend, fg_panel::EngineLabel(engine));
        check(wait_for_fg_disk(static_cast<uint32_t>(engine)), "the engine switch is saved without restarting the fixture");
        fit_settings_page();
        check(std::ranges::count_if(rendered_text, [&](const auto& item) {
                return item.window == window && item.text == ui::Tr("FG multiplier");
              }) == 1,
              "each selected backend renders exactly one shared multiplier row");
        check(items.contains(ImHashStr("##driver_vsync", 0, settings->ID))
                  && items.contains(ImHashStr("##driver_fps", 0, settings->ID))
                && items.contains(ImHashStr("##driver_gsync", 0, settings->ID)),
              "switching engines retains all three per-game driver controls");
      };
      select_engine(fg_panel::Engine::INTEL_XEFG);
      check(shows(restart_line) && shows(ui::Tr(fg_panel::OwnerLabel(fg_panel::Owner::NEXUS_VFG)))
                && shows(ui::Tr("XeSS-FG display queue priority")) && !shows(ui::Tr("NVIDIA VFG model"))
                && !items.contains(fsr_pacing_id),
            "VFG to Intel switches the editor immediately and preserves the actual VFG owner");
      check(!runtime::RequestedIndependentFgEnabled() && runtime::IndependentFgEnabledForEngine(runtime::kNvidiaVfgEngine)
                && shows(ui::Tr(fg_panel::ProgressLabel(fg_panel::Progress::PREPARING))),
            "a dormant Intel request cannot stop the installed color-only window");
      click(items.at(ImHashStr("##value", 0, ImHashStr(runtime::kSetIndependentFg.key, 0, window->ID))));
      check(wait_for_fg_disk(fg_panel::kNativeFgRequest, &fg_panel::Settings::enabled)
                && !runtime::TemporalGuideEstimationEnabled() && runtime::RequestedIndependentFgEnabled(),
            "opting into native motion and depth survives the pending engine switch");
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& actual = runtime::present_streams.at(stream_key).temporal_fg_ui;
        actual = {.current_output = true, .owner = fg_panel::Owner::NEXUS_XEFG,
                  .availability = fg_panel::Availability::ATTACHED, .installed_engine = fg_panel::Engine::INTEL_XEFG,
                  .enabled = true};
      }
      select_engine(fg_panel::Engine::AMD_FSR);
      const auto fsr_2x = ImHashStr(ui::Tr("2x"), 0, ImHashStr("##fixed_fsr_multiplier", 0, window->ID));
      check(shows(restart_line) && shows(ui::Tr(fg_panel::OwnerLabel(fg_panel::Owner::NEXUS_XEFG))),
            "selecting AMD keeps the actual Intel owner and the restart warning");
      check(items.contains(fsr_pacing_id) && !shows(ui::Tr("XeSS-FG display queue priority"))
                && !shows(ui::Tr("NVIDIA VFG model")),
            "selecting AMD displays its pacing controls and removes the Intel and VFG settings");
      check(items.contains(fsr_2x) && items.at(fsr_2x).disabled
                && !items.contains(ImHashStr(ui::Tr("3x"), 0, ImHashStr("##fixed_fsr_multiplier", 0, window->ID))),
            "the AMD multiplier has a single read-only 2x choice");
      select_engine(fg_panel::Engine::INTEL_XEFG);
      check(!shows(restart_line) && shows(ui::Tr("XeSS-FG display queue priority")) && !items.contains(fsr_pacing_id),
            "AMD to Intel restores its controls and clears the restart warning on the Intel window");
      select_engine(fg_panel::Engine::NVIDIA_VFG);
      check(shows(restart_line) && shows(ui::Tr(fg_panel::OwnerLabel(fg_panel::Owner::NEXUS_XEFG)))
                && shows(ui::Tr(fg_panel::ProgressLabel(fg_panel::Progress::PREPARING)))
                && shows(ui::Tr("NVIDIA VFG model")) && !shows(ui::Tr("XeSS-FG display queue priority"))
                && runtime::kSetIndependentVfgMultiplier.Get() == 4.f && runtime::kSetIndependentVfgModel.Get() == 2.f,
            "Intel to VFG restores its saved multiplier and model while Intel still owns the output");
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& actual = runtime::present_streams.at(stream_key).temporal_fg_ui;
        actual = loaded_window;
        actual.vfg_loaded_model.reset();
        actual.vfg_applied_multiplier.reset();
        actual.vfg_failure = fg_panel::VfgFailure::MISSING_RUNTIME;
      }
      settle();
      check(shows(ui::Tr(fg_panel::ProgressLabel(fg_panel::Progress::UNAVAILABLE)))
                && shows(ui::Tr(fg_panel::VfgFailureLabel(fg_panel::VfgFailure::MISSING_RUNTIME)))
                && shows(setting_line("High", "Unconfirmed")),
            "missing Maxine runtime reports a specific recovery without a loaded model claim");
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        runtime::present_streams.at(stream_key).temporal_fg_ui = loaded_window;
      }
      choose_setting(window, runtime::kSetIndependentVfgMultiplier, "Dynamic");
      using GoalSource = renodx::addons::dlss5::temporal_backend::dynamic_fg::GoalSource;
      runtime::kSetIndependentFgDynamicTarget.Commit(120.f);
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& actual = runtime::present_streams.at(stream_key).temporal_fg_ui;
        using namespace renodx::addons::dlss5::temporal_backend;
        actual.vfg_applied_multiplier.reset();
        actual.vfg_dynamic = VfgDynamicStatusDxgi{
            .desired = 2, .maximum = 4, .target_fps = 120, .driver_limit = 100, .goal = 100., .target = 120.,
            .target_source = static_cast<uint32_t>(GoalSource::CUSTOM), .last_confirmed = 3, .group_accepted_mask = 1,
            .delivery = VfgDynamicDeliveryState::BASE_ONLY, .preparation = WindowResult::READY};
        actual.generated_submitted = actual.generation_scheduled = actual.first_color_read_submitted = false;
      }
      fit_settings_page();
      const auto vfg_target_limit = ImHashStr("##value", 0,
          ImHashStr(runtime::kSetIndependentVfgTargetLimit.key, 0, window->ID));
      check(!items.contains(ImHashStr("##independent_fg_output_fps", 0, window->ID)) && items.contains(vfg_target_limit)
                && runtime::kSetIndependentVfgTargetLimit.Get() == 0.f,
            "VFG Auto replaces the second FPS box with its own default-off Nexus link");
      check(shows(ui::Tr("For NVIDIA VFG, turn off in-game VSync. To limit FPS in Nexus, use the target cap switch below "
                         "instead of your graphics driver or RTSS."))
                && shows(ui::Tr("Use target as Nexus cap")) && !shows(ui::Tr("FG output FPS limit")),
            "dynamic Nexus pacing points to the visible target cap switch, not the old FPS input");
      const auto external_limit = std::string(ui::Tr("External output limit")) + ": 100 FPS";
      check(shows(ui::Tr("Base frames only")) && shows(ui::Tr("No interpolated frame was submitted."))
                && shows(std::string(ui::Tr("Effective target FPS")) + ": 100.0 FPS")
                && shows(std::string(ui::Tr("Requested")) + ": " + ui::Tr("2x"))
                && shows(std::string(ui::Tr("Last confirmed multiplier")) + ": " + ui::Tr("3x"))
                && shows(external_limit) && runtime::kSetIndependentFgDynamicTarget.Get() == 120.f
                && !shows(ui::Tr(fg_panel::ProgressLabel(fg_panel::Progress::PREPARING))),
            "a confirmed external limit caps the effective target without changing the entered target or pretending to warm up");
      {
        using namespace renodx::addons::dlss5::temporal_backend;
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& real = *runtime::present_streams.at(stream_key).temporal_fg_ui.vfg_dynamic;
        real.delivery = VfgDynamicDeliveryState::UNAVAILABLE;
        real.preparation = WindowResult::FAILED;
        real.allocation_refused = true;
      }
      fit_settings_page();
      check(shows(ui::Tr("Could not allocate frames for this multiplier."))
                && shows(ui::Tr(fg_panel::ProgressLabel(fg_panel::Progress::UNAVAILABLE))),
            "a real multiplier allocation refusal has its own explanation even with the engine attached");
      runtime::kSetIndependentFgDynamicTarget.Commit(0.f);
      fit_settings_page();
      check(shows(ui::Tr("Auto")) && !shows(std::string(ui::Tr("Auto")) + ": 120.0 FPS"),
            "a previous custom target does not appear as an Auto result");
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        using namespace renodx::addons::dlss5::temporal_backend;
        auto& actual = runtime::present_streams.at(stream_key).temporal_fg_ui;
        auto& dynamic = *actual.vfg_dynamic;
        dynamic.generation = 7;
        actual.vfg_applied_multiplier = 2;
        actual.generated_submitted = true;
        dynamic.applied = dynamic.last_confirmed = 2;
        dynamic.group_accepted_mask = 3;
        dynamic.delivery = VfgDynamicDeliveryState::CONFIRMED;
        dynamic.allocation_refused = false;
        dynamic.preparation = WindowResult::READY;
        dynamic.target_fps = 0;
        dynamic.target = 100.;
        dynamic.target_source = static_cast<uint32_t>(GoalSource::EXTERNAL_LIMIT);
      }
      fit_settings_page();
      check(current_pacing_is(window, ui::Tr("Unconfirmed")),
            "a dynamic 2x pair does not confirm the VFG pacing provider on its own");
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        using renodx::addons::dlss5::temporal_backend::PacingOwner;
        auto& stream = runtime::present_streams.at(stream_key);
        stream.temporal_vfg_pacing = {.generation = stream.temporal_fg_ui.vfg_dynamic->generation, .owner = PacingOwner::NEXUS};
      }
      fit_settings_page();
      check(current_pacing_is(window, ui::Tr("Nexus pacing")),
            "dynamic VFG shows 2x Nexus pacing after same-generation owner feedback");
      click(items.at(vfg_target_limit));
      fit_settings_page();
      check(runtime::kSetIndependentVfgTargetLimit.Get() == 1.f
                && shows(ui::Tr("External driver limit active. No linked Nexus limit was added.")),
            "linked Auto with a confirmed external limiter explains that no second cap is added");
      check(shows(std::string(ui::Tr("Auto")) + ": 100.0 FPS · " + ui::Tr("External output limit")) && shows(external_limit),
            "Auto names the confirmed external limit when it selects the target");
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& dynamic = *runtime::present_streams.at(stream_key).temporal_fg_ui.vfg_dynamic;
        dynamic.driver_limit = 0;
        dynamic.driver_limit_configured = true;
      }
      fit_settings_page();
      check(shows(ui::Tr("A driver FPS limit is configured. Nexus has not added a linked limit."))
                && !shows(ui::Tr("External driver limit active. No linked Nexus limit was added.")),
            "a driver profile setting blocks linkage without showing a physically confirmed limiter");
      interaction = "production VFG controls, confirmed 2x and distinct B-only state, engine switching and isolated INI; synthetic DX12 receipts";
    } else if (fg_motion_snapshot) {
      using Size = renodx::addons::dlss5::temporal_backend::NvofAnalysisSize;
      const auto& estimator = runtime::kSetMotionEstimator;
      const auto expect_estimator = [&](uint32_t stored, const char* active_key) {
        check(estimator.Get() == static_cast<float>(stored)
                  && runtime::ReadPresentRestoreRaw(estimator.key) == std::to_string(stored) && shows_temporal_text(ui::Tr(active_key)),
              "the clicked motion estimator saves its existing numeric value and exposes its own controls");
      };
      check(std::string_view(ui::Tr("NVIDIA Optical Flow")) == (scenario.language == 14 ? "NVIDIA光流" : "NVIDIA Optical Flow")
                && std::string_view(ui::Tr("AMD FidelityFX")) == (scenario.language == 14 ? "AMD光流" : "AMD FidelityFX"),
            "the production motion choices keep their English names and use the exact Simplified Chinese names");
      fit_settings_page();
      choose_setting(settings, estimator, "NVIDIA Optical Flow", "AMD FidelityFX");
      expect_estimator(1, "NVOF preset");
      choose_setting(settings, estimator, "AMD FidelityFX");
      expect_estimator(0, "AMD analysis detail");
      choose_setting(settings, estimator, "NVIDIA Optical Flow");
      expect_estimator(1, "NVOF preset");
      const auto check_motion_label = [&](const char* english, const char* chinese) -> const TextItem& {
        const char* expected = (scenario.language == 14 ? chinese : english);
        const auto row = std::ranges::find_if(rendered_text, [&](const auto& text) {
          return text.window == settings && text.text == expected;
        });
        check(row != rendered_text.end() && settings->InnerClipRect.Contains(row->rect), expected);
        return *row;
      };
      const auto choose_nvof_size = [&](const char* label) {
        choose_setting(settings, runtime::kSetNvofAnalysisSize, label);
        settle();
        fit_settings_page();
      };
      check(std::ranges::none_of(items, [](const auto& item) { return item.second.label == "##nvof_input_width"; }),
            "the compatible mode does not show an inactive fixed width");
      choose_nvof_size("Custom source scale");
      check_motion_label("NVOF source scale", "NVIDIA光流源画面比例");
      const auto* window = find("##nvof_output_grid").window;
      const auto scope = ImHashStr(runtime::kSetNvofSourcePercent.key, 0, window->ID);
      const auto slider_id = ImHashStr("##value", 0, scope);
      check(runtime::kSetNvofAnalysisSize.Get() == static_cast<float>(Size::SOURCE_SCALE)
                && items.contains(slider_id),
            "the actual source-scale choice creates its slider instead of fixed width");
      for (int attempt = 0; attempt < 4; ++attempt) {
        const auto& slider = items.at(slider_id);
        const float y = slider.rect.GetCenter().y;
        if (y >= window->InnerClipRect.Min.y + 1.f && y < window->InnerClipRect.Max.y - 1.f) break;
        ImGui::SetScrollY(slider.window, slider.window->Scroll.y + y - window->InnerClipRect.GetCenter().y);
        frame();
        frame();
      }
      const auto track = items.at(slider_id).rect;
      const float previous_scale = runtime::kSetNvofSourcePercent.Get();
      const auto previous_raw_scale = runtime::ReadPresentRestoreRaw(runtime::kSetNvofSourcePercent.key);
      io.AddMousePosEvent(track.GetCenter().x, track.GetCenter().y);
      frame();
      io.AddMouseButtonEvent(0, true);
      frame();
      io.AddMousePosEvent(track.Max.x - 7.f, track.GetCenter().y);
      frame();
      check(runtime::deferred_slider_edit.setting == &runtime::kSetNvofSourcePercent
                && runtime::deferred_slider_edit.preview > previous_scale
                && runtime::kSetNvofSourcePercent.Get() == previous_scale
                && runtime::ReadPresentRestoreRaw(runtime::kSetNvofSourcePercent.key) == previous_raw_scale,
            "the real drag changes the preview without changing live or persistent configuration");
      io.AddMouseButtonEvent(0, false);
      settle();
      check(runtime::kSetNvofSourcePercent.Get() > previous_scale
                && runtime::ReadPresentRestoreRaw(runtime::kSetNvofSourcePercent.key) != previous_raw_scale,
            "the actual drag release commits the new source scale");
      choose_nvof_size("Fixed width");
      check(runtime::kSetNvofAnalysisSize.Get() == static_cast<float>(Size::FIXED_WIDTH),
            "the actual fixed-size choice enables its integer setting");
      click(find("##nvof_input_width"));
      io.AddKeyEvent(ImGuiMod_Ctrl, true);
      io.AddKeyEvent(ImGuiKey_A, true);
      frame();
      io.AddKeyEvent(ImGuiKey_A, false);
      io.AddKeyEvent(ImGuiMod_Ctrl, false);
      io.AddInputCharactersUTF8("1120");
      frame();
      check(runtime::kSetNvofInputWidth.Get() == 960.f, "typing in the actual NVOF control waits for Enter");
      io.AddKeyEvent(ImGuiKey_Enter, true);
      frame();
      io.AddKeyEvent(ImGuiKey_Enter, false);
      settle();
      uint32_t width = 0;
      check(reshade::get_config_value(nullptr, runtime::kConfigSection, runtime::kSetNvofInputWidth.key, width)
                && width == 1120u && runtime::kSetNvofInputWidth.Get() == 1120.f,
            "the actual NVOF width control accepts an integer with Enter and persists it");
      check_motion_label("NVOF input width", "NVIDIA光流分析宽度");
      if (scenario.language == 14) {
        choose_nvof_size("Custom source scale");
        check_motion_label("NVOF source scale", "NVIDIA光流源画面比例");
      }
      const auto& estimator_label = check_motion_label("Motion estimator", "运动估算器");
      check(std::ranges::none_of(rendered_text, [](const auto& row) {
        return row.text == "Depth estimator" || row.text == "深度估算器"
            || row.text == "DA2 input resolution" || row.text == "DA2 推理分辨率";
      }), "the quality page omits the retired depth estimator controls");
      check_motion_label("NVOF preset", "NVIDIA光流档位");
      check_motion_label("NVOF analysis size", "NVIDIA光流分析尺寸");
      check_motion_label("NVOF output grid", "NVIDIA光流输出网格");
      check_motion_label("NVOF active grid", "NVIDIA光流当前输出网格");
      const auto& hints_label = check_motion_label("NVOF temporal hints", "NVIDIA光流时序提示");
      const auto hints_scope = ImHashStr(runtime::kSetNvofTemporalHints.key, 0, settings->ID);
      const auto& hints = items.at(ImHashStr("##value", 0, hints_scope));
      motion_bounds = ImRect(ImVec2(settings->InnerClipRect.Min.x, estimator_label.rect.Min.y),
                            ImVec2(settings->InnerClipRect.Max.x, (std::max)(hints_label.rect.Max.y, hints.rect.Max.y)));
      interaction = "production Quality motion controls, actual estimator and size selection, isolated INI readback; "
                    "synthetic NVOF active grid";
    } else if (amd_flow_snapshot) {
      namespace temporal = renodx::addons::dlss5::temporal_backend;
      using Refinement = temporal::AmdFlowRefinement;
      using Fallback = temporal::AmdFlowFallback;
      using WriteStatus = temporal::AmdFlowWriteStatus;
      using Completion = temporal::AmdFlowCompletionState;
      fit_settings_page();
      choose_setting(settings, runtime::kSetAmdFlowRefinement, "High quality");
      io.AddMousePosEvent(-100.f, -100.f);

      constexpr uint64_t limited_product = 1, pending_product = 2;
      auto module = std::make_shared<temporal::client::Module>();
      module->query_amd_flow_completion = +[](uint64_t product_id, temporal::AmdFlowCompletionDx12*) noexcept {
        return (product_id == pending_product ? Completion::PENDING : Completion::UNAVAILABLE);
      };
      module->query_amd_flow_local_completion = +[](uint64_t product_id, temporal::AmdFlowLocalCompletionV1Dx12* result) noexcept {
        if (product_id == pending_product) return Completion::PENDING;
        if (product_id != limited_product) return Completion::UNAVAILABLE;
        *result = {.completion = {.actual = Refinement::HIGH, .write_status = WriteStatus::WRITTEN},
                   .work = {.requested_taps = 190, .requested_revisits = 29,
                            .local_flags = temporal::AmdFlowLocalWorkDx12::TAPS_LIMIT
                                | temporal::AmdFlowLocalWorkDx12::REVISITS_LIMIT,
                            .admitted_taps = 128, .admitted_revisits = 19, .executed_revisits = 11,
                            .motion_writes = 1, .available = true}};
        return Completion::COMPLETE;
      };
      {
        std::unique_lock lock(temporal::client::modules.mutex);
        saved_amd_flow_module = std::exchange(temporal::client::modules.current, std::move(module));
      }
      const auto stream_key = reinterpret_cast<const void*>(fg_runtime->output.swapchain);
      const auto* size_reason = ui::Tr("Requested analysis grid unavailable");
      const auto text_matches = [&](const auto& text, std::string_view value) {
        return text.window == settings && text.text == value;
      };
      const auto shows_visible_row = [&](std::string_view value) {
        return std::ranges::any_of(rendered_text, [&](const auto& text) {
          return text_matches(text, value) && settings->InnerClipRect.Contains(text.rect);
        });
      };
      const auto check_feedback = [&](temporal::AmdFlowReceiptDx12 receipt, const char* english, const char* chinese) {
        {
          renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
          auto& analysis = runtime::present_streams.at(stream_key).temporal_delivery.amd_analysis;
          receipt.requested = Refinement::HIGH;
          receipt.source_generation = receipt.source_sequence = 1;
          receipt.grid = analysis.grid;
          analysis.refinement = receipt;
        }
        fit_settings_page();
        const char* expected = (scenario.language == 14 ? chinese : english);
        for (const char* key : {"High quality active", "Standard refinement active", "Preparing high quality",
                                "Pending confirmation"}) {
          const auto count = std::ranges::count_if(rendered_text, [&](const auto& text) {
            return text_matches(text, ui::Tr(key));
          });
          check(count == (std::string_view(key) == english ? 1 : 0), "show only the AMD receipt's actual status");
        }
        const auto status = std::ranges::find_if(rendered_text, [&](const auto& text) { return text_matches(text, expected); });
        check(status != rendered_text.end() && settings->InnerClipRect.Contains(status->rect), expected);
        const auto grid = std::ranges::find_if(rendered_text, [&](const auto& text) {
          return text_matches(text, ui::Tr("AMD analysis grid"));
        });
        check(grid != rendered_text.end() && settings->InnerClipRect.Contains(grid->rect),
              "the AMD analysis grid remains visible");
        check(std::ranges::none_of(rendered_text, [&](const auto& text) {
          return text_matches(text, "%u × %u (+%u, +%u)") || text_matches(text, size_reason);
        }), "the Quality page keeps crop dimensions and the grid fallback reason out of its status rows");
        for (const char* key : {"Active source area", "Local search limited", "Local contour refinement limited",
                                "Local sampling limited", "Local revisits limited", "Local refinement details unconfirmed"}) {
          check(std::ranges::none_of(rendered_text, [&](const auto& text) { return text_matches(text, ui::Tr(key)); }),
                "the Quality page hides AMD crop details and local limits");
        }
        check(runtime::kSetAmdFlowRefinement.Get() == static_cast<float>(Refinement::HIGH)
                  && runtime::ReadPresentRestoreRaw(runtime::kSetAmdFlowRefinement.key) == "1",
              "AMD receipt changes preserve the selected and saved High quality setting");
        motion_bounds = ImRect(ImVec2(settings->InnerClipRect.Min.x, grid->rect.Min.y),
                              ImVec2(settings->InnerClipRect.Max.x, status->rect.Max.y));
        return status->rect.GetCenter();
      };
      check_feedback({.actual = Refinement::STANDARD, .fallback = Fallback::WORK_BUDGET, .write_status = WriteStatus::WRITTEN},
                     "Standard refinement active", "常规细化已生效");
      check_feedback({.actual = Refinement::STANDARD, .fallback = Fallback::SHADERS_PREPARING,
                      .write_status = WriteStatus::WRITTEN}, "Preparing high quality", "正在准备高质量");
      check_feedback({.actual = Refinement::PENDING, .product_id = pending_product}, "Pending confirmation", "待确认");
      const ImVec2 size_status = check_feedback({.actual = Refinement::HIGH, .fallback = Fallback::ANALYSIS_UNAVAILABLE,
                                               .write_status = WriteStatus::WRITTEN, .product_id = limited_product},
                                              "High quality active", "高质量已生效");
      check(std::ranges::find(tooltip_text, size_reason) == tooltip_text.end(), "the grid fallback tooltip requires hover");
      io.AddMousePosEvent(size_status.x, size_status.y);
      for (int tick = 0; tick < 40; ++tick) frame();
      check(std::ranges::find(tooltip_text, size_reason) != tooltip_text.end(), "hover explains the active AMD grid fallback");
      io.AddMousePosEvent(-100.f, -100.f);

      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& stream = runtime::present_streams.at(stream_key);
        stream.temporal_fg_motion = {.source = temporal::MotionSourceDx12::AMD_ESTIMATED,
                                     .observed_ns = runtime::SteadyNowNs(),
                                     .configuration = runtime::configuration_generation.load(),
                                     .amd_analysis = stream.temporal_delivery.amd_analysis};
      }
      frame();
      const std::string consumer_row = std::string(ui::Tr("Independent frame generation")) + ": "
          + ui::Tr("AMD FidelityFX") + " (" + ui::Tr("High quality active") + ")";
      check(shows_visible_row(consumer_row), "the independent FG owner shows its consumed high-quality AMD motion");
      check(std::ranges::none_of(rendered_text, [&](const auto& text) {
        return text_matches(text, ui::Tr("AMD optical flow output")) || text_matches(text, ui::Tr("High quality active"));
      }), "the FG consumer row replaces the standalone AMD output status");
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        runtime::present_streams.at(stream_key).temporal_fg_motion = {};
      }

      runtime::ui_menu_page = static_cast<int>(fg_panel::Page::DIAGNOSTICS);
      fit_settings_page();
      check(shows_visible_row(size_reason), "Diagnostics lists the AMD analysis grid fallback reason");
      check(shows_visible_row(std::string(ui::Tr("Guide samples reserved / requested")) + ": 128 / 190"),
            "Diagnostics shows reserved and requested guide sample counts");
      check(shows_visible_row(std::string(ui::Tr("Guide revisits executed / requested")) + ": 11 / 29"),
            "Diagnostics shows executed and requested guide revisit counts");
      runtime::ui_menu_page = scenario.page;
      check_feedback({.actual = Refinement::HIGH, .write_status = WriteStatus::WRITTEN, .product_id = limited_product},
                     "High quality active", "高质量已生效");
      interaction = "production Quality page with High quality selected and synthetic AMD motion receipts; "
                    "capture shows the confirmed High quality result of a locally limited receipt";
    } else if (fg_monitor_snapshot) {
      const auto* monitor = ImGui::FindWindowByName("###nr_runtime_monitor");
      const auto& inputs = runtime::monitor_snapshot.monitor;
      const auto& summary = inputs.summary;
      const auto base = fixture_rate::Read(fg_runtime->output, runtime::SteadyNowNs());
      check(monitor != nullptr && monitor->Active && !runtime::ui_monitor_was_interactive,
            "the actual F11 monitor draws passively while Home is closed");
      check(base.available && base.source == fixture_rate::Source::PRESENT && std::lround(base.fps) == 45,
            "the F11 fixture has measured application cadence while the independent owner warms up");
      check(inputs.output_rates.accepted_output_owner && !inputs.output_rates.accepted_output_fps.has_value()
                && inputs.output_rates.displayed == 0. && inputs.output_rates.sdk_estimate == 0.,
            "the independent owner has no accepted, displayed or SDK rate sample");
      check(std::string_view(summary.fps_label) == "Submitted FPS" && summary.fps.empty()
                && std::string_view(summary.fps_tip) == "Physically accepted FPS"
                && summary.fg == ui::Tr("Pending confirmation")
                && summary.fg_tip.find(ui::Tr("Waiting for first valid frame")) != std::string::npos,
            "the actual F11 monitor leaves the independent accepted rate pending during warm-up");
      for (const auto& expected : {ui::Tr("Submitted FPS"), "—", ui::Tr("Pending confirmation"), ui::Tr("Nexus pacing")}) {
        check(std::ranges::any_of(rendered_text, [&](const auto& text) {
          return text.window == monitor && text.text == expected;
        }), "F11 renders the submitted FPS label, unmeasured rate and warming status");
      }
      const auto pacing = std::ranges::find_if(rendered_text, [&](const auto& text) {
        return text.window == monitor && text.text == ui::Tr("Nexus pacing");
      });
      check(pacing != rendered_text.end() && std::ranges::any_of(rendered_text, [&](const auto& text) {
        return text.window == monitor && text.text == summary.fg && text.rect.Min.y < pacing->rect.Min.y;
      }), "F11 renders the pacing owner below the FG status");
      check(std::ranges::none_of(rendered_text, [&](const auto& text) {
        return text.window == monitor && (text.text == "45" || text.text == "90" || text.text == ui::Tr("Displayed output FPS")
            || text.text == ui::Tr("Game FPS") || text.text == ui::Tr("Motion vectors"));
      }), "F11 keeps application cadence, unmeasured output and menu-only details out of the accepted rate readout");
      interaction = "production passive OnHudOverlay with synthetic 45 FPS application cadence and an Intel "
                    "window with a submitted pacing owner and no accepted or displayed rate sample";
    }
    if (updates_snapshot) {
      interaction = "production update panel; synthetic update state without network or file actions";
      for (const char* id : {"update_check", "update_choose_directory", "update_open_directory"}) {
        check(find(id).disabled == update_evidence.busy, "update action interlock disagrees with snapshot task state");
      }
      check(!find(ui::Tr(ui::text::kUpdateAutoCheck)).disabled,
            "automatic checks remain independently configurable during a task");
      const auto shows = [&](std::string_view text) {
        return std::ranges::any_of(rendered_text, [&](const auto& item) { return item.text.find(text) != std::string::npos; });
      };
      const char* status = ui::text::kUpdateAvailable;
      if (scenario.action == "updates-checking") {
        status = ui::text::kUpdateChecking;
      } else if (scenario.action == "updates-error") {
        status = ui::text::kUpdateCheckFailed;
        check(shows(ui::Tr(ui::text::kUpdateErrorNetwork)), "check failure draws the error category");
      } else if (scenario.action == "updates-complete") {
        status = ui::text::kUpdateComplete;
        check(shows("C:\\Downloads\\NR Nexus") && shows("C:\\Next Download") && shows("C:\\Example Game\\Addons")
                  && shows(update_evidence.release->asset->name) && shows(ui::Tr(ui::text::kUpdateInstallSteps)),
              "completion shows the finished ZIP, its directory, the next destination, the installed directory and replacement steps");
      }
      if (update_evidence.release != nullptr) {
        check(find("update_download").disabled == update_evidence.busy
                  && find("update_release_page").disabled == update_evidence.busy
                  && shows("2026-11-26T10:42:50Z"),
              "release information and explicit actions agree with the snapshot");
      }
      if (scenario.action == "updates-downloading") {
        std::string label = ui::Tr(ui::text::kUpdateDownloading);
        label.replace(label.find("%s"), 2, update_evidence.release->version);
        check(shows(label), "download progress names the official version");
      }
      check(shows(ui::Tr(status)), "update snapshot displays its intended status");
    }
    if (edit_reuse_snapshot) {
      interaction = "real x2 request switch; no NR or FG execution";
    }
    if (resolution_confirmation) {
      const auto unchanged = profile::Snapshot();
      const auto epoch = runtime::profile_commit_epoch.load();
      click(find(scenario.page == 0 ? "nr_resolution_quality" : "2"));
      settle();
      check(runtime::resolution_edit::pending && runtime::resolution_edit::confirmation_required,
            "real resolution / pass-count click opens one inheritance confirmation");
      check(profile::Snapshot() == unchanged && runtime::profile_commit_epoch.load() == epoch,
            "opening resolution confirmation leaves the complete configuration unchanged");
      check(!find("confirm_resolution_change").disabled && !find("cancel_resolution_change").disabled,
            "resolution confirmation exposes enabled explicit repair and cancel actions");
      interaction = "real blocked-candidate click and cancellable complete-configuration preview; synthetic FG On, no GPU execution";
    }
    if (round_seven) {
      const auto configuration = profile::Snapshot();
      const auto epoch = runtime::profile_commit_epoch.load();
      settle();
      check(profile::Snapshot() == configuration && runtime::profile_commit_epoch.load() == epoch,
            "r7 production snapshots do not commit configuration while drawing");
      if (motion_snapshot) {
        const auto motion_control = [&](const char* label) {
          const std::string translated = ui::Tr(label);
          for (const auto& text : rendered_text) {
            const bool matches = text.text == translated
                || (text.text.ends_with("...")
                    && std::string_view(translated).starts_with(std::string_view(text.text).substr(0, text.text.size() - 3)));
            if (!matches) continue;
            for (const auto& [id, item] : items) {
              if (item.label == "##value" && item.window == text.window
                  && std::abs(item.rect.GetCenter().y - text.rect.GetCenter().y) < 5.f) return item;
            }
          }
          throw std::runtime_error(std::string("motion control missing: ") + label);
        };
        const auto check_motion_parameters = [&](bool visible) {
          for (const char* label : {"Motion fade start", "Motion fade end"}) {
            const std::string translated = ui::Tr(label);
            check(std::ranges::any_of(rendered_text, [&](const auto& text) { return text.text == translated; }) == visible,
                  "motion parameters are visible only while motion attenuation is enabled");
          }
        };
        check_motion_parameters(true);
        click(motion_control("Motion attenuation"));
        check(!runtime::control_mask_motion_enabled.load(), "motion attenuation switch disables the global setting");
        check_motion_parameters(false);
        click(motion_control("Motion attenuation"));
        check(runtime::control_mask_motion_enabled.load(), "motion attenuation switch enables the global setting");
        check_motion_parameters(true);
        click(motion_control("Motion fade end"));
        check(runtime::control_mask_motion_end.load() != 16.f, "motion fade end slider updates its setting");
        auto start_slider = motion_control("Motion fade start");
        start_slider.rect.Max.x = start_slider.rect.GetCenter().x;
        click(start_slider);
        check(runtime::control_mask_motion_start.load() != 2.f, "motion fade start slider updates its setting");
        const float edited_start = runtime::control_mask_motion_start.load();
        const float edited_end = runtime::control_mask_motion_end.load();
        click(motion_control("Motion attenuation"));
        check(!runtime::control_mask_motion_enabled.load(), "motion attenuation switch disables the global setting");
        check_motion_parameters(false);
        click(motion_control("Motion attenuation"));
        check(runtime::control_mask_motion_enabled.load(), "motion attenuation can be enabled again for capture");
        check_motion_parameters(true);
        check(runtime::control_mask_motion_start.load() == edited_start
                  && runtime::control_mask_motion_end.load() == edited_end,
              "hiding motion parameters preserves their edited values");
        interaction = "real motion switch and slider edits; motion enabled for capture";
      }
      if (scenario.action == "r7-common") interaction = "production default folds; always-open common quality controls";
      if (scenario.page == 0) {
        for (const char* group : {"Core quality", "Processing & compatibility", "Appearance & result"}) {
          check(std::ranges::any_of(rendered_text, [&](const auto& text) { return text.text == ui::Tr(group); }),
                "r7 quality keeps all three lightweight groups visible");
        }
      } else {
        unsigned nodes = 0;
        for (const auto& [id, item] : items) {
          if (item.label.ends_with("###chain_pass")) ++nodes;
        }
        check(nodes == scenario.passes && runtime::ui_selected_pass == scenario.selected_pass,
              "r7 chain shows the registered count and selected production editor");
        if (scenario.action == "r7-results") {
          check(!runtime::pass_look_result[scenario.selected_pass - 1].follow.load()
                    && find(ui::Tr(ui::text::kResultTemporal)).id != 0,
                "r7 result snapshot exposes independent result and temporal controls");
        }
      }
    }
    const ui::StatusCard* diagnostic = nullptr;
    const ui::StatusCard card{
        .tone = (scenario.action == "diagnostics-error" ? ui::CardTone::kBad
                 : scenario.action == "diagnostics-warning" ? ui::CardTone::kWarn : ui::CardTone::kGood),
        .title = "Synthetic diagnostic fixture",
        .body = "Deterministic test state; not a game measurement or runtime failure.",
        .fix = {"Synthetic repair instruction"}, .fix_count = 1};
    ui::StatusCard phase_a_card;
    if (scenario.action.starts_with("a-stage-")) {
      const bool returning = scenario.action.starts_with("a-stage-return-");
      if (returning) {
        runtime::hook_point = runtime::kHookPresent;
        runtime::pass_stage[0] = 3u;
        frame();
      }
      const auto original = profile::Snapshot();
      const char* target = (scenario.action == "a-stage-reentry" ? "2"
          : scenario.action == "a-stage-return-render" ? "Render"
          : scenario.action == "a-stage-direct" || scenario.action == "a-stage-return-upscaled" ? "Upscaled" : "Present");
      const bool segmented = std::ranges::any_of(items, [&](const auto& entry) { return entry.second.label == ui::Tr(target); });
      if (!segmented) click(find("##stage_value"));
      check(!find(ui::Tr(target)).disabled, "stage preview must be reachable through the real control");
      click(find(ui::Tr(target)));
      if (scenario.action == "a-stage-direct") {
        auto expected = original;
        expected["NRHookPoint"] = 0u;
        check(!runtime::stage_edit::pending && profile::Snapshot() == expected,
              "real Stage selection directly commits only the chosen pass when no collateral stage changes");
        check(!ImGui::IsPopupOpen("###nr_stage_change", ImGuiPopupFlags_AnyPopupId),
              "direct stage edit does not open a confirmation modal");
      } else {
        check(runtime::stage_edit::pending && profile::Snapshot() == original, "stage selection opens preview without mutation");
        check(!find("cancel_stage_change").disabled && !find("confirm_stage_change").disabled, "stage preview provides cancel and confirm");
        if (scenario.action == "a-stage-reentry") {
          check(runtime::stage_edit::changes == Json{{"NRPasses", 2u}, {"NRPass2Stage", 3u}},
                "pass reentry preview contains count and the saved dormant Upscaled stage repair");
        }
        if (scenario.action == "a-stage-cancel") {
          click(find("cancel_stage_change"));
          check(!runtime::stage_edit::pending && profile::Snapshot() == original, "real Cancel keeps original configuration");
        } else if (returning) {
          const uint32_t hook = (scenario.action == "a-stage-return-render" ? 1u : 0u);
          auto expected = original;
          expected.update({{"NRHookPoint", hook}, {"NRPass2Stage", 2u}});
          click(find("confirm_stage_change"));
          check(!runtime::stage_edit::pending && profile::Snapshot() == expected,
                "real Present pair controls reach and commit Render/Upscaled candidates without altering other fields");
        } else if (scenario.action == "a-stage-confirm") {
          click(find("confirm_stage_change"));
          check(!runtime::stage_edit::pending && runtime::hook_point.load() == 2
                    && runtime::pass_stage[0].load() == 3, "real Confirm publishes the complete candidate chain");
        } else if (scenario.action == "a-stage-escape") {
          io.AddKeyEvent(ImGuiKey_Escape, true);
          frame();
          io.AddKeyEvent(ImGuiKey_Escape, false);
          frame();
          check(!runtime::stage_edit::pending && runtime::stage_edit::changes.empty()
                    && profile::Snapshot() == original, "Escape cancels the staged transaction without publishing settings");
        }
      }
      interaction = "real Stage selection and transaction modal; synthetic configuration only";
    } else if (scenario.action.starts_with("b-hud-") || scenario.action.starts_with("c-hud-")) {
      if (scenario.action == "c-hud-single") { runtime::stack_passes = 1; }
      if (scenario.action == "c-hud-pair") { runtime::stack_passes = 2; }
      const bool edit = scenario.action == "b-hud-edit";
      const bool closing = scenario.action == "b-hud-keep" || scenario.action == "b-hud-menuclose";
      runtime::ui_runtime_monitor_state = {.detailed = scenario.action == "b-hud-detailed"};
      runtime::ui_monitor_saved_detailed = runtime::ui_runtime_monitor_state.detailed;
      runtime::monitor_hotkey = VK_F11;
      runtime::monitor_key_edge = {};
      runtime::hud_enabled = false;
      runtime::hud_overlay_open = edit || closing;
      runtime::PollMonitorKey(false, true, edit || closing);
      runtime::PollMonitorKey(false, true, edit || closing);
      runtime::PollMonitorKey(true, true, edit || closing);
      check(runtime::monitor_requested.load(), "F11 opens the independent monitor without opening Home");
      if (closing) {
        const auto flush = runtime::flush_profile_storage;
        runtime::flush_profile_storage = nullptr;
        runtime::monitor_keep_visible = scenario.action == "b-hud-keep";
        runtime::OnReshadeOpenOverlay(nullptr, false, reshade::api::input_source::keyboard);
        runtime::flush_profile_storage = flush;
        check(runtime::monitor_requested.load() == runtime::monitor_keep_visible.load(), "Home close obeys the keep-visible option");
      }
      if (scenario.action == "b-hud-hidden") {
        runtime::PollMonitorKey(false, true, false);
        runtime::PollMonitorKey(true, true, false);
        check(!runtime::monitor_requested.load(), "the next F11 edge hides the monitor");
      }
      independent_hud_fixture = !edit;
      frame(); frame();
      if (runtime::monitor_requested.load()) {
        const auto* window = ImGui::FindWindowByName("###nr_runtime_monitor");
        check(window != nullptr && window->Active, "independent HUD is drawn with Home closed");
        if (!edit) check((window->Flags & ImGuiWindowFlags_NoInputs) == ImGuiWindowFlags_NoInputs,
            "gameplay HUD accepts neither mouse nor keyboard input");
      }
      interaction = "production F11 edge / Home visibility / independent draw; synthetic runtime, no game input or performance claim";
    } else if (scenario.action == "a-f6-on" || scenario.action == "a-f6-off") {
      const bool on = scenario.action == "a-f6-on";
      runtime::enabled = !on;
      runtime::hud_enabled = true;
      runtime::ToggleNrFromHotkey(VK_F6, true);
      check(runtime::enabled.load() == on && runtime::profile_feedback_until_ns.load() > runtime::SteadyNowNs(),
            "F6 operation feedback is immediate without any execution evidence");
      runtime::hud_overlay_open = true;
      hud_fixture = true;
      interaction = "production F6 handler and existing HUD draw; synthetic input, no game focus claim";
    } else if (scenario.action == "a-checking" || scenario.action == "a-active") {
      auto verdict = renodx::addons::dlss5::ComputeNrVerdict(runtime::CollectFunnelInputs());
      verdict.state = renodx::addons::dlss5::NrState::kEngaged;
      ui::CardInputs evidence{.verdict = verdict, .active_features = 1};
      evidence.recent = ui::RecentHealth{.gpu_completed = scenario.action == "a-active"};
      phase_a_card = ui::ComputeStatusCard(evidence);
      diagnostic = &phase_a_card;
      interaction = "synthetic checking / completed GPU evidence card; no measured performance values";
    } else if (synthetic_window) {
      if (round_five_monitor) {
        const auto* monitor = ImGui::FindWindowByName("###nr_runtime_monitor");
        check(monitor != nullptr && monitor->Active && monitor->ScrollMax.y <= 1.f,
              "round-five synthetic monitor fits selected content after one Fit command");
        check(monitor->DC.CursorMaxPos.x <= monitor->InnerRect.Max.x + 1.f,
              "round-five synthetic monitor has no horizontal overflow");
        check(synthetic_monitor_state.detailed == scenario.monitor_detailed
                  && synthetic_monitor_state.trends == scenario.monitor_trends
                  && synthetic_monitor_state.background_opacity == scenario.monitor_opacity,
              "synthetic snapshot preserves independent detail, trend and background controls");
        if (scenario.monitor_trends) {
          float pass_bottom = 0.f;
          float trend_top = panel_height;
          bool found_pass = false, found_trend = false;
          for (const auto& text : rendered_text) {
            if (text.window != monitor) continue;
            if (text.text.starts_with(ui::Tr("Observed working size"))
                || text.text.starts_with(ui::Tr("GPU cost"))) {
              pass_bottom = (std::max)(pass_bottom, text.rect.Max.y);
              found_pass = true;
            }
          }
          for (const auto& [id, item] : items) {
            if (item.window == monitor
                && (item.label == ui::Tr("FPS") || item.label == ui::Tr("Frame interval (ms)"))) {
              trend_top = (std::min)(trend_top, item.rect.Min.y);
              found_trend = true;
            }
          }
          check(found_pass && found_trend && pass_bottom <= trend_top,
                "synthetic capture positions trends below the last pass summary");
        }
        if (scenario.action == "r5-monitor-position") {
          click(find("monitor_position"));
          const auto grid = find("##position_anchor_8");
          check(grid.window != nullptr && (grid.window->Flags & ImGuiWindowFlags_Popup) != 0,
                "monitor placement opens the shared nine-anchor popup");
          const auto trigger = find("monitor_position").rect;
          check(std::abs(grid.window->Pos.x - trigger.Min.x) <= 2.f
                    && std::abs(grid.window->Pos.y - trigger.Max.y) <= 2.f,
                "placement popup appears next to its toolbar trigger");
          click(grid);
          settle();
          check(synthetic_monitor_state.anchor == 8 && !synthetic_monitor_state.apply_geometry
                    && std::abs(synthetic_monitor_state.geometry.position.x + synthetic_monitor_state.geometry.size.x
                        - ImGui::GetIO().DisplaySize.x) < 2.f,
                "toolbar placement survives frame-end capture and reaches the requested screen edge");
          click(find("monitor_position"));
          click(find("monitor_reset_geometry"));
          settle();
          check(synthetic_monitor_state.anchor == 0
                    && std::abs(synthetic_monitor_state.geometry.position.x - 12.f * scenario.font / 13.f) < 2.f
                    && std::abs(synthetic_monitor_state.geometry.size.x - 480.f * scenario.font / 13.f) < 2.f,
                "toolbar reset preserves its queued position and size instead of capturing the old window");
          click(find("monitor_position"));
        }
      }
      if (scenario.action == "r3-recovered") {
        ui::RecentHealthWindow recent;
        std::uint64_t eligible = 0, injected = 0, gaps = 0;
        std::int64_t now = 1'000'000'000LL;
        recent.Observe(1, eligible, injected, gaps, now);
        for (int tick = 0; tick < 12; ++tick) {
          now += 100'000'000LL;
          eligible += 10; injected += 5; gaps += 5;
          recent.Observe(1, eligible, injected, gaps, now);
        }
        window_evidence.card.tone = ui::CardTone::kWarn;
        window_evidence.current_conclusion = "Synthetic partial window";
        settle();
        ui::RecentHealth clean;
        for (int tick = 0; tick < 40; ++tick) {
          now += 100'000'000LL;
          eligible += 10; injected += 10;
          clean = recent.Observe(1, eligible, injected, gaps, now);
        }
        check(clean.ready && !clean.partial && clean.gaps == 0, "synthetic recent window recovers despite historical gaps");
        window_evidence.card.tone = ui::CardTone::kGood;
        window_evidence.current_conclusion = "Synthetic recovered window; historical gaps retained";
        window_evidence.recent = {.available = true, .ready = clean.ready, .partial = clean.partial,
                                  .eligible = clean.eligible, .injected = clean.injected, .gaps = clean.gaps,
                                  .last_sample_ns = clean.last_sample_ns};
        window_evidence.now_ns = now;
        settle();
      } else if (scenario.action == "r3-monitor-close") {
        click(find("status_close"));
        check(!synthetic_monitor_state.open, "monitor close fixture uses the real close button");
      } else if (scenario.action == "r3-monitor-narrow") {
        click(find("nr_monitor_inline"));
        check(!find("status_close").disabled, "narrow monitor disclosure retains close action");
      }
      interaction = "production summary/monitor widgets with explicitly synthetic window evidence; no game, network or GPU validation";
    } else if (scenario.action == "r3-fixed-scale") {
      check(!find("##resolution_scale").disabled && std::abs(runtime::nr_resolution_scale.load() - .58f) < .001f,
            "fixed-scale scene retains the saved editable value");
      interaction = "production fixed-scale editor; synthetic fixture configuration";
    } else if (scenario.action == "r3-custom-scale") {
      check(!find("##pass_resolution_scale").disabled && std::abs(runtime::pass_resolution_scale[0].load() - .63f) < .001f,
            "independent custom scale stays editable without changing stored encoding");
      check(std::ranges::any_of(rendered_text, [](const auto& text) { return text.text == ui::Tr("Custom"); }),
            "non-preset independent scale is labeled Custom");
      interaction = "production independent 100/67/58/50 shortcuts and Custom 63% slider; synthetic configuration";
    } else if (scenario.action == "r3-hotkey") {
      check(find("NRToggleKey").id != 0 && find("NRScreenshotKey").id != 0,
            "advanced hotkey controls are registered");
      interaction = "production hotkey controls; bindings are not polled or saved by the snapshot";
    } else if (scenario.action == "r2-reset-confirm") {
      click(find("reset_page"));
      check(!find("cancel_page_reset").disabled, "shared page reset confirmation is accessible");
      interaction = "real reset-page command; confirmation only, no persistence or reset";
    } else if (scenario.action == "status-details") {
      click(find("status_details"));
      if (!runtime::ui_runtime_monitor_state.detailed) click(find("monitor_details"));
      const auto* monitor = ImGui::FindWindowByName("###nr_runtime_monitor");
      check(monitor != nullptr && monitor->Active && (monitor->Flags & ImGuiWindowFlags_ChildWindow) == 0,
            "narrow runtime details remain an independent window");
      check(!find("status_close").disabled && !find("status_open_diagnostics").disabled,
            "runtime details must open without changing the selected page");
      for (const char* id : {"status_close", "status_open_diagnostics"}) {
        const Item action = find(id);
        check(action.rect.Min.y >= action.window->InnerRect.Min.y && action.rect.Max.y <= action.window->InnerRect.Max.y,
              "runtime detail navigation must remain visible outside the scrolling status body");
      }
      interaction = "click real independent monitor entry and detailed view; GPU-complete data is synthetic";
    } else if (scenario.action.starts_with("diagnostics-")) {
      diagnostic = &card;
      frame(diagnostic); frame(diagnostic); frame(diagnostic);
      interaction = "production DrawRuntimeStatus with explicitly synthetic card";
    } else if (scenario.action.starts_with("slot-") || scenario.action == "official-context") {
      const int slot = 3;
      profile::state.slots[slot].populated = true;
      profile::state.slots[slot].name = (scenario.language == 14 ? "我的夜景方案（自定义）" : "My night profile");
      profile::state.slots[slot].snapshot = profile::Snapshot();
      profile::active = slot;
      profile::observed_snapshot = profile::Snapshot();
      profile::state.selected = std::string(profile::data::SLOT_IDS[slot]);
      settle();
      Item target = (scenario.action == "official-context" ? find(ui::Tr("NR Lite")) : custom_slot_button(slot));
      const auto center = target.rect.GetCenter();
      const int before = profile::active;
      io.AddMousePosEvent(center.x, center.y);
      if (scenario.action == "slot-hover") {
        for (int tick = 0; tick < 45; ++tick) frame();
      } else {
        frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Right, true); frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Right, false); frame(); settle();
        check(profile::active == before, "right-click snapshot must never switch the selected slot");
        const Item first_action = find(scenario.action == "official-context" ? "restore_profile" : "Rename slot");
        // Measure the popup rendered with its locked legacy atlas. CalcTextSize
        // after Render() can bake a new size and invalidate that atlas between frames.
        check(first_action.window->ContentSize.x <= first_action.window->InnerRect.GetWidth() + 1.f,
              "slot menu width accommodates its translated action within the display");
        const char* action = nullptr;
        if (scenario.action == "slot-rename") action = "Rename slot";
        if (scenario.action == "slot-copy") action = "Copy from official profile";
        if (scenario.action == "slot-export") action = "Export profile";
        if (scenario.action == "slot-import") action = "Import profile";
        if (scenario.action == "slot-clear") action = "Clear slot";
        if (action != nullptr) {
          click(find(action));
          drain_workers(); settle();
          check(!find("close_slot_operation").disabled, "compact slot task must open without the library");
        }
      }
      interaction = "synthetic populated slot; real right-click/hover and compact task; no file or slot write";
    } else if (scenario.action == "custom-slot-create") {
      const int slot = 3;
      check(!profile::state.slots[slot].populated, "creation snapshot requires an empty synthetic slot");
      click(custom_slot_button(slot));
      check(!find("create_slot_current").disabled && !find("cancel_create_slot").disabled,
            "empty custom slot creation popup did not open");
      interaction = "click real empty Custom 1 slot; no capture/copy/save action";
    } else if (scenario.action == "restore-all-confirmation") {
      for (auto* window : ImGui::GetCurrentContext()->Windows) {
        if (window->Active && std::strstr(window->Name, "/##nr_settings_") != nullptr
            && std::strstr(window->Name, "/gpu_comparison_") == nullptr) {
          ImGui::SetScrollY(window, window->ScrollMax.y);
        }
      }
      settle();
      click(find("open_reset_all"));
      check(!find("cancel_page_reset").disabled, "restore-all protected confirmation did not open");
      interaction = "click restore-all action and open shared confirmation; no restore";
    } else if (scenario.action == "issue-report-description") {
      click(find(ui::Tr("I'm having issues...")));
      check(runtime::issue_report::step.load() == runtime::issue_report::Step::kDescribe
                && !runtime::issue_report::worker_active.load(), "report description started an unexpected worker");
      click(find("##issue_description"));
      auto* report_window = find("##issue_description").window;
      auto* parent = report_window->ParentWindow;
      check(parent != nullptr, "report description parent scroller missing");
      ImGui::SetScrollY(parent, parent->Scroll.y + report_window->Pos.y - parent->InnerRect.Min.y);
      settle();
      check(items.contains(find("##issue_steps").id), "report description steps field missing");
      interaction = "click report entry and description field; first step only, no collection or network";
    } else if (scenario.action == "restore-confirmation") {
      profile::active = 0;
      profile::state.slots[0].overrides["NRIntensity"] = 0.625f;
      settle();
      const auto lite_center = find(ui::Tr("NR Lite")).rect.GetCenter();
      io.AddMousePosEvent(lite_center.x, lite_center.y); frame();
      io.AddMouseButtonEvent(1, true); frame();
      io.AddMouseButtonEvent(1, false); frame(); settle();
      click(find("restore_profile"));
      check(!find("confirm_restore").disabled, "restore confirmation did not open");
      interaction = "right-click official slot and restore_profile; no restore performed";
    } else if (scenario.action.starts_with("preset-") || scenario.action.starts_with("auxiliary-")) {
      manager::Navigate(0);
      manager::save_options = manager::export_options = manager::import_path_options = false;
      manager::have_preview = false;
      manager::search[0] = '\0';
      std::strcpy(manager::name, "Synthetic snapshot profile");
      click(find("open_presets"));
      drain_workers();
      // These fields only describe the fixture. No file action uses this display-only synthetic destination.
      manager::library_path = L"X:/NR Nexus synthetic library";
      std::strcpy(manager::path, "X:/NR Nexus synthetic library/Snapshot example.nrnexus.json");
      if (scenario.doc_role == "presets") {
        std::strcpy(manager::name, (scenario.language == 14 ? "中文电影画质" : "Snapshot example"));
      }
      settle();
      interaction = "click open_presets";
      if (scenario.action == "preset-selected" || scenario.action == "preset-rename"
          || scenario.action == "preset-delete-confirmation") {
        manager::files = {L"Synthetic snapshot A.nrnexus.json", L"Synthetic snapshot B.nrnexus.json"};
        manager::selected.clear();
        settle();
        click(find("##preset_file"));
        check(!manager::selected.empty(), "synthetic library file selection missing");
        interaction += ", select synthetic library row";
        if (scenario.action == "preset-rename") {
          click(find(std::string("##") + ui::Tr("Preset name")));
          io.AddKeyEvent(ImGuiMod_Ctrl, true);
          io.AddKeyEvent(ImGuiKey_A, true); frame();
          io.AddKeyEvent(ImGuiKey_A, false);
          io.AddKeyEvent(ImGuiMod_Ctrl, false); frame();
          io.AddInputCharactersUTF8("Synthetic renamed profile");
          settle();
          check(std::string(manager::name) == "Synthetic renamed profile", "inline rename draft missing");
          check(!find("rename_preset").disabled, "inline rename action unavailable");
          interaction += ", keyboard edit inline rename draft; no file operation";
        } else if (scenario.action == "preset-delete-confirmation") {
          check(find("delete_preset").disabled, "delete must start unconfirmed");
          click(find(ui::Tr("Confirm deletion of selected file")));
          check(manager::confirm_delete && !find("delete_preset").disabled, "delete consent did not enable action");
          interaction += ", click delete consent checkbox; no delete";
        }
      } else if (scenario.action == "preset-custom-slots") {
        click(find("custom_slot_tools"));
        check(!find("rename_slot").disabled, "custom slot management did not expand");
        interaction += ", click custom_slot_tools; no slot write";
      } else if (scenario.action != "preset-library") {
        const bool importing = scenario.action.starts_with("preset-import");
        click(find(importing ? "preset_import_task" : "preset_save_task"));
        interaction += (importing ? ", preset_import_task" : ", preset_save_task");
        if (scenario.action == "preset-import-preview" || scenario.action.starts_with("preset-import-scope")) {
          const bool full_scope = scenario.action.starts_with("preset-import-scope");
          const renodx::addons::dlss5::presets::Document document{
              .metadata = {{"name", "Synthetic snapshot import"}},
              .scope = (full_scope ? renodx::addons::dlss5::presets::Scope::FULL
                                  : renodx::addons::dlss5::presets::Scope::QUALITY_MULTIPASS),
              .settings = {{"NRControlMaskMode", 5}}};
          check(runtime::CopyReportText(renodx::addons::dlss5::presets::Serialize(document)),
                "seed isolated synthetic clipboard");
          click(find("paste_preset"));
          drain_workers();
          settle();
          check(manager::have_preview, "synthetic pasted preset preview missing");
          interaction += ", paste_preset from test-only clipboard; no apply";
          if (full_scope) {
            check(find("apply_preset").disabled && !manager::confirm_full, "full import must start scope-gated");
            if (scenario.action == "preset-import-scope-confirmed") {
              click(find(ui::Tr("Confirm the full backup scope shown below")));
              check(manager::confirm_full && !find("apply_preset").disabled, "full import consent did not enable apply");
              interaction += ", click full backup scope consent; no apply";
            }
          }
        } else if (scenario.action == "preset-export" || scenario.action == "preset-export-actions") {
          click(find(ui::Tr("More options")));
          click(find("preview_export"));
          click(find(ui::Tr("Export file")));
          interaction += ", More options, preview_export, Export file (no write)";
          if (scenario.action == "preset-export-actions") {
            const auto action = find("export_preset");
            ImGui::SetScrollY(action.window, action.window->Scroll.y + action.rect.Max.y
                                              - action.window->InnerRect.Max.y + font_size);
            settle();
            const auto visible = find("export_preset");
            check(visible.window->InnerRect.Contains(visible.rect), "export action viewport clips the final button");
            interaction += ", scroll real manager content to reveal final export action";
          }
        } else if (scenario.action.starts_with("auxiliary-")) {
          const auto field = find(std::string("##") + ui::Tr("Preset name"));
          if (scenario.action == "auxiliary-context") {
            click(field);
            const auto center = items.at(field.id).rect.GetCenter();
            io.AddMousePosEvent(center.x, center.y);
            io.AddMouseButtonEvent(1, true); frame();
            io.AddMouseButtonEvent(1, false); settle();
            check(!find(ui::Tr("Assisted input...")).disabled, "assisted input context did not open");
            interaction += ", right click name field; native editor excluded";
          } else {
            const auto icon = ImHashStr("###assisted_input", 0, field.id);
            check(items.contains(icon), "assisted input icon missing");
            const auto center = items.at(icon).rect.GetCenter();
            io.AddMousePosEvent(center.x, center.y);
            for (int tick = 0; tick < 40; ++tick) frame();
            check(!tooltip_text.empty(), "assisted input tooltip missing");
            interaction += ", hover associated compatibility input icon";
          }
        }
      }
    } else if (scenario.action == "model-dropdown") {
      // The responsive production combo is used at its real narrow breakpoint.
      panel_width = 450.f;
      io.DisplaySize = ImVec2(panel_width, panel_height);
      settle();
      click(find("##model"));
      check(std::ranges::any_of(items, [](const auto& entry) { return entry.second.label == "B"; }),
            "model dropdown choices missing");
      interaction = "click responsive production model combo at 450px viewport";
    } else if (scenario.action == "model-tooltip") {
      panel_width = 1400.f;
      io.DisplaySize = ImVec2(panel_width, panel_height);
      settle();
      const auto target = find("A");
      io.AddMousePosEvent(target.rect.GetCenter().x, target.rect.GetCenter().y);
      for (int tick = 0; tick < 40; ++tick) frame();
      check(!tooltip_text.empty(), "model tooltip missing");
      interaction = "hover real model A control at segmented-control breakpoint";
    }
    if (scenario.action == "gpu-comparison") {
      namespace cmp = renodx::addons::dlss5::gpu_comparison;
      namespace timers = renodx::addons::dlss5::gpu_timers;
      const auto configuration_epoch = runtime::present_restore_configuration.epoch;
      const float comparison_height = find(ui::Tr("Capture baseline")).window->Size.y;
      check(find(ui::Tr("Capture comparison")).disabled, "B capture requires completed A");
      click(find(ui::Tr("Capture baseline")));
      check(timers::ComparisonActive() && !find(ui::Tr("Clear comparison")).disabled,
            "real baseline action starts a cancellable bounded capture");
      check(find(ui::Tr("Capture baseline")).disabled && find(ui::Tr("Capture comparison")).disabled,
            "capture actions cannot overlap");
      const auto fill = [&](bool baseline) {
        const uint64_t started = (baseline ? timers::comparison.baseline[1] : timers::comparison.control[1]).started_ns;
        for (uint32_t i = 0; i < cmp::SAMPLE_COUNT; ++i) {
          cmp::Sample sample{.stage = 1, .sequence = 1000u + i,
              .recorded_ns = started + cmp::STABILITY_NS + i * cmp::INTERVAL_NS,
              .valid = true, .stable = true,
              .identity = {.source_generation = 1, .device_session = 1, .queue = 1,
                  .sr_width = 2560, .sr_height = 1440, .out_width = 3840, .out_height = 2160},
              .pass_count = 2, .total_us = (baseline ? 1500.0 : 1300.0)};
          sample.completed_ns = sample.recorded_ns + 1;
          sample.passes[0] = {.id = 0, .model = 1, .width = 3840, .height = 2160,
              .output_width = 3840, .output_height = 2160, .eval_us = 700, .state = cmp::PassState::VALID};
          sample.passes[1] = {.id = 1, .model = 2, .width = (baseline ? 3840u : 2573u),
              .height = (baseline ? 2160u : 1447u), .output_width = (baseline ? 3840u : 2573u),
              .output_height = (baseline ? 2160u : 1447u), .eval_us = (baseline ? 400.0 : 200.0),
              .state = cmp::PassState::VALID};
          timers::comparison.Observe(sample, sample.completed_ns);
        }
        timers::comparison_result = timers::comparison.Results();
        settle();
      };
      fill(true);
      check(!find(ui::Tr("Capture comparison")).disabled, "completed A enables real B action");
      click(find(ui::Tr("Capture comparison")));
      fill(false);
      check(timers::comparison_result.reason == cmp::Reason::NONE
                && timers::comparison_result.stages[1].passes[1].delta_us == -200,
            "production comparison UI displays synthetic 100 to 67 percent GPU evidence");
      check(runtime::present_restore_configuration.epoch == configuration_epoch,
            "comparison actions never change processing or save presets");
      check(find(ui::Tr("Capture baseline")).window->Size.y == comparison_height,
            "comparison progress and result keep the same fixed height");
      for (const auto& timing : rendered_text) {
        if (timing.text != "0.700 ms" && timing.text != "0.400 ms" && timing.text != "0.200 ms") continue;
        for (const auto& size : rendered_text) {
          if (size.text != "3840x2160" && size.text != "2573x1447") continue;
          check(!timing.rect.Overlaps(size.rect), "GPU times and working dimensions must not overlap");
        }
      }
      interaction = "real A/B buttons; 16 synthetic completed samples per side; no game or performance claim";
    }
    if (scenario.action.find("tooltip") == std::string::npos) {
      io.AddMousePosEvent(-100.f, -100.f);
      frame(diagnostic);
      frame(diagnostic);
    }
    if (hud_fixture) {
      const auto* foreground = ImGui::GetForegroundDrawList(ImGui::GetMainViewport());
      const auto* data = ImGui::GetDrawData();
      check(foreground->VtxBuffer.Size != 0 && data->CmdListsCount != 0
                && data->CmdLists[data->CmdListsCount - 1] == foreground,
            "F6 notice must reach the foreground mesh above the menu, not only submit hidden text");
    }
    capture(scenario.id.c_str(), diagnostic, false);
    Json regions = Json::object();
    if (sr_snapshot || video_sr_snapshot) {
      const auto heading = std::ranges::find_if(rendered_text, [&](const auto& text) {
        return text.window == settings && text.text == ui::Tr("Processing & compatibility");
      });
      const auto first = std::ranges::find_if(rendered_text, [&](const auto& text) {
        return text.window == settings && text.text == ui::Tr("Unified DLSS SR");
      });
      // Use the value's full text rectangle so a wrapped execution order is included.
      const std::string last_value = (video_sr_snapshot ? video_sr_receipt : std::string(ui::Tr("DLSS SR preset")) + " M");
      const auto last = std::ranges::find_if(rendered_text, [&](const auto& text) {
        return text.window == settings && text.text == last_value;
      });
      check(heading != rendered_text.end() && first != rendered_text.end() && last != rendered_text.end()
                && heading->rect.Max.y < first->rect.Min.y && first->rect.Max.y < last->rect.Min.y
                && settings->InnerClipRect.Contains(heading->rect) && settings->InnerClipRect.Contains(first->rect)
                && settings->InnerClipRect.Contains(last->rect),
            "the section heading, SR controls and final output receipt are visible");
      // The prominent heading uses the same inset on all sides.
      const float inset = heading->rect.Min.x - first->rect.Min.x;
      regions[video_sr_snapshot ? "video_sr" : "dlss_sr"] = {
          first->rect.Min.x, heading->rect.Min.y - inset, settings->InnerRect.Max.x, last->rect.Max.y + inset};
    }
    if (spatial_slider_ids[0] != 0) {
      const std::array labels{"Center position X", "Center position Y", "Transition width",
                              "Center area size", "Peripheral sampling density"};
      ImRect layout_bounds;
      for (size_t index = 0; index < labels.size(); ++index) {
        const auto& slider = items.at(spatial_slider_ids[index]);
        const auto label = std::ranges::find_if(rendered_text, [&](const auto& text) {
          return text.window == slider.window && text.text == ui::Tr(labels[index]);
        });
        check(label != rendered_text.end(), "the preview shows each localized spatial label");
        auto bounds = slider.rect;
        bounds.Add(label->rect);
        check(slider.window->InnerClipRect.Contains(bounds), "all spatial controls fit in the preview");
        layout_bounds.Add(bounds);
      }
      layout_bounds.Add(find(ui::Tr("Restore default spatial layout")).rect);
      regions["foveated_layout"] = {layout_bounds.Min.x, layout_bounds.Min.y, layout_bounds.Max.x, layout_bounds.Max.y};
    }
    if (fg_panel_snapshot) {
      const auto restart = std::ranges::find_if(rendered_text, [&](const auto& text) { return text.text == restart_line; });
      check(restart != rendered_text.end() && restart->window->InnerClipRect.Contains(restart->rect),
            "restart warning remains inside the actual settings viewport without hover");
      regions["engine_restart"] = {restart->rect.Min.x, restart->rect.Min.y, restart->rect.Max.x, restart->rect.Max.y};
      const auto& toggle = items.at(fg_switch_id);
      check(toggle.window->InnerClipRect.Contains(toggle.rect), "the production FG switch is visible in the capture");
      regions["fg_switch"] = {toggle.rect.Min.x, toggle.rect.Min.y, toggle.rect.Max.x, toggle.rect.Max.y};
      const auto label = std::ranges::find_if(rendered_text, [&](const auto& text) {
        return text.window == toggle.window && text.text == ui::Tr("FG multiplier");
      });
      check(label != rendered_text.end(), "the capture shows the live multiplier label");
      auto bounds = label->rect;
      const auto& multiplier = runtime::kSetXeFGInterpolations;
      const auto combo = items.find(setting_value_id(toggle.window, multiplier));
      if (combo != items.end()) {
        bounds.Add(combo->second.rect);
      } else {
        for (const char* option : {"2x", "3x", "4x", "5x", "6x"}) {
          bounds.Add(items.at(multiplier_option_id(toggle.window, multiplier, option)).rect);
        }
      }
      check(toggle.window->InnerClipRect.Contains(bounds), "the live multiplier control fits in the capture");
      regions["xefg_multiplier"] = {bounds.Min.x, bounds.Min.y, bounds.Max.x, bounds.Max.y};
      std::printf("PASS production XeFG multiplier live clicks scenario=%s\n", scenario.id.c_str());
    } else if (fg_motion_snapshot) {
      regions["motion_settings"] = {motion_bounds.Min.x, motion_bounds.Min.y, motion_bounds.Max.x, motion_bounds.Max.y};
    } else if (amd_flow_snapshot) {
      regions["amd_flow_feedback"] = {motion_bounds.Min.x, motion_bounds.Min.y, motion_bounds.Max.x, motion_bounds.Max.y};
    } else if (fg_monitor_snapshot) {
      const auto* monitor = ImGui::FindWindowByName("###nr_runtime_monitor");
      check(monitor != nullptr && monitor->Active, "passive F11 remains visible in the captured frame");
      regions["runtime_monitor"] = {monitor->Pos.x, monitor->Pos.y,
          monitor->Pos.x + monitor->Size.x, monitor->Pos.y + monitor->Size.y};
    }
    if (edit_reuse_snapshot) {
      check(items.contains(edit_reuse_toggle_id), "x2 capture retains its production switch");
      ImRect bounds = items.at(edit_reuse_toggle_id).rect;
      for (const char* key : {ui::text::kEditReuseCompatibility, ui::text::kEditReuseRequirements, ui::text::kEditReuseFallback}) {
        const auto text = std::ranges::find_if(rendered_text, [&](const auto& entry) { return entry.text == ui::Tr(key); });
        check(text != rendered_text.end(), "x2 capture includes every compatibility and fallback paragraph");
        bounds.Add(text->rect);
      }
      check(bounds.Min.y >= 0.f && bounds.Max.y <= panel_height, "x2 explanation is inside the settled capture");
      regions["edit_reuse"] = {(std::max)(0.f, bounds.Min.x - 4.f), bounds.Min.y - 4.f,
          (std::min)(panel_width, bounds.Max.x + 4.f), bounds.Max.y + 4.f};
    }
    if (scenario.action == "gpu-pass-diagnostics") {
      ImRect metrics(ImVec2(panel_width, panel_height), ImVec2(0.f, 0.f));
      bool inside = false;
      bool skipped = false;
      bool replayed = false;
      for (const auto& text : rendered_text) {
        if (text.text.starts_with("Pre-FG independent-resolution pair:")) inside = true;
        if (!inside) continue;
        metrics.Add(text.rect);
        skipped |= text.text.find("Pass 3: Not executed") != std::string::npos;
        replayed |= text.text.find("Rejected: command list replayed") != std::string::npos;
        if (replayed) break;
      }
      check(inside && skipped && replayed, "GPU diagnostics must draw valid, unexecuted and rejected samples");
      regions["gpu_pass_metrics"] = {metrics.Min.x - 4.f, metrics.Min.y - 4.f,
                                     (std::min)(panel_width, metrics.Max.x + 4.f), metrics.Max.y + 4.f};
    }
    for (auto* window : ImGui::GetCurrentContext()->Windows) {
      if (!window->Active) continue;
      if (scenario.action == "gpu-comparison" && std::strstr(window->Name, "/gpu_comparison_") != nullptr) {
        regions["gpu_comparison"] = {window->Pos.x, window->Pos.y,
            window->Pos.x + window->Size.x, window->Pos.y + window->Size.y};
      }
      std::string name;
      if (std::strstr(window->Name, "/##nr_settings_") != nullptr
          && std::strstr(window->Name, "/gpu_comparison_") == nullptr) name = "page_body";
      if ((window->Flags & ImGuiWindowFlags_Popup) != 0
          && std::strstr(window->Name, "nr_preset_manager") != nullptr
          && (window->Flags & ImGuiWindowFlags_ChildWindow) == 0) name = "library";
      if (!name.empty()) {
        const float bottom = (name == "page_body" && long_page
            ? (std::min)(window->InnerRect.Max.y, window->DC.CursorMaxPos.y + window->WindowPadding.y)
            : window->Pos.y + window->Size.y);
        regions[name] = {window->Pos.x, window->Pos.y, window->Pos.x + window->Size.x, bottom};
      }
    }
    for (const auto& [name, rect] : snapshot_regions) {
      regions[name] = {(std::max)(0.f, rect.Min.x - 4.f), (std::max)(0.f, rect.Min.y - 4.f),
                       (std::min)(panel_width, rect.Max.x + 4.f), (std::min)(panel_height, rect.Max.y + 4.f)};
    }
    if (updates_snapshot) {
      check(snapshot_regions.contains("updates") && snapshot_regions.at("updates").Max.y <= panel_height,
            "the captured update panel fits within the fixture viewport");
    }
    if (!scenario.doc_role.empty()) {
      const std::string region = (scenario.doc_role == "gpu-comparison" ? "gpu_comparison"
                                  : scenario.doc_role == "dlss-sr" ? "dlss_sr"
                                  : scenario.doc_role == "video-sr" ? "video_sr"
                                  : scenario.doc_role == "results" ? "result_controls"
                                  : scenario.doc_role == "updates" ? "updates"
                                  : scenario.doc_role == "presets" ? "library" : "page_body");
      check(regions.contains(region), "documentation semantic crop region missing");
      regions["doc"] = regions[region];
      if (scenario.doc_role == "quality") {
        bool appearance_boundary = false;
        for (const auto& text : rendered_text) {
          if (text.window == settings && text.text == ui::Tr("Appearance & result")) {
            regions["doc"][3] = text.rect.Min.y - font_size * 0.25f;
            appearance_boundary = true;
            break;
          }
        }
        check(appearance_boundary, "quality crop requires the real appearance section boundary");
      } else if (scenario.doc_role.starts_with("theme-")) {
        check(regions.contains("model_primary"), "documentation model control region missing");
        regions["doc"][3] = regions["model_primary"][3];
      } else if (scenario.doc_role == "multipass") {
        check(regions.contains("chain") && regions.contains("pass_editor"), "documentation chain/editor region missing");
        ImRect feature_bounds(ImVec2(panel_width, panel_height), ImVec2(0.f, 0.f));
        for (const char* name : {"chain", "pass_editor", "result_controls"}) {
          check(regions.contains(name), "documentation pass feature region missing");
          feature_bounds.Add(ImVec2(regions[name][0].get<float>(), regions[name][1].get<float>()));
          feature_bounds.Add(ImVec2(regions[name][2].get<float>(), regions[name][3].get<float>()));
        }
        bool heading_found = false;
        for (const auto& text : rendered_text) {
          if (text.window == settings && text.text == ui::Tr("Execution chain")) {
            feature_bounds.Add(ImVec2(text.rect.Min.x, text.rect.Min.y - 4.f));
            heading_found = true;
            break;
          }
        }
        check(heading_found, "multipass crop requires its section heading above pass count");
        regions["doc"] = {feature_bounds.Min.x, feature_bounds.Min.y, feature_bounds.Max.x, feature_bounds.Max.y};
      }
      check(regions["doc"][2].get<float>() > regions["doc"][0].get<float>()
                && regions["doc"][3].get<float>() > regions["doc"][1].get<float>(), "documentation crop is empty");
      check(regions["doc"][0].get<float>() >= 0.f && regions["doc"][1].get<float>() >= 0.f
                && regions["doc"][2].get<float>() <= panel_width && regions["doc"][3].get<float>() <= panel_height,
            "documentation semantic crop extends outside the capture");
    }
    Json entry{{"id", scenario.id}, {"file", scenario.id + ".json"}, {"page", scenario.page},
               {"page_slug", pages[scenario.page]},
               {"category", (long_page ? "pages" : "interactions")}, {"state", scenario.action},
               {"theme", ui::CurrentTheme().slug}, {"language", scenario.language},
               {"language_code", ui::kLanguages[scenario.language - 1].code},
               {"font_size", font_size}, {"width", static_cast<int>(panel_width)}, {"height", static_cast<int>(panel_height)},
               {"kind", (long_page ? "full-page" : "viewport")}, {"interaction", interaction},
               {"regions", regions}, {"checks", {{"synthetic", true}, {"capture_bounds", true}}}};
    if (round_five_monitor) {
      const auto* monitor = ImGui::FindWindowByName("###nr_runtime_monitor");
      regions["runtime_monitor"] = {monitor->Pos.x, monitor->Pos.y,
          monitor->Pos.x + monitor->Size.x, monitor->Pos.y + monitor->Size.y};
      entry["regions"] = regions;
      entry["monitor"] = {{"synthetic", true}, {"passes", scenario.monitor_passes},
          {"detailed", scenario.monitor_detailed}, {"trends", scenario.monitor_trends},
          {"background_opacity", scenario.monitor_opacity}, {"history_seconds", 30}};
    }
    if (long_page) entry["checks"]["zero_scroll"] = true;
    if (fg_panel_snapshot) {
      entry["checks"]["real_ui_save_and_revert"] = true;
      entry["checks"]["restart_survives_navigation"] = true;
      entry["checks"]["xefg_multiplier_live_clicks_and_ini"] = true;
      entry["frame_generation"] = {{"synthetic", true}, {"saved_engine", "Intel XeSS-FG"},
                                     {"current_engine", "AMD FSR"}, {"xefg_multiplier", 3}, {"observed_display", false}};
    } else if (fg_mfg_vfg_snapshot) {
      entry["checks"]["dlss_mfg_vfg_color_only_quality_and_group"] = true;
    } else if (fg_dlss_mfg_snapshot) {
      entry["checks"]["dlss_mfg_model_and_multiplier_live_choices"] = true;
      entry["checks"]["driver_profile_ui_mock_roundtrip_and_independent_limits"] = true;
    } else if (fg_vfg_snapshot) {
      entry["checks"]["vfg_live_choices_and_window_receipts"] = true;
      entry["checks"]["engine_settings_follow_selection"] = true;
    } else if (fg_motion_snapshot) {
      entry["checks"]["motion_choice_order_and_ini"] = true;
      entry["checks"]["unclipped_motion_labels"] = true;
    } else if (amd_flow_snapshot) {
      entry["checks"]["amd_flow_quality_status"] = true;
      entry["checks"]["amd_flow_consumer_and_diagnostics"] = true;
    } else if (fg_monitor_snapshot) {
      entry["checks"]["base_fps_without_display_claim"] = true;
      entry["checks"]["accepted_rate_pending"] = true;
      entry["frame_generation"] = {{"synthetic", true}, {"application_fps", 45},
                                     {"observed_accepted_output", false}, {"observed_display", false}};
    }
    if (round_seven) {
      entry["editor"] = {{"passes", scenario.passes}, {"selected_pass", scenario.selected_pass + 1},
                           {"configuration_commit", sr_snapshot || video_sr_snapshot}, {"production_overlay", true}};
    }
    if (cross_stage) {
      const auto plan = runtime::RequestedStagePlan();
      entry["plan"] = {{"requested", Json::array()}, {"models", Json::array()},
                        {"valid", plan.valid}, {"reason", renodx::addons::dlss5::stage_plan::ReasonText(plan.reason)},
                        {"execution_confirmed", false}};
      for (uint32_t pass = 0; pass < plan.pass_count; ++pass) {
        entry["plan"]["requested"].push_back(renodx::addons::dlss5::stage_plan::Name(plan.requested[pass]));
        entry["plan"]["models"].push_back(pass == 0 ? runtime::preset.load() : runtime::pass_preset[pass - 1].load());
      }
    }
    if (!scenario.doc_role.empty()) entry["doc_role"] = scenario.doc_role;
    if (scenario.action == "preset-export") {
      entry["limitations"] = {"Metadata/export options viewport; use Full preset-export-actions for the scrolled final action."};
    }
    std::ifstream input(scenario.id + ".json");
    Json mesh;
    input >> mesh;
    check(input.good() || input.eof(), "snapshot mesh metadata read failed");
    mesh["regions"] = regions;
    mesh["width"] = static_cast<int>(panel_width);
    mesh["height"] = static_cast<int>(panel_height);
    mesh["snapshot"] = entry;
    if (!scenario.doc_role.empty()) mesh["doc_role"] = scenario.doc_role;
    std::ofstream output(scenario.id + ".json", std::ios::trunc);
    output << mesh;
    output.close();
    check(static_cast<bool>(output), "snapshot mesh metadata write failed");
    registry["captures"].push_back(entry);
    if (spatial_slider_ids[0] != 0) runtime::kSetFoveatedEnabled.Commit(0.f);
    if (fg_monitor_snapshot && scenario.language == 1) {
      // Use the same production overlay fixture after capturing the rate warm-up state.
      static struct {
        IDXGISwapChain4* frontend = nullptr;
        HWND window = nullptr;
        uint64_t generation = 0;
        fixture_rate::AcceptedOutputRate physical_rate;
        UINT physical_ordinal = 0;
        int64_t sampled_ns = 0;
        unsigned intervals = 0, accepted = 0, mismatches = 0;
      } calls;
      constexpr uint64_t generation = 7;
      const auto window = reinterpret_cast<HWND>(&fg_runtime->window);
      calls = {.frontend = reinterpret_cast<IDXGISwapChain4*>(fg_runtime->output.swapchain),
               .window = window, .generation = generation};
      auto module = std::make_shared<temporal_client::Module>();
      module->accepted_output_dxgi = +[](IDXGISwapChain4* frontend, HWND hwnd, uint64_t current, bool attached,
                                         double* rate) noexcept {
        ++calls.accepted;
        if (frontend != calls.frontend || hwnd != nullptr || current != calls.generation || attached || rate == nullptr) {
          ++calls.mismatches;
          return false;
        }
        const auto sampled_rate = calls.physical_rate.Read(calls.sampled_ns);
        if (!sampled_rate.has_value()) return false;
        *rate = *sampled_rate;
        return true;
      };
      module->read_display_intervals_dxgi = +[](IDXGISwapChain4* frontend, HWND hwnd, uint64_t current,
                                               fixture_rate::DisplayIntervals* intervals) noexcept {
        ++calls.intervals;
        if (frontend != calls.frontend || hwnd != calls.window || current != calls.generation || intervals == nullptr) {
          ++calls.mismatches;
          return;
        }
        *intervals = {.samples = 12, .p50_ms = 5., .p95_ms = 17.};
      };
      std::shared_ptr<temporal_client::Module> saved_module;
      {
        std::unique_lock lock(temporal_client::modules.mutex);
        saved_module = std::exchange(temporal_client::modules.current, std::move(module));
      }
      const auto owner_key = reinterpret_cast<const void*>(fg_runtime->output.swapchain);
      fg_panel::Runtime saved_owner;
      namespace backend = renodx::addons::dlss5::temporal_backend;
      std::optional<backend::standalone_xefg_present::Diagnostics> saved_diagnostics;
      uint64_t saved_generation = 0;
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& stream = runtime::present_streams.at(owner_key);
        saved_owner = stream.temporal_fg_ui;
        saved_generation = std::exchange(stream.temporal_fg_cadence.application_generation, generation);
        stream.temporal_fg_ui.owner = fg_panel::Owner::NEXUS_XEFG;
        stream.temporal_fg_ui.installed_engine = fg_panel::Engine::INTEL_XEFG;
        saved_diagnostics = std::exchange(stream.temporal_xefg_ui,
            backend::standalone_xefg_present::Diagnostics{.pacing_owner = backend::PacingOwner::NVIDIA_DRIVER});
      }
      const auto saved_page = runtime::ui_menu_page;
      const auto saved_window = std::exchange(fg_runtime->window, window);
      const auto saved_monitor_state = runtime::ui_runtime_monitor_state;
      const auto* saved_monitor_view = runtime::ui_monitor_view;
      const auto saved_fg_status = runtime::present_streams.at(owner_key).temporal_fg_status;
      const auto saved_fg_status_ns = runtime::present_streams.at(owner_key).temporal_fg_status_ns;
      const auto saved_vfg_source = runtime::present_streams.at(owner_key).temporal_vfg_source;
      const auto saved_vfg_pacing = runtime::present_streams.at(owner_key).temporal_vfg_pacing;
      const bool saved_monitor_requested = runtime::monitor_requested.exchange(false);
      const bool saved_hud_fixture = std::exchange(independent_hud_fixture, false);
      const auto publish_batch = [&](uint64_t source, UINT interpolations, bool have_sample = true) {
        if (have_sample) {
          // Model the physical counter advancing on each accepted I and B.
          for (UINT index = 0; index <= interpolations; ++index) ++calls.physical_ordinal;
          calls.sampled_ns += 100'000'000;
          calls.physical_rate.Observe(calls.physical_ordinal, calls.sampled_ns);
        }
        {
          renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
          auto& stream = runtime::present_streams.at(owner_key);
          stream.temporal_epoch = calls.generation;
          stream.temporal_source.pair.current.source.sequence = source;
        }
        const backend::WindowReceiptDx12 receipt{
            .result = interpolations != 0 ? backend::WindowResult::READY : backend::WindowResult::WARMING,
            .source_epoch = calls.generation, .source_sequence = source,
            .first_color_read_submitted = true, .generation_scheduled = interpolations != 0};
        bool attached = false;
        runtime::PublishIndependentWindowFrame(reinterpret_cast<uintptr_t>(calls.frontend), calls.generation,
            receipt, S_OK, have_sample ? std::optional<uint64_t>(calls.physical_ordinal) : std::nullopt,
            0., -1, 0, &attached);
        check(attached, "the physical count follows the registered application's real submitted callback");
      };
      const auto publish_groups = [&](UINT interpolations) {
        const auto start = std::chrono::steady_clock::now();
        for (uint64_t source = 1; source <= 7; ++source) {
          std::this_thread::sleep_until(start + std::chrono::milliseconds(100 * (source - 1)));
          publish_batch(source, interpolations);
        }
      };
      const auto check_accepted = [&](double expected) {
        const auto& monitor = runtime::monitor_snapshot.monitor;
        check(std::exchange(calls.accepted, 0u) > 0 && monitor.output_rates.accepted_output_fps.has_value()
                  && std::abs(*monitor.output_rates.accepted_output_fps - expected) < 0.001
                  && monitor.summary.fps == std::to_string(std::lround(expected))
                  && std::string_view(monitor.summary.fps_label) == "Submitted FPS"
                  && std::string_view(monitor.summary.fps_tip) == "Physically accepted FPS",
              "visible UI routes keep the independent accepted FPS on its existing submission source");
      };
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        runtime::present_streams.at(owner_key).temporal_xefg_ui->pacing_owner = backend::PacingOwner::UNCONFIRMED;
      }
      publish_batch(1, 0, false);
      independent_hud_fixture = true;
      runtime::monitor_requested = true;
      settle();
      {
        const auto& monitor = runtime::monitor_snapshot.monitor;
        check(monitor.output_rates.accepted_output_owner && monitor.summary.fps.empty()
                  && monitor.summary.fg == ui::Tr("Pending confirmation")
                  && monitor.fg_pacing_owner == backend::PacingOwner::UNCONFIRMED,
              "empty independent evidence has no headline and projects unconfirmed pacing");
      }
      independent_hud_fixture = false;
      runtime::monitor_requested = false;
      calls.intervals = 0;
      publish_groups(0);
      for (const auto page : {fg_panel::Page::QUALITY, fg_panel::Page::MULTIPASS}) {
        runtime::ui_menu_page = static_cast<int>(page);
        settle();
        check(calls.intervals == 0, "Home Quality and Multi-Pass do not renew display intervals with F11 hidden");
        check_accepted(10.);
      }
      runtime::ui_menu_page = static_cast<int>(fg_panel::Page::FRAME_GENERATION);
      settle();
      check(std::exchange(calls.intervals, 0u) > 0, "Home Frame generation renews display intervals with F11 hidden");
      check_accepted(10.);

      independent_hud_fixture = true;
      runtime::monitor_requested = true;
      settle();
      const auto& intervals = runtime::monitor_snapshot.monitor.output_rates.displayed_intervals;
      check(calls.intervals > 0 && intervals && intervals->samples == 12
                && intervals->p50_ms == 5. && intervals->p95_ms == 17. && calls.mismatches == 0,
            "passive F11 renews and reads intervals for the exact attached frontend, window and generation");
      check_accepted(10.);
      check(runtime::monitor_snapshot.monitor.summary.fg == ui::Tr("Pending confirmation"),
            "an independently accepted base proves a rate but no FG multiplier");

      const auto set_streamline_host = [&](bool requested, bool hosted) {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& diagnostics = *runtime::present_streams.at(owner_key).temporal_xefg_ui;
        diagnostics.streamline_requested = requested;
        diagnostics.streamline_hosted = hosted;
      };
      set_streamline_host(true, true);
      calls.intervals = 0;
      settle();
      check(calls.intervals == 0 && !runtime::monitor_snapshot.monitor.output_rates.displayed_intervals
                && !shows_temporal_text(ui::Tr("Displayed frame intervals")),
            "a hosted Streamline window drops prior F11 intervals even before pacing is confirmed");
      check_accepted(10.);
      independent_hud_fixture = false;
      runtime::monitor_requested = false;
      settle();
      check(calls.intervals == 0 && !shows_temporal_text(ui::Tr("Displayed frame intervals")),
            "the FG menu neither renews nor displays intervals for the Streamline proxy");
      set_streamline_host(true, false);
      settle();
      check(std::exchange(calls.intervals, 0u) > 0, "the FG menu still renews display intervals after Streamline fallback");
      independent_hud_fixture = true;
      runtime::monitor_requested = true;
      settle();
      check(calls.intervals > 0 && runtime::monitor_snapshot.monitor.output_rates.displayed_intervals,
            "a Streamline request alone does not hide F11 display intervals");
      set_streamline_host(false, false);

      const auto routed = fixture_rate::RegisterXeFGOutput(0xF11201, fg_runtime->output.device, 0xF11202,
          fg_runtime->output.swapchain);
      check(routed && routed.swapchain != fg_runtime->output.swapchain && runtime::MatchRuntimeOutput(&*fg_runtime) == routed,
            "the same registered application buffer can resolve to a separate SDK view");
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& stream = runtime::present_streams.at(owner_key);
        stream.application_output = routed;
      }
      ++calls.generation;
      calls.physical_rate = {};
      publish_batch(1, 0, false);
      settle();
      check(runtime::monitor_snapshot.monitor.output_rates.accepted_output_owner
                && runtime::monitor_snapshot.monitor.summary.fps.empty()
                && runtime::monitor_snapshot.monitor.summary.fg == ui::Tr("Pending confirmation"),
            "the SDK view retains independent ownership through a generation change and drops the old rates");
      publish_groups(2);
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        runtime::present_streams.at(owner_key).temporal_xefg_ui->pacing_owner = backend::PacingOwner::NVIDIA_DRIVER;
      }
      settle();
      check_accepted(30.);
      check(runtime::monitor_snapshot.monitor.summary.fg == "3x",
            "two physical I submissions and one B reach the production F11 multiplier");
      check(runtime::monitor_snapshot.monitor.fg_pacing_owner == backend::PacingOwner::NVIDIA_DRIVER,
            "F11 projects the current Intel window's submitted pacing owner");
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        runtime::present_streams.at(owner_key).temporal_xefg_ui->pacing_owner = backend::PacingOwner::UNCONFIRMED;
      }
      settle();
      check(runtime::monitor_snapshot.monitor.fg_pacing_owner == backend::PacingOwner::UNCONFIRMED,
            "a reset removes the old driver label on the next F11 draw");

      ++calls.generation;
      calls.physical_rate = {};
      publish_batch(1, 0, false);
      settle();
      check(runtime::monitor_snapshot.monitor.summary.fps.empty()
                && runtime::monitor_snapshot.monitor.summary.fg == ui::Tr("Pending confirmation")
                && runtime::monitor_snapshot.monitor.fg_pacing_owner == backend::PacingOwner::UNCONFIRMED,
            "the same output view cannot keep the prior buffer generation's headline or multiplier");
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        runtime::present_streams.at(owner_key).temporal_xefg_ui->pacing_owner = backend::PacingOwner::NEXUS;
      }
      publish_groups(3);
      settle();
      check_accepted(40.);
      check(runtime::monitor_snapshot.monitor.summary.fg == "4x"
                && runtime::monitor_snapshot.monitor.fg_pacing_owner == backend::PacingOwner::NEXUS,
            "a matching Nexus submission supplies the 4x F11 pacing owner");

      const auto set_dynamic_receipt = [&](backend::standalone_xefg::DynamicStatus receipt) {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& observed = *runtime::present_streams.at(owner_key).temporal_xefg_ui;
        observed.pacing_owner = backend::PacingOwner::NVIDIA_DRIVER;
        observed.dynamic = receipt;
      };
      const auto saved_dynamic_xefg = runtime::independent_xefg_dynamic.exchange(1);
      set_dynamic_receipt({.intent = 5, .desired = 2, .last_confirmed = 4});
      settle();
      check(runtime::monitor_snapshot.monitor.summary.fg == ui::Tr("Pending confirmation")
                && runtime::monitor_snapshot.monitor.fg_pacing_owner == backend::PacingOwner::UNCONFIRMED,
            "F11 does not use the saved 4x or its retained global owner on a new Auto-2x intent");
      set_dynamic_receipt({.intent = 5, .source_epoch = 1, .source_sequence = 8, .desired = 2,
          .last_confirmed = 4, .multiplier_seen = 2, .accepted_mask = 1,
          .delivery = backend::standalone_xefg::DynamicDelivery::BASE_ONLY});
      settle();
      check(runtime::monitor_snapshot.monitor.summary.fg == ui::Tr("Base frames only")
                && runtime::monitor_snapshot.monitor.fg_pacing_owner == backend::PacingOwner::UNCONFIRMED,
            "F11 reports the newly accepted B separately until its selected multiplier has its own I");
      set_dynamic_receipt({.intent = 5, .source_epoch = 1, .source_sequence = 9, .desired = 2,
          .applied = 2, .last_confirmed = 2, .multiplier_seen = 2, .accepted_mask = 3,
          .delivery = backend::standalone_xefg::DynamicDelivery::CONFIRMED,
          .first_owner = backend::PacingOwner::NEXUS});
      std::this_thread::sleep_for(std::chrono::nanoseconds(runtime::kIndependentHeadlineRefreshNs));
      settle();
      check(runtime::monitor_snapshot.monitor.summary.fg == "2x"
                && runtime::monitor_snapshot.monitor.output_rates.accepted_multiplier == 0.
                && runtime::monitor_snapshot.monitor.fg_pacing_owner == backend::PacingOwner::NEXUS,
            "F11 uses the current paired physical receipt and matching pacing owner, not the older 4x rate");
      set_dynamic_receipt({.intent = 6, .source_epoch = 1, .source_sequence = 10, .desired = 3,
          .applied = 3, .last_confirmed = 3, .multiplier_seen = 3, .accepted_mask = 1, .streamline_presented = 3,
          .delivery = backend::standalone_xefg::DynamicDelivery::CONFIRMED,
          .first_owner = backend::PacingOwner::STREAMLINE});
      std::this_thread::sleep_for(std::chrono::nanoseconds(runtime::kIndependentHeadlineRefreshNs));
      settle();
      check(runtime::monitor_snapshot.monitor.summary.fg == "3x"
                && !runtime::monitor_snapshot.monitor.output_rates.xefg_base_only
                && runtime::monitor_snapshot.monitor.fg_pacing_owner == backend::PacingOwner::STREAMLINE,
            "F11 accepts an Auto SL group with one actual Nexus physical call");
      const auto set_live_group = [&](bool enabled, uint32_t delivered) {
        {
          renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
          auto& observed = *runtime::present_streams.at(owner_key).temporal_xefg_ui;
          observed.live_rate = enabled;
          observed.delivered_multiplier = delivered;
        }
        std::this_thread::sleep_for(std::chrono::nanoseconds(runtime::kIndependentHeadlineRefreshNs));
        settle();
      };
      set_dynamic_receipt({.intent = 7, .source_epoch = 1, .source_sequence = 11, .desired = 6,
          .applied = 6, .last_confirmed = 6, .multiplier_seen = 6, .accepted_mask = 3,
          .delivery = backend::standalone_xefg::DynamicDelivery::CONFIRMED,
          .first_owner = backend::PacingOwner::NEXUS});
      set_live_group(true, 0);
      check(runtime::monitor_snapshot.monitor.summary.fg == ui::Tr("Pending confirmation")
                && runtime::monitor_snapshot.monitor.fg_pacing_owner == backend::PacingOwner::UNCONFIRMED,
            "Auto can learn from B and I1 but F11 waits for all five generated phases before displaying 6x");
      set_live_group(true, 6);
      check(runtime::monitor_snapshot.monitor.summary.fg == "6x",
            "F11 displays a complete 6x group rather than a rolling average");
      runtime::independent_xefg_dynamic.store(0);
      set_live_group(true, 1);
      check(runtime::monitor_snapshot.monitor.summary.fg == ui::Tr("Base frames only"),
            "fixed XeFG uses the same group receipt and labels transition bases explicitly");
      runtime::independent_xefg_dynamic.store(saved_dynamic_xefg);
      set_dynamic_receipt({});
      set_live_group(false, 0);
      publish_groups(3);
      settle();
      check(runtime::monitor_snapshot.monitor.summary.fg == "4x",
            "a fresh complete group restores the normal fixed XeFG readout");
      std::puts("PASS F11 XeFG Auto pending, base-only and physical confirmation");

      constexpr uintptr_t other_window = 0xF11203;
      constexpr uintptr_t other_native = 0xF11204;
      const std::array<uintptr_t, 1> primary_buffer{fg_runtime->buffers[0].handle};
      constexpr std::array<uintptr_t, 1> unrelated_buffer{0xF11205};
      fixture_rate::RegisterPresentOutput(other_window, routed.device, fg_runtime->output.swapchain, unrelated_buffer);
      check(!fixture_rate::FindPresentColorOwnerForRoute(routed)
                && runtime::MatchRuntimePresentOwner(&*fg_runtime).owner == fg_runtime->output,
            "two registrations can resolve to one SDK view while the current HUD backbuffer identifies just one");
      settle();
      check_accepted(40.);
      fixture_rate::RegisterPresentOutput(other_window, routed.device, fg_runtime->output.swapchain, primary_buffer);
      settle();
      check(!runtime::monitor_snapshot.monitor.output_rates.accepted_output_owner,
            "an ambiguous HUD backbuffer cannot borrow the last independent output sampler");
      // Unlink the secondary registration so its teardown leaves the primary SDK view in place.
      fixture_rate::RegisterPresentOutput(other_window, routed.device, other_native, unrelated_buffer);
      fixture_rate::DestroyPresentOutput(other_window);
      settle();
      check_accepted(40.);

      const auto replacement_view = fixture_rate::RegisterXeFGOutput(routed.swapchain, routed.device, routed.view,
          fg_runtime->output.swapchain);
      settle();
      check(replacement_view != routed && !runtime::monitor_snapshot.monitor.output_rates.accepted_output_owner,
            "reusing an SDK view address cannot read results from its retired generation");
      fixture_rate::ReleaseXeFGOutput(replacement_view);
      const std::array<uintptr_t, 1> other_buffer{fg_runtime->buffers[1].handle};
      fixture_rate::RegisterPresentOutput(fg_runtime->output.swapchain, fg_runtime->output.device,
          fg_runtime->output.swapchain, primary_buffer);
      fixture_rate::RegisterPresentOutput(other_window, fg_runtime->output.device, other_native, other_buffer);
      settle();
      check(!runtime::monitor_snapshot.monitor.output_rates.accepted_output_owner,
            "the new application registration cannot read the retired SDK view's counts");
      fg_runtime->current_buffer = 1;
      settle();
      check(!runtime::monitor_snapshot.monitor.output_rates.accepted_output_owner
                && runtime::monitor_snapshot.monitor.summary.fg == ui::Tr("Pending confirmation")
                && !runtime::monitor_snapshot.monitor.fg_pacing_owner && calls.mismatches == 0,
            "a same-device window cannot borrow an independent rate or pacing label");
      fg_runtime->current_buffer = 0;
      fixture_rate::DestroyPresentOutput(other_window);
      std::puts("PASS F11 independent output counts and application/SDK identity");

      const auto vfg_output = runtime::MatchRuntimeOutput(&*fg_runtime);
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& stream = runtime::present_streams.at(owner_key);
        stream.application_output = vfg_output;
        stream.temporal_fg_ui.owner = fg_panel::Owner::NEXUS_VFG;
        stream.temporal_fg_ui.installed_engine = fg_panel::Engine::NVIDIA_VFG;
      }
      ++calls.generation;
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        runtime::present_streams.at(owner_key).temporal_vfg_source.buffer_generation = calls.generation;
      }
      calls.physical_rate = {};
      publish_groups(1);
      const backend::VfgStatusDxgi vfg{.availability = backend::VfgAvailability::READY, .multiplier = 3,
                                      .generation = 1, .generated_presents = 7};
      const backend::VfgPacingDxgi vfg_pacing{.generation = vfg.generation, .owner = backend::PacingOwner::NEXUS};
      runtime::PublishIndependentWindowFrame(reinterpret_cast<uintptr_t>(calls.frontend), calls.generation,
          {.result = backend::WindowResult::WARMING}, S_OK, {}, 0., -1, 0, nullptr, &vfg, nullptr, nullptr, &vfg_pacing);
      settle();
      check_accepted(20.);
      check(runtime::monitor_snapshot.monitor.summary.fg == "3x"
                && runtime::monitor_snapshot.monitor.output_rates.accepted_multiplier == 0.,
            "the F11 overlay keeps the applied 3x mode and the lower physical output rate separate");
      const auto* vfg_monitor = ImGui::FindWindowByName("###nr_runtime_monitor");
      check(vfg_monitor != nullptr && std::ranges::any_of(rendered_text, [&](const auto& text) {
        return text.window == vfg_monitor && text.text == ui::Tr("Nexus pacing");
      }), "passive F11 shows Nexus pacing alongside the applied VFG multiplier");
      check(vfg_monitor != nullptr && std::ranges::any_of(rendered_text, [&](const auto& text) {
        return text.window == vfg_monitor && text.text == ui::Tr("FG");
      }), "the Frame Generation card keeps its own title");

      const fg_panel::DlssMfgChoice mfg_vfg{fg_panel::kDlssMfgVfgModel, 5u};
      const auto saved_mfg = runtime::dlss_mfg_startup.exchange(mfg_vfg);
      const auto saved_dynamic_vfg = runtime::independent_vfg_dynamic.exchange(1);
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& active = runtime::present_streams.at(owner_key).temporal_fg_ui;
        active.owner = fg_panel::Owner::NEXUS_DLSS_MFG;
        active.installed_engine = fg_panel::Engine::NVIDIA_DLSS_MFG;
        active.dlss = mfg_vfg;
      }
      const auto publish_vfg_group = [&](uint64_t generation) {
        const backend::VfgPacingDxgi pacing{.generation = generation, .owner = backend::PacingOwner::STREAMLINE};
        runtime::PublishIndependentWindowFrame(reinterpret_cast<uintptr_t>(calls.frontend), calls.generation,
            {.result = backend::WindowResult::WARMING}, S_OK, {}, 0., -1, 0, nullptr, &vfg, nullptr, nullptr, &pacing);
        settle();
      };
      publish_vfg_group(vfg.generation + 1);
      check(runtime::monitor_snapshot.monitor.summary.fg == ui::Tr("Pending confirmation")
                && runtime::monitor_snapshot.monitor.fg_pacing_owner == backend::PacingOwner::UNCONFIRMED,
            "a stale Streamline group cannot confirm VFG from its cumulative counter");
      publish_vfg_group(vfg.generation);
      check(runtime::monitor_snapshot.monitor.summary.fg == "3x"
                && runtime::monitor_snapshot.monitor.output_rates.vfg_applied_multiplier == 3u
                && runtime::monitor_snapshot.monitor.fg_pacing_owner == backend::PacingOwner::STREAMLINE,
            "F11 uses the current VFG group even with a different DLSS MFG request and standalone Dynamic enabled");
      runtime::independent_vfg_dynamic.store(saved_dynamic_vfg);
      runtime::dlss_mfg_startup.store(saved_mfg);

      runtime::monitor_requested = saved_monitor_requested;
      independent_hud_fixture = saved_hud_fixture;
      runtime::ui_runtime_monitor_state = saved_monitor_state;
      runtime::ui_monitor_view = saved_monitor_view;
      runtime::ui_menu_page = saved_page;
      fg_runtime->window = saved_window;
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        auto& stream = runtime::present_streams.at(owner_key);
        stream.temporal_fg_ui = saved_owner;
        stream.temporal_fg_cadence.application_generation = saved_generation;
        stream.temporal_xefg_ui = std::move(saved_diagnostics);
        stream.temporal_vfg_status.reset();
        stream.temporal_vfg_source = saved_vfg_source;
        stream.temporal_vfg_pacing = saved_vfg_pacing;
        stream.temporal_fg_status = saved_fg_status;
        stream.temporal_fg_status_ns = saved_fg_status_ns;
      }
      {
        std::unique_lock lock(temporal_client::modules.mutex);
        temporal_client::modules.current = std::move(saved_module);
      }
    }
    if (scenario.action.starts_with("slot-") || scenario.action == "official-context") {
      profile::state = profile_state_before;
      profile::active = -1;
      profile::observed_snapshot = profile::Snapshot();
    }
    monitor_fixture = nullptr;
    update_fixture = nullptr;
    hud_fixture = false;
    independent_hud_fixture = false;
    overlay_runtime_fixture = nullptr;
    if (amd_flow_snapshot) {
      std::unique_lock lock(temporal_client::modules.mutex);
      temporal_client::modules.current = std::move(saved_amd_flow_module);
    }
    if (fg_runtime) {
      check(wait_for_fg_disk(), "settle the settings reader before restoring snapshot inputs");
      {
        renodx::addons::dlss5::RuntimeLock lock(runtime::runtime_mutex);
        runtime::present_streams.erase(reinterpret_cast<const void*>(fg_runtime->output.swapchain));
      }
      if (fg_panel_snapshot) {
        const auto& multiplier = runtime::kSetXeFGInterpolations;
        const auto& high_multiplier_pacing = runtime::kSetXeFGHighMultiplierPacing;
        multiplier.Store(saved_xefg_multiplier);
        check(WritePrivateProfileStringA(runtime::kConfigSection, multiplier.key,
                  saved_xefg_multiplier_ini ? saved_xefg_multiplier_ini->c_str() : nullptr, ".\\ReShade.ini") != FALSE,
              "restored the original multiplier preference in the isolated INI");
        high_multiplier_pacing.Store(saved_xefg_high_multiplier_pacing);
        check(WritePrivateProfileStringA(runtime::kConfigSection, high_multiplier_pacing.key,
                  saved_xefg_high_multiplier_pacing_ini ? saved_xefg_high_multiplier_pacing_ini->c_str() : nullptr,
                  ".\\ReShade.ini") != FALSE, "restored the original high-multiplier pacing preference in the isolated INI");
      }
      for (size_t index = 0; index < fg_setting_count; ++index) {
        const auto* setting = fg_settings[index];
        setting->Store(saved_fg_settings[index]);
        const auto& value = saved_fg_ini[index];
        check(WritePrivateProfileStringA(runtime::kConfigSection, setting->key,
                  value[0] != 0 ? value.data() : nullptr, ".\\ReShade.ini") != FALSE,
              "restored old setting in the isolated fixture configuration");
      }
      std::unique_lock lock(runtime::independent_fg_saved.mutex);
      runtime::independent_fg_saved.values = saved_fg_confirmation;
      runtime::independent_fg_saved.parameters = saved_fg_parameters;
      runtime::independent_fg_saved.expected = saved_fg_disk_expected;
      runtime::independent_fg_saved.initial_disk_observed = saved_fg_disk_observed;
      runtime::independent_fg_saved.next_disk_check_ns.store(saved_fg_disk_check_ns);
      ++runtime::independent_fg_saved.revision;
    }
    runtime::monitor_requested = false;
    runtime::monitor_keep_visible = true;
    runtime::hud_enabled = true;
    runtime::hud_overlay_open = false;
    runtime::profile_feedback_until_ns = 0;
    runtime::stage_edit::pending = false;
    runtime::ui_runtime_monitor_state.open = false;
    if (scenario.action.starts_with("r2-") || scenario.action == "r3-fixed-scale") {
      runtime::nr_follow_input_res = false;
      runtime::nr_resolution_scale = 1.f;
    }
    if (scenario.action == "custom-slot-create") {
      click(find("cancel_create_slot"));
      check(!profile::state.slots[3].populated, "creation snapshot must not populate the slot");
    } else if (resolution_confirmation) {
      const auto unchanged = profile::Snapshot();
      click(find("cancel_resolution_change"));
      check(!runtime::resolution_edit::pending && profile::Snapshot() == unchanged,
            "real resolution Cancel leaves every setting unchanged");
      runtime::native_fg_owns = false;
      runtime::native_fg_declaration = runtime::NativeFgDeclaration::kOff;
      runtime::native_fg_public_off = true;
    } else if (scenario.action == "restore-all-confirmation") {
      click(find("cancel_page_reset"));
    } else if (scenario.action == "issue-report-description") {
      runtime::CloseIssueReport();
      check(runtime::issue_report::step.load() == runtime::issue_report::Step::kClosed
                && !runtime::issue_report::worker_active.load(), "report description did not close without a worker");
    }
    if (!ImGui::GetCurrentContext()->OpenPopupStack.empty()) ImGui::ClosePopupToLevel(0, true);
    for (const auto& [setting, value] : round_seven_restore) setting->Store(value);
    if (sr_snapshot) {
      renodx::addons::dlss5::sr::Forget(renodx::addons::dlss5::sr::Snapshot());
    }
    if (video_sr_snapshot) {
      runtime::vulkan_present_seen = saved_vulkan_present;
      runtime::temporal_vulkan_present_ready = saved_vulkan_ready;
      std::unique_lock lock(video::output.mutex);
      video::output.latest = saved_video;
    }
    if (sr_snapshot || video_sr_snapshot) {
      for (const auto* setting : runtime::kDlssSrSettings) {
        setting->Persist();
      }
    }
    runtime::nr_adaptive_enabled = saved_adaptive_enabled;
    runtime::nr_adaptive_target_fps = saved_adaptive_target;
    runtime::nr_adaptive_min_scale = saved_adaptive_minimum;
    runtime::nr_adaptive_selected_levels = saved_adaptive_levels;
    runtime::nr_adaptive_limited_residency = saved_adaptive_limited;
    runtime::adaptive_feature_mode = saved_adaptive_strategy;
    if (motion_snapshot) {
      runtime::control_mask_motion_enabled = saved_motion_enabled;
      runtime::control_mask_motion_start = saved_motion_start;
      runtime::control_mask_motion_end = saved_motion_end;
    }
  }
  drain_workers();
  clipboard_fixture::Empty();
  check(registry["captures"].size() == registry["expected"].size(), "snapshot registry incomplete");
  if (std::getenv("NR_NEXUS_TEST_CAPTURE_FAILURE") != nullptr) check(false, "controlled snapshot capture failure");
  registry["complete"] = true;
  std::ofstream manifest("captures.json");
  manifest << registry.dump(2) << '\n';
  manifest.close();
  check(static_cast<bool>(manifest), "snapshot registry write failed");
  std::printf("UI snapshots=%zu checks=%u shared_atlases=%u; synthetic real-production ImGui fixture\n",
              registry["captures"].size(), checks, atlas_count);
  ImGui::DestroyContext();
  return 0;
}
