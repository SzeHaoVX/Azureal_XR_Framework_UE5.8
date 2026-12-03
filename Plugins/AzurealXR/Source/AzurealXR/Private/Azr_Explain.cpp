

#include "Azr_Explain.h"
#include "Azr_Debug.h"
#include "Azr_Interactable.h"
#include "Azr_Pointer.h"
#include "Azr_SessionSubsystem.h"
#include "Engine/GameInstance.h"
#include "CableComponent.h"
#include "Components/AudioComponent.h"
#include "Components/WidgetComponent.h"
#include "Engine/StaticMesh.h"
#include "Kismet/GameplayStatics.h"
#include "Kismet/KismetMaterialLibrary.h"
#include "Kismet/KismetMathLibrary.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialParameterCollection.h"
#include "Sound/SoundBase.h"
#include "UObject/ConstructorHelpers.h"
#include "TimerManager.h"
#include "GameFramework/Pawn.h"
#include "Engine/World.h"
#include "Camera/PlayerCameraManager.h"
#include "Components/StaticMeshComponent.h"


UAzr_Explain::UAzr_Explain() {
    PrimaryComponentTick.bCanEverTick = true;
    PrimaryComponentTick.bStartWithTickEnabled = false;

    InteractID = 1;
    bIsActive = false;
    bIsPlusMode = false;
    CurrentMiddleIndex = 0;
    StencilID = 252;
    LastHighlightValue = 0.0f;
    bWasRising = false;

    ActiveWidgetComp = nullptr;
    ActiveExplainUI = nullptr;
    ActiveAudioComp = nullptr;

    // --- INTERNAL COMPONENTS (Tether System) ---
    StartAnchor = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("Explain_StartAnchor"));
    StartAnchor->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    StartAnchor->SetCastShadow(false);
    StartAnchor->SetVisibility(false);

    EndAnchor = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("Explain_EndAnchor"));
    EndAnchor->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    EndAnchor->SetCastShadow(false);
    EndAnchor->SetVisibility(false);

    TetherCable = CreateDefaultSubobject<UCableComponent>(TEXT("Explain_TetherCable"));
    TetherCable->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    TetherCable->SetVisibility(false);
    TetherCable->NumSegments = 20;
    TetherCable->SolverIterations = 4;
    TetherCable->CableLength = 0.0f;
    // Asleep until shown, see Azr::WakeTether. Auto-activation is off as well, because activating a
    // component switches its tick on whatever bStartWithTickEnabled says.
    TetherCable->PrimaryComponentTick.bStartWithTickEnabled = false;
    TetherCable->bAutoActivate = false;

    // --- ASSET INITIALIZATION ---
    static ConstructorHelpers::FObjectFinder<UMaterialParameterCollection> MPCAsset(TEXT("/AzurealXR/Interaction/Highlight/MPC_Highlight"));
    if (MPCAsset.Succeeded()) HighlightMPC = MPCAsset.Object;

    static ConstructorHelpers::FObjectFinder<UStaticMesh> SphereMesh(TEXT("/AzurealXR/Interaction/Cable_System/CableHead"));
    if (SphereMesh.Succeeded()) {
        DefaultAnchorMesh = SphereMesh.Object;
        SingleExplainStep.TetherSettings.AnchorMesh = SphereMesh.Object;
        StartStep.TetherSettings.AnchorMesh = SphereMesh.Object;
        EndStep.TetherSettings.AnchorMesh = SphereMesh.Object;
    }

    static ConstructorHelpers::FObjectFinder<UMaterialInterface> CableMatAsset(TEXT("/AzurealXR/Interaction/Cable_System/M_Cable"));
    if (CableMatAsset.Succeeded()) {
        DefaultCableMaterial = CableMatAsset.Object;
        SingleExplainStep.TetherSettings.CableMaterial = CableMatAsset.Object;
        StartStep.TetherSettings.CableMaterial = CableMatAsset.Object;
        EndStep.TetherSettings.CableMaterial = CableMatAsset.Object;
    }

    // --- AUDIO ASSETS ---
    static ConstructorHelpers::FObjectFinder<USoundBase> StartSoundAsset(TEXT("/AzurealXR/Interaction/Highlight/SC_Highlight_Start"));
    if (StartSoundAsset.Succeeded()) SoundHighlightStart = StartSoundAsset.Object;

    static ConstructorHelpers::FObjectFinder<USoundBase> EndSoundAsset(TEXT("/AzurealXR/Interaction/Highlight/SC_Highlight_End"));
    if (EndSoundAsset.Succeeded()) SoundHighlightEnd = EndSoundAsset.Object;
}

#if WITH_EDITOR
void UAzr_Explain::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) {
    Super::PostEditChangeProperty(PropertyChangedEvent);

    // A middle step is added to the array as a default-constructed struct, long after the constructor
    // that seeded Single, Start and End has run -- so it arrives with no anchor mesh and no cable
    // material, and reads as blank in the panel. Filled here so a new middle step looks like its
    // neighbours straight away rather than only behaving like them at runtime.
    //
    // Only ever fills, never clears: a value a designer has chosen is left alone.
    for (FAzr_ExplainStep& Step : MiddleSteps) {
        if (!Step.TetherSettings.AnchorMesh)    Step.TetherSettings.AnchorMesh = DefaultAnchorMesh;
        if (!Step.TetherSettings.CableMaterial) Step.TetherSettings.CableMaterial = DefaultCableMaterial;
    }
}
#endif

void UAzr_Explain::BeginPlay() {
    Super::BeginPlay();
    EnsureInitialized();
    HideAllWidgets();
}

void UAzr_Explain::EndPlay(const EEndPlayReason::Type EndPlayReason) {
    // Still disabled, so the widgets, tether, highlight and audio are all put away properly -- just
    // without the completion that a disable normally means. See bTearingDown.
    bTearingDown = true;

    if (bIsActive) DisableExplain();
    Super::EndPlay(EndPlayReason);
}

// --- INTERFACE ---

void UAzr_Explain::EnableExplain() {
    if (bIsActive) return;

    EnsureInitialized();
    HideAllWidgets();

    bIsActive = true;
    bIsPlusMode = false;

    if (GetWorld()) {
        LastHighlightValue = 0.0f;
        bWasRising = true;
    }

    // Load Step dynamically applies the Mesh, Highlights, and Tethers for this specific step
    LoadStep(SingleExplainStep, EAzr_ExplainStepType::Single);
    SetComponentTickEnabled(true);
}

void UAzr_Explain::EnableExplainPlus() {
    if (bIsActive) return;

    EnsureInitialized();
    HideAllWidgets();

    bIsActive = true;
    bIsPlusMode = true;
    CurrentMiddleIndex = 0;

    if (GetWorld()) {
        LastHighlightValue = 0.0f;
        bWasRising = true;
    }

    // Load Step dynamically applies the Mesh, Highlights, and Tethers for this specific step
    LoadStep(StartStep, EAzr_ExplainStepType::Start);
    SetComponentTickEnabled(true);
}

