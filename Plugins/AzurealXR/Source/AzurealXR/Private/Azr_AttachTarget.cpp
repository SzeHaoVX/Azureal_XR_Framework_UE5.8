

#include "Azr_AttachTarget.h"
#include "Components/StaticMeshComponent.h"
#include "GameFramework/Actor.h"
#include "Components/WidgetComponent.h"
#include "UObject/ConstructorHelpers.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Kismet/GameplayStatics.h"
#include "Kismet/KismetMathLibrary.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "Azr_Grab.h"
#include "Azr_ExplainWidget.h"
#include "Azr_ActionWidget.h"
#include "Azr_LabelWidget.h"
#include "TimerManager.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Camera/PlayerCameraManager.h"
#include "Materials/MaterialInterface.h"

UAzr_AttachTarget::UAzr_AttachTarget()
{
	PrimaryComponentTick.bCanEverTick = true;
	PrimaryComponentTick.bStartWithTickEnabled = false;

	AttachSequenceID = 1;
	bIsFilled = false;

	SnapRadius = 20.0f;
	MagnetSpeed = 10.0f;
	bForceShowTether = false;
	bRequestedVisibility = false;
	bIsSnapping = false;
	SnappingActor = nullptr;
	CachedCameraManager = nullptr;

	static ConstructorHelpers::FObjectFinder<UMaterialInterface> GhostMaterialAsset(TEXT("/AzurealXR/Interaction/Pointer/Pointer_M_Ghost_Blue"));
	if (GhostMaterialAsset.Succeeded()) GhostMaterial = GhostMaterialAsset.Object;

	TargetWidgetName = FName("AttachWidget");
	TetherSettings.WidgetGap_Vertical = 0.0f;
	TetherSettings.WidgetGap_Horizontal = 0.0f;
	TetherSettings.AnchorScale = 0.03f;
	TetherSettings.CableWidth = 35.0f;

	TriggerSphere = CreateDefaultSubobject<USphereComponent>(TEXT("TriggerSphere"));
	TriggerSphere->SetupAttachment(this);
	TriggerSphere->SetSphereRadius(SnapRadius);
	TriggerSphere->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	TriggerSphere->SetCollisionProfileName(FName("Azr_Collision"));
	TriggerSphere->SetGenerateOverlapEvents(true);

	StartAnchor = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("TetherStartAnchor"));
	StartAnchor->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	StartAnchor->SetCastShadow(false);
	StartAnchor->SetVisibility(false);

	EndAnchor = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("TetherEndAnchor"));
	EndAnchor->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	EndAnchor->SetCastShadow(false);
	EndAnchor->SetVisibility(false);

	TetherCable = CreateDefaultSubobject<UCableComponent>(TEXT("TetherCable"));
	TetherCable->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	TetherCable->SetVisibility(false);
	TetherCable->NumSegments = 20;
	TetherCable->SolverIterations = 4;
	TetherCable->CableLength = 0.0f;
	TetherCable->EndLocation = FVector::ZeroVector;
	TetherCable->CableWidth = TetherSettings.CableWidth;
	// Asleep until shown, see Azr::WakeTether. Auto-activation is off as well, because activating a
	// component switches its tick on whatever bStartWithTickEnabled says.
	TetherCable->PrimaryComponentTick.bStartWithTickEnabled = false;
	TetherCable->bAutoActivate = false;

	static ConstructorHelpers::FObjectFinder<UStaticMesh> SphereMesh(TEXT("/AzurealXR/Interaction/Cable_System/CableHead"));
	if (SphereMesh.Succeeded()) TetherSettings.AnchorMesh = SphereMesh.Object;

	static ConstructorHelpers::FObjectFinder<UMaterialInterface> CableMatAsset(TEXT("/AzurealXR/Interaction/Cable_System/M_Cable"));
	if (CableMatAsset.Succeeded()) TetherSettings.CableMaterial = CableMatAsset.Object;
}

