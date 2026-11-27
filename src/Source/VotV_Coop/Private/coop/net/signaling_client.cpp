// coop/net/signaling_client.cpp -- see signaling_client.h. Ported from GameNetworkingSockets'
// trivial_signaling_client example (BSD-3, Valve): namespaced, raw sockets only (Winsock on
// Windows, POSIX sockets on Android/Linux), asserts replaced with logging and graceful failure
// (a malformed signal must never crash the game), and a self-contained WSAStartup on Windows.

#if defined(_WIN32)
// Winsock before any header that may pull in windows.h (steamnetworkingtypes.h does).
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>   // tcp_keepalive / SIO_KEEPALIVE_VALS
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

#include "signaling_client.h"

#include "coop/net/endpoint_log.h"
#include "coop/net/peer_identity.h"
#include "signaling_proof.h"
#include "ue_wrap/core/log.h"

#include <cstdio>
#include <cstring>
#include <utility>

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable: 4100 4127 4191 4244 4245 4267 4310 4324 4458)
#endif
#include <steam/isteamnetworkingsockets.h>
#include <steam/isteamnetworkingutils.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#if defined(_WIN32)
// The DLL calls Winsock directly, so ws2_32 is linked here regardless of link-dep propagation
// from the static GNS lib.
#pragma comment(lib, "ws2_32.lib")
#endif

