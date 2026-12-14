#include "Game/ExhibitManager.h"

#include "Algo/StableSort.h"
#include "Components/SceneComponent.h"
#include "Containers/Ticker.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Pawn.h"
#include "UnrealClient.h"
#include "GameFramework/PlayerController.h"
#include "HAL/PlatformMisc.h"
#include "Misc/App.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "TimerManager.h"

#include "Audio/HueAudio.h"
#include "Blocks/HueFixedBlocks.h"
#include "Blocks/HueModuleBlocks.h"
#include "Game/HuePlaytestLog.h"
#include "Game/HueboxGameMode.h"
#include "Game/HueTutorialBuilder.h"
#include "Grid/HueBoard.h"
#include "Player/HueBuilderPawn.h"
#include "Player/HueboxPlayerController.h"
#include "Rig/ReactiveRig.h"
#include "Simulation/PulseSubsystem.h"

namespace HueExhibitPrivate
{
	/** Same per-frame clamp as the pulse simulation and Chaos (MaxPhysicsDeltaTime), so objectives, logical time
	 *  and carriage motion advance in step even on a hitch frame. */
	constexpr float MaxStepSeconds = 1.f / 30.f;

	/** An identical feedback line raised again within this window refreshes the old line instead of stacking. */
	constexpr double MergeWindowSeconds = 1.0;

	/** Self-test: delay after BeginPlay (boards are built by then), real-time safety per board. */
	constexpr float SelfTestStartDelaySeconds = 1.0f;
	constexpr float SelfTestSafetySeconds = 25.f;

	/** "20" for whole seconds, "12.5" otherwise. */
	FString FormatSeconds(float Seconds)
	{
		return FMath::IsNearlyEqual(Seconds, FMath::RoundToFloat(Seconds))
			? FString::Printf(TEXT("%.0f"), Seconds)
			: FString::Printf(TEXT("%.1f"), Seconds);
	}

	/**
	 * Would a pulse of Color leaving Start travelling Dir reach a receiver through one of its open faces, still Color?
	 * A plain walk over the layout - no simulation, no side effects: turns turn it, shifts (entered the right way)
	 * change it, delays (entered the right way) and broken bricks let it pass, empty cells too; a mixer, barrier,
	 * source, closed face, standing brick or the board's edge ends it.
	 */
	bool WouldReachReceiver(const AHueBoard& Board, FIntPoint Cell, EHueDir Dir, EHueColor Color)
	{
		const EHueColor Key = Color;
		for (int32 Step = 0; Step < 256; ++Step)
		{
			Cell += HueDir::ToOffset(Dir);
			if (!Board.IsInside(Cell))
			{
				return false;
			}
			const APulseBlock* Block = Board.GetBlockAt(Cell);
			if (!Block)
			{
				continue;
			}
			if (const AHueReceiverBlock* Receiver = Cast<AHueReceiverBlock>(Block))
			{
				return Color == Key && Receiver->GetAcceptFaces().Contains(HueDir::Opposite(Dir));
			}
			if (const AHueTurnBlock* Turn = Cast<AHueTurnBlock>(Block))
			{
				EHueDir Exit = Dir;
				if (!Turn->TryTurn(Dir, Exit))
				{
					return false;
				}
				Dir = Exit;
				continue;
			}
			if (Block->IsA<AHueColorShiftBlock>() || Block->IsA<AHueDelayBlock>())
			{
				if (Dir != Block->GetFacing())
				{
					return false;
				}
				if (const AHueColorShiftBlock* Shift = Cast<AHueColorShiftBlock>(Block))
				{
					EHueColor Shifted = Color;
					if (AHueColorShiftBlock::Apply(Color, Shift->GetFlipMask(), Shifted) != EHueShiftOutcome::Passes)
					{
						return false; // the light goes out there, or is refused (mixed)
					}
					Color = Shifted;
				}
				continue;
			}
			if (const AHueBrickBlock* Brick = Cast<AHueBrickBlock>(Block); Brick && Brick->IsBroken())
			{
				continue;
			}
			return false;
		}
		return false;
	}

	const TCHAR* StateName(EHueRunState State)
	{
		switch (State)
		{
		case EHueRunState::Build:    return TEXT("Build");
		case EHueRunState::Running:  return TEXT("Running");
		case EHueRunState::Paused:   return TEXT("Paused");
		case EHueRunState::Ended:    return TEXT("Ended");
		case EHueRunState::Complete: return TEXT("Complete");
		default:                     return TEXT("?");
		}
	}
}

AExhibitManager::AExhibitManager()
{
	// Ticks every frame even in Build (cheap): run supervision + self-test.
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = true;
	// Objectives sample the carriage after physics moved it this frame.
	PrimaryActorTick.TickGroup = TG_PostPhysics;

	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("SceneRoot"));
	SetCanBeDamaged(false);
}

AExhibitManager* AExhibitManager::Get(const UObject* WorldContext)
{
	UWorld* World = (WorldContext && GEngine)
		? GEngine->GetWorldFromContextObject(WorldContext, EGetWorldErrorMode::ReturnNull)
		: nullptr;
	if (!World)
	{
		return nullptr;
	}

	if (const AHueboxGameMode* GameMode = Cast<AHueboxGameMode>(World->GetAuthGameMode()))
	{
		AExhibitManager* Cached = GameMode->GetExhibitManager();
		if (IsValid(Cached))
		{
			return Cached;
		}
	}

	// No Huebox game mode (tests, other modes): fall back to an actor search.
	for (TActorIterator<AExhibitManager> It(World); It; ++It)
	{
		if (IsValid(*It))
		{
			return *It;
		}
	}
	return nullptr;
}

// ---- Lifetime -----------------------------------------------------------------------------------------------

void AExhibitManager::BeginPlay()
{
	Super::BeginPlay();

	ResolveSim();

	// Boards that already began play; boards spawned later register themselves from their own BeginPlay.
	if (UWorld* World = GetWorld())
	{
		for (TActorIterator<AHueBoard> It(World); It; ++It)
		{
			RegisterBoard(*It);
		}
	}
	UpdateHighlights();

	bSelfTest = FParse::Param(FCommandLine::Get(), TEXT("HueSelfTest"));
	if (bSelfTest)
	{
		UE_LOG(LogHuebox, Display, TEXT("HueSelfTest: switch found, validation starts in %.1f s"),
			HueExhibitPrivate::SelfTestStartDelaySeconds);
		GetWorldTimerManager().SetTimer(SelfTestStartTimer, this, &AExhibitManager::BeginSelfTest,
			HueExhibitPrivate::SelfTestStartDelaySeconds, false);
	}

	// Visual check: -HueShot=<file.png> [-HueShotBoard=N] [-HueShotRun=<s>] [-HueShotDelay=<s>] frames a board,
	// optionally installs its baseline solution (delays overridden) and runs it for <s> seconds, saves a screenshot and
	// quits. Use with -RenderOffscreen.
	if (FParse::Value(FCommandLine::Get(), TEXT("HueShot="), ShotPath))
	{
		GetWorldTimerManager().SetTimer(ShotTimer, this, &AExhibitManager::PrepareVisualCheck, 1.5f, false);
	}
}

