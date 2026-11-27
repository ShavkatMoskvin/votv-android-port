#include "MobileHangWatchdog.h"

#if PLATFORM_ANDROID && PLATFORM_ANDROID_ARM64 && !UE_BUILD_SHIPPING
#include <android/log.h>
#include <atomic>
#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <ucontext.h>
#include <unistd.h>

namespace
{
constexpr int32 StackDepth = 32;
constexpr double HangSeconds = 8.0;
constexpr const char* LogTag = "LogVotVMobile";

enum class ECapture : int32 { Idle, Requested, Writing, Ready };

static_assert(std::atomic<ECapture>::is_always_lock_free, "Signal state must be lock-free");
static_assert(std::atomic<uintptr_t>::is_always_lock_free, "Signal addresses must be lock-free");
static_assert(std::atomic<int32>::is_always_lock_free, "Signal frame count must be lock-free");

std::atomic<bool> Running{false};
std::atomic<int32> PauseDepth{0};
std::atomic<uint64> LastFrame{0};
std::atomic<uint64> LastTick{0};
std::atomic<uint64> ForegroundSince{0};
std::atomic<const char*> LastStage{"Startup"};
std::atomic<ECapture> Capture{ECapture::Idle};
std::atomic<uintptr_t> StackBegin{0};
std::atomic<uintptr_t> StackEnd{0};
std::atomic<uintptr_t> PCs[StackDepth];
std::atomic<int32> CapturedCount{0};
std::atomic<uintptr_t> InterruptedLR{0};

pthread_t GameThreadPthread;
pthread_t WatchdogPthread;
uintptr_t GameModuleBase = 0;
struct sigaction PreviousSignalAction = {};
bool bSignalInstalled = false;
bool bSignalWasBlocked = false;

void CaptureGameThread(int Signal, siginfo_t* Info, void* RawContext)
{
	if (Signal != SIGUSR2 || !Info || Info->si_code != SI_TKILL || Info->si_pid != getpid() ||
		!RawContext || pthread_self() != GameThreadPthread) { return; }
	ECapture Expected = ECapture::Requested;
	if (!Capture.compare_exchange_strong(Expected, ECapture::Writing, std::memory_order_relaxed)) { return; }

	// Read the interrupted ARM64 context and its frame records. The signal path
	// uses no allocator, loader, logger or unwinder that could reenter a held lock.
	const auto& Context = static_cast<const ucontext_t*>(RawContext)->uc_mcontext;
	const uintptr_t Lowest = StackBegin.load(std::memory_order_relaxed);
	const uintptr_t Highest = StackEnd.load(std::memory_order_relaxed);
	const uintptr_t SP = Context.sp;
	uintptr_t FP = Context.regs[29];
	int32 Count = 1;
	PCs[0].store(Context.pc, std::memory_order_relaxed);
	InterruptedLR.store(Context.regs[30], std::memory_order_relaxed);
	if (SP >= Lowest && SP < Highest)
	{
		while (Count < StackDepth && FP >= SP && FP <= Highest - 2 * sizeof(uintptr_t) && (FP & 15u) == 0)
		{
			const auto* Record = reinterpret_cast<const volatile uintptr_t*>(FP);
			const uintptr_t PreviousFP = Record[0];
			const uintptr_t ReturnPC = Record[1];
			if (!ReturnPC) { break; }
			PCs[Count++].store(ReturnPC, std::memory_order_relaxed);
			if (PreviousFP <= FP) { break; }
			FP = PreviousFP;
		}
	}
	CapturedCount.store(Count, std::memory_order_relaxed);
	Capture.store(ECapture::Ready, std::memory_order_release);
}

void ReportGameThread(uint64 Frame)
{
	if (!bSignalInstalled) { return; }
	ECapture Expected = ECapture::Idle;
	if (!Capture.compare_exchange_strong(Expected, ECapture::Requested, std::memory_order_relaxed)) { return; }
	const int SignalResult = pthread_kill(GameThreadPthread, SIGUSR2);
	if (SignalResult == 0)
	{
		for (int32 Attempt = 0; Attempt < 25 && Capture.load(std::memory_order_acquire) != ECapture::Ready; ++Attempt)
		{
			usleep(10000);
		}
	}
	if (Capture.load(std::memory_order_acquire) != ECapture::Ready)
	{
		Expected = ECapture::Requested;
		Capture.compare_exchange_strong(Expected, ECapture::Idle, std::memory_order_relaxed);
		__android_log_print(ANDROID_LOG_WARN, LogTag, "MOBILE_HANG_STACK: frame=%llu status=signal_unavailable error=%d",
			static_cast<unsigned long long>(Frame), SignalResult);
		return;
	}

	const int32 Count = CapturedCount.load(std::memory_order_relaxed);
	char RawFrames[StackDepth * 20 + 1] = {};
	size_t Used = 0;
	for (int32 Index = 0; Index < Count; ++Index)
	{
		const int Written = snprintf(RawFrames + Used, sizeof(RawFrames) - Used, " %#llx",
			static_cast<unsigned long long>(PCs[Index].load(std::memory_order_relaxed)));
		if (Written <= 0 || static_cast<size_t>(Written) >= sizeof(RawFrames) - Used) { break; }
		Used += Written;
	}
	// The raw snapshot is available even if symbol lookup waits on the loader.
	__android_log_print(ANDROID_LOG_WARN, LogTag, "MOBILE_HANG_RAW: frame=%llu libUE4Base=%#llx lr=%#llx pcs=%s",
		static_cast<unsigned long long>(Frame), static_cast<unsigned long long>(GameModuleBase),
		static_cast<unsigned long long>(InterruptedLR.load(std::memory_order_relaxed)), RawFrames);
	__android_log_print(ANDROID_LOG_WARN, LogTag, "MOBILE_HANG_STACK: frame=%llu tid=%u frames=%d method=arm64_frame_pointer",
		static_cast<unsigned long long>(Frame), GGameThreadId, Count);
	for (int32 Index = 0; Index < Count; ++Index)
	{
		const uintptr_t RawPC = PCs[Index].load(std::memory_order_relaxed);
		uintptr_t PC = Index > 0 && RawPC >= 4 ? RawPC - 4 : RawPC;
		Dl_info Symbol = {};
		bool bResolved = dladdr(reinterpret_cast<const void*>(PC), &Symbol) != 0;
		if (!bResolved && Index > 0)
		{
			// Retry signed ARM64 return addresses using the Android userspace VA bits.
			PC &= 0x0000ffffffffffffULL;
			bResolved = dladdr(reinterpret_cast<const void*>(PC), &Symbol) != 0;
		}
		const uintptr_t Base = reinterpret_cast<uintptr_t>(Symbol.dli_fbase);
		__android_log_print(ANDROID_LOG_WARN, LogTag, "MOBILE_HANG_FRAME: frame=%llu index=%d pc=%#llx module=%s offset=%#llx symbol=%s",
			static_cast<unsigned long long>(Frame), Index, static_cast<unsigned long long>(RawPC),
			bResolved && Symbol.dli_fname ? Symbol.dli_fname : "?",
			static_cast<unsigned long long>(bResolved && PC >= Base ? PC - Base : 0), Symbol.dli_sname ? Symbol.dli_sname : "?");
	}
	Capture.store(ECapture::Idle, std::memory_order_release);
}

void* RunWatchdog(void* Arg)
{
	pthread_setname_np(pthread_self(), "VotVHangWatch");
	volatile int32* AppInBackground = static_cast<volatile int32*>(Arg);
	uint64 ObservedFrame = LastFrame.load(std::memory_order_acquire);
	bool bReported = false;
	while (Running.load(std::memory_order_acquire))
	{
		sleep(1);
		if (!Running.load(std::memory_order_acquire)) { break; }
		const uint64 Frame = LastFrame.load(std::memory_order_acquire);
		if (Frame != ObservedFrame)
		{
			ObservedFrame = Frame;
			bReported = false;
		}
		if (bReported || FPlatformAtomics::AtomicRead(AppInBackground) != 0 ||
			PauseDepth.load(std::memory_order_acquire) > 0) { continue; }
		const uint64 LastProgress = FMath::Max(LastTick.load(std::memory_order_relaxed), ForegroundSince.load(std::memory_order_relaxed));
		const uint64 Now = FPlatformTime::Cycles64();
		if (Now <= LastProgress) { continue; }
		const double Duration = FPlatformTime::ToSeconds64(Now - LastProgress);
		if (Duration <= HangSeconds || LastFrame.load(std::memory_order_acquire) != Frame ||
			FPlatformAtomics::AtomicRead(AppInBackground) != 0 ||
			PauseDepth.load(std::memory_order_acquire) > 0) { continue; }
		bReported = true;
		__android_log_print(ANDROID_LOG_WARN, LogTag, "MOBILE_HANG_WATCHDOG: frame=%llu LastStage=%s stalled=%.1fs signal=%d",
			static_cast<unsigned long long>(Frame), LastStage.load(std::memory_order_relaxed), Duration, bSignalInstalled ? SIGUSR2 : 0);
		ReportGameThread(Frame);
	}
	return nullptr;
}
}

