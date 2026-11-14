#include "Game/HueRunReport.h"

#include "Blocks/HueModuleBlocks.h"
#include "Grid/HueBoard.h"
#include "Rig/ReactiveRig.h"

namespace HueRunReportPrivate
{
	/** Slower than this (cm/s) she counts as standing. */
	constexpr float StillSpeed = 15.f;
	/** At most this many lines (the board panel has little room). */
	constexpr int32 MaxLines = 3;
	/** Events closer than this are one instant (logical times are whole milliseconds). */
	constexpr float SameInstant = 0.0005f;

	FString Pct(float Fraction)
	{
		return FString::Printf(TEXT("%.0f%%"), Fraction * 100.f);
	}

	FString Secs(float Seconds)
	{
		return FString::Printf(TEXT("%.2f s"), Seconds);
	}

	bool IsMotion(EHueColor Color)
	{
		return HueColor::DrivesRig(Color);
	}

	/** What a motion colour did to her, for running text. */
	const TCHAR* Effect(EHueColor Color)
	{
		switch (Color)
		{
		case EHueColor::A: return TEXT("pushed her on");
		case EHueColor::B: return TEXT("pulled her back");
		case EHueColor::N: return TEXT("braked her");
		default:           return TEXT("reached her");
		}
	}

	/** "the brake (W at 8.25 s)", "the Y (at 4.25 s)". */
	FString Named(EHueColor Color, float Seconds)
	{
		const TCHAR* Role = Color == EHueColor::A ? TEXT("push") : Color == EHueColor::B ? TEXT("pull back") : Color == EHueColor::N ? TEXT("brake") : nullptr;
		return Role
			? FString::Printf(TEXT("the %s (%s at %.2f s)"), Role, HueColor::Label(Color), Seconds)
			: FString::Printf(TEXT("the %s (at %.2f s)"), HueColor::Label(Color), Seconds);
	}

	FString Capitalized(FString Text)
	{
		if (Text.Len() > 0)
		{
			Text[0] = FChar::ToUpper(Text[0]);
		}
		return Text;
	}

	/** "R 0.75 s, C 4.25 s" (at most five). */
	FString ListEvents(const TArray<FHueColorEvent>& History)
	{
		TArray<FString> Parts;
		for (int32 Index = 0; Index < History.Num() && Index < 5; ++Index)
		{
			Parts.Add(FString::Printf(TEXT("%s %.2f s"), HueColor::Label(History[Index].Color), History[Index].TimeSeconds));
		}
		if (History.Num() > 5)
		{
			Parts.Add(TEXT("..."));
		}
		return FString::Join(Parts, TEXT(", "));
	}

	int32 FirstIndex(const TArray<FHueColorEvent>& History, EHueColor Color, float After = -1.f)
	{
		return History.IndexOfByPredicate([Color, After](const FHueColorEvent& Event) { return Event.Color == Color && Event.TimeSeconds > After; });
	}

	int32 LastIndex(const TArray<FHueColorEvent>& History, EHueColor Color)
	{
		for (int32 Index = History.Num() - 1; Index >= 0; --Index)
		{
			if (History[Index].Color == Color)
			{
				return Index;
			}
		}
		return INDEX_NONE;
	}

	/** First motion colour after a time that is not Except. */
	int32 FirstMotionAfter(const TArray<FHueColorEvent>& History, float After, EHueColor Except)
	{
		return History.IndexOfByPredicate([After, Except](const FHueColorEvent& Event)
		{
			return Event.TimeSeconds > After && IsMotion(Event.Color) && Event.Color != Except;
		});
	}

	/** Linear reading of the recorded motion. */
	struct FTrace
	{
		const TArray<FHueTraceSample>& Samples;

		bool IsEmpty() const { return Samples.Num() == 0; }

