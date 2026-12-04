#include "MobileDeviceDiagnostics.h"
#include "MobileGraphicsBudget.h"
#include "MobileLocalization.h"

#include "HAL/IConsoleManager.h"
#include "HAL/PlatformApplicationMisc.h"
#include "HAL/PlatformFilemanager.h"
#include "HAL/PlatformMemory.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformTime.h"
#include "Misc/CoreDelegates.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"
#include "RHI.h"

#if PLATFORM_ANDROID
#include "Android/AndroidJavaEnv.h"
#include <android/log.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <jni.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <ucontext.h>
#include <unistd.h>
extern FString GExternalFilePath;
#endif

namespace
{
FCriticalSection GDiagMutex;
FMobileDeviceHardwareInfo GHardwareInfo;
TArray<FString> GEventRing;
constexpr int32 MaxDiagEvents = 28;
FString GCurrentMapName(TEXT("Boot"));
double GSessionStartSec = 0.0;
double GLastSessionFlushSec = -100.0;
uint64 GTrackedPeakRssMiB = 0;
uint64 GTrackedMinAvailMiB = 0;
int32 GMemoryWarningCount = 0;
bool GCleanExitMarked = false;
FDelegateHandle GSystemErrorHandle;
FDelegateHandle GShutdownAfterErrorHandle;

#if PLATFORM_ANDROID
char GEarlyBootPathUtf8[512] = {};
char GNativeCrashPathUtf8[512] = {};
volatile const char* GLastEarlyBootStage = "BOOT_INIT";
struct sigaction GPrevCrashActions[32] = {};
volatile sig_atomic_t GHandlingNativeCrash = 0;
bool GbCrashHandlerInstalled = false;

size_t SafeAppendStr(char* Dst, size_t Pos, size_t Cap, const char* Src)
{
	if (!Src) { Src = "?"; }
	while (*Src && Pos + 1 < Cap)
	{
		Dst[Pos++] = *Src++;
	}
	Dst[Pos] = '\0';
	return Pos;
}

size_t SafeAppendUInt(char* Dst, size_t Pos, size_t Cap, uint64 Val)
{
	char Tmp[24];
	int32 Len = 0;
	if (Val == 0)
	{
		Tmp[Len++] = '0';
	}
	else
	{
		while (Val > 0 && Len < 23)
		{
			Tmp[Len++] = static_cast<char>('0' + (Val % 10ULL));
			Val /= 10ULL;
		}
	}
	while (Len > 0 && Pos + 1 < Cap)
	{
		Dst[Pos++] = Tmp[--Len];
	}
	Dst[Pos] = '\0';
	return Pos;
}

size_t SafeAppendHex(char* Dst, size_t Pos, size_t Cap, uint64 Val)
{
	static const char Hex[] = "0123456789abcdef";
	Pos = SafeAppendStr(Dst, Pos, Cap, "0x");
	bool bStarted = false;
	for (int32 Shift = 60; Shift >= 0; Shift -= 4)
	{
		const uint32 Nib = static_cast<uint32>((Val >> Shift) & 0xFULL);
		if (Nib != 0 || bStarted || Shift == 0)
		{
			bStarted = true;
			if (Pos + 1 < Cap) { Dst[Pos++] = Hex[Nib]; }
		}
	}
	Dst[Pos] = '\0';
	return Pos;
}

void MobileNativeCrashSignalHandler(int Sig, siginfo_t* Info, void* RawCtx)
{
	if (GHandlingNativeCrash == 0)
	{
		GHandlingNativeCrash = 1;
		if (GNativeCrashPathUtf8[0] != '\0')
		{
			uintptr_t Pc = 0;
			uintptr_t Lr = 0;
#if PLATFORM_ANDROID_ARM64
			if (RawCtx)
			{
				const auto& M = static_cast<const ucontext_t*>(RawCtx)->uc_mcontext;
				Pc = static_cast<uintptr_t>(M.pc);
				Lr = static_cast<uintptr_t>(M.regs[30]);
			}
#endif
			uintptr_t FaultAddr = Info ? reinterpret_cast<uintptr_t>(Info->si_addr) : 0;
			Dl_info DlInfo = {};
			bool bHaveSym = (Pc != 0) && (::dladdr(reinterpret_cast<const void*>(Pc), &DlInfo) != 0);
			const uintptr_t Base = bHaveSym ? reinterpret_cast<uintptr_t>(DlInfo.dli_fbase) : 0;
			const uintptr_t Off = (bHaveSym && Pc >= Base) ? (Pc - Base) : 0;

			char Buf[1024];
			size_t Pos = 0;
			Pos = SafeAppendStr(Buf, Pos, sizeof(Buf), "SIGNAL=");
			Pos = SafeAppendUInt(Buf, Pos, sizeof(Buf), static_cast<uint64>(Sig > 0 ? Sig : 0));
			Pos = SafeAppendStr(Buf, Pos, sizeof(Buf), "\nSTAGE=");
			Pos = SafeAppendStr(Buf, Pos, sizeof(Buf), const_cast<const char*>(GLastEarlyBootStage));
			Pos = SafeAppendStr(Buf, Pos, sizeof(Buf), "\nFAULT_ADDR=");
			Pos = SafeAppendHex(Buf, Pos, sizeof(Buf), static_cast<uint64>(FaultAddr));
			Pos = SafeAppendStr(Buf, Pos, sizeof(Buf), "\nPC=");
			Pos = SafeAppendHex(Buf, Pos, sizeof(Buf), static_cast<uint64>(Pc));
			Pos = SafeAppendStr(Buf, Pos, sizeof(Buf), "\nLR=");
			Pos = SafeAppendHex(Buf, Pos, sizeof(Buf), static_cast<uint64>(Lr));
			Pos = SafeAppendStr(Buf, Pos, sizeof(Buf), "\nMODULE=");
			Pos = SafeAppendStr(Buf, Pos, sizeof(Buf), (bHaveSym && DlInfo.dli_fname) ? DlInfo.dli_fname : "unknown");
			Pos = SafeAppendStr(Buf, Pos, sizeof(Buf), "\nOFFSET=");
			Pos = SafeAppendHex(Buf, Pos, sizeof(Buf), static_cast<uint64>(Off));
			Pos = SafeAppendStr(Buf, Pos, sizeof(Buf), "\nSYMBOL=");
			Pos = SafeAppendStr(Buf, Pos, sizeof(Buf), (bHaveSym && DlInfo.dli_sname) ? DlInfo.dli_sname : "unknown");
			Pos = SafeAppendStr(Buf, Pos, sizeof(Buf), "\n");

			const int Fd = ::open(GNativeCrashPathUtf8, O_CREAT | O_WRONLY | O_TRUNC, 0600);
			if (Fd >= 0)
			{
				(void)::write(Fd, Buf, Pos);
				::close(Fd);
			}
		}
	}

	if (Sig > 0 && Sig < 32)
	{
		struct sigaction Prev = GPrevCrashActions[Sig];
		::sigaction(Sig, &Prev, nullptr);
		if ((Prev.sa_flags & SA_SIGINFO) && Prev.sa_sigaction &&
			Prev.sa_sigaction != &MobileNativeCrashSignalHandler)
		{
			Prev.sa_sigaction(Sig, Info, RawCtx);
			return;
		}
		if (Prev.sa_handler != SIG_DFL && Prev.sa_handler != SIG_IGN && Prev.sa_handler != nullptr)
		{
			Prev.sa_handler(Sig);
			return;
		}
	}
	::raise(Sig);
}

void InitEarlyPathsAndCrashHandlerLocked()
{
	if (GEarlyBootPathUtf8[0] == '\0')
	{
		FString SavedDir;
		if (!GExternalFilePath.IsEmpty())
		{
			SavedDir = FPaths::Combine(GExternalFilePath, TEXT("UE4Game/VotV/VotV/Saved"));
		}
		else
		{
			SavedDir = FPaths::ProjectSavedDir();
			if (!SavedDir.IsEmpty() && !SavedDir.StartsWith(TEXT("/")))
			{
				SavedDir = FPlatformFileManager::Get().GetPlatformFile().ConvertToAbsolutePathForExternalAppForWrite(*SavedDir);
			}
		}
		if (!SavedDir.IsEmpty() && SavedDir.StartsWith(TEXT("/")))
		{
			IPlatformFile& Files = FPlatformFileManager::Get().GetPlatformFile();
			Files.CreateDirectoryTree(*SavedDir);
			const FString EarlyPath = FPaths::Combine(SavedDir, TEXT("VotV_EarlyBoot.txt"));
			const FString CrashPath = FPaths::Combine(SavedDir, TEXT("VotV_NativeCrash.txt"));
			const FTCHARToUTF8 EarlyUtf8(*EarlyPath);
			const FTCHARToUTF8 CrashUtf8(*CrashPath);
			::strncpy(GEarlyBootPathUtf8, EarlyUtf8.Get(), sizeof(GEarlyBootPathUtf8) - 1);
			::strncpy(GNativeCrashPathUtf8, CrashUtf8.Get(), sizeof(GNativeCrashPathUtf8) - 1);
		}
	}

	if (!GbCrashHandlerInstalled && GNativeCrashPathUtf8[0] != '\0')
	{
		const int TargetSigs[] = { SIGSEGV, SIGABRT, SIGBUS, SIGFPE, SIGILL };
		for (int Sig : TargetSigs)
		{
			if (Sig > 0 && Sig < 32)
			{
				struct sigaction Act = {};
				Act.sa_sigaction = &MobileNativeCrashSignalHandler;
				Act.sa_flags = SA_SIGINFO | SA_RESETHAND;
				::sigemptyset(&Act.sa_mask);
				::sigaction(Sig, &Act, &GPrevCrashActions[Sig]);
			}
		}
		GbCrashHandlerInstalled = true;
	}
}
#endif

struct FProcMemSnapshot
{
	uint64 MemTotalKiB = 0;
	uint64 MemAvailKiB = 0;
	uint64 SwapTotalKiB = 0;
	uint64 SwapFreeKiB = 0;
};

FProcMemSnapshot ReadProcMemInfo()
{
	FProcMemSnapshot Snap;
#if PLATFORM_ANDROID
	if (FILE* F = ::fopen("/proc/meminfo", "r"))
	{
		char Line[160] = {};
		while (::fgets(Line, sizeof(Line), F))
		{
			unsigned long long Val = 0;
			if (::sscanf(Line, "MemTotal: %llu kB", &Val) == 1) { Snap.MemTotalKiB = Val; }
			else if (::sscanf(Line, "MemAvailable: %llu kB", &Val) == 1) { Snap.MemAvailKiB = Val; }
			else if (::sscanf(Line, "SwapTotal: %llu kB", &Val) == 1) { Snap.SwapTotalKiB = Val; }
			else if (::sscanf(Line, "SwapFree: %llu kB", &Val) == 1) { Snap.SwapFreeKiB = Val; }
		}
		::fclose(F);
	}
#endif
	if (Snap.MemTotalKiB == 0)
	{
		Snap.MemTotalKiB = FPlatformMemory::GetConstants().TotalPhysical / 1024ULL;
	}
	if (Snap.MemAvailKiB == 0)
	{
		Snap.MemAvailKiB = FPlatformMemory::GetStats().AvailablePhysical / 1024ULL;
	}
	return Snap;
}

int32 ClassifyRamTier(uint64 TotalRamMiB)
{
	// 4-6 GB devices report ~3600-5850 MiB MemTotal; 8 GB report ~7000-7700 MiB; 12+ GB report >= 10500 MiB.
	if (TotalRamMiB > 0 && TotalRamMiB <= 6400ULL) { return 0; }
	if (TotalRamMiB <= 9400ULL) { return 1; }
	return 2;
}

int32 ParseFirstNumberAfter(const FString& Lower, const TCHAR* Token)
{
	const int32 Pos = Lower.Find(Token);
	if (Pos == INDEX_NONE) { return -1; }
	int32 Idx = Pos + FCString::Strlen(Token);
	while (Idx < Lower.Len() && !FChar::IsDigit(Lower[Idx])) { ++Idx; }
	int32 Val = 0;
	bool bFound = false;
	while (Idx < Lower.Len() && FChar::IsDigit(Lower[Idx]))
	{
		Val = Val * 10 + (Lower[Idx] - TCHAR('0'));
		bFound = true;
		++Idx;
	}
	return bFound ? Val : -1;
}

int32 ClassifyGpuTier(const FString& RawGpu)
{
	const FString Lower = RawGpu.ToLower();
	if (Lower.IsEmpty()) { return 1; }
	if (Lower.Contains(TEXT("adreno")))
	{
		const int32 Num = ParseFirstNumberAfter(Lower, TEXT("adreno"));
		if (Num >= 730 || Num == 660 || Num == 650 || Num == 680 || Num == 690 || (Num >= 800 && Num < 900)) { return 2; }
		if (Num >= 630 || Num == 710 || Num == 720 || Num == 725 || Num == 640 || Num == 642 || Num == 644) { return 1; }
		if (Num > 0) { return 0; }
	}
	if (Lower.Contains(TEXT("immortalis")) || Lower.Contains(TEXT("xclipse 9")))
	{
		return 2;
	}
	if (Lower.Contains(TEXT("mali-g")))
	{
		const int32 Num = ParseFirstNumberAfter(Lower, TEXT("mali-g"));
		if (Num >= 710 || Num == 78 || Num == 77) { return 2; }
		if (Num >= 610 || Num == 76 || Num == 68) { return 1; }
		if (Num > 0) { return 0; }
	}
	if (Lower.Contains(TEXT("powervr")) || Lower.Contains(TEXT("mali-t")))
	{
		return 0;
	}
	return 1;
}

#if PLATFORM_ANDROID
FString CallJavaStringMethod(const char* MethodName)
{
	FString Out;
	if (JNIEnv* Env = AndroidJavaEnv::GetJavaEnv())
	{
		jobject Activity = AndroidJavaEnv::GetGameActivityThis();
		if (Activity)
		{
			jclass Cls = Env->GetObjectClass(Activity);
			if (Cls)
			{
				jmethodID Method = Env->GetMethodID(Cls, MethodName, "()Ljava/lang/String;");
				if (Method)
				{
					jstring JRes = static_cast<jstring>(Env->CallObjectMethod(Activity, Method));
					if (JRes)
					{
						const char* Utf = Env->GetStringUTFChars(JRes, nullptr);
						if (Utf)
						{
							Out = UTF8_TO_TCHAR(Utf);
							Env->ReleaseStringUTFChars(JRes, Utf);
						}
						Env->DeleteLocalRef(JRes);
					}
				}
				if (Env->ExceptionCheck()) { Env->ExceptionClear(); }
				Env->DeleteLocalRef(Cls);
			}
		}
	}
	return Out;
}

void CallJavaShareReport(const FString& ReportText, const FString& Subject)
{
	if (JNIEnv* Env = AndroidJavaEnv::GetJavaEnv())
	{
		jobject Activity = AndroidJavaEnv::GetGameActivityThis();
		if (Activity)
		{
			jclass Cls = Env->GetObjectClass(Activity);
			if (Cls)
			{
				jmethodID Method = Env->GetMethodID(Cls, "votvShareDiagnosticsReport", "(Ljava/lang/String;Ljava/lang/String;)V");
				if (Method)
				{
					jstring JText = Env->NewStringUTF(TCHAR_TO_UTF8(*ReportText));
					jstring JSubj = Env->NewStringUTF(TCHAR_TO_UTF8(*Subject));
					if (JText && JSubj)
					{
						Env->CallVoidMethod(Activity, Method, JText, JSubj);
					}
					if (JText) { Env->DeleteLocalRef(JText); }
					if (JSubj) { Env->DeleteLocalRef(JSubj); }
				}
				if (Env->ExceptionCheck()) { Env->ExceptionClear(); }
				Env->DeleteLocalRef(Cls);
			}
		}
	}
}
#endif

FString GetSessionDiagPath()
{
	return FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("VotV_SessionDiag.txt"));
}

