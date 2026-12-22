#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS && PLATFORM_WINDOWS

#include "BertaDesktopCaptureBlueprintLibrary.h"
#include "BertaDesktopCaptureSession.h"
#include "BertaDesktopCaptureSubsystem.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/Texture2D.h"
#include "Misc/App.h"
#include "Misc/AutomationTest.h"
#include "Misc/Guid.h"
#include "UObject/StrongObjectPtr.h"

#include "Windows/WindowsHWrapper.h"

namespace BertaDesktopCaptureTests
{
	/** A small window owned by the test, so that no other window is ever captured. */
	class FScopedWindow
	{
	public:
		FScopedWindow()
			: Title(TEXT("BertaCaptureTest-") + FGuid::NewGuid().ToString())
		{
			Handle = ::CreateWindowExW(
				WS_EX_NOACTIVATE, L"Static", *Title, WS_POPUP | WS_VISIBLE,
				40, 40, 320, 200, nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
		}

		~FScopedWindow()
		{
			Close();
		}

		UE_NONCOPYABLE(FScopedWindow);

		void Close()
		{
			if (Handle != nullptr)
			{
				::DestroyWindow(Handle);
				Handle = nullptr;
			}
		}

		void Resize(const FIntPoint Size) const
		{
			::SetWindowPos(Handle, nullptr, 0, 0, Size.X, Size.Y, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
			Repaint();
		}

		void Repaint() const
		{
			::RedrawWindow(Handle, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW);
		}

		bool FindSource(FBertaDesktopCaptureSource& OutSource) const
		{
			TArray<FBertaDesktopCaptureSource> Sources;
			EBertaDesktopCaptureError Error = EBertaDesktopCaptureError::None;
			FString ErrorMessage;
			UBertaDesktopCaptureBlueprintLibrary::GetWindowCaptureSources(Sources, Error, ErrorMessage);
			const FBertaDesktopCaptureSource* Source = Sources.FindByPredicate(
				[this](const FBertaDesktopCaptureSource& Candidate) { return Candidate.Name == Title; });
			if (Source == nullptr)
			{
				return false;
			}
			OutSource = *Source;
			return true;
		}

	private:
		FString Title;
		HWND Handle = nullptr;
	};

	struct FCapture
	{
		FCapture()
			: GameInstance(NewObject<UGameInstance>(GEngine))
			, Subsystem(NewObject<UBertaDesktopCaptureSubsystem>(GameInstance.Get()))
		{
		}

		~FCapture()
		{
			Subsystem->Deinitialize();
		}

		bool Start(FAutomationTestBase& Test)
		{
			FBertaDesktopCaptureSource Source;
			if (!Test.TestTrue(TEXT("The test window is listed as a source"), Window.FindSource(Source)))
			{
				return false;
			}
			UBertaDesktopCaptureSession* NewSession = nullptr;
			EBertaDesktopCaptureError Error = EBertaDesktopCaptureError::None;
			FString ErrorMessage;
			const bool bStarted = Subsystem->StartCapture(Source, FBertaDesktopCaptureOptions(), NewSession, Error, ErrorMessage);
			Session.Reset(NewSession);
			return Test.TestTrue(FString::Printf(TEXT("Capture starts (%s)"), *ErrorMessage), bStarted && NewSession != nullptr);
		}

		FScopedWindow Window;
		TStrongObjectPtr<UGameInstance> GameInstance;
		TStrongObjectPtr<UBertaDesktopCaptureSubsystem> Subsystem;
		TStrongObjectPtr<UBertaDesktopCaptureSession> Session;
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FBertaDesktopCaptureStartStopTest,
	"BertaDesktopCapture.Session.StartsAndStops",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FBertaDesktopCaptureStartStopTest::RunTest(const FString& Parameters)
{
	if (!UBertaDesktopCaptureBlueprintLibrary::IsDesktopCaptureSupported())
	{
		AddInfo(TEXT("Skipped: Windows Graphics Capture is not supported here."));
		return true;
	}

	BertaDesktopCaptureTests::FCapture Capture;
	if (!Capture.Start(*this))
	{
		return false;
	}
	TestTrue(TEXT("The session is capturing"), Capture.Session->IsCapturing());
	TestEqual(TEXT("The frame size matches the window"), Capture.Session->GetFrameSize(), FIntPoint(320, 200));
	TestNotNull(TEXT("A texture is available"), Capture.Session->GetTexture());
	TestTrue(TEXT("Stopping succeeds"), Capture.Session->StopCapture());
	TestFalse(TEXT("The session is no longer capturing"), Capture.Session->IsCapturing());
	TestFalse(TEXT("A second stop does nothing"), Capture.Session->StopCapture());

	if (Capture.Start(*this))
	{
		Capture.Subsystem->Deinitialize();
		TestFalse(TEXT("Shutting down the GameInstance stops an active capture"), Capture.Session->IsCapturing());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FBertaDesktopCaptureResizeCloseTest,
	"BertaDesktopCapture.Session.FollowsResizeAndClose",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FBertaDesktopCaptureResizeCloseTest::RunTest(const FString& Parameters)
{
	if (!FApp::CanEverRender() || !UBertaDesktopCaptureBlueprintLibrary::IsDesktopCaptureSupported())
	{
		AddInfo(TEXT("Skipped: this test needs rendering and Windows Graphics Capture."));
		return true;
	}

	const TSharedRef<BertaDesktopCaptureTests::FCapture> Capture = MakeShared<BertaDesktopCaptureTests::FCapture>();
	if (!Capture->Start(*this))
	{
		return false;
	}

	constexpr float TimeoutSeconds = 5.0f;
	const FIntPoint NewSize(400, 260);
	const TWeakObjectPtr<UTexture2D> FirstTexture = Capture->Session->GetTexture();
	Capture->Window.Resize(NewSize);
	AddCommand(new FUntilCommand(
		[Capture, NewSize]()
		{
			Capture->Window.Repaint();
			return Capture->Session->GetFrameSize() == NewSize;
		},
		[this]()
		{
			AddError(TEXT("The capture did not follow the new window size."));
			return true;
		},
		TimeoutSeconds));
	AddCommand(new FFunctionLatentCommand([this, Capture, FirstTexture]()
	{
		TestTrue(TEXT("The capture survives a resize"), Capture->Session->IsCapturing());
		TestTrue(TEXT("The texture is replaced"), Capture->Session->GetTexture() != FirstTexture.Get());
		Capture->Window.Close();
		return true;
	}));
	AddCommand(new FUntilCommand(
		[Capture]() { return !Capture->Session->IsCapturing(); },
		[this]()
		{
			AddError(TEXT("The capture did not stop when its window closed."));
			return true;
		},
		TimeoutSeconds));
	return true;
}

#endif