void UAzr_Explain::DisableExplain() {
    if (!bIsActive) return;

    bIsActive = false;

    if (UWorld* World = GetWorld()) World->GetTimerManager().ClearTimer(AutoPlayTimer);

    if (ActiveAudioComp) ActiveAudioComp->Stop();

    bRevealActive = false;

    // --- THE FIX: UNHOOK EARS FROM THE WIDGET ---
    if (ActiveExplainUI) {
        ActiveExplainUI->ShowFullExplainText();

        ActiveExplainUI->OnPlayAudioClicked.RemoveDynamic(this, &UAzr_Explain::HandlePlayAudioClicked);
        ActiveExplainUI->OnProceedClicked.RemoveDynamic(this, &UAzr_Explain::HandleProceedClicked);
        ActiveExplainUI = nullptr;
    }

    HideAllWidgets();

    // Clean up the visuals from whichever step was currently active
    ToggleTether(false);
    ToggleHighlight(false);
    UpdatePointer(false);

    // Only for a Single Explain -- and never while the component is being torn down, or a map
    // restart or a level change would report every open explanation as finished. Matches how Grab
    // already treats a programmatic Disable: it drops what it is holding without broadcasting
    // OnReleased, because that is not the player letting go.
    if (!bIsPlusMode && !bTearingDown) {
        AZR_TRACE_EVENT("OnExplainCompleted");
        OnExplainCompleted.Broadcast();
    }

    SetComponentTickEnabled(false);
}

// --- CORE LOGIC ---

void UAzr_Explain::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) {
    Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

    if (!bIsActive) return;

    // --- 1. INDEPENDENT PROGRESS MATH ---
    if (bIsStepRunning && ActiveExplainUI) {
        // Advanced here as well as by the engine's reports, so the reveal moves every frame instead of
        // stepping once per audio buffer. Each report overwrites it outright, so this cannot drift.
        if (bPlaybackPositionReceived) {
            PlaybackElapsed += DeltaTime;
        }

        // Where the audio actually is beats where the clock says it should be -- but only when the step
        // is paced by the audio at all. A custom timer is a duration of its own and has no position.
        float Elapsed = GetWorld()->GetTimeSeconds() - StepStartTime;
        if (bPlaybackPositionReceived && CurrentActiveStep.ExplainMode == EAzr_ExplainMode::Audio) {
            Elapsed = PlaybackElapsed;
        }

        if (StepDuration > 0.0f) {
            float Progress = Elapsed / StepDuration;
            ActiveExplainUI->SetAudioProgress(Progress);

            UpdateTextReveal(DeltaTime, Elapsed);

            if (Progress >= 1.0f) {
                bIsStepRunning = false;

                if (bRevealActive) {
                    if (bLogRevealDiagnostics) {
                        if (ExactWordTimes.Num() > 0) {
                            UE_LOG(LogTemp, Warning,
                                TEXT("[Azr Reveal] EXACT timings (%s) | clock=%s | %d words, %d letters over %.2fs (last word at %.2fs) | revealed %d/%d"),
                                ExactWordEnds.Num() > 0 ? TEXT("with word lengths") : TEXT("start times only, lengths inferred"),
                                bPlaybackPositionTrusted ? TEXT("playback position")
                                    : (bPlaybackPositionReceived ? TEXT("wall clock (position reports rejected)") : TEXT("wall clock (no position feed)")),
                                ExactWordTimes.Num(), TotalRevealChars, StepDuration, ExactWordTimes.Last(),
                                RevealedChars, TotalRevealChars);
                        }
                        else {
                            const float SpeechPct = (DiagTotalFrames > 0)
                                ? (100.0f * DiagSpeechFrames / DiagTotalFrames) : 0.0f;
                            UE_LOG(LogTemp, Warning,
                                TEXT("[Azr Reveal] ESTIMATED (no timings) envelope=%s peak=%.4f cutoff=%.4f | speech %.1f%% of clip (%.2fs of %.2fs) | letters %d/%d"),
                                bEnvelopeReceived ? TEXT("YES") : TEXT("NEVER ARRIVED"),
                                PeakEnvelope, FMath::Max(PeakEnvelope * SilenceLevel, 0.0015f),
                                SpeechPct, SpeechSeconds, StepDuration, RevealedChars, TotalRevealChars);
                        }
                    }

                    bRevealActive = false;
                    ActiveExplainUI->ShowFullExplainText();
                }

                ActiveExplainUI->SetPlaybackCompleted();

                // If they used a custom timer that ended BEFORE the audio finished, gracefully stop the audio
                if (ActiveAudioComp && ActiveAudioComp->IsPlaying()) {
                    ActiveAudioComp->Stop();
                }
            }
        }
    }

    // --- 2. DYNAMIC TETHER (Using Step-Specific Config) ---
    if (ActiveWidgetComp && CurrentActiveStep.TetherSettings.bEnableTether && EndAnchor) {
        if (APlayerCameraManager* CamManager = UGameplayStatics::GetPlayerCameraManager(this, 0)) {
            FVector StartLoc = ActiveWidgetComp->GetComponentLocation();
            FRotator NewRot = UKismetMathLibrary::FindLookAtRotation(StartLoc, CamManager->GetCameraLocation());
            ActiveWidgetComp->SetWorldRotation(NewRot);
        }

        FVector DynamicEndPos = CalculateSurfaceAnchor(ActiveWidgetComp, CurrentActiveStep.TetherSettings.WidgetAnchorPos, CurrentActiveStep.TetherSettings);
        EndAnchor->SetWorldLocation(DynamicEndPos);

        // --- THE FIX: EXACT DISTANCE, NO TENSION ---
        float ActualDistance = FVector::Dist(StartAnchor->GetComponentLocation(), DynamicEndPos);
        float Slack = CurrentActiveStep.TetherSettings.CableHang;

        if (Slack <= 0.1f) {
            // Set it to the EXACT distance. No pulling, no slack.
            // Gravity is 0 so it perfectly connects A to B without drooping.
            TetherCable->CableLength = ActualDistance;
            TetherCable->CableGravityScale = 0.0f;
        }
        else {
            TetherCable->CableLength = ActualDistance + Slack;
            TetherCable->CableGravityScale = 1.0f;
        }
    }

    // --- 3. HIGHLIGHT PULSE ---
    if (HighlightMPC) {
        if (UWorld* World = GetWorld()) {
            float CurrentSpeed = AAzr_Interactable::GetGlobalHiveSpeed();
            float Phase = (World->GetTimeSeconds() * CurrentSpeed * UE_TWO_PI) - UE_HALF_PI;
            float CurrentValue = (FMath::Sin(Phase) + 1.0f) / 2.0f;
            UKismetMaterialLibrary::SetScalarParameterValue(World, HighlightMPC, FName("Alpha"), CurrentValue);

            bool bIsNowRising = (CurrentValue > LastHighlightValue);

            if (CurrentValue < 0.05f && bIsNowRising && !bWasRising && SoundHighlightStart) {
                UGameplayStatics::SpawnSoundAttached(SoundHighlightStart, GetOwner()->GetRootComponent());
            }

            if (bWasRising && !bIsNowRising && SoundHighlightEnd) {
                UGameplayStatics::SpawnSoundAttached(SoundHighlightEnd, GetOwner()->GetRootComponent());
            }

            LastHighlightValue = CurrentValue;
            bWasRising = bIsNowRising;
        }
    }
}

// --- STEP MANAGEMENT ---

void UAzr_Explain::HideAllWidgets() {
    TArray<UWidgetComponent*> Comps;
    if (GetOwner()) GetOwner()->GetComponents<UWidgetComponent>(Comps);

    for (UWidgetComponent* Comp : Comps) {
        // Check against Single, Start, and End steps
        if (Comp->GetFName() == SingleExplainStep.WidgetName ||
            Comp->GetFName() == StartStep.WidgetName ||
            Comp->GetFName() == EndStep.WidgetName) {
            Comp->SetVisibility(false);
            Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
            Comp->SetCollisionProfileName(FName("NoCollision"));
        }

        // Check against the Middle steps array
        for (const FAzr_ExplainStep& Middle : MiddleSteps) {
            if (Comp->GetFName() == Middle.WidgetName) {
                Comp->SetVisibility(false);
                Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
                Comp->SetCollisionProfileName(FName("NoCollision"));
            }
        }
    }
}

