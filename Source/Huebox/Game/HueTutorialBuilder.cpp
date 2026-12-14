#include "Game/HueTutorialBuilder.h"

#include "CollisionQueryParams.h"
#include "Components/LightComponent.h"
#include "Components/SceneComponent.h"
#include "Components/SkyAtmosphereComponent.h"
#include "Components/SkyLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/CollisionProfile.h"
#include "Engine/DirectionalLight.h"
#include "Engine/Engine.h"
#include "Engine/SkyLight.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/WorldSettings.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "TimerManager.h"

#include "Blocks/HueFixedBlocks.h"
#include "Blocks/HueModuleBlocks.h"
#include "Blocks/PulseBlock.h"
#include "Game/ExhibitManager.h"
#include "Game/HuePlaytestLog.h"
#include "Game/HueboxGameMode.h"
#include "Grid/HueBoard.h"
#include "Player/HueInventoryComponent.h"
#include "Player/HueModulePickup.h"
#include "Player/HueboxPlayerController.h"
#include "Rig/ReactiveRig.h"

namespace HueTutorialPrivate
{
	/** Board i sits at (i * BoardSpacing, 0, 0) relative to the builder. */
	constexpr float BoardSpacing = 1800.f;
	/** Level 2: the exhibition box stands this far east of the rehearsal (both have 14 m stages). */
	constexpr float Level2BoardSpacing = 2200.f;
	/** Supply pickups float this high above the ground. */
	constexpr float PickupHeight = 30.f;
	/** Default cell size of AHueBoard (used only to probe the floor before boards exist). */
	constexpr float ProbeCellSize = 100.f;

	/** Ground slab (relative to the builder): along X it covers every board and stage of the layouts plus these
	 *  margins (west: the player spawn side), across a fixed 50 m band. Four exercises: 108 m, x -2600 .. 8200. */
	constexpr float GroundWestMargin = 2400.f;
	constexpr float GroundEastMargin = 2000.f;
	constexpr float GroundCenterY = 600.f;
	constexpr float GroundHalfY = 2500.f;
	/** Invisible boundary walls stand this far inside the slab edges. */
	constexpr float WallInset = 100.f;
	constexpr float WallThickness = 20.f;
	constexpr float WallHeight = 400.f;
	/** KillZ this far below the slab top: a fall that still happens ends after ~2 s instead of minutes. */
	constexpr float KillDepth = 2000.f;

	// ---- Layout helpers (keep MakeDefaultTutorialLayouts readable as data) -----------------------------------

	FHueBlockSpec MakeBlock(EHueBlockKind Kind, int32 X, int32 Y, EHueDir Facing = EHueDir::East, bool bRemovable = false)
	{
		FHueBlockSpec Spec;
		Spec.Kind = Kind;
		Spec.Cell = FIntPoint(X, Y);
		Spec.Facing = Facing;
		Spec.bRemovable = bRemovable;
		return Spec;
	}

	FHueBlockSpec MakeSource(int32 X, int32 Y, EHueDir Facing, EHueColor Color = EHueColor::B)
	{
		FHueBlockSpec Spec = MakeBlock(EHueBlockKind::Source, X, Y, Facing);
		Spec.SourceColor = Color;
		return Spec;
	}

	/** Source base: one pulse of Color through each face (in this order) at t = 0. */
	FHueBlockSpec MakeSourceBase(int32 X, int32 Y, std::initializer_list<EHueDir> Faces, EHueColor Color = EHueColor::B)
	{
		FHueBlockSpec Spec = MakeSource(X, Y, EHueDir::East, Color);
		Spec.SourceFaces = TArray<EHueDir>(Faces);
		return Spec;
	}

	/** Receiver facing stays East: AcceptFaces are board-local, so Facing has no rule meaning for receivers. */
	FHueBlockSpec MakeReceiver(int32 X, int32 Y, std::initializer_list<EHueDir> Faces)
	{
		FHueBlockSpec Spec = MakeBlock(EHueBlockKind::Receiver, X, Y);
		Spec.ReceiverFaces = TArray<EHueDir>(Faces);
		return Spec;
	}

	FHueBlockSpec MakeDelay(int32 X, int32 Y, EHueDir Facing, float Seconds, bool bRemovable)
	{
		FHueBlockSpec Spec = MakeBlock(EHueBlockKind::Delay, X, Y, Facing, bRemovable);
		Spec.DelaySeconds = Seconds;
		return Spec;
	}

	FHueBlockSpec MakeBrick(int32 X, int32 Y, EHueColor Color)
	{
		FHueBlockSpec Spec = MakeBlock(EHueBlockKind::Brick, X, Y);
		Spec.BrickColor = Color;
		return Spec;
	}

	FHuePickupSpec MakePickup(EHueModuleType Type, int32 Count, float LocalX, float LocalY)
	{
		FHuePickupSpec Pickup;
		Pickup.Type = Type;
		Pickup.Count = Count;
		Pickup.LocalPosition = FVector2D(LocalX, LocalY);
		return Pickup;
	}

	FHueObjective MakeObjective(EHueObjectiveType Type, const TCHAR* Description)
	{
		FHueObjective Objective;
		Objective.Type = Type;
		Objective.Description = Description;
		return Objective;
	}

	FHueBoardLayout MakeLayout(int32 Index, const TCHAR* Name, const TCHAR* Brief)
	{
		FHueBoardLayout Layout;
		Layout.Name = Name;
		Layout.Brief = Brief;
		Layout.Origin = FVector(Index * BoardSpacing, 0.f, 0.f);
		Layout.GridSize = FIntPoint(6, 6);
		// Stage just behind the far (south) edge of the grid: the viewer north of the board sees the grid in front and
		// the performance behind it in one view (the paper screen sits a further 60 cm back).
		Layout.RigOffset = FVector(-200.f, -170.f, 0.f);
		Layout.TrackLength = 1000.f;
		return Layout;
	}

	// ---- Spawning helpers -------------------------------------------------------------------------------------

	EHueModuleType ToModuleType(EHueBlockKind Kind)
	{
		switch (Kind)
		{
		case EHueBlockKind::Turn:       return EHueModuleType::Turn;
		case EHueBlockKind::ColorShift: return EHueModuleType::ColorShift;
		case EHueBlockKind::Delay:      return EHueModuleType::Delay;
		case EHueBlockKind::Mixer:      return EHueModuleType::Mixer;
		case EHueBlockKind::Source:     return EHueModuleType::Source;
		case EHueBlockKind::Receiver:   return EHueModuleType::Receiver;
		case EHueBlockKind::Brick:      return EHueModuleType::Brick;
		case EHueBlockKind::Barrier:    return EHueModuleType::Barrier;
		default:                        return EHueModuleType::None;
		}
	}

	const TCHAR* KindName(EHueBlockKind Kind)
	{
		switch (Kind)
		{
		case EHueBlockKind::Source:     return TEXT("Source");
		case EHueBlockKind::Receiver:   return TEXT("Receiver");
		case EHueBlockKind::Barrier:    return TEXT("Barrier");
		case EHueBlockKind::Turn:       return TEXT("Turn");
		case EHueBlockKind::ColorShift: return TEXT("Colour shift");
		case EHueBlockKind::Delay:      return TEXT("Delay");
		case EHueBlockKind::Mixer:      return TEXT("Mixer");
		case EHueBlockKind::Brick:      return TEXT("Brick");
		default:                        return TEXT("Block");
		}
	}

	/** Briefs are shared by both play modes; "{Supply}" names where this mode keeps the exercise's modules. */
	FString ResolveBrief(const FString& Brief, EHuePlayMode Mode)
	{
		const TCHAR* const Supply = (Mode == EHuePlayMode::Sandbox)
			? TEXT("Collect the modules on the floor")
			: TEXT("Use the modules in this board's tray");
		return Brief.Replace(TEXT("{Supply}"), Supply, ESearchCase::CaseSensitive);
	}

