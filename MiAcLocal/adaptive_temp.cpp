#include "adaptive_temp.h"
#include <time.h>
#include <stdio.h>

void AdaptiveTemp::begin(AppSettings& cfg, SettingsStore& store, AcDevice& ac, Thermostat& thermostat, EventLog& log) {
  _cfg = &cfg;
  _store = &store;
  _ac = &ac;
  _thermostat = &thermostat;
  _log = &log;
  resetSession();
}

void AdaptiveTemp::resetSession() {
  _source = AdaptiveSource::NONE;
  _phase = AdaptivePhase::IDLE;
  _remainingToSwitchSec = 0;
  _remainingToOffSec = 0;
  _safeWaitSec = 0;
  _switchAtText = "--:--";
  _offAtText = "--:--";
  _offTimerActive = false;
  _offTimerInitialHours = 0;
  _offStartMs = 0;
  _offDurationMs = 0;
  _lastPowerOffAttemptMs = 0;
  _doneThisSession = false;
  _autoOff1h = false;
  _scheduleTargetEpoch = 0;
}

void AdaptiveTemp::resetScheduleState() {
  _scheduleTargetEpoch = 0;
  if (!_offTimerActive) {
    _doneThisSession = false;
    _autoOff1h = false;
  }
}

String AdaptiveTemp::formatHm(int hour, int min) {
  char buf[8];
  snprintf(buf, sizeof(buf), "%02d:%02d", hour, min);
  return String(buf);
}

String AdaptiveTemp::formatEpochHm(time_t epoch) {
  struct tm tmVal;
  localtime_r(&epoch, &tmVal);
  return formatHm(tmVal.tm_hour, tmVal.tm_min);
}

String AdaptiveTemp::sourceName() const {
  switch (_source) {
    case AdaptiveSource::APP_TIMER: return "app_timer";
    case AdaptiveSource::SCHEDULE:  return "schedule";
    default:                        return "none";
  }
}

String AdaptiveTemp::phaseName() const {
  switch (_phase) {
    case AdaptivePhase::WAITING_SWITCH:   return "waiting_switch";
    case AdaptivePhase::WAITING_SAFE_FAN: return "waiting_safe_fan";
    case AdaptivePhase::DONE_FAN:         return "done_fan";
    case AdaptivePhase::WAITING_SAFE_OFF: return "waiting_safe_off";
    case AdaptivePhase::AUTO_OFF_1H:      return "auto_off_1h";
    case AdaptivePhase::TIMER_ONLY:       return "timer_only";
    default:                              return "idle";
  }
}

void AdaptiveTemp::setConfig(bool enabled, int targetHour, int targetMin) {
  int h = (targetHour >= 0 && targetHour <= 23) ? targetHour : DEFAULT_ADAPTIVE_HOUR;
  int m = (targetMin >= 0 && targetMin <= 59) ? targetMin : DEFAULT_ADAPTIVE_MIN;
  bool changed = (_cfg->adaptiveEnabled != enabled) ||
                 (_cfg->adaptiveTargetHour != h) ||
                 (_cfg->adaptiveTargetMin != m);
  _cfg->adaptiveEnabled = enabled;
  _cfg->adaptiveTargetHour = h;
  _cfg->adaptiveTargetMin = m;
  _store->saveApp(*_cfg);
  if (changed) {
    resetScheduleState();
    if (_offTimerActive) {
      _autoOff1h = (_offTimerInitialHours <= 1);
      if (!enabled) {
        _doneThisSession = false;
      }
    }
    _log->add(String("Adaptive temp ") + (enabled ? "ON" : "OFF") + " (schedule " + formatHm(h, m) + ")");
  }
}

