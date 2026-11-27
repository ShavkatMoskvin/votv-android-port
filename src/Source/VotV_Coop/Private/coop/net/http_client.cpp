// coop/net/http_client.cpp -- OpenSSL 1.1.1k + POSIX HTTP(S)/1.1 client for Android.

#include "coop/net/http_client.h"

#include "ue_wrap/core/log.h"
#include "ue_wrap/core/ue_bridge.h"

#include <arpa/inet.h>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <netdb.h>
#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <poll.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

namespace coop::net::http {
namespace {

struct ParsedEndpoint {
    bool valid = false;
    bool https = true;
    std::string host;
    std::string port;
    std::string hostHeader;
};

std::string AsciiLower(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c >= 'A' && c <= 'Z') out.push_back(static_cast<char>(c - 'A' + 'a'));
        else out.push_back(c);
    }
    return out;
}

bool HasControlOrNonAscii(std::string_view s) {
    for (unsigned char c : s) {
        if (c <= 0x20u || c >= 0x7Fu) return true;
    }
    return false;
}

ParsedEndpoint ParseEndpoint(const std::string& hostPort) {
    ParsedEndpoint ep;
    std::string_view sv(hostPort);
    if (sv.empty()) return ep;

    const size_t schemePos = sv.find("://");
    if (schemePos != std::string_view::npos) {
        const std::string scheme = AsciiLower(sv.substr(0, schemePos));
        if (scheme == "https") {
            ep.https = true;
        } else if (scheme == "http") {
            ep.https = false;
        } else {
            return ep;
        }
        sv.remove_prefix(schemePos + 3);
    } else {
        ep.https = true;
    }

    const size_t cut = sv.find_first_of("/?#");
    if (cut != std::string_view::npos) sv = sv.substr(0, cut);

    const size_t at = sv.rfind('@');
    if (at != std::string_view::npos) sv.remove_prefix(at + 1);

    if (sv.empty() || HasControlOrNonAscii(sv)) return ep;

    if (sv.front() == '[') {
        const size_t close = sv.find(']');
        if (close == std::string_view::npos || close == 1) return ep;
        ep.host = std::string(sv.substr(1, close - 1));
        std::string_view rest = sv.substr(close + 1);
        if (!rest.empty()) {
            if (rest.front() != ':') return ep;
            rest.remove_prefix(1);
            if (rest.empty()) return ep;
            ep.port = std::string(rest);
            ep.hostHeader = "[" + ep.host + "]:" + ep.port;
        } else {
            ep.port = ep.https ? "443" : "80";
            ep.hostHeader = "[" + ep.host + "]";
        }
        ep.valid = true;
        return ep;
    }

    const size_t colon = sv.rfind(':');
    if (colon != std::string_view::npos) {
        std::string_view h = sv.substr(0, colon);
        std::string_view p = sv.substr(colon + 1);
        if (h.empty() || p.empty()) return ep;
        while (!h.empty() && h.back() == '.') h.remove_suffix(1);
        if (h.empty()) return ep;
        ep.host = AsciiLower(h);
        ep.port = std::string(p);
        ep.hostHeader = ep.host + ":" + ep.port;
    } else {
        std::string_view h = sv;
        while (!h.empty() && h.back() == '.') h.remove_suffix(1);
        if (h.empty()) return ep;
        ep.host = AsciiLower(h);
        ep.port = ep.https ? "443" : "80";
        ep.hostHeader = ep.host;
    }
    ep.valid = true;
    return ep;
}

bool WaitFd(int fd, short events, int remainingMs) {
    if (remainingMs <= 0) return false;
    struct pollfd pfd{};
    pfd.fd = fd;
    pfd.events = events;
    for (;;) {
        const int r = ::poll(&pfd, 1, remainingMs);
        if (r < 0 && errno == EINTR) continue;
        return r > 0;
    }
}

