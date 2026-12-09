/*
    Copyright (C) 2026 Ajai Sehgal

    This library is free software; you can redistribute it and/or
    modify it under the terms of the GNU Lesser General Public
    License as published by the Free Software Foundation; either
    version 2.1 of the License, or (at your option) any later version.

    This library is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
    Lesser General Public License for more details.

    You should have received a copy of the GNU Lesser General Public
    License along with this library; if not, write to the Free Software
    Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
*/

#include "atcl_atcp.h"

#include <chrono>
#include <cstring>

namespace atcl
{

namespace
{

uint16_t packetChecksum(const uint8_t *data, std::size_t n)
{
    uint32_t sum = 0;
    for (std::size_t i = 0; i < n; ++i)
    {
        if (i == 4 || i == 5)
            continue;
        sum += data[i];
    }
    return static_cast<uint16_t>(sum);
}

uint16_t readLe16(const uint8_t *p)
{
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

/* Copy [offset, n) and stop at the first NUL. A missing NUL keeps only the bytes inside the packet. */
std::string textWithin(const uint8_t *data, std::size_t offset, std::size_t n)
{
    if (data == nullptr || offset >= n)
        return {};
    const uint8_t *begin = data + offset;
    const std::size_t room = n - offset;
    const void *nul = std::memchr(begin, '\0', room);
    const std::size_t len = nul == nullptr ? room : static_cast<std::size_t>(static_cast<const uint8_t *>(nul) - begin);
    return std::string(reinterpret_cast<const char *>(begin), len);
}

} // namespace

std::optional<std::vector<uint8_t>> encodeCommand(uint32_t passcode, uint16_t sequence, std::string_view text)
{
    if (text.size() > static_cast<std::size_t>(kAtcpMaxCommand))
        return std::nullopt;
    if (text.find('!') != std::string_view::npos || text.find(';') != std::string_view::npos)
        return std::nullopt;

    constexpr std::size_t kPacketSize = 71;
    std::vector<uint8_t> pkt(kPacketSize, 0);
    const uint16_t invertedLen = static_cast<uint16_t>(~static_cast<uint16_t>(kPacketSize));
    pkt[0] = static_cast<uint8_t>(invertedLen);
    pkt[1] = static_cast<uint8_t>(invertedLen >> 8);
    pkt[2] = kAtcpVersion;
    pkt[3] = kAtcpCommand;
    pkt[6] = static_cast<uint8_t>(passcode);
    pkt[7] = static_cast<uint8_t>(passcode >> 8);
    pkt[8] = static_cast<uint8_t>(passcode >> 16);
    pkt[9] = static_cast<uint8_t>(passcode >> 24);
    pkt[10] = static_cast<uint8_t>(sequence);
    pkt[11] = static_cast<uint8_t>(sequence >> 8);
    pkt[12] = kAtcpDeviceTelescope;
    std::memcpy(pkt.data() + 19, text.data(), text.size());

    const uint16_t sum = packetChecksum(pkt.data(), pkt.size());
    pkt[4] = static_cast<uint8_t>(sum);
    pkt[5] = static_cast<uint8_t>(sum >> 8);
    return pkt;
}

AtcpDecoded decodePacket(const uint8_t *data, std::size_t n, uint16_t expectedSequence)
{
    AtcpDecoded out;
    if (data == nullptr || n < 19 || n > 512)
        return out;

    const uint16_t pktLen = static_cast<uint16_t>(~readLe16(data));
    if (pktLen != n)
        return out;

    if (packetChecksum(data, n) != readLe16(data + 4))
        return out;

    const uint16_t seq = readLe16(data + 10);
    if (seq != expectedSequence)
        return out;

    out.sequence = seq;
    const uint8_t type = data[3];

    if (type == kAtcpReject)
    {
        out.text = textWithin(data, 15, n);
        out.kind = AtcpDecoded::Kind::Reject;
        return out;
    }

    if (type == kAtcpCommandReply)
    {
        if (data[17] != kAtcpConnected)
        {
            out.kind = AtcpDecoded::Kind::NotConnected;
            return out;
        }
        if (data[18] == 0x8F)
        {
            out.kind = AtcpDecoded::Kind::Ack;
            return out;
        }
        if (data[18] == 0xA5)
        {
            out.kind = AtcpDecoded::Kind::Nack;
            return out;
        }
        if (data[18] == ';')
        {
            out.text = textWithin(data, 19, n);
            out.kind = AtcpDecoded::Kind::Data;
            return out;
        }
    }

    out.kind = AtcpDecoded::Kind::Unexpected;
    out.packetType = type;
    return out;
}

namespace
{

using clock = std::chrono::steady_clock;

Reply fromDecoded(const AtcpDecoded & d)
{
    Reply reply;
    switch (d.kind)
    {
        case AtcpDecoded::Kind::Data:
            reply.kind = ReplyKind::Data;
            reply.data = d.text;
            break;
        case AtcpDecoded::Kind::Ack:
            reply.kind = ReplyKind::Ack;
            break;
        case AtcpDecoded::Kind::Nack:
            reply.kind = ReplyKind::Nack;
            break;
        case AtcpDecoded::Kind::Reject:
            reply.kind = ReplyKind::Nack;
            reply.data = d.text;
            break;
        case AtcpDecoded::Kind::NotConnected:
            reply.kind = ReplyKind::Transport;
            reply.data = "not connected to hardware";
            break;
        case AtcpDecoded::Kind::Unexpected:
            reply.kind = ReplyKind::Transport;
            reply.data = "unexpected packet type ";
            reply.data += std::to_string(d.packetType);
            break;
        default:
            break;
    }
    return reply;
}

} // namespace

ATCPLink::ATCPLink(ATCLTransport &io, uint32_t passcode)
    : io_(io), passcode_(passcode)
{
}

bool ATCPLink::readPacket(std::vector<uint8_t> &out, int timeoutMs)
{
    const auto deadline = clock::now() + std::chrono::milliseconds(timeoutMs);
    out.clear();
    while (out.size() < 2)
    {
        const int left = static_cast<int>(
                             std::chrono::duration_cast<std::chrono::milliseconds>(deadline - clock::now()).count());
        if (left <= 0)
            return false;
        uint8_t buf[64];
        const int n = io_.readSome(buf, sizeof(buf), left);
        if (n < 0)
            return false;
        if (n == 0)
            return false;
        out.insert(out.end(), buf, buf + n);
    }
    const uint16_t pktLen = static_cast<uint16_t>(~readLe16(out.data()));
    if (pktLen < 2 || pktLen > 512)
        return false;
    while (out.size() < pktLen)
    {
        const int left = static_cast<int>(
                             std::chrono::duration_cast<std::chrono::milliseconds>(deadline - clock::now()).count());
        if (left <= 0)
            return false;
        uint8_t buf[64];
        const std::size_t want = pktLen - out.size();
        const int n = io_.readSome(buf, std::min(sizeof(buf), want), left);
        if (n < 0)
            return false;
        if (n == 0)
            return false;
        out.insert(out.end(), buf, buf + n);
    }
    out.resize(pktLen);
    return true;
}

ATCPLink::OnceResult ATCPLink::once(std::string_view text, int timeoutMs)
{
    OnceResult result;
    /* A late reply from the previous command is still in the socket. Drop it
       before this write, or readPacket will take it as this command's reply. */
    io_.flushInput();
    const auto pkt = encodeCommand(passcode_, sequence_, text);
    if (!pkt.has_value())
    {
        result.kind = OnceKind::Ok;
        result.reply.kind = ReplyKind::Transport;
        return result;
    }
    const uint16_t expected = sequence_;
    ++sequence_;
    if (!io_.write(pkt->data(), pkt->size()))
    {
        result.kind = OnceKind::Ok;
        result.reply.kind = ReplyKind::Transport;
        return result;
    }
    std::vector<uint8_t> raw;
    if (!readPacket(raw, timeoutMs))
    {
        result.kind = OnceKind::Timeout;
        return result;
    }
    const AtcpDecoded decoded = decodePacket(raw.data(), raw.size(), expected);
    if (decoded.kind == AtcpDecoded::Kind::BadPacket)
    {
        result.kind = OnceKind::BadPacket;
        return result;
    }
    result.kind = OnceKind::Ok;
    result.reply = fromDecoded(decoded);
    return result;
}

Reply ATCPLink::transact(std::string_view mnemonic, std::string_view param, int timeoutMs)
{
    std::string text;
    text.reserve(mnemonic.size() + param.size());
    text.append(mnemonic);
    text.append(param);

    if (!encodeCommand(passcode_, sequence_, text).has_value())
    {
        Reply reply;
        reply.kind = ReplyKind::Transport;
        return reply;
    }

    OnceResult result = once(text, timeoutMs);
    if (result.kind == OnceKind::BadPacket)
    {
        result = once(text, timeoutMs);
        if (result.kind == OnceKind::BadPacket)
        {
            Reply reply;
            reply.kind = ReplyKind::Transport;
            return reply;
        }
    }
    if (result.kind == OnceKind::Timeout)
    {
        Reply reply;
        reply.kind = ReplyKind::Timeout;
        return reply;
    }
    return result.reply;
}

} // namespace atcl