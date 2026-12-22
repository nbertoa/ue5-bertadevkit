#pragma once
struct FAssetData;

class FBertaBlueprintUsageFinder final
{
public:
	/** Lists graph nodes that reference the asset in the Message Log. Returns their count, or INDEX_NONE if the search did not run. */
	static int32 FindUsages(const FAssetData& TargetAsset);
};