void AExhibitManager::PrepareVisualCheck()
{
	int32 BoardIndex = 0;
	float RunSeconds = -1.f;
	FParse::Value(FCommandLine::Get(), TEXT("HueShotBoard="), BoardIndex);
	FParse::Value(FCommandLine::Get(), TEXT("HueShotRun="), RunSeconds);

	AHueBoard* Board = Boards.IsValidIndex(BoardIndex) ? Boards[BoardIndex].Get() : nullptr;
	APlayerController* PC = GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr;
	APawn* Pawn = PC ? PC->GetPawn() : nullptr;
	if (AHueBuilderPawn* Builder = Cast<AHueBuilderPawn>(Pawn); Builder && IsValid(Board))
	{
		// Instruction: the build view frames the board itself (same index order: GetBoards()). With -HueShotRun the
		// run below switches to the Watch view, which blends in over ViewBlendTime - shots need >= 1.5 s of run.
		Builder->FocusBoardIndex(BoardIndex, /*bSnap*/ true);
	}
	else if (Pawn && IsValid(Board))
	{
		// Sandbox: same spot as the player start of board 0: north of the grid, looking south and slightly down.
		const FVector Center = Board->GetWorldBounds().GetCenter();
		Pawn->SetActorLocation(FVector(Center.X, Board->GetActorLocation().Y + 1200.f, Pawn->GetActorLocation().Z),
			false, nullptr, ETeleportType::TeleportPhysics);
		PC->SetControlRotation(FRotator(-14.f, -90.f, 0.f));
	}

	// -HueShotInstall: the build view with the baseline solution placed (no run).
	if (RunSeconds < 0.f && IsValid(Board) && FParse::Param(FCommandLine::Get(), TEXT("HueShotInstall")))
	{
		const AHueTutorialBuilder* Builder = AHueTutorialBuilder::FindInWorld(this);
		if (const FHueBoardLayout* Layout = Builder ? Builder->FindLayoutForBoard(Board) : nullptr)
		{
			AHueTutorialBuilder::InstallSolution(Board, *Layout);
		}
	}
	if (RunSeconds >= 0.f && IsValid(Board))
	{
		const AHueTutorialBuilder* Builder = AHueTutorialBuilder::FindInWorld(this);
		if (const FHueBoardLayout* Layout = Builder ? Builder->FindLayoutForBoard(Board) : nullptr)
		{
			AHueTutorialBuilder::InstallSolution(Board, *Layout);
		}
		// -HueShotDelay=<s>: every delay of the board set to <s> (shows a mistimed attempt, e.g. a missed board).
		float ShotDelay = -1.f;
		if (FParse::Value(FCommandLine::Get(), TEXT("HueShotDelay="), ShotDelay))
		{
			Board->ForEachBlock([ShotDelay](APulseBlock& Block)
			{
				if (AHueDelayBlock* Delay = Cast<AHueDelayBlock>(&Block))
				{
					Delay->SetDelaySeconds(ShotDelay);
				}
			});
		}
		StartRun(Board);
	}
	GetWorldTimerManager().SetTimer(ShotTimer, this, &AExhibitManager::TakeVisualCheckShot, RunSeconds >= 0.f ? RunSeconds : 2.5f, false);
}

void AExhibitManager::TakeVisualCheckShot()
{
	// -HueShotMenu: the pause menu over the scene (it pauses the world).
	if (FParse::Param(FCommandLine::Get(), TEXT("HueShotMenu")))
	{
		if (AHueboxPlayerController* PC = Cast<AHueboxPlayerController>(GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr))
		{
			PC->TogglePauseMenu();
		}
	}
	// -HueShotCard=intro|done|credits: the level's opening card, its completion card or the credits over the scene.
	FString CardName;
	if (FParse::Value(FCommandLine::Get(), TEXT("HueShotCard="), CardName))
	{
		AHueboxPlayerController* PC = Cast<AHueboxPlayerController>(GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr);
		const AHueTutorialBuilder* Builder = AHueTutorialBuilder::FindInWorld(this);
		FHueCard Card;
		bool bHaveCard = false;
		if (CardName.Equals(TEXT("credits"), ESearchCase::IgnoreCase))
		{
			Card = FHueCard::MakeCredits();
			bHaveCard = true;
		}
		else if (Builder)
		{
			bHaveCard = CardName.Equals(TEXT("intro"), ESearchCase::IgnoreCase) ? Builder->MakeIntroCard(Card) : Builder->MakeCompletionCard(Card);
		}
		if (PC && bHaveCard)
		{
			PC->ShowCard(Card);
		}
	}

	// The shot is written at the end of the next rendered frame; quit a moment later. Core ticker, not a world timer:
	// those stop while the world is paused. The lambda captures nothing, so it can outlive this actor.
	FScreenshotRequest::RequestScreenshot(ShotPath, /*bShowUI*/ true, /*bAddFilenameSuffix*/ false);
	UE_LOG(LogHuebox, Display, TEXT("HueShot: requested %s"), *ShotPath);
	FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([](float)
	{
		FPlatformMisc::RequestExit(false);
		return false;
	}), 1.5f);
}

void AExhibitManager::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	// Removed mid-run while the world keeps playing: nothing could reset the attempt afterwards, so undo all of it
	// now (pulses, block buffers, receiver colour, objectives, carriage) while Sim / ActiveBoard / Boards are still set.
	if (EndPlayReason == EEndPlayReason::Destroyed && State != EHueRunState::Build)
	{
		ResetAttemptInternal(/*bQuiet*/ true);
	}

	if (UPulseSubsystem* PulseSim = Sim.Get())
	{
		PulseSim->OnFeedback.RemoveDynamic(this, &AExhibitManager::HandleSimFeedback);
	}

	GetWorldTimerManager().ClearAllTimersForObject(this);
	OnStateChanged.Clear();

	Sim.Reset();
	SelfTestBoard.Reset();
	bSelfTestActive = false;
	SelfTestCases.Empty();
	SelfTestCaseIndex = INDEX_NONE;
	ActiveBoard = nullptr;
	Boards.Empty();
	RecentFeedback.Empty();

	Super::EndPlay(EndPlayReason);
}

