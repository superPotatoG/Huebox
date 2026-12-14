#include "Player/HueboxPlayerController.h"

#include "Audio/HueAudio.h"
#include "Core/HueTypes.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "GameFramework/GameUserSettings.h"
#include "Widgets/SWindow.h"
#include "Engine/LocalPlayer.h"
#include "TimerManager.h"
#include "Widgets/SViewport.h"
#include "Engine/World.h"
#include "GameFramework/GameModeBase.h"
#include "EnhancedInputComponent.h"
#include "EnhancedInputSubsystems.h"
#include "Game/HueLevels.h"
#include "GameFramework/Pawn.h"
#include "Kismet/GameplayStatics.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Player/HueBuilderPawn.h"
#include "Player/HueInputConfig.h"
#include "UI/HueboxHUD.h"

namespace HueControllerPrivate
{
	/** Above every pawn context (they use 0), so the menu keys consume the pawn's while a menu is open. */
	constexpr int32 MenuContextPriority = 100;
}

AHueboxPlayerController::AHueboxPlayerController()
{
	// The cursor follows the possessed pawn (ApplyInputModeForPawn). Cells are picked by our own deprojection, not
	// by engine click / hover events.
	bShowMouseCursor = false;
	bEnableClickEvents = false;
	bEnableMouseOverEvents = false;
}

void AHueboxPlayerController::BeginPlay()
{
	Super::BeginPlay();

	// HandleStartingNewPlayer (the title screen opens its menu there) runs before BeginPlay, so this must respect an
	// open menu: applying the pawn mode here hid the title screen's cursor (no pawn = first-person mode).
	ApplyCurrentInputMode();
	// Again next frame: Play-In-Editor sets focus / mouse capture itself once the world has started.
	GetWorldTimerManager().SetTimerForNextTick(this, &AHueboxPlayerController::ApplyCurrentInputMode);
}

void AHueboxPlayerController::ApplyCurrentInputMode()
{
	if (IsMenuOpen())
	{
		ApplyCursorInputMode();
	}
	else
	{
		ApplyInputModeForPawn(GetPawn());
	}
}

void AHueboxPlayerController::ApplyCursorInputMode()
{
	if (!IsLocalController())
	{
		return;
	}
	// Clicks are captured only while held, so LMB / RMB still reach the input actions and the cursor never vanishes
	// or gets trapped in the window.
	FInputModeGameAndUI InputMode;
	InputMode.SetHideCursorDuringCapture(false);
	InputMode.SetLockMouseToViewportBehavior(EMouseLockMode::DoNotLock);
	// Game-and-UI only moves keyboard focus when given a widget. Without one the keys kept going wherever focus was
	// (the editor, or the previous level's menu) until the player clicked into the game.
	const ULocalPlayer* LocalPlayer = GetLocalPlayer();
	if (LocalPlayer && LocalPlayer->ViewportClient)
	{
		InputMode.SetWidgetToFocus(LocalPlayer->ViewportClient->GetGameViewportWidget());
	}
	SetInputMode(InputMode);
	bShowMouseCursor = true;
	UE_LOG(LogHuebox, Verbose, TEXT("%s: cursor input mode (menu %d, viewport focus %d)"), *GetName(),
		static_cast<int32>(Menu), LocalPlayer && LocalPlayer->ViewportClient && LocalPlayer->ViewportClient->GetGameViewportWidget().IsValid() ? 1 : 0);
}

void AHueboxPlayerController::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	// The local player outlives this controller across a level change: take our context off its input stack.
	SetMenuContextActive(false);
	Super::EndPlay(EndPlayReason);
}

void AHueboxPlayerController::OnPossess(APawn* InPawn)
{
	Super::OnPossess(InPawn);

	if (!IsMenuOpen())
	{
		ApplyInputModeForPawn(InPawn);
	}
	else
	{
		// Possessed while a menu or card is open (e.g. a card shown during the level's start): no input until it closes.
		SetPawnInputBlocked(true);
	}
}

void AHueboxPlayerController::ApplyInputModeForPawn(const APawn* InPawn)
{
	if (!IsLocalController())
	{
		return;
	}

	if (InPawn && InPawn->IsA<AHueBuilderPawn>())
	{
		// Instruction / top-down: the OS cursor hovers cells.
		ApplyCursorInputMode();
	}
	else
	{
		// Sandbox / first person: the mouse looks around, aiming uses the screen-centre crosshair.
		FInputModeGameOnly InputMode;
		InputMode.SetConsumeCaptureMouseDown(true);
		SetInputMode(InputMode);
		bShowMouseCursor = false;
	}
}

