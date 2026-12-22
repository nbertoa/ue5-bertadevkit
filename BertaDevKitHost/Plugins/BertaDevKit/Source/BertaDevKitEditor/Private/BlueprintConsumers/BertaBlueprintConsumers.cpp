#include "BlueprintConsumers/BertaBlueprintConsumers.h"

#include "Log/BertaDevKitEditorLog.h"

#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Engine/Blueprint.h"
#include "Engine/Level.h"
#include "Engine/LevelScriptBlueprint.h"
#include "Engine/World.h"
#include "Misc/ScopedSlowTask.h"
#include "Modules/ModuleManager.h"
#include "UObject/ObjectRedirector.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"

namespace
{
	void GetAssetsInPackages(
		const IAssetRegistry& Registry,
		const TArray<FName>& Packages,
		const UClass& Class,
		TArray<FAssetData>& OutAssets)
	{
		FARFilter Filter;
		Filter.PackageNames = Packages;
		Filter.ClassPaths.Add(Class.GetClassPathName());
		Filter.bRecursiveClasses = true;
		Registry.GetAssets(Filter, OutAssets);
	}

	void GatherModifiedBlueprints(TArray<UBlueprint*>& OutBlueprints)
	{
		for (TObjectIterator<UBlueprint> It; It; ++It)
		{
			const UPackage* Package = It->GetPackage();
			if (IsValid(*It)
				&& Package != GetTransientPackage()
				&& Package->IsDirty()
				&& !Package->HasAnyPackageFlags(PKG_PlayInEditor))
			{
				OutBlueprints.Add(*It);
			}
		}
	}

	void FindConsumerAssets(
		const IAssetRegistry& Registry,
		const TSet<FName>& Seeds,
		const BertaBlueprintConsumers::EReach Reach,
		TArray<FAssetData>& OutBlueprints,
		TArray<FAssetData>& OutMaps)
	{
		TSet<FName> Visited = Seeds;
		TArray<FName> Frontier = Seeds.Array();
		GetAssetsInPackages(Registry, Frontier, *UBlueprint::StaticClass(), OutBlueprints);

		while (!Frontier.IsEmpty())
		{
			TArray<FName> Referencers;
			for (const FName Package : Frontier)
			{
				TArray<FName> PackageReferencers;
				Registry.GetReferencers(Package, PackageReferencers);
				for (const FName Referencer : PackageReferencers)
				{
					bool bAlreadyVisited = false;
					Visited.Add(Referencer, &bAlreadyVisited);
					if (!bAlreadyVisited)
					{
						Referencers.Add(Referencer);
					}
				}
			}
			Frontier.Reset();
			if (Referencers.IsEmpty())
			{
				// An empty package filter would match every asset.
				break;
			}

			TArray<FAssetData> Blueprints;
			TArray<FAssetData> Redirectors;
			GetAssetsInPackages(Registry, Referencers, *UBlueprint::StaticClass(), Blueprints);
			GetAssetsInPackages(Registry, Referencers, *UObjectRedirector::StaticClass(), Redirectors);
			GetAssetsInPackages(Registry, Referencers, *UWorld::StaticClass(), OutMaps);

			// An asset that still uses a renamed path references the redirector, not the target.
			for (const FAssetData& Redirector : Redirectors)
			{
				Frontier.AddUnique(Redirector.PackageName);
			}
			if (Reach == BertaBlueprintConsumers::EReach::ThroughBlueprints)
			{
				for (const FAssetData& Blueprint : Blueprints)
				{
					Frontier.AddUnique(Blueprint.PackageName);
				}
			}
			OutBlueprints.Append(MoveTemp(Blueprints));
		}
	}

	UBlueprint* LoadBlueprint(const FAssetData& Asset, bool& bOutLoaded)
	{
		UObject* Object = Asset.GetAsset();
		if (const UWorld* World = Cast<UWorld>(Object))
		{
			bOutLoaded = World->PersistentLevel != nullptr;
			// Passing true avoids creating a Level Script Blueprint during a read-only search.
			return bOutLoaded ? World->PersistentLevel->GetLevelScriptBlueprint(true) : nullptr;
		}
		UBlueprint* Blueprint = Cast<UBlueprint>(Object);
		bOutLoaded = Blueprint != nullptr;
		return Blueprint;
	}
}

BertaBlueprintConsumers::ELoadResult BertaBlueprintConsumers::Load(
	const TSet<FName>& TargetPackages,
	const EReach Reach,
	const FText& ProgressText,
	FConsumers& OutConsumers)
{
	OutConsumers = FConsumers();
	const IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	if (Registry.IsLoadingAssets())
	{
		return ELoadResult::RegistryNotReady;
	}

	GatherModifiedBlueprints(OutConsumers.Blueprints);
	TSet<FName> Seeds = TargetPackages;
	if (Reach == EReach::ThroughBlueprints)
	{
		// An unsaved change can link a target to Blueprints that the saved references do not reach.
		for (const UBlueprint* Blueprint : OutConsumers.Blueprints)
		{
			Seeds.Add(Blueprint->GetPackage()->GetFName());
		}
	}

	TArray<FAssetData> Assets;
	TArray<FAssetData> Maps;
	FindConsumerAssets(Registry, Seeds, Reach, Assets, Maps);
	OutConsumers.BlueprintAssets = Assets.Num();
	OutConsumers.MapAssets = Maps.Num();
	const auto SortByPackageName = [](const FAssetData& Left, const FAssetData& Right)
	{
		return Left.PackageName.LexicalLess(Right.PackageName);
	};
	Assets.Sort(SortByPackageName);
	Maps.Sort(SortByPackageName);
	Assets.Append(MoveTemp(Maps));

	FScopedSlowTask Progress(Assets.Num(), ProgressText);
	Progress.MakeDialogDelayed(0.5f, true);
	for (const FAssetData& Asset : Assets)
	{
		if (Progress.ShouldCancel())
		{
			return ELoadResult::Canceled;
		}
		Progress.EnterProgressFrame(1.0f, FText::Format(
			NSLOCTEXT("BertaDevKit", "BlueprintConsumersLoading", "Loading {0}"),
			FText::FromName(Asset.PackageName)));

		bool bLoaded = false;
		if (UBlueprint* Blueprint = LoadBlueprint(Asset, bLoaded))
		{
			OutConsumers.Blueprints.AddUnique(Blueprint);
		}
		if (!bLoaded)
		{
			++OutConsumers.LoadFailures;
			UE_LOG(LogBertaDevKitEditor, Warning, TEXT("[BlueprintConsumers] Unable to load: %s"), *Asset.GetSoftObjectPath().ToString());
		}
	}
	return ELoadResult::Completed;
}