bool AdaptiveTemp::setOffTimerHours(int hours) {
  if (hours == 0) {
    if (_offTimerActive) {
      _offTimerActive = false;
      _offTimerInitialHours = 0;
      _offStartMs = 0;
      _offDurationMs = 0;
      _lastPowerOffAttemptMs = 0;
      _doneThisSession = false;
      _autoOff1h = false;
      _scheduleTargetEpoch = 0;
      _log->add("App off-timer cancelled");
    }
    return true;
  }

  if (hours < OFF_TIMER_MIN_HOURS || hours > OFF_TIMER_MAX_HOURS) {
    return false;
  }

  const AcState& st = _ac->state();
  if (!st.online || !st.power) {
    return false;
  }

  _offTimerActive = true;
  _offTimerInitialHours = hours;
  _offStartMs = millis();
  _offDurationMs = static_cast<uint32_t>(hours) * 3600000UL;
  _lastPowerOffAttemptMs = 0;
  _doneThisSession = false;
  _autoOff1h = (hours <= 1);
  _scheduleTargetEpoch = 0;

  if (_autoOff1h && _cfg->adaptiveEnabled) {
    _log->add("App off-timer set to 1h (adaptive auto-disabled for session)");
  } else {
    _log->add("App off-timer set to " + String(hours) + "h");
  }
  return true;
}

