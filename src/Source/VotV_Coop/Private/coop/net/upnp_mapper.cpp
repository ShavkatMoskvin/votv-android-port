// coop/net/upnp_mapper.cpp -- Best-effort SSDP + SOAP IGD port mapping (no exceptions).

#include "coop/net/upnp_mapper.h"

#include "coop/session/shutdown.h"
#include "ue_wrap/core/log.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <arpa/inet.h>
#include <fcntl.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace coop::net::upnp_mapper {
namespace {

struct ActiveMapping {
    bool mapped = false;
    uint16_t port = 0;
    std::string ctrlHost;
    uint16_t ctrlPort = 80;
    std::string ctrlPath;
    std::string serviceType;
};

std::mutex g_mu;
StatusSnapshot g_status{};
ActiveMapping g_active{};
std::atomic<uint32_t> g_gen{0};

std::string AsciiLower(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char c : sv) {
        if (c >= 'A' && c <= 'Z') out.push_back(static_cast<char>(c - 'A' + 'a'));
        else out.push_back(c);
    }
    return out;
}

std::string Trim(std::string_view sv) {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
    return std::string(sv);
}

bool ParseHttpUrl(const std::string& url, std::string& host, uint16_t& port, std::string& path) {
    const std::string lower = AsciiLower(url);
    if (lower.rfind("http://", 0) != 0) return false;
    std::string_view rest(url.data() + 7, url.size() - 7);
    const size_t slash = rest.find('/');
    const std::string_view authority = (slash == std::string_view::npos) ? rest : rest.substr(0, slash);
    path = (slash == std::string_view::npos) ? "/" : std::string(rest.substr(slash));
    if (authority.empty()) return false;

    const size_t colon = authority.rfind(':');
    if (colon != std::string_view::npos) {
        host = std::string(authority.substr(0, colon));
        const unsigned long rawPort = std::strtoul(std::string(authority.substr(colon + 1)).c_str(), nullptr, 10);
        if (host.empty() || rawPort == 0 || rawPort > 65535) return false;
        port = static_cast<uint16_t>(rawPort);
    } else {
        host = std::string(authority);
        port = 80;
    }
    return !host.empty();
}

std::string ResolveUrl(const std::string& baseUrl, const std::string& rel) {
    if (rel.empty()) return {};
    const std::string lower = AsciiLower(rel);
    if (lower.rfind("http://", 0) == 0) return rel;

    std::string bHost, bPath;
    uint16_t bPort = 80;
    if (!ParseHttpUrl(baseUrl, bHost, bPort, bPath)) return {};
    std::string origin = "http://" + bHost + ":" + std::to_string(bPort);
    if (rel.front() == '/') return origin + rel;

    const size_t lastSlash = bPath.rfind('/');
    const std::string dir = (lastSlash == std::string::npos) ? "/" : bPath.substr(0, lastSlash + 1);
    return origin + dir + rel;
}

std::string ExtractXmlTag(std::string_view xml, const std::string& tagName) {
    const std::string lowerXml = AsciiLower(xml);
    const std::string lowerTag = AsciiLower(tagName);
    const std::string openExact = "<" + lowerTag + ">";
    const std::string openPrefix = "<" + lowerTag + " ";
    size_t openPos = lowerXml.find(openExact);
    size_t gtPos = std::string::npos;
    if (openPos != std::string::npos) {
        gtPos = openPos + openExact.size() - 1;
    } else {
        openPos = lowerXml.find(openPrefix);
        if (openPos != std::string::npos) {
            gtPos = lowerXml.find('>', openPos);
        }
    }
    if (openPos == std::string::npos || gtPos == std::string::npos) return {};
    const std::string closeTag = "</" + lowerTag + ">";
    const size_t closePos = lowerXml.find(closeTag, gtPos + 1);
    if (closePos == std::string::npos) return {};
    return Trim(xml.substr(gtPos + 1, closePos - (gtPos + 1)));
}

