#include "Tests/BertaTestAssets.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
#include "K2Node_CallFunction.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/Guid.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/UObjectGlobals.h"

FBertaTestAssets::FBertaTestAssets()
{
	const FString Id = FGuid::NewGuid().ToString(EGuidFormats::Short);
	Root = FString::Printf(TEXT("/BertaTests_%s/"), *Id);
	Directory = FPaths::ProjectIntermediateDir() / TEXT("BertaTests") / Id + TEXT("/");
	IFileManager::Get().MakeDirectory(*Directory, true);
	FPackageName::RegisterMountPoint(Root, Directory);
}

FBertaTestAssets::~FBertaTestAssets()
{
	for (const TStrongObjectPtr<UObject>& Asset : Assets)
	{
		UPackage* Package = Asset->GetPackage();
		FAssetRegistryModule::AssetDeleted(Asset.Get());
		if (UWorld* World = Cast<UWorld>(Asset.Get()))
		{
			World->DestroyWorld(false);
		}
		// Release the file handles before the directory is deleted.
		ResetLoaders(Package);
		// Unlike ClearDirtyFlag, this notifies the editor, which otherwise looks for the package after it is unmounted.
		Package->SetDirtyFlag(false);
		Asset->ClearFlags(RF_Public | RF_Standalone);
	}
	Assets.Reset();
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	FPackageName::UnRegisterMountPoint(Root, Directory);
	IFileManager::Get().DeleteDirectory(*Directory, false, true);
}

UPackage* FBertaTestAssets::CreateAssetPackage(const TCHAR* Name) const
{
	return CreatePackage(*(Root + Name));
}

UBlueprint* FBertaTestAssets::CreateBlueprint(const TCHAR* Name, UClass* ParentClass)
{
	UBlueprint* Blueprint = FKismetEditorUtilities::CreateBlueprint(ParentClass, CreateAssetPackage(Name), Name, BPTYPE_Normal);
	Assets.Emplace(Blueprint);
	return Blueprint;
}

UWorld* FBertaTestAssets::CreateMap(const TCHAR* Name)
{
	UPackage* Package = CreateAssetPackage(Name);
	Package->ThisContainsMap();
	UWorld* World = UWorld::CreateWorld(EWorldType::Inactive, false, Name, Package);
	World->SetFlags(RF_Public | RF_Standalone);
	Assets.Emplace(World);
	return World;
}

bool FBertaTestAssets::SaveAll()
{
	for (const TStrongObjectPtr<UObject>& Asset : Assets)
	{
		UPackage* Package = Asset->GetPackage();
		const FString Extension = Package->ContainsMap()
			? FPackageName::GetMapPackageExtension()
			: FPackageName::GetAssetPackageExtension();
		FSavePackageArgs Arguments;
		Arguments.TopLevelFlags = RF_Public | RF_Standalone;
		if (!UPackage::SavePackage(
			Package,
			Asset.Get(),
			*FPackageName::LongPackageNameToFilename(Package->GetName(), Extension),
			Arguments))
		{
			return false;
		}
	}
	FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get().ScanPathsSynchronous({ Root }, true);
	return true;
}

void FBertaTestAssets::AddVariable(UBlueprint& Blueprint, const TCHAR* Name, const bool bInstanceEditable)
{
	FEdGraphPinType Type;
	Type.PinCategory = UEdGraphSchema_K2::PC_Boolean;
	FBlueprintEditorUtils::AddMemberVariable(&Blueprint, Name, Type);
	FBlueprintEditorUtils::SetBlueprintOnlyEditableFlag(&Blueprint, Name, !bInstanceEditable);
}

void FBertaTestAssets::AddFunction(UBlueprint& Blueprint, const TCHAR* Name)
{
	UEdGraph* Graph = FBlueprintEditorUtils::CreateNewGraph(
		&Blueprint,
		Name,
		UEdGraph::StaticClass(),
		UEdGraphSchema_K2::StaticClass());
	FBlueprintEditorUtils::AddFunctionGraph<UClass>(&Blueprint, Graph, true, nullptr);
	FKismetEditorUtilities::CompileBlueprint(&Blueprint);
}

void FBertaTestAssets::AddCall(UBlueprint& Blueprint, UClass* FunctionOwner, const TCHAR* FunctionName)
{
	UEdGraph* Graph = FBlueprintEditorUtils::FindEventGraph(&Blueprint);
	check(Graph);
	UK2Node_CallFunction* Call = NewObject<UK2Node_CallFunction>(Graph);
	Call->FunctionReference.SetExternalMember(FunctionName, FunctionOwner);
	Graph->AddNode(Call, false, false);
	Call->CreateNewGuid();
	Call->PostPlacedNewNode();
	Call->AllocateDefaultPins();
	// New pins use the class that declares the function. Keep the given owner, as in a Blueprint saved before the
	// function moved to a parent class, so that a call through a child class does not reference the parent.
	Call->FindPinChecked(UEdGraphSchema_K2::PN_Self)->PinType.PinSubCategoryObject = FunctionOwner;
}

#endif