UPulseSubsystem* AExhibitManager::ResolveSim()
{
	if (UPulseSubsystem* Cached = Sim.Get())
	{
		return Cached;
	}

	UPulseSubsystem* Found = UPulseSubsystem::Get(this);
	if (Found)
	{
		Sim = Found;
		// Unique: ResolveSim may run again after the weak pointer was reset; never bind twice.
		Found->OnFeedback.AddUniqueDynamic(this, &AExhibitManager::HandleSimFeedback);
	}
	return Found;
}

// ---- Tick -----------------------------------------------------------------------------------------------------

void AExhibitManager::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	// Any attempt state (also Paused / Ended / Complete, where the simulation does not step and would never notice):
	// a removed board must not leave the run state, frozen pulse visuals or the editing lock behind.
	if (State != EHueRunState::Build && !IsValid(ActiveBoard))
	{
		UE_LOG(LogHuebox, Warning, TEXT("ExhibitManager: the running board was removed - resetting the attempt"));
		ResetAttemptInternal(true); // StopAndClear also recycles the pulse visuals
	}
	else if (State == EHueRunState::Running)
	{
		AHueBoard* Board = ActiveBoard;
		const float Step = FMath::Min(DeltaSeconds, HueExhibitPrivate::MaxStepSeconds);
		RunClockSeconds += Step;

		Board->TickObjectives(Step);
		RecordTraceSample();
		if (!bFirstDeliveryNoted)
		{
			// A conflict counts: both pulses did reach the receiver (exercise 2's first run is built that way).
			const AHueReceiverBlock* Receiver = Board->GetReceiver();
			if (Receiver && (Receiver->GetAppliedHistory().Num() > 0 || Receiver->GetConflicts().Num() > 0))
			{
				bFirstDeliveryNoted = true;
				const bool bApplied = Receiver->GetAppliedHistory().Num() > 0;
				UHuePlaytestLog::Note(this, EHuePlaytestEvent::FirstDelivery, Board, bApplied
					? FString::Printf(TEXT("%s at %.2f s"), HueColor::Label(Receiver->GetAppliedHistory()[0].Color), Receiver->GetAppliedHistory()[0].TimeSeconds)
					: FString::Printf(TEXT("conflict at %.2f s"), Receiver->GetConflicts()[0].TimeSeconds));
			}
		}
		const AReactiveRig* Rig = Board->GetRig();
		if (Board->AreObjectivesComplete())
		{
			HandleRunComplete();
		}
		else if (IsValid(Rig) && Rig->HasCrashed())
		{
			// Running into an unbroken stage board fails the attempt at once (no waiting for the time limit).
			HandleRunFailed(FString::Printf(TEXT("The %s ran into the %s glass before breaking it"),
				*Rig->GetPerformerName().ToLower(), HueColor::Name(Rig->GetCrashBoardColor())));
		}
		else if (GetRunTimeSeconds() >= Board->RunTimeLimitSeconds)
		{
			HandleRunTimeout();
		}
	}
	else if ((State == EHueRunState::Complete || State == EHueRunState::Ended) && !bSelfTestActive)
	{
		// A finished attempt must not lock the rest of the level: once the player walks up to (or focuses) another
		// board, the old attempt is released (quiet reset), so editing, Space and the HUD follow the player there.
		const APlayerController* PC = GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr;
		const APawn* Pawn = PC ? PC->GetPawn() : nullptr;
		AHueBoard* Near = nullptr;
		if (const AHueBuilderPawn* Builder = Cast<AHueBuilderPawn>(Pawn))
		{
			// Instruction: the board the build view now focuses (Tab), right away - not only once the camera has
			// glided over it (it may pass over a board in between).
			Near = Builder->GetFocusedBoard();
		}
		if (!IsValid(Near) && Pawn)
		{
			Near = FindBoardNear(Pawn->GetActorLocation());
		}
		if (IsValid(Near) && Near != ActiveBoard)
		{
			const FString Finished = ActiveBoard->GetBoardName();
			ResetAttemptInternal(/*bQuiet*/ true);
			PushFeedback(EHueFeedbackKind::Info,
				FString::Printf(TEXT("%s released - now at %s (Space to run)"), *Finished, *Near->GetBoardName()), Near);
		}
	}

	TickSelfTest(DeltaSeconds);
}

double AExhibitManager::GetRunTimeSeconds() const
{
	switch (State)
	{
	case EHueRunState::Running:
	case EHueRunState::Paused:
	{
		// Logical simulation time is authoritative while the simulation runs this board.
		const UPulseSubsystem* PulseSim = Sim.Get();
		if (PulseSim && PulseSim->IsRunning() && PulseSim->GetActiveBoard() == ActiveBoard.Get())
		{
			return PulseSim->GetSimTimeSeconds();
		}
		return RunClockSeconds;
	}
	case EHueRunState::Ended:
	case EHueRunState::Complete:
		return FrozenRunTimeSeconds;
	case EHueRunState::Build:
	default:
		return 0.0;
	}
}

// ---- Boards ---------------------------------------------------------------------------------------------------

void AExhibitManager::RegisterBoard(AHueBoard* Board)
{
	if (!IsValid(Board))
	{
		return;
	}

	PruneBoards();
	Boards.AddUnique(Board);

	// Progression order = west to east (Algo::StableSort: TArray::Sort would dereference the TObjectPtrs).
	Algo::StableSort(Boards, [](const TObjectPtr<AHueBoard>& A, const TObjectPtr<AHueBoard>& B)
	{
		const FVector LocA = A->GetActorLocation();
		const FVector LocB = B->GetActorLocation();
		return LocA.X != LocB.X ? LocA.X < LocB.X : LocA.Y < LocB.Y;
	});

	UpdateHighlights();
}

void AExhibitManager::PruneBoards()
{
	Boards.RemoveAll([](const TObjectPtr<AHueBoard>& Board) { return !IsValid(Board); });
}

AHueBoard* AExhibitManager::FindBoardNear(const FVector& Location, float Margin) const
{
	AHueBoard* Best = nullptr;
	double BestDistSq = TNumericLimits<double>::Max();

	for (const TObjectPtr<AHueBoard>& Board : Boards)
	{
		if (!IsValid(Board))
		{
			continue;
		}

		const FBox Bounds = Board->GetWorldBounds(Margin);
		if (!Bounds.IsValid)
		{
			continue;
		}

		// XY containment only: the player's eye height must not matter.
		if (Location.X < Bounds.Min.X || Location.X > Bounds.Max.X || Location.Y < Bounds.Min.Y || Location.Y > Bounds.Max.Y)
		{
			continue;
		}

		const FVector Center = Bounds.GetCenter();
		const double DistSq = FMath::Square(Location.X - Center.X) + FMath::Square(Location.Y - Center.Y);
		if (DistSq < BestDistSq)
		{
			BestDistSq = DistSq;
			Best = Board;
		}
	}
	return Best;
}

