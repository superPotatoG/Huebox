#include "Blocks/HueFixedBlocks.h"

#include "Audio/HueAudio.h"
#include "Game/HuePlaytestLog.h"
#include "Grid/HueBoard.h"
#include "Rig/ReactiveRig.h"
#include "Simulation/PulseSubsystem.h"

// Named (not anonymous) namespace: unity builds merge several .cpp files into one translation unit.
namespace HueFixedBlocksPrivate
{
	/** Sources and receivers: flat tiles slightly larger than the 80 cm modules, so fixed units stand out. */
	const FVector FixedTileScale(0.86f, 0.86f, 0.06f);
	/** Barrier: a near-black tile filling the cell, a little thicker. */
	const FVector BarrierTileScale(0.98f, 0.98f, 0.1f);
	const FLinearColor BarrierColor(0.04f, 0.04f, 0.045f);
	/** Brick: a thick slab in its colour filling the cell (thicker than the flat sources); once broken, a thin dark rim
	 *  stays as a trace. */
	const FVector BrickStandingScale(0.98f, 0.98f, 0.16f);
	const FVector BrickBrokenScale(0.9f, 0.9f, 0.015f);
	constexpr float BrickBrokenDim = 0.22f;
}

// =============================================================================================================
// Source
// =============================================================================================================

AHueSourceBlock::AHueSourceBlock()
{
	bRemovable = false;
	// Fixed in the exercises (bRemovable false); the type lets a sandbox-placed one go back into the supply.
	ModuleType = EHueModuleType::Source;
	BlockDisplayName = TEXT("Source");
	BodyScale = HueFixedBlocksPrivate::FixedTileScale;
	ApplyBodyLayout();
	// A lacquered lamp on a wooden tile; its window glows in the emitted colour, the letter in the middle.
	TileArt = EHueTileArt::Source;
	BaseColor = TileWoodColor();
	SetLabelText(HueColor::Label(EmitColor), TileLabelColor());
}

FLinearColor AHueSourceBlock::GetArtGlowColor() const
{
	return HueColor::ToLinear(EmitColor) * 1.6f;
}

void AHueSourceBlock::GetPorts(TArray<FHuePort>& OutPorts) const
{
	TArray<EHueDir> Faces;
	GetEmitFaces(Faces);
	for (const EHueDir Face : Faces)
	{
		FHuePort Out;
		Out.Face = Face;
		Out.Kind = EHuePortKind::Output;
		OutPorts.Add(Out);
	}
}

FString AHueSourceBlock::GetRuleText() const
{
	if (IsMultiOutput())
	{
		return FString::Printf(TEXT("Source base: emits one %s pulse through each of its %d outputs (%s) when the run starts (t = 0). Blocks incoming pulses."),
			HueColor::Label(EmitColor), EmitFaces.Num(), *DescribeEmitFaces());
	}
	return FString::Printf(TEXT("Emits one %s pulse travelling %s when the run starts (t = 0). Blocks incoming pulses."),
		HueColor::Label(EmitColor), *DescribeEmitFaces());
}

void AHueSourceBlock::SetEmitFaces(const TArray<EHueDir>& Faces)
{
	// Unique faces, in the given order (that is the emission order).
	EmitFaces.Reset();
	for (const EHueDir Face : Faces)
	{
		EmitFaces.AddUnique(Face);
	}
	RebuildPortMarkers();
	RefreshVisuals();
}

void AHueSourceBlock::GetEmitFaces(TArray<EHueDir>& OutFaces) const
{
	OutFaces.Reset();
	if (EmitFaces.Num() == 0)
	{
		OutFaces.Add(Facing);
	}
	else
	{
		OutFaces.Append(EmitFaces);
	}
}

FString AHueSourceBlock::DescribeEmitFaces() const
{
	TArray<EHueDir> Faces;
	GetEmitFaces(Faces);
	TArray<FString> Names;
	for (const EHueDir Face : Faces)
	{
		Names.Add(HueDir::ToString(Face));
	}
	return FString::Join(Names, TEXT(" "));
}

FString AHueSourceBlock::GetStateText() const
{
	if (LastOutputText.IsEmpty())
	{
		return IsMultiOutput()
			? FString::Printf(TEXT("Ready: fires %d x %s at t = 0"), EmitFaces.Num(), HueColor::Label(EmitColor))
			: FString::Printf(TEXT("Ready: fires %s at t = 0"), HueColor::Label(EmitColor));
	}
	return Super::GetStateText();
}

