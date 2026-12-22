#pragma once

#include "AssetRegistry/AssetData.h"

class UBlueprint;

struct FBertaBlueprintAuditSummary
{
	/** False when the audit was canceled or could not run. */
	bool bCompleted = false;
	int32 UnusedVariables = 0;
	int32 UnusedFunctions = 0;
};

/** Read-only, conservative static Blueprint audit. */
class FBertaBlueprintAuditor
{
public:
	static void Audit(const TArray<FAssetData>& Assets);
	static FBertaBlueprintAuditSummary AuditBlueprints(const TArray<UBlueprint*>& Targets);
};
