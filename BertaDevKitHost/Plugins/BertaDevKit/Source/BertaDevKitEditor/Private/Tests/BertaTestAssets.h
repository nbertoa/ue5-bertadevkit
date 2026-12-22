#pragma once

#include "CoreMinimal.h"
#include "UObject/StrongObjectPtr.h"

#if WITH_DEV_AUTOMATION_TESTS

class UBlueprint;
class UEdGraph;
class UPackage;
class UWorld;

/**
 * Creates small saved assets for one test, so that no binary fixture has to live in the repository.
 * They use their own content root in the project's Intermediate folder and are removed on destruction.
 */
class FBertaTestAssets
{
public:
	FBertaTestAssets();
	~FBertaTestAssets();

	UE_NONCOPYABLE(FBertaTestAssets);

	UBlueprint* CreateBlueprint(const TCHAR* Name, UClass* ParentClass);
	UWorld* CreateMap(const TCHAR* Name);

	/** Saves every created asset and makes its references available in the Asset Registry. */
	bool SaveAll();

	/** Adds a Boolean variable with the same flags as one added in the editor. */
	static void AddVariable(UBlueprint& Blueprint, const TCHAR* Name, bool bInstanceEditable);

	static void AddFunction(UBlueprint& Blueprint, const TCHAR* Name);

	/** Adds a call to a function of another class. The Blueprint must not be compiled, because the target is not connected. */
	static void AddCall(UBlueprint& Blueprint, UClass* FunctionOwner, const TCHAR* FunctionName);

private:
	UPackage* CreateAssetPackage(const TCHAR* Name) const;

	FString Root;
	FString Directory;
	TArray<TStrongObjectPtr<UObject>> Assets;
};

#endif
