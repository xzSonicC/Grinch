// Loader UI: GRINCH mode picker + a single animated Inject button.
// Drawn by the UI thread; the worker thread (main.cpp) reports progress via
// setStatus/phase. Everything UI-visible is safe to touch from either thread.
#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

namespace grinch::loader {

enum class Mode { Internal, External };
enum class Phase { Idle, Working, Success, Failed };

struct UiState {
  Mode mode = Mode::Internal;              // UI thread only
  bool startRequested = false;              // UI thread only
  std::atomic<Phase> phase{Phase::Idle};
  std::atomic<bool> requestQuit{false};   // set by the UI after the success fade
  std::atomic<uint64_t> successAtMs{0};  // for the check-mark + fade timing
  std::atomic<uint64_t> workStartMs{0};  // when INJECT was pressed (loading bar)
  std::atomic<unsigned long> targetPid{0}; // Minecraft process the user picked (0 = auto)

  // Written by the worker and read by the UI.
  void setStatus(const std::string& s) {
    std::lock_guard<std::mutex> lk(mtx);
    status = s;
  }
  std::string statusText() const {
    std::lock_guard<std::mutex> lk(mtx);
    return status;
  }

private:
  mutable std::mutex mtx;
  std::string status;
};

extern UiState g_ui;

// Load fonts + style (call once, right after ImGui::CreateContext and BEFORE
// the backend Init so the atlas builds with the fonts in place).
void uiInitFonts();

// Between ImGui::NewFrame() and ImGui::Render().
void uiRender();

} // namespace grinch::loader
