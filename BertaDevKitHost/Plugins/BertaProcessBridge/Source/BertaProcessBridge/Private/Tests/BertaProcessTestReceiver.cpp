#include "BertaProcessTestReceiver.h"

void UBertaProcessTestReceiver::HandleOutput(UBertaProcess* Process, FString InOutput)
{
	Output += InOutput;
}

void UBertaProcessTestReceiver::HandleFinished(UBertaProcess* Process, FBertaProcessResult InResult)
{
	Result = InResult;
	++FinishedCount;
}
