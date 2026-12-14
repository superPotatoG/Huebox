#pragma once

#include "CoreMinimal.h"
#include "Blocks/PulseBlock.h"
#include "HueFixedBlocks.generated.h"

class AReactiveRig;

/**
 * Source base output: emits one finite pulse of EmitColor in direction Facing when a run starts (t = 0).
 * There is no continuous beam. Fixed (not removable). Pulses that hit a source are blocked.
 */
UCLASS()
class HUEBOX_API AHueSourceBlock : public APulseBlock
{
	GENERATED_BODY()

public:
	AHueSourceBlock();

	virtual void GetPorts(TArray<FHuePort>& OutPorts) const override;
	virtual FString GetRuleText() const override;
	virtual FString GetStateText() const override;
	virtual void RefreshVisuals() override;
	/** The lamp's window shows the colour it sends. */
	virtual FLinearColor GetArtGlowColor() const override;

	EHueColor GetEmitColor() const { return EmitColor; }
	void SetEmitColor(EHueColor InColor);

	/** Faces that emit one pulse each at t = 0 (board-local). Empty = the facing only. Several make a source base
	 *  (GDD 4: one base with four B outputs in Level 2). */
	void SetEmitFaces(const TArray<EHueDir>& Faces);
	/** The faces that emit, in emission order (never empty). */
	void GetEmitFaces(TArray<EHueDir>& OutFaces) const;
	bool IsMultiOutput() const { return EmitFaces.Num() > 1; }

	/** Called by the subsystem after it emitted this source's pulses (one per emit face). */
	void NotifyEmitted(int64 TimeMs);

protected:
	UPROPERTY(EditAnywhere, Category = "Hue|Source")
	EHueColor EmitColor = EHueColor::B;

	UPROPERTY(EditAnywhere, Category = "Hue|Source")
	TArray<EHueDir> EmitFaces;

private:
	/** "E N W S" (or the facing). */
	FString DescribeEmitFaces() const;
};

/**
 * Receiving port of the reactive mechanism. Accepts pulses through AcceptFaces only. All motion pulses (A / B / N)
 * that arrive at the same logical time are grouped: if they disagree in colour the state is unchanged and a conflict
 * is shown, otherwise the colour is applied to the linked rig. Key colours (G, Y, ...) never join that group: each
 * one makes the rig's performer do its move (AReactiveRig::PerformKeyAction). Never emits another pulse.
 */
UCLASS()
class HUEBOX_API AHueReceiverBlock : public APulseBlock
{
	GENERATED_BODY()

public:
	AHueReceiverBlock();

	virtual EPulseResponse ReceivePulse(FPulseData& Pulse, UPulseSubsystem& Sim) override;
	virtual void OnTimeGroupEnd(UPulseSubsystem& Sim) override;
	virtual void ResetBlock() override;
	virtual void GetPorts(TArray<FHuePort>& OutPorts) const override;
	virtual FString GetRuleText() const override;
	virtual FString GetStateText() const override;
	virtual void RefreshVisuals() override;
	/** The window's panes show the colour she holds. */
	virtual FLinearColor GetArtGlowColor() const override;

	void SetAcceptFaces(const TArray<EHueDir>& Faces);
	const TArray<EHueDir>& GetAcceptFaces() const { return AcceptFaces; }

	void SetRig(AReactiveRig* InRig);
	AReactiveRig* GetRig() const { return Rig; }

	/** Colour currently held (N after reset). */
	EHueColor GetCurrentColor() const { return CurrentColor; }
	/** A motion colour has reached it this attempt (before that it holds no light of its own: N is only the default). */
	bool HasReceivedLight() const { return bHasLight; }
	/** The tile's text: the colour the board's current objective wants, with "?" until it holds it (a key colour keeps
	 *  its "?" - it is a move, not a state); without objectives the colour it holds, or "-" before any light. */
	FString MakeLabel() const;