// ---- Input --------------------------------------------------------------------------------------------------

void AHueboxPlayerController::EnsureInputConfig()
{
	if (!InputConfig)
	{
		// Outer = this controller; the UPROPERTY is the GC reference that keeps actions and context alive.
		InputConfig = NewObject<UHueInputConfig>(this);
	}
	InputConfig->BuildDefaults();
}

void AHueboxPlayerController::SetupInputComponent()
{
	Super::SetupInputComponent();

	EnsureInputConfig();
	UEnhancedInputComponent* Input = Cast<UEnhancedInputComponent>(InputComponent);
	if (!Input)
	{
		UE_LOG(LogHuebox, Error, TEXT("%s: expected an UEnhancedInputComponent (check DefaultInputComponentClass in DefaultInput.ini)"), *GetNameSafe(this));
		return;
	}

	// The actions only fire while the menu context is on the stack (a menu is open).
	Input->BindAction(InputConfig->MenuUp, ETriggerEvent::Started, this, &AHueboxPlayerController::HandleMenuUp);
	Input->BindAction(InputConfig->MenuDown, ETriggerEvent::Started, this, &AHueboxPlayerController::HandleMenuDown);
	Input->BindAction(InputConfig->MenuConfirm, ETriggerEvent::Started, this, &AHueboxPlayerController::HandleMenuConfirm);
	Input->BindAction(InputConfig->MenuClick, ETriggerEvent::Started, this, &AHueboxPlayerController::HandleMenuClick);
	Input->BindAction(InputConfig->MenuBack, ETriggerEvent::Started, this, &AHueboxPlayerController::HandleMenuBack);
}

void AHueboxPlayerController::SetMenuContextActive(bool bActive)
{
	if (bActive == bMenuContextActive || !InputConfig || !InputConfig->MenuContext)
	{
		return;
	}
	UEnhancedInputLocalPlayerSubsystem* Subsystem = GetLocalPlayer()
		? ULocalPlayer::GetSubsystem<UEnhancedInputLocalPlayerSubsystem>(GetLocalPlayer())
		: nullptr;
	if (!Subsystem)
	{
		return;
	}
	if (bActive)
	{
		Subsystem->AddMappingContext(InputConfig->MenuContext, HueControllerPrivate::MenuContextPriority);
	}
	else
	{
		Subsystem->RemoveMappingContext(InputConfig->MenuContext);
	}
	bMenuContextActive = bActive;
}

void AHueboxPlayerController::HandleMenuUp()
{
	MoveMenuSelection(-1);
}

void AHueboxPlayerController::HandleMenuDown()
{
	MoveMenuSelection(+1);
}

void AHueboxPlayerController::HandleMenuConfirm()
{
	if (IsMenuInputSettled())
	{
		ActivateMenuItem(MenuSelection);
	}
}

void AHueboxPlayerController::HandleMenuClick()
{
	if (!IsMenuInputSettled())
	{
		return;
	}
	// Only a click on an entry counts (the HUD knows where it drew them).
	float MouseX = 0.f;
	float MouseY = 0.f;
	const AHueboxHUD* HUD = GetHUD<AHueboxHUD>();
	if (HUD && GetMousePosition(MouseX, MouseY))
	{
		const int32 Index = HUD->GetMenuItemAt(FVector2D(MouseX, MouseY));
		if (Index != INDEX_NONE)
		{
			ActivateMenuItem(Index);
		}
	}
}

void AHueboxPlayerController::HandleMenuBack()
{
	// Esc / P closes the pause menu and dismisses a card; the title screen has nowhere to go back to.
	if (Menu == EHueMenu::Pause)
	{
		UHueAudioSubsystem::Play(this, EHueCue::UiBack);
		CloseMenu();
	}
	else if (Menu == EHueMenu::Card && IsMenuInputSettled())
	{
		// Settled first, like confirm: an Esc / P meant for the game as a card appears must not throw the card away
		// (a level's completion card does not come back).
		UHueAudioSubsystem::Play(this, EHueCue::UiBack);
		DismissCard();
	}
}

