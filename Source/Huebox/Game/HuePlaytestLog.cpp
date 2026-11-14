#include "Game/HuePlaytestLog.h"

#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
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
		case EHuePlaytestEvent::Blocked:        return TEXT("red flash");
		case EHuePlaytestEvent::HelpOpened:     return TEXT("help");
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

	SessionStart = FPlatformTime::Seconds();
	bEnabled = !AExhibitManager::IsAutomatedRun() && !IsRunningCommandlet();
	if (!bEnabled)
	{
		return;
	}
	const FString Stamp = FDateTime::Now().ToString(TEXT("%Y%m%d_%H%M%S"));
	const FString Folder = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Playtest"));
	EventsPath = FPaths::Combine(Folder, FString::Printf(TEXT("Huebox_%s_events.csv"), *Stamp));
	SummaryPath = FPaths::Combine(Folder, FString::Printf(TEXT("Huebox_%s_summary.csv"), *Stamp));
	// The header goes in with the first event: a session that never plays leaves no files behind.
}

FString UHuePlaytestLog::FormatClock(double Seconds)
{
	const int32 Total = FMath::Max(0, FMath::FloorToInt(Seconds));
	return FString::Printf(TEXT("%02d:%02d"), Total / 60, Total % 60);
}

UHuePlaytestLog::FBoardStats& UHuePlaytestLog::StatsFor(const FString& Level, const FString& Board)
{
	if (FBoardStats* Found = Stats.FindByPredicate([&](const FBoardStats& S) { return S.Level == Level && S.Board == Board; }))
	{
		return *Found;
	}
	FBoardStats& Added = Stats.AddDefaulted_GetRef();
	Added.Level = Level;
	Added.Board = Board;
	return Added;
}

void UHuePlaytestLog::Record(const UObject* WorldContext, EHuePlaytestEvent Event, const AHueBoard* Board, const FString& Detail)
{
	using namespace HuePlaytestPrivate;

	if (!bEnabled || CVarPlaytestLog.GetValueOnGameThread() == 0)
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
		FBoardStats& S = StatsFor(Level, BoardName);
		if (S.FirstSeen < 0.0)
		{
			S.FirstSeen = Now;
		}
		switch (Event)
		{
		case EHuePlaytestEvent::RunStarted:    ++S.Runs; break;
		case EHuePlaytestEvent::FirstDelivery: S.FirstDelivery = S.FirstDelivery < 0.0 ? Now : S.FirstDelivery; break;
		case EHuePlaytestEvent::RunCompleted:  S.Completed = S.Completed < 0.0 ? Now : S.Completed; break;
		case EHuePlaytestEvent::Blocked:       ++S.Blocked; break;
		case EHuePlaytestEvent::HelpOpened:    ++S.Help; break;
		case EHuePlaytestEvent::Placed:        ++S.Placed; break;
		case EHuePlaytestEvent::Collected:     ++S.Collected; break;
		default: break;
		}
	}

	// Red flashes come in bursts and are counted in the summary; only the rest goes into the event list.
	if (Event != EHuePlaytestEvent::Blocked)
	{
		if (IFileManager::Get().FileSize(*EventsPath) <= 0)
		{
			// A byte-order mark first, so a spreadsheet reads the board names' "·" as UTF-8; the rows then append without.
			FFileHelper::SaveStringToFile(FString(TEXT("session_time,clock,level,board,event,run,detail")) + LINE_TERMINATOR, *EventsPath,
				FFileHelper::EEncodingOptions::ForceUTF8);
		}
		AppendLine(FString::Printf(TEXT("%s,%s,%s,%s,%s,%d,%s"), *FormatClock(Now), *Field(FDateTime::Now().ToString(TEXT("%H:%M:%S"))),
			*Field(Level), *Field(BoardName), *Field(EventName(Event)), RunCount, *Field(Detail)));
	}
	WriteSummary();
}

void UHuePlaytestLog::AppendLine(const FString& Line) const
{
	FFileHelper::SaveStringToFile(Line + LINE_TERMINATOR, *EventsPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM,
		&IFileManager::Get(), FILEWRITE_Append);
}

void UHuePlaytestLog::WriteSummary() const
{
	using namespace HuePlaytestPrivate;

	// The form's table, one row per board: start, first pulse at the receiver, completion ("-" = not yet), runs, red
	// flashes (wrong port or direction), help.
	FString Text = TEXT("level,board,start,first_pulse_at_receiver,completed,runs,red_flashes,help_opened,placed,collected") LINE_TERMINATOR;
	auto Clock = [](double Seconds) { return Seconds < 0.0 ? FString(TEXT("-")) : FormatClock(Seconds); };
	for (const FBoardStats& S : Stats)
	{
		Text += FString::Printf(TEXT("%s,%s,%s,%s,%s,%d,%d,%s,%d,%d") LINE_TERMINATOR, *Field(S.Level), *Field(S.Board), *Clock(S.FirstSeen),
			*Clock(S.FirstDelivery), *Clock(S.Completed), S.Runs, S.Blocked, S.Help > 0 ? *FString::Printf(TEXT("yes (%d)"), S.Help) : TEXT("no"),
			S.Placed, S.Collected);
	}
	FFileHelper::SaveStringToFile(Text, *SummaryPath, FFileHelper::EEncodingOptions::ForceUTF8);
}