FString GetLastCrashReportPath()
{
	return FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("VotV_LastCrashReport.txt"));
}

FString GetExportedDiagPath()
{
	return FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("VotV_DiagReport.txt"));
}

bool IsAbnormalExitReason(const FString& ExitReason)
{
	return ExitReason.Contains(TEXT("LOW_MEMORY")) ||
		ExitReason.Contains(TEXT("CRASH")) ||
		ExitReason.Contains(TEXT("ANR")) ||
		ExitReason.Contains(TEXT("SIGNALED")) ||
		ExitReason.Contains(TEXT("EXCESSIVE_RESOURCE"));
}

void UpdateTrackedMemoryStatsLocked(const FProcMemSnapshot& Mem, uint64& OutRssMiB, uint64& OutPeakMiB, uint64& OutAvailMiB, uint64& OutSwapFreeMiB)
{
	const FPlatformMemoryStats Stats = FPlatformMemory::GetStats();
	OutRssMiB = Stats.UsedPhysical / (1024ULL * 1024ULL);
	OutPeakMiB = FMath::Max<uint64>(Stats.PeakUsedPhysical / (1024ULL * 1024ULL), OutRssMiB);
	OutAvailMiB = Mem.MemAvailKiB / 1024ULL;
	OutSwapFreeMiB = Mem.SwapFreeKiB / 1024ULL;
	GTrackedPeakRssMiB = FMath::Max(GTrackedPeakRssMiB, OutPeakMiB);
	if (OutAvailMiB > 0 && (GTrackedMinAvailMiB == 0 || OutAvailMiB < GTrackedMinAvailMiB))
	{
		GTrackedMinAvailMiB = OutAvailMiB;
	}
}