	/** Instruction mode: the layout's supply goes into the board's tray (instead of floor pickups); slot 1 selected. */
	void FillTray(AHueBoard* Board, const FHueBoardLayout& Layout)
	{
		UHueInventoryComponent* Tray = IsValid(Board) ? Board->GetTray() : nullptr;
		if (!IsValid(Tray))
		{
			UE_LOG(LogHuebox, Warning, TEXT("HueTutorialBuilder: '%s' has no tray - its supply was not handed out"), *Layout.Name);
			return;
		}

		for (const FHuePickupSpec& PickupSpec : Layout.Pickups)
		{
			if (PickupSpec.Type == EHueModuleType::None || PickupSpec.Count <= 0)
			{
				continue;
			}
			const int32 Added = Tray->AddItem(PickupSpec.Type, PickupSpec.Count);
			if (Added < PickupSpec.Count)
			{
				UE_LOG(LogHuebox, Warning, TEXT("HueTutorialBuilder: the tray of '%s' is full - %d of %d %s not added"),
					*Layout.Name, PickupSpec.Count - Added, PickupSpec.Count, HueModule::DisplayName(PickupSpec.Type));
			}
		}
		Tray->SelectSlot(0);
	}

	template <typename ActorType>
	bool WorldHasActor(UWorld* World)
	{
		for (TActorIterator<ActorType> It(World); It; ++It)
		{
			if (IsValid(*It))
			{
				return true;
			}
		}
		return false;
	}

	/** True if level geometry already provides a floor at Location (within half a metre of its height). */
	bool HasFloorAt(const UWorld* World, const FVector& Location)
	{
		FCollisionObjectQueryParams ObjectParams;
		ObjectParams.AddObjectTypesToQuery(ECC_WorldStatic);
		ObjectParams.AddObjectTypesToQuery(ECC_WorldDynamic);
		const FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(HueGroundProbe), /*bTraceComplex*/ false);

		FHitResult Hit;
		const bool bHit = World->LineTraceSingleByObjectType(Hit, Location + FVector(0.f, 0.f, 200.f),
			Location - FVector(0.f, 0.f, 200.f), ObjectParams, QueryParams);
		return bHit && FMath::Abs(Hit.ImpactPoint.Z - Location.Z) <= 50.f;
	}

	/**
	 * Four hidden walls around the ground slab (FloorCenter = centre of its top face). Profile InvisibleWall blocks
	 * pawns but ignores the Visibility channel, so interaction and drop traces pass through. Spawned actors are added
	 * to OutSpawned (the builder's UPROPERTY list), which also destroys them with the builder.
	 */
	/** X extent of the ground slab (relative to the builder): every grid and stage of Layouts, plus the margins. */
	struct FGroundSpan
	{
		float CenterX = 0.f;
		float HalfX = 0.f;
	};

	FGroundSpan ComputeGroundSpan(const TArray<FHueBoardLayout>& Layouts)
	{
		float MinX = 0.f;
		float MaxX = 0.f;
		bool bAny = false;
		for (const FHueBoardLayout& Layout : Layouts)
		{
			const float GridMax = Layout.Origin.X + Layout.GridSize.X * ProbeCellSize;
			const float StageMin = Layout.Origin.X + Layout.RigOffset.X;
			const float StageMax = StageMin + Layout.TrackLength;
			const float LayoutMin = FMath::Min(Layout.Origin.X, StageMin);
			const float LayoutMax = FMath::Max(GridMax, StageMax);
			MinX = bAny ? FMath::Min(MinX, LayoutMin) : LayoutMin;
			MaxX = bAny ? FMath::Max(MaxX, LayoutMax) : LayoutMax;
			bAny = true;
		}
		MinX -= GroundWestMargin;
		MaxX += GroundEastMargin;
		return FGroundSpan{ 0.5f * (MinX + MaxX), 0.5f * (MaxX - MinX) };
	}

	void SpawnBoundaryWalls(UWorld* World, AActor* Owner, const FVector& FloorCenter, float GroundHalfX, TArray<TObjectPtr<AActor>>& OutSpawned)
	{
		const float HalfX = GroundHalfX - WallInset;
		const float HalfY = GroundHalfY - WallInset;
		const float Z = WallHeight * 0.5f;
		struct FWallSpec
		{
			FVector Offset; // centre, relative to FloorCenter
			FVector Size;   // cm
		};
		const FWallSpec Walls[] =
		{
			{ FVector(0.f, HalfY, Z),  FVector(2.f * HalfX + WallThickness, WallThickness, WallHeight) }, // north
			{ FVector(0.f, -HalfY, Z), FVector(2.f * HalfX + WallThickness, WallThickness, WallHeight) }, // south
			{ FVector(HalfX, 0.f, Z),  FVector(WallThickness, 2.f * HalfY + WallThickness, WallHeight) }, // east
			{ FVector(-HalfX, 0.f, Z), FVector(WallThickness, 2.f * HalfY + WallThickness, WallHeight) }, // west
		};

		for (const FWallSpec& Wall : Walls)
		{
			const FTransform WallTransform(FRotator::ZeroRotator, FloorCenter + Wall.Offset, Wall.Size / 100.f);
			AStaticMeshActor* WallActor = World->SpawnActorDeferred<AStaticMeshActor>(AStaticMeshActor::StaticClass(), WallTransform,
				Owner, nullptr, ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
			if (!WallActor)
			{
				continue;
			}
			// Movable first: a static component's mesh cannot be changed at runtime.
			WallActor->SetMobility(EComponentMobility::Movable);
			if (UStaticMeshComponent* WallMesh = WallActor->GetStaticMeshComponent())
			{
				WallMesh->SetStaticMesh(APulseBlock::GetCubeMesh());
				WallMesh->SetCollisionProfileName(TEXT("InvisibleWall"));
				WallMesh->SetCastShadow(false);
			}
			WallActor->SetActorHiddenInGame(true);
			WallActor->Tags.Add(TEXT("HueBoundary"));
			WallActor->FinishSpawning(WallTransform);
			OutSpawned.Add(WallActor);
		}
	}
}

// ---- Construction ---------------------------------------------------------------------------------------------

AHueTutorialBuilder::AHueTutorialBuilder()
{
	PrimaryActorTick.bCanEverTick = false;
	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("SceneRoot"));
	SetCanBeDamaged(false);

	// Defaults live on the CDO so designers see (and can edit) the three exercises in the details panel.
	MakeDefaultTutorialLayouts(Layouts);
}

