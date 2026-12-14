#include "Blocks/HueModuleBlocks.h"

#include "Audio/HueAudio.h"
#include "Game/HuePlaytestLog.h"
#include "Grid/HueBoard.h"
#include "Simulation/PulseSubsystem.h"

namespace HueModuleBlocksPrivate
{
	/** Priority of block events relative to arrivals (0) at the same logical time. */
	constexpr uint8 DelayReleasePriority = 1;
	constexpr uint8 MixerTimeoutPriority = 2;

	/** Snaps to the 0.25 s grid and clamps to [MinDelay, MaxDelay]. */
	float SnapDelay(float Seconds)
	{
		const int32 MaxSteps = FMath::RoundToInt(AHueDelayBlock::MaxDelay / AHueDelayBlock::DelayStep);
		const int32 MinSteps = FMath::RoundToInt(AHueDelayBlock::MinDelay / AHueDelayBlock::DelayStep);
		const int32 Steps = FMath::Clamp(FMath::RoundToInt(Seconds / AHueDelayBlock::DelayStep), MinSteps, MaxSteps);
		return static_cast<float>(Steps) * AHueDelayBlock::DelayStep;
	}

	/** Shared blocked-entry reason for one-way modules. */
	FString OneWayReason(EHueDir TravelDir, EHueDir Facing)
	{
		return FString::Printf(TEXT("no input on the %s face (accepts pulses travelling %s)"),
			HueDir::ToString(HueDir::Opposite(TravelDir)), HueDir::ToString(Facing));
	}
}

// Presentation of every module: the base class' flat 80 x 80 x 6 cm tile in pale wood with a carved picture on top
// (TileArt: channel, taiji, dial, merging channels). Only values stay as text (the delay's seconds); the HUD and the
// tray name every module.

// =============================================================================================================
// Turn
// =============================================================================================================

AHueTurnBlock::AHueTurnBlock()
{
	ModuleType = EHueModuleType::Turn;
	BlockDisplayName = TEXT("Turn");
	TileArt = EHueTileArt::Turn;
	BaseColor = TileWoodColor();
	SetLabelText(FString(), TileLabelColor());
}

bool AHueTurnBlock::TryTurn(EHueDir TravelDir, EHueDir& OutExitDir) const
{
	// A pulse travelling D enters through face Opposite(D); it leaves through the other port, travelling
	// in that port's face direction.
	const EHueDir EntryFace = HueDir::Opposite(TravelDir);
	const EHueDir PortA = Facing;
	const EHueDir PortB = HueDir::RotatePlus90(Facing);
	if (EntryFace == PortA)
	{
		OutExitDir = PortB;
		return true;
	}
	if (EntryFace == PortB)
	{
		OutExitDir = PortA;
		return true;
	}
	return false;
}

EPulseResponse AHueTurnBlock::ReceivePulse(FPulseData& Pulse, UPulseSubsystem& Sim)
{
	EHueDir ExitDir = Pulse.Direction;
	if (!TryTurn(Pulse.Direction, ExitDir))
	{
		ReportBlocked(Pulse, Sim,
			FString::Printf(TEXT("no port on the %s face"), HueDir::ToString(HueDir::Opposite(Pulse.Direction))));
		return EPulseResponse::Consumed;
	}

	NoteInput(Pulse, Sim);
	Pulse.Direction = ExitDir;
	NoteOutput(FormatOutput(Pulse.Color, ExitDir, Sim.GetSimTimeMs()));
	return EPulseResponse::Continue;
}

void AHueTurnBlock::GetPorts(TArray<FHuePort>& OutPorts) const
{
	FHuePort PortA;
	PortA.Face = Facing;
	PortA.Kind = EHuePortKind::Both;
	OutPorts.Add(PortA);

	FHuePort PortB;
	PortB.Face = HueDir::RotatePlus90(Facing);
	PortB.Kind = EHuePortKind::Both;
	OutPorts.Add(PortB);
}