void AppendEventLocked(const TCHAR* EventTag, const FString& Details)
{
	const double Elapsed = FMath::Max(0.0, FPlatformTime::Seconds() - GSessionStartSec);
	const FPlatformMemoryStats Stats = FPlatformMemory::GetStats();
	const uint64 RssMiB = Stats.UsedPhysical / (1024ULL * 1024ULL);
	const uint64 AvailMiB = Stats.AvailablePhysical / (1024ULL * 1024ULL);
	GTrackedPeakRssMiB = FMath::Max(GTrackedPeakRssMiB, FMath::Max<uint64>(RssMiB, Stats.PeakUsedPhysical / (1024ULL * 1024ULL)));
	if (AvailMiB > 0 && (GTrackedMinAvailMiB == 0 || AvailMiB < GTrackedMinAvailMiB))
	{
		GTrackedMinAvailMiB = AvailMiB;
	}
	const FString Entry = Details.IsEmpty()
		? FString::Printf(TEXT("[+%6.1fs] %s (rss=%lluM avail=%lluM map=%s)"),
			Elapsed, EventTag ? EventTag : TEXT("EVENT"), RssMiB, AvailMiB, *GCurrentMapName)
		: FString::Printf(TEXT("[+%6.1fs] %s: %s (rss=%lluM avail=%lluM)"),
			Elapsed, EventTag ? EventTag : TEXT("EVENT"), *Details, RssMiB, AvailMiB);
	if (GEventRing.Num() >= MaxDiagEvents)
	{
		GEventRing.RemoveAt(0, 1, false);
	}
	GEventRing.Add(Entry);
}