namespace coop::net {

namespace {

int HexDigitVal(char c) {
    if ('0' <= c && c <= '9') return c - '0';
    if ('a' <= c && c <= 'f') return c - 'a' + 0xa;
    if ('A' <= c && c <= 'F') return c - 'A' + 0xa;
    return -1;
}

#if defined(_WIN32)
using SockFd = SOCKET;
constexpr SockFd kBadSock = INVALID_SOCKET;
inline int LastSockErr() { return WSAGetLastError(); }
inline bool IgnoreSockErr(int e) {
    return e == WSAEWOULDBLOCK || e == WSAENOTCONN;
}
inline void CloseSock(SockFd s) { closesocket(s); }
inline bool SetNonBlocking(SockFd s) {
    u_long nonblock = 1;
    return ioctlsocket(s, FIONBIO, &nonblock) == 0;
}
inline int SendFlags() { return 0; }
#else
using SockFd = int;
constexpr SockFd kBadSock = -1;
inline int LastSockErr() { return errno; }
inline bool IgnoreSockErr(int e) {
    return e == EAGAIN || e == EWOULDBLOCK || e == EINPROGRESS ||
           e == ENOTCONN || e == EINTR;
}
inline void CloseSock(SockFd s) { ::close(s); }
inline bool SetNonBlocking(SockFd s) {
    const int flags = ::fcntl(s, F_GETFL, 0);
    if (flags < 0) return false;
    return ::fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
}
inline int SendFlags() { return MSG_NOSIGNAL; }
#endif

constexpr std::uintptr_t kInvalidSock =
    static_cast<std::uintptr_t>(~static_cast<std::uintptr_t>(0));

// The inbound TCP stream is attacker-influenceable: the accumulation buffer is capped so a
// server or on-path attacker streaming bytes with no newline cannot grow it without bound. A
// legitimate ICE blob is a few KB; on overflow the connection is dropped and reconnected.
constexpr size_t kMaxInboundBuffer = 64 * 1024;

// The reconnect backoff: without it a down signaling server triggers a connect attempt every
// Poll.
constexpr auto kReconnectBackoff = std::chrono::seconds(5);

// The keepalive on the rendezvous flow (armed in ConnectLocked, which says why). 20 s of idle
// then a probe every 3 s: comfortably under any plausible middlebox reap. A dead path answers
// NOTHING -- an RST is what a live peer sends to refuse -- so the local stack gives up after the
// idle plus its probe run and fails the socket with ETIMEDOUT / WSAETIMEDOUT, which arrives as the
// recv error the reconnect already handles. Four packets a minute on one socket.
constexpr uint32_t kKeepAliveIdleMs  = 20'000;
constexpr uint32_t kKeepAliveProbeMs = 3'000;

// What a fresh socket's keepalive carries. `on` is the flag READ BACK off the socket; `tuned` is
// whether keepalive interval/count options applied (so the idle/probe pair is only reported as
// requested when `tuned` is true).
struct KeepAliveState {
    bool on    = false;
    bool tuned = false;
};

KeepAliveState ArmKeepAlive(SockFd s) {
    KeepAliveState st;
#if defined(_WIN32)
    BOOL on = TRUE;
    if (setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, reinterpret_cast<const char*>(&on),
                   sizeof(on)) != 0) {
        UE_LOGW("signaling: SO_KEEPALIVE refused (%d) -- a rendezvous flow that dies without a FIN "
                "will not be detected, and this peer stays unreachable while looking registered",
                LastSockErr());
        return st;
    }
    tcp_keepalive vals{};
    vals.onoff             = 1;
    vals.keepalivetime     = static_cast<DWORD>(kKeepAliveIdleMs);
    vals.keepaliveinterval = static_cast<DWORD>(kKeepAliveProbeMs);
    DWORD written = 0;
    st.tuned = WSAIoctl(s, SIO_KEEPALIVE_VALS, &vals, sizeof(vals), nullptr, 0, &written,
                        nullptr, nullptr) != SOCKET_ERROR;
    if (!st.tuned) {
        UE_LOGW("signaling: SIO_KEEPALIVE_VALS refused (%d) -- keepalive runs at the OS default "
                "idle, which is longer than any joiner waits", LastSockErr());
    }
    BOOL back = FALSE;
    int backLen = static_cast<int>(sizeof(back));
    if (getsockopt(s, SOL_SOCKET, SO_KEEPALIVE, reinterpret_cast<char*>(&back), &backLen) == 0)
        st.on = (back != FALSE);
#else
    int on = 1;
    if (::setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on)) != 0) {
        UE_LOGW("signaling: SO_KEEPALIVE refused (%d) -- a rendezvous flow that dies without a FIN "
                "will not be detected, and this peer stays unreachable while looking registered",
                LastSockErr());
        return st;
    }
    int idle = static_cast<int>(kKeepAliveIdleMs / 1000u);
    int intvl = static_cast<int>(kKeepAliveProbeMs / 1000u);
    int cnt = 10;
    const bool okIdle = ::setsockopt(s, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle)) == 0;
    const bool okIntv = ::setsockopt(s, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof(intvl)) == 0;
    const bool okCnt  = ::setsockopt(s, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof(cnt)) == 0;
    st.tuned = okIdle && okIntv && okCnt;
    if (!st.tuned) {
        UE_LOGW("signaling: TCP keepalive tuning refused (%d) -- keepalive runs at the OS default "
                "idle, which may be longer than a joiner waits", LastSockErr());
    }
    int back = 0;
    socklen_t backLen = static_cast<socklen_t>(sizeof(back));
    if (::getsockopt(s, SOL_SOCKET, SO_KEEPALIVE, &back, &backLen) == 0)
        st.on = (back != 0);
#endif
    return st;
}

// How long to wait for the server's registration challenge after the greeting leaves the
// socket. Generous: it turns a relay that predates the challenge into one named error line
// instead of a silent hang. Matches the server's pre-auth budget.
constexpr auto kChallengeTimeout = std::chrono::seconds(15);

// The registration's own heartbeat: poll relay routing by addressing an empty payload line to our
// own identity every 20 s.
constexpr auto kEchoProbeInterval = std::chrono::seconds(20);

// Silence this long retires the registration: two consecutive probes may be lost before reconnect.
constexpr auto kEchoTimeout = std::chrono::seconds(45);

// How old an answered echo may be and still prove the routing works NOW.
constexpr auto kEchoFreshWindow = kEchoProbeInterval + std::chrono::seconds(5);

// How long a connect may stay in progress.
constexpr auto kConnectTimeout = std::chrono::seconds(10);

const char kHexDigit[] = "0123456789abcdef";

}  // namespace