void AExhibitManager::UpdateHighlights()
{
	// The next exercise to do (first incomplete board in progression order) is highlighted.
	bool bHighlightGiven = false;
	for (const TObjectPtr<AHueBoard>& Board : Boards)
	{
		if (!IsValid(Board))
		{
			continue;
		}
		const bool bHighlight = !bHighlightGiven && !Board->IsCompleted();
		bHighlightGiven |= bHighlight;
		Board->SetHighlighted(bHighlight);
	}
}

// ---- Run control ----------------------------------------------------------------------------------------------

void AExhibitManager::ToggleRun(const FVector& PlayerLocation)
{
	switch (State)
	{
	case EHueRunState::Build:
		if (AHueBoard* Near = FindBoardNear(PlayerLocation))
		{
			StartRun(Near);
		}
		else
		{
			PushFeedback(EHueFeedbackKind::Warning, TEXT("Walk up to an exercise board to run it"));
		}
		break;

	case EHueRunState::Running:
		SetPaused(true);
		break;

	case EHueRunState::Paused:
		SetPaused(false);
		break;

	case EHueRunState::Ended:
	case EHueRunState::Complete:
	{
		// Rerun the board the HUD shows ("Space: replay / run again"); R returns to Build, where the panel and
		// Space follow the player to another board. The board near the player is only a fallback.
		AHueBoard* Target = ActiveBoard;
		if (!IsValid(Target))
		{
			Target = FindBoardNear(PlayerLocation);
		}
		if (IsValid(Target))
		{
			StartRun(Target);
		}
		else
		{
			ResetAttempt();
		}
		break;
	}

	default:
		break;
	}
}

bool AExhibitManager::StartRun(AHueBoard* Board)
{
	if (!IsValid(Board))
	{
		return false;
	}

	UPulseSubsystem* PulseSim = ResolveSim();
	if (!PulseSim)
	{
		PushFeedback(EHueFeedbackKind::Error, TEXT("Pulse simulation unavailable - the run cannot start"), Board);
		return false;
	}

	if (State != EHueRunState::Build)
	{
		ResetAttemptInternal(/*bQuiet*/ true);
	}

	// Boards placed by hand / spawned outside a builder are adopted here.
	RegisterBoard(Board);

	ActiveBoard = Board;
	RunClockSeconds = 0.0;
	FrozenRunTimeSeconds = 0.0;

	Board->ResetAllBlocks();
	Board->ResetObjectives();

	AReactiveRig* Rig = Board->GetRig();
	if (IsValid(Rig))
	{
		Rig->ResetRig();
	}
	else
	{
		PushFeedback(EHueFeedbackKind::Warning,
			FString::Printf(TEXT("%s has no mechanism linked - objectives cannot progress"), *Board->GetBoardName()), Board);
	}

	if (!PulseSim->StartRun(Board))
	{
		PulseSim->StopAndClear();
		ActiveBoard = nullptr;
		PushFeedback(EHueFeedbackKind::Error, FString::Printf(TEXT("%s: the run could not start"), *Board->GetBoardName()), Board);
		return false;
	}

	if (IsValid(Rig))
	{
		Rig->SetMotionActive(true);
	}

	// A new attempt: the last report goes, the motion record starts at her start position.
	RunReport.Reset();
	RunReportBoard.Reset();
	RunTrace.Reset();
	RecordTraceSample();
	bFirstDeliveryNoted = false;

	SetState(EHueRunState::Running);
	UHueAudioSubsystem::Play(this, EHueCue::RunStart);
	UHuePlaytestLog::Note(this, EHuePlaytestEvent::RunStarted, Board);
	PushFeedback(EHueFeedbackKind::Info, FString::Printf(TEXT("Run started: %s"), *Board->GetBoardName()), Board);
	return true;
}

void AExhibitManager::SetPaused(bool bInPaused)
{
	AHueBoard* Board = ActiveBoard;
	AReactiveRig* Rig = IsValid(Board) ? Board->GetRig() : nullptr;
	UPulseSubsystem* PulseSim = ResolveSim();

	if (bInPaused && State == EHueRunState::Running)
	{
		if (PulseSim)
		{
			PulseSim->SetPaused(true);
		}
		if (IsValid(Rig))
		{
			Rig->SetMotionPaused(true);
		}
		SetState(EHueRunState::Paused);
		PushFeedback(EHueFeedbackKind::Info, TEXT("Run paused - Space to resume, R to reset"), Board);
	}
	else if (!bInPaused && State == EHueRunState::Paused)
	{
		if (PulseSim)
		{
			PulseSim->SetPaused(false);
		}
		if (IsValid(Rig))
		{
			Rig->SetMotionPaused(false);
		}
		SetState(EHueRunState::Running);
		PushFeedback(EHueFeedbackKind::Info, TEXT("Run resumed"), Board);
	}
}

void AExhibitManager::ResetAttempt()
{
	ResetAttemptInternal(/*bQuiet*/ false);
}

void AExhibitManager::ResetAttemptInternal(bool bQuiet)
{
	// 1. Pulses, held signals and every queued event (delay releases, mixer timeouts) go first, so nothing can
	//    call back into a block while it is being reset.
	if (UPulseSubsystem* PulseSim = ResolveSim())
	{
		PulseSim->StopAndClear();
	}

	AHueBoard* Board = ActiveBoard;
	const bool bHadAttempt = IsValid(Board) || State != EHueRunState::Build;

	if (IsValid(Board))
	{
		// 2. Block buffers / colours, goal flags, carriage. The layout (cells, facings, delays) is kept.
		Board->ResetAllBlocks();
		Board->ResetObjectives();
		if (AReactiveRig* Rig = Board->GetRig(); IsValid(Rig))
		{
			Rig->ResetRig();
		}
	}
	else
	{
		// Nothing to undo: still bring every carriage home, quietly.
		for (const TObjectPtr<AHueBoard>& Each : Boards)
		{
			if (!IsValid(Each))
			{
				continue;
			}
			if (AReactiveRig* Rig = Each->GetRig(); IsValid(Rig))
			{
				Rig->ResetRig();
			}
		}
	}

	ActiveBoard = nullptr;
	RunClockSeconds = 0.0;
	FrozenRunTimeSeconds = 0.0;
	EndReason.Reset();
	SetState(EHueRunState::Build);

	if (!bQuiet && bHadAttempt)
	{
		UHueAudioSubsystem::Play(this, EHueCue::RunReset);
		UHuePlaytestLog::Note(this, EHuePlaytestEvent::RunReset, Board);
		PushFeedback(EHueFeedbackKind::Info, TEXT("Reset - layout kept"), Board);
	}
}