int ConnectWithTimeout(const ParsedEndpoint& ep, unsigned long long deadlineMs) {
    struct addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* res = nullptr;
    const int gai = ::getaddrinfo(ep.host.c_str(), ep.port.c_str(), &hints, &res);
    if (gai != 0 || !res) {
        UE_LOGW("http: getaddrinfo(%s:%s) failed: %s",
                ep.host.c_str(), ep.port.c_str(), ::gai_strerror(gai));
        return -1;
    }

    int sock = -1;
    int lastErrno = 0;
    for (struct addrinfo* p = res; p != nullptr; p = p->ai_next) {
        const unsigned long long now = ue_wrap::bridge::MonotonicMs();
        if (now >= deadlineMs) break;
        const int fd = ::socket(p->ai_family, p->ai_socktype | SOCK_NONBLOCK | SOCK_CLOEXEC, p->ai_protocol);
        if (fd < 0) {
            lastErrno = errno;
            continue;
        }

        const int rc = ::connect(fd, p->ai_addr, p->ai_addrlen);
        if (rc == 0) {
            sock = fd;
            break;
        }
        if (errno == EINPROGRESS) {
            int rem = static_cast<int>(deadlineMs - now);
            if (p->ai_next && rem > 3000) rem = 3000;
            if (WaitFd(fd, POLLOUT, rem)) {
                int soErr = 0;
                socklen_t len = sizeof(soErr);
                if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soErr, &len) == 0 && soErr == 0) {
                    sock = fd;
                    break;
                }
                lastErrno = soErr;
            } else {
                lastErrno = ETIMEDOUT;
            }
        } else {
            lastErrno = errno;
        }
        ::close(fd);
    }
    ::freeaddrinfo(res);
    if (sock < 0) {
        UE_LOGW("http: connect(%s:%s) failed errno=%d (%s)",
                ep.host.c_str(), ep.port.c_str(), lastErrno, std::strerror(lastErrno));
    }
    return sock;
}

int LoadCertDirPem(SSL_CTX* c, const char* dirPath) {
    X509_STORE* store = SSL_CTX_get_cert_store(c);
    if (!store || !dirPath) return 0;
    DIR* dir = ::opendir(dirPath);
    if (!dir) return 0;
    int loaded = 0;
    while (struct dirent* ent = ::readdir(dir)) {
        if (ent->d_name[0] == '.') continue;
        std::string full = std::string(dirPath) + "/" + ent->d_name;
        std::FILE* fp = std::fopen(full.c_str(), "rb");
        if (!fp) continue;
        std::string pem;
        char chunk[4096];
        while (const size_t n = std::fread(chunk, 1, sizeof(chunk), fp)) {
            pem.append(chunk, n);
            if (pem.size() > 262144u) break;
        }
        std::fclose(fp);
        if (pem.empty()) continue;
        BIO* bio = BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size()));
        if (!bio) continue;
        while (X509* x = PEM_read_bio_X509(bio, nullptr, nullptr, nullptr)) {
            if (X509_STORE_add_cert(store, x) == 1) {
                ++loaded;
            }
            ERR_clear_error();
            X509_free(x);
        }
        BIO_free(bio);
    }
    ::closedir(dir);
    ERR_clear_error();
    return loaded;
}

SSL_CTX* SharedSslCtx() {
    static SSL_CTX* ctx = []() -> SSL_CTX* {
        SSL_CTX* c = SSL_CTX_new(TLS_client_method());
        if (!c) return nullptr;
        SSL_CTX_set_min_proto_version(c, TLS1_2_VERSION);
        SSL_CTX_set_verify(c, SSL_VERIFY_PEER, nullptr);
        const int apexLoaded = LoadCertDirPem(c, "/apex/com.android.conscrypt/cacerts");
        const int sysLoaded = apexLoaded > 0 ? 0 : LoadCertDirPem(c, "/system/etc/security/cacerts");
        SSL_CTX_load_verify_locations(c, nullptr, "/apex/com.android.conscrypt/cacerts");
        SSL_CTX_load_verify_locations(c, nullptr, "/system/etc/security/cacerts");
        SSL_CTX_set_default_verify_paths(c);
        ERR_clear_error();
        UE_LOGI("http: SharedSslCtx initialized (apex=%d sys=%d CA certs)", apexLoaded, sysLoaded);
        return c;
    }();
    return ctx;
}

