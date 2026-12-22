#pragma once

#include "CoreMinimal.h"

class UBlueprint;

/** Finds the Blueprints that can reference given packages, so that callers do not load the whole project. */
namespace BertaBlueprintConsumers
{
	enum class EReach : uint8
	{
		/** Blueprints that reference a target package. */
		Direct,
		/** Also Blueprints that reference those, such as users of members inherited from a target. */
		ThroughBlueprints
	};

	enum class ELoadResult : uint8
	{
		Completed,
		Canceled,
		/** The Asset Registry is still gathering, so its references are not reliable yet. */
		RegistryNotReady
	};

	struct FConsumers
	{
		/** Includes targets that are Blueprints, and the Level Script Blueprints of referencing maps. */
		TArray<UBlueprint*> Blueprints;
		int32 BlueprintAssets = 0;
		int32 MapAssets = 0;
		int32 LoadFailures = 0;
	};

	/**
	 * Loads consumers from all mounted content behind a cancelable progress dialog. References come from saved
	 * packages; modified Blueprints that are already loaded are always included, because theirs may be unsaved.
	 */
	ELoadResult Load(const TSet<FName>& TargetPackages, EReach Reach, const FText& ProgressText, FConsumers& OutConsumers);
}