void AHueTutorialBuilder::MakeDefaultTutorialLayouts(TArray<FHueBoardLayout>& OutLayouts)
{
	using namespace HueTutorialPrivate;

	OutLayouts.Reset();

	// Notation in comments: S Source, R Receiver, X Barrier, K Brick, T Turn, C Colour shift, D Delay, M Mixer.
	// Board-local: East = +X ("right" for the viewer), North = +Y (towards the viewer), 4 cells/s = 0.25 s per cell.

	// ---- Exercise 1: route a signal ------------------------------------------------------------------------------
	{
		FHueBoardLayout& Layout = OutLayouts.Add_GetRef(MakeLayout(0,
			TEXT("1 \u00B7 Route a Signal"),
			TEXT("The source fires one C pulse (cyan) to the right, but a barrier blocks the way. {Supply}, route the pulse up ")
			TEXT("and around, and turn it into R (red) - the receiver shows R? until it gets it: her partner is red, and the ")
			TEXT("same colour pushes the dancer away. A shift flips the parts you choose (aim at it, Z/X): which flips make ")
			TEXT("C[-GB] into R[R--]?")));

		Layout.Blocks = {
			MakeSource(0, 4, EHueDir::East, EHueColor::B),
			MakeBlock(EHueBlockKind::Barrier, 3, 3),
			MakeBlock(EHueBlockKind::Barrier, 3, 4),
			MakeBlock(EHueBlockKind::Barrier, 3, 5),
			MakeReceiver(5, 1, { EHueDir::West }),
		};

		Layout.Pickups = {
			MakePickup(EHueModuleType::Turn, 2, 100.f, 720.f),
			MakePickup(EHueModuleType::ColorShift, 1, 260.f, 720.f),
		};

		FHueObjective TurnsA = MakeObjective(EHueObjectiveType::ReceiverColor, TEXT("Receiver turns R"));
		TurnsA.Color = EHueColor::A;
		FHueObjective PastHalfway = MakeObjective(EHueObjectiveType::PassFarMarker, TEXT("Pushed past the halfway marker"));
		PastHalfway.TrackFraction = 0.5f;
		Layout.Objectives = { TurnsA, PastHalfway };

		// T(1,4) West [W+S]: east-bound pulse turns south. T(1,1) East [E+N]: south-bound turns east.
		// C(2,1): B -> A. Receiver (5,1) gets A through its West face at t = 2.00 s.
		Layout.SolutionBlocks = {
			MakeBlock(EHueBlockKind::Turn, 1, 4, EHueDir::West, true),
			MakeBlock(EHueBlockKind::Turn, 1, 1, EHueDir::East, true),
			MakeBlock(EHueBlockKind::ColorShift, 2, 1, EHueDir::East, true),
		};
	}

	// ---- Exercise 2: change motion -------------------------------------------------------------------------------
	{
		FHueBoardLayout& Layout = OutLayouts.Add_GetRef(MakeLayout(1,
			TEXT("2 \u00B7 Change Motion"),
			TEXT("Two routes are ready. Route 1 shifts C into R (push: her partner's colour; the shift flips R G B). Route 2 ")
			TEXT("is a delayed C (pull: not her partner's colour). Try each alone by ")
			TEXT("collecting a block, then run both: point at the delay block and press Z/X so the pull arrives later. ")
			TEXT("Same-time arrivals cancel out. (A shift placed again starts flipping nothing: Z/X sets it.)")));

		// Route 1: A reaches R (West face) at 1.25 s. Route 2: B reaches R (South face) at 0.75 s + delay, so the
		// default 0.5 s delay collides with the A on purpose (same-time conflict).
		Layout.Blocks = {
			MakeSource(0, 3, EHueDir::East, EHueColor::B),
			MakeBlock(EHueBlockKind::ColorShift, 2, 3, EHueDir::East, true),
			MakeReceiver(5, 3, { EHueDir::West, EHueDir::South }),
			MakeSource(5, 0, EHueDir::North, EHueColor::B),
			MakeDelay(5, 1, EHueDir::North, 0.5f, true),
		};

		FHueObjective PushedFar = MakeObjective(EHueObjectiveType::PassFarMarker, TEXT("Pushed past the far marker"));
		PushedFar.TrackFraction = 0.6f;
		FHueObjective PulledBack = MakeObjective(EHueObjectiveType::ReturnBelow, TEXT("Pulled back past the return marker"));
		PulledBack.TrackFraction = 0.3f;
		Layout.Objectives = { PushedFar, PulledBack };

		// Delay 3.0 s: B arrives at 3.75 s, after the push carried the carriage past 0.6 (needs >= 2.5 s).
		Layout.SolutionBlocks = {
			MakeDelay(5, 1, EHueDir::North, 3.0f, true),
		};
	}

	// ---- Exercise 3: synthesize a stop ---------------------------------------------------------------------------
	{
		FHueBoardLayout& Layout = OutLayouts.Add_GetRef(MakeLayout(2,
			TEXT("3 \u00B7 Synthesize a Stop"),
			TEXT("Route 1 starts the dancer. The mixer adds light: R[R--] + C[-GB] = W[RGB], and white - push and pull at ")
			TEXT("once - brakes her. Both must arrive within 0.5 s. The C route is longer: place the delay on the R route and tune it.")));

		Layout.Blocks = {
			// Route 1: A reaches R (West face) at 1.00 s and starts the carriage.
			MakeSource(0, 3, EHueDir::East, EHueColor::B),
			MakeBlock(EHueBlockKind::ColorShift, 1, 3, EHueDir::East, false),
			MakeReceiver(4, 3, { EHueDir::West, EHueDir::South }),
			// Mixer output North -> (4,2) -> R South face; inputs: West face (input 0), East face (input 1).
			MakeBlock(EHueBlockKind::Mixer, 4, 1, EHueDir::North, false),
			// Route 2: A reaches M's West input at 1.00 s.
			MakeSource(0, 1, EHueDir::East, EHueColor::B),
			MakeBlock(EHueBlockKind::ColorShift, 1, 1, EHueDir::East, false),
			// Route 3: B along row 0, T(5,0) North [N+W] turns it north, T(5,1) West [W+S] turns it west into
			// M's East input at 1.75 s.
			MakeSource(0, 0, EHueDir::East, EHueColor::B),
			MakeBlock(EHueBlockKind::Turn, 5, 0, EHueDir::North, false),
			MakeBlock(EHueBlockKind::Turn, 5, 1, EHueDir::West, false),
		};

		Layout.Pickups = {
			MakePickup(EHueModuleType::Delay, 1, 100.f, 720.f),
		};

		FHueObjective Leave = MakeObjective(EHueObjectiveType::LeaveStart, TEXT("Leaves the start"));
		Leave.TrackFraction = 0.12f;
		FHueObjective Stop = MakeObjective(EHueObjectiveType::StopInZone, TEXT("Stop in the spotlight and hold still for 1 s"));
		Stop.ZoneMin = 0.30f;
		Stop.ZoneMax = 0.56f;
		Stop.MaxSpeedFraction = 0.02f;
		Stop.HoldSeconds = 1.0f;
		Layout.Objectives = { Leave, Stop };

		// D(2,1) East 1.0 s: A reaches M at 2.00 s, B waiting since 1.75 s (dt 0.25 s) -> N leaves M at 2.00 s and
		// reaches R at 2.50 s. Any delay 0.25 .. 1.25 s stops inside the zone.
		Layout.SolutionBlocks = {
			MakeDelay(2, 1, EHueDir::East, 1.0f, true),
		};
	}

	// ---- Exercise 4: colour key ----------------------------------------------------------------------------------
	// Colour is a key, locks have a colour: a blue brick on the grid, a yellow board on the stage. A key colour does
	// nothing to the motion; Y makes the dancer do her move where she is, and the board only breaks for a move made
	// within reach of it - too early she misses, too late she runs into it and the attempt fails. Three steps, each from
	// an earlier idea: open the brick with the spare B (routing, ex 1), make Y = A + G (mixing, ex 3), time it (delay).
	{
		FHueBoardLayout& Layout = OutLayouts.Add_GetRef(MakeLayout(3,
			TEXT("4 · Colour Key"),
			TEXT("A pane of yellow glass stands on the dancer's track. When yellow light (Y) reaches her she strikes, which ")
			TEXT("shatters the glass from the yellow strike zone in front of it - too early she misses, too late she runs ")
			TEXT("into it. {Supply}. 1) BRICK C blocks the push and only C breaks it: turn the spare C into it. 2) Light adds ")
			TEXT("up: R[R--] + G[-G-] = Y[RG-] - mix where they meet. 3) Delay the Y until she is in the strike zone.")));

		Layout.Blocks = {
			// The push: A along row 3 reaches K(3,3) at 0.75 s and R(4,3) (West face) at 1.00 s once K is open. Shipped,
			// the blue brick blocks it: the dancer never starts.
			MakeSource(0, 3, EHueDir::East, EHueColor::A),
			MakeBrick(3, 3, EHueColor::B),
			MakeReceiver(4, 3, { EHueDir::West, EHueDir::South }),
			// The spare: B travelling West along row 4 past (3,4) at 0.25 s and off the board - unless a turn there
			// sends it South into K (0.50 s, before the push).
			MakeSource(4, 4, EHueDir::West, EHueColor::B),
			// The key: A from (2,1) reaches (4,1) at 0.50 s, G from (5,1) at 0.25 s (dt 0.25 s). Without a mixer they
			// cross and stop at the opposite source.
			MakeSource(2, 1, EHueDir::East, EHueColor::A),
			MakeSource(5, 1, EHueDir::West, EHueColor::G),
		};

		Layout.Pickups = {
			MakePickup(EHueModuleType::Turn, 1, 100.f, 720.f),
			MakePickup(EHueModuleType::Mixer, 1, 260.f, 720.f),
			MakePickup(EHueModuleType::Delay, 1, 420.f, 720.f),
		};

		FHueObjective YellowBoard = MakeObjective(EHueObjectiveType::BreakBoard, TEXT("Break the yellow glass"));
		YellowBoard.Color = EHueColor::Y;
		// Three delay steps work: 2.50 s and one step either side (one step moves the dancer 0.075 at cruise 3 m/s). The
		// zone holds the moves of 2.25 / 2.50 / 2.75 s both in the prediction (0.555 / 0.63 / 0.705) and in real physics,
		// which runs ~0.015 ahead (0.57 / 0.645 / 0.72); 2.00 s (0.48 / 0.495) and 3.00 s (0.78 / 0.795) stay >= 0.025
		// outside. The glass stands where a strike from the zone's far end lands (~0.075 on); a strike from further back
		// cracks it, and it bursts as she gets there.
		YellowBoard.ZoneMin = 0.52f;
		YellowBoard.ZoneMax = 0.745f;
		YellowBoard.TrackFraction = 0.80f;
		Layout.Objectives = { YellowBoard };

		// T(3,4) South [S+E]: the spare B turns South and breaks K at 0.50 s; the push passes at 0.75 s, R turns A at
		// 1.00 s and the dancer runs (cruise 3 m/s = 0.075 of the track per 0.25 s). M(4,1) North: Y leaves at 0.50 s,
		// D(4,2) North holds it, R gets it at 1.00 s + delay. Delay 2.50 s -> move at ~0.63, in the strike zone (2.25 s and
		// 2.75 s too); 2.00 s misses and she runs into the glass, 3.00 s is too late.
		Layout.SolutionBlocks = {
			MakeBlock(EHueBlockKind::Turn, 3, 4, EHueDir::South, true),
			MakeBlock(EHueBlockKind::Mixer, 4, 1, EHueDir::North, true),
			MakeDelay(4, 2, EHueDir::North, 2.5f, true),
		};
	}
}