FString AHueTurnBlock::GetRuleText() const
{
	return FString::Printf(TEXT("90-degree corner: a pulse entering one port leaves through the other (ports: %s + %s)."),
		HueDir::ToString(Facing), HueDir::ToString(HueDir::RotatePlus90(Facing)));
}

FString AHueTurnBlock::GetStateText() const
{
	return FString::Printf(TEXT("Ports %s + %s | %s"),
		HueDir::ToString(Facing), HueDir::ToString(HueDir::RotatePlus90(Facing)), *Super::GetStateText());
}

// =============================================================================================================
// Colour shift
// =============================================================================================================

AHueColorShiftBlock::AHueColorShiftBlock()
{
	ModuleType = EHueModuleType::ColorShift;
	BlockDisplayName = TEXT("Colour shift");
	TileArt = EHueTileArt::Shift;
	BaseColor = TileWoodColor();
	SetLabelText(TEXT("?"), TileLabelColor());
}

FLinearColor AHueColorShiftBlock::GetArtGlowColor() const
{
	return FLinearColor(1.2f, 1.2f, 1.2f);
}

void AHueColorShiftBlock::SetFlipMask(uint8 NewMask)
{
	FlipMask = NewMask & (HueColor::Red | HueColor::Green | HueColor::Blue);
	RefreshVisuals();
}

void AHueColorShiftBlock::CycleFlipMask(int32 Steps)
{
	SetFlipMask(static_cast<uint8>(((FlipMask + Steps) % 8 + 8) % 8));
}

FString AHueColorShiftBlock::DescribeEffect() const
{
	const uint8 Mask = GetFlipMask();
	// The two colours the sources send, as examples of the rule.
	auto Example = [Mask](EHueColor In)
	{
		EHueColor Out = In;
		if (!HueColor::Flip(In, Mask, Out))
		{
			return FString::Printf(TEXT("%s -> no light"), *HueColor::LabelWithSlots(In));
		}
		return Apply(In, Mask, Out) == EHueShiftOutcome::Passes
			? FString::Printf(TEXT("%s -> %s"), *HueColor::LabelWithSlots(In), *HueColor::LabelWithSlots(Out))
			: FString::Printf(TEXT("%s -> %s refused (a mixed light leaves only as R, G or B)"), *HueColor::LabelWithSlots(In), *HueColor::LabelWithSlots(Out));
	};
	return FString::Printf(TEXT("flips %s: %s, %s"), *HueColor::DescribeFlip(Mask), *Example(EHueColor::A), *Example(EHueColor::B));
}

EHueShiftOutcome AHueColorShiftBlock::Apply(EHueColor In, uint8 FlipMask, EHueColor& OutColor)
{
	OutColor = In;
	if (!HueColor::Flip(In, FlipMask, OutColor))
	{
		return EHueShiftOutcome::NoLight;
	}
	// A primary may become anything; a mixed light (C, Y, M, W) only a primary.
	return HueColor::IsPure(In) || HueColor::IsPure(OutColor) ? EHueShiftOutcome::Passes : EHueShiftOutcome::Refused;
}

void AHueColorShiftBlock::RefreshVisuals()
{
	BaseColor = TileWoodColor();
	// Short so it stays large on the taiji: the parts it flips ("RGB", "GB", "R"), "?" until set.
	LabelString = GetFlipMask() == 0 ? FString(TEXT("?")) : HueColor::DescribeFlip(GetFlipMask()).Replace(TEXT(" "), TEXT(""));
	LabelColor = TileLabelColor();
	Super::RefreshVisuals();
}

