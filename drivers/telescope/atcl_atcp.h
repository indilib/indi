#pragma once

#include "atcl_session.h"
#include "atcl_transport.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace atcl
{

constexpr uint8_t kAtcpVersion = 3;
constexpr uint8_t kAtcpDeviceTelescope = 2;
constexpr uint8_t kAtcpCommand = 63;
constexpr uint8_t kAtcpCommandReply = 64;
constexpr uint8_t kAtcpReject = 99;
constexpr uint8_t kAtcpConnected = 0xCC;
constexpr int kAtcpMaxCommand = 49;
constexpr uint16_t kAtcpPort = 399;
constexpr uint32_t kAtcpFactoryPasscode = 0xFFFF0000u;

struct AtcpDecoded
{
    enum class Kind
    {
        Data,
        Ack,
        Nack,
        Reject,
        NotConnected,
        BadPacket,
        Unexpected
    };
    Kind kind = Kind::BadPacket;
    std::string text;
    uint16_t sequence = 0;
    uint8_t packetType = 0;
};

std::optional<std::vector<uint8_t>> encodeCommand(uint32_t passcode, uint16_t sequence, std::string_view text);
AtcpDecoded decodePacket(const uint8_t *data, std::size_t n, uint16_t expectedSequence);

class ATCPLink
{
    public:
        ATCPLink(ATCLTransport &io, uint32_t passcode);
        Reply transact(std::string_view mnemonic, std::string_view param, int timeoutMs);

    private:
        enum class OnceKind
        {
            Ok,
            BadPacket,
            Timeout
        };

        struct OnceResult
        {
            OnceKind kind = OnceKind::Timeout;
            Reply reply;
        };

        bool readPacket(std::vector<uint8_t> &out, int timeoutMs);
        OnceResult once(std::string_view text, int timeoutMs);

        ATCLTransport &io_;
        uint32_t passcode_;
        uint16_t sequence_ = 1;
};

} // namespace atcl