void UAzr_Explain::LoadStep(const FAzr_ExplainStep& StepData, EAzr_ExplainStepType StepType) {
    // An auto-play still waiting belongs to the step being replaced.
    if (UWorld* World = GetWorld()) World->GetTimerManager().ClearTimer(AutoPlayTimer);

    // 1. Clean up visuals from the previous step
    ToggleTether(false);
    ToggleHighlight(false);
    UpdatePointer(false);

    // A reveal left running from a skipped step would keep writing letters into the widget this step
    // is about to take over. SetExplainText below puts the new sentence up whole, as it should be
    // before the learner presses Play.
    bRevealActive = false;
    RevealedChars = 0;
    TotalRevealChars = 0;

    // 2. Set the new active data
    CurrentStepType = StepType;
    CurrentActiveStep = StepData;

    // 3. Dynamically update the Target Mesh for this specific step
    TargetMesh = FindStepMesh(CurrentActiveStep);
    AAzr_Interactable::SetGlobalHiveSpeed(CurrentActiveStep.HighlightSpeed);

    // 4. Teardown old widget
    if (ActiveWidgetComp) {
        ActiveWidgetComp->SetVisibility(false);
        ActiveWidgetComp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        ActiveWidgetComp->SetCollisionProfileName(FName("NoCollision"));
    }

    if (ActiveExplainUI) {
        ActiveExplainUI->OnPlayAudioClicked.RemoveDynamic(this, &UAzr_Explain::HandlePlayAudioClicked);
        ActiveExplainUI->OnProceedClicked.RemoveDynamic(this, &UAzr_Explain::HandleProceedClicked);
    }

    // 5. Setup new widget
    ActiveWidgetComp = FindWidgetByName(CurrentActiveStep.WidgetName);
    if (ActiveWidgetComp) {
        ActiveExplainUI = Cast<UAzr_ExplainWidget>(ActiveWidgetComp->GetUserWidgetObject());
        if (ActiveExplainUI) {
            ActiveExplainUI->InitializeStep(StepType);

            ActiveExplainUI->SetExplainText(CurrentActiveStep.ExplainText);

            ActiveExplainUI->OnPlayAudioClicked.AddDynamic(this, &UAzr_Explain::HandlePlayAudioClicked);
            ActiveExplainUI->OnProceedClicked.AddDynamic(this, &UAzr_Explain::HandleProceedClicked);

            // --- ACTIVATE VISIBILITY AND COLLISION ---
            ActiveWidgetComp->SetVisibility(true);
            ActiveWidgetComp->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
            ActiveWidgetComp->SetCollisionProfileName(FName("Azr_Collision"));

            // 6. Turn the visuals back on using the NEW step's data
            ToggleHighlight(true);
            UpdatePointer(true);
            ToggleTether(true);
        }
    }
}

void UAzr_Explain::HandlePlayAudioClicked() {

    if (!bIsActive) return;
    
    if (CurrentStepType == EAzr_ExplainStepType::Single) { AZR_TRACE_EVENT("OnExplainStarted"); OnExplainStarted.Broadcast(); }
    else if (CurrentStepType == EAzr_ExplainStepType::Start) { AZR_TRACE_EVENT("OnExplainPlusStarted"); OnExplainPlusStarted.Broadcast(1); }
    else if (CurrentStepType == EAzr_ExplainStepType::Middle) { AZR_TRACE_EVENT("OnExplainPlusStarted"); OnExplainPlusStarted.Broadcast(2 + CurrentMiddleIndex); }
    else if (CurrentStepType == EAzr_ExplainStepType::End) { AZR_TRACE_EVENT("OnExplainPlusStarted"); OnExplainPlusStarted.Broadcast(2 + MiddleSteps.Num()); }

    
    StepStartTime = GetWorld()->GetTimeSeconds();
    bIsStepRunning = true;
    USoundBase* TrackToPlay = CurrentActiveStep.AudioTrack;

    
    if (CurrentActiveStep.ExplainMode == EAzr_ExplainMode::CustomTimer) {
        StepDuration = CurrentActiveStep.CustomTimerDuration;
    }
    else {
        StepDuration = TrackToPlay ? TrackToPlay->GetDuration() : 0.0f;
    }

    // Start the reveal from nothing. Done before Play so the sentence is already cleared by the time
    // the first word is spoken, rather than blinking away a frame into the narration.
    bRevealActive = false;
    LatestEnvelope = 0.0f;
    ExactWordTimes.Reset();
    ExactWordEnds.Reset();
    WordFillDurations.Reset();
    PlaybackElapsed = 0.0f;
    bPlaybackPositionReceived = false;
    bPlaybackPositionTrusted = false;
    bEnvelopeReceived = false;
    SpeechSeconds = 0.0f;
    SpeechHoldRemaining = 0.0f;
    PeakEnvelope = 0.0f;
    DiagSpeechFrames = 0;
    DiagTotalFrames = 0;
    RevealedChars = 0;
    TotalRevealChars = 0;

    if (bRevealTextWithAudio && ActiveExplainUI && TrackToPlay) {
        // Measured now rather than when the text was set: the widget has been on screen long enough for
        // the learner to press Play, so it has a laid-out width to wrap against.
        ActiveExplainUI->PrepareTextReveal(bPinLineBreaks);

        TotalRevealChars = ActiveExplainUI->GetExplainCharCount();
        if (TotalRevealChars > 0) {
            bRevealActive = true;
            ParseExactWordTimes(ActiveExplainUI->GetExplainWordCount());
            ActiveExplainUI->SetRevealedCharCount(0);
        }

        if (bLogRevealDiagnostics) {
            UE_LOG(LogTemp, Warning,
                TEXT("[Azr Reveal] start: active=%s | %d letters, %d words | timings %d starts, %d ends | clip %.2fs"),
                bRevealActive ? TEXT("YES") : TEXT("NO"),
                TotalRevealChars, ActiveExplainUI->GetExplainWordCount(),
                ExactWordTimes.Num(), ExactWordEnds.Num(), StepDuration);
        }
    }
    else if (bRevealTextWithAudio) {
        UE_LOG(LogTemp, Warning,
            TEXT("[Azr Reveal] start: reveal is on but idle -- widget %s, audio track %s."),
            ActiveExplainUI ? TEXT("found") : TEXT("MISSING"),
            TrackToPlay ? TEXT("set") : TEXT("MISSING"));
    }

    if (TrackToPlay && ActiveWidgetComp) {
        EnsureAudioComponent();

        if (ActiveAudioComp) {
            ActiveAudioComp->SetSound(TrackToPlay);
            ActiveAudioComp->Play();
        }
    }
    else if (StepDuration <= 0.0f) {

        bIsStepRunning = false;
        if (ActiveExplainUI) ActiveExplainUI->SetPlaybackCompleted();
    }
}