EPulseResponse AHueColorShiftBlock::ReceivePulse(FPulseData& Pulse, UPulseSubsystem& Sim)
{
	if (Pulse.Direction != Facing)
	{
		ReportBlocked(Pulse, Sim, HueModuleBlocksPrivate::OneWayReason(Pulse.Direction, Facing));
		return EPulseResponse::Consumed;
	}

	NoteInput(Pulse, Sim);
	const EHueColor Before = Pulse.Color;
	const uint8 Mask = GetFlipMask();
	EHueColor After = Before;
	const EHueShiftOutcome Outcome = Apply(Before, Mask, After);
	if (Outcome != EHueShiftOutcome::Passes)
	{
		// Nothing left, or a mixed light flipped into another mixed light: a mixed light only leaves as R, G or B.
		const FString Why = Outcome == EHueShiftOutcome::NoLight
			? FString::Printf(TEXT("%s flipped %s -> no part left, the light goes out"), *HueColor::LabelWithSlots(Before), *HueColor::DescribeFlip(Mask))
			: Mask == 0
				? FString::Printf(TEXT("%s stopped: this shift flips nothing yet, and a mixed light leaves only as R, G or B - aim at it, Z / X"), *HueColor::LabelWithSlots(Before))
				: FString::Printf(TEXT("%s flipped %s -> %s stopped: a mixed light (C, Y, M, W) leaves a shift only as R, G or B"),
					*HueColor::LabelWithSlots(Before), *HueColor::DescribeFlip(Mask), *HueColor::LabelWithSlots(After));
		NoteOutput(FString::Printf(TEXT("no light (was %s)"), HueColor::Label(Before)));
		Sim.Report(EHueFeedbackKind::Warning, FString::Printf(TEXT("%s: %s"), *DescribeBlock(), *Why), Cell);
		FlashBlocked(Facing);
		return EPulseResponse::Consumed;
	}

	Pulse.Color = After; // direction preserved
	NoteOutput(FString::Printf(TEXT("%s (was %s)"),
		*FormatOutput(Pulse.Color, Pulse.Direction, Sim.GetSimTimeMs()), HueColor::Label(Before)));
	// Spelled out in primary slots, so the rule shows itself (C[-GB] flipped R G B -> R[R--]).
	Sim.Report(EHueFeedbackKind::Info, Mask == 0
		? FString::Printf(TEXT("%s: %s passes unchanged - this shift flips nothing yet (aim at it, Z / X)"), *DescribeBlock(), *HueColor::LabelWithSlots(Before))
		: FString::Printf(TEXT("%s: %s -> %s (flipped %s)"), *DescribeBlock(),
			*HueColor::LabelWithSlots(Before), *HueColor::LabelWithSlots(Pulse.Color), *HueColor::DescribeFlip(Mask)),
		Cell);
	return EPulseResponse::Continue;
}

void AHueColorShiftBlock::GetPorts(TArray<FHuePort>& OutPorts) const
{
	FHuePort In;
	In.Face = HueDir::Opposite(Facing);
	In.Kind = EHuePortKind::Input;
	OutPorts.Add(In);

	FHuePort Out;
	Out.Face = Facing;
	Out.Kind = EHuePortKind::Output;
	OutPorts.Add(Out);
}

FString AHueColorShiftBlock::GetRuleText() const
{
	return FString::Printf(TEXT("Flips the parts you choose (Z / X): a chosen part the light has goes out, a missing one comes in; the other parts stay. R, G or B may become any colour; a mixed light (C, Y, M, W) leaves only as R, G or B. Now it %s. One-way: accepts pulses travelling %s."),
		*DescribeEffect(), HueDir::ToString(Facing));
}

FString AHueColorShiftBlock::GetStateText() const
{
	return FString::Printf(TEXT("Flips %s | %s"), *HueColor::DescribeFlip(GetFlipMask()), *Super::GetStateText());
}

// =============================================================================================================
// Delay
// =============================================================================================================

AHueDelayBlock::AHueDelayBlock()
{
	ModuleType = EHueModuleType::Delay;
	BlockDisplayName = TEXT("Delay");
	TileArt = EHueTileArt::Delay;
	BaseColor = TileWoodColor();
	SetLabelText(FString::Printf(TEXT("%.2fs"), DelaySeconds), TileLabelColor());
}

