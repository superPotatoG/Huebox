#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "Core/HueTypes.h"
#include "HueAudio.generated.h"

class USoundBase;

/**
 * Every sound cue of the game. The assets are /Game/Huebox/Audio/SFX_<Name> - synthesised by Scripts/audio/gen_sfx.py
 * (own work, no samples) and imported by Scripts/import_audio.py. Colours are not cues: UHueAudioSubsystem::PlayColor
 * plays a colour's chord. The names are asset names: rename both together.
 */
UENUM()
enum class EHueCue : uint8
{
	// Menus
	UiMove,
	UiConfirm,
	UiBack,
	// Building
	Place,
	Collect,
	Rotate,
	DelayTick,
	Denied,
	// Runs
	RunStart,
	RunReset,
	Blocked,
	// Stage
	KeyMove,
	GlassBreak,
	Crash,
	BrickBreak,
	// Results
	Objective,
	BoardComplete,
	RunFailed,
	LevelComplete,

	Count UMETA(Hidden)
};

/**
 * Plays the game's sounds: 2D one-shots of a shadow-puppet theatre band (woodblock and clapper for the workbench,
 * plucked strings for the colours, gongs and cymbal for the stage). Purely presentation - nothing in the rules waits
 * for a sound - and silent wherever there is no audio or nobody listens (no audio device, -nosound, automation tests,
 * -HueSelfTest / -HueShot runs), so callers never check. Sounds load once per world (preloaded at begin play) and stay
 * referenced while the world lives.
 * Volume: console variable hue.SfxVolume (0..1).
 */
UCLASS()
class HUEBOX_API UHueAudioSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()

public:
	/** Plays Cue in WorldContext's world. Volume and Pitch multiply the asset's own level and pitch. */
	static void Play(const UObject* WorldContext, EHueCue Cue, float Volume = 1.f, float Pitch = 1.f);

	/**
	 * A colour's chord, one plucked note per primary slot: R = A4, G = C#5, B = E5. So R[R--] is one note, C[-GB] two,
	 * W[RGB] the whole chord - mixing light is adding notes, and a shift swaps the notes for the missing ones.
	 */
	static void PlayColor(const UObject* WorldContext, EHueColor Color, float Volume = 1.f);

	/** "SFX_Place", "SFX_Color_W" (the colour's player-facing letter). */
	static FString GetCueAssetName(EHueCue Cue);
	static FString GetColorAssetName(EHueColor Color);
	/** Object path of an asset name: /Game/Huebox/Audio/<Name>.<Name>. */
	static FString GetAssetPath(const FString& AssetName);

	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;
	virtual void OnWorldBeginPlay(UWorld& InWorld) override;
	virtual void Deinitialize() override;

protected:
	/** Plays an asset unless the same one started less than MinIntervalSeconds ago (a burst of identical events in one
	 *  frame - four pulses blocked at once - is one sound, not four stacked ones). */
	void PlayAsset(const FString& AssetName, float Volume, float Pitch, double MinIntervalSeconds, bool bPersistAcrossLevels = false);
	USoundBase* FindOrLoad(const FString& AssetName);
	/** False without a game world or an audio device, and in automated runs (AExhibitManager::IsAutomatedRun). */
	bool CanPlay() const;

	/** Loaded sounds by asset name; the UPROPERTY keeps them from being collected while the world lives. */
	UPROPERTY(Transient)
	TMap<FName, TObjectPtr<USoundBase>> Sounds;

	/** Names that did not load (warned once, never retried). */
	TSet<FName> Missing;
	/** Real time and volume each asset last started with. */
	struct FLastStart
	{
		double Seconds = 0.0;
		float Volume = 0.f;
	};
	TMap<FName, FLastStart> LastStart;
};