void UAzr_AttachTarget::BeginPlay()
{
	Super::BeginPlay();

	CachedCameraManager = UGameplayStatics::GetPlayerCameraManager(this, 0);

	if (GetOwner())
	{
		StartAnchor->AttachToComponent(this, FAttachmentTransformRules::SnapToTargetNotIncludingScale);
		EndAnchor->AttachToComponent(this, FAttachmentTransformRules::SnapToTargetNotIncludingScale);
		TetherCable->AttachToComponent(StartAnchor, FAttachmentTransformRules::KeepRelativeTransform);

		if (TriggerSphere)
		{
			TriggerSphere->OnComponentBeginOverlap.AddDynamic(this, &UAzr_AttachTarget::OnTriggerOverlap);
			TriggerSphere->OnComponentEndOverlap.AddDynamic(this, &UAzr_AttachTarget::OnTriggerEndOverlap);
			TriggerSphere->AttachToComponent(this, FAttachmentTransformRules::SnapToTargetIncludingScale);
		}

		// The snap above zeroes the zone's placement, so it is put back after it.
		ApplyAttachZone();

		// The widget only shows the description, but a widget component's default UI collision blocks
		// the Visibility channel, which the desktop hand aims along. An object sitting inside the widget
		// could not be grabbed: the hand stopped on the widget's surface instead of reaching it.
		if (UPrimitiveComponent* Widget = Cast<UPrimitiveComponent>(FindWidgetByName(TargetWidgetName)))
		{
			Widget->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		}
	}

	StartAnchor->SetVisibility(false);
	EndAnchor->SetVisibility(false);
	TetherCable->SetVisibility(false);

	GenerateGhostFromClass();
	SetGhostVisibility(bRequestedVisibility);
	SetTetherAndWidgetVisibility(bForceShowTether);
}

void UAzr_AttachTarget::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

	AActor* CurrentActor = SnappingActor.Get();

	if (bIsSnapping && CurrentActor)
	{
		SnapAlpha += DeltaTime * MagnetSpeed;
		float Alpha = FMath::Clamp(SnapAlpha, 0.0f, 1.0f);

		FVector NewLoc = FMath::Lerp(SnapStartLoc, FVector::ZeroVector, Alpha);
		FQuat NewRot = FMath::Lerp(SnapStartRot, FQuat::Identity, Alpha);

		if (CurrentActor->GetRootComponent())
		{
			CurrentActor->SetActorRelativeLocation(NewLoc);
			CurrentActor->SetActorRelativeRotation(NewRot);
		}

		if (Alpha >= 1.0f)
		{
			bIsSnapping = false;
			CurrentActor->SetActorRelativeLocation(FVector::ZeroVector);
			CurrentActor->SetActorRelativeRotation(FQuat::Identity);
			SetSlotFilled(true);

			if (!CurrentWidget || !CurrentWidget->IsVisible())
			{
				SetComponentTickEnabled(false);
			}
		}
	}
	else if (bIsSnapping && !CurrentActor)
	{
		bIsSnapping = false;
		SetComponentTickEnabled(false);
	}

	if (CurrentWidget && CurrentWidget->IsVisible())
	{
		FVector TargetLoc = FVector::ZeroVector;

		if (CachedCameraManager)
		{
			TargetLoc = CachedCameraManager->GetCameraLocation();
		}
		else
		{
			if (APlayerCameraManager* CamManager = UGameplayStatics::GetPlayerCameraManager(this, 0))
			{
				TargetLoc = CamManager->GetCameraLocation();
				CachedCameraManager = CamManager;
			}
		}

		if (!TargetLoc.IsZero())
		{
			FVector StartLoc = CurrentWidget->GetComponentLocation();
			FRotator NewRot = UKismetMathLibrary::FindLookAtRotation(StartLoc, TargetLoc);
			CurrentWidget->SetWorldRotation(NewRot);
		}

		
		// --- FIX: Dynamically update the tether anchor every frame! ---
		// Bypasses the 1-frame Slate bug and allows the tether to adapt to dynamically resized UI
		if (EndAnchor && TetherSettings.bEnableTether && bForceShowTether)
		{
			FVector DynamicEndPos = CalculateSurfaceAnchor(CurrentWidget, TetherSettings.WidgetAnchorPos);
			EndAnchor->SetWorldLocation(DynamicEndPos);

			// --- RIGID OVERRIDE ---
			float ActualDistance = FVector::Dist(StartAnchor->GetComponentLocation(), DynamicEndPos);
			float Slack = TetherSettings.CableHang;

			if (Slack <= 0.1f)
			{
				TetherCable->CableLength = ActualDistance;
				TetherCable->CableGravityScale = 0.0f;
			}
			else
			{
				TetherCable->CableLength = ActualDistance + Slack;
				TetherCable->CableGravityScale = 1.0f;
			}

			// Flush physics momentum to kill wobble
			TetherCable->SetRelativeLocation(FVector::ZeroVector);
			TetherCable->EndLocation = FVector::ZeroVector;
		}
	}
}

