#include "Game/HuePlaytestLog.h"

#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

#include "Game/ExhibitManager.h"
#include "Grid/HueBoard.h"

namespace HuePlaytestPrivate
{
	TAutoConsoleVariable<int32> CVarPlaytestLog(
		TEXT("hue.PlaytestLog"), 1,
		TEXT("1: write playtest metrics to Saved/Playtest (events + per-board summary); 0: off."),
		ECVF_Default);

	/** The next tester: new files, counters from zero (typed into the console between two testers). */
	FAutoConsoleCommandWithWorld CmdNewSession(
		TEXT("hue.PlaytestNewSession"),
		TEXT("Starts a new playtest log (new CSV files, counters and clock from zero) - for the next tester."),
		FConsoleCommandWithWorldDelegate::CreateLambda([](UWorld* World)
		{
			const UGameInstance* GameInstance = World ? World->GetGameInstance() : nullptr;
			if (UHuePlaytestLog* Log = GameInstance ? GameInstance->GetSubsystem<UHuePlaytestLog>() : nullptr)
			{
				Log->StartNewSession();
			}
		}));

	const TCHAR* EventName(EHuePlaytestEvent Event)
	{
		switch (Event)
		{
		case EHuePlaytestEvent::LevelStarted:   return TEXT("level started");
		case EHuePlaytestEvent::BoardFocused:   return TEXT("board");
		case EHuePlaytestEvent::RunStarted:     return TEXT("run");
		case EHuePlaytestEvent::FirstDelivery:  return TEXT("first pulse at receiver");
		case EHuePlaytestEvent::RunCompleted:   return TEXT("complete");
		case EHuePlaytestEvent::RunFailed:      return TEXT("failed");
		case EHuePlaytestEvent::RunReset:       return TEXT("reset");
		case EHuePlaytestEvent::Blocked:        return TEXT("red flash (own module: port / direction)");
		case EHuePlaytestEvent::OtherFlash:     return TEXT("red flash (fixed block / timing / mixing)");
		case EHuePlaytestEvent::HelpOpened:     return TEXT("help opened (H)");
		case EHuePlaytestEvent::HelpClosed:     return TEXT("help hidden (H)");
		case EHuePlaytestEvent::Placed:         return TEXT("placed");
		case EHuePlaytestEvent::Collected:      return TEXT("collected");
		case EHuePlaytestEvent::LevelCompleted: return TEXT("level complete");
		default:                                return TEXT("?");
		}
	}

	/** One CSV field: quoted, inner quotes doubled. */
	FString Field(const FString& Value)
	{
		return TEXT("\"") + Value.Replace(TEXT("\""), TEXT("\"\"")) + TEXT("\"");
	}

	FString LevelName(const UObject* WorldContext)
	{
		const UWorld* World = WorldContext ? WorldContext->GetWorld() : nullptr;
		return World ? UWorld::RemovePIEPrefix(World->GetMapName()) : FString();
	}
}

void UHuePlaytestLog::Note(const UObject* WorldContext, EHuePlaytestEvent Event, const AHueBoard* Board, const FString& Detail)
{
	const UWorld* World = (WorldContext && GEngine) ? GEngine->GetWorldFromContextObject(WorldContext, EGetWorldErrorMode::ReturnNull) : nullptr;
	const UGameInstance* GameInstance = World ? World->GetGameInstance() : nullptr;
	if (UHuePlaytestLog* Log = GameInstance ? GameInstance->GetSubsystem<UHuePlaytestLog>() : nullptr)
	{
		Log->Record(WorldContext, Event, Board, Detail);
	}
}

void UHuePlaytestLog::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	bEnabled = !AExhibitManager::IsAutomatedRun() && !IsRunningCommandlet();
	StartNewSession();
}

void UHuePlaytestLog::Deinitialize()
{
	// Quitting: whatever a locked file kept from disk is written now (or to an "_unsaved" copy).
	if (bEnabled && bDirty && EventLines.Num() > 0)
	{
		WriteFiles(/*bFinal*/ true);
	}
	Super::Deinitialize();
}