void UAzr_Explain::EnsureAudioComponent() {
    if (!ActiveWidgetComp) {
        return;
    }

    if (ActiveAudioComp) {
        // An Explain+ chain narrates through a different widget each step, so the one audio component
        // follows whichever is current -- otherwise later steps play from the first step's location.
        if (ActiveAudioComp->GetAttachParent() != ActiveWidgetComp) {
            ActiveAudioComp->AttachToComponent(ActiveWidgetComp, FAttachmentTransformRules::SnapToTargetIncludingScale);
        }
        return;
    }

    // Transient to match how the hand scanner builds its capsules: a component made at runtime has no
    // business being written into a saved level, and flagging it says so rather than relying on this
    // only ever being reached from gameplay.
    ActiveAudioComp = NewObject<UAudioComponent>(GetOwner(), NAME_None, RF_Transient);
    if (!ActiveAudioComp) {
        return;
    }

    // Built by hand rather than through SpawnSoundAttached, which starts the sound as it creates the
    // component. The loudness feed is decided when a sound starts, from whether the delegate is bound
    // at that instant, so it has to be bound while the component is still silent.
    ActiveAudioComp->bAutoActivate = false;
    ActiveAudioComp->bAutoDestroy = false;
    ActiveAudioComp->SetupAttachment(ActiveWidgetComp);
    ActiveAudioComp->RegisterComponent();

    ActiveAudioComp->OnAudioSingleEnvelopeValue.RemoveDynamic(this, &UAzr_Explain::HandleAudioEnvelope);
    ActiveAudioComp->OnAudioSingleEnvelopeValue.AddDynamic(this, &UAzr_Explain::HandleAudioEnvelope);

    ActiveAudioComp->OnAudioPlaybackPercent.RemoveDynamic(this, &UAzr_Explain::HandleAudioPlaybackPercent);
    ActiveAudioComp->OnAudioPlaybackPercent.AddDynamic(this, &UAzr_Explain::HandleAudioPlaybackPercent);
}

FString UAzr_Explain::ResolveLanguageString(const FAzr_MultiLangText& MultiLangText) const {
    FString ActiveLanguage = TEXT("English");

    if (UGameInstance* GI = GetWorld() ? GetWorld()->GetGameInstance() : nullptr) {
        if (UAzr_SessionSubsystem* SessionSubsystem = GI->GetSubsystem<UAzr_SessionSubsystem>()) {
            ActiveLanguage = SessionSubsystem->GetSessionLanguage();
        }
    }

	return MultiLangText.Resolve(ActiveLanguage);
}

void UAzr_Explain::ParseExactWordTimes(int32 ExpectedWordCount) {
    ExactWordTimes.Reset();
    WordFillDurations.Reset();

    const FString Raw = ResolveLanguageString(CurrentActiveStep.WordTimings);
    if (Raw.TrimStartAndEnd().IsEmpty()) {
        return;
    }

    // The fingerprint catches edits the word count cannot. "substation" becoming "sub-station" is
    // still one word, but the recording says the old one and every timing after it is now wrong.
    if (!CurrentActiveStep.NarrationHash.IsEmpty()) {
        const FString CurrentHash = Azr::ComputeNarrationHash(ResolveLanguageString(CurrentActiveStep.ExplainText));
        if (CurrentHash != CurrentActiveStep.NarrationHash) {
            UE_LOG(LogTemp, Warning,
                TEXT("[Azr Reveal] This step's text has changed since its narration was generated -- ignoring the timings and estimating instead. Re-generate the narration for this step."));
            return;
        }
    }

    TArray<FString> Parts;
    Raw.ParseIntoArray(Parts, TEXT(","), true);

    ExactWordTimes.Reserve(Parts.Num());
    ExactWordEnds.Reserve(Parts.Num());

    for (const FString& Part : Parts) {
        // The byte-order mark is stripped as well as whitespace: the generator script writes its file
        // as UTF-8 with a BOM, and pasting the first number straight out of it otherwise arrives as an
        // invisible character followed by a digit, which reads as "not a number" and quietly throws
        // away a whole sentence's timings.
        FString Trimmed = Part.TrimStartAndEnd();
        Trimmed.RemoveFromStart(FString::Chr(TCHAR(0xFEFF)));
        Trimmed.TrimStartAndEndInline();

        // Each entry is "start:end", or just "start" for timings made before end times were recorded.
        FString StartText = Trimmed;
        FString EndText;
        const bool bHasEnd = Trimmed.Split(TEXT(":"), &StartText, &EndText);

        StartText.TrimStartAndEndInline();
        EndText.TrimStartAndEndInline();

        if (!StartText.IsNumeric() || (bHasEnd && !EndText.IsNumeric())) {
            UE_LOG(LogTemp, Warning,
                TEXT("[Azr Reveal] Word Timings contain a non-number ('%s') -- ignoring them and estimating instead."),
                *Trimmed);
            ExactWordTimes.Reset();
            ExactWordEnds.Reset();
            return;
        }

        ExactWordTimes.Add(FCString::Atof(*StartText));
        if (bHasEnd) {
            ExactWordEnds.Add(FCString::Atof(*EndText));
        }
    }

    // A half-converted list is not worth trusting either way, so the ends are dropped and the whole
    // sentence falls back to inferring word lengths from the starts.
    if (ExactWordEnds.Num() != ExactWordTimes.Num()) {
        if (ExactWordEnds.Num() > 0) {
            UE_LOG(LogTemp, Warning,
                TEXT("[Azr Reveal] Word Timings mix entries with and without end times -- using the start times alone. Re-generate the narration for this step."));
        }
        ExactWordEnds.Reset();
    }

    // A count that does not match the sentence on screen means the text was edited after the timings
    // were generated. Using them anyway would put every word after the edit against the wrong sound.
    if (ExactWordTimes.Num() != ExpectedWordCount) {
        UE_LOG(LogTemp, Warning,
            TEXT("[Azr Reveal] Word Timings list has %d entries but the sentence has %d words -- ignoring them and estimating instead. Re-generate the narration for this step."),
            ExactWordTimes.Num(), ExpectedWordCount);
        ExactWordTimes.Reset();
        return;
    }

    for (int32 i = 1; i < ExactWordTimes.Num(); ++i) {
        if (ExactWordTimes[i] < ExactWordTimes[i - 1]) {
            UE_LOG(LogTemp, Warning,
                TEXT("[Azr Reveal] Word Timings go backwards at entry %d -- ignoring them and estimating instead."), i);
            ExactWordTimes.Reset();
            return;
        }
    }

    BuildWordFillDurations();
}