void StartMobileHangWatchdog(volatile int32* AppInBackground)
{
	if (!IsInGameThread() || Running.load(std::memory_order_relaxed)) { return; }
	GameThreadPthread = pthread_self();
	Dl_info GameModule = {};
	dladdr(reinterpret_cast<const void*>(&CaptureGameThread), &GameModule);
	GameModuleBase = reinterpret_cast<uintptr_t>(GameModule.dli_fbase);
	struct sigaction CurrentAction = {};
	if (sigaction(SIGUSR2, nullptr, &CurrentAction) == 0 && CurrentAction.sa_handler == SIG_DFL)
	{
		pthread_attr_t Attributes;
		if (pthread_getattr_np(GameThreadPthread, &Attributes) == 0)
		{
			void* Bottom = nullptr;
			size_t Size = 0;
			if (pthread_attr_getstack(&Attributes, &Bottom, &Size) == 0 && Bottom && Size >= 4096)
			{
				StackBegin.store(reinterpret_cast<uintptr_t>(Bottom), std::memory_order_relaxed);
				StackEnd.store(reinterpret_cast<uintptr_t>(Bottom) + Size, std::memory_order_relaxed);
				struct sigaction Action = {};
				Action.sa_sigaction = &CaptureGameThread;
				Action.sa_flags = SA_SIGINFO | SA_RESTART;
				sigemptyset(&Action.sa_mask);
				bSignalInstalled = sigaction(SIGUSR2, &Action, &PreviousSignalAction) == 0;
			}
			pthread_attr_destroy(&Attributes);
		}
	}
	if (bSignalInstalled)
	{
		sigset_t SignalSet, PriorMask;
		sigemptyset(&SignalSet);
		sigaddset(&SignalSet, SIGUSR2);
		bSignalWasBlocked = pthread_sigmask(SIG_UNBLOCK, &SignalSet, &PriorMask) == 0 && sigismember(&PriorMask, SIGUSR2) == 1;
	}
	MarkMobileHangFrame();
	MarkMobileHangForeground();
	Running.store(true, std::memory_order_release);
	const int Result = pthread_create(&WatchdogPthread, nullptr, &RunWatchdog, const_cast<int32*>(AppInBackground));
	if (Result != 0)
	{
		Running.store(false, std::memory_order_relaxed);
		StopMobileHangWatchdog();
	}
	__android_log_print(ANDROID_LOG_INFO, LogTag, "MOBILE_HANG_WATCHDOG_INIT: running=%d signal=%d error=%d",
		Result == 0, bSignalInstalled ? SIGUSR2 : 0, Result);
}