FString FormatSessionStateLocked(bool bCleanExit)
{
	const FProcMemSnapshot Mem = ReadProcMemInfo();
	uint64 RssMiB = 0, PeakMiB = 0, AvailMiB = 0, SwapFreeMiB = 0;
	UpdateTrackedMemoryStatsLocked(Mem, RssMiB, PeakMiB, AvailMiB, SwapFreeMiB);
	const FMobileGraphicsSettings Gfx = GetMobileGraphicsSettings();
	const IConsoleVariable* PoolVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Streaming.PoolSize"));
	const int32 PoolMiB = PoolVar ? PoolVar->GetInt() : -1;

	TArray<FString> Lines;
	Lines.Add(FString::Printf(TEXT("CLEAN_EXIT=%d"), bCleanExit ? 1 : 0));
	Lines.Add(FString::Printf(TEXT("TIMESTAMP=%s"), *FDateTime::Now().ToString(TEXT("%Y-%m-%d %H:%M:%S"))));
	Lines.Add(FString::Printf(TEXT("DEVICE=%s %s | Android %s (SDK %d)"),
		*GHardwareInfo.Make, *GHardwareInfo.Model, *GHardwareInfo.AndroidVersion, GHardwareInfo.SdkInt));
	Lines.Add(FString::Printf(TEXT("SOC_GPU=SoC: %s | GPU: %s | Cores: %d | Tier: RAM=%d GPU=%d"),
		*GHardwareInfo.SocName, *GHardwareInfo.GpuName, GHardwareInfo.CpuCores, GHardwareInfo.RamTier, GHardwareInfo.GpuTier));
	Lines.Add(FString::Printf(TEXT("MEMORY_TOTAL=RAM %.2f GB (%llu MiB) | zRAM/Swap %.2f GB (%llu MiB)"),
		GHardwareInfo.TotalRamMiB / 1024.0, GHardwareInfo.TotalRamMiB,
		GHardwareInfo.SwapTotalMiB / 1024.0, GHardwareInfo.SwapTotalMiB));
	Lines.Add(FString::Printf(TEXT("MEMORY_LIVE=Map=%s | RSS=%llu MiB | PeakRSS=%llu MiB | Avail=%llu MiB (Min=%llu MiB) | SwapFree=%llu MiB | TexPool=%d MiB | OOMWarn=%d"),
		*GCurrentMapName, RssMiB, GTrackedPeakRssMiB, AvailMiB, GTrackedMinAvailMiB, SwapFreeMiB, PoolMiB, GMemoryWarningCount));
	Lines.Add(FString::Printf(TEXT("SETTINGS=Preset=%d Disp=%d Scale=%d%% ViewDist=%d%% FPS=%d Shadow=%d Foliage=%d Effects=%d Detail=%d AA=%d"),
		Gfx.QualityPreset, Gfx.DisplayScaleMode, FMath::RoundToInt(Gfx.RenderScale * 100.0f),
		FMath::RoundToInt(Gfx.ViewDistanceScale * 100.0f), Gfx.TargetFPS,
		Gfx.ShadowLevel, Gfx.FoliageLevel, Gfx.EffectsLevel, Gfx.DetailLevel, Gfx.AAMode));
	Lines.Add(TEXT("EVENTS:"));
	for (const FString& Ev : GEventRing)
	{
		Lines.Add(TEXT("  ") + Ev);
	}
	return FString::Join(Lines, TEXT("\n")) + TEXT("\n");
}