void AHueSourceBlock::RefreshVisuals()
{
	BaseColor = TileWoodColor();
	// Just the colour letter: the output arrows on its faces show how many it fires (a base has one on each face).
	LabelString = HueColor::Label(EmitColor);
	LabelColor = TileLabelColor();
	Super::RefreshVisuals();
}

void AHueSourceBlock::SetEmitColor(EHueColor InColor)
{
	EmitColor = InColor;
	RefreshVisuals();
}

void AHueSourceBlock::NotifyEmitted(int64 TimeMs)
{
	if (IsMultiOutput())
	{
		NoteOutput(FString::Printf(TEXT("out: %d x %s to %s @%.2fs"), EmitFaces.Num(), HueColor::Label(EmitColor),
			*DescribeEmitFaces(), HueTime::MsToSeconds(TimeMs)));
		return;
	}
	NoteOutput(FormatOutput(EmitColor, Facing, TimeMs));
}

// =============================================================================================================
// Receiver
// =============================================================================================================

AHueReceiverBlock::AHueReceiverBlock()
{
	bRemovable = false;
	ModuleType = EHueModuleType::Receiver;
	BlockDisplayName = TEXT("Receiver");
	// Permissive default for receivers placed by hand; layouts always call SetAcceptFaces.
	AcceptFaces = { EHueDir::East, EHueDir::North, EHueDir::West, EHueDir::South };
	BodyScale = HueFixedBlocksPrivate::FixedTileScale;
	ApplyBodyLayout();
	// A round carved window; its panes glow in the colour it holds (N = white), the letter in the middle.
	TileArt = EHueTileArt::Receiver;
	BaseColor = TileWoodColor();
	SetLabelText(TEXT("-"), TileLabelColor());
}

FLinearColor AHueReceiverBlock::GetArtGlowColor() const
{
	// Holding a light: the panes show it. Before that they are tinted faintly with the colour wanted next, so the
	// tile reads "needs R" - never a white glow it does not hold (that read as "this wants W").
	if (bHasLight)
	{
		return HueColor::ToLinear(CurrentColor) * 1.4f;
	}
	EHueColor Wanted = EHueColor::N;
	const AHueBoard* OwnerBoard = GetBoard();
	return OwnerBoard && OwnerBoard->GetWantedColor(Wanted)
		? HueColor::ToLinear(Wanted) * 0.55f
		: LampGlowColor() * 0.35f;
}

FString AHueReceiverBlock::MakeLabel() const
{
	const AHueBoard* OwnerBoard = GetBoard();
	EHueColor Wanted = EHueColor::N;
	if (OwnerBoard && OwnerBoard->GetWantedColor(Wanted))
	{
		const bool bHeld = bHasLight && CurrentColor == Wanted && HueColor::DrivesRig(Wanted);
		return FString(HueColor::Label(Wanted)) + (bHeld ? TEXT("") : TEXT("?"));
	}
	if (OwnerBoard && OwnerBoard->AreObjectivesComplete())
	{
		return TEXT("OK");
	}
	return bHasLight ? FString(HueColor::Label(CurrentColor)) : FString(TEXT("-"));
}

EPulseResponse AHueReceiverBlock::ReceivePulse(FPulseData& Pulse, UPulseSubsystem& Sim)
{
	const EHueDir EntryFace = HueDir::Opposite(Pulse.Direction);
	if (!AcceptFaces.Contains(EntryFace))
	{
		ReportBlocked(Pulse, Sim, FString::Printf(TEXT("no input on the %s face (accepts: %s)"),
			HueDir::ToString(EntryFace), *DescribeAcceptFaces()));
		return EPulseResponse::Consumed;
	}

	const int64 NowMs = Sim.GetSimTimeMs();
	if ((PendingColors.Num() > 0 || PendingKeyColors.Num() > 0) && PendingTimeMs != NowMs)
	{
		// Defensive: a previous group was never closed; resolve it before starting a new one.
		OnTimeGroupEnd(Sim);
	}

	NoteInput(Pulse, Sim);
	LastEntryFace = EntryFace;
	PendingTimeMs = NowMs;
	// Key colours stay out of the motion group: they can neither move the dancer nor cancel an A / B / N arriving at
	// the same time. Both are delivered in OnTimeGroupEnd, once every arrival of this logical time has been seen.
	if (HueColor::DrivesRig(Pulse.Color))
	{
		PendingColors.Add(Pulse.Color);
	}
	else
	{
		PendingKeyColors.AddUnique(Pulse.Color);
	}
	return EPulseResponse::Consumed;
}