void UAzr_Explain::BuildWordFillDurations() {
    WordFillDurations.Reset();

    const int32 NumWords = ExactWordTimes.Num();
    if (NumWords <= 0 || !ActiveExplainUI) {
        return;
    }

    // How long each word has before the next one starts. The last word runs to the end of the clip.
    TArray<float> Spans;
    Spans.SetNumUninitialized(NumWords);
    for (int32 i = 0; i < NumWords; ++i) {
        const float Next = (i + 1 < NumWords) ? ExactWordTimes[i + 1] : StepDuration;
        Spans[i] = FMath::Max(Next - ExactWordTimes[i], 0.0f);
    }

    // With real end times there is nothing to work out. A word's letters take exactly as long as the
    // word is spoken; the silence after it is simply not part of the word, so the text holds through
    // pauses on its own, and a word whose spoken form is longer than its written one stretches to fit
    // instead of finishing early. None of the pacing guesswork below applies.
    if (ExactWordEnds.Num() == NumWords) {
        WordFillDurations.SetNumUninitialized(NumWords);
        for (int32 i = 0; i < NumWords; ++i) {
            const float Spoken = FMath::Max(ExactWordEnds[i] - ExactWordTimes[i], 0.0f);

            // Still bounded by the next word's start: overlapping timings would otherwise run one
            // word's letters past where the next word is already being revealed.
            WordFillDurations[i] = (Spans[i] > 0.0f) ? FMath::Min(Spoken, Spans[i]) : Spoken;
        }
        return;
    }

    // Seconds per letter, taken as the median across the sentence rather than the average. A word
    // followed by a paragraph pause has a span several times its own length, and an average would let
    // those few outliers slow every word in the sentence; the median simply ignores them.
    TArray<float> Rates;
    Rates.Reserve(NumWords);
    for (int32 i = 0; i < NumWords; ++i) {
        const int32 Letters = ActiveExplainUI->GetWordCharCount(i);
        if (Letters > 0 && Spans[i] > KINDA_SMALL_NUMBER) {
            Rates.Add(Spans[i] / Letters);
        }
    }

    float SecondsPerLetter = 0.0f;
    if (Rates.Num() > 0) {
        Rates.Sort();
        SecondsPerLetter = Rates[Rates.Num() / 2];
    }

    WordFillDurations.SetNumUninitialized(NumWords);
    for (int32 i = 0; i < NumWords; ++i) {
        if (SecondsPerLetter <= KINDA_SMALL_NUMBER) {
            // Nothing to pace against, so a word simply gets all the time until the next one.
            WordFillDurations[i] = Spans[i];
            continue;
        }

        const int32 Letters = ActiveExplainUI->GetWordCharCount(i);
        const float AtNormalPace = SecondsPerLetter * Letters * FMath::Max(WordFillSlack, 1.0f);

        // Never longer than the gap to the next word -- overlapping words would run the reveal past
        // where the following word's own timing puts it.
        WordFillDurations[i] = FMath::Min(Spans[i], AtNormalPace);
    }
}

void UAzr_Explain::HandleAudioEnvelope(const USoundWave* PlayingSoundWave, const float EnvelopeValue) {
    // Only stored, never acted on here: this arrives on the audio thread's schedule, which is neither
    // the game thread nor a steady rate. The reveal reads it on tick, where DeltaTime is meaningful.
    LatestEnvelope = EnvelopeValue;
    bEnvelopeReceived = true;
}

void UAzr_Explain::HandleAudioPlaybackPercent(const USoundWave* PlayingSoundWave, const float PlaybackPercent) {
    const UWorld* World = GetWorld();
    if (!World || StepDuration <= 0.0f) {
        return;
    }

    const float SincePressed = FMath::Max(World->GetTimeSeconds() - StepStartTime, 0.0f);
    const float Reported = FMath::Clamp(PlaybackPercent, 0.0f, 1.0f) * StepDuration;

    if (bLogRevealDiagnostics && !bPlaybackPositionReceived) {
        UE_LOG(LogTemp, Warning,
            TEXT("[Azr Reveal] first playback report: percent %.4f -> %.3fs | pressed %.3fs ago | clip %.2fs | %s"),
            PlaybackPercent, Reported, SincePressed, StepDuration,
            (Reported <= SincePressed + 0.05f) ? TEXT("plausible") : TEXT("REJECTED as implausible"));
    }

    // This feed is treated as a hint, never as the truth, because measured on real hardware it is not
    // reliable: the first report after Play has been observed at 78% and 91% of the clip within 90ms of
    // the button press, on a freshly created audio device, with a different wrong value each time.
    // Taken at face value that drags the reveal to the end of the sentence before a word is spoken.
    //
    // Two bounds make any report harmless. Playback cannot lead the moment Play was pressed, so it is
    // capped there -- a wildly high report simply degrades to the clock. And it cannot go backwards, so
    // a report reading low (a zero has been seen) cannot stall the text where it stands. Between the
    // two, the worst this feed can do is leave the reveal exactly where the plain clock would have put
    // it, which is the behaviour that was working before the feed existed.
    if (Reported <= SincePressed + 0.05f) {
        bPlaybackPositionTrusted = true;
    }

    PlaybackElapsed = FMath::Max(PlaybackElapsed, FMath::Min(Reported, SincePressed));
    bPlaybackPositionReceived = true;
}

void UAzr_Explain::UpdateTextReveal(float DeltaTime, float Elapsed) {
    if (!bRevealActive || !ActiveExplainUI || TotalRevealChars <= 0 || StepDuration <= 0.0f) {
        return;
    }

    // With authored timings there is nothing to work out: each word has a moment it begins, and its
    // letters fill in from there at the sentence's own pace. Everything below this point exists only
    // to estimate what these timings state outright.
    if (ExactWordTimes.Num() > 0) {
        int32 SpokenWord = INDEX_NONE;
        while (SpokenWord + 1 < ExactWordTimes.Num() && Elapsed >= ExactWordTimes[SpokenWord + 1]) {
            ++SpokenWord;
        }

        int32 TargetChars = 0;
        if (SpokenWord >= 0) {
            const int32 FirstChar = ActiveExplainUI->GetWordFirstCharIndex(SpokenWord);
            const int32 Letters = ActiveExplainUI->GetWordCharCount(SpokenWord);
            const float Fill = WordFillDurations.IsValidIndex(SpokenWord) ? WordFillDurations[SpokenWord] : 0.0f;

            // Rounded up, so the first letter of a word is on screen the instant the word is reached
            // rather than a fraction of a letter later.
            const float Alpha = (Fill > KINDA_SMALL_NUMBER)
                ? FMath::Clamp((Elapsed - ExactWordTimes[SpokenWord]) / Fill, 0.0f, 1.0f)
                : 1.0f;

            TargetChars = FirstChar + FMath::Clamp(FMath::CeilToInt(Alpha * Letters), 0, Letters);
        }

        if (TargetChars > RevealedChars) {
            RevealedChars = FMath::Min(TargetChars, TotalRevealChars);
            ActiveExplainUI->SetRevealedCharCount(RevealedChars);
        }
        return;
    }

    // The reveal runs on a clock that only ticks while something is being said. A pause in the
    // narration is a pause in the text, which is what makes the two feel locked together rather than
    // merely finishing at the same time.

    // Quiet is judged against the loudest this clip has been, not a fixed number. Speech envelopes
    // peak nowhere near 1 -- a normal read measures around 0.1 -- so a fixed cutoff generous enough
    // for one asset silences most of the next one.
    PeakEnvelope = FMath::Max(PeakEnvelope, LatestEnvelope);

    // The floor keeps a clip that has only ever been near-silent from treating its own noise as speech.
    const float SilenceCutoff = FMath::Max(PeakEnvelope * SilenceLevel, 0.0015f);
    const bool bSpeaking = (LatestEnvelope > SilenceCutoff);

    // The hold is what keeps this from being twitchy: loudness drops to nothing in the middle of a
    // word every time a stop consonant closes, and reacting to each of those would stutter the text.
    if (bSpeaking) {
        SpeechHoldRemaining = SpeechHoldTime;
    }

    if (bSpeaking || SpeechHoldRemaining > 0.0f) {
        SpeechSeconds += DeltaTime;
        SpeechHoldRemaining = FMath::Max(0.0f, SpeechHoldRemaining - DeltaTime);
        ++DiagSpeechFrames;
    }
    ++DiagTotalFrames;

    const float ElapsedFraction = FMath::Clamp(Elapsed / StepDuration, 0.0f, 1.0f);

    // No loudness readings well after playback began means this platform is not feeding them. Pace on
    // the clip's length instead: evenly spread rather than speech-shaped, but still readable.
    if (!bEnvelopeReceived && Elapsed > 0.5f) {
        const int32 EvenTarget = ActiveExplainUI->GetCharCountForProgress(ElapsedFraction, WordGapWeighting);
        if (EvenTarget > RevealedChars) {
            RevealedChars = FMath::Min(EvenTarget, TotalRevealChars);
            ActiveExplainUI->SetRevealedCharCount(RevealedChars);
        }
        return;
    }

    // How much of this clip is speech is not knowable up front, so start from the assumption and hand
    // over to the measured figure across the opening quarter, by which point it has settled.
    const float MeasuredRatio = (Elapsed > KINDA_SMALL_NUMBER) ? (SpeechSeconds / Elapsed) : AssumedSpeechRatio;
    const float SpeechRatio = FMath::Lerp(AssumedSpeechRatio, MeasuredRatio, FMath::Clamp(ElapsedFraction * 4.0f, 0.0f, 1.0f));

    const float TotalSpeechSeconds = StepDuration * FMath::Max(SpeechRatio, KINDA_SMALL_NUMBER);
    float RevealFraction = FMath::Clamp(SpeechSeconds / TotalSpeechSeconds, 0.0f, 1.0f);

    // Pull towards the clip's own clock as it runs out, so the final letter lands with the final sound
    // even if the speech estimate drifted. Confined to the closing stretch: applied any earlier it
    // competes with the speech clock through the body of the sentence and visibly hurries the text.
    const float EndPull = FMath::SmoothStep(0.85f, 1.0f, ElapsedFraction);
    RevealFraction = FMath::Lerp(RevealFraction, ElapsedFraction, EndPull);

    const int32 TargetChars = ActiveExplainUI->GetCharCountForProgress(RevealFraction, WordGapWeighting);
    if (TargetChars > RevealedChars) {
        RevealedChars = FMath::Min(TargetChars, TotalRevealChars);
        ActiveExplainUI->SetRevealedCharCount(RevealedChars);
    }
}

