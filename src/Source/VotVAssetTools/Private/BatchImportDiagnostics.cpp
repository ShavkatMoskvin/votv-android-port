#include "BatchImportDiagnostics.h"
#include "Dom/JsonObject.h"
#include "HAL/CriticalSection.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "Misc/OutputDevice.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonWriter.h"
#include "UObject/Package.h"

namespace VotVImportDiagnostics
{
    namespace
    {
        bool Active = false;
        FCriticalSection Mutex;
        FString CurrentPackage, CurrentStage;
        FString ActiveReportPath;
        TSet<FString> Seen, Attempted, FailedPackages;
        TArray<TSharedPtr<FJsonValue>> Rows;
        TSharedPtr<FJsonObject> Baseline;

        FString PackageKey(const FString& Path)
        {
            int32 Dot = INDEX_NONE;
            return Path.StartsWith(TEXT("/Game/")) && Path.FindChar(TEXT('.'), Dot) ? Path.Left(Dot) : Path;
        }

        class FLogCapture final : public FOutputDevice
        {
            void Serialize(const TCHAR* Text, ELogVerbosity::Type Verbosity, const FName&) override
            {
                if (!Active) return;
                const FString Message(Text);
                const bool UnsupportedWarning = Verbosity == ELogVerbosity::Warning &&
                    (Message.Contains(TEXT("Continuing.")) || Message.Contains(TEXT("Unsupported exact source property")));
                if (Verbosity == ELogVerbosity::Error || UnsupportedWarning)
                    Add(CurrentPackage, CurrentStage, Message);
            }
        } Capture;
    }

    bool IsCollecting() { return Active; }
    void Add(const FString& Package, const FString& Stage, const FString& Message)
    {
        if (!Active) return;
        FScopeLock Lock(&Mutex);
        const FString Key = Package + TEXT("|") + Stage + TEXT("|") + Message;
        if (Seen.Contains(Key)) return;
        Seen.Add(Key);
        FailedPackages.Add(PackageKey(Package));
        TSharedPtr<FJsonObject> Row = MakeShared<FJsonObject>();
        Row->SetStringField(TEXT("package"), Package);
        Row->SetStringField(TEXT("stage"), Stage);
        Row->SetStringField(TEXT("message"), Message.IsEmpty() ? TEXT("Operation failed without a detailed error") : Message);
        Rows.Add(MakeShared<FJsonValueObject>(Row));
    }
    void AddCurrent(const FString& Stage, const FString& Message)
    {
        Add(CurrentPackage, Stage, Message);
    }
    void Attempt(const FString& Package, const FString& Stage)
    {
        if (!Active) return;
        FScopeLock Lock(&Mutex);
        Attempted.Add(PackageKey(Package));
    }
    bool HasErrors(const FString& Package) { FScopeLock Lock(&Mutex); return FailedPackages.Contains(PackageKey(Package)); }
    bool HasErrorsAtStage(const FString& Package, const FString& Stage)
    {
        FScopeLock Lock(&Mutex);
        const FString Key = PackageKey(Package);
        for (const TSharedPtr<FJsonValue>& Value : Rows)
        {
            const TSharedPtr<FJsonObject> Row = Value->AsObject();
            if (PackageKey(Row->GetStringField(TEXT("package"))) != Key) continue;
            const FString RowStage = Row->GetStringField(TEXT("stage"));
            if (RowStage == Stage || RowStage.StartsWith(Stage + TEXT(":"))) return true;
        }
        return false;
    }
    int32 ErrorCount() { FScopeLock Lock(&Mutex); return Rows.Num(); }
    bool HasGraphErrors(const FString& Package)
    {
        for (const TCHAR* Stage : { TEXT("function_preflight"), TEXT("event_preflight"),
            TEXT("function_signatures"), TEXT("delegate_signatures"), TEXT("event_signatures"),
            TEXT("signature_map"), TEXT("body_emission"), TEXT("kismet"), TEXT("skeleton"), TEXT("compile") })
            if (HasErrorsAtStage(Package, Stage)) return true;
        return false;
    }