void UHuePlaytestLog::StartNewSession()
{
	// The last tester's data first, if the files were locked when it changed.
	if (bEnabled && bDirty && EventLines.Num() > 0)
	{
		WriteFiles(/*bFinal*/ true);
	}
	Stats.Reset();
	EventLines.Reset();
	RunCount = 0;
	bWarnedWriteFailure = false;
	bDirty = false;
	SessionStart = FPlatformTime::Seconds();
	if (!bEnabled)
	{
		return;
	}
	const FString Stamp = FDateTime::Now().ToString(TEXT("%Y%m%d_%H%M%S"));
	const FString Folder = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Playtest")));
	EventsPath = FPaths::Combine(Folder, FString::Printf(TEXT("Huebox_%s_events.csv"), *Stamp));
	SummaryPath = FPaths::Combine(Folder, FString::Printf(TEXT("Huebox_%s_summary.csv"), *Stamp));
	// The files appear with the first event: a session that never plays leaves nothing behind. Where they go (in a
	// Shipping build Saved/ is under the user's local app data, not next to the game):
	UE_LOG(LogHuebox, Display, TEXT("HuePlaytestLog: this session writes %s and %s"), *EventsPath, *SummaryPath);
}

FString UHuePlaytestLog::FormatClock(double Seconds)
{
	const int32 Total = FMath::Max(0, FMath::FloorToInt(Seconds));
	return FString::Printf(TEXT("%02d:%02d"), Total / 60, Total % 60);
}

UHuePlaytestLog::FBoardStats& UHuePlaytestLog::StatsFor(const FString& Level, const FString& Board, bool bHelpOpenNow)
{
	if (FBoardStats* Found = Stats.FindByPredicate([&](const FBoardStats& S) { return S.Level == Level && S.Board == Board; }))
	{
		return *Found;
	}
	FBoardStats& Added = Stats.AddDefaulted_GetRef();
	Added.Level = Level;
	Added.Board = Board;
	Added.bHelpOpenWhenSeen = bHelpOpenNow;
	return Added;
}

void UHuePlaytestLog::Record(const UObject* WorldContext, EHuePlaytestEvent Event, const AHueBoard* Board, const FString& Detail)
{
	using namespace HuePlaytestPrivate;

	if (!bEnabled)
	{
		return;
	}
	// The help panel's state is followed even while the log is switched off, so rows made later start from the truth.
	// A row this very event creates takes the state from before it (a toggle as the first thing on a board).
	const bool bHelpOpenBefore = Event == EHuePlaytestEvent::LevelStarted ? true : bHelpOpen;
	if (Event == EHuePlaytestEvent::LevelStarted || Event == EHuePlaytestEvent::HelpOpened)
	{
		bHelpOpen = true; // a new level brings a new pawn, whose help panel starts open
	}
	else if (Event == EHuePlaytestEvent::HelpClosed)
	{
		bHelpOpen = false;
	}
	if (CVarPlaytestLog.GetValueOnGameThread() == 0)
	{
		return;
	}
	const double Now = FPlatformTime::Seconds() - SessionStart;
	const FString Level = LevelName(WorldContext);
	const FString BoardName = IsValid(Board) ? Board->GetBoardName() : FString();

	if (Event == EHuePlaytestEvent::RunStarted)
	{
		++RunCount;
	}

	// Per-board counters (the form's columns).
	if (!BoardName.IsEmpty())
	{
		FBoardStats& S = StatsFor(Level, BoardName, bHelpOpenBefore);
		if (S.FirstSeen < 0.0)
		{
			S.FirstSeen = Now;
		}
		// Work on the board starts with the first block placed or collected, or the first run - not with a look at it.
		const bool bWork = Event == EHuePlaytestEvent::Placed || Event == EHuePlaytestEvent::Collected || Event == EHuePlaytestEvent::RunStarted;
		if (bWork && S.Start < 0.0)
		{
			S.Start = Now;
		}
		switch (Event)
		{
		case EHuePlaytestEvent::RunStarted:    ++S.Runs; break;
		case EHuePlaytestEvent::FirstDelivery: S.FirstDelivery = S.FirstDelivery < 0.0 ? Now : S.FirstDelivery; break;
		case EHuePlaytestEvent::RunCompleted:  S.Completed = S.Completed < 0.0 ? Now : S.Completed; break;
		case EHuePlaytestEvent::Blocked:       ++S.Blocked; break;
		case EHuePlaytestEvent::OtherFlash:    ++S.OtherFlashes; break;
		case EHuePlaytestEvent::HelpOpened:    ++S.HelpOpened; break;
		case EHuePlaytestEvent::HelpClosed:    S.HelpHidden = S.HelpHidden < 0.0 ? Now : S.HelpHidden; break;
		case EHuePlaytestEvent::Placed:        ++S.Placed; break;
		case EHuePlaytestEvent::Collected:     ++S.Collected; break;
		default: break;
		}
	}

	EventLines.Add(FString::Printf(TEXT("%s,%s,%s,%s,%s,%d,%s"), *FormatClock(Now), *Field(FDateTime::Now().ToString(TEXT("%H:%M:%S"))),
		*Field(Level), *Field(BoardName), *Field(EventName(Event)), RunCount, *Field(Detail)));
	WriteFiles();
}

