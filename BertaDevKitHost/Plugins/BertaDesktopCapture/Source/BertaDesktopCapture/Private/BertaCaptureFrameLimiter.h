#pragma once

#include "CoreMinimal.h"

/**
 * Limits the average rate of accepted frames. It follows a schedule instead of measuring the time since the last
 * accepted frame, because then a frame that arrives slightly early would be dropped and the rate would fall below the limit.
 */
class FBertaCaptureFrameLimiter
{
public:
	explicit FBertaCaptureFrameLimiter(const int32 MaxFrameRate)
		: Interval(1.0 / static_cast<double>(MaxFrameRate))
	{
	}

	bool ShouldAccept(const double Now) const
	{
		// Frames of a source that runs at the limit arrive slightly before or after the schedule. The schedule keeps the average.
		return !NextFrameTime.IsSet() || Now >= NextFrameTime.GetValue() - Interval * 0.25;
	}

	void MarkAccepted(const double Now)
	{
		// After a pause, restart from now so that missed frames are not recovered in a burst.
		const double Next = NextFrameTime.Get(Now) + Interval;
		NextFrameTime = Next > Now ? Next : Now + Interval;
	}

	void Reset() { NextFrameTime.Reset(); }

private:
	double Interval;
	TOptional<double> NextFrameTime;
};
