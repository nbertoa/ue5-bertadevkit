#include "BertaProcess.h"

#include "Async/Async.h"
#include "BertaProcessBridge.h"
#include "BertaProcessSubsystem.h"
#include "Containers/Queue.h"
#include "Containers/StringConv.h"
#include "Containers/Ticker.h"
#include "HAL/CriticalSection.h"
#include "HAL/Event.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HAL/Runnable.h"
#include "HAL/RunnableThread.h"
#include "Misc/Optional.h"
#include "Misc/ScopeLock.h"

#if PLATFORM_WINDOWS
#include "Windows/WindowsHWrapper.h"
#endif

namespace
{
	constexpr int32 MaxPendingOutputBytes = 512 * 1024;
	constexpr int32 MaxPendingOutputEvents = 64;
	constexpr int32 MaxOutputChunkChars = 16 * 1024;
	constexpr int32 MaxOutputEventsPerDrain = 16;
	constexpr int32 MaxOutputBytesPerDrain = 128 * 1024;
	constexpr int32 MaxPendingInputBytes = 1024 * 1024;
	constexpr int32 MaxInputWriteBytes = 4 * 1024;

	enum class EBertaQueuedProcessEventType : uint8
	{
		Output,
		Finished
	};

	struct FBertaQueuedProcessEvent
	{
		EBertaQueuedProcessEventType Type = EBertaQueuedProcessEventType::Output;
		FString Output;
		EBertaProcessFinishReason Reason = EBertaProcessFinishReason::Completed;
		bool bHasExitCode = false;
		int32 ExitCode = 0;
		double DurationSeconds = 0.0;
	};
}

/**
 * Serializes native worker events through budgeted Game Thread drains. This preserves the
 * worker's output-before-terminal ordering without touching UObjects off-thread.
 */