void AExhibitManager::SetState(EHueRunState NewState)
{
	if (State == NewState)
	{
		return;
	}

	UE_LOG(LogHuebox, Log, TEXT("ExhibitManager: %s -> %s"),
		HueExhibitPrivate::StateName(State), HueExhibitPrivate::StateName(NewState));
	State = NewState;
	OnStateChanged.Broadcast(NewState);
}

void AExhibitManager::HandleRunComplete()
{
	AHueBoard* Board = ActiveBoard;

	// Capture before the simulation is cleared (it may reset its clock).
	FrozenRunTimeSeconds = GetRunTimeSeconds();
	SetState(EHueRunState::Complete);

	if (UPulseSubsystem* PulseSim = Sim.Get())
	{
		PulseSim->StopAndClear();
	}

	// Boards stay completed for the whole visit (replays included): the level is done only at the moment its last
	// incomplete board completes - not on every replay afterwards.
	const bool bLevelWasDone = AreAllBoardsCompleted();
	if (IsValid(Board))
	{
		// The carriage is NOT frozen: the apparatus finishes its own performance (GDD 4 "the completed apparatus
		// performs the ending itself") - it coasts on into the end stop or has already braked. Reset restores it.
		Board->SetCompleted(true);
		PushFeedback(EHueFeedbackKind::Success, FString::Printf(TEXT("%s complete!"), *Board->GetBoardName()), Board);
	}

	// That moment gets the bigger flourish, and - once the performance has played out - the level's card.
	const bool bLevelDone = !bLevelWasDone && AreAllBoardsCompleted();
	UHueAudioSubsystem::Play(this, bLevelDone ? EHueCue::LevelComplete : EHueCue::BoardComplete);
	UHuePlaytestLog::Note(this, EHuePlaytestEvent::RunCompleted, Board, FString::Printf(TEXT("%.2f s"), FrozenRunTimeSeconds));
	if (bLevelDone)
	{
		UHuePlaytestLog::Note(this, EHuePlaytestEvent::LevelCompleted);
	}
	if (bLevelDone && !bCompletionCardShown && !bSelfTestActive && !IsAutomatedRun())
	{
		bCompletionCardShown = true;
		GetWorldTimerManager().SetTimer(CompletionCardTimer, this, &AExhibitManager::ShowCompletionCard, 3.5f, false);
	}
	UpdateHighlights();
}

void AExhibitManager::ShowCompletionCard()
{
	const AHueTutorialBuilder* Builder = AHueTutorialBuilder::FindInWorld(this);
	AHueboxPlayerController* PC = Cast<AHueboxPlayerController>(GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr);
	FHueCard Card;
	if (Builder && PC && Builder->MakeCompletionCard(Card))
	{
		PC->ShowCard(Card);
	}
}

bool AExhibitManager::IsAutomatedRun()
{
	// The command line is fixed for the process: parse it once (this is asked for every sound played).
	static const bool bAutomatedCommandLine = []()
	{
		FString ShotPath;
		return FParse::Param(FCommandLine::Get(), TEXT("HueSelfTest")) || FParse::Value(FCommandLine::Get(), TEXT("HueShot="), ShotPath);
	}();
	return GIsAutomationTesting || bAutomatedCommandLine;
}

bool AExhibitManager::AreAllBoardsCompleted() const
{
	bool bAny = false;
	for (const TObjectPtr<AHueBoard>& Board : Boards)
	{
		if (!IsValid(Board))
		{
			continue;
		}
		// A board without objectives (the sandbox) is never "done".
		if (!Board->IsCompleted() || Board->GetObjectives().Num() == 0)
		{
			return false;
		}
		bAny = true;
	}
	return bAny;
}

void AExhibitManager::HandleRunTimeout()
{
	AHueBoard* Board = ActiveBoard;
	AReactiveRig* Rig = IsValid(Board) ? Board->GetRig() : nullptr;
	const float LimitSeconds = IsValid(Board) ? Board->RunTimeLimitSeconds : 20.f;
	const float Fraction = IsValid(Rig) ? Rig->GetCarriageFraction() : 0.f;

	FrozenRunTimeSeconds = GetRunTimeSeconds();
	SetState(EHueRunState::Ended);

	if (UPulseSubsystem* PulseSim = Sim.Get())
	{
		PulseSim->StopAndClear();
	}
	if (IsValid(Rig))
	{
		// Kept visible (not reset) so the player can see how far this attempt got.
		Rig->FreezeMotion();
	}

	// A board without objectives (the sandbox) has nothing to fail: its run simply ends.
	if (IsValid(Board) && Board->GetObjectives().Num() == 0)
	{
		EndReason = FString::Printf(TEXT("Free run over (%s s)"), *HueExhibitPrivate::FormatSeconds(LimitSeconds));
		PushFeedback(EHueFeedbackKind::Info, FString::Printf(TEXT("%s - press R to reset, Space to run again."), *EndReason), Board);
		return;
	}

	EndReason = FString::Printf(TEXT("Time limit (%s s) reached"), *HueExhibitPrivate::FormatSeconds(LimitSeconds));
	UHueAudioSubsystem::Play(this, EHueCue::RunFailed);
	PushFeedback(EHueFeedbackKind::Error,
		FString::Printf(TEXT("%s - %s stopped at %d%% of the track. Press R to reset."),
			*EndReason, IsValid(Rig) ? *Rig->GetPerformerName().ToLower() : TEXT("carriage"),
			FMath::RoundToInt(Fraction * 100.f)),
		Board);
	BuildRunReport(/*bCrashed*/ false);
}