void AHueReceiverBlock::OnTimeGroupEnd(UPulseSubsystem& Sim)
{
	ResolveMotionGroup(Sim);
	DeliverKeyColors(Sim);
}

void AHueReceiverBlock::DeliverKeyColors(UPulseSubsystem& Sim)
{
	if (PendingKeyColors.Num() == 0)
	{
		return;
	}
	const double TimeSeconds = HueTime::MsToSeconds(PendingTimeMs);
	for (const EHueColor Key : PendingKeyColors)
	{
		FHueColorEvent Event;
		Event.TimeSeconds = static_cast<float>(TimeSeconds);
		Event.Color = Key;
		AppliedHistory.Add(Event);

		if (IsValid(Rig))
		{
			Rig->PerformKeyAction(Key);
		}
		UHueAudioSubsystem::PlayColor(this, Key, 0.8f);
		NoteOutput(FString::Printf(TEXT("%s move @%.2fs"), HueColor::Label(Key), TimeSeconds));
		Sim.Report(EHueFeedbackKind::Info,
			FString::Printf(TEXT("Receiver -> %s: the %s move"), HueColor::Label(Key), HueColor::Name(Key)), Cell);
	}
	PendingKeyColors.Reset();
}

void AHueReceiverBlock::ResolveMotionGroup(UPulseSubsystem& Sim)
{
	if (PendingColors.Num() == 0)
	{
		return;
	}

	TArray<EHueColor, TInlineAllocator<3>> Distinct;
	for (const EHueColor Color : PendingColors)
	{
		Distinct.AddUnique(Color);
	}
	PendingColors.Reset();
	const double TimeSeconds = HueTime::MsToSeconds(PendingTimeMs);

	if (Distinct.Num() > 1)
	{
		// Different colours at the same logical time cancel: state unchanged (GDD).
		++ConflictCount;
		FHueColorConflict& Conflict = Conflicts.AddDefaulted_GetRef();
		Conflict.TimeSeconds = static_cast<float>(TimeSeconds);
		Conflict.Colors.Append(Distinct);
		TArray<FString> Names;
		for (const EHueColor Color : Distinct)
		{
			Names.Add(HueColor::Label(Color));
		}
		const FString List = FString::Join(Names, TEXT(" + "));
		NoteOutput(FString::Printf(TEXT("conflict @%.2fs: %s (unchanged)"), TimeSeconds, *List));
		Sim.Report(EHueFeedbackKind::Warning,
			FString::Printf(TEXT("%s: conflict at %.2fs - %s arrived at the same time; colour unchanged (%s)"),
				*DescribeBlock(), TimeSeconds, *List, HueColor::Label(CurrentColor)),
			Cell);
		FlashBlocked(LastEntryFace);
		UHuePlaytestLog::Note(this, EHuePlaytestEvent::OtherFlash, GetBoard(), FString::Printf(TEXT("receiver conflict %s at %.2f s"), *List, TimeSeconds));
		return;
	}

	const EHueColor NewColor = Distinct[0];
	CurrentColor = NewColor;
	bHasLight = true;

	FHueColorEvent Event;
	Event.TimeSeconds = static_cast<float>(TimeSeconds);
	Event.Color = NewColor;
	AppliedHistory.Add(Event);

	if (IsValid(Rig))
	{
		Rig->ApplyColor(NewColor);
	}
	// The colour reaching her, as its chord (the receiver is where the light becomes the performance).
	UHueAudioSubsystem::PlayColor(this, NewColor);

	NoteOutput(FString::Printf(TEXT("applied %s @%.2fs"), HueColor::Label(NewColor), TimeSeconds));
	// The reason, not only the letter: the dancer's motion follows from her partner's colour.
	Sim.Report(EHueFeedbackKind::Info, FString::Printf(TEXT("Receiver -> %s: %s"), HueColor::Label(NewColor), HueColor::MotionMeaning(NewColor)), Cell);
	RefreshVisuals();
}

void AHueReceiverBlock::ResetBlock()
{
	CurrentColor = EHueColor::N;
	bHasLight = false;
	PendingColors.Reset();
	PendingKeyColors.Reset();
	PendingTimeMs = 0;
	AppliedHistory.Reset();
	ConflictCount = 0;
	Conflicts.Reset();
	Super::ResetBlock();
}

void AHueReceiverBlock::GetPorts(TArray<FHuePort>& OutPorts) const
{
	for (const EHueDir Face : AcceptFaces)
	{
		FHuePort In;
		In.Face = Face;
		In.Kind = EHuePortKind::Input;
		OutPorts.Add(In);
	}
}