		/** Index of the last sample at or before Time (0 if Time is before the first). */
		int32 IndexAt(float Time) const
		{
			int32 Low = 0;
			int32 High = Samples.Num() - 1;
			while (Low < High)
			{
				const int32 Mid = (Low + High + 1) / 2;
				if (Samples[Mid].TimeSeconds <= Time)
				{
					Low = Mid;
				}
				else
				{
					High = Mid - 1;
				}
			}
			return Low;
		}

		FHueTraceSample At(float Time) const
		{
			if (IsEmpty())
			{
				return FHueTraceSample();
			}
			const int32 Index = IndexAt(Time);
			const FHueTraceSample& A = Samples[Index];
			if (Index + 1 >= Samples.Num() || Time <= A.TimeSeconds)
			{
				return A;
			}
			const FHueTraceSample& B = Samples[Index + 1];
			const float Span = B.TimeSeconds - A.TimeSeconds;
			const float Alpha = Span > KINDA_SMALL_NUMBER ? FMath::Clamp((Time - A.TimeSeconds) / Span, 0.f, 1.f) : 0.f;
			FHueTraceSample Out;
			Out.TimeSeconds = Time;
			Out.Fraction = FMath::Lerp(A.Fraction, B.Fraction, Alpha);
			Out.Speed = FMath::Lerp(A.Speed, B.Speed, Alpha);
			return Out;
		}

		/** Furthest point reached up to Until (and when). */
		FHueTraceSample PeakUntil(float Until) const
		{
			FHueTraceSample Best;
			for (const FHueTraceSample& S : Samples)
			{
				if (S.TimeSeconds > Until)
				{
					break;
				}
				if (S.Fraction > Best.Fraction)
				{
					Best = S;
				}
			}
			return Best;
		}

		/** Closest point to her partner from From on. */
		FHueTraceSample LowestAfter(float From) const
		{
			FHueTraceSample Best;
			Best.Fraction = 2.f;
			for (const FHueTraceSample& S : Samples)
			{
				if (S.TimeSeconds >= From && S.Fraction < Best.Fraction)
				{
					Best = S;
				}
			}
			return Best.Fraction > 1.5f ? FHueTraceSample() : Best;
		}

		FHueTraceSample Last() const
		{
			return IsEmpty() ? FHueTraceSample() : Samples.Last();
		}
	};

	/** One colour arrival that the what-if runs move, with the rest of the history it is moved against. */
	struct FCandidate
	{
		TArray<FHueColorEvent> Rest;
		EHueColor Color = EHueColor::N;
		float BaseTime = 0.f;
		bool bAtLeast = false;
		bool bFromConflict = false;
		/** 0: the colours that serve the stuck objective (tried first: the brake for a stop, the key for a strike, what
		 *  turned her back); 1: every other colour of the run, only if none of those can fix it. */
		int32 Tier = 1;
	};

	void AddEventCandidate(TArray<FCandidate>& Out, const TArray<FHueColorEvent>& History, int32 Index, int32 Tier = 1)
	{
		if (!History.IsValidIndex(Index))
		{
			return;
		}
		const FHueColorEvent& Event = History[Index];
		const bool bKnown = Out.ContainsByPredicate([&Event](const FCandidate& C)
		{
			return !C.bAtLeast && !C.bFromConflict && C.Color == Event.Color && FMath::Abs(C.BaseTime - Event.TimeSeconds) < SameInstant;
		});
		if (bKnown)
		{
			return;
		}
		FCandidate& Candidate = Out.AddDefaulted_GetRef();
		Candidate.Rest = History;
		Candidate.Rest.RemoveAt(Index);
		Candidate.Color = Event.Color;
		Candidate.BaseTime = Event.TimeSeconds;
		Candidate.Tier = Tier;
	}