void UAzr_AttachTarget::OnTriggerEndOverlap(UPrimitiveComponent* /*OverlappedComp*/, AActor* OtherActor, UPrimitiveComponent* /*OtherComp*/, int32 /*OtherBodyIndex*/)
{
	// Left the socket, so the next entry is a genuine carry-in and may snap on its own again.
	if (OtherActor)
	{
		ManualReleaseActors.Remove(OtherActor);
	}
}

void UAzr_AttachTarget::NotifyGrabReleased(AActor* ReleasedActor)
{
	if (bIsFilled || bIsSnapping || !ReleasedActor) return;

	// Only the objects parked by the rule below: they were already sitting in the socket when
	// grab-attach was enabled, so seating them takes a deliberate release.
	if (!ManualReleaseActors.Contains(ReleasedActor)) return;

	if (UAzr_Grab* GrabComp = ReleasedActor->FindComponentByClass<UAzr_Grab>())
	{
		ManualReleaseActors.Remove(ReleasedActor);
		PerformAttach(ReleasedActor, GrabComp);
	}
}

void UAzr_AttachTarget::OnTriggerOverlap(UPrimitiveComponent* OverlappedComp, AActor* OtherActor, UPrimitiveComponent* OtherComp, int32 OtherBodyIndex, bool bFromSweep, const FHitResult& SweepResult)
{
	if (bIsFilled || bIsSnapping) return;

	if (!CompatibleClass || !OtherActor->GetClass()->IsChildOf(CompatibleClass)) return;

	UAzr_Grab* GrabComp = OtherActor->FindComponentByClass<UAzr_Grab>();
	if (!GrabComp) return;

	// Only seat the object this socket is actually being asked for. The socket being armed at all
	// already implies a sequence match, but a socket armed by anything else (a Blueprint showing its
	// ghost, an earlier step that never disarmed) would otherwise swallow the wrong object.
	const int32 ActiveAttachRequest = GrabComp->GetActiveAttachID();
	if (ActiveAttachRequest > 0 && ActiveAttachRequest != AttachSequenceID) return;

	// An overlap with nothing holding the object means it was already sitting in the socket when
	// grab-attach was switched on — arming the sphere raises BeginOverlap by itself, and so does the
	// UpdateOverlaps() inside the grab's ApplyConfig. Snapping there would attach the object before
	// the trainee ever touched it. Park it instead: it now seats on a deliberate release, or resumes
	// snapping on its own once it has been carried out and back in.
	if (!GrabComp->IsHeld())
	{
		ManualReleaseActors.Add(OtherActor);
		return;
	}

	if (ManualReleaseActors.Contains(OtherActor)) return; // waiting for that deliberate release

	PerformAttach(OtherActor, GrabComp);
}

void UAzr_AttachTarget::PerformAttach(AActor* OtherActor, UAzr_Grab* GrabComp)
{
	if (!OtherActor || !GrabComp) return;

	GrabComp->ForceRelease();
	GrabComp->DisableGrabAttach();

	if (UPrimitiveComponent* RootPrim = Cast<UPrimitiveComponent>(OtherActor->GetRootComponent()))
	{
		RootPrim->SetSimulatePhysics(false);
	}

	OtherActor->AttachToComponent(this, FAttachmentTransformRules::KeepWorldTransform);
	GrabComp->NotifyAttached(AttachSequenceID, this);

	SnappingActor = OtherActor;
	if (AActor* CurrentActor = SnappingActor.Get())
	{
		if (CurrentActor->GetRootComponent())
		{
			SnapStartLoc = CurrentActor->GetRootComponent()->GetRelativeLocation();
			SnapStartRot = CurrentActor->GetRootComponent()->GetRelativeRotation().Quaternion();
		}
	}

	SnapAlpha = 0.0f;
	bIsSnapping = true;
	SetComponentTickEnabled(true);

	SetGhostVisibility(false);
	SetTetherAndWidgetVisibility(false);
}

void UAzr_AttachTarget::OnRegister()
{
	Super::OnRegister();

	// Here as well as in BeginPlay, so the zone shows where it will be in the Blueprint viewport.
	ApplyAttachZone();
#if WITH_EDITOR
	if (GetWorld() && !GetWorld()->IsGameWorld())
	{
		GenerateGhostFromClass();
		SetGhostVisibility(true);
	}
#endif
}

