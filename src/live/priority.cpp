// SPDX-License-Identifier: GPL-3.0-only
#include "live/priority.hpp"

#include "instrument/instrument.hpp"

#include <bit>
#include <pthread.h>
#if defined(__APPLE__)
#include <mach/mach_time.h>
#include <mach/thread_act.h>
#include <mach/thread_policy.h>
#include <pthread/qos.h>
#elif defined(__linux__)
#include <sched.h>
#endif

namespace stvc {
bool request_audio_priority() noexcept {
#if defined(__APPLE__)
  pthread_setname_np("STVC audio producer");
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
  mach_timebase_info_data_t time{};
  if (mach_timebase_info(&time) != KERN_SUCCESS || !time.numer) { return false; }
  // One block's worth of computation is due per 128 guest frames. Lend
  // half that period to this preemptible producer. The device callback
  // owns its own policy and never waits for the producer.
  auto ticks = 1000000000ULL * block_frames / sample_rate * time.denom / time.numer;
  if (ticks < 2 || ticks > UINT32_MAX) { return false; }
  auto period = std::uint32_t(ticks);
  thread_time_constraint_policy_data_t timing{period, period / 2, period, 1};
  auto words = std::bit_cast<std::array<integer_t, THREAD_TIME_CONSTRAINT_POLICY_COUNT>>(timing);
  return thread_policy_set(pthread_mach_thread_np(pthread_self()),
                           THREAD_TIME_CONSTRAINT_POLICY,
                           words.data(),
                           words.size()) == KERN_SUCCESS;
#elif defined(__linux__)
  pthread_setname_np(pthread_self(), "STVC producer");
  const auto priority = sched_get_priority_min(SCHED_RR);
  const sched_param policy{.sched_priority = priority};
  return priority >= 0 && pthread_setschedparam(pthread_self(), SCHED_RR, &policy) == 0;
#else
  return false;
#endif
}
}