	/**
	 * The what-if search: a candidate moved 1..MaxDelay/step delay steps either way (one at a time, the rest kept).
	 * The objective's own colours (tier 0) are tried first; the run's other colours only when none of those can fix
	 * it (a push cannot always come earlier - its route may have no delay to shorten). Within a tier: the most
	 * objectives completed, then the smallest change, then the earlier candidate. The reported change aims one step
	 * inside a window of three or more settings that work (the middle of a strike or stop window), so the next real run
	 * is not on its edge.
	 */
	HueRunReport::FAdvice SearchTier(const HueRunReport::FInput& In, const TArray<FCandidate>& Candidates, int32 Tier);

	HueRunReport::FAdvice Search(const HueRunReport::FInput& In, const TArray<FCandidate>& Candidates)
	{
		HueRunReport::FAdvice Best;
		for (int32 Tier = 0; Tier <= 1 && !Best.bValid; ++Tier)
		{
			Best = SearchTier(In, Candidates, Tier);
		}
		return Best;
	}

	HueRunReport::FAdvice SearchTier(const HueRunReport::FInput& In, const TArray<FCandidate>& Candidates, int32 Tier)
	{
		HueRunReport::FAdvice Best;
		int32 BestNeed = MAX_int32;
		const float Step = AHueDelayBlock::DelayStep;
		const int32 MaxSteps = FMath::RoundToInt(AHueDelayBlock::MaxDelay / Step);

		for (const FCandidate& Candidate : Candidates)
		{
			if (Candidate.Tier != Tier)
			{
				continue;
			}
			for (const int32 Direction : { 1, -1 })
			{
				if (Candidate.bAtLeast && Direction > 0)
				{
					continue; // a colour that arrived too late (or never) can only help earlier
				}
				TArray<int32, TInlineAllocator<34>> Counts;
				int32 Max = In.CurrentObjective;
				for (int32 K = 1; K <= MaxSteps; ++K)
				{
					const float Time = Candidate.BaseTime + static_cast<float>(Direction * K) * Step;
					if (Time < 0.f || Time > In.TimeLimitSeconds)
					{
						break;
					}
					TArray<FHueColorEvent> History = Candidate.Rest;
					FHueColorEvent& Moved = History.AddDefaulted_GetRef();
					Moved.TimeSeconds = Time;
					Moved.Color = Candidate.Color;
					const int32 Count = In.Predict(HueRunReport::Normalize(MoveTemp(History)));
					Counts.Add(Count);
					Max = FMath::Max(Max, Count);
				}
				if (Max <= In.CurrentObjective)
				{
					continue;
				}
				const int32 Lo = Counts.IndexOfByKey(Max);
				int32 Hi = Lo;
				while (Counts.IsValidIndex(Hi + 1) && Counts[Hi + 1] == Max)
				{
					++Hi;
				}
				const int32 Need = Lo + 1;
				const bool bBetter = !Best.bValid || Max > Best.Completes || (Max == Best.Completes && Need < BestNeed);
				if (bBetter)
				{
					BestNeed = Need;
					Best.bValid = true;
					Best.Color = Candidate.Color;
					Best.EventSeconds = Candidate.BaseTime;
					Best.Steps = Direction * (Need + (Hi - Lo >= 2 ? 1 : 0));
					Best.bAtLeast = Candidate.bAtLeast;
					Best.bFromConflict = Candidate.bFromConflict;
					Best.Completes = Max;
				}
			}
		}
		return Best;
	}