FString AHueReceiverBlock::GetRuleText() const
{
	// What it needs comes first: the big letter on the tile is that colour, "?" until it holds it.
	FString Wanted;
	EHueColor WantedColor = EHueColor::N;
	const AHueBoard* OwnerBoard = GetBoard();
	if (OwnerBoard && OwnerBoard->GetWantedColor(WantedColor))
	{
		const TArray<FHueObjective>& Objectives = OwnerBoard->GetObjectives();
		const int32 Index = OwnerBoard->GetCurrentObjectiveIndex();
		Wanted = FString::Printf(TEXT("Needs %s next (%s) - for \"%s\". "), *HueColor::LabelWithSlots(WantedColor),
			HueColor::MotionMeaning(WantedColor), Objectives.IsValidIndex(Index) ? *Objectives[Index].Description : TEXT(""));
	}
	return Wanted + FString::Printf(TEXT("Gives the dancer its colour. Her partner is red: R (same colour) pushes her away, C (not red) pulls her back, W (red + cyan at once) brakes; any other colour makes her do its move where she is. Accepts pulses through: %s. Different R / C / W at the same moment cancel."),
		*DescribeAcceptFaces());
}

FString AHueReceiverBlock::GetStateText() const
{
	return FString::Printf(TEXT("Holding %s | applied %d | conflicts %d | %s"),
		bHasLight ? HueColor::Label(CurrentColor) : TEXT("no light yet"), AppliedHistory.Num(), ConflictCount, *Super::GetStateText());
}

void AHueReceiverBlock::RefreshVisuals()
{
	BaseColor = TileWoodColor();
	LabelString = MakeLabel();
	LabelColor = TileLabelColor();
	Super::RefreshVisuals();
}

void AHueReceiverBlock::SetAcceptFaces(const TArray<EHueDir>& Faces)
{
	AcceptFaces.Reset();
	for (const EHueDir Face : Faces)
	{
		AcceptFaces.AddUnique(Face);
	}
	RebuildPortMarkers();
}

void AHueReceiverBlock::SetRig(AReactiveRig* InRig)
{
	Rig = InRig;
}

FString AHueReceiverBlock::DescribeAcceptFaces() const
{
	if (AcceptFaces.Num() == 0)
	{
		return TEXT("none");
	}
	TArray<FString> Names;
	for (const EHueDir Face : AcceptFaces)
	{
		Names.Add(HueDir::ToString(Face));
	}
	return FString::Join(Names, TEXT(", "));
}

// =============================================================================================================
// Barrier
// =============================================================================================================

AHueBarrierBlock::AHueBarrierBlock()
{
	bRemovable = false;
	ModuleType = EHueModuleType::Barrier;
	BlockDisplayName = TEXT("Barrier");
	BaseColor = HueFixedBlocksPrivate::BarrierColor;
	BodyScale = HueFixedBlocksPrivate::BarrierTileScale;
	ApplyBodyLayout();
	TileArt = EHueTileArt::Barrier;
	SetLabelText(FString(), TileLabelColor()); // no label: the dark wood speaks for itself
}

EPulseResponse AHueBarrierBlock::ReceivePulse(FPulseData& Pulse, UPulseSubsystem& Sim)
{
	// Quiet by design: a barrier is part of the scenery, so absorbing raises no feedback line.
	LastInputText = FString::Printf(TEXT("absorbed %s from %s @%.2fs"),
		HueColor::Label(Pulse.Color), HueDir::ToString(HueDir::Opposite(Pulse.Direction)), HueTime::MsToSeconds(Sim.GetSimTimeMs()));
	return EPulseResponse::Consumed;
}

FString AHueBarrierBlock::GetRuleText() const
{
	return TEXT("Solid obstruction: absorbs every pulse.");
}

FString AHueBarrierBlock::GetStateText() const
{
	return LastInputText.IsEmpty() ? FString(TEXT("Absorbs pulses")) : LastInputText;
}

// =============================================================================================================
// Brick
// =============================================================================================================

AHueBrickBlock::AHueBrickBlock()
{
	bRemovable = false;
	ModuleType = EHueModuleType::Brick;
	BlockDisplayName = TEXT("Brick");
	BodyScale = HueFixedBlocksPrivate::BrickStandingScale;
	ApplyBodyLayout();
	TileArt = EHueTileArt::Brick;
	BaseColor = HueColor::ToLinear(BrickColor);
	SetLabelText(HueColor::Label(BrickColor), TileLabelColor());
}