bool FindIgdControl(const std::string& xml, const std::string& locationUrl,
                    std::string& outServiceType, std::string& outControlUrl) {
    const std::string urlBase = ExtractXmlTag(xml, "URLBase");
    const std::string effectiveBase = urlBase.empty() ? locationUrl : urlBase;
    const std::string lowerXml = AsciiLower(xml);

    size_t pos = 0;
    while (true) {
        const size_t sOpen = lowerXml.find("<service>", pos);
        if (sOpen == std::string::npos) break;
        const size_t sClose = lowerXml.find("</service>", sOpen);
        if (sClose == std::string::npos) break;
        const std::string_view block(xml.data() + sOpen, sClose - sOpen);
        pos = sClose + 10;

        const std::string sType = ExtractXmlTag(block, "serviceType");
        if (sType.find("WANIPConnection:") == std::string::npos &&
            sType.find("WANPPPConnection:") == std::string::npos) {
            continue;
        }
        const std::string ctrl = ExtractXmlTag(block, "controlURL");
        const std::string resolved = ResolveUrl(effectiveBase, ctrl);
        if (!resolved.empty()) {
            outServiceType = sType;
            outControlUrl = resolved;
            return true;
        }
    }
    return false;
}

#if !defined(_WIN32)
bool HttpExchangeTcp(const std::string& host, uint16_t port, const std::string& req,
                     int& outStatus, std::string& outBody, int timeoutMs) {
    outStatus = 0;
    outBody.clear();

    struct addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* res = nullptr;
    char portBuf[16];
    std::snprintf(portBuf, sizeof(portBuf), "%u", static_cast<unsigned>(port));
    if (::getaddrinfo(host.c_str(), portBuf, &hints, &res) != 0 || !res) {
        return false;
    }

    const int fd = ::socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd < 0) {
        ::freeaddrinfo(res);
        return false;
    }

    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0) ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    int rc = ::connect(fd, res->ai_addr, res->ai_addrlen);
    ::freeaddrinfo(res);
    if (rc != 0) {
        if (errno != EINPROGRESS) {
            ::close(fd);
            return false;
        }
        struct pollfd pfd{fd, POLLOUT, 0};
        if (::poll(&pfd, 1, timeoutMs) <= 0 || !(pfd.revents & POLLOUT)) {
            ::close(fd);
            return false;
        }
        int soErr = 0;
        socklen_t soLen = sizeof(soErr);
        if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soErr, &soLen) != 0 || soErr != 0) {
            ::close(fd);
            return false;
        }
    }
    if (flags >= 0) ::fcntl(fd, F_SETFL, flags);

    struct timeval tv{};
    tv.tv_sec = timeoutMs / 1000;
    tv.tv_usec = (timeoutMs % 1000) * 1000;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    size_t sentTotal = 0;
    while (sentTotal < req.size()) {
        const ssize_t n = ::send(fd, req.data() + sentTotal, req.size() - sentTotal, MSG_NOSIGNAL);
        if (n <= 0) {
            ::close(fd);
            return false;
        }
        sentTotal += static_cast<size_t>(n);
    }

    constexpr size_t kMaxBytes = 128u * 1024u;
    std::string raw;
    char buf[2048];
    while (raw.size() < kMaxBytes) {
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        raw.append(buf, static_cast<size_t>(n));
    }
    ::close(fd);

    const size_t hdrEnd = raw.find("\r\n\r\n");
    if (hdrEnd == std::string::npos) return false;
    const size_t lineEnd = raw.find("\r\n");
    const std::string statusLine = raw.substr(0, lineEnd);
    const size_t sp1 = statusLine.find(' ');
    if (sp1 == std::string::npos) return false;
    outStatus = static_cast<int>(std::strtol(statusLine.c_str() + sp1 + 1, nullptr, 10));
    outBody = raw.substr(hdrEnd + 4);
    return outStatus > 0;
}

struct GatewayCandidate {
    std::string location;
    std::string gwIp;
    bool matchesIgd = false;
};

