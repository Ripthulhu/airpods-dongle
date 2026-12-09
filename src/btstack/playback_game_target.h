// SPDX-License-Identifier: GPL-3.0-only
#ifndef AIRPODS_PLAYBACK_GAME_TARGET_H
#define AIRPODS_PLAYBACK_GAME_TARGET_H

#if AIRPODS_GAME_MODE_LOW_LATENCY_TRIAL
#define PLAYBACK_GAME_TARGET_MS 15u
#else
#define PLAYBACK_GAME_TARGET_MS 60u
#endif

// USB scheduling and transport recovery keep their existing tolerance in the trial.
#define PLAYBACK_GAME_TRANSPORT_BUDGET_MS 60u

#endif
