#include "Audio/HueAudio.h"

#include "Engine/Engine.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/App.h"
#include "Sound/SoundBase.h"

#include "Game/ExhibitManager.h"

namespace HueAudioPrivate
{
	const TCHAR* const Folder = TEXT("/Game/Huebox/Audio");

	TAutoConsoleVariable<float> CVarSfxVolume(
		TEXT("hue.SfxVolume"), 1.f,
		TEXT("Huebox sound effects volume, 0 (silent) .. 1 (full)."),
		ECVF_Default);

	/** The same sound restarting within this window plays once (simultaneous events in one frame), unless the newcomer
	 *  is louder: then it plays too (see PlayAsset). */
	constexpr double DefaultMinInterval = 0.03;
	/** Blocked pulses come in bursts (a whole wave hitting a wall): thin them out more. */
	constexpr double BlockedMinInterval = 0.09;
	/** A colour chord: two receivers / mixers of one board can sound the same colour in one logical instant (a mixer
	 *  emits during the arrivals, the receiver resolves at the end of the instant - the louder receiver chord still plays). */
	constexpr double ColorMinInterval = 0.05;

	UHueAudioSubsystem* Find(const UObject* WorldContext)
	{
		UWorld* World = (WorldContext && GEngine)
			? GEngine->GetWorldFromContextObject(WorldContext, EGetWorldErrorMode::ReturnNull)
			: nullptr;
		return World ? World->GetSubsystem<UHueAudioSubsystem>() : nullptr;
	}
}

void UHueAudioSubsystem::Play(const UObject* WorldContext, EHueCue Cue, float Volume, float Pitch)
{
	if (Cue >= EHueCue::Count)
	{
		return;
	}
	if (UHueAudioSubsystem* Audio = HueAudioPrivate::Find(WorldContext))
	{
		// Menu sounds play on across a level change: confirming "Level 2" opens the next map at once.
		const bool bMenu = Cue == EHueCue::UiMove || Cue == EHueCue::UiConfirm || Cue == EHueCue::UiBack;
		Audio->PlayAsset(GetCueAssetName(Cue), Volume, Pitch,
			Cue == EHueCue::Blocked ? HueAudioPrivate::BlockedMinInterval : HueAudioPrivate::DefaultMinInterval, bMenu);
	}
}

void UHueAudioSubsystem::PlayColor(const UObject* WorldContext, EHueColor Color, float Volume)
{
	if (UHueAudioSubsystem* Audio = HueAudioPrivate::Find(WorldContext))
	{
		Audio->PlayAsset(GetColorAssetName(Color), Volume, 1.f, HueAudioPrivate::ColorMinInterval);
	}
}

FString UHueAudioSubsystem::GetCueAssetName(EHueCue Cue)
{
	// The enumerator name is the asset name: EHueCue::Place -> SFX_Place.
	const UEnum* Enum = StaticEnum<EHueCue>();
	return FString::Printf(TEXT("SFX_%s"), *Enum->GetNameStringByValue(static_cast<int64>(Cue)));
}

FString UHueAudioSubsystem::GetColorAssetName(EHueColor Color)
{
	// The player-facing letter (A -> R, B -> C, N -> W, V -> B), like the files gen_sfx.py writes.
	return FString::Printf(TEXT("SFX_Color_%s"), HueColor::Label(Color));
}

FString UHueAudioSubsystem::GetAssetPath(const FString& AssetName)
{
	return FString::Printf(TEXT("%s/%s.%s"), HueAudioPrivate::Folder, *AssetName, *AssetName);
}

bool UHueAudioSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