std::vector<std::string> ListLocalLanIps(std::string* outPreferred) {
    if (outPreferred) outPreferred->clear();
    std::vector<std::string> ips;
    const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return ips;

    char buf[2048] = {};
    struct ifconf ifc{};
    ifc.ifc_len = sizeof(buf);
    ifc.ifc_buf = buf;

    if (::ioctl(fd, SIOCGIFCONF, &ifc) == 0) {
        const char* ptr = buf;
        const char* end = buf + ifc.ifc_len;
        while (ptr + sizeof(struct ifreq) <= end) {
            const auto* ifr = reinterpret_cast<const struct ifreq*>(ptr);
            ptr += sizeof(struct ifreq);
            if (ifr->ifr_addr.sa_family != AF_INET) continue;
            const auto* sin = reinterpret_cast<const struct sockaddr_in*>(&ifr->ifr_addr);
            char ipBuf[INET_ADDRSTRLEN] = {};
            if (!::inet_ntop(AF_INET, &sin->sin_addr, ipBuf, sizeof(ipBuf))) continue;
            const std::string ip(ipBuf);
            if (ip == "127.0.0.1" || ip.rfind("169.254.", 0) == 0) continue;
            const bool pref = (std::strncmp(ifr->ifr_name, "wlan", 4) == 0 ||
                               std::strncmp(ifr->ifr_name, "eth", 3) == 0);
            if (pref && outPreferred && outPreferred->empty()) *outPreferred = ip;
            if (std::find(ips.begin(), ips.end(), ip) == ips.end()) {
                if (pref) ips.insert(ips.begin(), ip);
                else ips.push_back(ip);
            }
        }
    }
    ::close(fd);
    return ips;
}

std::vector<GatewayCandidate> DiscoverGateways() {
    std::vector<GatewayCandidate> out;

    const int fd = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) return out;

    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    local.sin_port = 0;
    if (::bind(fd, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) {
        ::close(fd);
        return out;
    }

    sockaddr_in mcast{};
    mcast.sin_family = AF_INET;
    mcast.sin_port = htons(1900);
    ::inet_pton(AF_INET, "239.255.255.250", &mcast.sin_addr);

    static const char* const kTargets[] = {
        "urn:schemas-upnp-org:device:InternetGatewayDevice:1",
        "urn:schemas-upnp-org:service:WANIPConnection:1",
        "urn:schemas-upnp-org:service:WANPPPConnection:1",
    };
    const auto sendDiscoveryFrom = [&](const struct sockaddr_in& dst) {
        for (const char* st : kTargets) {
            char msg[256];
            const int n = std::snprintf(
                msg, sizeof(msg),
                "M-SEARCH * HTTP/1.1\r\n"
                "HOST: 239.255.255.250:1900\r\n"
                "MAN: \"ssdp:discover\"\r\n"
                "MX: 1\r\n"
                "ST: %s\r\n\r\n",
                st);
            if (n > 0) {
                ::sendto(fd, msg, static_cast<size_t>(n), 0,
                         reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
            }
        }
    };

    // Send multicast explicitly on each local LAN IPv4 (avoids Android cellular routing) AND
    // probe `<subnet>.1:1900` directly in case Wi-Fi blocks multicast.
    const auto lanIps = ListLocalLanIps(nullptr);
    if (lanIps.empty()) {
        sendDiscoveryFrom(mcast);
    } else {
        for (const std::string& ip : lanIps) {
            in_addr ifAddr{};
            if (::inet_pton(AF_INET, ip.c_str(), &ifAddr) == 1) {
                ::setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &ifAddr, sizeof(ifAddr));
                sendDiscoveryFrom(mcast);
                const size_t lastDot = ip.rfind('.');
                if (lastDot != std::string::npos) {
                    const std::string gwGuess = ip.substr(0, lastDot + 1) + "1";
                    sockaddr_in gwDst{};
                    gwDst.sin_family = AF_INET;
                    gwDst.sin_port = htons(1900);
                    if (::inet_pton(AF_INET, gwGuess.c_str(), &gwDst.sin_addr) == 1) {
                        sendDiscoveryFrom(gwDst);
                    }
                }
            }
        }
    }

    struct pollfd pfd{fd, POLLIN, 0};
    for (int attempt = 0; attempt < 12 && out.size() < 6; ++attempt) {
        const int ready = ::poll(&pfd, 1, attempt == 0 ? 700 : 180);
        if (ready <= 0) break;
        char buf[2048];
        sockaddr_in from{};
        socklen_t fromLen = sizeof(from);
        const ssize_t r = ::recvfrom(fd, buf, sizeof(buf) - 1, 0,
                                     reinterpret_cast<sockaddr*>(&from), &fromLen);
        if (r <= 0) continue;
        buf[r] = '\0';
        const std::string reply(buf, static_cast<size_t>(r));
        const std::string lower = AsciiLower(reply);
        size_t locKey = lower.find("\nlocation:");
        if (locKey != std::string::npos) locKey += 10;
        else if (lower.rfind("location:", 0) == 0) locKey = 9;
        else continue;

        size_t valEnd = reply.find('\n', locKey);
        if (valEnd == std::string::npos) valEnd = reply.size();
        const std::string loc = Trim(std::string_view(reply).substr(locKey, valEnd - locKey));
        if (AsciiLower(loc).rfind("http://", 0) != 0) continue;

        bool dup = false;
        for (const auto& c : out) {
            if (c.location == loc) { dup = true; break; }
        }
        if (dup) continue;

        char ipBuf[INET_ADDRSTRLEN] = {};
        ::inet_ntop(AF_INET, &from.sin_addr, ipBuf, sizeof(ipBuf));
        const bool igd = lower.find("internetgatewaydevice") != std::string::npos ||
                         lower.find("wanipconnection") != std::string::npos ||
                         lower.find("wanpppconnection") != std::string::npos;
        out.push_back(GatewayCandidate{loc, ipBuf, igd});
    }
    ::close(fd);
    std::stable_sort(out.begin(), out.end(), [](const GatewayCandidate& a, const GatewayCandidate& b) {
        return a.matchesIgd && !b.matchesIgd;
    });
    return out;
}