void FlushSessionDiagLocked(bool bCleanExit)
{
	if (!GHardwareInfo.bRuntimeInitialized) { return; }
	const FString Path = GetSessionDiagPath();
	const FString Content = FormatSessionStateLocked(bCleanExit);
	FFileHelper::SaveStringToFile(Content, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	GLastSessionFlushSec = FPlatformTime::Seconds();
}
}

void InitializeMobileDeviceDiagnosticsEarly()
{
	FScopeLock Lock(&GDiagMutex);
	if (GHardwareInfo.bEarlyInitialized) { return; }
	GHardwareInfo.bEarlyInitialized = true;
	GSessionStartSec = FPlatformTime::Seconds();

	const FProcMemSnapshot Mem = ReadProcMemInfo();
	GHardwareInfo.TotalRamMiB = Mem.MemTotalKiB / 1024ULL;
	GHardwareInfo.SwapTotalMiB = Mem.SwapTotalKiB / 1024ULL;
	GHardwareInfo.AvailRamAtBootMiB = Mem.MemAvailKiB / 1024ULL;
	GHardwareInfo.CpuCores = FPlatformMisc::NumberOfCores();
	GHardwareInfo.RamTier = ClassifyRamTier(GHardwareInfo.TotalRamMiB);
	GTrackedMinAvailMiB = GHardwareInfo.AvailRamAtBootMiB;

#if PLATFORM_ANDROID
	InitEarlyPathsAndCrashHandlerLocked();
	__android_log_print(ANDROID_LOG_INFO, "VotVMemory",
		"MOBILE_HARDWARE_EARLY: totalRamMiB=%llu swapMiB=%llu availBootMiB=%llu cores=%d ramTier=%d crashHook=%d earlyPath=%s",
		static_cast<unsigned long long>(GHardwareInfo.TotalRamMiB),
		static_cast<unsigned long long>(GHardwareInfo.SwapTotalMiB),
		static_cast<unsigned long long>(GHardwareInfo.AvailRamAtBootMiB),
		GHardwareInfo.CpuCores, GHardwareInfo.RamTier, GbCrashHandlerInstalled ? 1 : 0,
		GEarlyBootPathUtf8[0] ? GEarlyBootPathUtf8 : "none");
#endif
}

