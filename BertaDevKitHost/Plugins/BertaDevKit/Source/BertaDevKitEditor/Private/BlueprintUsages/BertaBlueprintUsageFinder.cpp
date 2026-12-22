#include "BlueprintUsages/BertaBlueprintUsageFinder.h"

#include "CoreMinimal.h"
#include "AssetRegistry/AssetData.h"
#include "BlueprintConsumers/BertaBlueprintConsumers.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "Engine/Blueprint.h"
#include "Logging/MessageLog.h"
#include "Misc/PackageName.h"
#include "Misc/UObjectToken.h"
#include "UObject/UObjectGlobals.h"

namespace
{
	const FName LogName(TEXT("BertaDevKitBlueprintUsages"));

	bool Matches(const UEdGraphNode& Node, const TSet<FString>& Paths)
	{
		TArray<UObject*> Refs;
		FReferenceFinder Finder(Refs);
		Finder.FindReferences(const_cast<UEdGraphNode*>(&Node));
		for (UObject* Object : Refs)
		{
			if (Object && Paths.Contains(Object->GetPathName()))
			{
				return true;
			}
		}
		for (UEdGraphPin* Pin : Node.Pins)
		{
			if (!Pin)
			{
				continue;
			}
			const FString DefaultPath = FPackageName::ExportTextPathToObjectPath(Pin->DefaultValue);
			if (Paths.Contains(DefaultPath) || (Pin->DefaultObject && Paths.Contains(Pin->DefaultObject->GetPathName())))
			{
				return true;
			}
		}
		return false;
	}
}

int32 FBertaBlueprintUsageFinder::FindUsages(const FAssetData& TargetAsset)
{
	FMessageLog Log(LogName);
	Log.NewPage(FText::FromString(TEXT("Find Blueprint Usages")));
	Log.Info(FText::FromString(TEXT("Scope: Blueprint graph nodes and Level Script graph nodes in assets that reference the target. This does not search C++, non-graph properties, dynamic lookups or paths typed as plain text.")));

	TSet<FString> TargetPaths;
	TargetPaths.Add(TargetAsset.GetObjectPathString());
	if (UBlueprint* TargetBlueprint = Cast<UBlueprint>(TargetAsset.GetAsset()))
	{
		if (TargetBlueprint->GeneratedClass)
		{
			TargetPaths.Add(TargetBlueprint->GeneratedClass->GetPathName());
		}
		if (TargetBlueprint->SkeletonGeneratedClass)
		{
			TargetPaths.Add(TargetBlueprint->SkeletonGeneratedClass->GetPathName());
		}
	}

	BertaBlueprintConsumers::FConsumers Consumers;
	switch (BertaBlueprintConsumers::Load(
		{ TargetAsset.PackageName },
		BertaBlueprintConsumers::EReach::Direct,
		NSLOCTEXT("BertaDevKit", "BlueprintUsagesLoading", "Find Blueprint Usages: loading assets that reference the target..."),
		Consumers))
	{
	case BertaBlueprintConsumers::ELoadResult::RegistryNotReady:
		Log.Error(FText::FromString(TEXT("The Asset Registry is still gathering assets. Search did not run.")));
		Log.Notify(FText::FromString(TEXT("Blueprint usage search could not run.")));
		return INDEX_NONE;
	case BertaBlueprintConsumers::ELoadResult::Canceled:
		Log.Warning(FText::FromString(TEXT("Search canceled. No results were collected.")));
		Log.Notify(FText::FromString(TEXT("Blueprint usage search canceled.")));
		return INDEX_NONE;
	case BertaBlueprintConsumers::ELoadResult::Completed:
		break;
	}

	int32 ConsumersInspected = 0;
	int32 MatchingNodes = 0;

	const auto InspectBlueprint = [&Log, &TargetPaths, &ConsumersInspected, &MatchingNodes](UBlueprint* Blueprint)
	{
		if (!Blueprint)
		{
			return;
		}
		++ConsumersInspected;
		TArray<UEdGraph*> Graphs;
		Blueprint->GetAllGraphs(Graphs);
		for (UEdGraph* Graph : Graphs)
		{
			if (!Graph)
			{
				continue;
			}
			for (UEdGraphNode* Node : Graph->Nodes)
			{
				if (!Node || !Matches(*Node, TargetPaths))
				{
					continue;
				}
				TSharedRef<FTokenizedMessage> Message = FTokenizedMessage::Create(EMessageSeverity::Info);
				Message->AddToken(FTextToken::Create(FText::FromString(FString::Printf(
					TEXT("%s > %s > %s"),
					*Blueprint->GetPathName(), *Graph->GetName(), *Node->GetNodeTitle(ENodeTitleType::ListView).ToString()))));
				Message->AddToken(FUObjectToken::Create(Node, FText::FromString(TEXT("Open node"))));
				Log.AddMessage(Message);
				++MatchingNodes;
			}
		}
	};

	for (UBlueprint* Blueprint : Consumers.Blueprints)
	{
		InspectBlueprint(Blueprint);
	}

	Log.Info(FText::FromString(FString::Printf(
		TEXT("Target %s: inspected %d Blueprint graph consumers, matched %d nodes. Referencing assets: %d Blueprints, %d maps."),
		*TargetAsset.GetObjectPathString(), ConsumersInspected, MatchingNodes, Consumers.BlueprintAssets, Consumers.MapAssets)));

	if (Consumers.LoadFailures > 0)
	{
		Log.Warning(FText::FromString(FString::Printf(
			TEXT("PARTIAL SEARCH: failed to load %d assets. A zero-match result does not mean the asset is unused."),
			Consumers.LoadFailures)));
		Log.Notify(FText::FromString(TEXT("Blueprint usage search incomplete; see Message Log.")));
		return MatchingNodes;
	}
	Log.Info(FText::FromString(TEXT("Every referencing Blueprint and map was inspected. Results are limited to supported graph references, not all possible asset usages.")));
	Log.Notify(FText::FromString(TEXT("Blueprint graph reference search finished.")));
	return MatchingNodes;
}