std::string LocalIpForGateway(const std::string& gwIp) {
    if (gwIp.empty()) return {};
    const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return {};
    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(1900);
    if (::inet_pton(AF_INET, gwIp.c_str(), &dst.sin_addr) != 1 ||
        ::connect(fd, reinterpret_cast<sockaddr*>(&dst), sizeof(dst)) != 0) {
        ::close(fd);
        return {};
    }
    sockaddr_in me{};
    socklen_t meLen = sizeof(me);
    std::string out;
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&me), &meLen) == 0) {
        char ipBuf[INET_ADDRSTRLEN] = {};
        if (::inet_ntop(AF_INET, &me.sin_addr, ipBuf, sizeof(ipBuf))) out = ipBuf;
    }
    ::close(fd);
    return out;
}

bool SoapCall(const std::string& host, uint16_t port, const std::string& path,
              const std::string& serviceType, const std::string& action,
              const std::string& innerXml, int& outStatus, std::string& outResp) {
    const std::string body =
        "<?xml version=\"1.0\"?>"
        "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
        "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
        "<s:Body>"
        "<u:" + action + " xmlns:u=\"" + serviceType + "\">" +
        innerXml +
        "</u:" + action + ">"
        "</s:Body></s:Envelope>";

    const std::string req =
        "POST " + path + " HTTP/1.0\r\n"
        "Host: " + host + ":" + std::to_string(port) + "\r\n"
        "Content-Type: text/xml; charset=\"utf-8\"\r\n"
        "SOAPACTION: \"" + serviceType + "#" + action + "\"\r\n"
        "Connection: close\r\n"
        "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" +
        body;
    return HttpExchangeTcp(host, port, req, outStatus, outResp, 1500);
}
#endif

void PublishStatus(const StatusSnapshot& snap, uint32_t gen) {
    if (g_gen.load(std::memory_order_acquire) != gen) return;
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_gen.load(std::memory_order_acquire) != gen) return;
    g_status = snap;
}

}  // namespace

void RequestMapAsync(uint16_t port) {
    const uint32_t gen = g_gen.fetch_add(1, std::memory_order_acq_rel) + 1;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_status = StatusSnapshot{State::Probing, port, {}, {}, {}, "searching router..."};
    }