#if WITH_EDITOR
void UAzr_AttachTarget::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);
	if (IsGarbageCollecting()) return;

	ApplyAttachZone();

	GenerateGhostFromClass();
	if (GetWorld() && !GetWorld()->IsGameWorld()) SetGhostVisibility(true);
}
#endif

void UAzr_AttachTarget::SetTetherAndWidgetVisibility(bool bShow)
{
	bForceShowTether = bShow;
	if (USceneComponent* WidgetTarget = FindWidgetByName(TargetWidgetName))
	{
		WidgetTarget->SetVisibility(bShow);
		CurrentWidget = WidgetTarget;

		// --- NEW: INJECT DYNAMIC TEXT WHEN WAKING UP ---
		if (bShow)
		{
			if (UWidgetComponent* WidgetComp = Cast<UWidgetComponent>(WidgetTarget))
			{
				UUserWidget* UserUI = WidgetComp->GetUserWidgetObject();

				if (UAzr_ExplainWidget* ExplainUI = Cast<UAzr_ExplainWidget>(UserUI))
				{
					ExplainUI->SetExplainText(AttachDescription);
				}
				else if (UAzr_ActionWidget* ActionUI = Cast<UAzr_ActionWidget>(UserUI))
				{
					ActionUI->SetActionDescription(AttachDescription);
				}
				else if (UAzr_LabelWidget* LabelUI = Cast<UAzr_LabelWidget>(UserUI))
				{
					LabelUI->SetLabelText(AttachDescription);
				}
			}
		}
	}

	UpdateTetherVisuals();

	if (bShow)
	{
		SetComponentTickEnabled(true);
	}
	else if (!bIsSnapping)
	{
		SetComponentTickEnabled(false);
	}
}

// --- FIXED: Tether Drift Logic ---
void UAzr_AttachTarget::UpdateTetherVisuals()
{
	bool bShouldShow = TetherSettings.bEnableTether && !bIsFilled && bForceShowTether;

	if (!bShouldShow)
	{
		StartAnchor->SetVisibility(false);
		EndAnchor->SetVisibility(false);
		TetherCable->SetVisibility(false);
		if (UWorld* World = GetWorld()) World->GetTimerManager().ClearTimer(TetherSettleTimer);

		// The cable keeps running between pickups while the attach step is live (its ghost is up and the
		// slot is empty), so a re-grab shows it at once. Once the step is over it sleeps, and the next
		// show re-settles it from a fresh layout. Grab puts the ghost away from DisableGrab, and the slot
		// fills on attach, so both ends of a step come through here.
		if (!bRequestedVisibility || bIsFilled)
		{
			Azr::SleepTether(TetherCable);
			bHasTetherSettled = false;
		}
		return;
	}

	USceneComponent* WidgetTarget = FindWidgetByName(TargetWidgetName);
	if (!WidgetTarget) return;

	if (TetherSettings.AnchorMesh)
	{
		StartAnchor->SetStaticMesh(TetherSettings.AnchorMesh);
		EndAnchor->SetStaticMesh(TetherSettings.AnchorMesh);
	}
	StartAnchor->SetWorldScale3D(FVector(TetherSettings.AnchorScale));
	EndAnchor->SetWorldScale3D(FVector(TetherSettings.AnchorScale));

	if (TetherSettings.CableMaterial) TetherCable->SetMaterial(0, TetherSettings.CableMaterial);

	TetherCable->CableWidth = TetherSettings.CableWidth;
	TetherCable->CableLength = 0.0f;

	// --- DRIFT FIX: Lazy Attachment Check ---
	// If anchors are already attached to the correct components, DO NOT recalculate.
	bool bStartCorrect = (StartAnchor->GetAttachParent() == this);
	bool bEndCorrect = (EndAnchor->GetAttachParent() == WidgetTarget);

	if (!bStartCorrect || !bEndCorrect)
	{
		// 1. Calculate ideal World Positions
		FVector StartPos = CalculateSurfaceAnchor(this, TetherSettings.MeshAnchorPos);
		FVector EndPos = CalculateSurfaceAnchor(WidgetTarget, TetherSettings.WidgetAnchorPos);

		// 2. Re-Parent if needed (Mesh anchor attaches to 'this' component)
		if (!bStartCorrect) StartAnchor->AttachToComponent(this, FAttachmentTransformRules::KeepWorldTransform);
		if (!bEndCorrect) EndAnchor->AttachToComponent(WidgetTarget, FAttachmentTransformRules::KeepWorldTransform);

		// 3. Set Location
		StartAnchor->SetWorldLocation(StartPos);
		EndAnchor->SetWorldLocation(EndPos);
	}

	TetherCable->SetAttachEndToComponent(EndAnchor);
	TetherCable->SetRelativeLocation(FVector::ZeroVector);
	TetherCable->EndLocation = FVector::ZeroVector;

	// --- NUKE ALL COLLISION ---
	TetherCable->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	TetherCable->SetCollisionResponseToAllChannels(ECR_Ignore);
	TetherCable->bEnableCollision = false;

	// --- PERCENTAGE MATH & STIFF HANG ---
	float HangPercentage = TetherSettings.CableHang / 100.0f;
	float InitialDist = FVector::Dist(StartAnchor->GetComponentLocation(), EndAnchor->GetComponentLocation());

	if (HangPercentage <= 0.001f) {
		TetherCable->NumSegments = 1;
		TetherCable->CableLength = InitialDist;
		TetherCable->CableGravityScale = 0.0f;
		TetherCable->bEnableStiffness = false;
	}
	else {
		TetherCable->NumSegments = 20;
		float SlackAmount = InitialDist * HangPercentage;
		TetherCable->CableLength = InitialDist + SlackAmount;
		TetherCable->CableGravityScale = FMath::Clamp(HangPercentage * 0.5f, 0.01f, 0.5f);
		TetherCable->bEnableStiffness = true;
		TetherCable->SolverIterations = 16;
	}

	TetherCable->RecreatePhysicsState();

	StartAnchor->SetVisibility(true);
	EndAnchor->SetVisibility(true);

	// --- THE FIRST-TIME ONLY TIMER LOGIC ---
	if (!bHasTetherSettled)
	{
		bHasTetherSettled = true;
		TetherCable->SetVisibility(false);
		Azr::WakeTether(TetherCable);

		if (UWorld* World = GetWorld()) {
			World->GetTimerManager().SetTimer(TetherSettleTimer, FTimerDelegate::CreateWeakLambda(this, [this]() {
				// Only show if the slot hasn't been filled during this 0.2s window
				if (!bIsFilled && bForceShowTether && TetherCable) {
					TetherCable->SetVisibility(true);
				}
				}), 0.20f, false);
		}
	}
	else
	{
		TetherCable->SetVisibility(true);
	}
}

