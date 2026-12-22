#include "BertaSystemInfoBlueprintLibrary.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/App.h"
#include "Misc/AutomationTest.h"

// These run against the real machine, so they check relations that hold on any hardware instead of exact values.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FBertaSystemInfoSystemTest,
	"BertaSystemInfo.System.PlausibleValues",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBertaSystemInfoSystemTest::RunTest(const FString& Parameters)
{
	TestFalse(TEXT("The platform has a name"), UBertaSystemInfoBlueprintLibrary::GetOperatingSystemInfo().PlatformName.IsEmpty());

	const FBertaCPUInfo CPU = UBertaSystemInfoBlueprintLibrary::GetCPUInfo();
	TestTrue(TEXT("There is at least one physical core"), CPU.PhysicalCoreCount > 0);
	TestTrue(TEXT("There are at least as many logical cores"), CPU.LogicalCoreCount >= CPU.PhysicalCoreCount);

	const FBertaMemoryInfo Memory = UBertaSystemInfoBlueprintLibrary::GetMemoryInfo();
	TestTrue(TEXT("Total memory is known"), Memory.TotalPhysicalBytes > 0);
	TestTrue(TEXT("Available memory fits in the total"), Memory.AvailablePhysicalBytes > 0 && Memory.AvailablePhysicalBytes <= Memory.TotalPhysicalBytes);
	TestTrue(TEXT("The process uses memory"), Memory.ProcessUsedPhysicalBytes > 0);
	TestTrue(TEXT("Peak use is not below current use"), Memory.ProcessPeakUsedPhysicalBytes >= Memory.ProcessUsedPhysicalBytes);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FBertaSystemInfoDisplaysTest,
	"BertaSystemInfo.Displays.Consistency",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBertaSystemInfoDisplaysTest::RunTest(const FString& Parameters)
{
	TArray<FBertaDisplayMode> Modes;
	TestFalse(TEXT("An unknown display is rejected"), UBertaSystemInfoBlueprintLibrary::GetAvailableDisplayModes(TEXT("BertaMissingDisplay"), Modes));
	TestTrue(TEXT("An unknown display has no modes"), Modes.IsEmpty());

	const TArray<FBertaDisplayInfo> Displays = UBertaSystemInfoBlueprintLibrary::GetDisplays();
	if (Displays.IsEmpty())
	{
		AddInfo(TEXT("No display is connected; the remaining checks were skipped."));
		return true;
	}

	TSet<FString> Ids;
	int32 PrimaryDisplays = 0;
	for (const FBertaDisplayInfo& Display : Displays)
	{
		Ids.Add(Display.Id);
		PrimaryDisplays += Display.bIsPrimary ? 1 : 0;
		TestTrue(TEXT("The display has a resolution"), Display.Resolution.X > 0 && Display.Resolution.Y > 0);
		TestTrue(TEXT("The work area fits in the display"), Display.WorkAreaSize.X <= Display.Resolution.X && Display.WorkAreaSize.Y <= Display.Resolution.Y);
	}
	TestEqual(TEXT("Display IDs are unique"), Ids.Num(), Displays.Num());
	TestEqual(TEXT("There is one primary display"), PrimaryDisplays, 1);

	FBertaDisplayInfo Primary;
	if (TestTrue(TEXT("The primary display is found"), UBertaSystemInfoBlueprintLibrary::GetPrimaryDisplay(Primary)))
	{
		TestTrue(TEXT("It is marked as primary"), Primary.bIsPrimary);
		TestTrue(TEXT("It is in the display list"), Ids.Contains(Primary.Id));
		// The modes come from the graphics device, so a process without rendering has none.
		const bool bHasModes = UBertaSystemInfoBlueprintLibrary::GetAvailableDisplayModes(Primary.Id, Modes) && !Modes.IsEmpty();
		TestEqual(TEXT("Its modes are available when the process can render"), bHasModes, FApp::CanEverRender());
	}
	return true;
}

#endif