#if defined(_WIN32)
    StatusSnapshot snap{State::Unavailable, port, {}, {}, {}, "not used on host OS"};
    PublishStatus(snap, gen);
#else
    if (coop::shutdown::IsShuttingDown()) return;
    std::thread([gen, port] {
        const auto candidates = DiscoverGateways();
        if (candidates.empty()) {
            UE_LOGI("upnp: no IGD gateway responded on LAN (direct local Wi-Fi IP still works)");
            PublishStatus({State::Unavailable, port, {}, {}, {}, "router UPnP disabled/absent"}, gen);
            return;
        }

        std::string gwIp, serviceType, ctrlUrl;
        for (const auto& cand : candidates) {
            if (g_gen.load(std::memory_order_acquire) != gen || coop::shutdown::IsShuttingDown()) return;
            std::string descHost, descPath;
            uint16_t descPort = 80;
            if (!ParseHttpUrl(cand.location, descHost, descPort, descPath)) continue;

            const std::string getReq =
                "GET " + descPath + " HTTP/1.0\r\nHost: " + descHost + ":" + std::to_string(descPort) +
                "\r\nConnection: close\r\n\r\n";
            int status = 0;
            std::string xml;
            if (!HttpExchangeTcp(descHost, descPort, getReq, status, xml, 1500) || status != 200) continue;

            std::string st, cu;
            if (FindIgdControl(xml, cand.location, st, cu)) {
                gwIp = cand.gwIp;
                serviceType = std::move(st);
                ctrlUrl = std::move(cu);
                break;
            }
        }
        if (ctrlUrl.empty()) {
            UE_LOGI("upnp: no WANIPConnection/WANPPPConnection service found among %zu LAN UPnP device(s)",
                    candidates.size());
            PublishStatus({State::Unavailable, port, candidates.front().gwIp, {}, {}, "no IGD WAN service"},
                          gen);
            return;
        }

        std::string ctrlHost, ctrlPath;
        uint16_t ctrlPort = 80;
        if (!ParseHttpUrl(ctrlUrl, ctrlHost, ctrlPort, ctrlPath)) {
            PublishStatus({State::Unavailable, port, gwIp, {}, {}, "bad control URL"}, gen);
            return;
        }

        const std::string localIp = LocalIpForGateway(gwIp);
        if (localIp.empty()) {
            PublishStatus({State::Unavailable, port, gwIp, {}, {}, "cannot determine local IP"}, gen);
            return;
        }

        if (g_gen.load(std::memory_order_acquire) != gen || coop::shutdown::IsShuttingDown()) return;

        // Avoid overwriting an existing port-forward belonging to another LAN host (e.g. PC host).
        {
            const std::string qArgs =
                "<NewRemoteHost></NewRemoteHost>"
                "<NewExternalPort>" + std::to_string(port) + "</NewExternalPort>"
                "<NewProtocol>UDP</NewProtocol>";
            int qStatus = 0;
            std::string qResp;
            if (SoapCall(ctrlHost, ctrlPort, ctrlPath, serviceType, "GetSpecificPortMappingEntry",
                         qArgs, qStatus, qResp) &&
                qStatus == 200) {
                const std::string enabled = ExtractXmlTag(qResp, "NewEnabled");
                const std::string clientIp = ExtractXmlTag(qResp, "NewInternalClient");
                if (enabled == "1" && !clientIp.empty() && clientIp != localIp) {
                    UE_LOGW("upnp: UDP %u already mapped to %s on %s; keeping existing mapping",
                            static_cast<unsigned>(port), clientIp.c_str(), gwIp.c_str());
                    PublishStatus({State::Unavailable, port, gwIp, {}, localIp,
                                   "UDP " + std::to_string(port) + " mapped to " + clientIp}, gen);
                    return;
                }
            }
        }

        bool mapped = false;
        int lastErrStatus = 0;
        std::string lastResp;
        for (const int lease : {3600, 0}) {
            const std::string args =
                "<NewRemoteHost></NewRemoteHost>"
                "<NewExternalPort>" + std::to_string(port) + "</NewExternalPort>"
                "<NewProtocol>UDP</NewProtocol>"
                "<NewInternalPort>" + std::to_string(port) + "</NewInternalPort>"
                "<NewInternalClient>" + localIp + "</NewInternalClient>"
                "<NewEnabled>1</NewEnabled>"
                "<NewPortMappingDescription>Multivoid VotV</NewPortMappingDescription>"
                "<NewLeaseDuration>" + std::to_string(lease) + "</NewLeaseDuration>";
            if (SoapCall(ctrlHost, ctrlPort, ctrlPath, serviceType, "AddPortMapping", args,
                         lastErrStatus, lastResp) &&
                lastErrStatus == 200) {
                mapped = true;
                break;
            }
        }

        if (!mapped) {
            const std::string errCode = ExtractXmlTag(lastResp, "errorCode");
            UE_LOGW("upnp: AddPortMapping UDP %u -> %s:%u failed on %s (http=%d upnp=%s)",
                    static_cast<unsigned>(port), localIp.c_str(), static_cast<unsigned>(port),
                    gwIp.c_str(), lastErrStatus, errCode.c_str());
            PublishStatus({State::Unavailable, port, gwIp, {}, localIp,
                           "router rejected AddPortMapping"}, gen);
            return;
        }

        std::string extIp;
        int extStatus = 0;
        std::string extResp;
        if (SoapCall(ctrlHost, ctrlPort, ctrlPath, serviceType, "GetExternalIPAddress", "",
                     extStatus, extResp) &&
            extStatus == 200) {
            extIp = ExtractXmlTag(extResp, "NewExternalIPAddress");
        }

        {
            std::lock_guard<std::mutex> lk(g_mu);
            if (g_gen.load(std::memory_order_acquire) == gen) {
                g_active = ActiveMapping{true, port, ctrlHost, ctrlPort, ctrlPath, serviceType};
                g_status = StatusSnapshot{
                    State::Mapped, port, gwIp, extIp, localIp,
                    extIp.empty() ? ("UDP " + std::to_string(port) + " open")
                                  : (extIp + ":" + std::to_string(port))};
            }
        }
        UE_LOGI("upnp: mapped UDP %u -> %s:%u via gateway %s (ext=%s)",
                static_cast<unsigned>(port), localIp.c_str(), static_cast<unsigned>(port),
                gwIp.c_str(), extIp.empty() ? "unknown" : extIp.c_str());
    }).detach();
