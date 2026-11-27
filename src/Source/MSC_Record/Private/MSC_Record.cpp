#include "MSC_RecordTypes.h"
#include "Modules/ModuleManager.h"

IMPLEMENT_MODULE(FDefaultModuleImpl, MSC_Record);

ABaseRecord::ABaseRecord()
{
    PrimaryActorTick.bCanEverTick = false;
}

bool ABaseRecord::StartCapture()
{
    bIsRecording = false;
    return false;
}

bool ABaseRecord::PauseCapture()
{
    bIsPaused = true;
    return false;
}

bool ABaseRecord::ResumeCapture()
{
    bIsPaused = false;
    return false;
}

bool ABaseRecord::FinishCapture()
{
    bIsRecording = false;
    bIsPaused = false;
    bIsExporting = false;
    return false;
}

FString ABaseRecord::GetFormattedFileName(bool WithFormat) const
{
    if (!WithFormat)
    {
        return RecordingSettings.FileName;
    }
    return RecordingSettings.FileName + TEXT(".mp4");
}

void ABaseRecord::GetIsExporting(bool& ReturnValue, float& Progress) const
{
    ReturnValue = bIsExporting;
    Progress = ExportProgress;
}

bool ABaseRecord::GetIsPaused() const
{
    return bIsPaused;
}

bool ABaseRecord::GetIsRecording() const
{
    return bIsRecording;
}

float ABaseRecord::GetTimeByFrameRate() const
{
    if (RecordingSettings.FrameRate.Numerator > 0)
    {
        return static_cast<float>(RecordingSettings.FrameRate.Denominator) / static_cast<float>(RecordingSettings.FrameRate.Numerator);
    }
    return 1.0f / 30.0f;
}

ACamera2D::ACamera2D()
{
    PreviewCam = CreateDefaultSubobject<UCameraComponent>(TEXT("Preview"));
    if (GetRootComponent())
    {
        PreviewCam->SetupAttachment(GetRootComponent());
    }
    if (GetCaptureComponent2D())
    {
        GetCaptureComponent2D()->bCaptureEveryFrame = false;
        GetCaptureComponent2D()->bCaptureOnMovement = false;
    }
}

ACamera360::ACamera360()
{
    if (GetCaptureComponentCube())
    {
        GetCaptureComponentCube()->bCaptureEveryFrame = false;
        GetCaptureComponentCube()->bCaptureOnMovement = false;
    }
}

ARecordCameraManager::ARecordCameraManager()
{
    BillboardRoot = CreateDefaultSubobject<UBillboardComponent>(TEXT("Billboard"));
    RootComponent = BillboardRoot;

    PreviewCam = CreateDefaultSubobject<UCameraComponent>(TEXT("Preview"));
    PreviewCam->SetupAttachment(RootComponent);

    PlaneViewMesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("Mesh"));
    PlaneViewMesh->SetupAttachment(RootComponent);

    Capture2DView = CreateDefaultSubobject<USceneCaptureComponent2D>(TEXT("Capture"));
    Capture2DView->SetupAttachment(RootComponent);
    Capture2DView->bCaptureEveryFrame = false;
    Capture2DView->bCaptureOnMovement = false;
}

void ARecordCameraManager::AddCamera()
{
}

bool ARecordCameraManager::CheckValidCam(TEnumAsByte<ECameraType> CamType)
{
    if (CamType == ECameraType::Camera2D)
    {
        return AllCam2D.IsValidIndex(CamID) && AllCam2D[CamID] != nullptr;
    }
    return AllCam360.IsValidIndex(CamID) && AllCam360[CamID] != nullptr;
}

USceneCaptureComponent2D* ARecordCameraManager::GetCam2DCaptureComp() const
{
    if (AllCam2D.IsValidIndex(CamID) && AllCam2D[CamID] && AllCam2D[CamID]->GetCaptureComponent2D())
    {
        return AllCam2D[CamID]->GetCaptureComponent2D();
    }
    return Capture2DView;
}

USceneCaptureComponentCube* ARecordCameraManager::GetCam360CaptureComp() const
{
    if (AllCam360.IsValidIndex(CamID) && AllCam360[CamID])
    {
        return AllCam360[CamID]->GetCaptureComponentCube();
    }
    return nullptr;
}

UTexture* ARecordCameraManager::GetCameraViewTexture() const
{
    if (ResultTexture)
    {
        return ResultTexture;
    }
    return RenderTarget2D;
}

UCameraComponent* ARecordCameraManager::GetPreviewCam() const
{
    if (AllCam2D.IsValidIndex(CamID) && AllCam2D[CamID] && AllCam2D[CamID]->PreviewCam)
    {
        return AllCam2D[CamID]->PreviewCam;
    }
    return PreviewCam;
}

void ARecordCameraManager::RemoveCamera()
{
}

bool ARecordCameraManager::SetCameraRecordingSettings(FRecordingSettings Settings, FCaptureResolution InResolution, TEnumAsByte<ECameraType> InCameraType, bool bInAudioByCam)
{
    RecordingSettings = Settings;
    Resolution = InResolution;
    SelectCam = InCameraType;
    bAudioByCamera = bInAudioByCam;
    return true;
}

void ARecordCameraManager::SetupRenderTarget()
{
}

void ARecordCameraManager::UpdatePreview()
{
}

ARecordActor::ARecordActor()
{
    Billboard = CreateDefaultSubobject<UBillboardComponent>(TEXT("Billboard"));
    RootComponent = Billboard;
}

ARecordViewportActor::ARecordViewportActor()
{
    Billboard = CreateDefaultSubobject<UBillboardComponent>(TEXT("Billboard"));
    RootComponent = Billboard;

    Capture = CreateDefaultSubobject<USceneCaptureComponent2D>(TEXT("Capture"));
    Capture->SetupAttachment(RootComponent);
    Capture->bCaptureEveryFrame = false;
    Capture->bCaptureOnMovement = false;
}