// The per-connection signaling object handed to GNS: SendSignal hex-encodes the opaque ICE
// blob, prefixes the destination identity and enqueues a line. GNS owns the object and calls
// Release when the connection no longer needs to signal.
struct SignalingClient::ConnectionSignaling final : ISteamNetworkingConnectionSignaling {
    const std::shared_ptr<SignalingClient> owner_;
    const std::string peerIdentity_;  // string-rendered identity of the peer

    ConnectionSignaling(std::shared_ptr<SignalingClient> owner, const char* peer)
        : owner_(std::move(owner)), peerIdentity_(peer) {}

    bool SendSignal(HSteamNetConnection hConn, const SteamNetConnectionInfo_t& info,
                    const void* pMsg, int cbMsg) override {
        (void)hConn;
        (void)info;
        std::string signal;
        signal.reserve(peerIdentity_.size() + static_cast<size_t>(cbMsg) * 2 + 4);
        signal.append(peerIdentity_);
        signal.push_back(' ');
        for (const uint8_t* p = static_cast<const uint8_t*>(pMsg); cbMsg > 0; --cbMsg, ++p) {
            signal.push_back(kHexDigit[*p >> 4U]);
            signal.push_back(kHexDigit[*p & 0xf]);
        }
        signal.push_back('\n');
        std::lock_guard<std::recursive_mutex> lk(owner_->sockMutex_);
        if (!owner_->dialledPeer_.empty() && peerIdentity_ == owner_->dialledPeer_)
            ++owner_->dialLinesOut_;
        owner_->Enqueue(signal);
        return true;
    }

    void Release() override { delete this; }
};

// Construction and teardown.
std::shared_ptr<SignalingClient> SignalingClient::Create(const std::string& serverAddr,
                                                         const std::string& token,
                                                         ISteamNetworkingSockets* sockets) {
    if (!sockets) {
        UE_LOGE("signaling: Create() with null sockets");
        return nullptr;
    }
    std::string host = serverAddr;
    std::string service;
    const size_t colon = host.rfind(':');
    if (colon == std::string::npos) {
        service = "10000";  // default trivial-signaling port
    } else {
        service = host.substr(colon + 1);
        host.erase(colon);
    }
    if (host.empty() || service.empty()) {
        UE_LOGE("signaling: bad server address '%s'",
                endpoint_log::LogEndpoint(serverAddr).c_str());
        return nullptr;
    }
    auto client = std::shared_ptr<SignalingClient>(
        new SignalingClient(std::move(host), std::move(service), token, sockets));
    if (!client->wsaStarted_) {
        UE_LOGE("signaling: WSAStartup failed -- P2P transport unavailable");
        return nullptr;
    }
    if (!client->identityOk_) {
        UE_LOGE("signaling: refusing to connect with an invalid/spaced identity");
        return nullptr;
    }
    if (!client->resolved_) {
        UE_LOGE("signaling: could not resolve signaling server '%s'",
                endpoint_log::LogEndpoint(serverAddr).c_str());
        return nullptr;
    }
    return client;
}

