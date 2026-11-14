#pragma once

#include "CoreMinimal.h"
#include "Core/HueTypes.h"

class AReactiveRig;

/** One moment of the performer during a run, as the stage showed it (the exhibit manager records one per frame). */
struct FHueTraceSample
{
	float TimeSeconds = 0.f;
	/** 0 at her partner (the anchor), 1 at the far end. */
	float Fraction = 0.f;
	/** cm/s along the track, + = away from her partner. */
	float Speed = 0.f;
};

/**
 * The run report: after an attempt, what happened at the objective it stopped at, and the one timing change that would
 * have got past it - "The brake (W at 5.00 s) came about 3.25 s (13 delay steps) too early." The change is not guessed
 * from speeds: it is found by what-if runs of the game's own motion model (AReactiveRig::PredictMotion), moving one
 * colour's arrival a delay step at a time, so turnarounds, acceleration, crashes and conflicts all come out right.
 * Plain data in, plain data out: automation tests drive it with predicted runs, the game with recorded ones.
 */
namespace HueRunReport
{
	/** How many objectives (in order, 0..Num) a hypothetical receiver history completes. */
	using FPredictor = TFunction<int32(const TArray<FHueColorEvent>& History)>;

	struct FInput
	{
		TArray<FHueObjective> Objectives;
		/** First objective not completed (Objectives.Num() when all are done). */
		int32 CurrentObjective = 0;
		/** Colours the receiver delivered, in time order (motion and key colours). */
		TArray<FHueColorEvent> History;
		/** Colours that reached the receiver together and cancelled out. */
		TArray<FHueColorConflict> Conflicts;
		/** The performer through the run, in time order. */
		TArray<FHueTraceSample> Trace;
		float TrackLength = 1000.f;
		/** Linear damping while W brakes her (AReactiveRig::BrakeDamping): she glides on speed / damping. */
		float BrakeDamping = 3.f;
		float RunSeconds = 0.f;
		float TimeLimitSeconds = 20.f;
		/** When she ran into an unbroken stage board (< 0: she did not). */
		float CrashSeconds = -1.f;
		/** Key colours still on their way (travelling or held in a delay) when she ran into a board. */
		TArray<EHueColor> PendingKeys;
		/** "dancer", "carriage" (lower case, for running text). */
		FString Performer = TEXT("dancer");
		/** What-if runs (MakePredictor). Unset: the report only describes, without timing advice. */
		FPredictor Predict;
	};

	struct FLine
	{
		EHueFeedbackKind Kind = EHueFeedbackKind::Info;
		FString Text;
	};

	/** The smallest single timing change that gets past the objective the run stopped at. */
	struct FAdvice
	{
		bool bValid = false;
		EHueColor Color = EHueColor::N;
		/** When that colour reached the receiver (a pending key: the crash, the earliest it could have). */
		float EventSeconds = 0.f;
		/** Delay steps to move it by: + later, - earlier. */
		int32 Steps = 0;
		/** The colour never arrived (still on its way at the crash): it needs at least Steps. */
		bool bAtLeast = false;
		/** The colour cancelled out in a conflict at EventSeconds (it is moved away from the other one). */
		bool bFromConflict = false;
		/** Objectives the run then completes (more than it did). */
		int32 Completes = 0;
	};

	struct FResult
	{
		/** At most three lines, the most useful first; empty when there is nothing to judge (no objectives). */
		TArray<FLine> Lines;
		FAdvice Advice;
	};

	HUEBOX_API FResult Build(const FInput& In);

	/** A time difference in whole delay steps: "about 0.50 s (2 delay steps)", "less than one delay step". */
	HUEBOX_API FString DescribeShift(float Seconds);

	/** The receiver's rule on a hypothetical history: sorted by time; different motion colours in one instant cancel. */
	HUEBOX_API TArray<FHueColorEvent> Normalize(TArray<FHueColorEvent> Events);

	/** What-if runs with Rig's own model over Objectives (AHueBoard::StepObjectives), as the exhibit manager judges a
	 *  run: it ends when every objective is done or she runs into a board. Rig must outlive the predictor (Build uses it
	 *  synchronously; never store it). */
	HUEBOX_API FPredictor MakePredictor(const AReactiveRig& Rig, const TArray<FHueObjective>& Objectives, float LimitSeconds);
}