	/** Every colour actually delivered to the rig during this attempt (logical seconds): applied motion colours and
	 *  key moves, in delivery order. Cleared on reset. */
	const TArray<FHueColorEvent>& GetAppliedHistory() const { return AppliedHistory; }
	/** Number of conflicts (different colours at the same logical time) during this attempt. */
	int32 GetConflictCount() const { return ConflictCount; }
	/** The conflicts of this attempt: when, and which colours cancelled out. Cleared on reset. */
	const TArray<FHueColorConflict>& GetConflicts() const { return Conflicts; }

protected:
	TArray<FHueColorEvent> AppliedHistory;
	int32 ConflictCount = 0;
	TArray<FHueColorConflict> Conflicts;

	/** Faces (board-local) through which pulses may enter. */
	UPROPERTY(EditAnywhere, Category = "Hue|Receiver")
	TArray<EHueDir> AcceptFaces;

	/** Required reference: the mechanism this port drives. Strong UPROPERTY (GDD: TObjectPtr for required refs). */
	UPROPERTY(EditAnywhere, Category = "Hue|Receiver")
	TObjectPtr<AReactiveRig> Rig;

	EHueColor CurrentColor = EHueColor::N;
	bool bHasLight = false;

	/** Motion colours received during the current logical time step. */
	TArray<EHueColor, TInlineAllocator<4>> PendingColors;
	/** Key colours received during the current logical time step (each delivered once). */
	TArray<EHueColor, TInlineAllocator<2>> PendingKeyColors;
	int64 PendingTimeMs = 0;

	/** Applies the instant's motion colour (or reports the conflict). */
	void ResolveMotionGroup(UPulseSubsystem& Sim);
	/** Hands the instant's key colours to the rig as moves. */
	void DeliverKeyColors(UPulseSubsystem& Sim);

	/** Entry face of the latest accepted pulse (where the conflict flash is drawn). */
	EHueDir LastEntryFace = EHueDir::West;

	/** "West, South" */
	FString DescribeAcceptFaces() const;
};

/** Solid obstruction: absorbs any pulse. Fixed. */
UCLASS()
class HUEBOX_API AHueBarrierBlock : public APulseBlock
{
	GENERATED_BODY()

public:
	AHueBarrierBlock();

	virtual EPulseResponse ReceivePulse(FPulseData& Pulse, UPulseSubsystem& Sim) override;
	virtual FString GetRuleText() const override;
	virtual FString GetStateText() const override;
};

/**
 * Brick: a lock on the grid that only its own colour opens (the grid twin of the stage board). A pulse of BrickColor
 * hitting it through any face is used up breaking it; from the end of that logical instant the cell is open and later
 * pulses pass straight through, unchanged. Any other colour is blocked while it stands. Reset restores the brick.
 * Fixed. Shown as a glazed brick with an ice-crack pattern (a source is a round lamp), its letter in the middle.
 */
UCLASS()
class HUEBOX_API AHueBrickBlock : public APulseBlock
{
	GENERATED_BODY()

public:
	AHueBrickBlock();

	virtual EPulseResponse ReceivePulse(FPulseData& Pulse, UPulseSubsystem& Sim) override;
	virtual void OnTimeGroupEnd(UPulseSubsystem& Sim) override;
	virtual void ResetBlock() override;
	virtual FString GetRuleText() const override;
	virtual FString GetStateText() const override;
	virtual void RefreshVisuals() override;
	/** The glazed face glows in the colour that opens it. */
	virtual FLinearColor GetArtGlowColor() const override;

	EHueColor GetBrickColor() const { return BrickColor; }
	void SetBrickColor(EHueColor InColor);
	bool IsBroken() const { return bBroken; }
	/** Logical time (ms) the brick broke this attempt; -1 while it stands. */
	int64 GetBrokenAtMs() const { return BrokenAtMs; }

protected:
	UPROPERTY(EditAnywhere, Category = "Hue|Brick")
	EHueColor BrickColor = EHueColor::B;

	bool bBroken = false;
	/** A matching pulse hit it during the current instant; it opens in OnTimeGroupEnd, so pulses arriving at the same
	 *  time are still stopped whatever order the queue hands them over in. */
	bool bBreakPending = false;
	int64 BrokenAtMs = -1;
};