void AHueTutorialBuilder::MakeLevel2Layouts(TArray<FHueBoardLayout>& OutLayouts)
{
	using namespace HueTutorialPrivate;

	OutLayouts.Reset();

	// Level 2 is its own map (Lvl_Exhibit, AHueExhibitBuilder) with two boards: the rehearsal, then the exhibition box.
	// Both share one stage (1400 cm track, same glass, strike zone and far marker) and one rhythm - push at 0.75 s,
	// yellow at 4.25 s, pull back at 4.75 s - so the box only adds the brake (and a bigger board to route on).

	// ---- Level 2a: rehearsal ----------------------------------------------------------------------------------------
	// The bridge from exercise 4 (3 modules) to the box (17): three jobs from one activation, 8 modules. A source base
	// with two C outputs (east, south) and a receiver with three faces (north, east, south): the south C becomes the
	// push, the east C - held back - the pull, and the R + G key pair makes the yellow. One delay is tight (the yellow,
	// three settings), the other only has to come late enough (the pull back, once she is past the far marker).
	{
		FHueBoardLayout& Layout = OutLayouts.Add_GetRef(MakeLayout(0,
			TEXT("Level 2a · Rehearsal"),
			TEXT("A rehearsal of the commission, without the brake: from one activation the dancer leaves her partner, ")
			TEXT("breaks the yellow glass, runs past the far marker and is pulled back past the centre. The base fires two ")
			TEXT("C pulses (east, south); the R and G sources are for the yellow. {Supply}. Each job has its own face of the ")
			TEXT("receiver: push R, yellow R + G, pull back C.")));
		Layout.GridSize = FIntPoint(7, 7);
		Layout.TrackLength = 1400.f;

		Layout.Blocks = {
			MakeSourceBase(3, 5, { EHueDir::East, EHueDir::South }, EHueColor::B),
			MakeReceiver(3, 2, { EHueDir::North, EHueDir::East, EHueDir::South }),
			// The key pair, shipped: R runs along row 1 under the receiver and off the east edge, G along row 0 off the
			// west edge. They meet only if R is brought down to row 0.
			MakeSource(0, 1, EHueDir::East, EHueColor::A),
			MakeSource(6, 0, EHueDir::West, EHueColor::G),
		};

		// The baseline needs 4 turns, 1 shift, 2 delays, 1 mixer; two spare turns for the player's own routes.
		Layout.Pickups = {
			MakePickup(EHueModuleType::Turn, 6, 100.f, 820.f),
			MakePickup(EHueModuleType::ColorShift, 1, 260.f, 820.f),
			MakePickup(EHueModuleType::Delay, 2, 420.f, 820.f),
			MakePickup(EHueModuleType::Mixer, 1, 580.f, 820.f),
		};

		FHueObjective Leave = MakeObjective(EHueObjectiveType::LeaveStart, TEXT("Leaves her partner"));
		Leave.TrackFraction = 0.12f;
		// The stage of the exhibition box (same glass, zone and far marker): what works here works there.
		FHueObjective YellowBoard = MakeObjective(EHueObjectiveType::BreakBoard, TEXT("Break the yellow glass"));
		YellowBoard.Color = EHueColor::Y;
		YellowBoard.ZoneMin = 0.6025f;
		YellowBoard.ZoneMax = 0.7625f;
		YellowBoard.TrackFraction = 0.80f;
		FHueObjective PastFar = MakeObjective(EHueObjectiveType::PassFarMarker, TEXT("Runs past the far marker"));
		PastFar.TrackFraction = 0.857f;
		// The centre: where the exhibition box's stop spotlight will be (0.42 - 0.57).
		FHueObjective PulledBack = MakeObjective(EHueObjectiveType::ReturnBelow, TEXT("Pulled back past the centre marker"));
		PulledBack.TrackFraction = 0.50f;
		Layout.Objectives = { Leave, YellowBoard, PastFar, PulledBack };

		// Baseline (8 modules), receiver deliveries A 0.75 s, Y 4.25 s, B 4.75 s - the box's first three:
		// Push: C(3,4) South turns the south C into R -> receiver north face at 0.75 s.
		// Yellow: T(1,1) W + T(1,0) E bring R down to row 0 and on to M(3,0) North (1.00 s); G from (6,0) is there at
		//   0.75 s (dt 0.25 s). Y leaves at 1.00 s, D(3,1) North (1.25 s) 2.75 s -> receiver south face at 4.25 s (move at
		//   ~0.68; 2.50 / 3.00 s also break the glass).
		// Pull back: T(5,5) W + T(5,2) N bring the east C round to D(4,2) West (1.50 s), 3.00 s -> receiver east face
		//   at 4.75 s (she turns at ~0.79, peaks at ~0.92: past the far marker), then she is pulled back to her partner.
		Layout.SolutionBlocks = {
			MakeBlock(EHueBlockKind::ColorShift, 3, 4, EHueDir::South, true),

			MakeBlock(EHueBlockKind::Turn, 1, 1, EHueDir::West, true),
			MakeBlock(EHueBlockKind::Turn, 1, 0, EHueDir::East, true),
			MakeBlock(EHueBlockKind::Mixer, 3, 0, EHueDir::North, true),
			MakeDelay(3, 1, EHueDir::North, 2.75f, true),

			MakeBlock(EHueBlockKind::Turn, 5, 5, EHueDir::West, true),
			MakeBlock(EHueBlockKind::Turn, 5, 2, EHueDir::North, true),
			MakeDelay(4, 2, EHueDir::West, 3.0f, true),
		};
	}

	// ---- Level 2b: exhibition box -----------------------------------------------------------------------------------
	// GDD 4: one activation, the whole performance. Four jobs reach one receiver through its four faces: the push (A),
	// the yellow move (A + G), the pull back (B) and the brake (A + B = N). The source base fires B through all four
	// faces at once; the yellow needs the separate A and G sources (four B pulses cannot make three A and two B).
	// No new rule: routing (ex 1), shift and delay (ex 2), mixing (ex 3) and the colour key (ex 4) together.
	{
		FHueBoardLayout& Layout = OutLayouts.Add_GetRef(MakeLayout(1,
			TEXT("Level 2b · Exhibition Box"),
			TEXT("The commission, from one activation: the dancer leaves her partner, breaks the yellow glass, runs past the ")
			TEXT("far marker, is pulled back and stops in the central spotlight. The base fires four C pulses (east, north, ")
			TEXT("west, south); the R and G sources are for the yellow. {Supply}. Each job needs its own way into the receiver: ")
			TEXT("push R, yellow R + G, pull back C, brake R + C = W.")));
		Layout.GridSize = FIntPoint(8, 8);
		// A longer stage than the exercises: the strike zone, the far marker and the stop spotlight do not overlap.
		Layout.TrackLength = 1400.f;
		// Two 14 m stages side by side need more room than the exercises' 18 m spacing gives (8 m between theatres).
		Layout.Origin = FVector(Level2BoardSpacing, 0.f, 0.f);

		Layout.Blocks = {
			MakeSourceBase(3, 5, { EHueDir::East, EHueDir::North, EHueDir::West, EHueDir::South }, EHueColor::B),
			MakeReceiver(3, 2, { EHueDir::West, EHueDir::North, EHueDir::East, EHueDir::South }),
			// The key pair on row 1: shipped, A and G cross under the receiver and stop at the opposite source.
			MakeSource(0, 1, EHueDir::East, EHueColor::A),
			MakeSource(7, 1, EHueDir::West, EHueColor::G),
			// The east output cannot drop straight down beside the receiver: its way round is column 6.
			MakeBlock(EHueBlockKind::Barrier, 4, 3),
			MakeBlock(EHueBlockKind::Barrier, 5, 3),
		};

		// GDD: up to 12 turns, 2 shifts, 3 delays; one mixer more than the GDD for the yellow.
		Layout.Pickups = {
			MakePickup(EHueModuleType::Turn, 12, 100.f, 920.f),
			MakePickup(EHueModuleType::ColorShift, 2, 260.f, 920.f),
			MakePickup(EHueModuleType::Delay, 3, 420.f, 920.f),
			MakePickup(EHueModuleType::Mixer, 2, 580.f, 920.f),
		};

		FHueObjective Leave = MakeObjective(EHueObjectiveType::LeaveStart, TEXT("Leaves her partner"));
		Leave.TrackFraction = 0.12f;
		FHueObjective YellowBoard = MakeObjective(EHueObjectiveType::BreakBoard, TEXT("Break the yellow glass"));
		YellowBoard.Color = EHueColor::Y;
		// Same margins as exercise 4 (in cm): the baseline move (delay 2.50 s) lands at ~954 cm, one delay step either
		// side at ~879 / ~1029 cm; the zone holds those three and keeps 2.00 s / 3.00 s outside.
		YellowBoard.ZoneMin = 0.6025f;
		YellowBoard.ZoneMax = 0.7625f;
		YellowBoard.TrackFraction = 0.80f;
		FHueObjective PastFar = MakeObjective(EHueObjectiveType::PassFarMarker, TEXT("Runs past the far marker"));
		PastFar.TrackFraction = 0.857f;
		FHueObjective Stop = MakeObjective(EHueObjectiveType::StopInZone, TEXT("Stops in the central spotlight for 1 s"));
		// GDD: target width 15% of the track, at most 2% of the track per second for 1 s. Placed so the brake works at
		// 5.50 s and one step either side, both in the prediction (rests 0.531 / 0.477 / 0.424) and in real physics
		// (~0.015 further on, -HueSelfTestSweep at 30 / 60 / 120 FPS); 5.00 s and 6.00 s stay outside.
		Stop.ZoneMin = 0.42f;
		Stop.ZoneMax = 0.57f;
		Stop.MaxSpeedFraction = 0.02f;
		Stop.HoldSeconds = 1.0f;
		Layout.Objectives = { Leave, YellowBoard, PastFar, Stop };

		// Baseline (17 modules), receiver deliveries A 0.75 s, Y 4.25 s, B 4.75 s, N 8.25 s:
		// Push: C(3,3) South turns the south B into A -> R north face at 0.75 s.
		// Yellow: T(1,1) W + T(1,0) E bring A along row 0 to M(3,0) North (1.00 s), T(4,1) S + T(4,0) N bring G (1.25 s);
		//   Y leaves at 1.25 s, D(3,1) North 2.50 s -> R south face at 4.25 s (move at ~0.68, glass at 0.80).
		// Pull back: T(6,5) W + T(6,2) N take the east B round the barriers, D(5,2) West 2.50 s -> R east face at 4.75 s
		//   (she turns at ~0.79 and peaks at ~0.92, past the far marker).
		// Brake: C(3,6) North makes the north pulse A, T(3,7) W -> M(2,7) South east input (0.75 s); the west B goes
		//   T(1,5) E + T(1,7) S -> west input (1.25 s, dt 0.50 s); N down column 2, D(2,4) South 5.50 s, T(2,2) E ->
		//   R west face at 8.25 s, on her way back at full speed -> rests at ~0.48.
		// Real-physics windows (-HueSelfTestSweep=3 at 30 / 60 / 120 FPS, others at baseline): yellow 2.25-2.75, brake
		// 5.25-5.75, pull back 2.50-3.25 (from 3.00 on she runs into the far end stop first and is pulled back from it).
		Layout.SolutionBlocks = {
			MakeBlock(EHueBlockKind::ColorShift, 3, 3, EHueDir::South, true),

			MakeBlock(EHueBlockKind::Turn, 1, 1, EHueDir::West, true),
			MakeBlock(EHueBlockKind::Turn, 1, 0, EHueDir::East, true),
			MakeBlock(EHueBlockKind::Turn, 4, 1, EHueDir::South, true),
			MakeBlock(EHueBlockKind::Turn, 4, 0, EHueDir::North, true),
			MakeBlock(EHueBlockKind::Mixer, 3, 0, EHueDir::North, true),
			MakeDelay(3, 1, EHueDir::North, 2.5f, true),

			MakeBlock(EHueBlockKind::Turn, 6, 5, EHueDir::West, true),
			MakeBlock(EHueBlockKind::Turn, 6, 2, EHueDir::North, true),
			MakeDelay(5, 2, EHueDir::West, 2.5f, true),

			MakeBlock(EHueBlockKind::ColorShift, 3, 6, EHueDir::North, true),
			MakeBlock(EHueBlockKind::Turn, 3, 7, EHueDir::West, true),
			MakeBlock(EHueBlockKind::Turn, 1, 5, EHueDir::East, true),
			MakeBlock(EHueBlockKind::Turn, 1, 7, EHueDir::South, true),
			MakeBlock(EHueBlockKind::Mixer, 2, 7, EHueDir::South, true),
			MakeDelay(2, 4, EHueDir::South, 5.5f, true),
			MakeBlock(EHueBlockKind::Turn, 2, 2, EHueDir::East, true),
		};
	}
}