void AdaptiveTemp::update(time_t nowEpoch) {
  const AcState& st = _ac->state();

  // Pause evaluation on temporary offline without wiping active off-timer
  if (!st.online) {
    _phase = AdaptivePhase::IDLE;
    _safeWaitSec = 0;
    return;
  }

  // AC powered OFF: cancel active off-timer and reset session guards
  if (!st.power) {
    if (_offTimerActive || _doneThisSession || _autoOff1h || _scheduleTargetEpoch != 0) {
      resetSession();
    } else {
      _source = AdaptiveSource::NONE;
      _phase = AdaptivePhase::IDLE;
      _remainingToSwitchSec = 0;
      _remainingToOffSec = 0;
      _safeWaitSec = 0;
      _switchAtText = "--:--";
      _offAtText = "--:--";
    }
    return;
  }

  const uint32_t nowMs = millis();

  // Priority 1: App Off-Timer (1..12h)
  if (_offTimerActive) {
    _source = AdaptiveSource::APP_TIMER;
    uint32_t elapsedMs = nowMs - _offStartMs;
    uint32_t remMs = (elapsedMs < _offDurationMs) ? (_offDurationMs - elapsedMs) : 0;
    _remainingToOffSec = (remMs == 0) ? 0 : ((remMs + 999UL) / 1000UL);

    if (nowEpoch >= 1700000000) {
      time_t offEpoch = nowEpoch + static_cast<time_t>(_remainingToOffSec);
      _offAtText = formatEpochHm(offEpoch);
      if (_offTimerInitialHours >= 2) {
        _switchAtText = formatEpochHm(offEpoch - static_cast<time_t>(ADAPTIVE_LEAD_TIME_SEC));
      } else {
        _switchAtText = "--:--";
      }
    } else {
      _offAtText = "--:--";
      _switchAtText = "--:--";
    }

    // Timer expired: power OFF AC once compressor run lock is safe
    if (_remainingToOffSec == 0) {
      _remainingToSwitchSec = 0;
      if (_thermostat->isCompressorRunSafe()) {
        if (_lastPowerOffAttemptMs == 0 || (nowMs - _lastPowerOffAttemptMs) >= ADAPTIVE_POWER_OFF_RETRY_MS) {
          _lastPowerOffAttemptMs = nowMs;
          if (_ac->setPower(false)) {
            _thermostat->notifyWebPowerChanged(false);
            _log->add("App off-timer expired: AC powered OFF");
            resetSession();
          }
        }
      } else {
        _phase = AdaptivePhase::WAITING_SAFE_OFF;
        _safeWaitSec = _thermostat->runLockRemainingSec();
      }
      return;
    }

    // Timer still counting down
    if (!_cfg->adaptiveEnabled) {
      _phase = AdaptivePhase::TIMER_ONLY;
      _remainingToSwitchSec = 0;
      _safeWaitSec = 0;
      return;
    }

    if (_autoOff1h || _offTimerInitialHours <= 1) {
      _phase = AdaptivePhase::AUTO_OFF_1H;
      _remainingToSwitchSec = 0;
      _safeWaitSec = 0;
      return;
    }

    _remainingToSwitchSec = (_remainingToOffSec > ADAPTIVE_LEAD_TIME_SEC)
                                ? (_remainingToOffSec - ADAPTIVE_LEAD_TIME_SEC)
                                : 0;

    if (_doneThisSession) {
      _phase = AdaptivePhase::DONE_FAN;
      _safeWaitSec = 0;
      return;
    }

    if (_remainingToSwitchSec == 0) {
      if (_thermostat->isCompressorRunSafe()) {
        if (_thermostat->switchToManualFanByAdaptive()) {
          _doneThisSession = true;
          _phase = AdaptivePhase::DONE_FAN;
          _safeWaitSec = 0;
        }
      } else {
        _phase = AdaptivePhase::WAITING_SAFE_FAN;
        _safeWaitSec = _thermostat->runLockRemainingSec();
      }
    } else {
      _phase = AdaptivePhase::WAITING_SWITCH;
      _safeWaitSec = 0;
    }
    return;
  }

  // Priority 2: Local Schedule (+7 via NTP) — keeps FAN running, never turns AC OFF
  if (!_cfg->adaptiveEnabled) {
    _source = AdaptiveSource::NONE;
    _phase = AdaptivePhase::IDLE;
    _remainingToSwitchSec = 0;
    _remainingToOffSec = 0;
    _safeWaitSec = 0;
    _switchAtText = "--:--";
    _offAtText = "--:--";
    resetScheduleState();
    return;
  }

  if (nowEpoch < 1700000000) {
    _source = AdaptiveSource::NONE;
    _phase = AdaptivePhase::IDLE;
    _remainingToSwitchSec = 0;
    _remainingToOffSec = 0;
    _safeWaitSec = 0;
    return;
  }

  _source = AdaptiveSource::SCHEDULE;
  _offAtText = formatHm(_cfg->adaptiveTargetHour, _cfg->adaptiveTargetMin);
  _switchAtText = formatHm((_cfg->adaptiveTargetHour + 23) % 24, _cfg->adaptiveTargetMin);

  if (_scheduleTargetEpoch == 0) {
    struct tm tmNow;
    localtime_r(&nowEpoch, &tmNow);
    struct tm tmTarget = tmNow;
    tmTarget.tm_hour = _cfg->adaptiveTargetHour;
    tmTarget.tm_min = _cfg->adaptiveTargetMin;
    tmTarget.tm_sec = 0;
    time_t targetEpoch = mktime(&tmTarget);
    if (targetEpoch <= nowEpoch) {
      targetEpoch += 86400;
    }
    _scheduleTargetEpoch = targetEpoch;

    if ((_scheduleTargetEpoch - nowEpoch) <= static_cast<time_t>(ADAPTIVE_LEAD_TIME_SEC)) {
      _autoOff1h = true;
      _log->add("Adaptive temp auto-disabled: started within 1h of schedule");
    }
  }

  _remainingToOffSec = (_scheduleTargetEpoch > nowEpoch)
                           ? static_cast<uint32_t>(_scheduleTargetEpoch - nowEpoch)
                           : 0;

  if (_autoOff1h) {
    _phase = AdaptivePhase::AUTO_OFF_1H;
    _remainingToSwitchSec = 0;
    _safeWaitSec = 0;
    return;
  }

  if (_doneThisSession) {
    _phase = AdaptivePhase::DONE_FAN;
    _remainingToSwitchSec = 0;
    _safeWaitSec = 0;
    return;
  }

  _remainingToSwitchSec = (_remainingToOffSec > ADAPTIVE_LEAD_TIME_SEC)
                              ? (_remainingToOffSec - ADAPTIVE_LEAD_TIME_SEC)
                              : 0;

  if (_remainingToSwitchSec == 0) {
    if (_thermostat->isCompressorRunSafe()) {
      if (_thermostat->switchToManualFanByAdaptive()) {
        _doneThisSession = true;
        _phase = AdaptivePhase::DONE_FAN;
        _safeWaitSec = 0;
      }
    } else {
      _phase = AdaptivePhase::WAITING_SAFE_FAN;
      _safeWaitSec = _thermostat->runLockRemainingSec();
    }
  } else {
    _phase = AdaptivePhase::WAITING_SWITCH;
    _safeWaitSec = 0;
  }
}