bool DecodeChunked(const std::string& raw, std::string& out, size_t bodyCap) {
    out.clear();
    size_t pos = 0;
    while (pos < raw.size()) {
        const size_t crlf = raw.find("\r\n", pos);
        if (crlf == std::string::npos) return false;
        std::string sizeStr = raw.substr(pos, crlf - pos);
        const size_t semi = sizeStr.find(';');
        if (semi != std::string::npos) sizeStr.resize(semi);
        while (!sizeStr.empty() && (sizeStr.back() == ' ' || sizeStr.back() == '\t')) sizeStr.pop_back();
        if (sizeStr.empty()) return false;
        char* endPtr = nullptr;
        const unsigned long chunkLen = std::strtoul(sizeStr.c_str(), &endPtr, 16);
        if (endPtr == sizeStr.c_str() || *endPtr != '\0') return false;
        pos = crlf + 2;
        if (chunkLen == 0) return true;
        if (pos + 2 > raw.size() || static_cast<size_t>(chunkLen) > raw.size() - pos - 2) return false;
        const size_t take = (std::min)(static_cast<size_t>(chunkLen), bodyCap - out.size());
        out.append(raw, pos, take);
        pos += chunkLen + 2;
    }
    return false;
}

}  // namespace

std::string HostName(const std::string& hostPort) {
    const ParsedEndpoint ep = ParseEndpoint(hostPort);
    if (!ep.valid) return {};
    if (!ep.host.empty() && ep.hostHeader.front() == '[') return "[" + ep.host + "]";
    return ep.host;
}