SignalingClient::SignalingClient(std::string host, std::string service, std::string token,
                                 ISteamNetworkingSockets* sockets)
    : host_(std::move(host)), service_(std::move(service)), token_(std::move(token)),
      sockets_(sockets) {
#if defined(_WIN32)
    WSADATA wsa{};
    wsaStarted_ = (WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
    if (!wsaStarted_) {
        UE_LOGW("signaling: WSAStartup failed (%d)", LastSockErr());
        return;  // Create() sees wsaStarted_==false and returns nullptr
    }
#else
    wsaStarted_ = true;
#endif

    // The greeting is our own identity, set by ResetIdentity before Create; the server registers us
    // under this exact string, and a peer addresses it identically.
    SteamNetworkingIdentity self;
    self.Clear();
    sockets_->GetIdentity(&self);
    if (self.IsInvalid() || self.IsLocalHost()) {
        UE_LOGE("signaling: local identity is invalid/localhost -- P2P needs a "
                "concrete identity (ResetIdentity must run before Create)");
        identityOk_ = false;
    }
    SteamNetworkingIdentityRender render(self);
    selfIdentity_ = render.c_str();
    if (selfIdentity_.find(' ') != std::string::npos) {
        UE_LOGE("signaling: identity '%s' contains a space -- the wire protocol "
                "is space-delimited and forbids it", selfIdentity_.c_str());
        identityOk_ = false;
    }
    if (token_.find_first_of(" \t") != std::string::npos) {
        UE_LOGE("signaling: signaling token contains whitespace -- forbidden "
                "(check VOTVCOOP_NET_SIGNALING_TOKEN / net.signaling_token)");
        identityOk_ = false;
    }
    greeting_ = token_;
    greeting_.push_back(' ');
    greeting_.append(selfIdentity_);
    greeting_.push_back('\n');

    // The server address is resolved once here, on the constructing thread; reconnects reuse it,
    // so the blocking getaddrinfo never runs on the net thread.
    ResolveServerAddr();
    if (!resolved_) return;

    std::lock_guard<std::recursive_mutex> lk(sockMutex_);
    ConnectLocked();
}

SignalingClient::~SignalingClient() {
    {
        std::lock_guard<std::recursive_mutex> lk(sockMutex_);
        CloseSocketLocked();
    }
#if defined(_WIN32)
    if (wsaStarted_) WSACleanup();
#endif
}

// The socket lifecycle; the caller holds sockMutex_.
void SignalingClient::CloseSocketLocked() {
    if (sock_ != kInvalidSock) {
        CloseSock(static_cast<SockFd>(sock_));
        sock_ = kInvalidSock;
    }
    inBuf_.clear();
    connectDeadline_ = std::chrono::steady_clock::time_point{};
    nextEchoProbe_   = std::chrono::steady_clock::time_point{};
    lastEchoProbe_   = std::chrono::steady_clock::time_point{};
    echoDeadline_    = std::chrono::steady_clock::time_point{};
    lastEchoAt_      = std::chrono::steady_clock::time_point{};
    echoSeen_ = false;
}

// getaddrinfo once, on the constructing thread; the result is cached for reconnects.
void SignalingClient::ResolveServerAddr() {
    static_assert(sizeof(resolvedAddr_) >= sizeof(sockaddr_storage),
                  "resolvedAddr_ buffer smaller than sockaddr_storage");
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo* res = nullptr;
    const int gai = ::getaddrinfo(host_.c_str(), service_.c_str(), &hints, &res);
    if (gai != 0 || !res) {
        UE_LOGW("signaling: getaddrinfo('%s') failed (%d)",
                endpoint_log::LogEndpoint(endpoint_log::JoinHostPort(host_, service_)).c_str(),
                gai);
        if (res) ::freeaddrinfo(res);
        resolved_ = false;
        return;
    }
    resolvedFamily_ = res->ai_family;
    resolvedLen_ = static_cast<int>(res->ai_addrlen);
    const size_t n = res->ai_addrlen < sizeof(resolvedAddr_) ? res->ai_addrlen
                                                             : sizeof(resolvedAddr_);
    std::memcpy(resolvedAddr_, res->ai_addr, n);
    resolved_ = true;
    ::freeaddrinfo(res);
    UE_LOGI("signaling: resolved %s (family=%d)",
            endpoint_log::LogEndpoint(endpoint_log::JoinHostPort(host_, service_)).c_str(),
            resolvedFamily_);
}

void SignalingClient::ConnectLocked() {
    CloseSocketLocked();
    if (!resolved_) {
        UE_LOGW("signaling: ConnectLocked with unresolved address");
        return;
    }

    const SockFd s = ::socket(resolvedFamily_, SOCK_STREAM, IPPROTO_TCP);
    if (s == kBadSock) {
        UE_LOGW("signaling: socket() failed (%d)", LastSockErr());
        return;
    }
    if (!SetNonBlocking(s)) {
        UE_LOGW("signaling: non-blocking socket setup failed (%d)", LastSockErr());
        CloseSock(s);
        return;
    }

    const KeepAliveState keepAlive = ArmKeepAlive(s);

    ::connect(s, reinterpret_cast<const sockaddr*>(resolvedAddr_),
              static_cast<socklen_t>(resolvedLen_));
    sock_ = static_cast<std::uintptr_t>(s);
    connectDeadline_ = std::chrono::steady_clock::now() + kConnectTimeout;

    if (sendQueue_.empty() || sendQueue_.front() != greeting_) {
        sendQueue_.push_front(greeting_);
    }

    regState_ = RegState::AwaitingChallenge;
    greetingSent_ = false;
    challengeDeadline_ = std::chrono::steady_clock::time_point{};

    for (auto it = sendQueue_.begin(); it != sendQueue_.end();) {
        const bool isStaleProof = it->rfind("auth ", 0) == 0 && *it != greeting_;
        it = isStaleProof ? sendQueue_.erase(it) : it + 1;
    }
    char kaWhat[64];
    if (!keepAlive.on)        std::snprintf(kaWhat, sizeof(kaWhat), "OFF");
    else if (keepAlive.tuned) std::snprintf(kaWhat, sizeof(kaWhat), "on, %u ms idle / %u ms probe",
                                           static_cast<unsigned>(kKeepAliveIdleMs),
                                           static_cast<unsigned>(kKeepAliveProbeMs));
    else                      std::snprintf(kaWhat, sizeof(kaWhat), "on, OS default idle");
    UE_LOGI("signaling: connecting to %s as '%s' (keepalive %s)",
            endpoint_log::LogEndpoint(endpoint_log::JoinHostPort(host_, service_)).c_str(),
            selfIdentity_.c_str(), kaWhat);
}

void SignalingClient::Enqueue(const std::string& line) {
    std::lock_guard<std::recursive_mutex> lk(sockMutex_);
    bool dropped = false;
    while (sendQueue_.size() > 32) {
        sendQueue_.erase(sendQueue_.begin() + 1);
        dropped = true;
    }
    if (dropped) {
        UE_LOGW("signaling: send queue backed up -- discarding oldest signals");
    }
    sendQueue_.push_back(line);
}

void SignalingClient::EnqueueFront(const std::string& line) {
    std::lock_guard<std::recursive_mutex> lk(sockMutex_);
    sendQueue_.push_front(line);
}

// The per-connection signaling factory.
ISteamNetworkingConnectionSignaling* SignalingClient::CreateSignalingForConnection(
    const SteamNetworkingIdentity& peer) {
    SteamNetworkingIdentityRender peerRender(peer);
    UE_LOGI("signaling: creating signaling session for peer '%s'", peerRender.c_str());
    return new ConnectionSignaling(shared_from_this(), peerRender.c_str());
}

bool SignalingClient::AnswerChallenge(const char* line, size_t len) {
    std::string proof;
    if (!signaling_proof::AnswerChallenge(line, len, selfIdentity_, proof)) return false;
    std::lock_guard<std::recursive_mutex> lk(sockMutex_);
    EnqueueFront(proof);
    regState_ = RegState::ProofSent;
    UE_LOGI("signaling: answered the relay's registration challenge as '%s'",
            selfIdentity_.c_str());
    return true;
}

void SignalingClient::NoteRegistrationEcho() {
    std::lock_guard<std::recursive_mutex> lk(sockMutex_);
    const auto now = std::chrono::steady_clock::now();
    echoDeadline_ = now + kEchoTimeout;
    lastEchoAt_ = now;
    if (!dialledPeer_.empty()) dialSawRegistration_ = true;
    if (echoSeen_) return;
    echoSeen_ = true;
    const auto rtt = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastEchoProbe_);
    UE_LOGI("signaling: the relay routes '%s' to this connection -- registration live (round trip "
            "~%lld ms)", selfIdentity_.c_str(), static_cast<long long>(rtt.count()));
}

