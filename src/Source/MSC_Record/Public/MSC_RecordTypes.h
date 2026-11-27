#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "Engine/SceneCapture2D.h"
#include "Engine/SceneCaptureCube.h"
#include "Components/BillboardComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Components/SceneCaptureComponentCube.h"
#include "Camera/CameraComponent.h"
#include "Engine/Texture.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/TextureRenderTargetCube.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "MovieSceneCaptureSettings.h"
#include "Sound/SoundSubmix.h"
#include "MSC_RecordTypes.generated.h"

DECLARE_DYNAMIC_MULTICAST_DELEGATE(FOnExportFinished);

UENUM(BlueprintType)
enum EExportFormats
{
    MP4,
    AVI,
    WEBM
};

UENUM(BlueprintType)
enum ECompressSpeed
{
    Ultrafast,
    Veryfast,
    Fast,
    Medium,
    Slow,
    Slower,
    Veryslow
};

UENUM(BlueprintType)
enum ECameraType
{
    Camera2D,
    Camera360
};

UENUM(BlueprintType)
enum ECaptureSourceType
{
    FC_LDR_RGB,
    SC_HDR_RGB_SD_A,
    FC_HDR_SRGB_GAMUT,
    FC_TC_SRGB_GAMUT
};

USTRUCT(BlueprintType)
struct MSC_RECORD_API FRecordingSettings
{
    GENERATED_BODY()

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Recording")
    FString FileName;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Recording")
    FDirectoryPath OutputDirectory;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Recording")
    FFrameRate FrameRate = FFrameRate(30, 1);

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Recording")
    USoundSubmix* SubmixToRecord = nullptr;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Recording")
    bool bUseCompression = true;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Recording")
    float CompressionQuality = 75.0f;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Recording")
    int32 videoBitrate = 1000;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Recording")
    int32 audioBitrate = 32000;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Recording")
    int32 audioSampleRate = 16000;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Recording")
    TEnumAsByte<EExportFormats> OutputFormat = EExportFormats::MP4;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Recording")
    TEnumAsByte<ECompressSpeed> CompressionSpeed = ECompressSpeed::Fast;
};

UCLASS(BlueprintType, Blueprintable)
class MSC_RECORD_API ABaseRecord : public AActor
{
    GENERATED_BODY()

public:
    ABaseRecord();

    UPROPERTY(BlueprintAssignable, Category = "Recording")
    FOnExportFinished OnExportFinished;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Recording")
    FRecordingSettings RecordingSettings;

    UPROPERTY()
    bool bIsRecording = false;

    UPROPERTY()
    bool bIsPaused = false;

    UPROPERTY()
    bool bIsExporting = false;

    UPROPERTY()
    float ExportProgress = 0.0f;

    UFUNCTION(BlueprintCallable, Category = "Recording")
    virtual bool StartCapture();

    UFUNCTION(BlueprintCallable, Category = "Recording")
    virtual bool PauseCapture();

    UFUNCTION(BlueprintCallable, Category = "Recording")
    virtual bool ResumeCapture();

    UFUNCTION(BlueprintCallable, Category = "Recording")
    virtual bool FinishCapture();

    UFUNCTION(BlueprintPure, Category = "Recording")
    FString GetFormattedFileName(bool WithFormat) const;

    UFUNCTION(BlueprintPure, Category = "Recording")
    void GetIsExporting(bool& ReturnValue, float& Progress) const;

    UFUNCTION(BlueprintPure, Category = "Recording")
    bool GetIsPaused() const;

    UFUNCTION(BlueprintPure, Category = "Recording")
    bool GetIsRecording() const;

    UFUNCTION(BlueprintPure, Category = "Recording")
    float GetTimeByFrameRate() const;

    UFUNCTION(BlueprintImplementableEvent, Category = "Recording")
    void OnExportFinish();
};

UCLASS(BlueprintType, Blueprintable)
class MSC_RECORD_API ACamera2D : public ASceneCapture2D
{
    GENERATED_BODY()

public:
    ACamera2D();

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Instanced, Category = "Camera")
    UCameraComponent* PreviewCam = nullptr;
};

