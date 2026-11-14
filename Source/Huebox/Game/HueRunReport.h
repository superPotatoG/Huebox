#pragma once

#include "CoreMinimal.h"
#include "Core/HueTypes.h"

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
 * The run report: after an attempt, what went wrong at the objective it stopped at - measured on the stage and turned
 * into timing advice in delay steps ("Y strike at 48% - the strike zone is 60-76%: about 0.50 s (2 delay steps) too
 * early"). A failed run then says by how much, not only that it failed.
 * A pure function of plain data: automation tests drive it with predicted runs, the game with recorded ones.
 */
namespace HueRunReport
{
	struct FInput
	{
		TArray<FHueObjective> Objectives;
		/** First objective not completed (Objectives.Num() when all are done). */
		int32 CurrentObjective = 0;
		/** Colours the receiver delivered, in time order (motion and key colours). */
		TArray<FHueColorEvent> History;
		/** The performer through the run, in time order. */
		TArray<FHueTraceSample> Trace;
		float TrackLength = 1000.f;
		/** Linear damping while W brakes her (AReactiveRig::BrakeDamping): she glides on speed / damping. */
		float BrakeDamping = 3.f;
		float RunSeconds = 0.f;
		float TimeLimitSeconds = 20.f;
		/** When she ran into an unbroken stage board (< 0: she did not). */
		float CrashSeconds = -1.f;
		/** Same-time arrivals at the receiver that cancelled out. */
		int32 Conflicts = 0;
		/** "dancer", "carriage" (lower case, for running text). */
		FString Performer = TEXT("dancer");
	};

	struct FLine
	{
		EHueFeedbackKind Kind = EHueFeedbackKind::Info;
		FString Text;
	};

	/** At most three lines, the most useful first; empty when there is nothing to judge (no objectives). */
	HUEBOX_API TArray<FLine> Build(const FInput& In);

	/** A time difference in whole delay steps: "about 0.50 s (2 delay steps)", "less than one delay step". */
	HUEBOX_API FString DescribeShift(float Seconds);
}
