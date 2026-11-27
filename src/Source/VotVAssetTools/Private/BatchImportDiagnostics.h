#pragma once

#include "CoreMinimal.h"

namespace VotVImportDiagnostics
{
    bool IsCollecting();
    void Add(const FString& Package, const FString& Stage, const FString& Message);
    void AddCurrent(const FString& Stage, const FString& Message);
    void Attempt(const FString& Package, const FString& Stage);
    bool HasErrors(const FString& Package);
    bool HasErrorsAtStage(const FString& Package, const FString& Stage);
    bool HasGraphErrors(const FString& Package);
    int32 ErrorCount();
    void Checkpoint();

    class FSession
    {
    public:
        explicit FSession(const FString& ReportPath);
        ~FSession();
        bool Finalize(bool bPassFinished);
    private:
        FString Path;
        bool bFinalized = false;
        bool bReportSaved = false;
    };

    class FScope
    {
    public:
        FScope(const FString& Package, const FString& Stage);
        ~FScope();
    private:
        FString PreviousPackage;
        FString PreviousStage;
    };
}