class FBertaProcessCallbackDispatcher final
	: public TSharedFromThis<FBertaProcessCallbackDispatcher, ESPMode::ThreadSafe>
{
public:
	explicit FBertaProcessCallbackDispatcher(UBertaProcess* InProcess)
		: Process(InProcess)
	{
	}

	void EnqueueOutput(FString Output)
	{
		for (int32 Offset = 0; Offset < Output.Len(); Offset += MaxOutputChunkChars)
		{
			FBertaQueuedProcessEvent Event;
			Event.Type = EBertaQueuedProcessEventType::Output;
			Event.Output = Output.Mid(Offset, MaxOutputChunkChars);
			if (!Enqueue(MoveTemp(Event)))
			{
				return;
			}
		}
	}

	void EnqueueFinished(
		const EBertaProcessFinishReason Reason,
		const bool bHasExitCode,
		const int32 ExitCode,
		const double DurationSeconds)
	{
		FBertaQueuedProcessEvent Event;
		Event.Type = EBertaQueuedProcessEventType::Finished;
		Event.Reason = Reason;
		Event.bHasExitCode = bHasExitCode;
		Event.ExitCode = ExitCode;
		Event.DurationSeconds = DurationSeconds;
		Enqueue(MoveTemp(Event));
	}

	void Suppress()
	{
		FScopeLock Lock(&Mutex);
		bSuppressed = true;
		QueuedEvents.Reset();
		PendingOutputBytes = 0;
		Process.Reset();
		SpaceAvailable->Trigger();
	}

private:
	bool Enqueue(FBertaQueuedProcessEvent Event)
	{
		bool bScheduleDrain = false;
		const int32 EventBytes = Event.Output.Len() * sizeof(TCHAR);
		for (;;)
		{
			FScopeLock Lock(&Mutex);
			if (bSuppressed)
			{
				return false;
			}

			if (QueuedEvents.Num() < MaxPendingOutputEvents
				&& PendingOutputBytes <= MaxPendingOutputBytes - EventBytes)
			{
				PendingOutputBytes += EventBytes;
				QueuedEvents.Add(MoveTemp(Event));
				if (!bDrainScheduled)
				{
					bDrainScheduled = true;
					bScheduleDrain = true;
				}
				break;
			}
			Lock.Unlock();
			SpaceAvailable->Wait();
		}

		if (bScheduleDrain)
		{
			TSharedRef<FBertaProcessCallbackDispatcher, ESPMode::ThreadSafe> Self = AsShared();
			AsyncTask(ENamedThreads::GameThread, [Self]()
			{
				if (Self->DrainOnGameThread())
				{
					FTSTicker::GetCoreTicker().AddTicker(TEXT("BertaProcessBridgeOutputDrain"), 0.0f,
						[Self](float) { return Self->DrainOnGameThread(); });
				}
			});
		}
		return true;
	}

	bool DrainOnGameThread()
	{
		check(IsInGameThread());

		int32 DrainedEvents = 0;
		int32 DrainedBytes = 0;
		while (DrainedEvents < MaxOutputEventsPerDrain && DrainedBytes < MaxOutputBytesPerDrain)
		{
			FBertaQueuedProcessEvent Event;
			TWeakObjectPtr<UBertaProcess> ProcessToNotify;
			{
				FScopeLock Lock(&Mutex);
				if (bSuppressed || QueuedEvents.IsEmpty())
				{
					bDrainScheduled = false;
					return false;
				}

				Event = MoveTemp(QueuedEvents[0]);
				QueuedEvents.RemoveAt(0, 1, EAllowShrinking::No);
				const int32 EventBytes = Event.Output.Len() * sizeof(TCHAR);
				PendingOutputBytes -= EventBytes;
				DrainedBytes += EventBytes;
				++DrainedEvents;
				ProcessToNotify = Process;
				SpaceAvailable->Trigger();
			}

			UBertaProcess* ProcessObject = ProcessToNotify.Get();
			if (ProcessObject == nullptr)
			{
				Suppress();
				return false;
			}

			if (Event.Type == EBertaQueuedProcessEventType::Output)
			{
				ProcessObject->HandleNativeOutput(MoveTemp(Event.Output));
			}
			else
			{
				ProcessObject->HandleNativeFinished(
					Event.Reason,
					Event.bHasExitCode,
					Event.ExitCode,
					Event.DurationSeconds);
			}
		}
		FScopeLock Lock(&Mutex);
		if (bSuppressed || QueuedEvents.IsEmpty())
		{
			bDrainScheduled = false;
			return false;
		}
		return true;
	}

	FCriticalSection Mutex;
	FEventRef SpaceAvailable;
	TArray<FBertaQueuedProcessEvent> QueuedEvents;
	int32 PendingOutputBytes = 0;
	TWeakObjectPtr<UBertaProcess> Process;
	bool bDrainScheduled = false;
	bool bSuppressed = false;
};

// The child owns an inherited stdin read handle after CreateProc. Keeping the
// parent's copy open would prevent a blocked writer from waking when the child dies.
struct FBertaChildInputPipe : UE::HAL::FOutputPipe
{
	using FOutputPipe::FOutputPipe;

	void CloseParentReadHandle()
	{
		FPlatformProcess::ClosePipe(ReadHandle, nullptr);
		ReadHandle = {};
	}

	void CloseParentWriteHandle()
	{
		FPlatformProcess::ClosePipe(nullptr, WriteHandle);
		WriteHandle = {};
	}

	/** Makes writes return at once when the pipe is full. Only this end changes; the child still reads normally. */
	bool SetNonBlockingWrites()
	{
#if PLATFORM_WINDOWS
		::DWORD Mode = PIPE_READMODE_BYTE | PIPE_NOWAIT;
		return ::SetNamedPipeHandleState(NativeHandle(), &Mode, nullptr, nullptr) != 0;
#else
		return true;
#endif
	}
};

/**
 * FInteractiveProcess cannot satisfy this plugin's exact-input and deterministic
 * cleanup contracts in UE 5.8. This focused runner uses UE's RAII process and pipe
 * wrappers while keeping all UObject interaction in the dispatcher above.
 */