FLinearColor AHueDelayBlock::GetArtGlowColor() const
{
	return bHolding ? HueColor::ToLinear(HeldPulse.Color) * 1.6f : LampGlowColor();
}

void AHueDelayBlock::OnConstruction(const FTransform& Transform)
{
	DelaySeconds = HueModuleBlocksPrivate::SnapDelay(DelaySeconds);
	Super::OnConstruction(Transform);
}

EPulseResponse AHueDelayBlock::ReceivePulse(FPulseData& Pulse, UPulseSubsystem& Sim)
{
	if (Pulse.Direction != Facing)
	{
		ReportBlocked(Pulse, Sim, HueModuleBlocksPrivate::OneWayReason(Pulse.Direction, Facing));
		return EPulseResponse::Consumed;
	}

	const int64 NowMs = Sim.GetSimTimeMs();
	if (bHolding)
	{
		// Occupied: one buffer slot only. The newcomer is consumed; the stored pulse is unaffected.
		LastInputText = FString::Printf(TEXT("rejected: %s from %s @%.2fs (occupied)"),
			HueColor::Label(Pulse.Color), HueDir::ToString(HueDir::Opposite(Pulse.Direction)), HueTime::MsToSeconds(NowMs));
		Sim.Report(EHueFeedbackKind::Warning,
			FString::Printf(TEXT("%s: occupied - still holding %s, incoming %s pulse rejected"),
				*DescribeBlock(), HueColor::Label(HeldPulse.Color), HueColor::Label(Pulse.Color)),
			Cell);
		FlashBlocked(HueDir::Opposite(Pulse.Direction));
		UHuePlaytestLog::Note(this, EHuePlaytestEvent::OtherFlash, GetBoard(), FString::Printf(TEXT("%s occupied"), *DescribeBlock()));
		return EPulseResponse::Consumed;
	}

	NoteInput(Pulse, Sim);
	bHolding = true;
	HeldPulse = Pulse; // colour + remaining ops travel on with the released pulse
	HeldPulse.Cell = Cell;
	ReleaseTimeMs = NowMs + HueTime::SecondsToMs(DelaySeconds);

	// New serial per stored pulse: a release event scheduled before a reset can never release a later pulse.
	++EventSerial;
	Sim.ScheduleBlockEvent(this, ReleaseTimeMs, EventSerial, HueModuleBlocksPrivate::DelayReleasePriority);

	NoteOutput(FString::Printf(TEXT("holding %s until %.2fs"), HueColor::Label(Pulse.Color), HueTime::MsToSeconds(ReleaseTimeMs)));
	RefreshVisuals();
	return EPulseResponse::Consumed;
}

void AHueDelayBlock::OnScheduledEvent(int32 EventTag, UPulseSubsystem& Sim)
{
	if (!bHolding || EventTag != EventSerial)
	{
		return; // stale event (reset since it was scheduled)
	}

	// Clear the held state BEFORE emitting: the stored signal must not count twice against the signal cap.
	const FPulseData Released = HeldPulse;
	bHolding = false;
	HeldPulse = FPulseData();
	ReleaseTimeMs = 0;

	const int64 NowMs = Sim.GetSimTimeMs();
	const int32 NewId = Sim.EmitPulse(Released.Color, Cell, Facing, NowMs, Released.RemainingOps);
	if (NewId != INDEX_NONE)
	{
		NoteOutput(FormatOutput(Released.Color, Facing, NowMs));
	}
	else
	{
		NoteOutput(FString::Printf(TEXT("release of %s failed @%.2fs: signal limit"), HueColor::Label(Released.Color), HueTime::MsToSeconds(NowMs)));
	}
	RefreshVisuals();
}

void AHueDelayBlock::ResetBlock()
{
	bHolding = false;
	HeldPulse = FPulseData();
	ReleaseTimeMs = 0;
	++EventSerial;
	Super::ResetBlock();
}