void AExhibitManager::HandleRunFailed(const FString& Reason)
{
	AHueBoard* Board = ActiveBoard;
	AReactiveRig* Rig = IsValid(Board) ? Board->GetRig() : nullptr;

	FrozenRunTimeSeconds = GetRunTimeSeconds();
	EndReason = Reason;
	SetState(EHueRunState::Ended);

	// A key colour still on its way - travelling, or held back in a delay - is cleared with the run: the report needs to
	// know it existed (a key that would have come too late is not a missing key). Only one whose way on really ends at
	// an open face of the receiver counts (a misrouted key is a routing problem, not a timing one).
	PendingKeysAtEnd.Reset();
	if (IsValid(Board))
	{
		CollectPendingKeys(*Board, Sim.Get(), PendingKeysAtEnd);
	}

	if (UPulseSubsystem* PulseSim = Sim.Get())
	{
		PulseSim->StopAndClear();
	}
	if (IsValid(Rig))
	{
		// Kept visible (not reset): the performer lies where the attempt failed.
		Rig->FreezeMotion();
	}

	PushFeedback(EHueFeedbackKind::Error, FString::Printf(TEXT("%s. Press R to reset."), *Reason), Board);
	BuildRunReport(/*bCrashed*/ IsValid(Rig) && Rig->HasCrashed());
}

void AExhibitManager::CollectPendingKeys(AHueBoard& Board, const UPulseSubsystem* PulseSim, TArray<EHueColor>& OutKeys)
{
	// Travelling pulses (the simulation runs this board) and pulses held back in delays.
	if (PulseSim && PulseSim->GetActiveBoard() == &Board)
	{
		TArray<FHuePulseSnapshot> Travelling;
		PulseSim->GetPulseSnapshots(Travelling);
		for (const FHuePulseSnapshot& Pulse : Travelling)
		{
			if (!HueColor::DrivesRig(Pulse.Color) && HueExhibitPrivate::WouldReachReceiver(Board, Pulse.FromCell, Pulse.Direction, Pulse.Color))
			{
				OutKeys.AddUnique(Pulse.Color);
			}
		}
	}
	Board.ForEachBlock([&Board, &OutKeys](APulseBlock& Block)
	{
		const AHueDelayBlock* Delay = Cast<AHueDelayBlock>(&Block);
		if (Delay && Delay->IsHolding() && !HueColor::DrivesRig(Delay->GetHeldColor())
			&& HueExhibitPrivate::WouldReachReceiver(Board, Delay->GetCell(), Delay->GetFacing(), Delay->GetHeldColor()))
		{
			OutKeys.AddUnique(Delay->GetHeldColor());
		}
	});
}

void AExhibitManager::RecordTraceSample()
{
	const AHueBoard* Board = ActiveBoard;
	const AReactiveRig* Rig = IsValid(Board) ? Board->GetRig() : nullptr;
	if (!IsValid(Rig))
	{
		return;
	}
	FHueTraceSample Sample;
	Sample.TimeSeconds = static_cast<float>(GetRunTimeSeconds());
	Sample.Fraction = Rig->GetCarriageFraction();
	Sample.Speed = Rig->GetCarriageSpeed();
	// A 20 s run at a high frame rate is a few thousand samples - plain floats, nothing to clean up.
	RunTrace.Add(Sample);
}

void AExhibitManager::BuildRunReport(bool bCrashed)
{
	RunReport.Reset();
	AHueBoard* Board = ActiveBoard;
	RunReportBoard = Board;
	RunReportEndedAt = static_cast<float>(FrozenRunTimeSeconds);
	if (!IsValid(Board) || Board->GetObjectives().Num() == 0)
	{
		return;
	}

	HueRunReport::FInput In;
	In.Objectives = Board->GetObjectives();
	In.CurrentObjective = Board->GetCurrentObjectiveIndex();
	if (const AHueReceiverBlock* Receiver = Board->GetReceiver())
	{
		In.History = Receiver->GetAppliedHistory();
		In.Conflicts = Receiver->GetConflicts();
	}
	In.Trace = RunTrace;
	In.RunSeconds = RunReportEndedAt;
	In.TimeLimitSeconds = Board->RunTimeLimitSeconds;
	In.CrashSeconds = bCrashed ? RunReportEndedAt : -1.f;
	In.PendingKeys = bCrashed ? PendingKeysAtEnd : TArray<EHueColor>();
	const AReactiveRig* Rig = Board->GetRig();
	if (IsValid(Rig))
	{
		In.TrackLength = Rig->GetTrackLength();
		In.BrakeDamping = Rig->BrakeDamping;
		In.Performer = Rig->GetPerformerName().ToLower();
		// What-if runs on this rig's model; used synchronously by Build below, while the rig is alive.
		In.Predict = HueRunReport::MakePredictor(*Rig, In.Objectives, Board->RunTimeLimitSeconds);
	}
	RunReport = HueRunReport::Build(In).Lines;

	for (const HueRunReport::FLine& Line : RunReport)
	{
		if (bSelfTestActive)
		{
			UE_LOG(LogHuebox, Display, TEXT("HueSelfTest:   report: %s"), *Line.Text);
		}
		else
		{
			UE_LOG(LogHuebox, Log, TEXT("[Report] %s"), *Line.Text);
		}
	}
	// What happened and what to change also go to the feedback list, so they are read right away in the watch view.
	if (!bSelfTestActive)
	{
		for (int32 Index = 0; Index < RunReport.Num() && Index < 2; ++Index)
		{
			PushFeedback(RunReport[Index].Kind, RunReport[Index].Text, Board);
		}
	}
	// Every failed attempt, with why and by how much, for the playtest notes.
	UHuePlaytestLog::Note(this, EHuePlaytestEvent::RunFailed, Board, RunReport.Num() > 0
		? FString::Printf(TEXT("%s | %s"), *EndReason, *RunReport[0].Text) : EndReason);
}

const TArray<HueRunReport::FLine>& AExhibitManager::GetRunReportFor(const AHueBoard* Board) const
{
	static const TArray<HueRunReport::FLine> None;
	return (Board && RunReportBoard.Get() == Board) ? RunReport : None;
}

// ---- Feedback -------------------------------------------------------------------------------------------------

void AExhibitManager::PushFeedback(EHueFeedbackKind Kind, const FString& Message, AHueBoard* Board)
{
	FHueFeedback Line;
	Line.Kind = Kind;
	Line.Message = Message;
	Line.Board = Board;
	const UWorld* World = GetWorld();
	Line.RealTimeSeconds = World ? World->GetRealTimeSeconds() : 0.0;

	// Player-facing "errors" are gameplay outcomes, not engine errors: log them as warnings.
	if (Kind == EHueFeedbackKind::Warning || Kind == EHueFeedbackKind::Error)
	{
		UE_LOG(LogHuebox, Warning, TEXT("[Exhibit] %s"), *Message);
	}
	else
	{
		UE_LOG(LogHuebox, Log, TEXT("[Exhibit] %s"), *Message);
	}

	AppendFeedback(Line);
}