Response Request(const std::string& hostPort,
                 const std::string& path,
                 const char* method,
                 const std::string& body,
                 int timeoutMs,
                 size_t bodyCap) {
    Response out;
    const ParsedEndpoint ep = ParseEndpoint(hostPort);
    if (!ep.valid) return out;

    const uint32_t effTimeout = timeoutMs > 0 ? static_cast<uint32_t>(timeoutMs) : 5000u;
    const unsigned long long deadlineMs = ue_wrap::bridge::MonotonicMs() + effTimeout;
    const int fd = ConnectWithTimeout(ep, deadlineMs);
    if (fd < 0) return out;

    SSL* ssl = nullptr;
    auto cleanup = [&]() {
        if (ssl) {
            SSL_shutdown(ssl);
            SSL_free(ssl);
            ssl = nullptr;
        }
        ::close(fd);
    };

    if (ep.https) {
        SSL_CTX* ctx = SharedSslCtx();
        if (!ctx) {
            cleanup();
            return out;
        }
        ssl = SSL_new(ctx);
        if (!ssl) {
            cleanup();
            return out;
        }
        struct in6_addr addr6{};
        struct in_addr addr4{};
        const bool isIp = (::inet_pton(AF_INET, ep.host.c_str(), &addr4) == 1) ||
                          (::inet_pton(AF_INET6, ep.host.c_str(), &addr6) == 1);
        if (!isIp) {
            SSL_set_tlsext_host_name(ssl, ep.host.c_str());
            SSL_set1_host(ssl, ep.host.c_str());
        } else {
            X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl), ep.host.c_str());
        }
        SSL_set_fd(ssl, fd);
        ERR_clear_error();
        for (;;) {
            const int rc = SSL_connect(ssl);
            if (rc == 1) break;
            const int err = SSL_get_error(ssl, rc);
            const unsigned long long now = ue_wrap::bridge::MonotonicMs();
            if (now >= deadlineMs) {
                UE_LOGW("http: SSL_connect(%s:%s) timed out", ep.host.c_str(), ep.port.c_str());
                cleanup();
                return out;
            }
            const int rem = static_cast<int>(deadlineMs - now);
            if (err == SSL_ERROR_WANT_READ) {
                if (!WaitFd(fd, POLLIN, rem)) { cleanup(); return out; }
            } else if (err == SSL_ERROR_WANT_WRITE) {
                if (!WaitFd(fd, POLLOUT, rem)) { cleanup(); return out; }
            } else {
                const unsigned long sslErr = ERR_get_error();
                const long vr = SSL_get_verify_result(ssl);
                UE_LOGW("http: SSL_connect(%s:%s) failed ssl_err=%d verify=%ld (%s)",
                        ep.host.c_str(), ep.port.c_str(), err, vr,
                        sslErr ? ERR_reason_error_string(sslErr) : "no-openssl-err");
                cleanup();
                return out;
            }
        }
        const long vr = SSL_get_verify_result(ssl);
        if (vr != X509_V_OK) {
            UE_LOGW("http: TLS verify failed for %s:%s (X509_V_ERR=%ld: %s)",
                    ep.host.c_str(), ep.port.c_str(), vr, X509_verify_cert_error_string(vr));
            cleanup();
            return out;
        }
    }

    const std::string reqPath = (!path.empty() && path.front() == '/') ? path : ("/" + path);
    const std::string m = method ? method : "GET";
    std::string req = m + " " + reqPath + " HTTP/1.1\r\n" +
                      "Host: " + ep.hostHeader + "\r\n" +
                      "User-Agent: Multivoid-Android\r\n" +
                      "Connection: close\r\n";
    if (!body.empty() || m == "POST" || m == "PUT") {
        req += "Content-Type: application/json\r\n";
        req += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    }
    req += "\r\n";
    req += body;

    size_t sent = 0;
    while (sent < req.size()) {
        const unsigned long long now = ue_wrap::bridge::MonotonicMs();
        if (now >= deadlineMs) { cleanup(); return out; }
        const int rem = static_cast<int>(deadlineMs - now);
        if (ssl) {
            const int w = SSL_write(ssl, req.data() + sent, static_cast<int>(req.size() - sent));
            if (w > 0) { sent += static_cast<size_t>(w); continue; }
            const int err = SSL_get_error(ssl, w);
            if (err == SSL_ERROR_WANT_READ && WaitFd(fd, POLLIN, rem)) continue;
            if (err == SSL_ERROR_WANT_WRITE && WaitFd(fd, POLLOUT, rem)) continue;
            cleanup();
            return out;
        } else {
            if (!WaitFd(fd, POLLOUT, rem)) { cleanup(); return out; }
            const ssize_t w = ::send(fd, req.data() + sent, req.size() - sent, MSG_NOSIGNAL);
            if (w > 0) { sent += static_cast<size_t>(w); continue; }
            if (w < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
            cleanup();
            return out;
        }
    }

    std::string raw;
    const size_t maxRaw = bodyCap + 32768;
    char buf[4096];
    bool cleanEof = false;
    for (;;) {
        const unsigned long long now = ue_wrap::bridge::MonotonicMs();
        if (now >= deadlineMs) break;
        const int rem = static_cast<int>(deadlineMs - now);
        if (ssl) {
            const int r = SSL_read(ssl, buf, sizeof(buf));
            if (r > 0) {
                const size_t take = (std::min)(static_cast<size_t>(r), maxRaw - raw.size());
                raw.append(buf, take);
                if (raw.size() >= maxRaw) break;
                continue;
            }
            const int err = SSL_get_error(ssl, r);
            if (err == SSL_ERROR_ZERO_RETURN) {
                cleanEof = true;
                break;
            }
            if (err == SSL_ERROR_WANT_READ && WaitFd(fd, POLLIN, rem)) continue;
            if (err == SSL_ERROR_WANT_WRITE && WaitFd(fd, POLLOUT, rem)) continue;
            break;
        } else {
            if (!WaitFd(fd, POLLIN, rem)) break;
            const ssize_t r = ::recv(fd, buf, sizeof(buf), 0);
            if (r > 0) {
                const size_t take = (std::min)(static_cast<size_t>(r), maxRaw - raw.size());
                raw.append(buf, take);
                if (raw.size() >= maxRaw) break;
                continue;
            }
            if (r == 0) {
                cleanEof = true;
                break;
            }
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            break;
        }
    }
    cleanup();

    const size_t hdrEnd = raw.find("\r\n\r\n");
    if (hdrEnd == std::string::npos) return out;
    const std::string hdrs = raw.substr(0, hdrEnd);
    const std::string rawBody = raw.substr(hdrEnd + 4);

    const size_t sp1 = hdrs.find(' ');
    if (sp1 == std::string::npos) return out;
    const int status = std::atoi(hdrs.c_str() + sp1 + 1);
    if (status <= 0) return out;
    out.status = status;

    const std::string hdrLower = AsciiLower(hdrs);
    const bool isChunked = hdrLower.find("transfer-encoding: chunked") != std::string::npos;
    if (isChunked) {
        if (!DecodeChunked(rawBody, out.body, bodyCap)) return out;
    } else {
        size_t take = rawBody.size();
        const size_t clPos = hdrLower.find("content-length:");
        if (clPos != std::string::npos) {
            const unsigned long long expected = std::strtoull(hdrLower.c_str() + clPos + 15, nullptr, 10);
            if (rawBody.size() < expected) return out;
            take = static_cast<size_t>(expected);
        } else if (!cleanEof) {
            return out;
        }
        if (take > bodyCap) take = bodyCap;
        out.body.assign(rawBody, 0, take);
    }

    out.ok = true;
    return out;
}

}  // namespace coop::net::http