void SignalingClient::NoteDialing(const SteamNetworkingIdentity& peer) {
    SteamNetworkingIdentityRender render(peer);
    std::lock_guard<std::recursive_mutex> lk(sockMutex_);
    dialledPeer_ = render.c_str();
    dialLinesOut_ = 0;
    dialLinesIn_ = 0;
    dialSawRegistration_ = RegistrationFreshLocked(std::chrono::steady_clock::now());
}

bool SignalingClient::RegistrationFreshLocked(std::chrono::steady_clock::time_point now) const {
    return echoSeen_ && now - lastEchoAt_ <= kEchoFreshWindow;
}

bool SignalingClient::RegistrationAbsentLocked() const {
    return sock_ == kInvalidSock || !greetingSent_ || regState_ == RegState::AwaitingChallenge;
}

DialReport SignalingClient::ReportDial() {
    std::lock_guard<std::recursive_mutex> lk(sockMutex_);
    DialReport r;
    r.linesToPeer = dialLinesOut_;
    r.peerAnswered = dialLinesIn_ > 0;
    const auto now = std::chrono::steady_clock::now();
    if (RegistrationFreshLocked(now)) {
        r.registration = DialReport::Registration::Live;
    } else if (RegistrationAbsentLocked() && !dialSawRegistration_) {
        r.registration = DialReport::Registration::Down;
    }
    return r;
}