void AExhibitManager::HandleSimFeedback(const FHueFeedback& Feedback)
{
	// Already logged by the subsystem; only mirrored into the HUD ring here.
	FHueFeedback Line = Feedback;
	if (Line.RealTimeSeconds <= 0.0)
	{
		if (const UWorld* World = GetWorld())
		{
			Line.RealTimeSeconds = World->GetRealTimeSeconds();
		}
	}
	AppendFeedback(Line);
}

void AExhibitManager::AppendFeedback(const FHueFeedback& Line)
{
	if (RecentFeedback.Num() > 0)
	{
		FHueFeedback& Last = RecentFeedback.Last();
		if (Last.Kind == Line.Kind
			&& Last.Message.Equals(Line.Message, ESearchCase::CaseSensitive)
			&& Line.RealTimeSeconds - Last.RealTimeSeconds <= HueExhibitPrivate::MergeWindowSeconds)
		{
			Last.RealTimeSeconds = Line.RealTimeSeconds;
			return;
		}
	}

	RecentFeedback.Add(Line);

	const int32 MaxLines = FMath::Max(1, MaxFeedbackLines);
	if (RecentFeedback.Num() > MaxLines)
	{
		RecentFeedback.RemoveAt(0, RecentFeedback.Num() - MaxLines, EAllowShrinking::No);
	}
}

// ---- Self-test (graybox validation) ---------------------------------------------------------------------------

void AExhibitManager::BeginSelfTest()
{
	if (bSelfTestActive)
	{
		UE_LOG(LogHuebox, Warning, TEXT("HueSelfTest: already running"));
		return;
	}

	GetWorldTimerManager().ClearTimer(SelfTestStartTimer);
	PruneBoards();

	bSelfTestActive = true;
	SelfTestCaseIndex = INDEX_NONE;
	SelfTestBoard.Reset();
	SelfTestWait = 0.f;
	SelfTestPassed = 0;
	SelfTestFailed = 0;
	SweepWorking.Reset();
	SweepTried.Reset();

	// -HueSelfTestSweep[=N]: N delay steps either side of every solution delay (bare switch: 2).
	int32 SweepSteps = 0;
	if (FParse::Value(FCommandLine::Get(), TEXT("HueSelfTestSweep="), SweepSteps))
	{
		SweepSteps = FMath::Clamp(SweepSteps, 0, 24);
	}
	else if (FParse::Param(FCommandLine::Get(), TEXT("HueSelfTestSweep")))
	{
		SweepSteps = 2;
	}

	// Every baseline first (the pass / fail verdict), then the sweep runs.
	SelfTestCases.Reset();
	for (int32 Index = 0; Index < Boards.Num(); ++Index)
	{
		FSelfTestCase& Baseline = SelfTestCases.AddDefaulted_GetRef();
		Baseline.BoardIndex = Index;
	}
	const AHueTutorialBuilder* Builder = AHueTutorialBuilder::FindInWorld(this);
	for (int32 Index = 0; SweepSteps > 0 && Index < Boards.Num(); ++Index)
	{
		const FHueBoardLayout* Layout = (Builder && IsValid(Boards[Index])) ? Builder->FindLayoutForBoard(Boards[Index]) : nullptr;
		if (!Layout)
		{
			continue;
		}
		for (const FHueBlockSpec& Spec : Layout->SolutionBlocks)
		{
			if (Spec.Kind != EHueBlockKind::Delay)
			{
				continue;
			}
			for (int32 Step = -SweepSteps; Step <= SweepSteps; ++Step)
			{
				const float Seconds = Spec.DelaySeconds + Step * AHueDelayBlock::DelayStep;
				if (Step != 0 && Seconds >= AHueDelayBlock::MinDelay - UE_KINDA_SMALL_NUMBER && Seconds <= AHueDelayBlock::MaxDelay + UE_KINDA_SMALL_NUMBER)
				{
					FSelfTestCase& Sweep = SelfTestCases.AddDefaulted_GetRef();
					Sweep.BoardIndex = Index;
					Sweep.DelayCell = Spec.Cell;
					Sweep.DelaySeconds = Seconds;
				}
			}
		}
	}

	UE_LOG(LogHuebox, Display, TEXT("HueSelfTest: validating %d board(s) with their baseline solutions (%d sweep run(s), %d step(s) either side)"),
		Boards.Num(), SelfTestCases.Num() - Boards.Num(), SweepSteps);
	if (Boards.Num() == 0)
	{
		UE_LOG(LogHuebox, Warning, TEXT("HueSelfTest: no boards registered - nothing to validate"));
	}

	StartNextSelfTestBoard();
}

FString AExhibitManager::SweepKey(const FSelfTestCase& Case) const
{
	const AHueBoard* Board = Boards.IsValidIndex(Case.BoardIndex) ? Boards[Case.BoardIndex].Get() : nullptr;
	return FString::Printf(TEXT("%s D(%d,%d)"), IsValid(Board) ? *Board->GetBoardName() : TEXT("<missing board>"),
		Case.DelayCell.X, Case.DelayCell.Y);
}

void AExhibitManager::StartNextSelfTestBoard()
{
	for (++SelfTestCaseIndex; SelfTestCases.IsValidIndex(SelfTestCaseIndex); ++SelfTestCaseIndex)
	{
		const FSelfTestCase& Case = SelfTestCases[SelfTestCaseIndex];
		AHueBoard* Board = Boards.IsValidIndex(Case.BoardIndex) ? Boards[Case.BoardIndex].Get() : nullptr;
		SelfTestBoard = Board;
		SelfTestWait = 0.f;

		if (!IsValid(Board))
		{
			FinishSelfTestBoard(false, TEXT("board is no longer valid"));
			continue;
		}

		ResetAttempt();

		const AHueTutorialBuilder* Builder = AHueTutorialBuilder::FindInWorld(this);
		if (const FHueBoardLayout* Layout = Builder ? Builder->FindLayoutForBoard(Board) : nullptr)
		{
			AHueTutorialBuilder::InstallSolution(Board, *Layout);
		}
		else
		{
			UE_LOG(LogHuebox, Warning, TEXT("HueSelfTest: no layout known for %s - running its current layout"),
				*Board->GetBoardName());
		}

		if (Case.IsSweep())
		{
			AHueDelayBlock* Delay = Cast<AHueDelayBlock>(Board->GetBlockAt(Case.DelayCell));
			if (!Delay)
			{
				FinishSelfTestBoard(false, TEXT("no solution delay on that cell"));
				continue;
			}
			Delay->SetDelaySeconds(Case.DelaySeconds);
		}

		if (StartRun(Board))
		{
			return; // TickSelfTest waits for the result.
		}
		FinishSelfTestBoard(false, TEXT("the run could not start"));
	}

	FinishSelfTest();
}