FLinearColor AHueBrickBlock::GetArtGlowColor() const
{
	return HueColor::ToLinear(BrickColor) * 1.3f;
}

EPulseResponse AHueBrickBlock::ReceivePulse(FPulseData& Pulse, UPulseSubsystem& Sim)
{
	const int64 NowMs = Sim.GetSimTimeMs();
	if (bBroken)
	{
		// An open cell: the pulse travels on unchanged.
		NoteInput(Pulse, Sim);
		NoteOutput(FormatOutput(Pulse.Color, Pulse.Direction, NowMs));
		return EPulseResponse::Continue;
	}

	if (Pulse.Color != BrickColor)
	{
		ReportBlocked(Pulse, Sim, bBreakPending
			? FString::Printf(TEXT("the %s pulse arrived in the same instant it broke - blocked"), HueColor::Label(Pulse.Color))
			: FString::Printf(TEXT("only %s (%s) light breaks it - the %s pulse was blocked"),
				HueColor::Label(BrickColor), HueColor::Name(BrickColor), HueColor::Label(Pulse.Color)));
		return EPulseResponse::Consumed;
	}

	// The key is used up on the brick. It opens when this instant ends (OnTimeGroupEnd), so whether another pulse
	// arriving at the very same time passes never depends on the order the queue processes them in.
	NoteInput(Pulse, Sim);
	if (!bBreakPending)
	{
		bBreakPending = true;
		Sim.Report(EHueFeedbackKind::Info,
			FString::Printf(TEXT("%s: broken by %s at %.2fs - that pulse was used up, the way is open"), *DescribeBlock(),
				HueColor::Label(Pulse.Color), HueTime::MsToSeconds(NowMs)),
			Cell);
	}
	NoteOutput(FString::Printf(TEXT("breaking @%.2fs"), HueTime::MsToSeconds(NowMs)));
	return EPulseResponse::Consumed;
}

void AHueBrickBlock::OnTimeGroupEnd(UPulseSubsystem& Sim)
{
	if (!bBreakPending)
	{
		return;
	}
	bBreakPending = false;
	bBroken = true;
	BrokenAtMs = Sim.GetSimTimeMs();
	NoteOutput(FString::Printf(TEXT("broken @%.2fs"), HueTime::MsToSeconds(BrokenAtMs)));
	RefreshVisuals();
	UHueAudioSubsystem::Play(this, EHueCue::BrickBreak);
}

void AHueBrickBlock::ResetBlock()
{
	bBroken = false;
	bBreakPending = false;
	BrokenAtMs = -1;
	Super::ResetBlock();
}

FString AHueBrickBlock::GetRuleText() const
{
	return FString::Printf(TEXT("A lock: only %s (%s) light breaks it, and that pulse is used up. Other colours are blocked while it stands; once broken, pulses pass straight through. Reset restores it."),
		*HueColor::LabelWithSlots(BrickColor), HueColor::Name(BrickColor));
}

FString AHueBrickBlock::GetStateText() const
{
	if (bBroken)
	{
		return FString::Printf(TEXT("Broken at %.2f s - open | %s"), HueTime::MsToSeconds(BrokenAtMs), *Super::GetStateText());
	}
	return FString::Printf(TEXT("Standing - needs %s | %s"), HueColor::Label(BrickColor), *Super::GetStateText());
}

void AHueBrickBlock::RefreshVisuals()
{
	const FVector WantedScale = bBroken ? HueFixedBlocksPrivate::BrickBrokenScale : HueFixedBlocksPrivate::BrickStandingScale;
	if (!BodyScale.Equals(WantedScale))
	{
		BodyScale = WantedScale;
		ApplyBodyLayout();
	}

	const FLinearColor Color = HueColor::ToLinear(BrickColor);
	if (bBroken)
	{
		BaseColor = FLinearColor(Color.R * HueFixedBlocksPrivate::BrickBrokenDim, Color.G * HueFixedBlocksPrivate::BrickBrokenDim,
			Color.B * HueFixedBlocksPrivate::BrickBrokenDim, 1.f);
		LabelString = FString();
	}
	else
	{
		BaseColor = Color;
		LabelString = HueColor::Label(BrickColor);
	}
	// The glazed face goes with the brick; a thin dark rim stays where it stood.
	SetArtVisible(!bBroken);
	LabelColor = TileLabelColor();
	Super::RefreshVisuals();
}

void AHueBrickBlock::SetBrickColor(EHueColor InColor)
{
	BrickColor = InColor;
	RefreshVisuals();
}