#if WITH_EDITOR
void UAzr_AttachTarget::GetTetherPreviews(TArray<FAzr_TetherPreview>& Out)
{
	if (!GetOwner()) return;

	// bIsFilled and the show request are play state, so only the setting that turns the tether off
	// counts here. What is left is the tether as it looks while the step is live and the slot empty.
	if (!TetherSettings.bEnableTether) return;

	USceneComponent* Widget = FindWidgetByName(TargetWidgetName);

	FAzr_TetherPreview& Preview = Out.AddDefaulted_GetRef();
	Preview.CableHang = TetherSettings.CableHang;

	if (!Widget)
	{
		// The socket rather than the owner: one actor often carries several sockets, and each should
		// show its own problem where its cable would start.
		Preview.Start = GetComponentLocation();
		Preview.Problem = FString::Printf(TEXT("no widget '%s'"), *TargetWidgetName.ToString());
		return;
	}

	// The mesh-side end is the socket itself, as in UpdateTetherVisuals, not a mesh.
	Preview.Start = CalculateSurfaceAnchor(this, TetherSettings.MeshAnchorPos);
	Preview.End = CalculateSurfaceAnchor(Widget, TetherSettings.WidgetAnchorPos);
}
#endif

// --- MASTERPIECE: Fully Upgraded Local Bounds Math ---
FVector UAzr_AttachTarget::CalculateSurfaceAnchor(USceneComponent* Target, EAzr_TetherPos Pos)
{
	if (!Target) return FVector::ZeroVector;

	if (UWidgetComponent* WidgetComp = Cast<UWidgetComponent>(Target))
	{
		// --- FIX: We now ask the engine for the ACTUAL drawn size ---
		FVector2D DrawSize = WidgetComp->GetCurrentDrawSize();
		FVector Scale = WidgetComp->GetComponentScale();
		FVector2D Pivot = WidgetComp->GetPivot();

		float WorldHalfWidth = (DrawSize.X * 0.5f) * Scale.Y;
		float WorldHalfHeight = (DrawSize.Y * 0.5f) * Scale.Z;

		FVector Center = WidgetComp->GetComponentLocation();
		FVector RightVec = WidgetComp->GetRightVector();
		FVector UpVec = WidgetComp->GetUpVector();
		FVector ForwardVec = WidgetComp->GetForwardVector();

		// Adjust for Pivot shift (Unreal Widgets pivot at 0.5, 0.5 usually)
		float PivotShiftX = (0.5f - Pivot.X) * (DrawSize.X * Scale.Y);
		float PivotShiftY = (0.5f - Pivot.Y) * (DrawSize.Y * Scale.Z);
		FVector VisualCenter = Center + (RightVec * PivotShiftX) + (UpVec * PivotShiftY);

		switch (Pos)
		{
		case EAzr_TetherPos::Top: return VisualCenter + (UpVec * (WorldHalfHeight + TetherSettings.WidgetGap_Vertical));
		case EAzr_TetherPos::Bottom: return VisualCenter - (UpVec * (WorldHalfHeight + TetherSettings.WidgetGap_Vertical));
		case EAzr_TetherPos::Right: return VisualCenter + (RightVec * (WorldHalfWidth + TetherSettings.WidgetGap_Horizontal));
		case EAzr_TetherPos::Left: return VisualCenter - (RightVec * (WorldHalfWidth + TetherSettings.WidgetGap_Horizontal));
		case EAzr_TetherPos::Front: return VisualCenter + (ForwardVec * 1.0f);
		case EAzr_TetherPos::Back: return VisualCenter - (ForwardVec * 1.0f);
		default: return VisualCenter;
		}
	}

	// --- MESH LOGIC (Compiler-Safe Local Bounds Math) ---
	FBoxSphereBounds LocalBounds = Target->CalcLocalBounds();
	FVector LocalCenter = LocalBounds.Origin;
	FVector LocalExtents = LocalBounds.BoxExtent;

	// Transform local center out to world space
	FVector WorldCenter = Target->GetComponentTransform().TransformPosition(LocalCenter);
	FVector ForwardVec = Target->GetForwardVector();
	FVector RightVec = Target->GetRightVector();
	FVector UpVec = Target->GetUpVector();
	FVector Scale = Target->GetComponentScale();

	// Multiply our local boundaries by the world scale
	float WorldHalfDepth = LocalExtents.X * FMath::Abs(Scale.X);
	float WorldHalfWidth = LocalExtents.Y * FMath::Abs(Scale.Y);
	float WorldHalfHeight = LocalExtents.Z * FMath::Abs(Scale.Z);

	FVector SurfacePush = FVector::ZeroVector;

	// Calculate which direction to push the anchor and apply the Surface Offset
	switch (Pos)
	{
	case EAzr_TetherPos::Top:
		SurfacePush = UpVec * (WorldHalfHeight + TetherSettings.MeshSurfaceOffset);
		break;
	case EAzr_TetherPos::Bottom:
		SurfacePush = -UpVec * (WorldHalfHeight + TetherSettings.MeshSurfaceOffset);
		break;
	case EAzr_TetherPos::Right:
		SurfacePush = RightVec * (WorldHalfWidth + TetherSettings.MeshSurfaceOffset);
		break;
	case EAzr_TetherPos::Left:
		SurfacePush = -RightVec * (WorldHalfWidth + TetherSettings.MeshSurfaceOffset);
		break;
	case EAzr_TetherPos::Front:
		SurfacePush = ForwardVec * (WorldHalfDepth + TetherSettings.MeshSurfaceOffset);
		break;
	case EAzr_TetherPos::Back:
		SurfacePush = -ForwardVec * (WorldHalfDepth + TetherSettings.MeshSurfaceOffset);
		break;
	case EAzr_TetherPos::Center:
	default:
		break;
	}

	// Finally, add the vertical and horizontal slide offsets 
	return WorldCenter + SurfacePush + (UpVec * TetherSettings.MeshOffset_Vertical) + (RightVec * TetherSettings.MeshOffset_Horizontal);
}