void AHueDelayBlock::GetPorts(TArray<FHuePort>& OutPorts) const
{
	FHuePort In;
	In.Face = HueDir::Opposite(Facing);
	In.Kind = EHuePortKind::Input;
	OutPorts.Add(In);

	FHuePort Out;
	Out.Face = Facing;
	Out.Kind = EHuePortKind::Output;
	OutPorts.Add(Out);
}

FString AHueDelayBlock::GetRuleText() const
{
	return FString::Printf(TEXT("Holds one pulse for %.2f s, then releases it travelling %s with the same colour. Rejects pulses while holding. Z/X: -/+ %.2f s (Shift: %.0f s), up to %.0f s."),
		DelaySeconds, HueDir::ToString(Facing), DelayStep, DelayStep * CoarseSteps, MaxDelay);
}

FString AHueDelayBlock::GetStateText() const
{
	if (bHolding)
	{
		const int64 RemainingMs = FMath::Max<int64>(0, ReleaseTimeMs - GetHudSimTimeMs());
		return FString::Printf(TEXT("Holding %s, releases in %.2f s | %s"),
			HueColor::Label(HeldPulse.Color), HueTime::MsToSeconds(RemainingMs), *LastInputText);
	}
	return FString::Printf(TEXT("Delay %.2f s | %s"), DelaySeconds, *Super::GetStateText());
}

void AHueDelayBlock::RefreshVisuals()
{
	// TextRender line break is "<br>".
	LabelString = bHolding
		? FString::Printf(TEXT("%.2fs<br>[%s]"), DelaySeconds, HueColor::Label(HeldPulse.Color))
		: FString::Printf(TEXT("%.2fs"), DelaySeconds);
	LabelColor = TileLabelColor();
	Super::RefreshVisuals();
}

void AHueDelayBlock::SetDelaySeconds(float NewDelay)
{
	DelaySeconds = HueModuleBlocksPrivate::SnapDelay(NewDelay);
	RefreshVisuals();
}

void AHueDelayBlock::AdjustDelay(int32 Steps)
{
	SetDelaySeconds(DelaySeconds + static_cast<float>(Steps) * DelayStep);
}

// =============================================================================================================
// Mixer
// =============================================================================================================

AHueMixerBlock::AHueMixerBlock()
{
	ModuleType = EHueModuleType::Mixer;
	BlockDisplayName = TEXT("Mixer");
	TileArt = EHueTileArt::Mixer;
	BaseColor = TileWoodColor();
	SetLabelText(FString(), TileLabelColor());
}

EHueDir AHueMixerBlock::GetInputFace(int32 Input) const
{
	return Input == 0 ? HueDir::RotatePlus90(Facing) : HueDir::RotateMinus90(Facing);
}

int32 AHueMixerBlock::GetInputIndexForTravel(EHueDir TravelDir) const
{
	const EHueDir EntryFace = HueDir::Opposite(TravelDir);
	if (EntryFace == GetInputFace(0))
	{
		return 0;
	}
	if (EntryFace == GetInputFace(1))
	{
		return 1;
	}
	return INDEX_NONE;
}