	FString AdviceText(const HueRunReport::FAdvice& Advice, int32 NumObjectives)
	{
		const int32 Steps = FMath::Abs(Advice.Steps);
		const FString Shift = FString::Printf(TEXT("%s%.2f s (%d delay step%s)"), Advice.bAtLeast ? TEXT("at least ") : TEXT("about "),
			Steps * AHueDelayBlock::DelayStep, Steps, Steps == 1 ? TEXT("") : TEXT("s"));
		FString Text;
		if (Advice.bAtLeast)
		{
			Text = FString::Printf(TEXT("The %s has to reach her %s earlier."), HueColor::Label(Advice.Color), *Shift);
		}
		else if (Advice.bFromConflict)
		{
			Text = FString::Printf(TEXT("Move the %s %s %s, so it no longer meets the other colour."), HueColor::Label(Advice.Color), *Shift,
				Advice.Steps > 0 ? TEXT("later") : TEXT("earlier"));
		}
		else
		{
			Text = FString::Printf(TEXT("%s came %s too %s."), *Capitalized(Named(Advice.Color, Advice.EventSeconds)), *Shift,
				Advice.Steps > 0 ? TEXT("early") : TEXT("late"));
		}
		if (Advice.Completes >= NumObjectives)
		{
			Text += TEXT(" With that, every objective is done.");
		}
		return Text;
	}

	/** The colours an objective needs to arrive on their own (a conflict that swallowed one of them explains the run). */
	bool Needs(const FHueObjective& Objective, EHueColor Color)
	{
		switch (Objective.Type)
		{
		case EHueObjectiveType::ReceiverColor: return Color == Objective.Color;
		case EHueObjectiveType::LeaveStart:
		case EHueObjectiveType::PassFarMarker: return Color == EHueColor::A;
		case EHueObjectiveType::ReturnBelow:   return Color == EHueColor::B;
		case EHueObjectiveType::StopInZone:    return Color == EHueColor::N;
		case EHueObjectiveType::BreakBoard:    return Color == EHueColor::A; // she has to be pushed into the strike zone
		default:                               return false;
		}
	}
}

FString HueRunReport::DescribeShift(float Seconds)
{
	const int32 Steps = FMath::RoundToInt(FMath::Abs(Seconds) / AHueDelayBlock::DelayStep);
	if (Steps == 0)
	{
		return TEXT("less than one delay step");
	}
	return FString::Printf(TEXT("about %.2f s (%d delay step%s)"), Steps * AHueDelayBlock::DelayStep, Steps, Steps == 1 ? TEXT("") : TEXT("s"));
}

TArray<FHueColorEvent> HueRunReport::Normalize(TArray<FHueColorEvent> Events)
{
	using namespace HueRunReportPrivate;

	Events.StableSort([](const FHueColorEvent& A, const FHueColorEvent& B) { return A.TimeSeconds < B.TimeSeconds; });
	TArray<FHueColorEvent> Out;
	Out.Reserve(Events.Num());
	for (int32 First = 0; First < Events.Num();)
	{
		int32 End = First;
		while (End < Events.Num() && Events[End].TimeSeconds - Events[First].TimeSeconds < SameInstant)
		{
			++End;
		}
		// One instant, as the receiver resolves it: one motion colour applies, different ones cancel; keys are moves.
		TArray<EHueColor, TInlineAllocator<4>> Motion;
		TArray<EHueColor, TInlineAllocator<4>> Keys;
		for (int32 Index = First; Index < End; ++Index)
		{
			(IsMotion(Events[Index].Color) ? Motion : Keys).AddUnique(Events[Index].Color);
		}
		const float Time = Events[First].TimeSeconds;
		if (Motion.Num() == 1)
		{
			Out.Add(FHueColorEvent{ Time, Motion[0] });
		}
		for (const EHueColor Key : Keys)
		{
			Out.Add(FHueColorEvent{ Time, Key });
		}
		First = End;
	}
	return Out;
}

HueRunReport::FPredictor HueRunReport::MakePredictor(const AReactiveRig& Rig, const TArray<FHueObjective>& Objectives, float LimitSeconds)
{
	const AReactiveRig* RigPtr = &Rig;
	return [RigPtr, Objectives, LimitSeconds](const TArray<FHueColorEvent>& History) -> int32
	{
		int32 Current = 0;
		float Hold = 0.f;
		bool bOver = false;
		// TFunctionRef callback, invoked synchronously inside PredictMotion.
		RigPtr->PredictMotion(History, LimitSeconds, 1.f / 120.f, [&](const FHueRigSample& Sample, float StepSeconds)
		{
			if (bOver)
			{
				return;
			}
			// As the exhibit manager judges a run: done when every objective is, failed when she runs into a board.
			if (AHueBoard::StepObjectives(Objectives, Sample, StepSeconds, Current, Hold) || Sample.bCrashed)
			{
				bOver = true;
			}
		});
		return Current;
	};
}