FHueCard FHueCard::MakeCredits()
{
	FHueCard Credits;
	Credits.Title = TEXT("Huebox · A Little Departure");
	Credits.Body =
		TEXT("Design, programming, puppets and sound: bowenhao\n\n")
		TEXT("The shadow puppets, the carved tiles and the theatre are procedural geometry, and every sound is synthesised ")
		TEXT("in code - no third-party art or audio.\n\n")
		TEXT("Made with Unreal Engine 5.8. A course final project, 2026.\n\n")
		TEXT("Thank you to everyone who playtested.");
	Credits.Items.Add({ TEXT("Back"), TEXT("Close the credits."), EHueMenuAction::DismissCard });
	Credits.Items.Add({ TEXT("Main menu"), TEXT("Go to the title screen."), EHueMenuAction::MainMenu });
	return Credits;
}

void AHueboxPlayerController::ShowCard(const FHueCard& InCard)
{
	if (InCard.Items.Num() == 0)
	{
		return;
	}
	// A card opened from the title screen returns there; over a level it simply closes.
	const bool bFromTitle = Menu == EHueMenu::Main || (Menu == EHueMenu::Card && bOnTitleScreen);
	if (Menu == EHueMenu::Pause)
	{
		CloseMenu();
	}
	Card = InCard;
	bOnTitleScreen = bFromTitle;
	ShowMenu(EHueMenu::Card);
}

void AHueboxPlayerController::DismissCard()
{
	if (Menu != EHueMenu::Card)
	{
		return;
	}
	if (bOnTitleScreen)
	{
		ShowMenu(EHueMenu::Main);
	}
	else
	{
		CloseMenu();
	}
}

// ---- Menus --------------------------------------------------------------------------------------------------

bool AHueboxPlayerController::IsGameWindowed()
{
	// The live window first (Alt+Enter changes it without going through the settings), the saved setting otherwise.
	if (GEngine && GEngine->GameViewport)
	{
		const TSharedPtr<SWindow> Window = GEngine->GameViewport->GetWindow();
		if (Window.IsValid())
		{
			return Window->GetWindowMode() == EWindowMode::Windowed;
		}
	}
	const UGameUserSettings* Settings = GEngine ? GEngine->GetGameUserSettings() : nullptr;
	return Settings && Settings->GetFullscreenMode() == EWindowMode::Windowed;
}

bool AHueboxPlayerController::ToggleWindowMode()
{
	UGameUserSettings* Settings = GEngine ? GEngine->GetGameUserSettings() : nullptr;
	// In the editor the game shares the editor's window: only the packaged / standalone game switches.
	if (!Settings || GIsEditor)
	{
		return false;
	}

	const FIntPoint Desktop = Settings->GetDesktopResolution();
	if (IsGameWindowed())
	{
		Settings->SetFullscreenMode(EWindowMode::WindowedFullscreen);
		Settings->SetScreenResolution(Desktop);
	}
	else
	{
		// A 16:9 window of three quarters of the desktop width (and never taller than 85 % of it).
		int32 Width = FMath::RoundToInt(Desktop.X * 0.75f);
		int32 Height = FMath::RoundToInt(Width * 9.f / 16.f);
		if (Height > Desktop.Y * 0.85f)
		{
			Height = FMath::RoundToInt(Desktop.Y * 0.85f);
			Width = FMath::RoundToInt(Height * 16.f / 9.f);
		}
		Settings->SetFullscreenMode(EWindowMode::Windowed);
		Settings->SetScreenResolution(FIntPoint(FMath::Max(Width, 640), FMath::Max(Height, 360)));
	}
	Settings->ApplyResolutionSettings(/*bCheckForCommandLineOverrides*/ false);
	Settings->SaveSettings();
	return true;
}

