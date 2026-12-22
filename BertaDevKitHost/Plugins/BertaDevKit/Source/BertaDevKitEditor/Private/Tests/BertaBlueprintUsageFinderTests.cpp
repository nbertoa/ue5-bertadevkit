#include "BlueprintUsages/BertaBlueprintUsageFinder.h"
#include "Tests/BertaTestAssets.h"

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetRegistry/AssetData.h"
#include "Engine/Blueprint.h"
#include "Engine/Level.h"
#include "Engine/LevelScriptBlueprint.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBertaBlueprintUsageFinderTest, "BertaDevKit.BlueprintUsages.FindsCalls", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FBertaBlueprintUsageFinderTest::RunTest(const FString& Parameters)
{
	FBertaTestAssets Assets;
	UBlueprint* Target = Assets.CreateBlueprint(TEXT("BP_Target"), AActor::StaticClass());
	FBertaTestAssets::AddFunction(*Target, TEXT("DoWork"));
	UBlueprint* User = Assets.CreateBlueprint(TEXT("BP_User"), AActor::StaticClass());
	FBertaTestAssets::AddCall(*User, Target->GeneratedClass, TEXT("DoWork"));
	UBlueprint* Unrelated = Assets.CreateBlueprint(TEXT("BP_Unrelated"), AActor::StaticClass());
	// More maps than the 16 that the search used to inspect.
	constexpr int32 NumMaps = 17;
	for (int32 Index = 0; Index < NumMaps; ++Index)
	{
		UWorld* Map = Assets.CreateMap(*FString::Printf(TEXT("L_User%02d"), Index));
		FBertaTestAssets::AddCall(*Map->PersistentLevel->GetLevelScriptBlueprint(), Target->GeneratedClass, TEXT("DoWork"));
	}
	if (!TestTrue(TEXT("Assets are saved"), Assets.SaveAll()))
	{
		return false;
	}

	TestEqual(TEXT("Finds the call in the Blueprint and in every map"), FBertaBlueprintUsageFinder::FindUsages(FAssetData(Target)), NumMaps + 1);
	TestEqual(TEXT("An unreferenced Blueprint has no usages"), FBertaBlueprintUsageFinder::FindUsages(FAssetData(Unrelated)), 0);
	return true;
}

#endif
