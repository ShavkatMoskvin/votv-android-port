#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"

// Lossless editor-cache payloads are materialized only while a consumer needs a body.
class FScopedKismetBytecode
{
public:
    FScopedKismetBytecode(const TSharedPtr<FJsonObject>& InDescriptor, FString& Error);
    ~FScopedKismetBytecode();
    bool IsValid() const { return bValid; }
    bool IsDeferred() const { return bAddedBytecode; }
private:
    TSharedPtr<FJsonObject> Descriptor;
    bool bValid = true;
    bool bAddedBytecode = false;
};

class FScopedEventKismetBytecode
{
public:
    FScopedEventKismetBytecode(const TArray<TSharedPtr<FJsonObject>>& Functions, FString& Error);
    bool IsValid() const { return bValid; }
private:
    TArray<TUniquePtr<FScopedKismetBytecode>> Bodies;
    bool bValid = true;
};
