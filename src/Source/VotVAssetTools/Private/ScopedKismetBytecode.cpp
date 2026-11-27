#include "ScopedKismetBytecode.h"
#include "Containers/StringConv.h"
#include "Misc/Base64.h"
#include "Misc/Compression.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

FScopedKismetBytecode::FScopedKismetBytecode(const TSharedPtr<FJsonObject>& InDescriptor, FString& Error)
    : Descriptor(InDescriptor)
{
    if (!Descriptor.IsValid()) { bValid = false; Error = TEXT("Missing function descriptor."); return; }
    const TSharedPtr<FJsonObject>* Existing = nullptr;
    if (Descriptor->TryGetObjectField(TEXT("bytecode"), Existing)) return;
    const TSharedPtr<FJsonObject>* Packed = nullptr;
    if (!Descriptor->TryGetObjectField(TEXT("packedBytecode"), Packed)) return;
    FString Codec, Data;
    double ByteCount = 0, StatementCount = 0;
    if (!Packed || !Packed->IsValid() || !(*Packed)->TryGetStringField(TEXT("codec"), Codec) ||
        Codec != TEXT("zlib_utf8_json_v1") || !(*Packed)->TryGetStringField(TEXT("data"), Data) ||
        !(*Packed)->TryGetNumberField(TEXT("uncompressedBytes"), ByteCount) ||
        !(*Packed)->TryGetNumberField(TEXT("statementCount"), StatementCount) ||
        ByteCount < 2 || ByteCount > 512.0 * 1024.0 * 1024.0 || ByteCount != double(int32(ByteCount)))
    {
        bValid = false; Error = TEXT("Invalid lossless packed Kismet body header."); return;
    }
    TArray<uint8> Compressed, Utf8;
    Utf8.SetNumUninitialized(int32(ByteCount));
    if (!FBase64::Decode(Data, Compressed) || !FCompression::UncompressMemory(FName(TEXT("Zlib")),
        Utf8.GetData(), Utf8.Num(), Compressed.GetData(), Compressed.Num()))
    {
        bValid = false; Error = TEXT("Cannot decompress the exact Kismet body cache."); return;
    }
    const FUTF8ToTCHAR Text(reinterpret_cast<const ANSICHAR*>(Utf8.GetData()), Utf8.Num());
    TSharedPtr<FJsonObject> Bytecode;
    const TArray<TSharedPtr<FJsonValue>>* Statements = nullptr;
    if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(FString(Text.Length(), Text.Get())), Bytecode) ||
        !Bytecode.IsValid() || !Bytecode->TryGetArrayField(TEXT("statements"), Statements) || !Statements ||
        StatementCount != Statements->Num())
    {
        bValid = false; Error = TEXT("Packed Kismet body failed JSON/statement-count validation."); return;
    }
    Descriptor->SetObjectField(TEXT("bytecode"), Bytecode);
    bAddedBytecode = true;
}

FScopedKismetBytecode::~FScopedKismetBytecode()
{
    if (bAddedBytecode && Descriptor.IsValid()) Descriptor->RemoveField(TEXT("bytecode"));
}

FScopedEventKismetBytecode::FScopedEventKismetBytecode(const TArray<TSharedPtr<FJsonObject>>& Functions, FString& Error)
{
    for (const TSharedPtr<FJsonObject>& Function : Functions)
    {
        FString Kind;
        if (!Function.IsValid() || !Function->TryGetStringField(TEXT("functionKind"), Kind) ||
            (Kind != TEXT("ubergraph") && Kind != TEXT("ubergraph_entry_wrapper"))) continue;
        TUniquePtr<FScopedKismetBytecode> Body = MakeUnique<FScopedKismetBytecode>(Function, Error);
        if (!Body->IsValid()) { bValid = false; return; }
        Bodies.Add(MoveTemp(Body));
    }
}