void RecordMobileEarlyBootStage(const char* StageName)
{
#if PLATFORM_ANDROID
	if (!StageName || !*StageName) { return; }
	FScopeLock Lock(&GDiagMutex);
	InitEarlyPathsAndCrashHandlerLocked();
	GLastEarlyBootStage = StageName;
	if (GEarlyBootPathUtf8[0] == '\0') { return; }

	const FProcMemSnapshot Mem = ReadProcMemInfo();
	const FPlatformMemoryStats Stats = FPlatformMemory::GetStats();
	const FTCHARToUTF8 GpuUtf8(*GRHIAdapterName);
	char Buf[512];
	const int Len = ::snprintf(Buf, sizeof(Buf),
		"STAGE=%s\nGPU=%s\nVENDOR_ID=0x%x\nFEATURE_LEVEL=%d\nRAM_TOTAL_MIB=%llu\nRAM_RSS_MIB=%llu\nRAM_AVAIL_MIB=%llu\nSWAP_TOTAL_MIB=%llu\n",
		StageName,
		GpuUtf8.Get()[0] ? GpuUtf8.Get() : "pending",
		GRHIVendorId,
		static_cast<int32>(GMaxRHIFeatureLevel),
		static_cast<unsigned long long>(Mem.MemTotalKiB / 1024ULL),
		static_cast<unsigned long long>(Stats.UsedPhysical / (1024ULL * 1024ULL)),
		static_cast<unsigned long long>(Mem.MemAvailKiB / 1024ULL),
		static_cast<unsigned long long>(Mem.SwapTotalKiB / 1024ULL));
	if (Len > 0)
	{
		const int Fd = ::open(GEarlyBootPathUtf8, O_CREAT | O_WRONLY | O_TRUNC, 0600);
		if (Fd >= 0)
		{
			(void)::write(Fd, Buf, static_cast<size_t>(Len));
			::close(Fd);
		}
	}
#else
	(void)StageName;
#endif
}