void UAzr_Explain::HandleProceedClicked() {

    if (!bIsActive) return;

    // 1. Single Explain (No Output)
    if (CurrentStepType == EAzr_ExplainStepType::Single) {
        DisableExplain();
    }
    // 2. Start Step (Outputs 1)
    else if (CurrentStepType == EAzr_ExplainStepType::Start) {
        AZR_TRACE_EVENT("OnExplainPlusCompleted");
        OnExplainPlusCompleted.Broadcast(1);

        if (MiddleSteps.Num() > 0) {
            CurrentMiddleIndex = 0;
            LoadStep(MiddleSteps[CurrentMiddleIndex], EAzr_ExplainStepType::Middle);
        }
        else {
            LoadStep(EndStep, EAzr_ExplainStepType::End); // Safe fallback if no middle steps exist!
        }
    }
    // 3. Middle Steps (Outputs 2, 3, 4...)
    else if (CurrentStepType == EAzr_ExplainStepType::Middle) {
        AZR_TRACE_EVENT("OnExplainPlusCompleted");
        OnExplainPlusCompleted.Broadcast(2 + CurrentMiddleIndex);

        CurrentMiddleIndex++;
        if (CurrentMiddleIndex < MiddleSteps.Num()) {
            LoadStep(MiddleSteps[CurrentMiddleIndex], EAzr_ExplainStepType::Middle);
        }
        else {
            LoadStep(EndStep, EAzr_ExplainStepType::End);
        }
    }
    // 4. End Step (Outputs Final Count)
    else if (CurrentStepType == EAzr_ExplainStepType::End) {
        AZR_TRACE_EVENT("OnExplainPlusCompleted");
        OnExplainPlusCompleted.Broadcast(2 + MiddleSteps.Num());
        DisableExplain();
    }

    // Continue has just brought up the next step of the chain, so it speaks without another Play.
    // Confirm and a Single explain both end in DisableExplain, which leaves the component inactive.
    // Checked after the fact rather than per branch because a Blueprint bound to
    // OnExplainPlusCompleted may have disabled the component from inside the broadcast.
    if (bIsActive && bIsPlusMode && bAutoPlayNextStep && CurrentStepType != EAzr_ExplainStepType::Start) {
        if (UWorld* World = GetWorld()) {
            // The step has just come up showing Play; for the length of the pause that would be a button
            // the learner is not meant to press, so it shows as already playing instead.
            if (ActiveExplainUI) ActiveExplainUI->ShowAutoPlayPending();

            World->GetTimerManager().SetTimer(AutoPlayTimer, this, &UAzr_Explain::StartAutoPlay,
                FMath::Max(AutoPlayDelay, 0.1f), false);
        }
    }
}

void UAzr_Explain::StartAutoPlay() {
    // The learner may have pressed Play during the pause; the widget ignores a second start anyway.
    if (!bIsActive || bIsStepRunning || !ActiveExplainUI) {
        return;
    }

    // Through the widget rather than straight to HandlePlayAudioClicked, so the button locks and shows
    // the playing caption exactly as it does for a press.
    ActiveExplainUI->StartPlayback();
}

// --- VISUAL HELPERS ---

void UAzr_Explain::EnsureInitialized() {
    if (!GetOwner() || !GetOwner()->GetRootComponent()) return;

    if (StartAnchor->GetAttachParent() == nullptr) {
        StartAnchor->AttachToComponent(GetOwner()->GetRootComponent(), FAttachmentTransformRules::SnapToTargetNotIncludingScale);
        EndAnchor->AttachToComponent(GetOwner()->GetRootComponent(), FAttachmentTransformRules::SnapToTargetNotIncludingScale);
        TetherCable->AttachToComponent(StartAnchor, FAttachmentTransformRules::SnapToTargetNotIncludingScale);
    }
}

void UAzr_Explain::UpdatePointer(bool bIsActiveMode) {
    if (UAzr_Pointer* Pointer = FindPlayerPointer()) {
        if (bIsActiveMode) {
            USceneComponent* Target = nullptr;

            // --- THE FIX: ROUTE THE POINTER BASED ON THE CURRENT STEP'S ENUM ---
            if (CurrentActiveStep.PointerTarget == EAzr_PointerTarget::Widget && ActiveWidgetComp)
            {
                Target = ActiveWidgetComp;
            }
            else
            {
                Target = TargetMesh ? Cast<USceneComponent>(TargetMesh) : GetOwner()->GetRootComponent();
            }

            Pointer->EnablePointer_TargetComponent(Target);
        }
        else {
            Pointer->DisablePointer();
        }
    }
}

