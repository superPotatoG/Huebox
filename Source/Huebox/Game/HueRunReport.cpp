#include "Game/HueRunReport.h"

#include "Blocks/HueModuleBlocks.h"

namespace HueRunReportPrivate
{
	/** Slower than this (cm/s) she counts as standing: no timing can be read from her motion. */
	constexpr float StillSpeed = 15.f;
	/** At most this many lines (the board panel has little room). */
	constexpr int32 MaxLines = 3;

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

	const FHueColorEvent* FirstEvent(const TArray<FHueColorEvent>& History, EHueColor Color, float After = -1.f)
	{
		return History.FindByPredicate([Color, After](const FHueColorEvent& Event)
		{
			return Event.Color == Color && Event.TimeSeconds > After;
		});
	}

	/** First motion colour (A / B / N) after a time, optionally of one colour only. */
	const FHueColorEvent* FirstMotionAfter(const TArray<FHueColorEvent>& History, float After, TFunctionRef<bool(EHueColor)> Accept)
	{
		return History.FindByPredicate([After, &Accept](const FHueColorEvent& Event)
		{
			return Event.TimeSeconds > After && IsMotion(Event.Color) && Accept(Event.Color);
		});
	}

	const FHueColorEvent* LastEvent(const TArray<FHueColorEvent>& History, EHueColor Color)
	{
		for (int32 Index = History.Num() - 1; Index >= 0; --Index)
		{
			if (History[Index].Color == Color)
			{
				return &History[Index];
			}
		}
		return nullptr;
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

		/** First time (after From) the performer is at or beyond Fraction, interpolated; < 0 if never. */
		float FirstTimeAtOrAbove(float Fraction, float From = -1.f) const
		{
			for (int32 Index = 0; Index < Samples.Num(); ++Index)
			{
				const FHueTraceSample& S = Samples[Index];
				if (S.TimeSeconds <= From || S.Fraction < Fraction)
				{
					continue;
				}
				if (Index == 0 || Samples[Index - 1].Fraction >= Fraction || Samples[Index - 1].TimeSeconds <= From)
				{
					return S.TimeSeconds;
				}
				const FHueTraceSample& P = Samples[Index - 1];
				const float Alpha = (Fraction - P.Fraction) / FMath::Max(S.Fraction - P.Fraction, KINDA_SMALL_NUMBER);
				return FMath::Lerp(P.TimeSeconds, S.TimeSeconds, FMath::Clamp(Alpha, 0.f, 1.f));
			}
			return -1.f;
		}

		/** Furthest point reached (and when). */
		FHueTraceSample Peak() const
		{
			FHueTraceSample Best;
			for (const FHueTraceSample& S : Samples)
			{
				if (S.Fraction > Best.Fraction)
				{
					Best = S;
				}
			}
			return Best;
		}

		/** Closest point to her partner after From. */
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

	/** "about 0.50 s (2 delay steps) too early" - Seconds > 0 means the colour should come later. */
	FString Advice(float Seconds)
	{
		const FString Shift = HueRunReport::DescribeShift(Seconds);
		if (FMath::RoundToInt(FMath::Abs(Seconds) / AHueDelayBlock::DelayStep) == 0)
		{
			return FString::Printf(TEXT("%s off - look for what else changed"), *Shift);
		}
		return FString::Printf(TEXT("%s too %s"), *Shift, Seconds > 0.f ? TEXT("early") : TEXT("late"));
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

TArray<HueRunReport::FLine> HueRunReport::Build(const FInput& In)
{
	using namespace HueRunReportPrivate;

	TArray<FLine> Out;
	auto Add = [&Out](EHueFeedbackKind Kind, const FString& Text)
	{
		if (Out.Num() < MaxLines && !Text.IsEmpty())
		{
			Out.Add({ Kind, Text });
		}
	};

	if (In.Objectives.Num() == 0)
	{
		return Out;
	}
	if (In.CurrentObjective >= In.Objectives.Num())
	{
		Add(EHueFeedbackKind::Success, FString::Printf(TEXT("Every objective done in %s."), *Secs(In.RunSeconds)));
		return Out;
	}

	const FHueObjective& Objective = In.Objectives[FMath::Max(0, In.CurrentObjective)];
	const TArray<FHueColorEvent>& History = In.History;
	const FTrace Trace{ In.Trace };
	const float Length = FMath::Max(In.TrackLength, 1.f);
	const FString& Her = In.Performer;
	const bool bCrashed = In.CrashSeconds >= 0.f;
	const FHueColorEvent* Push = FirstEvent(History, EHueColor::A);

	switch (Objective.Type)
	{
	case EHueObjectiveType::ReceiverColor:
	{
		if (History.Num() == 0)
		{
			Add(EHueFeedbackKind::Warning, TEXT("Nothing reached the receiver - follow the pulse from the source: a block flashes red where it is stopped."));
		}
		else if (!FirstEvent(History, Objective.Color))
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
			Add(EHueFeedbackKind::Warning, History.Num() == 0
				? FString::Printf(TEXT("Nothing reached the receiver: no R pushed the %s away from her partner."), *Her)
				: FString::Printf(TEXT("No R reached the receiver (it got %s): nothing pushed the %s away."), *ListEvents(History), *Her));
		}
		else if (const FHueColorEvent* Stop = FirstMotionAfter(History, Push->TimeSeconds, [](EHueColor C) { return C != EHueColor::A; }))
		{
			Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("R at %s pushed her, but %s at %s %s before she left the start."),
				*Secs(Push->TimeSeconds), HueColor::Label(Stop->Color), *Secs(Stop->TimeSeconds), Effect(Stop->Color)));
		}
		break;
	}

	case EHueObjectiveType::PassFarMarker:
	{
		const FHueTraceSample Peak = Trace.Peak();
		if (!Push)
		{
			Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("No R reached the receiver: nothing pushed the %s out."), *Her));
			break;
		}
		if (Trace.IsEmpty() || Peak.Fraction >= Objective.TrackFraction)
		{
			break;
		}
		// What turned her round before the marker: the first pull or brake after the push.
		const FHueColorEvent* Turn = FirstMotionAfter(History, Push->TimeSeconds, [](EHueColor C) { return C != EHueColor::A; });
		if (Turn && Turn->TimeSeconds <= Peak.TimeSeconds + 0.05f)
		{
			const FHueTraceSample When = Trace.At(Turn->TimeSeconds);
			if (Turn->Color == EHueColor::B && When.Speed > StillSpeed)
			{
				// Every second later the pull comes, she gets that much further at the speed she had.
				const float Later = (Objective.TrackFraction - Peak.Fraction) * Length / When.Speed;
				Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("She turned at %s, the far marker is at %s: the pull back (C at %s) came %s."),
					*Pct(Peak.Fraction), *Pct(Objective.TrackFraction), *Secs(Turn->TimeSeconds), *Advice(FMath::Max(Later, AHueDelayBlock::DelayStep * 0.5f))));
			}
			else
			{
				Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("%s at %s %s at %s, before the far marker (%s)."),
					HueColor::Label(Turn->Color), *Secs(Turn->TimeSeconds), Effect(Turn->Color), *Pct(Peak.Fraction), *Pct(Objective.TrackFraction)));
			}
		}
		else
		{
			Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("She got to %s of the way, the far marker is at %s."), *Pct(Peak.Fraction),
				*Pct(Objective.TrackFraction)));
		}
		break;
	}

	case EHueObjectiveType::ReturnBelow:
	{
		const FHueColorEvent* Pull = FirstEvent(History, EHueColor::B, Push ? Push->TimeSeconds : -1.f);
		if (!Pull)
		{
			Add(EHueFeedbackKind::Warning, TEXT("Nothing pulled her back: no C reached the receiver after the push."));
			break;
		}
		if (const FHueColorEvent* Brake = FirstMotionAfter(History, Pull->TimeSeconds, [](EHueColor C) { return C != EHueColor::B; }))
		{
			Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("C at %s pulled her back, but %s at %s %s at %s - the marker is at %s."),
				*Secs(Pull->TimeSeconds), HueColor::Label(Brake->Color), *Secs(Brake->TimeSeconds), Effect(Brake->Color),
				*Pct(Trace.At(Brake->TimeSeconds).Fraction), *Pct(Objective.TrackFraction)));
		}
		else if (!Trace.IsEmpty())
		{
			const FHueTraceSample Lowest = Trace.LowestAfter(Pull->TimeSeconds);
			Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("C arrived at %s; when the time ran out she was back to %s, the marker is at %s: bring the pull back earlier."),
				*Secs(Pull->TimeSeconds), *Pct(Lowest.Fraction), *Pct(Objective.TrackFraction)));
		}
		break;
	}

	case EHueObjectiveType::BreakBoard:
	{
		const EHueColor Key = Objective.Color;
		const FHueColorEvent* Strike = FirstEvent(History, Key);
		const float ZoneMid = 0.5f * (Objective.ZoneMin + Objective.ZoneMax);
		const FString Zone = FString::Printf(TEXT("%s-%s"), *Pct(Objective.ZoneMin), *Pct(Objective.ZoneMax));
		if (!Strike)
		{
			Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("%sNo %s reached her - only a %s strike breaks the %s glass."),
				bCrashed ? *FString::Printf(TEXT("She ran into the glass at %s. "), *Pct(Trace.At(In.CrashSeconds).Fraction)) : TEXT(""),
				HueColor::Label(Key), HueColor::Label(Key), HueColor::Name(Key)));
			if (Key == EHueColor::Y)
			{
				Add(EHueFeedbackKind::Info, TEXT("Y[RG-] = R[R--] + G[-G-]: mix them where they meet, then delay the Y."));
			}
			break;
		}

		const FHueTraceSample When = Trace.At(Strike->TimeSeconds);
		// When she was in the middle of the strike zone on her way out (the moment the strike should have come).
		const float TimeAtMid = Trace.FirstTimeAtOrAbove(ZoneMid);
		if (bCrashed && Strike->TimeSeconds >= In.CrashSeconds - KINDA_SMALL_NUMBER)
		{
			Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("%s arrived at %s, after she had run into the glass (%s)%s."),
				HueColor::Label(Key), *Secs(Strike->TimeSeconds), *Secs(In.CrashSeconds),
				TimeAtMid >= 0.f ? *FString::Printf(TEXT(": %s"), *Advice(TimeAtMid - Strike->TimeSeconds)) : TEXT("")));
		}
		else if (When.Fraction < Objective.ZoneMin || When.Fraction > Objective.ZoneMax)
		{
			float Shift = 0.f;
			bool bKnown = false;
			if (TimeAtMid >= 0.f)
			{
				Shift = TimeAtMid - Strike->TimeSeconds;
				bKnown = true;
			}
			else if (FMath::Abs(When.Speed) > StillSpeed)
			{
				Shift = (ZoneMid - When.Fraction) * Length / When.Speed;
				bKnown = true;
			}
			Add(EHueFeedbackKind::Warning, bKnown
				? FString::Printf(TEXT("%s strike at %s (%s) - the strike zone is %s: %s."), HueColor::Label(Key), *Pct(When.Fraction),
					*Secs(Strike->TimeSeconds), *Zone, *Advice(Shift))
				: FString::Printf(TEXT("%s strike at %s (%s) while she stood still - the strike zone is %s: push her first."), HueColor::Label(Key),
					*Pct(When.Fraction), *Secs(Strike->TimeSeconds), *Zone));
		}
		break;
	}

	case EHueObjectiveType::StopInZone:
	{
		const FString Zone = FString::Printf(TEXT("%s-%s"), *Pct(Objective.ZoneMin), *Pct(Objective.ZoneMax));
		const FHueColorEvent* Brake = LastEvent(History, EHueColor::N);
		if (!Brake)
		{
			// Did she at least cross the spotlight?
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
			Add(EHueFeedbackKind::Info, TEXT("W[RGB] = R[R--] + C[-GB]: mix them, then time the W."));
			break;
		}

		if (const FHueColorEvent* Again = FirstMotionAfter(History, Brake->TimeSeconds, [](EHueColor C) { return C != EHueColor::N; }))
		{
			Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("W at %s braked her, but %s at %s %s again."), *Secs(Brake->TimeSeconds),
				HueColor::Label(Again->Color), *Secs(Again->TimeSeconds), Effect(Again->Color)));
			break;
		}

		const FHueTraceSample When = Trace.At(Brake->TimeSeconds);
		const FHueTraceSample End = Trace.Last();
		// Where she came to rest: the stage if she has stopped, otherwise where the brake's glide takes her.
		const float Rest = FMath::Abs(End.Speed) < StillSpeed
			? End.Fraction
			: When.Fraction + When.Speed / FMath::Max(In.BrakeDamping, 0.1f) / Length;
		const float ZoneMid = 0.5f * (Objective.ZoneMin + Objective.ZoneMax);
		if (Rest >= Objective.ZoneMin && Rest <= Objective.ZoneMax)
		{
			Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("She came to rest at %s, inside the spotlight, but did not hold still for %.0f s before the run ended."),
				*Pct(Rest), Objective.HoldSeconds));
		}
		else if (FMath::Abs(When.Speed) > StillSpeed)
		{
			// Braking later lets her glide on in the direction she moves: the rest point moves with her speed.
			const float Later = (ZoneMid - Rest) * Length / When.Speed;
			Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("She came to rest at %s - the spotlight is %s: W (at %s) arrived %s."),
				*Pct(Rest), *Zone, *Secs(Brake->TimeSeconds), *Advice(Later)));
		}
		else
		{
			Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("W reached her at %s while she was standing at %s - the spotlight is %s."),
				*Secs(Brake->TimeSeconds), *Pct(When.Fraction), *Zone));
		}
		break;
	}

	default:
		break;
	}

	if (In.Conflicts > 0)
	{
		Add(EHueFeedbackKind::Warning, FString::Printf(TEXT("%d time%s two colours reached the receiver at once and cancelled out."),
			In.Conflicts, In.Conflicts == 1 ? TEXT("") : TEXT("s")));
	}
	return Out;
}