class FBertaNativeProcessRunner final : public FRunnable
{
public:
	FBertaNativeProcessRunner(
		const FBertaProcessLaunchOptions& InOptions,
		TSharedRef<FBertaProcessCallbackDispatcher, ESPMode::ThreadSafe> InDispatcher)
		: ExecutablePath(InOptions.ExecutablePath)
		, Arguments(InOptions.Arguments)
		, WorkingDirectory(InOptions.WorkingDirectory)
		, bHidden(InOptions.bHidden)
		, Dispatcher(MoveTemp(InDispatcher))
		, ProcessOutputPipe(UE::HAL::NewPipe)
		, ProcessInputPipe(UE::HAL::NewPipe)
	{
	}

	virtual ~FBertaNativeProcessRunner() override
	{
		StopAndWait(true);
	}

	bool Launch()
	{
		if (!ProcessOutputPipe || !ProcessInputPipe)
		{
			return false;
		}
		if (!ProcessInputPipe.SetNonBlockingWrites())
		{
			UE_LOG(LogBertaProcessBridge, Warning, TEXT("Could not make the child stdin pipe non-blocking."));
			return false;
		}

		UE::HAL::FProcessStartInfo StartInfo{};
		StartInfo.Uri = *ExecutablePath;
		StartInfo.Arguments = *Arguments;
		StartInfo.WorkingDirectory = WorkingDirectory.IsEmpty() ? nullptr : *WorkingDirectory;
		StartInfo.bDetached = false;
		StartInfo.bHidden = bHidden;
		StartInfo.StdIn = ProcessInputPipe;
		StartInfo.StdOut = ProcessOutputPipe;
		StartInfo.StdErr = ProcessOutputPipe;

		Process = UE::HAL::FProcess(StartInfo);
		if (!Process)
		{
			return false;
		}
		ProcessInputPipe.CloseParentReadHandle();

		{
			FScopeLock Lock(&StateMutex);
			State = EWorkerState::Active;
			StartTimeSeconds = FPlatformTime::Seconds();
		}

		const FString ThreadName = FString::Printf(TEXT("BertaProcessBridge_%p"), this);
		Thread = FRunnableThread::Create(this, *ThreadName);
		if (Thread == nullptr)
		{
			Process.Kill(true).WaitForExit();
			Process = nullptr;
			FScopeLock Lock(&StateMutex);
			State = EWorkerState::Terminal;
			TerminalDurationSeconds = FPlatformTime::Seconds() - StartTimeSeconds;
			return false;
		}

		return true;
	}

	bool IsActive() const
	{
		FScopeLock Lock(&StateMutex);
		return State == EWorkerState::Active || State == EWorkerState::CancelRequested;
	}

	double GetDurationSeconds() const
	{
		FScopeLock Lock(&StateMutex);
		if (State == EWorkerState::NotStarted)
		{
			return 0.0;
		}
		if (State == EWorkerState::Terminal)
		{
			return TerminalDurationSeconds;
		}
		return FPlatformTime::Seconds() - StartTimeSeconds;
	}

	TOptional<int32> GetTerminalExitCode() const
	{
		FScopeLock Lock(&StateMutex);
		return TerminalExitCode;
	}

	bool EnqueueInput(const FString& Text)
	{
		FTCHARToUTF8 Utf8Message(*Text);
		const int32 PayloadBytes = Utf8Message.Length();
		FScopeLock Lock(&StateMutex);
		if (State != EWorkerState::Active
			|| bInputCloseRequested
			|| PayloadBytes > MaxPendingInputBytes - PendingInputBytes)
		{
			return false;
		}

		if (PayloadBytes > 0)
		{
			TArray<uint8> Payload;
			Payload.Append(reinterpret_cast<const uint8*>(Utf8Message.Get()), PayloadBytes);
			InputMessages.Enqueue(MoveTemp(Payload));
			PendingInputBytes += PayloadBytes;
		}
		return true;
	}

	bool RequestCloseInput()
	{
		FScopeLock Lock(&StateMutex);
		if (State != EWorkerState::Active || bInputCloseRequested)
		{
			return false;
		}
		bInputCloseRequested = true;
		return true;
	}