HueRunReport::FResult HueRunReport::Build(const FInput& In)
{
	using namespace HueRunReportPrivate;

	FResult Result;
	TArray<FLine>& Out = Result.Lines;
	auto Add = [&Out](EHueFeedbackKind Kind, const FString& Text)
	{
		if (Out.Num() < MaxLines && !Text.IsEmpty())
		{
			Out.Add({ Kind, Text });
		}
	};

	const int32 Num = In.Objectives.Num();
	if (Num == 0)
	{
		return Result;
	}
	if (In.CurrentObjective >= Num)
	{
		Add(EHueFeedbackKind::Success, FString::Printf(TEXT("Every objective done in %s."), *Secs(In.RunSeconds)));
		return Result;
	}

	const FHueObjective& Objective = In.Objectives[FMath::Max(0, In.CurrentObjective)];
	const TArray<FHueColorEvent>& History = In.History;
	const FTrace Trace{ In.Trace };
	const float End = In.CrashSeconds >= 0.f ? In.CrashSeconds : In.RunSeconds;
	const bool bCrashed = In.CrashSeconds >= 0.f;
	const FString& Her = In.Performer;
	const int32 PushIndex = FirstIndex(History, EHueColor::A);
	const FHueColorEvent* Push = History.IsValidIndex(PushIndex) ? &History[PushIndex] : nullptr;
	TArray<FCandidate> Candidates;
	FString Hint;

	// A colour this objective needed that arrived together with another one and cancelled out: that is the story.
	const FHueColorConflict* Swallowed = In.Conflicts.FindByPredicate([&Objective, &History](const FHueColorConflict& Conflict)
	{
		return Conflict.Colors.ContainsByPredicate([&Objective, &History](EHueColor Color)
		{
			return Needs(Objective, Color) && FirstIndex(History, Color) == INDEX_NONE;
		});
	});
	if (Swallowed)
	{
		TArray<FString> Labels;
		for (const EHueColor Color : Swallowed->Colors)
		{
			Labels.Add(HueColor::Label(Color));
		}
		Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("%s reached the receiver together at %s and cancelled out - her colour did not change."),
			*FString::Join(Labels, TEXT(" and ")), *Secs(Swallowed->TimeSeconds)));
	}

	switch (Objective.Type)
	{
	case EHueObjectiveType::ReceiverColor:
	{
		if (!Swallowed && History.Num() == 0)
		{
			Add(EHueFeedbackKind::Warning, TEXT("Nothing reached the receiver - follow the pulse from the source: a block flashes red where it is stopped."));
		}
		else if (!Swallowed)
		{
			Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("The receiver got %s, never %s (%s)."), *ListEvents(History),
				HueColor::Label(Objective.Color), HueColor::Name(Objective.Color)));
		}
		break;
	}

	case EHueObjectiveType::LeaveStart:
	{
		if (!Push)
		{
			if (!Swallowed)
			{
				Add(EHueFeedbackKind::Warning, History.Num() == 0
					? FString::Printf(TEXT("Nothing reached the receiver: no R pushed the %s away from her partner."), *Her)
					: FString::Printf(TEXT("No R reached the receiver (it got %s): nothing pushed the %s away."), *ListEvents(History), *Her));
			}
			break;
		}
		const int32 StopIndex = FirstMotionAfter(History, Push->TimeSeconds, EHueColor::A);
		if (History.IsValidIndex(StopIndex))
		{
			Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("R at %s pushed her, but %s at %s %s before she left the start."),
				*Secs(Push->TimeSeconds), HueColor::Label(History[StopIndex].Color), *Secs(History[StopIndex].TimeSeconds), Effect(History[StopIndex].Color)));
			AddEventCandidate(Candidates, History, StopIndex, 0);
		}
		AddEventCandidate(Candidates, History, PushIndex);
		break;
	}

	case EHueObjectiveType::PassFarMarker:
	{
		if (!Push)
		{
			if (!Swallowed)
			{
				Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("No R reached the receiver: nothing pushed the %s out."), *Her));
			}
			break;
		}
		const FHueTraceSample Peak = Trace.PeakUntil(End);
		// What turned her round before the marker: the first pull or brake after the push.
		const int32 TurnIndex = FirstMotionAfter(History, Push->TimeSeconds, EHueColor::A);
		if (History.IsValidIndex(TurnIndex) && History[TurnIndex].TimeSeconds <= Peak.TimeSeconds + 0.05f)
		{
			const FHueColorEvent& Turn = History[TurnIndex];
			Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("She turned at %s - the far marker is at %s (%s at %s %s)."),
				*Pct(Peak.Fraction), *Pct(Objective.TrackFraction), HueColor::Label(Turn.Color), *Secs(Turn.TimeSeconds), Effect(Turn.Color)));
			AddEventCandidate(Candidates, History, TurnIndex, 0);
		}
		else
		{
			Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("She got to %s - the far marker is at %s."), *Pct(Peak.Fraction), *Pct(Objective.TrackFraction)));
		}
		AddEventCandidate(Candidates, History, PushIndex);
		break;
	}

	case EHueObjectiveType::ReturnBelow:
	{
		const int32 PullIndex = FirstIndex(History, EHueColor::B, Push ? Push->TimeSeconds : -1.f);
		if (!History.IsValidIndex(PullIndex))
		{
			if (!Swallowed)
			{
				Add(EHueFeedbackKind::Warning, TEXT("Nothing pulled her back: no C reached the receiver after the push."));
			}
			break;
		}
		const FHueColorEvent& Pull = History[PullIndex];
		const int32 StopIndex = FirstMotionAfter(History, Pull.TimeSeconds, EHueColor::B);
		if (History.IsValidIndex(StopIndex))
		{
			const FHueColorEvent& Stop = History[StopIndex];
			Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("C at %s pulled her back, but %s at %s %s at %s - the marker is at %s."),
				*Secs(Pull.TimeSeconds), HueColor::Label(Stop.Color), *Secs(Stop.TimeSeconds), Effect(Stop.Color),
				*Pct(Trace.At(Stop.TimeSeconds).Fraction), *Pct(Objective.TrackFraction)));
			AddEventCandidate(Candidates, History, StopIndex, 0);
		}
		else
		{
			Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("C arrived at %s; when the time ran out she was back to %s - the marker is at %s."),
				*Secs(Pull.TimeSeconds), *Pct(Trace.LowestAfter(Pull.TimeSeconds).Fraction), *Pct(Objective.TrackFraction)));
		}
		AddEventCandidate(Candidates, History, PullIndex, 0);
		break;
	}

	case EHueObjectiveType::BreakBoard:
	{
		const EHueColor Key = Objective.Color;
		const FString Zone = FString::Printf(TEXT("%s-%s"), *Pct(Objective.ZoneMin), *Pct(Objective.ZoneMax));
		const int32 StrikeIndex = FirstIndex(History, Key);
		if (!History.IsValidIndex(StrikeIndex))
		{
			const bool bPending = bCrashed && In.PendingKeys.Contains(Key);
			if (bPending)
			{
				Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("She ran into the glass at %s (%s) while the %s was still on its way."),
					*Pct(Trace.At(In.CrashSeconds).Fraction), *Secs(In.CrashSeconds), HueColor::Label(Key)));
				FCandidate& Pending = Candidates.AddDefaulted_GetRef();
				Pending.Rest = History;
				Pending.Color = Key;
				Pending.BaseTime = In.CrashSeconds;
				Pending.bAtLeast = true;
				Pending.Tier = 0;
			}
			else
			{
				Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("%sNo %s reached her - only a %s strike breaks the %s glass."),
					bCrashed ? *FString::Printf(TEXT("She ran into the glass at %s. "), *Pct(Trace.At(In.CrashSeconds).Fraction)) : TEXT(""),
					HueColor::Label(Key), HueColor::Label(Key), HueColor::Name(Key)));
				if (Key == EHueColor::Y)
				{
					Hint = TEXT("Y[RG-] = R[R--] + G[-G-]: mix them where they meet, then delay the Y.");
				}
			}
			break;
		}

		const FHueColorEvent& Strike = History[StrikeIndex];
		const FHueTraceSample When = Trace.At(Strike.TimeSeconds);
		const FHueTraceSample Peak = Trace.PeakUntil(Strike.TimeSeconds);
		if (Peak.Fraction < Objective.ZoneMin && When.Fraction < Objective.ZoneMin)
		{
			// She never got to the strike zone before the strike: something kept her short of it.
			const int32 BlockerIndex = Push ? FirstMotionAfter(History, Push->TimeSeconds, EHueColor::A) : INDEX_NONE;
			if (!Push)
			{
				Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("%s strike at %s (%s) - nothing pushed her towards the strike zone (%s): no R reached the receiver."),
					HueColor::Label(Key), *Pct(When.Fraction), *Secs(Strike.TimeSeconds), *Zone));
			}
			else if (History.IsValidIndex(BlockerIndex) && History[BlockerIndex].TimeSeconds <= Strike.TimeSeconds)
			{
				const FHueColorEvent& Blocker = History[BlockerIndex];
				Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("%s strike at %s (%s) - she never got to the strike zone (%s): %s at %s %s at %s."),
					HueColor::Label(Key), *Pct(When.Fraction), *Secs(Strike.TimeSeconds), *Zone, HueColor::Label(Blocker.Color),
					*Secs(Blocker.TimeSeconds), Effect(Blocker.Color), *Pct(Trace.At(Blocker.TimeSeconds).Fraction)));
				AddEventCandidate(Candidates, History, BlockerIndex, 0);
			}
			else
			{
				Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("%s strike at %s (%s) - before she got to the strike zone (%s)."),
					HueColor::Label(Key), *Pct(When.Fraction), *Secs(Strike.TimeSeconds), *Zone));
			}
		}
		else
		{
			Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("%s strike at %s (%s) - the strike zone is %s."), HueColor::Label(Key),
				*Pct(When.Fraction), *Secs(Strike.TimeSeconds), *Zone));
		}
		AddEventCandidate(Candidates, History, StrikeIndex, 0);
		break;
	}

	case EHueObjectiveType::StopInZone:
	{
		const FString Zone = FString::Printf(TEXT("%s-%s"), *Pct(Objective.ZoneMin), *Pct(Objective.ZoneMax));
		const int32 BrakeIndex = LastIndex(History, EHueColor::N);
		if (!History.IsValidIndex(BrakeIndex))
		{
			if (!Swallowed)
			{
				float Fastest = 0.f;
				for (const FHueTraceSample& S : In.Trace)
				{
					if (S.Fraction >= Objective.ZoneMin && S.Fraction <= Objective.ZoneMax)
					{
						Fastest = FMath::Max(Fastest, FMath::Abs(S.Speed));
					}
				}
				Add(EHueFeedbackKind::Warning, Fastest > StillSpeed
					? FString::Printf(TEXT("Nothing braked her: she crossed the spotlight (%s) at %.1f m/s. A stop needs W at the receiver."), *Zone, Fastest / 100.f)
					: FString(TEXT("Nothing braked her - a stop needs W at the receiver.")));
				Hint = TEXT("W[RGB] = R[R--] + C[-GB]: mix them, then time the W.");
			}
			break;
		}

		const FHueColorEvent& Brake = History[BrakeIndex];
		const int32 AgainIndex = FirstMotionAfter(History, Brake.TimeSeconds, EHueColor::N);
		if (History.IsValidIndex(AgainIndex))
		{
			Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("W at %s braked her, but %s at %s %s again."), *Secs(Brake.TimeSeconds),
				HueColor::Label(History[AgainIndex].Color), *Secs(History[AgainIndex].TimeSeconds), Effect(History[AgainIndex].Color)));
			AddEventCandidate(Candidates, History, AgainIndex, 0);
		}
		else
		{
			const FHueTraceSample When = Trace.At(Brake.TimeSeconds);
			const FHueTraceSample Last = Trace.Last();
			// Where she came to rest: the stage if she has stopped, otherwise where the brake's glide takes her.
			const float Rest = FMath::Abs(Last.Speed) < StillSpeed
				? Last.Fraction
				: When.Fraction + When.Speed / FMath::Max(In.BrakeDamping, 0.1f) / FMath::Max(In.TrackLength, 1.f);
			Add(EHueFeedbackKind::Warning, Rest >= Objective.ZoneMin && Rest <= Objective.ZoneMax
				? FString::Printf(TEXT("She came to rest at %s, inside the spotlight, but did not hold still for %.0f s before the run ended."),
					*Pct(Rest), Objective.HoldSeconds)
				: FString::Printf(TEXT("She came to rest at %s - the spotlight is %s (W at %s)."), *Pct(Rest), *Zone, *Secs(Brake.TimeSeconds)));
		}
		AddEventCandidate(Candidates, History, BrakeIndex, 0);
		break;
	}

	default:
		break;
	}

	// More what-ifs, after the objective's own colours: a colour that cancelled in a conflict moved away from the other
	// one, then every other motion colour of the run (an early pull or brake can keep her from a strike zone).
	for (const FHueColorConflict& Conflict : In.Conflicts)
	{
		for (int32 Moved = 0; Moved < Conflict.Colors.Num(); ++Moved)
		{
			FCandidate& Candidate = Candidates.AddDefaulted_GetRef();
			Candidate.Rest = History;
			for (int32 Other = 0; Other < Conflict.Colors.Num(); ++Other)
			{
				if (Other != Moved)
				{
					Candidate.Rest.Add(FHueColorEvent{ Conflict.TimeSeconds, Conflict.Colors[Other] });
				}
			}
			Candidate.Color = Conflict.Colors[Moved];
			Candidate.BaseTime = Conflict.TimeSeconds;
			Candidate.bFromConflict = true;
			// The conflict that swallowed what the objective needed is its own fix; other conflicts come later.
			Candidate.Tier = Swallowed ? 0 : 1;
		}
	}
	for (int32 Index = 0; Index < History.Num(); ++Index)
	{
		if (IsMotion(History[Index].Color) && History[Index].TimeSeconds <= End + KINDA_SMALL_NUMBER)
		{
			AddEventCandidate(Candidates, History, Index);
		}
	}

	if (In.Predict && Candidates.Num() > 0)
	{
		Result.Advice = Search(In, Candidates);
	}
	if (Result.Advice.bValid)
	{
		Add(EHueFeedbackKind::Info, AdviceText(Result.Advice, Num));
	}
	else if (!Hint.IsEmpty())
	{
		Add(EHueFeedbackKind::Info, Hint);
	}

	if (In.Conflicts.Num() > 0 && !Swallowed)
	{
		Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("%d time%s two colours reached the receiver at once and cancelled out."),
			In.Conflicts.Num(), In.Conflicts.Num() == 1 ? TEXT("") : TEXT("s")));
	}
	return Result;
}