EPulseResponse AHueMixerBlock::ReceivePulse(FPulseData& Pulse, UPulseSubsystem& Sim)
{
	const EHueDir EntryFace = HueDir::Opposite(Pulse.Direction);
	const int32 Input = GetInputIndexForTravel(Pulse.Direction);
	if (Input == INDEX_NONE)
	{
		const FString Why = (EntryFace == Facing)
			? FString::Printf(TEXT("the %s face is the output, not an input"), HueDir::ToString(EntryFace))
			: FString::Printf(TEXT("no input on the %s face"), HueDir::ToString(EntryFace));
		ReportBlocked(Pulse, Sim, Why);
		return EPulseResponse::Consumed;
	}

	const int64 NowMs = Sim.GetSimTimeMs();
	const int64 WindowMs = Sim.GetMixWindowMs();

	if (bWaiting && Input == WaitingInput)
	{
		// Second pulse on the input that is already waiting: rejected, the waiting pulse keeps its window.
		LastInputText = FString::Printf(TEXT("rejected: %s at in%d @%.2fs"), HueColor::Label(Pulse.Color), Input, HueTime::MsToSeconds(NowMs));
		LastFailure = FString::Printf(TEXT("in%d (%s) already waiting with %s - extra %s pulse rejected"),
			Input, HueDir::ToString(EntryFace), HueColor::Label(WaitingColor), HueColor::Label(Pulse.Color));
		LastFailureMs = NowMs;
		Sim.Report(EHueFeedbackKind::Warning, FString::Printf(TEXT("%s: %s"), *DescribeBlock(), *LastFailure), Cell);
		FlashBlocked(EntryFace);
		UHuePlaytestLog::Note(this, EHuePlaytestEvent::OtherFlash, GetBoard(), FString::Printf(TEXT("%s: %s"), *DescribeBlock(), *LastFailure));
		return EPulseResponse::Consumed;
	}

	NoteInput(Pulse, Sim);
	LastArrivalMs[Input] = NowMs;
	LastArrivalColor[Input] = Pulse.Color;

	if (bWaiting && NowMs - WaitingSinceMs > WindowMs)
	{
		// Defensive only: the timeout event (same time or earlier) normally clears a stale wait first.
		const FString Reason = FString::Printf(TEXT("timeout: other input did not arrive within %s s"),
			*FString::SanitizeFloat(HueTime::MsToSeconds(WindowMs)));
		ClearWaiting();
		ReportMixFailure(Sim, Reason, TEXT("waiting pulse discarded"), EntryFace);
	}

	if (!bWaiting)
	{
		StartWaiting(Input, Pulse, NowMs, Sim);
		RefreshVisuals();
		return EPulseResponse::Consumed;
	}

	// Second input on the other side, inside the inclusive window (arrivals run before the timeout event).
	const EHueColor FirstColor = WaitingColor;
	const EHueColor SecondColor = Pulse.Color;
	const int32 FirstInput = WaitingInput;
	const int32 OutOps = FMath::Min(WaitingOps, Pulse.RemainingOps);
	const int64 DeltaMs = NowMs - WaitingSinceMs;

	// Clear first (++EventSerial invalidates the pending timeout; the waiting signal leaves the cap count).
	ClearWaiting();

	EHueColor Mixed = EHueColor::N;
	if (HueColor::Mix(FirstColor, SecondColor, Mixed))
	{
		LastFailure.Reset();
		LastFailureMs = -1;
		const int32 NewId = Sim.EmitPulse(Mixed, Cell, Facing, NowMs, OutOps);
		if (NewId != INDEX_NONE)
		{
			// Softly: the notes of both lights sounding together (R + C -> the whole chord).
			UHueAudioSubsystem::PlayColor(this, Mixed, 0.35f);
			NoteOutput(FString::Printf(TEXT("%s (%s+%s, dt %.2fs)"), *FormatOutput(Mixed, Facing, NowMs),
				HueColor::Label(FirstColor), HueColor::Label(SecondColor), HueTime::MsToSeconds(DeltaMs)));
			// Spelled out in primary slots, so the rule shows itself: the parts add up (R[R--] + C[-GB] -> W[RGB]).
			Sim.Report(EHueFeedbackKind::Info,
				FString::Printf(TEXT("%s: %s + %s -> %s (dt %.2f s)"), *DescribeBlock(),
					*HueColor::LabelWithSlots(FirstColor), *HueColor::LabelWithSlots(SecondColor), *HueColor::LabelWithSlots(Mixed),
					HueTime::MsToSeconds(DeltaMs)), Cell);
		}
		else
		{
			NoteOutput(FString::Printf(TEXT("mixed @%.2fs but the %s pulse hit the signal limit"), HueTime::MsToSeconds(NowMs), HueColor::Label(Mixed)));
		}
	}
	else
	{
		FString Reason;
		// Slots in every reason: the clash is the primary both sides hold.
		const uint8 Shared = HueColor::ToMask(FirstColor) & HueColor::ToMask(SecondColor);
		if (FirstColor == EHueColor::N || SecondColor == EHueColor::N)
		{
			Reason = FString::Printf(TEXT("%s cannot be mixed (white already holds every primary)"), *HueColor::LabelWithSlots(EHueColor::N));
		}
		else if (FirstColor == SecondColor)
		{
			Reason = FString::Printf(TEXT("matching colours %s+%s share %s"), *HueColor::LabelWithSlots(FirstColor),
				*HueColor::LabelWithSlots(SecondColor), *HueColor::DescribePrimaries(Shared));
		}
		else
		{
			Reason = FString::Printf(TEXT("%s+%s share %s light"), *HueColor::LabelWithSlots(FirstColor),
				*HueColor::LabelWithSlots(SecondColor), *HueColor::DescribePrimaries(Shared));
		}
		const FString Detail = FString::Printf(TEXT("in%d %s + in%d %s, both pulses consumed"),
			FirstInput, HueColor::Label(FirstColor), Input, HueColor::Label(SecondColor));
		ReportMixFailure(Sim, Reason, Detail, EntryFace);
	}

	RefreshVisuals();
	return EPulseResponse::Consumed;
}