	bool RequestCancel(const bool bKillTree)
	{
		FScopeLock Lock(&StateMutex);
		if (State != EWorkerState::Active && State != EWorkerState::CancelRequested)
		{
			return false;
		}

		const bool bFirstRequest = State == EWorkerState::Active;
		const bool bUpgradeToKillTree = bKillTree && !bShouldKillTree;
		bShouldKillTree |= bKillTree;
		State = EWorkerState::CancelRequested;
		// Terminate from the caller, before it can wait for a worker blocked in a pipe call.
		// A later owner teardown can upgrade an earlier single-process cancellation.
		if (bFirstRequest || bUpgradeToKillTree)
		{
			Process.Kill(bShouldKillTree);
		}
		return bFirstRequest;
	}

	void StopAndWait(const bool bKillTree)
	{
		RequestCancel(bKillTree);
		if (Thread != nullptr)
		{
			Thread->WaitForCompletion();
			delete Thread;
			Thread = nullptr;
		}
	}

	virtual uint32 Run() override
	{
		for (;;)
		{
			ReadAvailableOutput();

			bool bCancel = false;
			{
				FScopeLock Lock(&StateMutex);
				if (State == EWorkerState::CancelRequested)
				{
					State = EWorkerState::Finalizing;
					bCancel = true;
				}
			}

			if (bCancel)
			{
				Process.WaitForExit();
				ReadRemainingOutput();
				Finalize(EBertaProcessFinishReason::Canceled);
				return 0;
			}

			if (!Process.IsRunning())
			{
				EBertaProcessFinishReason Reason = EBertaProcessFinishReason::Completed;
				{
					FScopeLock Lock(&StateMutex);
					if (State == EWorkerState::CancelRequested)
					{
						Reason = EBertaProcessFinishReason::Canceled;
					}
					State = EWorkerState::Finalizing;
				}

				Process.WaitForExit();
				ReadRemainingOutput();
				Finalize(Reason);
				return 0;
			}

			if (!WritePendingInput())
			{
				FPlatformProcess::Sleep(0.01f);
			}
		}
	}

	virtual void Stop() override
	{
		RequestCancel(true);
	}

private:
	enum class EWorkerState : uint8
	{
		NotStarted,
		Active,
		CancelRequested,
		Finalizing,
		Terminal
	};

	void ReadAvailableOutput()
	{
		FString Output = ProcessOutputPipe.Read();
		if (!Output.IsEmpty())
		{
			Dispatcher->EnqueueOutput(MoveTemp(Output));
		}
	}

	void ReadRemainingOutput()
	{
		for (;;)
		{
			FString Output = ProcessOutputPipe.Read();
			if (Output.IsEmpty())
			{
				return;
			}
			Dispatcher->EnqueueOutput(MoveTemp(Output));
		}
	}

	/**
	 * Writes as much queued input as the pipe accepts now. On Win64 it never waits for the child, so the
	 * worker keeps draining output from a child that answers while it reads. Returns whether bytes were written.
	 */
	bool WritePendingInput()
	{
		bool bWroteAny = false;
		for (;;)
		{
			{
				FScopeLock Lock(&StateMutex);
				if (State != EWorkerState::Active || bInputPipeClosed)
				{
					return bWroteAny;
				}
				if (CurrentInputOffset == CurrentInput.Num())
				{
					CurrentInput.Reset();
					CurrentInputOffset = 0;
					if (!InputMessages.Dequeue(CurrentInput))
					{
						if (bInputCloseRequested)
						{
							CloseInputPipe();
						}
						return bWroteAny;
					}
				}
			}

			int32 BytesWritten = 0;
			if (!WriteInputChunk(BytesWritten))
			{
				FScopeLock Lock(&StateMutex);
				bInputCloseRequested = true;
				DiscardPendingInput();
				CloseInputPipe();
				UE_LOG(LogBertaProcessBridge, Verbose, TEXT("The child process stopped accepting stdin."));
				return bWroteAny;
			}
			if (BytesWritten == 0)
			{
				return bWroteAny;
			}

			bWroteAny = true;
			CurrentInputOffset += BytesWritten;
			FScopeLock Lock(&StateMutex);
			PendingInputBytes -= BytesWritten;
		}
	}

