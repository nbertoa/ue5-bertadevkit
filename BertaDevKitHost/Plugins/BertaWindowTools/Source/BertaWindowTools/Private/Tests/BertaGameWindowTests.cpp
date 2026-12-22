#include "BertaWindowBlueprintLibrary.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FBertaGameWindowRejectionTest,
	"BertaWindowTools.Window.RejectsInvalidRequests",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBertaGameWindowRejectionTest::RunTest(const FString& Parameters)
{
	EBertaWindowError Error = EBertaWindowError::None;
	FBertaWindowInfo Info;
	TestFalse(TEXT("A missing context is rejected"), UBertaWindowBlueprintLibrary::GetGameWindowInfo(nullptr, Info, Error));
	TestEqual(TEXT("The missing context is reported"), Error, EBertaWindowError::InvalidWorldContext);
	TestFalse(TEXT("An empty size is rejected"), UBertaWindowBlueprintLibrary::SetWindowClientSize(nullptr, FIntPoint::ZeroValue, Error));
	TestEqual(TEXT("The invalid size is reported"), Error, EBertaWindowError::InvalidSize);

	UGameInstance* GameInstance = NewObject<UGameInstance>(GEngine);
	GameInstance->InitializeStandalone();
	TestFalse(TEXT("The Editor window is never changed"), UBertaWindowBlueprintLibrary::SetWindowPosition(GameInstance->GetWorld(), FIntPoint::ZeroValue, Error));
	TestEqual(TEXT("The Editor process is reported"), Error, EBertaWindowError::EmbeddedViewportUnsupported);
	UWorld* World = GameInstance->GetWorld();
	GameInstance->Shutdown();
	GEngine->DestroyWorldContext(World);
	World->DestroyWorld(false);
	return true;
}

// The library rejects the Editor process, so this one needs a game process: run it with -game -windowed.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FBertaGameWindowGeometryTest,
	"BertaWindowTools.Window.Geometry",
	EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FBertaGameWindowGeometryTest::RunTest(const FString& Parameters)
{
	UWorld* World = GEngine && GEngine->GameViewport ? GEngine->GameViewport->GetWorld() : nullptr;
	if (!TestNotNull(TEXT("There is a game world"), World))
	{
		return false;
	}

	EBertaWindowError Error = EBertaWindowError::None;
	FBertaWindowInfo Original;
	if (!TestTrue(TEXT("The window can be read"), UBertaWindowBlueprintLibrary::GetGameWindowInfo(World, Original, Error))
		|| !TestEqual(TEXT("The game runs windowed"), Original.WindowMode, EBertaWindowMode::Windowed))
	{
		return false;
	}

	FBertaWindowInfo Changed;
	const FIntPoint Position = Original.DesktopPosition + FIntPoint(40, 30);
	TestTrue(TEXT("The window can be moved"), UBertaWindowBlueprintLibrary::SetWindowPosition(World, Position, Error));
	TestTrue(TEXT("The title can be changed"), UBertaWindowBlueprintLibrary::SetWindowTitle(World, TEXT("Berta Window Test"), Error));
	TestTrue(TEXT("The changes can be read"), UBertaWindowBlueprintLibrary::GetGameWindowInfo(World, Changed, Error));
	TestEqual(TEXT("The window is at the new position"), Changed.DesktopPosition, Position);
	TestEqual(TEXT("Moving keeps the size"), Changed.ClientSize, Original.ClientSize);
	TestEqual(TEXT("The new title is used"), Changed.Title, FString(TEXT("Berta Window Test")));

	TestFalse(TEXT("An unknown display is rejected"), UBertaWindowBlueprintLibrary::CenterWindowOnDisplay(World, TEXT("BertaMissingDisplay"), true, Error));
	TestEqual(TEXT("The unknown display is reported"), Error, EBertaWindowError::DisplayNotFound);

	UBertaWindowBlueprintLibrary::SetWindowPosition(World, Original.DesktopPosition, Error);
	UBertaWindowBlueprintLibrary::SetWindowTitle(World, Original.Title, Error);
	return true;
}

#endif
