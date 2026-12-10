// SPDX-License-Identifier: GPL-3.0-only
#ifndef AIRPODS_PLAYBACK_GAME_TARGET_H
#define AIRPODS_PLAYBACK_GAME_TARGET_H

#if AIRPODS_GAME_MODE_LOW_LATENCY_TRIAL
#define PLAYBACK_GAME_TARGET_MS 15u
#else
#define PLAYBACK_GAME_TARGET_MS 60u
#endif

// Queue limits and single-send stalls keep the established 60 ms tolerance.
// The 15 ms USB path separately checks persistent accepted-send phase deficit,
// allowing one target interval for retained PCM to catch up before recovery.
#define PLAYBACK_GAME_TRANSPORT_BUDGET_MS 60u

#endif
