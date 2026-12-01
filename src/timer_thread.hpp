#pragma once
// SPDX-FileCopyrightText: Copyright 2024 Automat Authors
// SPDX-License-Identifier: MIT

#include <stop_token>

#include "status.hpp"
#include "time.hpp"

namespace automat {

struct Object;

// Call this only once during startup. This starts a helper thread for timers. The thread will
// run until the stop_token is set.
void StartTimeThread(std::stop_token);

struct TimerNotificationReceiver {
  virtual void OnTimerNotification(time::SteadyPoint) = 0;
};

void ScheduleAt(Object&, time::SteadyPoint);
void CancelScheduledAt(Object&);
void CancelScheduledAt(Object&, time::SteadyPoint);
StatusCode RescheduleAt(Object&, time::SteadyPoint old_time, time::SteadyPoint new_time);

}  // namespace automat
