

#pragma once

#include "CoreMinimal.h"
#include "Components/SceneComponent.h"
#include "Components/SphereComponent.h" 
#include "Azr_Types.h" 
#include "CableComponent.h"
#include "Azr_AttachTarget.generated.h"

UCLASS(ClassGroup = (AzurealXR), meta = (BlueprintSpawnableComponent))
class AZUREALXR_API UAzr_AttachTarget : public USceneComponent
{
	GENERATED_BODY()

public:
	UAzr_AttachTarget();

#if WITH_EDITOR
	/**
	 * The tether this socket would draw in play while its attach step is live and the slot is empty,
	 * resolved against the owner as it stands. Feeds the editor's tether preview and changes nothing.
	 */
	void GetTetherPreviews(TArray<FAzr_TetherPreview>& Out);
#endif

protected:
	virtual void BeginPlay() override;
	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;
	virtual void OnRegister() override;

#if WITH_EDITOR
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
#endif

public:
	// --- CONFIGURATION ---

	// REQUIRED: Defines which Actor class (logic) is allowed in this socket.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Azureal|Config")
	TSubclassOf<AActor> CompatibleClass;

	// OPTIONAL: If set, uses this specific mesh for the ghost. If empty, it copies the mesh from CompatibleClass.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Azureal|Config")
	UStaticMesh* CustomGhostMesh;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Azureal|Config")
	int32 AttachSequenceID = 1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Azureal|Config")
	float SnapRadius = 20.0f;

	/**
	 * Moves the attach zone (the Snap Radius sphere a held object has to enter) away from this
	 * component, in the component's own space. Only the zone moves: the object still seats, and the
	 * ghost still shows, at the component itself.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Azureal|Config", meta = (DisplayName = "Attach Zone Offset"))
	FVector AttachZoneOffset = FVector::ZeroVector;

	/** The attach zone itself, at Attach Zone Offset: where the pointer leads a held object. */
	UFUNCTION(BlueprintPure, Category = "Azureal|Logic")
	USceneComponent* GetAttachZone() const;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Azureal|Config")
	float MagnetSpeed = 10.0f;

	// Name of the widget component this socket's tether points at.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Azureal|Config")
	FName TargetWidgetName = "AttachWidget";

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Azureal|Config")
	FAzr_TetherConfig TetherSettings;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Azureal|Visuals", meta = (DisplayName = "Description"))
	FAzr_MultiLangText AttachDescription;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Azureal|Visuals")
	UMaterialInterface* GhostMaterial;

	// --- STATE ---
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Azureal|State")
	bool bIsFilled = false;

	// --- API ---
	UFUNCTION(BlueprintCallable, Category = "Azureal|Logic")
	void SetSlotFilled(bool bFilled);

	UFUNCTION(BlueprintCallable, Category = "Azureal|Logic")
	void SetGhostVisibility(bool bShouldBeVisible);

	// NEW: Called by Azr_Grab when the object is pulled out (Silent Detach)
	UFUNCTION(BlueprintCallable, Category = "Azureal|Logic")
	void NotifyObjectDetached();

	// Called by UAzr_Grab when the player lets go. Seats an object that was parked because it was
	// already inside this socket when grab-attach was enabled.
	void NotifyGrabReleased(AActor* ReleasedActor);

	void SetTetherAndWidgetVisibility(bool bShow);
	void UpdateTetherVisuals();

private:
	// --- COMPONENTS ---
	UPROPERTY()
	USphereComponent* TriggerSphere;

	UPROPERTY()
	TArray<UMeshComponent*> GhostMeshes;

	UPROPERTY()
	UStaticMeshComponent* StartAnchor;
	UPROPERTY()
	UStaticMeshComponent* EndAnchor;
	UPROPERTY()
	UCableComponent* TetherCable;

	UPROPERTY()
	USceneComponent* CurrentWidget;

	// OPTIMIZATION: Cache camera to avoid finding it every Tick
	UPROPERTY()
	APlayerCameraManager* CachedCameraManager;

	// --- INTERNAL STATE ---
	bool bForceShowTether = false;
	bool bRequestedVisibility = false;
	bool bHasTetherSettled = false;
	// The 0.2 s settle reveal, held so every hide can cancel it. Left running, it could show a
	// cable that had been put back to sleep since.
	FTimerHandle TetherSettleTimer;

	// Magnet Animation State
	bool bIsSnapping = false;

	// SAFETY: Use Weak Pointer to prevent crashes if actor is destroyed while snapping
	TWeakObjectPtr<AActor> SnappingActor;

	FVector SnapStartLoc;
	FQuat SnapStartRot;
	float SnapAlpha;

	// Helpers
	void GenerateGhostFromClass();
	USceneComponent* FindWidgetByName(FName Name);

	/** Sizes the attach zone to Snap Radius and places it at Attach Zone Offset. */
	void ApplyAttachZone();
	FVector CalculateSurfaceAnchor(USceneComponent* Target, EAzr_TetherPos Pos);

	// Overlap Event
	UFUNCTION()
	void OnTriggerOverlap(UPrimitiveComponent* OverlappedComp, AActor* OtherActor, UPrimitiveComponent* OtherComp, int32 OtherBodyIndex, bool bFromSweep, const FHitResult& SweepResult);

	UFUNCTION()
	void OnTriggerEndOverlap(UPrimitiveComponent* OverlappedComp, AActor* OtherActor, UPrimitiveComponent* OtherComp, int32 OtherBodyIndex);

	// Does the actual seating (detach from hand, parent to the socket, start the snap lerp).
	void PerformAttach(AActor* OtherActor, class UAzr_Grab* GrabComp);

	// Objects that were already inside the socket when grab-attach was enabled. They do NOT snap on
	// their own — they seat when the player releases them here, or resume normal auto-snap once they
	// have been carried out of range and back in.
	UPROPERTY()
	TSet<TObjectPtr<AActor>> ManualReleaseActors;
};