void UHuePlaytestLog::WriteFiles(bool bFinal)
{
	using namespace HuePlaytestPrivate;

	FString Events = TEXT("session_time,clock,level,board,event,run,detail") LINE_TERMINATOR;
	for (const FString& Line : EventLines)
	{
		Events += Line + LINE_TERMINATOR;
	}

	// The form's table, one row per board: first seen, start (first real action), first pulse at the receiver,
	// completion ("-" = not yet), runs, red flashes (on the player's own modules = port / direction placed wrong; the
	// rest - fixed blocks, timing, mixing - apart), help.
	FString Summary = TEXT("level,board,first_seen,start,first_pulse_at_receiver,completed,runs,red_flashes_own_modules,red_flashes_other,help,placed,collected") LINE_TERMINATOR;
	auto Clock = [](double Seconds) { return Seconds < 0.0 ? FString(TEXT("-")) : FormatClock(Seconds); };
	for (const FBoardStats& S : Stats)
	{
		// One help panel per pawn: how it was when this board came up, when it was hidden here, how often opened here.
		const FString Help = FString::Printf(TEXT("%s when first seen; %s; opened %d"), S.bHelpOpenWhenSeen ? TEXT("open") : TEXT("hidden"),
			S.HelpHidden < 0.0 ? TEXT("not hidden here") : *FString::Printf(TEXT("hidden %s"), *FormatClock(S.HelpHidden)), S.HelpOpened);
		Summary += FString::Printf(TEXT("%s,%s,%s,%s,%s,%s,%d,%d,%d,%s,%d,%d") LINE_TERMINATOR, *Field(S.Level), *Field(S.Board), *Clock(S.FirstSeen),
			*Clock(S.Start), *Clock(S.FirstDelivery), *Clock(S.Completed), S.Runs, S.Blocked, S.OtherFlashes, *Field(Help), S.Placed, S.Collected);
	}

	bool bEvents = FFileHelper::SaveStringToFile(Events, *EventsPath, FFileHelper::EEncodingOptions::ForceUTF8);
	bool bSummary = FFileHelper::SaveStringToFile(Summary, *SummaryPath, FFileHelper::EEncodingOptions::ForceUTF8);
	if (bFinal)
	{
		// The session ends and a file is still locked: its data goes next to it instead of being lost.
		auto Unsaved = [](const FString& Path) { return FPaths::GetPath(Path) / FPaths::GetBaseFilename(Path) + TEXT("_unsaved.csv"); };
		bEvents = bEvents || FFileHelper::SaveStringToFile(Events, *Unsaved(EventsPath), FFileHelper::EEncodingOptions::ForceUTF8);
		bSummary = bSummary || FFileHelper::SaveStringToFile(Summary, *Unsaved(SummaryPath), FFileHelper::EEncodingOptions::ForceUTF8);
	}
	bDirty = !bEvents || !bSummary;
	if (bDirty && !bWarnedWriteFailure)
	{
		// Usually the file is open in a spreadsheet: the next event writes everything again.
		bWarnedWriteFailure = true;
		UE_LOG(LogHuebox, Warning, TEXT("HuePlaytestLog: could not write %s - is it open in another program? It is written again with the next event."),
			!bEvents ? *EventsPath : *SummaryPath);
	}
	else if (!bDirty)
	{
		bWarnedWriteFailure = false;
	}
}