void AHueboxPlayerController::GetMenuItemsFor(EHueMenu InMenu, TArray<FHueMenuItem>& OutItems)
{
	OutItems.Reset();
	const FHueMenuItem WindowItem = IsGameWindowed()
		? FHueMenuItem{ TEXT("Display: window"), TEXT("Switch to fullscreen (Alt+Enter also works)."), EHueMenuAction::ToggleWindowMode }
		: FHueMenuItem{ TEXT("Display: fullscreen"), TEXT("Switch to a window (Alt+Enter also works)."), EHueMenuAction::ToggleWindowMode };
	switch (InMenu)
	{
	case EHueMenu::Main:
		OutItems.Add({ TEXT("Level 1 · The Prototype Table"), TEXT("Four short exercises: routing, push and pull, a stop, a colour key."), EHueMenuAction::OpenTutorial });
		OutItems.Add({ TEXT("Level 2 · The Exhibition Box"), TEXT("A rehearsal, then the whole performance from one activation."), EHueMenuAction::OpenExhibit });
		OutItems.Add({ TEXT("Sandbox"), TEXT("Free building in first person: every block, unlimited, any skin."), EHueMenuAction::OpenSandbox });
		OutItems.Add(WindowItem);
		OutItems.Add({ TEXT("Credits"), TEXT("Who made it, and how."), EHueMenuAction::ShowCredits });
		OutItems.Add({ TEXT("Quit"), TEXT("Close the game."), EHueMenuAction::Quit });
		break;
	case EHueMenu::Pause:
		OutItems.Add({ TEXT("Resume"), TEXT("Back to the level (Esc / P)."), EHueMenuAction::Resume });
		OutItems.Add({ TEXT("Restart level"), TEXT("Starts this level again - every block you placed is cleared."), EHueMenuAction::RestartLevel });
		OutItems.Add(WindowItem);
		OutItems.Add({ TEXT("Main menu"), TEXT("Leave this level for the title screen."), EHueMenuAction::MainMenu });
		OutItems.Add({ TEXT("Quit"), TEXT("Close the game."), EHueMenuAction::Quit });
		break;
	case EHueMenu::None:
	default:
		break;
	}
}

void AHueboxPlayerController::GetMenuItems(TArray<FHueMenuItem>& OutItems) const
{
	if (Menu == EHueMenu::Card)
	{
		OutItems = Card.Items;
		return;
	}
	GetMenuItemsFor(Menu, OutItems);
}

void AHueboxPlayerController::SetMenuSelection(int32 Index)
{
	TArray<FHueMenuItem> Items;
	GetMenuItems(Items);
	if (Items.IsValidIndex(Index))
	{
		MenuSelection = Index;
	}
}

void AHueboxPlayerController::MoveMenuSelection(int32 Delta)
{
	TArray<FHueMenuItem> Items;
	GetMenuItems(Items);
	const int32 Num = Items.Num();
	if (Num > 0)
	{
		MenuSelection = ((MenuSelection + Delta) % Num + Num) % Num;
		UHueAudioSubsystem::Play(this, EHueCue::UiMove);
	}
}

void AHueboxPlayerController::OpenMainMenu()
{
	bOnTitleScreen = true;
	ShowMenu(EHueMenu::Main);
}

void AHueboxPlayerController::TogglePauseMenu()
{
	if (Menu == EHueMenu::Pause)
	{
		UHueAudioSubsystem::Play(this, EHueCue::UiBack);
		CloseMenu();
	}
	else if (Menu == EHueMenu::None)
	{
		UHueAudioSubsystem::Play(this, EHueCue::UiMove);
		ShowMenu(EHueMenu::Pause);
	}
}

void AHueboxPlayerController::ShowMenu(EHueMenu NewMenu)
{
	EnsureInputConfig();
	Menu = NewMenu;
	MenuSelection = 0;
	MenuOpenedRealTime = GetWorld() ? GetWorld()->GetRealTimeSeconds() : 0.0;
	SetMenuContextActive(true);
	// The menu context only consumes the keys it maps; the pawn's own keys (R, Tab, Q/E, Z/X, ...) would still act on
	// the level behind a card (a card does not pause the world). So the pawn gets no input while a menu is open.
	SetPawnInputBlocked(true);

	// The menu is clicked with the OS cursor, also over the first-person view (which hides it otherwise).
	ApplyCursorInputMode();

	if (NewMenu == EHueMenu::Pause && !UGameplayStatics::SetGamePaused(this, true))
	{
		UE_LOG(LogHuebox, Warning, TEXT("HueboxPlayerController: could not pause the game"));
	}
}

void AHueboxPlayerController::CloseMenu()
{
	if (Menu == EHueMenu::None)
	{
		return;
	}
	const bool bWasPause = Menu == EHueMenu::Pause;
	Menu = EHueMenu::None;
	SetMenuContextActive(false);
	SetPawnInputBlocked(false);
	if (bWasPause)
	{
		UGameplayStatics::SetGamePaused(this, false);
	}
	ApplyInputModeForPawn(GetPawn());
}