void AHueTutorialBuilder::MakeSandboxLayouts(TArray<FHueBoardLayout>& OutLayouts)
{
	using namespace HueTutorialPrivate;

	OutLayouts.Reset();

	// ---- Sandbox: one large free board ------------------------------------------------------------------------------
	// No objectives, no tray: the first-person maker brings an unlimited supply of every block (sources, receivers,
	// bricks and barriers included). One source and one receiver stand ready - both removable - so the very first run
	// already does something.
	FHueBoardLayout& Layout = OutLayouts.Add_GetRef(MakeLayout(0,
		TEXT("Sandbox"),
		TEXT("Free building: every block is unlimited, sources and receivers too. LMB places / collects, Q/E rotates, ")
		TEXT("Z/X sets a delay or a source / brick colour, K changes the performer's skin. Space runs, R resets. ")
		TEXT("F flies, T looks down on the board, - = and [ ] resize it.")));
	Layout.GridSize = FIntPoint(10, 10);
	Layout.TrackLength = 1400.f;

	FHueBlockSpec Source = MakeSource(0, 5, EHueDir::East, EHueColor::B);
	Source.bRemovable = true;
	FHueBlockSpec Receiver = MakeReceiver(6, 5, { EHueDir::East, EHueDir::North, EHueDir::West, EHueDir::South });
	Receiver.bRemovable = true;
	Layout.Blocks = { Source, Receiver };
}

