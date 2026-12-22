#if WITH_DEV_AUTOMATION_TESTS

#include "BertaCaptureFrameLimiter.h"
#include "BertaDesktopCaptureFrameUtils.h"
#include "Math/RandomStream.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FBertaDesktopCaptureRowCopyTest,
	"BertaDesktopCapture.FrameCopy.RespectsRowPitch",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::SmokeFilter)

bool FBertaDesktopCaptureRowCopyTest::RunTest(const FString& Parameters)
{
	const TArray<uint8> Source = {
		0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 200, 201, 202, 203,
		12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 204, 205, 206, 207
	};

	TArray<uint8> Actual;
	TestTrue(
		TEXT("Padded rows copy successfully"),
		BertaDesktopCapture::Private::CopyBgraRows(Source.GetData(), 16, FIntPoint(3, 2), Actual));
	TestEqual(TEXT("Packed output byte count"), Actual.Num(), 24);

	TArray<uint8> Expected;
	Expected.Append(Source.GetData(), 12);
	Expected.Append(Source.GetData() + 16, 12);
	TestTrue(TEXT("Padding bytes are omitted and row order is preserved"), Actual == Expected);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FBertaDesktopCaptureFrameLimiterTest,
	"BertaDesktopCapture.FrameLimiter.KeepsAverageRate",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::SmokeFilter)

bool FBertaDesktopCaptureFrameLimiterTest::RunTest(const FString& Parameters)
{
	constexpr double SourceFrameRate = 63.0;
	constexpr int32 Seconds = 20;
	for (const int32 MaxFrameRate : { 10, 30, 60 })
	{
		FBertaCaptureFrameLimiter Limiter(MaxFrameRate);
		FRandomStream Jitter(1);
		int32 Accepted = 0;
		for (int32 Frame = 0; Frame < SourceFrameRate * Seconds; ++Frame)
		{
			const double Now = 100.0 + Frame / SourceFrameRate + Jitter.FRandRange(-0.002f, 0.002f);
			if (Limiter.ShouldAccept(Now))
			{
				Limiter.MarkAccepted(Now);
				++Accepted;
			}
		}
		const double Rate = static_cast<double>(Accepted) / Seconds;
		TestTrue(
			*FString::Printf(TEXT("A limit of %d keeps %.1f frames per second"), MaxFrameRate, Rate),
			Rate >= MaxFrameRate * 0.97 && Rate <= MaxFrameRate + 0.1);
	}

	{
		// A 60 Hz monitor that skips one refresh in ten. The limit equals the refresh rate, so every frame must be kept.
		FBertaCaptureFrameLimiter Limiter(60);
		FRandomStream Jitter(1);
		int32 Dropped = 0;
		for (int32 Refresh = 0; Refresh < 60 * Seconds; ++Refresh)
		{
			const double Now = 100.0 + Refresh / 60.0 + Jitter.FRandRange(-0.001f, 0.001f);
			if (Refresh % 10 == 9)
			{
				continue;
			}
			if (Limiter.ShouldAccept(Now))
			{
				Limiter.MarkAccepted(Now);
			}
			else
			{
				++Dropped;
			}
		}
		TestEqual(TEXT("A source at the limit loses no frames after a skipped refresh"), Dropped, 0);
	}

	FBertaCaptureFrameLimiter Limiter(10);
	Limiter.MarkAccepted(100.0);
	TestFalse(TEXT("An early frame is dropped"), Limiter.ShouldAccept(100.05));
	TestTrue(TEXT("A frame after a pause is accepted"), Limiter.ShouldAccept(105.0));
	Limiter.MarkAccepted(105.0);
	TestFalse(TEXT("A pause does not cause a burst"), Limiter.ShouldAccept(105.05));
	Limiter.Reset();
	TestTrue(TEXT("The first frame after a reset is accepted"), Limiter.ShouldAccept(105.05));
	return true;
}

#endif