void StopMobileHangWatchdog()
{
	if (Running.exchange(false, std::memory_order_acq_rel)) { pthread_join(WatchdogPthread, nullptr); }
	if (bSignalInstalled)
	{
		struct sigaction CurrentAction = {};
		if (sigaction(SIGUSR2, nullptr, &CurrentAction) == 0 && CurrentAction.sa_sigaction == &CaptureGameThread)
		{
			sigaction(SIGUSR2, &PreviousSignalAction, nullptr);
		}
		if (bSignalWasBlocked)
		{
			sigset_t SignalSet;
			sigemptyset(&SignalSet);
			sigaddset(&SignalSet, SIGUSR2);
			pthread_sigmask(SIG_BLOCK, &SignalSet, nullptr);
		}
		bSignalInstalled = false;
		bSignalWasBlocked = false;
	}
	Capture.store(ECapture::Idle, std::memory_order_relaxed);
}

void MarkMobileHangFrame()
{
	LastStage.store("Frame", std::memory_order_relaxed);
	LastTick.store(FPlatformTime::Cycles64(), std::memory_order_relaxed);
	LastFrame.store(GFrameCounter, std::memory_order_release);
}

void MarkMobileHangForeground()
{
	ForegroundSince.store(FPlatformTime::Cycles64(), std::memory_order_relaxed);
}

void SetMobileHangWatchdogPaused(bool bPaused)
{
	if (bPaused)
	{
		PauseDepth.fetch_add(1, std::memory_order_acq_rel);
	}
	else
	{
		int32 Prev = PauseDepth.load(std::memory_order_acquire);
		while (Prev > 0 && !PauseDepth.compare_exchange_weak(Prev, Prev - 1, std::memory_order_acq_rel)) {}
		MarkMobileHangForeground();
	}
}

FMobileHangStage::FMobileHangStage(const char* Stage)
{
	if (IsInGameThread() && Running.load(std::memory_order_relaxed))
	{
		Previous = LastStage.exchange(Stage, std::memory_order_relaxed);
	}
}

FMobileHangStage::~FMobileHangStage()
{
	if (Previous) { LastStage.store(Previous, std::memory_order_relaxed); }
}
#endif