void AHueTutorialBuilder::MakeDefaultLayouts(TArray<FHueBoardLayout>& OutLayouts) const
{
	MakeDefaultTutorialLayouts(OutLayouts);
}

bool AHueTutorialBuilder::MakeCompletionCard(FHueCard& OutCard) const
{
	OutCard = FHueCard();
	OutCard.Title = TEXT("Level 1 complete");
	OutCard.Body =
		TEXT("The prototype table works: you routed a signal, pushed and pulled the dancer, stopped her in the light and ")
		TEXT("opened a colour lock with its key.\n\n")
		TEXT("The theatre has seen it - and has a commission for you.");
	OutCard.Items.Add({ TEXT("Continue to Level 2"), TEXT("The exhibition box: the whole performance from one activation."), EHueMenuAction::OpenExhibit });
	OutCard.Items.Add({ TEXT("Stay at the table"), TEXT("Back to the exercises."), EHueMenuAction::DismissCard });
	OutCard.Items.Add({ TEXT("Main menu"), TEXT("Go to the title screen."), EHueMenuAction::MainMenu });
	return true;
}

void AHueTutorialBuilder::ShowIntroCard()
{
	FHueCard Card;
	AHueboxPlayerController* PC = Cast<AHueboxPlayerController>(GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr);
	if (PC && !PC->IsMenuOpen() && MakeIntroCard(Card))
	{
		PC->ShowCard(Card);
	}
}

// ---- Level 2 / sandbox builders -------------------------------------------------------------------------------

AHueExhibitBuilder::AHueExhibitBuilder()
{
	MakeLevel2Layouts(Layouts);
}

void AHueExhibitBuilder::MakeDefaultLayouts(TArray<FHueBoardLayout>& OutLayouts) const
{
	MakeLevel2Layouts(OutLayouts);
}

bool AHueExhibitBuilder::MakeIntroCard(FHueCard& OutCard) const
{
	OutCard = FHueCard();
	OutCard.Title = TEXT("A commission");
	OutCard.Body =
		TEXT("The shadow theatre wants an exhibition box: one apparatus that performs a whole scene from a single ")
		TEXT("activation, with no hand on it once it runs.\n\n")
		TEXT("The scene: the dancer leaves her partner, breaks the yellow glass, runs past the far marker, is pulled back ")
		TEXT("and comes to rest in the central spotlight.\n\n")
		TEXT("First a rehearsal on a smaller box - the same stage and the same rhythm, without the brake. Then the ")
		TEXT("exhibition box itself (Tab).");
	OutCard.Items.Add({ TEXT("Begin the rehearsal"), TEXT("To the rehearsal box."), EHueMenuAction::DismissCard });
	return true;
}

bool AHueExhibitBuilder::MakeCompletionCard(FHueCard& OutCard) const
{
	OutCard = FHueCard();
	OutCard.Title = TEXT("The exhibition box performs");
	OutCard.Body =
		TEXT("From one activation the dancer leaves her partner, breaks the yellow glass, runs past the far marker, is ")
		TEXT("pulled back and stops in the spotlight. The commission is complete.\n\n")
		TEXT("Thank you for playing Huebox.");
	OutCard.Items.Add({ TEXT("Credits"), TEXT("Who made it, and how."), EHueMenuAction::ShowCredits });
	OutCard.Items.Add({ TEXT("Stay here"), TEXT("Back to the box - replay it, or try another route."), EHueMenuAction::DismissCard });
	OutCard.Items.Add({ TEXT("Main menu"), TEXT("Go to the title screen."), EHueMenuAction::MainMenu });
	return true;
}

AHueSandboxBuilder::AHueSandboxBuilder()
{
	MakeSandboxLayouts(Layouts);
}

void AHueSandboxBuilder::MakeDefaultLayouts(TArray<FHueBoardLayout>& OutLayouts) const
{
	MakeSandboxLayouts(OutLayouts);
}

// ---- Static helpers -------------------------------------------------------------------------------------------

APulseBlock* AHueTutorialBuilder::SpawnBlockFromSpec(AHueBoard* Board, const FHueBlockSpec& Spec, AReactiveRig* Rig)
{
	if (!IsValid(Board))
	{
		return nullptr;
	}

	TSubclassOf<APulseBlock> BlockClass;
	switch (Spec.Kind)
	{
	case EHueBlockKind::Source:
		BlockClass = AHueSourceBlock::StaticClass();
		break;
	case EHueBlockKind::Receiver:
		BlockClass = AHueReceiverBlock::StaticClass();
		break;
	case EHueBlockKind::Barrier:
		BlockClass = AHueBarrierBlock::StaticClass();
		break;
	case EHueBlockKind::Brick:
		BlockClass = AHueBrickBlock::StaticClass();
		break;
	case EHueBlockKind::Turn:
	case EHueBlockKind::ColorShift:
	case EHueBlockKind::Delay:
	case EHueBlockKind::Mixer:
		// Modules go through the game mode catalogue so Blueprint art classes replace the placeholders.
		BlockClass = AHueboxGameMode::ResolveModuleClass(Board, HueTutorialPrivate::ToModuleType(Spec.Kind));
		break;
	default:
		break;
	}

	if (!BlockClass)
	{
		UE_LOG(LogHuebox, Warning, TEXT("HueTutorialBuilder: no class for %s at (%d,%d) on %s"),
			HueTutorialPrivate::KindName(Spec.Kind), Spec.Cell.X, Spec.Cell.Y, *Board->GetBoardName());
		return nullptr;
	}

	// The spec decides for every kind: the exercises keep their sources, receivers, barriers and bricks fixed (the
	// default), the sandbox hands out removable ones.
	const bool bRemovable = Spec.bRemovable;
	APulseBlock* Block = Board->SpawnBlock(BlockClass, Spec.Cell, Spec.Facing, bRemovable);
	if (!Block)
	{
		UE_LOG(LogHuebox, Warning, TEXT("HueTutorialBuilder: cannot place %s at (%d,%d) on %s (%s)"),
			HueTutorialPrivate::KindName(Spec.Kind), Spec.Cell.X, Spec.Cell.Y, *Board->GetBoardName(),
			!Board->IsInside(Spec.Cell) ? TEXT("outside the grid") : TEXT("cell occupied"));
		return nullptr;
	}

	if (AHueSourceBlock* SourceBlock = Cast<AHueSourceBlock>(Block))
	{
		SourceBlock->SetEmitColor(Spec.SourceColor);
		if (Spec.SourceFaces.Num() > 0)
		{
			SourceBlock->SetEmitFaces(Spec.SourceFaces);
		}
	}
	else if (AHueDelayBlock* DelayBlock = Cast<AHueDelayBlock>(Block))
	{
		DelayBlock->SetDelaySeconds(Spec.DelaySeconds);
	}
	else if (AHueColorShiftBlock* ShiftBlock = Cast<AHueColorShiftBlock>(Block))
	{
		ShiftBlock->SetFlipMask(static_cast<uint8>(FMath::Clamp(Spec.ShiftMask, 0, 7)));
	}
	else if (AHueBrickBlock* Brick = Cast<AHueBrickBlock>(Block))
	{
		Brick->SetBrickColor(Spec.BrickColor);
	}
	else if (AHueReceiverBlock* ReceiverBlock = Cast<AHueReceiverBlock>(Block))
	{
		// An empty face list keeps the receiver's class defaults.
		if (Spec.ReceiverFaces.Num() > 0)
		{
			ReceiverBlock->SetAcceptFaces(Spec.ReceiverFaces);
		}
		AReactiveRig* LinkedRig = IsValid(Rig) ? Rig : Board->GetRig();
		ReceiverBlock->SetRig(LinkedRig);
		if (!IsValid(LinkedRig))
		{
			UE_LOG(LogHuebox, Warning, TEXT("HueTutorialBuilder: receiver at (%d,%d) on %s has no rig to drive"),
				Spec.Cell.X, Spec.Cell.Y, *Board->GetBoardName());
		}
	}

	return Block;
}

