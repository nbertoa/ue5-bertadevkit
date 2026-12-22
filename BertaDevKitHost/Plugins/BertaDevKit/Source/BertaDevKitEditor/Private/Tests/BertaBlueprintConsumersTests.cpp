#include "BlueprintAudit/BertaBlueprintAuditor.h"
#include "BlueprintConsumers/BertaBlueprintConsumers.h"
#include "Tests/BertaTestAssets.h"

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Engine/Blueprint.h"
#include "Engine/Level.h"
#include "Engine/LevelScriptBlueprint.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBertaBlueprintConsumersTest, "BertaDevKit.BlueprintConsumers.References", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FBertaBlueprintConsumersTest::RunTest(const FString& Parameters)
{
	FBertaTestAssets Assets;
	UBlueprint* Target = Assets.CreateBlueprint(TEXT("BP_Target"), AActor::StaticClass());
	FBertaTestAssets::AddFunction(*Target, TEXT("DoWork"));
	UBlueprint* Child = Assets.CreateBlueprint(TEXT("BP_Child"), Target->GeneratedClass);
	UBlueprint* User = Assets.CreateBlueprint(TEXT("BP_User"), AActor::StaticClass());
	FBertaTestAssets::AddCall(*User, Target->GeneratedClass, TEXT("DoWork"));
	UBlueprint* ChildUser = Assets.CreateBlueprint(TEXT("BP_ChildUser"), AActor::StaticClass());
	FBertaTestAssets::AddCall(*ChildUser, Child->GeneratedClass, TEXT("DoWork"));
	UBlueprint* Unrelated = Assets.CreateBlueprint(TEXT("BP_Unrelated"), AActor::StaticClass());
	UWorld* Map = Assets.CreateMap(TEXT("L_User"));
	UBlueprint* LevelScript = Map->PersistentLevel->GetLevelScriptBlueprint();
	FBertaTestAssets::AddCall(*LevelScript, Target->GeneratedClass, TEXT("DoWork"));
	if (!TestTrue(TEXT("Assets are saved"), Assets.SaveAll()))
	{
		return false;
	}

	const TSet<FName> TargetPackages = { Target->GetPackage()->GetFName() };
	BertaBlueprintConsumers::FConsumers Direct;
	TestTrue(TEXT("Direct load completes"), BertaBlueprintConsumers::Load(TargetPackages, BertaBlueprintConsumers::EReach::Direct, FText::GetEmpty(), Direct) == BertaBlueprintConsumers::ELoadResult::Completed);
	TestTrue(TEXT("The target is included"), Direct.Blueprints.Contains(Target));
	TestTrue(TEXT("A child class is a direct consumer"), Direct.Blueprints.Contains(Child));
	TestTrue(TEXT("A caller is a direct consumer"), Direct.Blueprints.Contains(User));
	TestTrue(TEXT("A Level Script caller is a direct consumer"), Direct.Blueprints.Contains(LevelScript));
	TestFalse(TEXT("A caller through a child class is not a direct consumer"), Direct.Blueprints.Contains(ChildUser));
	TestFalse(TEXT("An unrelated Blueprint is not loaded"), Direct.Blueprints.Contains(Unrelated));
	TestEqual(TEXT("Every direct consumer loads"), Direct.LoadFailures, 0);

	BertaBlueprintConsumers::FConsumers Reachable;
	TestTrue(TEXT("Reachable load completes"), BertaBlueprintConsumers::Load(TargetPackages, BertaBlueprintConsumers::EReach::ThroughBlueprints, FText::GetEmpty(), Reachable) == BertaBlueprintConsumers::ELoadResult::Completed);
	TestTrue(TEXT("A caller through a child class is reachable"), Reachable.Blueprints.Contains(ChildUser));
	TestTrue(TEXT("A Level Script caller is reachable"), Reachable.Blueprints.Contains(LevelScript));
	TestFalse(TEXT("An unrelated Blueprint is not reachable"), Reachable.Blueprints.Contains(Unrelated));

	Unrelated->MarkPackageDirty();
	TestTrue(TEXT("Load completes with a modified Blueprint"), BertaBlueprintConsumers::Load(TargetPackages, BertaBlueprintConsumers::EReach::Direct, FText::GetEmpty(), Direct) == BertaBlueprintConsumers::ELoadResult::Completed);
	TestTrue(TEXT("A modified Blueprint is included because its references may be unsaved"), Direct.Blueprints.Contains(Unrelated));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBertaBlueprintAuditUsesTest, "BertaDevKit.BlueprintAudit.FindsUsesOutsideGame", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FBertaBlueprintAuditUsesTest::RunTest(const FString& Parameters)
{
	FBertaTestAssets Assets;
	UBlueprint* Target = Assets.CreateBlueprint(TEXT("BP_Target"), AActor::StaticClass());
	FBertaTestAssets::AddFunction(*Target, TEXT("CalledDirectly"));
	FBertaTestAssets::AddFunction(*Target, TEXT("CalledThroughChild"));
	FBertaTestAssets::AddFunction(*Target, TEXT("NeverCalled"));
	FBertaTestAssets::AddVariable(*Target, TEXT("NeverRead"), false);
	FBertaTestAssets::AddVariable(*Target, TEXT("SetOnInstances"), true);
	UBlueprint* Child = Assets.CreateBlueprint(TEXT("BP_Child"), Target->GeneratedClass);
	UBlueprint* User = Assets.CreateBlueprint(TEXT("BP_User"), AActor::StaticClass());
	FBertaTestAssets::AddCall(*User, Target->GeneratedClass, TEXT("CalledDirectly"));
	UBlueprint* ChildUser = Assets.CreateBlueprint(TEXT("BP_ChildUser"), AActor::StaticClass());
	FBertaTestAssets::AddCall(*ChildUser, Child->GeneratedClass, TEXT("CalledThroughChild"));
	if (!TestTrue(TEXT("Assets are saved"), Assets.SaveAll()))
	{
		return false;
	}

	const FBertaBlueprintAuditSummary Summary = FBertaBlueprintAuditor::AuditBlueprints({ Target });
	TestTrue(TEXT("Audit completes"), Summary.bCompleted);
	TestEqual(TEXT("Only the function without callers is unused"), Summary.UnusedFunctions, 1);
	TestEqual(TEXT("A variable that instances can edit is not unused"), Summary.UnusedVariables, 1);
	return true;
}

#endif
