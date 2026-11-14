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
	/** The first colour of a run reached the receiver. */
	FirstDelivery,
	RunCompleted,
	RunFailed,
	RunReset,
	/** A block flashed red: a pulse met a closed port / wrong direction. */
	Blocked,
	HelpOpened,
	Placed,
	Collected,
	LevelCompleted
};

/**
 * Playtest metrics, written as two CSV files under Saved/Playtest/ for the whole play session (it lives in the game
 * instance, across levels): every event with its session time, and one summary row per board with the columns of
 * ProjectManagement/Playtest_Form.md - start time, first pulse at the receiver, completion time, runs, red flashes,
 * help - so the facilitator copies numbers instead of timing by hand. The summary is rewritten after every change, so a
 * crash or a closed window loses nothing.
 * Off in automated runs (tests, -HueSelfTest, -HueShot) and with hue.PlaytestLog 0.
 */
UCLASS()
class HUEBOX_API UHuePlaytestLog : public UGameInstanceSubsystem
{
	GENERATED_BODY()

public:
	/** Records Event (Board: the board it happened on, if any). No-op without a game instance or when off. */
	static void Note(const UObject* WorldContext, EHuePlaytestEvent Event, const AHueBoard* Board = nullptr, const FString& Detail = FString());

	virtual void Initialize(FSubsystemCollectionBase& Collection) override;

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
		double FirstSeen = -1.0;
		double FirstDelivery = -1.0;
		double Completed = -1.0;
		int32 Runs = 0;
		int32 Blocked = 0;
		int32 Help = 0;
		int32 Placed = 0;
		int32 Collected = 0;
	};
	FBoardStats& StatsFor(const FString& Level, const FString& Board);
	void WriteSummary() const;
	void AppendLine(const FString& Line) const;

	TArray<FBoardStats> Stats;
	double SessionStart = 0.0;
	FString EventsPath;
	FString SummaryPath;
	bool bEnabled = false;
	/** Runs started this session, numbered for the event rows. */
	int32 RunCount = 0;
};