void UAzr_Explain::ToggleTether(bool bState) {
    if (!bState || !CurrentActiveStep.TetherSettings.bEnableTether) {
        StartAnchor->SetVisibility(false);
        EndAnchor->SetVisibility(false);
        TetherCable->SetVisibility(false);
        if (UWorld* World = GetWorld()) World->GetTimerManager().ClearTimer(TetherSettleTimer);

        // Every show below lays the cable out afresh and settles it hidden, so it can sleep on any hide,
        // between steps included.
        Azr::SleepTether(TetherCable);
        return;
    }

    USceneComponent* MeshTarget = TargetMesh ? Cast<USceneComponent>(TargetMesh) : GetOwner()->GetRootComponent();
    USceneComponent* WidgetTarget = ActiveWidgetComp;

    if (!MeshTarget || !WidgetTarget) return;

    // Falling back to the constructor's assets, so a step that was never seeded with them still draws
    // a tether. Content authored before middle steps were filled in keeps working without being
    // touched, which the editor-side fill alone would not manage.
    UStaticMesh* AnchorMesh = CurrentActiveStep.TetherSettings.AnchorMesh ? CurrentActiveStep.TetherSettings.AnchorMesh : DefaultAnchorMesh;
    if (AnchorMesh) {
        StartAnchor->SetStaticMesh(AnchorMesh);
        EndAnchor->SetStaticMesh(AnchorMesh);
    }

    StartAnchor->SetWorldScale3D(FVector(CurrentActiveStep.TetherSettings.AnchorScale));
    EndAnchor->SetWorldScale3D(FVector(CurrentActiveStep.TetherSettings.AnchorScale));

    UMaterialInterface* CableMaterial = CurrentActiveStep.TetherSettings.CableMaterial ? CurrentActiveStep.TetherSettings.CableMaterial : DefaultCableMaterial;
    if (CableMaterial) {
        TetherCable->SetMaterial(0, CableMaterial);
    }

    // Assign the Width
    TetherCable->CableWidth = CurrentActiveStep.TetherSettings.CableWidth;

    bool bStartCorrect = (StartAnchor->GetAttachParent() == MeshTarget);
    bool bEndCorrect = (EndAnchor->GetAttachParent() == WidgetTarget);

    if (!bStartCorrect || !bEndCorrect) {
        FVector StartPos = CalculateSurfaceAnchor(MeshTarget, CurrentActiveStep.TetherSettings.MeshAnchorPos, CurrentActiveStep.TetherSettings);
        FVector EndPos = CalculateSurfaceAnchor(WidgetTarget, CurrentActiveStep.TetherSettings.WidgetAnchorPos, CurrentActiveStep.TetherSettings);

        if (!bStartCorrect) StartAnchor->AttachToComponent(MeshTarget, FAttachmentTransformRules::KeepWorldTransform);
        if (!bEndCorrect) EndAnchor->AttachToComponent(WidgetTarget, FAttachmentTransformRules::KeepWorldTransform);

        StartAnchor->SetWorldLocation(StartPos);
        EndAnchor->SetWorldLocation(EndPos);
    }

    
    TetherCable->SetAttachEndToComponent(EndAnchor);
    TetherCable->SetRelativeLocation(FVector::ZeroVector);
    TetherCable->EndLocation = FVector::ZeroVector;

    // --- THE FIX: NUKE ALL COLLISION ---
    TetherCable->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    TetherCable->SetCollisionResponseToAllChannels(ECR_Ignore);
    TetherCable->bEnableCollision = false;

    // --- NEW: PERCENTAGE MATH & STIFF HANG ---
    float HangPercentage = CurrentActiveStep.TetherSettings.CableHang / 100.0f;
    float InitialDist = FVector::Dist(StartAnchor->GetComponentLocation(), EndAnchor->GetComponentLocation());

    if (HangPercentage <= 0.001f) {
        // 0% Hang = 1 Segment Straight Line
        TetherCable->NumSegments = 1;
        TetherCable->CableLength = InitialDist;
        TetherCable->CableGravityScale = 0.0f;
        TetherCable->bEnableStiffness = false;
    }
    else {
        // > 0% Hang = 20 Segments
        TetherCable->NumSegments = 20;

        // Calculate slack based on the percentage of the distance!
        float SlackAmount = InitialDist * HangPercentage;
        TetherCable->CableLength = InitialDist + SlackAmount;

        // Gentle gravity scaling based on percentage
        TetherCable->CableGravityScale = FMath::Clamp(HangPercentage * 0.5f, 0.01f, 0.5f);

        // --- THE STIFF HANG FIX ---
        // Force the cable to act like a solid bendable wire instead of a bouncy string
        TetherCable->bEnableStiffness = true;

        // Crank the solver to instantly resolve physics and kill momentum/wobble
        TetherCable->SolverIterations = 16;
    }

    // Turn on the Anchors immediately
    StartAnchor->SetVisibility(true);
    EndAnchor->SetVisibility(true);

    // --- THE FIX: THE INVISIBILITY CLOAK ---
    // Keep the cable hidden while the physics solver settles the initial teleport momentum
    TetherCable->SetVisibility(false);

    // Re-registers the cable, rather than RecreatePhysicsState, because the cable keeps no physics
    // state to recreate -- it simulates a particle array of its own in TickComponent, and that array is
    // both sized (NumSegments + 1) and laid out along the line between the anchors in OnRegister, and
    // nowhere else in the component.
    //
    // So the old call did nothing, and each step of an Explain+ chain inherited the previous step's
    // particles: settled at the previous step's mesh and widget, and counted for the previous step's
    // segment count, which the lines above have just changed between 1 and 20 whenever two steps
    // hang by different amounts. The solver then has to drag that stale, wrong-sized set across to
    // anchors that may be metres away, and with stiffness enabled it knots on the way instead of
    // falling straight -- the zig-zag.
    Azr::WakeTether(TetherCable);

    if (UWorld* World = GetWorld()) {
        World->GetTimerManager().SetTimer(TetherSettleTimer, FTimerDelegate::CreateWeakLambda(this, [this]() {
            // Only turn it on if the Explain UI is still active (prevents bugs if player closed it instantly)
            if (bIsActive && TetherCable) {
                TetherCable->SetVisibility(true);
            }
            }), 0.20f, false);
    }
}

#if WITH_EDITOR
void UAzr_Explain::GetTetherPreviews(TArray<FAzr_TetherPreview>& Out) {
    if (!GetOwner()) return;

    // Each step is drawn with its own anchors. In play, a step shown on the same mesh and widget as
    // the one before it keeps the earlier mesh-side anchor, because ToggleTether places both
    // anchors only when it has to re-parent one of them.
    auto AddPreview = [&](const FAzr_ExplainStep& Step, const FString& Label) {
        const FAzr_TetherConfig& Tether = Step.TetherSettings;
        if (!Tether.bEnableTether) return;

        // The choice LoadStep and ToggleTether make: the step's mesh, else the owner's root. A mesh name
        // that matches nothing is therefore not an error here -- play draws from the owner's root, so
        // the preview does too.
        USceneComponent* Mesh = FindStepMesh(Step);
        if (!Mesh) Mesh = GetOwner()->GetRootComponent();
        UWidgetComponent* Widget = FindWidgetByName(Step.WidgetName);

        FAzr_TetherPreview& Preview = Out.AddDefaulted_GetRef();
        Preview.Label = Label;
        Preview.CableHang = Tether.CableHang;

        if (!Mesh || !Widget) {
            Preview.Start = GetOwner()->GetActorLocation();
            Preview.Problem = !Mesh
                ? FString::Printf(TEXT("no mesh '%s'"), *Step.TargetMeshName.ToString())
                : FString::Printf(TEXT("no widget '%s'"), *Step.WidgetName.ToString());
            return;
        }

        // LoadStep shows nothing for a step, tether included, unless the widget component holds an
        // Explain widget. Like LoadStep, test the widget object when there is one (a construction
        // script may have set it with SetWidget); the editor need not have created it, so fall back
        // to the widget class.
        const UUserWidget* LiveWidget = Widget->GetUserWidgetObject();
        UClass* WidgetClass = Widget->GetWidgetClass();
        const bool bExplainWidget = LiveWidget
            ? LiveWidget->IsA<UAzr_ExplainWidget>()
            : (WidgetClass && WidgetClass->IsChildOf(UAzr_ExplainWidget::StaticClass()));
        if (!bExplainWidget) {
            Preview.Start = GetOwner()->GetActorLocation();
            Preview.Problem = FString::Printf(TEXT("widget '%s' is not an Explain widget"), *Step.WidgetName.ToString());
            return;
        }

        Preview.Start = CalculateSurfaceAnchor(Mesh, Tether.MeshAnchorPos, Tether);
        Preview.End = CalculateSurfaceAnchor(Widget, Tether.WidgetAnchorPos, Tether);
    };

    // Explain+ steps are numbered the way OnExplainPlusStarted and OnExplainPlusCompleted report them.
    TArray<TPair<const FAzr_ExplainStep*, FString>> Steps;
    Steps.Emplace(&SingleExplainStep, TEXT("Normal Explain"));
    Steps.Emplace(&StartStep, TEXT("Step 1"));
    for (int32 Index = 0; Index < MiddleSteps.Num(); ++Index) {
        Steps.Emplace(&MiddleSteps[Index], FString::Printf(TEXT("Step %d"), 2 + Index));
    }
    Steps.Emplace(&EndStep, FString::Printf(TEXT("Step %d"), 2 + MiddleSteps.Num()));

    // Only steps in use, meaning ones with text in any language or audio: Start and End Step are on
    // every component whether Explain Plus is used or not. A component with nothing written yet still
    // shows its Normal Explain tether, so a freshly added one can be placed.
    auto IsInUse = [](const FAzr_ExplainStep& Step) {
        return Step.AudioTrack || !Step.ExplainText.IsEmpty();
    };

    bool bAnyInUse = false;
    for (const TPair<const FAzr_ExplainStep*, FString>& Step : Steps) {
        if (!IsInUse(*Step.Key)) continue;
        AddPreview(*Step.Key, Step.Value);
        bAnyInUse = true;
    }
    if (!bAnyInUse) AddPreview(SingleExplainStep, Steps[0].Value);
}
#endif