void UHueAudioSubsystem::OnWorldBeginPlay(UWorld& InWorld)
{
	Super::OnWorldBeginPlay(InWorld);

	// Preload every sound now (a few hundred kB): the first block placed or colour delivered must not hitch on a load.
	if (!CanPlay())
	{
		return;
	}
	for (int32 Index = 0; Index < static_cast<int32>(EHueCue::Count); ++Index)
	{
		FindOrLoad(GetCueAssetName(static_cast<EHueCue>(Index)));
	}
	for (const EHueColor Color : { EHueColor::A, EHueColor::B, EHueColor::N, EHueColor::G, EHueColor::Y, EHueColor::M, EHueColor::V })
	{
		FindOrLoad(GetColorAssetName(Color));
	}
	// One line per level: a packaged build that misses the audio folder says so here.
	UE_LOG(LogHuebox, Log, TEXT("HueAudio: %d / %d sounds ready"), Sounds.Num(), Sounds.Num() + Missing.Num());
}

void UHueAudioSubsystem::Deinitialize()
{
	Sounds.Empty();
	Missing.Empty();
	LastStart.Empty();
	Super::Deinitialize();
}

bool UHueAudioSubsystem::CanPlay() const
{
	const UWorld* World = GetWorld();
	// Automated runs (tests, -HueSelfTest validation, -HueShot captures) stay silent: nobody listens, and a background
	// validation run must not play gongs through the speakers.
	if (!World || !World->IsGameWorld() || AExhibitManager::IsAutomatedRun() || !FApp::CanEverRenderAudio())
	{
		return false;
	}
	return World->GetAudioDeviceRaw() != nullptr;
}

USoundBase* UHueAudioSubsystem::FindOrLoad(const FString& AssetName)
{
	const FName Key(*AssetName);
	if (const TObjectPtr<USoundBase>* Found = Sounds.Find(Key))
	{
		return *Found;
	}
	if (Missing.Contains(Key))
	{
		return nullptr;
	}

	USoundBase* Sound = LoadObject<USoundBase>(nullptr, *GetAssetPath(AssetName), nullptr, LOAD_NoWarn | LOAD_Quiet);
	if (!Sound)
	{
		Missing.Add(Key);
		UE_LOG(LogHuebox, Warning, TEXT("HueAudio: %s is missing - run Scripts/audio/gen_sfx.py and Scripts/import_audio.py"),
			*GetAssetPath(AssetName));
		return nullptr;
	}
	Sounds.Add(Key, Sound);
	return Sound;
}

void UHueAudioSubsystem::PlayAsset(const FString& AssetName, float Volume, float Pitch, double MinIntervalSeconds, bool bPersistAcrossLevels)
{
	const float Master = FMath::Clamp(HueAudioPrivate::CVarSfxVolume.GetValueOnGameThread(), 0.f, 1.f);
	if (Volume * Master <= KINDA_SMALL_NUMBER || !CanPlay())
	{
		return;
	}

	const FName Key(*AssetName);
	const double Now = FPlatformTime::Seconds();
	// Within the window only a louder request gets through (a soft mixer chord must not swallow the receiver's full one).
	if (const FLastStart* Last = LastStart.Find(Key); Last && Now - Last->Seconds < MinIntervalSeconds && Volume <= Last->Volume + KINDA_SMALL_NUMBER)
	{
		return;
	}

	USoundBase* Sound = FindOrLoad(AssetName);
	if (!Sound)
	{
		return;
	}
	LastStart.Add(Key, FLastStart{ Now, Volume });
	const float FinalPitch = FMath::Clamp(Pitch, 0.25f, 4.f);
	if (bPersistAcrossLevels)
	{
		// An audio component that survives the world it was started in (auto-destroyed when the sound ends).
		UGameplayStatics::SpawnSound2D(GetWorld(), Sound, Volume * Master, FinalPitch, 0.f, nullptr,
			/*bPersistAcrossLevelTransition*/ true, /*bAutoDestroy*/ true);
	}
	else
	{
		// UI sound (the default): also plays while the world is paused, e.g. in the pause menu.
		UGameplayStatics::PlaySound2D(GetWorld(), Sound, Volume * Master, FinalPitch);
	}
}