#endif
}

void RequestUnmapAsync() {
    g_gen.fetch_add(1, std::memory_order_acq_rel);
    ActiveMapping prev;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        prev = g_active;
        g_active = ActiveMapping{};
        g_status = StatusSnapshot{};
    }
#if !defined(_WIN32)
    if (!prev.mapped || coop::shutdown::IsShuttingDown()) return;
    std::thread([prev] {
        const std::string args =
            "<NewRemoteHost></NewRemoteHost>"
            "<NewExternalPort>" + std::to_string(prev.port) + "</NewExternalPort>"
            "<NewProtocol>UDP</NewProtocol>";
        int status = 0;
        std::string resp;
        if (SoapCall(prev.ctrlHost, prev.ctrlPort, prev.ctrlPath, prev.serviceType,
                     "DeletePortMapping", args, status, resp) &&
            status == 200) {
            UE_LOGI("upnp: removed UDP %u mapping from %s",
                    static_cast<unsigned>(prev.port), prev.ctrlHost.c_str());
        }
    }).detach();
#endif
}

StatusSnapshot GetStatus() {
    std::lock_guard<std::mutex> lk(g_mu);
    return g_status;
}

std::string DetectLocalLanIp() {
#if defined(_WIN32)
    return "127.0.0.1";
#else
    std::string preferred;
    const auto ips = ListLocalLanIps(&preferred);
    if (!preferred.empty()) return preferred;
    return ips.empty() ? std::string("127.0.0.1") : ips.front();
#endif
}

}  // namespace coop::net::upnp_mapper
