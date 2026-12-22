#pragma once

#include "BertaProcessTypes.h"
#include "UObject/Object.h"

#include "BertaProcessTestReceiver.generated.h"

class UBertaProcess;

UCLASS(Transient, NotBlueprintable)
class UBertaProcessTestReceiver : public UObject
{
	GENERATED_BODY()

public:
	UFUNCTION()
	void HandleOutput(UBertaProcess* Process, FString InOutput);

	UFUNCTION()
	void HandleFinished(UBertaProcess* Process, FBertaProcessResult InResult);

	FString Output;
	FBertaProcessResult Result;
	int32 FinishedCount = 0;
};