	/** Returns false when the pipe is broken. Success with zero bytes means that the pipe is full. */
	bool WriteInputChunk(int32& OutBytesWritten)
	{
		OutBytesWritten = 0;
		// A non-blocking Win64 pipe accepts nothing, rather than a part, when a write exceeds its free space.
		for (int32 ChunkBytes = FMath::Min(CurrentInput.Num() - CurrentInputOffset, MaxInputWriteBytes);
			ChunkBytes > 0 && OutBytesWritten == 0;
			ChunkBytes /= 2)
		{
			if (!FPlatformProcess::WritePipe(
				ProcessInputPipe.NativeHandle(),
				CurrentInput.GetData() + CurrentInputOffset,
				ChunkBytes,
				&OutBytesWritten))
			{
				return false;
			}
		}
		return true;
	}

	/** Requires StateMutex. */
	void DiscardPendingInput()
	{
		PendingInputBytes -= CurrentInput.Num() - CurrentInputOffset;
		CurrentInput.Reset();
		CurrentInputOffset = 0;
		TArray<uint8> DiscardedInput;
		while (InputMessages.Dequeue(DiscardedInput))
		{
			PendingInputBytes -= DiscardedInput.Num();
		}
		check(PendingInputBytes == 0);
	}

	void CloseInputPipe()
	{
		ProcessInputPipe.CloseParentWriteHandle();
		bInputPipeClosed = true;
	}

	void Finalize(const EBertaProcessFinishReason Reason)
	{
		const TOptional<int32> ExitCode = Process.GetExitCode();
		double DurationSeconds = 0.0;
		{
			FScopeLock Lock(&StateMutex);
			DiscardPendingInput();
			TerminalDurationSeconds = FPlatformTime::Seconds() - StartTimeSeconds;
			DurationSeconds = TerminalDurationSeconds;
			TerminalExitCode = ExitCode;
			State = EWorkerState::Terminal;
		}

		Dispatcher->EnqueueFinished(
			Reason,
			ExitCode.IsSet(),
			ExitCode.Get(0),
			DurationSeconds);
	}

	FString ExecutablePath;
	FString Arguments;
	FString WorkingDirectory;
	bool bHidden = true;
	TSharedRef<FBertaProcessCallbackDispatcher, ESPMode::ThreadSafe> Dispatcher;
	UE::HAL::FInputPipe ProcessOutputPipe;
	FBertaChildInputPipe ProcessInputPipe;
	UE::HAL::FProcess Process;
	FRunnableThread* Thread = nullptr;
	TQueue<TArray<uint8>, EQueueMode::Mpsc> InputMessages;
	mutable FCriticalSection StateMutex;
	int32 PendingInputBytes = 0;
	bool bInputCloseRequested = false;
	// Worker thread only.
	TArray<uint8> CurrentInput;
	int32 CurrentInputOffset = 0;
	bool bInputPipeClosed = false;
	EWorkerState State = EWorkerState::NotStarted;
	bool bShouldKillTree = false;
	double StartTimeSeconds = 0.0;
	double TerminalDurationSeconds = 0.0;
	TOptional<int32> TerminalExitCode;
};

UBertaProcess::~UBertaProcess()
{
	SuppressCallbacksAndReleaseNativeProcess(true);
}

void UBertaProcess::BeginDestroy()
{
	SuppressCallbacksAndReleaseNativeProcess(true);
	Super::BeginDestroy();
}

bool UBertaProcess::IsRunning() const
{
	return State == EBertaProcessState::Running && NativeRunner && NativeRunner->IsActive();
}

EBertaProcessState UBertaProcess::GetState() const
{
	return State;
}

double UBertaProcess::GetDurationSeconds() const
{
	if (State == EBertaProcessState::Running && NativeRunner)
	{
		return NativeRunner->GetDurationSeconds();
	}
	return bHasFinalResult ? FinalResult.DurationSeconds : 0.0;
}

bool UBertaProcess::TryGetResult(FBertaProcessResult& OutResult) const
{
	OutResult = FBertaProcessResult{};
	if (!bHasFinalResult)
	{
		return false;
	}

	OutResult = FinalResult;
	return true;
}

bool UBertaProcess::SendString(const FString& Text)
{
	return State == EBertaProcessState::Running && NativeRunner && NativeRunner->EnqueueInput(Text);
}