UCLASS(BlueprintType, Blueprintable)
class MSC_RECORD_API ACamera360 : public ASceneCaptureCube
{
    GENERATED_BODY()

public:
    ACamera360();
};

UCLASS(BlueprintType, Blueprintable)
class MSC_RECORD_API ARecordCameraManager : public ABaseRecord
{
    GENERATED_BODY()

public:
    ARecordCameraManager();

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Instanced, Category = "Components")
    UBillboardComponent* BillboardRoot = nullptr;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Instanced, Category = "Components")
    UCameraComponent* PreviewCam = nullptr;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Instanced, Category = "Components")
    UStaticMeshComponent* PlaneViewMesh = nullptr;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Instanced, Category = "Components")
    USceneCaptureComponent2D* Capture2DView = nullptr;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera")
    FCaptureResolution Resolution = FCaptureResolution(1280, 720);

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera")
    bool bUseHDR = false;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera")
    bool bAudioByCamera = false;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Camera")
    UTexture* ResultTexture = nullptr;

    UPROPERTY()
    UTextureRenderTarget2D* RenderTarget2D = nullptr;

    UPROPERTY()
    UTextureRenderTargetCube* RenderTarget360 = nullptr;

    UPROPERTY()
    UMaterialInstanceDynamic* PlaneDyMat = nullptr;

    UPROPERTY(EditAnywhere, Category = "Camera")
    UMaterialInterface* Flat360Material = nullptr;

    UPROPERTY()
    int32 FrameCount = 0;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera")
    TEnumAsByte<ECameraType> SelectCam = ECameraType::Camera2D;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera")
    TArray<ACamera2D*> AllCam2D;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera")
    TArray<ACamera360*> AllCam360;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera")
    int32 CamID = 0;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera")
    TEnumAsByte<ECaptureSourceType> CaptureSource = ECaptureSourceType::FC_LDR_RGB;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera")
    bool UseFixForLumen = false;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera")
    float FixLumenIntensity = 1.0f;

    UFUNCTION()
    void AddCamera();

    UFUNCTION()
    bool CheckValidCam(TEnumAsByte<ECameraType> CamType);

    UFUNCTION(BlueprintPure, Category = "Camera")
    USceneCaptureComponent2D* GetCam2DCaptureComp() const;

    UFUNCTION(BlueprintPure, Category = "Camera")
    USceneCaptureComponentCube* GetCam360CaptureComp() const;

    UFUNCTION(BlueprintPure, Category = "Camera")
    UTexture* GetCameraViewTexture() const;

    UFUNCTION(BlueprintPure, Category = "Camera")
    UCameraComponent* GetPreviewCam() const;

    UFUNCTION()
    void RemoveCamera();

    UFUNCTION(BlueprintCallable, Category = "Camera")
    bool SetCameraRecordingSettings(FRecordingSettings Settings, FCaptureResolution InResolution, TEnumAsByte<ECameraType> InCameraType, bool bInAudioByCam);

    UFUNCTION()
    void SetupRenderTarget();

    UFUNCTION(BlueprintCallable, Category = "Camera")
    void UpdatePreview();
};

UCLASS(BlueprintType, Blueprintable)
class MSC_RECORD_API ARecordActor : public ABaseRecord
{
    GENERATED_BODY()

public:
    ARecordActor();

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Instanced, Category = "Components")
    UBillboardComponent* Billboard = nullptr;
};

UCLASS(BlueprintType, Blueprintable)
class MSC_RECORD_API ARecordViewportActor : public ABaseRecord
{
    GENERATED_BODY()

public:
    ARecordViewportActor();

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Instanced, Category = "Components")
    UBillboardComponent* Billboard = nullptr;

    UPROPERTY(EditAnywhere, BlueprintReadOnly, Instanced, Category = "Components")
    USceneCaptureComponent2D* Capture = nullptr;
};