void AHueMixerBlock::StartWaiting(int32 Input, const FPulseData& Pulse, int64 NowMs, UPulseSubsystem& Sim)
{
	bWaiting = true;
	WaitingInput = Input;
	WaitingColor = Pulse.Color;
	WaitingSinceMs = NowMs;
	WaitingOps = Pulse.RemainingOps;

	++EventSerial;
	Sim.ScheduleBlockEvent(this, NowMs + Sim.GetMixWindowMs(), EventSerial, HueModuleBlocksPrivate::MixerTimeoutPriority);

	NoteOutput(FString::Printf(TEXT("waiting at in%d until %.2fs"), Input, HueTime::MsToSeconds(NowMs + Sim.GetMixWindowMs())));
}

void AHueMixerBlock::OnScheduledEvent(int32 EventTag, UPulseSubsystem& Sim)
{
	if (!bWaiting || EventTag != EventSerial)
	{
		return; // stale timeout: the wait was mixed, failed or reset after it was scheduled
	}

	const int32 MissingInput = 1 - WaitingInput;
	const FString Reason = FString::Printf(TEXT("timeout: other input did not arrive within %s s"),
		*FString::SanitizeFloat(HueTime::MsToSeconds(Sim.GetMixWindowMs())));
	const FString Detail = FString::Printf(TEXT("in%d %s waited since %.2fs, nothing reached in%d on the %s face"),
		WaitingInput, HueColor::Label(WaitingColor), HueTime::MsToSeconds(WaitingSinceMs),
		MissingInput, HueDir::ToString(GetInputFace(MissingInput)));

	ClearWaiting();
	ReportMixFailure(Sim, Reason, Detail, GetInputFace(MissingInput));
	RefreshVisuals();
}

void AHueMixerBlock::ReportMixFailure(UPulseSubsystem& Sim, const FString& Reason, const FString& Detail, EHueDir Face)
{
	LastFailure = Reason;
	LastFailureMs = Sim.GetSimTimeMs();
	NoteOutput(FString::Printf(TEXT("failed @%.2fs: %s"), HueTime::MsToSeconds(LastFailureMs), *Reason));
	Sim.Report(EHueFeedbackKind::Warning, FString::Printf(TEXT("%s: %s (%s)"), *DescribeBlock(), *Reason, *Detail), Cell);
	FlashBlocked(Face);
	UHuePlaytestLog::Note(this, EHuePlaytestEvent::OtherFlash, GetBoard(), FString::Printf(TEXT("%s: %s"), *DescribeBlock(), *Reason));
}