USceneComponent* UAzr_AttachTarget::GetAttachZone() const
{
	if (TriggerSphere) return TriggerSphere;
	return const_cast<UAzr_AttachTarget*>(this);
}

void UAzr_AttachTarget::ApplyAttachZone()
{
	if (!TriggerSphere) return;
	TriggerSphere->SetSphereRadius(SnapRadius);
	TriggerSphere->SetRelativeLocation(AttachZoneOffset);
}

USceneComponent* UAzr_AttachTarget::FindWidgetByName(FName Name)
{
	if (Name.IsNone()) return nullptr;
	if (!GetOwner()) return nullptr;

	return Azr::FindComponentByNameIf<USceneComponent>(GetOwner(), Name,
		[](USceneComponent* Comp) { return Comp->IsA(UWidgetComponent::StaticClass()); });
}

void UAzr_AttachTarget::GenerateGhostFromClass()
{
	if (!GetWorld() || IsGarbageCollecting()) return;

	// --- 1. CLEANUP ---
	for (int32 i = GhostMeshes.Num() - 1; i >= 0; i--)
	{
		if (GhostMeshes[i]) GhostMeshes[i]->DestroyComponent();
	}
	GhostMeshes.Empty();

	// --- 2a. STATIC MESH CLONER ---
	auto SpawnGhostMesh = [&](UStaticMesh* Mesh, FTransform RelativeTransform)
		{
			if (!Mesh) return;
			FString GhostName = FString::Printf(TEXT("Ghost_%s_%d"), *Mesh->GetName(), FMath::Rand());
			UStaticMeshComponent* NewGhost = NewObject<UStaticMeshComponent>(this, FName(*GhostName));

			if (NewGhost)
			{
				NewGhost->CreationMethod = EComponentCreationMethod::Instance;
				NewGhost->SetFlags(RF_Transient);
				NewGhost->RegisterComponent();
				NewGhost->AttachToComponent(this, FAttachmentTransformRules::SnapToTargetNotIncludingScale);
				NewGhost->SetRelativeTransform(RelativeTransform);
				NewGhost->SetStaticMesh(Mesh);

				if (GhostMaterial)
				{
					int32 NumMaterials = NewGhost->GetNumMaterials();
					for (int32 i = 0; i < NumMaterials; i++) NewGhost->SetMaterial(i, GhostMaterial);
				}

				NewGhost->SetCollisionEnabled(ECollisionEnabled::NoCollision);
				NewGhost->SetCastShadow(false);
				NewGhost->SetComponentTickEnabled(false);
				GhostMeshes.Add(NewGhost);
			}
		};

	// --- 2b. CABLE COMPONENT CLONER ---
	auto SpawnGhostCable = [&](UCableComponent* OriginalCable, FTransform RelativeTransform)
		{
			if (!OriginalCable) return;
			FString GhostName = FString::Printf(TEXT("GhostCable_%s_%d"), *OriginalCable->GetName(), FMath::Rand());
			UCableComponent* NewGhost = NewObject<UCableComponent>(this, FName(*GhostName));

			if (NewGhost)
			{
				NewGhost->CreationMethod = EComponentCreationMethod::Instance;
				NewGhost->SetFlags(RF_Transient);

				// Replicate the cable's physical profile exactly. This has to come before RegisterComponent:
				// OnRegister sizes the particle array from NumSegments, so a profile copied afterwards left a
				// cable of more than the default 10 segments simulating past the end of its own array.
				NewGhost->CableLength = OriginalCable->CableLength;
				NewGhost->NumSegments = OriginalCable->NumSegments;
				NewGhost->CableWidth = OriginalCable->CableWidth;
				NewGhost->EndLocation = OriginalCable->EndLocation;
				NewGhost->bEnableStiffness = OriginalCable->bEnableStiffness;
				NewGhost->SolverIterations = OriginalCable->SolverIterations;
				NewGhost->CableGravityScale = OriginalCable->CableGravityScale;

				NewGhost->RegisterComponent();
				NewGhost->AttachToComponent(this, FAttachmentTransformRules::SnapToTargetNotIncludingScale);
				NewGhost->SetRelativeTransform(RelativeTransform);

				if (GhostMaterial)
				{
					NewGhost->SetMaterial(0, GhostMaterial);
				}

				NewGhost->SetCollisionEnabled(ECollisionEnabled::NoCollision);
				NewGhost->SetCastShadow(false);
				GhostMeshes.Add(NewGhost);
			}
		};

	// --- 3. CUSTOM OVERRIDE CHECK ---
	if (CustomGhostMesh)
	{
		SpawnGhostMesh(CustomGhostMesh, FTransform::Identity);
		return;
	}

	if (!CompatibleClass) return;

	// --- 4. RECURSIVE BLUEPRINT (SCS) SCANNER ---
	TFunction<void(USCS_Node*, FTransform)> ProcessSCSNode;
	UBlueprintGeneratedClass* BPClass = Cast<UBlueprintGeneratedClass>(CompatibleClass);

	ProcessSCSNode = [&](USCS_Node* Node, FTransform ParentTransform)
		{
			if (!Node) return;
			FTransform CurrentTransform = ParentTransform;

			if (USceneComponent* Template = Cast<USceneComponent>(Node->GetActualComponentTemplate(BPClass)))
			{
				CurrentTransform = Template->GetRelativeTransform() * ParentTransform;

				// Ensure it's visible in-game and doesn't have the designer override tag
				if (Template->IsVisible() && !Template->bHiddenInGame && !Template->ComponentTags.Contains(FName("SkipGhost")))
				{
					if (UStaticMeshComponent* MeshTemplate = Cast<UStaticMeshComponent>(Template))
					{
						SpawnGhostMesh(MeshTemplate->GetStaticMesh(), CurrentTransform);
					}
					else if (UCableComponent* CableTemplate = Cast<UCableComponent>(Template))
					{
						SpawnGhostCable(CableTemplate, CurrentTransform);
					}
				}
			}

			// Dig deeper into nested children
			for (USCS_Node* ChildNode : Node->GetChildNodes())
			{
				ProcessSCSNode(ChildNode, CurrentTransform);
			}
		};

	// --- PATH A: PROCESS BLUEPRINT CLASSES ---
	if (BPClass)
	{
		if (USimpleConstructionScript* SCS = BPClass->SimpleConstructionScript)
		{
			for (USCS_Node* RootNode : SCS->GetRootNodes())
			{
				ProcessSCSNode(RootNode, FTransform::Identity);
			}
		}
	}

	// --- PATH B: PROCESS NATIVE C++ CLASSES ---
	AActor* CDO = Cast<AActor>(CompatibleClass->GetDefaultObject());
	if (CDO)
	{
		TArray<UActorComponent*> NativeComps;
		// Pull ALL Scene Components so we can catch both Meshes and Cables
		CDO->GetComponents(USceneComponent::StaticClass(), NativeComps);

		for (UActorComponent* Comp : NativeComps)
		{
			USceneComponent* Template = Cast<USceneComponent>(Comp);

			if (Template && Template->CreationMethod == EComponentCreationMethod::Native &&
				Template->IsVisible() && !Template->bHiddenInGame && !Template->ComponentTags.Contains(FName("SkipGhost")))
			{
				// Calculate absolute relative transform from root
				FTransform AccumulatedTransform = Template->GetRelativeTransform();
				USceneComponent* Parent = Template->GetAttachParent();

				while (Parent && Parent != CDO->GetRootComponent())
				{
					AccumulatedTransform = AccumulatedTransform * Parent->GetRelativeTransform();
					Parent = Parent->GetAttachParent();
				}

				if (UStaticMeshComponent* SMC = Cast<UStaticMeshComponent>(Template))
				{
					SpawnGhostMesh(SMC->GetStaticMesh(), AccumulatedTransform);
				}
				else if (UCableComponent* Cable = Cast<UCableComponent>(Template))
				{
					SpawnGhostCable(Cable, AccumulatedTransform);
				}
			}
		}
	}
}