    FScope::FScope(const FString& Package, const FString& Stage)
        : PreviousPackage(CurrentPackage), PreviousStage(CurrentStage)
    {
        CurrentPackage = Package; CurrentStage = Stage; Attempt(Package, Stage);
    }
    FScope::~FScope() { CurrentPackage = PreviousPackage; CurrentStage = PreviousStage; }

    FSession::FSession(const FString& ReportPath) : Path(ReportPath)
    {
        Seen.Reset(); Attempted.Reset(); FailedPackages.Reset(); Rows.Reset();
        CurrentPackage = TEXT("startup"); CurrentStage = TEXT("load"); Active = true;
        ActiveReportPath = Path;
        Baseline.Reset();
        FString PreviousJson;
        TSharedPtr<FJsonObject> PreviousReport;
        if (FFileHelper::LoadFileToString(PreviousJson, *Path) &&
            FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(PreviousJson), PreviousReport) && PreviousReport.IsValid())
        {
            const TSharedPtr<FJsonObject>* PreviousRoots = nullptr;
            const TSharedPtr<FJsonObject>* PreviousBaseline = nullptr;
            if (PreviousReport->TryGetObjectField(TEXT("rootCauses"), PreviousRoots) &&
                (*PreviousRoots)->TryGetObjectField(TEXT("baseline"), PreviousBaseline)) Baseline = *PreviousBaseline;
        }
        if (GLog) GLog->AddOutputDevice(&Capture);
        Checkpoint();
    }
    static bool WriteReport(bool bPassFinished)
    {
        TSharedPtr<FJsonObject> Report = MakeShared<FJsonObject>();
        Report->SetStringField(TEXT("mode"), TEXT("continue_and_collect"));
        Report->SetBoolField(TEXT("passFinished"), bPassFinished);
        Report->SetBoolField(TEXT("complete"), bPassFinished && Rows.Num() == 0);
        Report->SetNumberField(TEXT("attemptedPackages"), Attempted.Num());
        Report->SetNumberField(TEXT("failedPackages"), FailedPackages.Num());
        Report->SetNumberField(TEXT("errorCount"), Rows.Num());
        Report->SetArrayField(TEXT("diagnostics"), Rows);
        TArray<TSharedPtr<FJsonValue>> Packages;
        for (const FString& Package : Attempted) Packages.Add(MakeShared<FJsonValueString>(Package));
        Report->SetArrayField(TEXT("packages"), Packages);
        if (Baseline.IsValid())
        {
            TSharedPtr<FJsonObject> Roots = MakeShared<FJsonObject>();
            Roots->SetObjectField(TEXT("baseline"), Baseline);
            Report->SetObjectField(TEXT("rootCauses"), Roots);
        }
        FString Json;
        if (!FJsonSerializer::Serialize(Report.ToSharedRef(), TJsonWriterFactory<>::Create(&Json))) return false;
        IFileManager::Get().MakeDirectory(*FPaths::GetPath(ActiveReportPath), true);
        const FString PendingPath = ActiveReportPath + TEXT(".pending");
        TUniquePtr<IFileHandle> Handle(FPlatformFileManager::Get().GetPlatformFile().OpenWrite(*PendingPath));
        FTCHARToUTF8 Utf8(*Json);
        const bool bWritten = Handle && Handle->Write(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length()) && Handle->Flush(true);
        Handle.Reset();
        if (!bWritten || !IFileManager::Get().Move(*ActiveReportPath, *PendingPath, true, false, false, true))
        {
            UE_LOG(LogTemp, Error, TEXT("Could not write batch diagnostics '%s'."), *ActiveReportPath);
            return false;
        }
        return true;
    }
    void Checkpoint()
    {
        if (Active) WriteReport(false);
    }
    bool FSession::Finalize(bool bPassFinished)
    {
        if (bFinalized) return bReportSaved;
        bFinalized = true;
        if (GLog) GLog->RemoveOutputDevice(&Capture);
        Active = false;
        bReportSaved = WriteReport(bPassFinished);
        UE_LOG(LogTemp, Display, TEXT("BATCH_DIAGNOSTICS_FINALIZED: packages=%d errors=%d passFinished=%d saved=%d report=%s"),
            Attempted.Num(), Rows.Num(), bPassFinished ? 1 : 0, bReportSaved ? 1 : 0, *Path);
        return bReportSaved;
    }
    FSession::~FSession() { Finalize(false); }
}