bool UBertaProcess::SendLine(const FString& Line)
{
	return SendString(Line + LINE_TERMINATOR);
}

bool UBertaProcess::CloseInput()
{
	return State == EBertaProcessState::Running && NativeRunner && NativeRunner->RequestCloseInput();
}

bool UBertaProcess::Cancel(const bool bKillTree)
{
	return State == EBertaProcessState::Running && NativeRunner && NativeRunner->RequestCancel(bKillTree);
}

bool UBertaProcess::LaunchInternal(
	const FBertaProcessLaunchOptions& Options,
	UBertaProcessSubsystem* InOwnerSubsystem)
{
	check(IsInGameThread());
	check(InOwnerSubsystem != nullptr);

	State = EBertaProcessState::Running;
	bHasFinalResult = false;
	FinalResult = FBertaProcessResult{};
	OwnerSubsystem = InOwnerSubsystem;
	CallbackDispatcher = MakeShared<FBertaProcessCallbackDispatcher, ESPMode::ThreadSafe>(this);
	NativeRunner = MakeUnique<FBertaNativeProcessRunner>(Options, CallbackDispatcher.ToSharedRef());

	if (!NativeRunner->Launch())
	{
		SuppressCallbacksAndReleaseNativeProcess(false);
		State = EBertaProcessState::Canceled;
		OwnerSubsystem.Reset();
		return false;
	}

	return true;
}

void UBertaProcess::HandleNativeOutput(FString Output)
{
	check(IsInGameThread());
	if (State == EBertaProcessState::Running && !Output.IsEmpty())
	{
		OnOutput.Broadcast(this, MoveTemp(Output));
	}
}

void UBertaProcess::HandleNativeFinished(
	const EBertaProcessFinishReason Reason,
	const bool bHasExitCode,
	const int32 ExitCode,
	const double DurationSeconds)
{
	check(IsInGameThread());
	if (State != EBertaProcessState::Running)
	{
		return;
	}

	FinalResult = FBertaProcessResult{};
	FinalResult.Reason = Reason;
	FinalResult.bHasExitCode = bHasExitCode;
	FinalResult.ExitCode = bHasExitCode ? ExitCode : 0;
	FinalResult.DurationSeconds = DurationSeconds;
	bHasFinalResult = true;
	State = Reason == EBertaProcessFinishReason::Completed
		? EBertaProcessState::Completed
		: EBertaProcessState::Canceled;

	OnFinished.Broadcast(this, FinalResult);

	if (UBertaProcessSubsystem* Subsystem = OwnerSubsystem.Get())
	{
		Subsystem->NotifyProcessFinished(this);
	}
	OwnerSubsystem.Reset();

	if (CallbackDispatcher)
	{
		CallbackDispatcher->Suppress();
	}
	NativeRunner.Reset();
}

void UBertaProcess::ShutdownForOwner()
{
	check(IsInGameThread());

	double DurationSeconds = GetDurationSeconds();
	TOptional<int32> ExitCode;
	if (CallbackDispatcher)
	{
		CallbackDispatcher->Suppress();
	}
	if (NativeRunner)
	{
		NativeRunner->StopAndWait(true);
		DurationSeconds = NativeRunner->GetDurationSeconds();
		ExitCode = NativeRunner->GetTerminalExitCode();
		NativeRunner.Reset();
	}

	if (State == EBertaProcessState::Running)
	{
		State = EBertaProcessState::Canceled;
		FinalResult = FBertaProcessResult{};
		FinalResult.Reason = EBertaProcessFinishReason::Canceled;
		FinalResult.bHasExitCode = ExitCode.IsSet();
		FinalResult.ExitCode = ExitCode.Get(0);
		FinalResult.DurationSeconds = DurationSeconds;
		bHasFinalResult = true;
	}
	OwnerSubsystem.Reset();
}

void UBertaProcess::SuppressCallbacksAndReleaseNativeProcess(const bool bCancelIfActive)
{
	if (CallbackDispatcher)
	{
		CallbackDispatcher->Suppress();
	}
	if (NativeRunner)
	{
		if (bCancelIfActive)
		{
			NativeRunner->RequestCancel(true);
		}
		NativeRunner.Reset();
	}
}