void AHueTutorialBuilder::InstallSolution(AHueBoard* Board, const FHueBoardLayout& Layout)
{
	if (!IsValid(Board))
	{
		return;
	}

	AReactiveRig* Rig = Board->GetRig();
	int32 Installed = 0;
	for (const FHueBlockSpec& Spec : Layout.SolutionBlocks)
	{
		if (APulseBlock* Existing = Board->GetBlockAt(Spec.Cell))
		{
			if (!Existing->IsRemovable())
			{
				UE_LOG(LogHuebox, Warning, TEXT("HueTutorialBuilder: solution %s at (%d,%d) on %s skipped - a fixed %s is there"),
					HueTutorialPrivate::KindName(Spec.Kind), Spec.Cell.X, Spec.Cell.Y, *Board->GetBoardName(),
					*Existing->GetDisplayName());
				continue;
			}
			// A removable block (pre-placed or player-placed) is replaced by the solution block.
			Board->RemoveBlock(Existing);
		}

		if (SpawnBlockFromSpec(Board, Spec, Rig))
		{
			++Installed;
		}
	}

	UE_LOG(LogHuebox, Log, TEXT("HueTutorialBuilder: installed %d/%d solution block(s) on %s"),
		Installed, Layout.SolutionBlocks.Num(), *Board->GetBoardName());
}

const FHueBoardLayout* AHueTutorialBuilder::FindLayoutForBoard(const AHueBoard* Board) const
{
	if (!Board)
	{
		return nullptr;
	}

	if (const int32* Index = BoardToLayout.Find(TWeakObjectPtr<const AHueBoard>(Board)))
	{
		if (Layouts.IsValidIndex(*Index))
		{
			return &Layouts[*Index];
		}
	}

	// Boards this builder did not spawn (hand-placed copies): match by name.
	for (const FHueBoardLayout& Layout : Layouts)
	{
		if (Layout.Name == Board->GetBoardName())
		{
			return &Layout;
		}
	}
	return nullptr;
}

AHueTutorialBuilder* AHueTutorialBuilder::FindInWorld(const UObject* WorldContext)
{
	UWorld* World = (WorldContext && GEngine)
		? GEngine->GetWorldFromContextObject(WorldContext, EGetWorldErrorMode::ReturnNull)
		: nullptr;
	if (!World)
	{
		return nullptr;
	}

	for (TActorIterator<AHueTutorialBuilder> It(World); It; ++It)
	{
		if (IsValid(*It))
		{
			return *It;
		}
	}
	return nullptr;
}

// ---- Lifetime -------------------------------------------------------------------------------------------------

void AHueTutorialBuilder::BeginPlay()
{
	Super::BeginPlay();

	if (Layouts.Num() == 0)
	{
		UE_LOG(LogHuebox, Log, TEXT("%s: no layouts set - using its default layouts"), *GetClass()->GetName());
		MakeDefaultLayouts(Layouts);
	}

	// Environment first: the floor probe must not see our own boards.
	SpawnEnvironmentIfMissing();
	BuildAll();

	UHuePlaytestLog::Note(this, EHuePlaytestEvent::LevelStarted, nullptr, FString::Printf(TEXT("%d board(s)"), Layouts.Num()));

	// The level's opening card, a moment after the build view has framed the first board (never in automated runs).
	if (AHueboxGameMode::GetPlayMode(this) == EHuePlayMode::Instruction && !AExhibitManager::IsAutomatedRun())
	{
		GetWorldTimerManager().SetTimer(IntroCardTimer, this, &AHueTutorialBuilder::ShowIntroCard, 0.75f, false);
	}
}

void AHueTutorialBuilder::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	// Level teardown destroys everything anyway; only an explicit removal of the builder takes its exhibit along.
	if (EndPlayReason == EEndPlayReason::Destroyed)
	{
		for (const TObjectPtr<AActor>& Spawned : SpawnedActors)
		{
			AHueBoard* Board = Cast<AHueBoard>(Spawned.Get());
			if (!IsValid(Board))
			{
				continue;
			}
			// Also catches blocks the player placed. Scratch raw-pointer list: it never outlives this scope, so no
			// garbage collection can run while it is held.
			TArray<APulseBlock*, TInlineAllocator<32>> BoardBlocks;
			Board->ForEachBlock([&BoardBlocks](APulseBlock& Block) { BoardBlocks.Add(&Block); });
			for (APulseBlock* Block : BoardBlocks)
			{
				Board->RemoveBlock(Block);
			}
		}

		for (const TObjectPtr<AActor>& Spawned : SpawnedActors)
		{
			if (IsValid(Spawned))
			{
				Spawned->Destroy();
			}
		}
	}

	GetWorldTimerManager().ClearAllTimersForObject(this);
	SpawnedActors.Empty();
	BoardToLayout.Empty();

	Super::EndPlay(EndPlayReason);
}

// ---- Building -------------------------------------------------------------------------------------------------

void AHueTutorialBuilder::BuildAll()
{
	int32 Built = 0;
	for (int32 Index = 0; Index < Layouts.Num(); ++Index)
	{
		if (BuildBoard(Layouts[Index], Index))
		{
			++Built;
		}
	}

	SpawnedActors.RemoveAll([](const TObjectPtr<AActor>& Actor) { return !IsValid(Actor); });
	UE_LOG(LogHuebox, Log, TEXT("HueTutorialBuilder: built %d/%d exercise board(s)"), Built, Layouts.Num());
}

AHueBoard* AHueTutorialBuilder::BuildBoard(const FHueBoardLayout& Layout, int32 Index)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return nullptr;
	}

	// Boards and rigs are spawned unrotated (track direction and DOF locks are world-axis aligned).
	const FVector BoardOrigin = GetActorLocation() + Layout.Origin;

	FActorSpawnParameters Params;
	Params.Owner = this;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

	// ---- Board (begins play inside SpawnActor; RebuildGridVisuals copes with the size set right after) -------------
	AHueBoard* Board = World->SpawnActor<AHueBoard>(AHueBoard::StaticClass(), FTransform(BoardOrigin), Params);
	if (!Board)
	{
		UE_LOG(LogHuebox, Error, TEXT("HueTutorialBuilder: failed to spawn board '%s'"), *Layout.Name);
		return nullptr;
	}
	SpawnedActors.Add(Board);
	BoardToLayout.Add(TWeakObjectPtr<const AHueBoard>(Board), Index);
	Board->SetGridSize(Layout.GridSize);
	const EHuePlayMode PlayMode = AHueboxGameMode::GetPlayMode(this);
	Board->SetTexts(Layout.Name, HueTutorialPrivate::ResolveBrief(Layout.Brief, PlayMode));

	// ---- Rig (deferred: TrackLength must be known before its construction lays out the track) ------------------
	const FTransform RigTransform(BoardOrigin + Layout.RigOffset);
	AReactiveRig* Rig = World->SpawnActorDeferred<AReactiveRig>(AReactiveRig::StaticClass(), RigTransform, this, nullptr,
		ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
	if (Rig)
	{
		Rig->TrackLength = FMath::Max(200.f, Layout.TrackLength);
		Rig->FinishSpawning(RigTransform);
		SpawnedActors.Add(Rig);
		Board->SetRig(Rig);
	}
	else
	{
		UE_LOG(LogHuebox, Error, TEXT("HueTutorialBuilder: failed to spawn the rig of '%s'"), *Layout.Name);
	}

	// ---- Blocks -------------------------------------------------------------------------------------------------
	bool bHasSource = false;
	bool bHasReceiver = false;
	for (const FHueBlockSpec& Spec : Layout.Blocks)
	{
		if (APulseBlock* Block = SpawnBlockFromSpec(Board, Spec, Rig))
		{
			SpawnedActors.Add(Block);
			bHasSource |= Spec.Kind == EHueBlockKind::Source;
			bHasReceiver |= Spec.Kind == EHueBlockKind::Receiver;
		}
	}
	if (!bHasSource || !bHasReceiver)
	{
		UE_LOG(LogHuebox, Warning, TEXT("HueTutorialBuilder: '%s' has %s - it cannot be completed"),
			*Layout.Name, !bHasSource ? TEXT("no source") : TEXT("no receiver"));
	}

	// ---- Supply tray ----------------------------------------------------------------------------------------------
	// Instruction: the modules go straight into the board's own tray (no floor pickups; collected blocks come back
	// to it). Sandbox: they lie next to the board as pickups for the first-person maker, as before.
	if (PlayMode == EHuePlayMode::Instruction)
	{
		HueTutorialPrivate::FillTray(Board, Layout);
	}
	else
	{
		for (const FHuePickupSpec& PickupSpec : Layout.Pickups)
		{
			if (PickupSpec.Type == EHueModuleType::None || PickupSpec.Count <= 0)
			{
				continue;
			}
			const FVector PickupLocation = BoardOrigin
				+ FVector(PickupSpec.LocalPosition.X, PickupSpec.LocalPosition.Y, HueTutorialPrivate::PickupHeight);
			AHueModulePickup* Pickup = World->SpawnActor<AHueModulePickup>(AHueModulePickup::StaticClass(), FTransform(PickupLocation), Params);
			if (Pickup)
			{
				Pickup->SetContents(PickupSpec.Type, PickupSpec.Count);
				SpawnedActors.Add(Pickup);
			}
		}
	}

	// ---- Objectives (after SetRig, so the rig shows the markers once) + progression -------------------------------
	Board->SetObjectives(Layout.Objectives);

	// The board registered itself in BeginPlay already; RegisterBoard dedupes and re-sorts.
	if (AExhibitManager* Manager = AExhibitManager::Get(this))
	{
		Manager->RegisterBoard(Board);
	}

	return Board;
}

