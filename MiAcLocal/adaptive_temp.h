#pragma once

#include <Arduino.h>
#include <time.h>
#include "config.h"
#include "settings_store.h"
#include "ac_device.h"
#include "thermostat.h"
#include "event_log.h"

enum class AdaptiveSource : uint8_t {
  NONE = 0,
  APP_TIMER,
  SCHEDULE
};

enum class AdaptivePhase : uint8_t {
  IDLE = 0,
  WAITING_SWITCH,
  WAITING_SAFE_FAN,
  DONE_FAN,
  WAITING_SAFE_OFF,
  AUTO_OFF_1H,
  TIMER_ONLY
};

// Coordinates the Web App Off-Timer and Adaptive Temperature:
// - App Off-Timer (1..12h, highest priority): switches AC to manual FAN for the
//   final 1 hour (when adaptive is ON and timer >= 2h), then turns AC OFF at 0s.
//   If set to 1h, adaptive is auto-disabled for this session.
// - Schedule (local time +7 via NTP): switches AC to manual FAN 1 hour before
//   the target hour and keeps FAN running (does not turn AC OFF).
class AdaptiveTemp {
public:
  void begin(AppSettings& cfg, SettingsStore& store, AcDevice& ac, Thermostat& thermostat, EventLog& log);
  void update(time_t nowEpoch);

  void setConfig(bool enabled, int targetHour, int targetMin);
  bool setOffTimerHours(int hours);

  AdaptiveSource source() const { return _source; }
  AdaptivePhase phase() const { return _phase; }
  String sourceName() const;
  String phaseName() const;

  bool hasOffTimer() const { return _offTimerActive; }
  int offTimerInitialHours() const { return _offTimerInitialHours; }
  uint32_t remainingToSwitchSec() const { return _remainingToSwitchSec; }
  uint32_t remainingToOffSec() const { return _remainingToOffSec; }
  uint32_t safeWaitSec() const { return _safeWaitSec; }
  String switchAtText() const { return _switchAtText; }
  String offAtText() const { return _offAtText; }

private:
  void resetSession();
  void resetScheduleState();
  static String formatHm(int hour, int min);
  static String formatEpochHm(time_t epoch);

  AppSettings* _cfg = nullptr;
  SettingsStore* _store = nullptr;
  AcDevice* _ac = nullptr;
  Thermostat* _thermostat = nullptr;
  EventLog* _log = nullptr;

  AdaptiveSource _source = AdaptiveSource::NONE;
  AdaptivePhase _phase = AdaptivePhase::IDLE;
  uint32_t _remainingToSwitchSec = 0;
  uint32_t _remainingToOffSec = 0;
  uint32_t _safeWaitSec = 0;
  String _switchAtText = "--:--";
  String _offAtText = "--:--";

  // App Off-Timer runtime state (RAM-only, cleared when AC powers OFF)
  bool _offTimerActive = false;
  int _offTimerInitialHours = 0;
  uint32_t _offStartMs = 0;
  uint32_t _offDurationMs = 0;
  uint32_t _lastPowerOffAttemptMs = 0;

  // Per-session guards
  bool _doneThisSession = false;
  bool _autoOff1h = false;
  time_t _scheduleTargetEpoch = 0;
};