void UAzr_AttachTarget::SetSlotFilled(bool bFilled)
{
	bIsFilled = bFilled;
	SetGhostVisibility(!bIsFilled);
	SetTetherAndWidgetVisibility(false);

	if (bFilled) {
		bHasTetherSettled = false;
	}
}

void UAzr_AttachTarget::SetGhostVisibility(bool bShouldBeVisible)
{
	bRequestedVisibility = bShouldBeVisible;
	bool bFinalState = bShouldBeVisible && !bIsFilled;

	if (bFinalState && GhostMeshes.Num() == 0) GenerateGhostFromClass();

	// --- THE FIX: Change UStaticMeshComponent to UMeshComponent ---
	for (UMeshComponent* Ghost : GhostMeshes)
	{
		if (Ghost) Ghost->SetVisibility(bFinalState);
	}

	if (TriggerSphere)
	{
		ECollisionEnabled::Type NewType = bFinalState ? ECollisionEnabled::QueryOnly : ECollisionEnabled::NoCollision;
		TriggerSphere->SetCollisionEnabled(NewType);
	}

	UpdateTetherVisuals();
}

void UAzr_AttachTarget::NotifyObjectDetached()
{
	bIsSnapping = false;
	SnappingActor = nullptr;
	bIsFilled = false;
	SetTetherAndWidgetVisibility(false);
}