void AHueboxPlayerController::SetPawnInputBlocked(bool bBlocked)
{
	// APawn::DisableInput with its own controller takes the pawn's input component off this controller's input stack.
	if (APawn* ControlledPawn = GetPawn())
	{
		if (bBlocked)
		{
			ControlledPawn->DisableInput(this);
		}
		else
		{
			ControlledPawn->EnableInput(this);
		}
		// A key held when the menu opened may be released while the pawn hears nothing: forget it when the input comes
		// back, so the build cursor does not swallow the next tap (a key still held simply starts a fresh hold).
		AHueBuilderPawn* Builder = Cast<AHueBuilderPawn>(ControlledPawn);
		if (Builder && !bBlocked)
		{
			Builder->ResetHeldInput();
		}
	}
}

bool AHueboxPlayerController::IsMenuInputSettled() const
{
	// A card opens on its own (the end of a level): a Space or click meant for the game right then must not pick an
	// entry ("Continue to Level 2" travels away). Keys and clicks count from a moment after it appeared.
	constexpr double SettleSeconds = 0.4;
	const UWorld* World = GetWorld();
	return Menu != EHueMenu::Card || !World || World->GetRealTimeSeconds() - MenuOpenedRealTime >= SettleSeconds;
}

void AHueboxPlayerController::ActivateMenuItem(int32 Index)
{
	TArray<FHueMenuItem> Items;
	GetMenuItems(Items);
	if (!Items.IsValidIndex(Index))
	{
		return;
	}
	MenuSelection = Index;
	// Menu sounds outlive a level change (the clapper still sounds while the next level loads).
	const EHueMenuAction Action = Items[Index].Action;
	UHueAudioSubsystem::Play(this, Action == EHueMenuAction::Resume || Action == EHueMenuAction::DismissCard ? EHueCue::UiBack : EHueCue::UiConfirm);

	// Leaving the level: the next world starts unpaused and without a menu (the title screen opens its own).
	auto Travel = [this](const FString& Map, const FString& Options)
	{
		CloseMenu();
		UGameplayStatics::OpenLevel(this, FName(*Map), /*bAbsolute*/ true, Options);
	};

	switch (Items[Index].Action)
	{
	case EHueMenuAction::Resume:
		CloseMenu();
		break;
	case EHueMenuAction::RestartLevel:
	{
		// Same map, same URL options (e.g. ?HueMode=Sandbox); -HueSandbox on the command line still applies.
		const UWorld* World = GetWorld();
		const FString MapName = World ? World->GetOutermost()->GetName() : FString(HueLevels::Tutorial);
		FString Options;
		if (const AGameModeBase* GameMode = World ? World->GetAuthGameMode() : nullptr)
		{
			// OpenLevel adds the '?' itself.
			Options = GameMode->OptionsString;
			Options.RemoveFromStart(TEXT("?"));
		}
		// The PIE package carries a UEDPIE_<n>_ prefix that OpenLevel must not see.
		Travel(UWorld::RemovePIEPrefix(MapName), Options);
		break;
	}
	case EHueMenuAction::MainMenu:
		Travel(HueLevels::MainMenu, FString());
		break;
	case EHueMenuAction::OpenTutorial:
		Travel(HueLevels::Tutorial, FString());
		break;
	case EHueMenuAction::OpenExhibit:
		Travel(HueLevels::Exhibit, FString());
		break;
	case EHueMenuAction::OpenSandbox:
		Travel(HueLevels::Sandbox, FString());
		break;
	case EHueMenuAction::DismissCard:
		DismissCard();
		break;
	case EHueMenuAction::ShowCredits:
		ShowCard(FHueCard::MakeCredits());
		break;
	case EHueMenuAction::ToggleWindowMode:
		// The menu stays open (its label now names the new mode); the cursor and input mode are re-applied for the
		// resized viewport.
		if (!ToggleWindowMode())
		{
			UE_LOG(LogHuebox, Log, TEXT("Display mode is only switched in the packaged / standalone game (Alt+Enter in PIE)"));
		}
		ApplyCurrentInputMode();
		break;
	case EHueMenuAction::Quit:
		CloseMenu();
		UKismetSystemLibrary::QuitGame(this, this, EQuitPreference::Quit, /*bIgnorePlatformRestrictions*/ false);
		break;
	}
}