// Poll, on the net thread: drain inbound and dispatch, flush outbound, reconnect.
void SignalingClient::Poll() {
    {
        std::lock_guard<std::recursive_mutex> lk(sockMutex_);

        if (sock_ != kInvalidSock && echoDeadline_ != std::chrono::steady_clock::time_point{} &&
            std::chrono::steady_clock::now() > echoDeadline_) {
            UE_LOGW("signaling: the relay at %s stopped routing our own name back to us -- our "
                    "registration is gone while this socket still looks healthy, so no joiner can "
                    "reach us. Dropping it to re-register.",
                    endpoint_log::LogEndpoint(endpoint_log::JoinHostPort(host_, service_)).c_str());
            CloseSocketLocked();
        }

        if (sock_ == kInvalidSock) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= nextConnectAttempt_) {
                ConnectLocked();
                nextConnectAttempt_ = now + kReconnectBackoff;
            }
        } else {
            const SockFd s = static_cast<SockFd>(sock_);
            for (;;) {
                char buf[512];
                const int r = static_cast<int>(::recv(s, buf, sizeof(buf), 0));
                if (r == 0) {
                    UE_LOGW("signaling: server closed connection -- will reconnect");
                    CloseSocketLocked();
                    break;
                }
                if (r < 0) {
                    const int e = LastSockErr();
                    if (!IgnoreSockErr(e)) {
                        UE_LOGW("signaling: recv error %d -- will reconnect", e);
                        CloseSocketLocked();
                    }
                    break;
                }
                inBuf_.append(buf, static_cast<size_t>(r));
                if (inBuf_.size() > kMaxInboundBuffer) {
                    UE_LOGW("signaling: inbound buffer exceeded %zu bytes with no "
                            "complete line -- dropping connection", kMaxInboundBuffer);
                    CloseSocketLocked();
                    break;
                }
            }
        }

        if (sock_ != kInvalidSock && regState_ == RegState::ProofSent) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= nextEchoProbe_) {
                Enqueue(selfIdentity_ + " \n");
                lastEchoProbe_ = now;
                nextEchoProbe_ = now + kEchoProbeInterval;
                if (echoDeadline_ == std::chrono::steady_clock::time_point{})
                    echoDeadline_ = now + kEchoTimeout;
            }
        }

        if (sock_ != kInvalidSock) {
            const SockFd s = static_cast<SockFd>(sock_);
            while (!sendQueue_.empty()) {
                if (regState_ == RegState::AwaitingChallenge && greetingSent_) break;
                const std::string& line = sendQueue_.front();
                const bool isGreeting = (line == greeting_);
                const int l = static_cast<int>(line.size());
                const int r = static_cast<int>(::send(s, line.c_str(), static_cast<size_t>(l), SendFlags()));
                if (r < 0 && IgnoreSockErr(LastSockErr())) break;
                if (r == l) {
                    sendQueue_.pop_front();
                    if (!greetingSent_ && isGreeting) {
                        greetingSent_ = true;
                        challengeDeadline_ = std::chrono::steady_clock::now() + kChallengeTimeout;
                    }
                } else {
                    UE_LOGW("signaling: send failed (r=%d/%d err=%d) -- reconnecting",
                            r, l, LastSockErr());
                    CloseSocketLocked();
                    break;
                }
            }
        }

        if (sock_ != kInvalidSock && !greetingSent_ &&
            connectDeadline_ != std::chrono::steady_clock::time_point{} &&
            std::chrono::steady_clock::now() > connectDeadline_) {
            UE_LOGW("signaling: the connect to %s did not complete -- closing it so the "
                    "reconnect can retry (a socket stuck mid-connect is registered nowhere)",
                    endpoint_log::LogEndpoint(endpoint_log::JoinHostPort(host_, service_)).c_str());
            CloseSocketLocked();
        }

        if (sock_ != kInvalidSock && regState_ == RegState::AwaitingChallenge &&
            challengeDeadline_ != std::chrono::steady_clock::time_point{} &&
            std::chrono::steady_clock::now() > challengeDeadline_) {
            UE_LOGE("signaling: the relay at %s never sent a registration "
                    "challenge -- it is older than this build and cannot verify "
                    "who registers a name. REFUSING to register unproved. Update "
                    "the signaling server (see docs/release.md). P2P is "
                    "unavailable; LAN and direct-IP are unaffected.",
                    endpoint_log::LogEndpoint(endpoint_log::JoinHostPort(host_, service_)).c_str());
            CloseSocketLocked();
        }
    }

    size_t cursor = 0;
    for (;;) {
        const size_t nl = inBuf_.find('\n', cursor);
        if (nl == std::string::npos) break;

        if (regState_ == RegState::AwaitingChallenge) {
            if (!AnswerChallenge(inBuf_.data() + cursor, nl - cursor)) {
                std::lock_guard<std::recursive_mutex> lk(sockMutex_);
                CloseSocketLocked();
                return;
            }
            cursor = nl + 1;
            continue;
        }

        const size_t spc = inBuf_.find(' ', cursor);
        if (spc != std::string::npos && spc < nl) {
            const size_t hexLen = nl - (spc + 1);
            const bool isEcho =
                hexLen == 0 && inBuf_.compare(cursor, spc - cursor, selfIdentity_) == 0;
            if (isEcho) {
                NoteRegistrationEcho();
            } else {
                {
                    std::lock_guard<std::recursive_mutex> lk(sockMutex_);
                    if (!dialledPeer_.empty() &&
                        inBuf_.compare(cursor, spc - cursor, dialledPeer_) == 0) {
                        ++dialLinesIn_;
                    }
                }
                if ((hexLen & 1u) != 0) {
                    UE_LOGW("signaling: odd-length hex payload -- dropping line");
                } else {
                    std::string data;
                    data.reserve(hexLen / 2);
                    bool ok = true;
                    for (size_t i = spc + 1; i + 2 <= nl; i += 2) {
                        const int dh = HexDigitVal(inBuf_[i]);
                        const int dl = HexDigitVal(inBuf_[i + 1]);
                        if ((dh | dl) & ~0xf) {
                            UE_LOGW("signaling: bad hex in signal -- dropping line");
                            ok = false;
                            break;
                        }
                        data.push_back(static_cast<char>((dh << 4) | dl));
                    }
                    if (ok && !data.empty()) {
                        struct Context : ISteamNetworkingSignalingRecvContext {
                            SignalingClient* owner = nullptr;
                            ISteamNetworkingConnectionSignaling* OnConnectRequest(
                                HSteamNetConnection hConn, const SteamNetworkingIdentity& peer,
                                int nLocalVirtualPort) override {
                                (void)hConn;
                                (void)nLocalVirtualPort;
                                return owner->CreateSignalingForConnection(peer);
                            }
                            void SendRejectionSignal(const SteamNetworkingIdentity& peer,
                                                     const void* pMsg, int cbMsg) override {
                                (void)peer;
                                (void)pMsg;
                                (void)cbMsg;
                            }
                        };
                        Context ctx;
                        ctx.owner = this;
                        sockets_->ReceivedP2PCustomSignal(
                            data.c_str(), static_cast<int>(data.size()), &ctx);
                    }
                }
            }
        }
        cursor = nl + 1;
    }

    if (cursor > 0) inBuf_.erase(0, cursor);
}

}  // namespace coop::net