void InitializeMobileDeviceDiagnosticsRuntime()
{
	InitializeMobileDeviceDiagnosticsEarly();

	FScopeLock Lock(&GDiagMutex);
	if (GHardwareInfo.bRuntimeInitialized) { return; }

#if PLATFORM_ANDROID
	const FString RawHw = CallJavaStringMethod("votvGetDeviceHardwareSummary");
	TArray<FString> Parts;
	RawHw.ParseIntoArray(Parts, TEXT("|"), true);
	FString HwField, BoardField, SocField;
	for (const FString& Part : Parts)
	{
		FString K, V;
		if (!Part.Split(TEXT("="), &K, &V)) { continue; }
		if (K == TEXT("make")) { GHardwareInfo.Make = V; }
		else if (K == TEXT("model")) { GHardwareInfo.Model = V; }
		else if (K == TEXT("android")) { GHardwareInfo.AndroidVersion = V; }
		else if (K == TEXT("sdk")) { GHardwareInfo.SdkInt = FCString::Atoi(*V); }
		else if (K == TEXT("soc")) { SocField = V; }
		else if (K == TEXT("hardware")) { HwField = V; }
		else if (K == TEXT("board")) { BoardField = V; }
	}
	if (!SocField.IsEmpty() && !SocField.Equals(TEXT("unknown"), ESearchCase::IgnoreCase))
	{
		GHardwareInfo.SocName = SocField;
	}
	else if (!BoardField.IsEmpty() && !BoardField.Equals(TEXT("unknown"), ESearchCase::IgnoreCase))
	{
		GHardwareInfo.SocName = BoardField;
	}
	else
	{
		GHardwareInfo.SocName = HwField;
	}
	if (GHardwareInfo.Make.IsEmpty()) { GHardwareInfo.Make = FAndroidMisc::GetDeviceMake(); }
	if (GHardwareInfo.Model.IsEmpty()) { GHardwareInfo.Model = FAndroidMisc::GetDeviceModel(); }
	if (GHardwareInfo.AndroidVersion.IsEmpty()) { GHardwareInfo.AndroidVersion = FAndroidMisc::GetOSVersion(); }

	GHardwareInfo.GpuName = !GRHIAdapterName.IsEmpty() ? GRHIAdapterName : FAndroidMisc::GetGPUFamily();
	GHardwareInfo.GpuTier = ClassifyGpuTier(GHardwareInfo.GpuName);
	GHardwareInfo.LastOsExitReason = CallJavaStringMethod("votvGetLastExitReason");
#else
	GHardwareInfo.Make = TEXT("Desktop");
	GHardwareInfo.Model = FPlatformMisc::GetCPUBrand();
	GHardwareInfo.GpuName = GRHIAdapterName;
	GHardwareInfo.GpuTier = 2;
#endif

	// Preserve previous crash / LMK session log before overwriting VotV_SessionDiag.txt.
	const FString SessionPath = GetSessionDiagPath();
	const FString CrashPath = GetLastCrashReportPath();
	FString PrevContent;
	bool bPrevWasDirty = false;
	if (FPaths::FileExists(SessionPath) && FFileHelper::LoadFileToString(PrevContent, *SessionPath))
	{
		bPrevWasDirty = !PrevContent.Contains(TEXT("CLEAN_EXIT=1"));
	}

	const bool bAbnormalOsExit = IsAbnormalExitReason(GHardwareInfo.LastOsExitReason);
	if (bPrevWasDirty || bAbnormalOsExit)
	{
		GHardwareInfo.bPreviousSessionCrashed = true;
		FString Preserved;
		if (!GHardwareInfo.LastOsExitReason.IsEmpty())
		{
			Preserved += TEXT("ANDROID_EXIT_REASON=") + GHardwareInfo.LastOsExitReason + TEXT("\n");
		}
		if (!PrevContent.IsEmpty())
		{
			Preserved += PrevContent;
		}
		FFileHelper::SaveStringToFile(Preserved, *CrashPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
		GHardwareInfo.PreviousCrashSummary = Preserved;
	}
	else if (FPaths::FileExists(CrashPath))
	{
		FFileHelper::LoadFileToString(GHardwareInfo.PreviousCrashSummary, *CrashPath);
	}

	GHardwareInfo.bRuntimeInitialized = true;
	AppendEventLocked(TEXT("BOOT_OK"), FString::Printf(TEXT("ramTier=%d gpuTier=%d osExit=%s"),
		GHardwareInfo.RamTier, GHardwareInfo.GpuTier,
		GHardwareInfo.LastOsExitReason.IsEmpty() ? TEXT("none") : *GHardwareInfo.LastOsExitReason));
	FlushSessionDiagLocked(false);

	if (!GSystemErrorHandle.IsValid())
	{
		GSystemErrorHandle = FCoreDelegates::OnHandleSystemError.AddLambda([]()
		{
			FScopeLock ErrLock(&GDiagMutex);
			AppendEventLocked(TEXT("SYSTEM_ERROR"), FString(GErrorHist).Left(400).Replace(TEXT("\n"), TEXT(" ")));
			FlushSessionDiagLocked(false);
		});
	}
	if (!GShutdownAfterErrorHandle.IsValid())
	{
		GShutdownAfterErrorHandle = FCoreDelegates::OnShutdownAfterError.AddLambda([]()
		{
			FScopeLock ErrLock(&GDiagMutex);
			AppendEventLocked(TEXT("SHUTDOWN_AFTER_ERROR"), FString(GErrorHist).Left(400).Replace(TEXT("\n"), TEXT(" ")));
			FlushSessionDiagLocked(false);
		});
	}

#if PLATFORM_ANDROID
	__android_log_print(ANDROID_LOG_INFO, "VotVMemory",
		"MOBILE_HARDWARE_DETECTED: make=%s model=%s android=%s(sdk=%d) soc=%s gpu=%s ramMiB=%llu swapMiB=%llu ramTier=%d gpuTier=%d prevCrash=%d osExit=%s",
		TCHAR_TO_UTF8(*GHardwareInfo.Make), TCHAR_TO_UTF8(*GHardwareInfo.Model),
		TCHAR_TO_UTF8(*GHardwareInfo.AndroidVersion), GHardwareInfo.SdkInt,
		TCHAR_TO_UTF8(*GHardwareInfo.SocName), TCHAR_TO_UTF8(*GHardwareInfo.GpuName),
		static_cast<unsigned long long>(GHardwareInfo.TotalRamMiB),
		static_cast<unsigned long long>(GHardwareInfo.SwapTotalMiB),
		GHardwareInfo.RamTier, GHardwareInfo.GpuTier,
		GHardwareInfo.bPreviousSessionCrashed ? 1 : 0,
		TCHAR_TO_UTF8(*GHardwareInfo.LastOsExitReason));
#endif
}

void TickMobileDeviceDiagnostics(const FString& CurrentMapName, double NowSeconds)
{
	FScopeLock Lock(&GDiagMutex);
	if (!GHardwareInfo.bRuntimeInitialized) { return; }
	if (!CurrentMapName.IsEmpty() && CurrentMapName != GCurrentMapName)
	{
		GCurrentMapName = CurrentMapName;
	}
	if (NowSeconds - GLastSessionFlushSec >= 15.0)
	{
		FlushSessionDiagLocked(GCleanExitMarked);
	}
}

void RecordMobileDiagEvent(const TCHAR* EventTag, const FString& Details, bool bFlushNow)
{
	FScopeLock Lock(&GDiagMutex);
	if (EventTag && FCString::Stristr(EventTag, TEXT("OOM")) != nullptr)
	{
		++GMemoryWarningCount;
	}
	if (EventTag && FCString::Stricmp(EventTag, TEXT("MAP_LOAD")) == 0 && !Details.IsEmpty())
	{
		GCurrentMapName = Details;
	}
	AppendEventLocked(EventTag, Details);
	if (bFlushNow && GHardwareInfo.bRuntimeInitialized)
	{
		FlushSessionDiagLocked(GCleanExitMarked);
	}
}

void MarkMobileDiagnosticsCleanExit()
{
	FScopeLock Lock(&GDiagMutex);
	if (GSystemErrorHandle.IsValid())
	{
		FCoreDelegates::OnHandleSystemError.Remove(GSystemErrorHandle);
		GSystemErrorHandle.Reset();
	}
	if (GShutdownAfterErrorHandle.IsValid())
	{
		FCoreDelegates::OnShutdownAfterError.Remove(GShutdownAfterErrorHandle);
		GShutdownAfterErrorHandle.Reset();
	}
	GCleanExitMarked = true;
	AppendEventLocked(TEXT("CLEAN_EXIT"), TEXT("ShutdownModule"));
	FlushSessionDiagLocked(true);
}

const FMobileDeviceHardwareInfo& GetMobileDeviceHardwareInfo()
{
	return GHardwareInfo;
}

FString GetMobileDeviceShortLabel()
{
	FScopeLock Lock(&GDiagMutex);
	const FString DevName = (!GHardwareInfo.Make.IsEmpty() && !GHardwareInfo.Model.StartsWith(GHardwareInfo.Make, ESearchCase::IgnoreCase))
		? FString::Printf(TEXT("%s %s"), *GHardwareInfo.Make, *GHardwareInfo.Model)
		: (!GHardwareInfo.Model.IsEmpty() ? GHardwareInfo.Model : TEXT("Android"));
	const FString GpuShort = !GHardwareInfo.GpuName.IsEmpty() ? GHardwareInfo.GpuName : TEXT("Vulkan");
	const double RamGb = GHardwareInfo.TotalRamMiB / 1024.0;
	const double SwapGb = GHardwareInfo.SwapTotalMiB / 1024.0;
	const TCHAR* TierStr = IsVotvRussianLanguage()
		? (GHardwareInfo.RamTier == 0 ? TEXT("Эконом ОЗУ") : (GHardwareInfo.RamTier == 1 ? TEXT("Стандарт") : TEXT("Высокий")))
		: (GHardwareInfo.RamTier == 0 ? TEXT("Low-RAM Auto") : (GHardwareInfo.RamTier == 1 ? TEXT("Standard") : TEXT("High")));
	if (IsVotvRussianLanguage())
	{
		return FString::Printf(TEXT("Устройство: %s • %s • ОЗУ %.1f ГБ (+%.1f ГБ zRAM) • Авто-режим: %s"),
			*DevName, *GpuShort, RamGb, SwapGb, TierStr);
	}
	return FString::Printf(TEXT("Device: %s • %s • RAM %.1f GB (+%.1f GB zRAM) • Auto Profile: %s"),
		*DevName, *GpuShort, RamGb, SwapGb, TierStr);
}

FString GetMobilePreviousCrashShortNotice()
{
	FScopeLock Lock(&GDiagMutex);
	if (!GHardwareInfo.bPreviousSessionCrashed) { return FString(); }
	const FString Reason = !GHardwareInfo.LastOsExitReason.IsEmpty()
		? GHardwareInfo.LastOsExitReason
		: FString(VotvMobText(TEXT("аварийное завершение / нехватка ОЗУ"), TEXT("unexpected exit / possible OOM")));
	if (IsVotvRussianLanguage())
	{
		return FString::Printf(TEXT("Прошлый запуск завершился с ошибкой (%s). Нажми «Отправить лог» ниже и перешли отчёт разработчику."), *Reason);
	}
	return FString::Printf(TEXT("Previous launch ended unexpectedly (%s). Tap \"Share Log\" below to send the report to the developer."), *Reason);
}

FString BuildMobileDiagnosticsReportText()
{
	FScopeLock Lock(&GDiagMutex);
	const FString CurrentSession = FormatSessionStateLocked(false);

	FString Report;
	Report += TEXT("=== VotV Mobile Diagnostic Report ===\n");
	Report += CurrentSession;
	if (!GHardwareInfo.LastOsExitReason.IsEmpty())
	{
		Report += TEXT("\n--- Previous Android Exit Reason ---\n");
		Report += GHardwareInfo.LastOsExitReason + TEXT("\n");
	}
	if (!GHardwareInfo.PreviousCrashSummary.IsEmpty())
	{
		Report += TEXT("\n--- Previous Crash / OOM Session ---\n");
		// Keep report compact for Telegram message limits (~3500 chars max).
		if (GHardwareInfo.PreviousCrashSummary.Len() > 1400)
		{
			Report += GHardwareInfo.PreviousCrashSummary.Left(1400) + TEXT("\n...(truncated)\n");
		}
		else
		{
			Report += GHardwareInfo.PreviousCrashSummary;
		}
	}
	return Report;
}

bool ExportAndShareMobileDiagnosticsReport()
{
	const FString Report = BuildMobileDiagnosticsReportText();
	const FString ExportPath = GetExportedDiagPath();
	FFileHelper::SaveStringToFile(Report, *ExportPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	FPlatformApplicationMisc::ClipboardCopy(*Report);
#if PLATFORM_ANDROID
	const FString Subject = FString::Printf(TEXT("VotV Mobile Log (%s %s)"),
		*GHardwareInfo.Make, *GHardwareInfo.Model);
	CallJavaShareReport(Report, Subject);
	__android_log_print(ANDROID_LOG_INFO, "VotVMemory",
		"MOBILE_DIAG_REPORT_EXPORTED: path=%s chars=%d",
		TCHAR_TO_UTF8(*ExportPath), Report.Len());
#endif
	return true;
}