void AHueTutorialBuilder::SpawnEnvironmentIfMissing()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	const FVector Base = GetActorLocation();

	// ---- Ground slab: 90 m x 50 m, top at the builder's height --------------------------------------------------
	if (bSpawnGround)
	{
		// Probe the play area (board centres + default player spawn) for an existing level floor.
		TArray<FVector, TInlineAllocator<8>> Probes;
		for (const FHueBoardLayout& Layout : Layouts)
		{
			const float HalfCell = 0.5f * HueTutorialPrivate::ProbeCellSize;
			Probes.Add(Base + Layout.Origin + FVector(Layout.GridSize.X * HalfCell, Layout.GridSize.Y * HalfCell, 0.f));
		}
		Probes.Add(Base + FVector(300.f, 1200.f, 0.f));

		int32 Covered = 0;
		for (const FVector& Probe : Probes)
		{
			Covered += HueTutorialPrivate::HasFloorAt(World, Probe) ? 1 : 0;
		}

		if (Covered == Probes.Num())
		{
			UE_LOG(LogHuebox, Log, TEXT("HueTutorialBuilder: the level already has a floor under the exercises - no ground slab"));
		}
		else
		{
			// Partially covered: sink the slab 2 cm so it never z-fights with the level's own floor.
			const float TopZ = Covered > 0 ? -2.f : 0.f;
			const HueTutorialPrivate::FGroundSpan Span = HueTutorialPrivate::ComputeGroundSpan(Layouts);
			const FTransform GroundTransform(FRotator::ZeroRotator,
				Base + FVector(Span.CenterX, HueTutorialPrivate::GroundCenterY, TopZ - 10.f),
				FVector(2.f * Span.HalfX / 100.f, 2.f * HueTutorialPrivate::GroundHalfY / 100.f, 0.2f));

			AStaticMeshActor* Ground = World->SpawnActorDeferred<AStaticMeshActor>(AStaticMeshActor::StaticClass(), GroundTransform,
				this, nullptr, ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
			if (Ground)
			{
				// Components are already registered by SpawnActorDeferred: Movable first, so the mesh / material can
				// be changed at runtime.
				Ground->SetMobility(EComponentMobility::Movable);
				if (UStaticMeshComponent* GroundMesh = Ground->GetStaticMeshComponent())
				{
					GroundMesh->SetStaticMesh(APulseBlock::GetCubeMesh());
					GroundMesh->SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
					if (UMaterialInterface* BaseMaterial = APulseBlock::GetBasicMaterial())
					{
						// Outer = component; the component's material slot (a UPROPERTY) keeps the MID alive.
						UMaterialInstanceDynamic* GroundMID = UMaterialInstanceDynamic::Create(BaseMaterial, GroundMesh);
						GroundMID->SetVectorParameterValue(TEXT("Color"), FLinearColor(0.32f, 0.32f, 0.32f));
						GroundMesh->SetMaterial(0, GroundMID);
					}
				}
				Ground->Tags.Add(TEXT("HueGround"));
				Ground->FinishSpawning(GroundTransform);
				SpawnedActors.Add(Ground);
			}

			// The slab is the only floor: frame it with invisible walls 1 m inside its edges so the maker cannot walk
			// off (GDD: no falling death), and make a fall that still happens end within seconds instead of minutes
			// (AHueboxCharacter::FellOutOfWorld puts the pawn back at the player start instead of destroying it).
			if (Covered == 0)
			{
				HueTutorialPrivate::SpawnBoundaryWalls(World, this,
					Base + FVector(Span.CenterX, HueTutorialPrivate::GroundCenterY, TopZ), Span.HalfX, SpawnedActors);
				if (AWorldSettings* WorldSettings = World->GetWorldSettings())
				{
					WorldSettings->KillZ = FMath::Max(WorldSettings->KillZ, static_cast<float>(Base.Z + TopZ) - HueTutorialPrivate::KillDepth);
				}
			}
		}
	}

	// ---- Lights: only when the level has no sun at all -------------------------------------------------------------
	if (bSpawnLightsIfMissing && !HueTutorialPrivate::WorldHasActor<ADirectionalLight>(World))
	{
		const FTransform SunTransform(FRotator(-50.f, 40.f, 0.f), Base + FVector(1900.f, 600.f, 800.f));
		ADirectionalLight* Sun = World->SpawnActorDeferred<ADirectionalLight>(ADirectionalLight::StaticClass(), SunTransform,
			this, nullptr, ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
		if (Sun)
		{
			if (ULightComponent* SunLight = Sun->GetLightComponent())
			{
				SunLight->SetMobility(EComponentMobility::Movable);
			}
			Sun->FinishSpawning(SunTransform);
			SpawnedActors.Add(Sun);
		}

		if (!HueTutorialPrivate::WorldHasActor<ASkyLight>(World))
		{
			const FTransform SkyTransform(Base + FVector(1900.f, 600.f, 400.f));
			ASkyLight* Sky = World->SpawnActorDeferred<ASkyLight>(ASkyLight::StaticClass(), SkyTransform,
				this, nullptr, ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
			if (Sky)
			{
				if (USkyLightComponent* SkyComponent = Sky->GetLightComponent())
				{
					// SpawnActorDeferred already registered the native components, so the flag must go through the
					// setter: it re-creates the render state (the proxy is only created when real-time capture is on)
					// and queues a capture. A direct write after SetMobility's re-register would never take effect.
					SkyComponent->SetMobility(EComponentMobility::Movable);
					SkyComponent->SetRealTimeCaptureEnabled(true);
				}
				Sky->FinishSpawning(SkyTransform);
				SpawnedActors.Add(Sky);
			}
		}

		if (!HueTutorialPrivate::WorldHasActor<ASkyAtmosphere>(World))
		{
			FActorSpawnParameters Params;
			Params.Owner = this;
			Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
			if (ASkyAtmosphere* Atmosphere = World->SpawnActor<ASkyAtmosphere>(ASkyAtmosphere::StaticClass(), FTransform(Base), Params))
			{
				SpawnedActors.Add(Atmosphere);
			}
		}

		UE_LOG(LogHuebox, Log, TEXT("HueTutorialBuilder: the level had no directional light - spawned placeholder lighting"));
	}
}