void UAzr_Explain::ToggleHighlight(bool bState) {
    if (CurrentActiveStep.HighlightMode == EAzr_HighlightMode::None) return;

    TArray<UMeshComponent*> Meshes;
    if (CurrentActiveStep.HighlightMode == EAzr_HighlightMode::AllComponents) {
        AActor* SearchActor = CurrentActiveStep.ExternalTargetActor.IsValid() ? CurrentActiveStep.ExternalTargetActor.Get() : GetOwner();

        if (SearchActor) {
            SearchActor->GetComponents(Meshes);
        }
    }
    else if (TargetMesh) {
        Meshes.Add(Cast<UMeshComponent>(TargetMesh));
    }

    if (ActiveWidgetComp) {
        Meshes.AddUnique(ActiveWidgetComp);
    }

    for (UMeshComponent* Mesh : Meshes) {
        if (Mesh && Mesh != StartAnchor && Mesh != EndAnchor) {
            Azr::SetMeshHighlight(Mesh, bState, StencilID);
        }
    }
}

// --- MATH & UTILS ---

FVector UAzr_Explain::CalculateSurfaceAnchor(USceneComponent* Target, EAzr_TetherPos Pos, const FAzr_TetherConfig& Config) {
    if (!Target) return FVector::ZeroVector;

    if (UWidgetComponent* WidgetComp = Cast<UWidgetComponent>(Target)) {
        FVector2D DrawSize = WidgetComp->GetCurrentDrawSize();
        FVector Scale = WidgetComp->GetComponentScale();
        FVector2D Pivot = WidgetComp->GetPivot();

        float WorldHalfWidth = (DrawSize.X * 0.5f) * Scale.Y;
        float WorldHalfHeight = (DrawSize.Y * 0.5f) * Scale.Z;

        FVector Center = WidgetComp->GetComponentLocation();
        FVector RightVec = WidgetComp->GetRightVector();
        FVector UpVec = WidgetComp->GetUpVector();
        FVector ForwardVec = WidgetComp->GetForwardVector();

        float PivotShiftX = (0.5f - Pivot.X) * (DrawSize.X * Scale.Y);
        float PivotShiftY = (0.5f - Pivot.Y) * (DrawSize.Y * Scale.Z);
        FVector VisualCenter = Center + (RightVec * PivotShiftX) + (UpVec * PivotShiftY);

        switch (Pos) {
        case EAzr_TetherPos::Top: return VisualCenter + (UpVec * (WorldHalfHeight + Config.WidgetGap_Vertical));
        case EAzr_TetherPos::Bottom: return VisualCenter - (UpVec * (WorldHalfHeight + Config.WidgetGap_Vertical));
        case EAzr_TetherPos::Right: return VisualCenter + (RightVec * (WorldHalfWidth + Config.WidgetGap_Horizontal));
        case EAzr_TetherPos::Left: return VisualCenter - (RightVec * (WorldHalfWidth + Config.WidgetGap_Horizontal));
        case EAzr_TetherPos::Front: return VisualCenter + (ForwardVec * 1.0f);
        case EAzr_TetherPos::Back: return VisualCenter - (ForwardVec * 1.0f);
        default: return VisualCenter;
        }
    }

    FBoxSphereBounds LocalBounds = Target->CalcLocalBounds();
    FVector WorldCenter = Target->GetComponentTransform().TransformPosition(LocalBounds.Origin);
    FVector ForwardVec = Target->GetForwardVector();
    FVector RightVec = Target->GetRightVector();
    FVector UpVec = Target->GetUpVector();
    FVector Scale = Target->GetComponentScale();

    float WorldHalfDepth = LocalBounds.BoxExtent.X * FMath::Abs(Scale.X);
    float WorldHalfWidth = LocalBounds.BoxExtent.Y * FMath::Abs(Scale.Y);
    float WorldHalfHeight = LocalBounds.BoxExtent.Z * FMath::Abs(Scale.Z);

    FVector SurfacePush = FVector::ZeroVector;

    switch (Pos) {
    case EAzr_TetherPos::Top: SurfacePush = UpVec * (WorldHalfHeight + Config.MeshSurfaceOffset); break;
    case EAzr_TetherPos::Bottom: SurfacePush = -UpVec * (WorldHalfHeight + Config.MeshSurfaceOffset); break;
    case EAzr_TetherPos::Right: SurfacePush = RightVec * (WorldHalfWidth + Config.MeshSurfaceOffset); break;
    case EAzr_TetherPos::Left: SurfacePush = -RightVec * (WorldHalfWidth + Config.MeshSurfaceOffset); break;
    case EAzr_TetherPos::Front: SurfacePush = ForwardVec * (WorldHalfDepth + Config.MeshSurfaceOffset); break;
    case EAzr_TetherPos::Back: SurfacePush = -ForwardVec * (WorldHalfDepth + Config.MeshSurfaceOffset); break;
    default: break;
    }

    return WorldCenter + SurfacePush + (UpVec * Config.MeshOffset_Vertical) + (RightVec * Config.MeshOffset_Horizontal);
}

UPrimitiveComponent* UAzr_Explain::FindStepMesh(const FAzr_ExplainStep& Step) {
    if (Step.TargetMeshName.IsNone()) return nullptr;

    // THE FIX: Use .Get() to resolve the Soft Pointer safely
    AActor* SearchActor = Step.ExternalTargetActor.IsValid() ? Step.ExternalTargetActor.Get() : GetOwner();

    if (!SearchActor) return nullptr;

    return Azr::FindComponentByName<UPrimitiveComponent>(SearchActor, Step.TargetMeshName);
}

UWidgetComponent* UAzr_Explain::FindWidgetByName(FName Name) {
    if (Name.IsNone() || !GetOwner()) return nullptr;
    return Azr::FindComponentByName<UWidgetComponent>(GetOwner(), Name);
}

UAzr_Pointer* UAzr_Explain::FindPlayerPointer() const {
    if (APawn* PlayerPawn = UGameplayStatics::GetPlayerPawn(this, 0)) {
        return PlayerPawn->FindComponentByClass<UAzr_Pointer>();
    }
    return nullptr;
}