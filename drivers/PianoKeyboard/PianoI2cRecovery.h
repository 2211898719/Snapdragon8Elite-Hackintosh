// SPDX-License-Identifier: BSD-2-Clause-Patent
// Bounded I2C transfer retry and self-recovery state machine for PianoKeyboard.
// Clean-room implementation; zero kernel headers, zero I/O, host-tested under ASan/UBSan.
#ifndef PIANO_KEYBOARD_I2C_RECOVERY_H
#define PIANO_KEYBOARD_I2C_RECOVERY_H
#include <stdint.h>

namespace pianokeyboard {

class I2cRecovery {
 public:
  struct Config {
    uint32_t maxTransferRetries = 2u;
    uint32_t softResetStreak = 8u;
    uint32_t hardResetStreak = 20u;
    uint32_t softCooldownMs = 2000u;
    uint32_t maxHardRecoveries = 3u;
    uint32_t backoffBaseMs = 500u;
    uint32_t backoffMaxMs = 10000u;
    uint32_t healthyClearMs = 30000u;
  };
  enum class Action : uint8_t { none, sleepNudge, hardReload, quiesced };

  I2cRecovery() = default;
  explicit I2cRecovery(const Config &c) : cfg_(c) {}
  void configure(const Config &c) { cfg_ = c; }
  const Config &config() const { return cfg_; }

  void onHealthy(uint64_t nowMs)
  {
    streak_ = 0u;
    if (quiesced_) quiesced_ = false;
    if (!healthySinceMs_) healthySinceMs_ = nowMs;
    if (hardRecoveries_ && nowMs >= healthySinceMs_ && (nowMs - healthySinceMs_) >= cfg_.healthyClearMs)
      hardRecoveries_ = 0u;
  }

  // Called on cover open or wake/unblank so a quiesced controller can retry safely.
  void onWakeOrCoverEdge(bool clearHardCap)
  {
    streak_ = 0u;
    quiesced_ = false;
    healthySinceMs_ = 0u;
    nextSoftMs_ = 0u;
    nextHardMs_ = 0u;
    if (clearHardCap) hardRecoveries_ = 0u;
  }

  void noteRetry() { ++retries_; }

  Action onFailure(uint64_t nowMs, bool allowHardwareRecovery)
  {
    ++totalFailures_;
    ++streak_;
    healthySinceMs_ = 0u;
    if (quiesced_) return Action::quiesced;
    if (!allowHardwareRecovery) return Action::none;
    if (streak_ >= cfg_.hardResetStreak) {
      if (hardRecoveries_ >= cfg_.maxHardRecoveries) {
        quiesced_ = true;
        ++quiesces_;
        return Action::quiesced;
      }
      if (nowMs >= nextHardMs_) return Action::hardReload;
      return Action::none;
    }
    if (streak_ >= cfg_.softResetStreak && nowMs >= nextSoftMs_) {
      nextSoftMs_ = nowMs + cfg_.softCooldownMs;
      ++softResets_;
      return Action::sleepNudge;
    }
    return Action::none;
  }

  void recordHardAttempt(uint64_t nowMs, bool ok)
  {
    ++hardRecoveries_;
    ++hardResets_;
    const unsigned shift = hardRecoveries_ <= 1u ? 0u : (hardRecoveries_ == 2u ? 2u : 5u);
    uint64_t waitMs = uint64_t(cfg_.backoffBaseMs) << shift;
    if (waitMs > cfg_.backoffMaxMs) waitMs = cfg_.backoffMaxMs;
    nextHardMs_ = nowMs + waitMs;
    if (ok) {
      streak_ = 0u;
    } else if (hardRecoveries_ >= cfg_.maxHardRecoveries) {
      quiesced_ = true;
      ++quiesces_;
    }
  }

  bool isQuiesced() const { return quiesced_; }
  uint32_t streak() const { return streak_; }
  uint32_t retries() const { return retries_; }
  uint32_t softResets() const { return softResets_; }
  uint32_t hardResets() const { return hardResets_; }
  uint32_t hardRecoveries() const { return hardRecoveries_; }
  uint32_t quiesces() const { return quiesces_; }
  uint32_t totalFailures() const { return totalFailures_; }

 private:
  Config cfg_{};
  uint64_t healthySinceMs_ = 0, nextSoftMs_ = 0, nextHardMs_ = 0;
  uint32_t streak_ = 0, hardRecoveries_ = 0;
  uint32_t retries_ = 0, softResets_ = 0, hardResets_ = 0, quiesces_ = 0, totalFailures_ = 0;
  bool quiesced_ = false;
};

}  // namespace pianokeyboard
#endif