void AHueMixerBlock::ClearWaiting()
{
	bWaiting = false;
	WaitingInput = INDEX_NONE;
	WaitingColor = EHueColor::A;
	WaitingSinceMs = 0;
	WaitingOps = 0;
	++EventSerial;
}

void AHueMixerBlock::ResetBlock()
{
	ClearWaiting();
	LastArrivalMs[0] = LastArrivalMs[1] = -1;
	LastArrivalColor[0] = LastArrivalColor[1] = EHueColor::A;
	LastFailure.Reset();
	LastFailureMs = -1;
	Super::ResetBlock();
}

void AHueMixerBlock::GetPorts(TArray<FHuePort>& OutPorts) const
{
	for (int32 Input = 0; Input < 2; ++Input)
	{
		FHuePort In;
		In.Face = GetInputFace(Input);
		In.Kind = EHuePortKind::Input;
		OutPorts.Add(In);
	}

	FHuePort Out;
	Out.Face = Facing;
	Out.Kind = EHuePortKind::Output;
	OutPorts.Add(Out);
}

FString AHueMixerBlock::GetRuleText() const
{
	const AHueBoard* Board = GetBoard();
	const double WindowSeconds = Board ? Board->MixWindowSeconds : 0.5;
	return FString::Printf(TEXT("Adds light: one pulse per input within %s s -> one pulse out %s holding both sets of parts: R[R--] + C[-GB] = W[RGB], R[R--] + G[-G-] = Y[RG-]. in0 = %s face, in1 = %s face. A part on both sides fails (R + R, R + Y, anything + W), so does a timeout."),
		*FString::SanitizeFloat(WindowSeconds), HueDir::ToString(Facing),
		HueDir::ToString(GetInputFace(0)), HueDir::ToString(GetInputFace(1)));
}

FString AHueMixerBlock::DescribeArrival(int32 Input) const
{
	if (LastArrivalMs[Input] < 0)
	{
		return FString::Printf(TEXT("in%d -"), Input);
	}
	return FString::Printf(TEXT("in%d %s @%.2fs"), Input, HueColor::Label(LastArrivalColor[Input]), HueTime::MsToSeconds(LastArrivalMs[Input]));
}

FString AHueMixerBlock::GetStateText() const
{
	// GDD: arrival labels per input let the player see which route needs adjusting.
	TArray<FString> Parts;
	if (bWaiting)
	{
		Parts.Add(FString::Printf(TEXT("waiting: in%d %s since %.2fs"),
			WaitingInput, HueColor::Label(WaitingColor), HueTime::MsToSeconds(WaitingSinceMs)));
	}
	Parts.Add(DescribeArrival(0));
	Parts.Add(DescribeArrival(1));
	if (LastArrivalMs[0] >= 0 && LastArrivalMs[1] >= 0)
	{
		Parts.Add(FString::Printf(TEXT("dt %.2fs"), HueTime::MsToSeconds(FMath::Abs(LastArrivalMs[0] - LastArrivalMs[1]))));
	}
	if (!LastFailure.IsEmpty())
	{
		Parts.Add(FString::Printf(TEXT("failed @%.2fs: %s"), HueTime::MsToSeconds(FMath::Max<int64>(0, LastFailureMs)), *LastFailure));
	}
	else if (!LastOutputText.IsEmpty())
	{
		Parts.Add(LastOutputText);
	}
	return FString::Join(Parts, TEXT(" | "));
}

void AHueMixerBlock::RefreshVisuals()
{
	// The chamber glows with the waiting colour; the dots say it is waiting for the other input.
	LabelString = bWaiting ? TEXT("...") : TEXT("");
	LabelColor = TileLabelColor();
	Super::RefreshVisuals();
}

FLinearColor AHueMixerBlock::GetArtGlowColor() const
{
	return bWaiting ? HueColor::ToLinear(WaitingColor) * 1.6f : LampGlowColor();
}
