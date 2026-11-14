#pragma once

#include "CoreMinimal.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "HuePlaytestLog.generated.h"

class AHueBoard;

/** What the playtest log records. */
UENUM()
enum class EHuePlaytestEvent : uint8
{
	LevelStarted,
	BoardFocused,
	RunStarted,
	/** The first colour of a run reached the receiver (a same-time conflict counts: both pulses got there). */
	FirstDelivery,
	RunCompleted,
	RunFailed,
	RunReset,
	/** A red flash on one of the player's own modules: a closed port or the wrong direction (placed wrong). */
	Blocked,
	/** Any other red flash: a fixed block refusing a pulse, a conflict at the receiver, an occupied delay, a mixer that failed. */
	OtherFlash,
	/** The help panel was opened (H) / hidden. It starts open. */
	HelpOpened,
	HelpClosed,
	Placed,
	Collected,
	LevelCompleted
};

/**
 * Playtest metrics, written as two CSV files under Saved/Playtest/ for one tester's session (it lives in the game
 * instance, across levels): every event with its session time, and one summary row per board with the columns of
 * ProjectManagement/Playtest_Form.md - start (the first real action on the board), first pulse at the receiver,
 * completion, runs, red flashes (on the player's own modules; the rest apart), help - so the facilitator copies
 * numbers instead of timing by hand. Both files are rewritten whole after every event (kept in memory), so neither a
 * crash nor a CSV open in a spreadsheet loses anything.
 * Next tester: restart the game, or console command hue.PlaytestNewSession. Off in automated runs (tests, -HueSelfTest,
 * -HueShot) and with hue.PlaytestLog 0.
 */
UCLASS()
class HUEBOX_API UHuePlaytestLog : public UGameInstanceSubsystem
{
	GENERATED_BODY()

public:
	/** Records Event (Board: the board it happened on, if any). No-op without a game instance or when off. */
	static void Note(const UObject* WorldContext, EHuePlaytestEvent Event, const AHueBoard* Board = nullptr, const FString& Detail = FString());

	virtual void Initialize(FSubsystemCollectionBase& Collection) override;

	/** A fresh session (new files, counters from zero, clock from now): the next tester. */
	void StartNewSession();

	const FString& GetEventsPath() const { return EventsPath; }
	const FString& GetSummaryPath() const { return SummaryPath; }

	/** "mm:ss" of a session time (seconds). */
	static FString FormatClock(double Seconds);

protected:
	void Record(const UObject* WorldContext, EHuePlaytestEvent Event, const AHueBoard* Board, const FString& Detail);

	/** Counters of one board, in the order boards were first met. */
	struct FBoardStats
	{
		FString Level;
		FString Board;
		/** First time the board was on screen (focus) / first real action on it (place, collect, run). */
		double FirstSeen = -1.0;
		double Start = -1.0;
		double FirstDelivery = -1.0;
		double Completed = -1.0;
		int32 Runs = 0;
		int32 Blocked = 0;
		int32 OtherFlashes = 0;
		double HelpHidden = -1.0;
		int32 HelpReopened = 0;
		int32 Placed = 0;
		int32 Collected = 0;
	};
	FBoardStats& StatsFor(const FString& Level, const FString& Board);
	/** Rewrites both files (with a byte-order mark, so a spreadsheet reads the boards' "·" as UTF-8). */
	void WriteFiles();

	TArray<FBoardStats> Stats;
	TArray<FString> EventLines;
	double SessionStart = 0.0;
	FString EventsPath;
	FString SummaryPath;
	bool bEnabled = false;
	/** A failed write (e.g. the file is open in a spreadsheet) is reported once; the next event retries. */
	bool bWarnedWriteFailure = false;
	/** Runs started this session, numbered for the event rows. */
	int32 RunCount = 0;
};