void AExhibitManager::TickSelfTest(float /*DeltaSeconds*/)
{
	if (!bSelfTestActive)
	{
		return;
	}

	// Real (undilated, unclamped) frame time for the safety limit.
	SelfTestWait += static_cast<float>(FApp::GetDeltaTime());

	if (!SelfTestBoard.IsValid())
	{
		FinishSelfTestBoard(false, TEXT("board was destroyed during the run"));
		StartNextSelfTestBoard();
		return;
	}

	switch (State)
	{
	case EHueRunState::Complete:
		FinishSelfTestBoard(true, FString());
		StartNextSelfTestBoard();
		break;

	case EHueRunState::Ended:
		FinishSelfTestBoard(false, EndReason.IsEmpty() ? FString(TEXT("the run ended before all objectives were met")) : EndReason);
		StartNextSelfTestBoard();
		break;

	case EHueRunState::Build:
		FinishSelfTestBoard(false, TEXT("the run was reset externally"));
		StartNextSelfTestBoard();
		break;

	case EHueRunState::Running:
	case EHueRunState::Paused:
	default:
	{
		const AHueBoard* Board = SelfTestBoard.Get();
		const float Safety = FMath::Max(HueExhibitPrivate::SelfTestSafetySeconds, Board->RunTimeLimitSeconds + 5.f);
		if (SelfTestWait > Safety)
		{
			FinishSelfTestBoard(false, FString::Printf(TEXT("no result after %.0f s real time"), Safety));
			StartNextSelfTestBoard();
		}
		break;
	}
	}
}

void AExhibitManager::FinishSelfTestBoard(bool bPassed, const FString& Reason)
{
	AHueBoard* Board = SelfTestBoard.Get();
	const FString Name = IsValid(Board) ? Board->GetBoardName() : FString(TEXT("<missing board>"));
	const AReactiveRig* Rig = IsValid(Board) ? Board->GetRig() : nullptr;
	const float Fraction = IsValid(Rig) ? Rig->GetCarriageFraction() : 0.f;
	const float MaxFraction = IsValid(Rig) ? Rig->GetAttemptMaxFraction() : 0.f;
	const double RunTime = GetRunTimeSeconds();

	// A sweep run only records where the timing window ends: one line, never a failure.
	if (SelfTestCases.IsValidIndex(SelfTestCaseIndex) && SelfTestCases[SelfTestCaseIndex].IsSweep())
	{
		const FSelfTestCase& Case = SelfTestCases[SelfTestCaseIndex];
		const FString Key = SweepKey(Case);
		const FString Value = FString::Printf(TEXT("%.2f"), Case.DelaySeconds);
		SweepTried.FindOrAdd(Key).Add(Value);
		if (bPassed)
		{
			SweepWorking.FindOrAdd(Key).Add(Value);
		}
		UE_LOG(LogHuebox, Display, TEXT("HueSelfTest: SWEEP %s=%ss %s t=%.2f fraction=%.3f max=%.3f%s%s"), *Key, *Value,
			bPassed ? TEXT("PASS") : TEXT("FAIL"), RunTime, Fraction, MaxFraction,
			bPassed ? TEXT("") : TEXT(" - "), bPassed ? TEXT("") : *Reason);
		ResetAttempt();
		return;
	}

	UE_LOG(LogHuebox, Display, TEXT("HueSelfTest: %s %s t=%.2f fraction=%.3f max=%.3f"),
		bPassed ? TEXT("PASS") : TEXT("FAIL"), *Name, RunTime, Fraction, MaxFraction);

	if (!bPassed)
	{
		UE_LOG(LogHuebox, Display, TEXT("HueSelfTest:   reason: %s"), *Reason);

		if (IsValid(Board))
		{
			UE_LOG(LogHuebox, Display, TEXT("HueSelfTest:   objective %d/%d"),
				Board->GetCurrentObjectiveIndex(), Board->GetObjectives().Num());

			if (const AHueReceiverBlock* Receiver = Board->GetReceiver())
			{
				FString History;
				for (const FHueColorEvent& Event : Receiver->GetAppliedHistory())
				{
					History += FString::Printf(TEXT(" %s@%.2fs"), HueColor::Label(Event.Color), Event.TimeSeconds);
				}
				UE_LOG(LogHuebox, Display, TEXT("HueSelfTest:   receiver applied:%s conflicts=%d"),
					History.IsEmpty() ? TEXT(" none") : *History, Receiver->GetConflictCount());
			}
		}

		// The run log survives StopAndClear (it is cleared on the next StartRun).
		if (const UPulseSubsystem* PulseSim = Sim.Get())
		{
			const TArray<FHueFeedback>& FeedbackLog = PulseSim->GetRunFeedbackLog();
			for (int32 Index = FMath::Max(0, FeedbackLog.Num() - 8); Index < FeedbackLog.Num(); ++Index)
			{
				UE_LOG(LogHuebox, Display, TEXT("HueSelfTest:   sim: %s"), *FeedbackLog[Index].Message);
			}
		}
	}

	if (bPassed)
	{
		++SelfTestPassed;
	}
	else
	{
		++SelfTestFailed;
	}

	PushFeedback(bPassed ? EHueFeedbackKind::Success : EHueFeedbackKind::Error,
		FString::Printf(TEXT("Self-test %s: %s"), bPassed ? TEXT("PASS") : TEXT("FAIL"), *Name), Board);

	ResetAttempt();
}

void AExhibitManager::FinishSelfTest()
{
	bSelfTestActive = false;
	SelfTestCaseIndex = INDEX_NONE;
	SelfTestBoard.Reset();

	// The timing windows: for each swept delay, the settings that still complete (the baseline always does when the
	// board passed).
	for (const TPair<FString, TArray<FString>>& Tried : SweepTried)
	{
		const TArray<FString>* Working = SweepWorking.Find(Tried.Key);
		UE_LOG(LogHuebox, Display, TEXT("HueSelfTest: WINDOW %s tried [%s] completes at [%s] (plus the baseline)"), *Tried.Key,
			*FString::Join(Tried.Value, TEXT(" ")), Working ? *FString::Join(*Working, TEXT(" ")) : TEXT(""));
	}

	UE_LOG(LogHuebox, Display, TEXT("HueSelfTest: SUMMARY passed=%d failed=%d"), SelfTestPassed, SelfTestFailed);

	// Only a command-line validation run quits; a manual BeginSelfTest() just reports.
	if (bSelfTest)
	{
		FPlatformMisc::RequestExit(false, TEXT("AExhibitManager::FinishSelfTest"));
	}
}
