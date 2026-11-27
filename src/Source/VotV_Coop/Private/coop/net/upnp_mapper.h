// coop/net/upnp_mapper.h -- Lightweight async UPnP IGD UDP port mapper for Android direct hosting.

#pragma once

#include <cstdint>
#include <string>

namespace coop::net::upnp_mapper {

enum class State : uint8_t {
    Idle = 0,
    Probing,
    Mapped,
    Unavailable,
};

struct StatusSnapshot {
    State state = State::Idle;
    uint16_t port = 0;
    std::string gatewayIp;
    std::string externalIp;
    std::string localIp;
    std::string detail;
};

void RequestMapAsync(uint16_t port);
void RequestUnmapAsync();
StatusSnapshot GetStatus();
std::string DetectLocalLanIp();

}  // namespace coop::net::upnp_mapper
