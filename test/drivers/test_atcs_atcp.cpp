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
#include "atcl_session.h"
#include "atcl_transport.h"

#include <gtest/gtest.h>

#include <cstring>
#include <string>

namespace
{

uint16_t readLe16(const uint8_t *p)
{
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

uint16_t checksum(const std::vector<uint8_t> &pkt)
{
    uint32_t sum = 0;
    for (std::size_t i = 0; i < pkt.size(); ++i)
    {
        if (i == 4 || i == 5)
            continue;
        sum += pkt[i];
    }
    return static_cast<uint16_t>(sum);
}

class ScriptTransport : public atcl::ATCLTransport
{
    public:
        std::vector<std::vector<uint8_t>> responses;
        std::vector<std::vector<uint8_t>> writes;
        std::vector<uint8_t> pending;
        std::size_t pos = 0;
        bool keepUnread = false;

        bool write(const uint8_t *data, std::size_t n) override
        {
            writes.emplace_back(data, data + n);
            for (uint8_t byte : writes.back())
                EXPECT_NE(byte, atcl::kAclAck);
            std::vector<uint8_t> next;
            if (keepUnread)
                next.assign(pending.begin() + static_cast<std::ptrdiff_t>(std::min(pos, pending.size())), pending.end());
            if (writes.size() <= responses.size())
                next.insert(next.end(), responses[writes.size() - 1].begin(), responses[writes.size() - 1].end());
            pending = next;
            pos = 0;
            return true;
        }

        int readSome(uint8_t *data, std::size_t cap, int) override
        {
            if (cap == 0 || pos >= pending.size())
                return 0;
            const std::size_t n = std::min(cap, pending.size() - pos);
            std::memcpy(data, pending.data() + pos, n);
            pos += n;
            return static_cast<int>(n);
        }

        void flushInput() override
        {
            /* Drop bytes that were scripted but not yet read. write() keeps them when keepUnread is set. */
            pending.clear();
            pos = 0;
        }
};

void putChecksum(std::vector<uint8_t> &pkt)
{
    const uint16_t sum = checksum(pkt);
    pkt[4] = static_cast<uint8_t>(sum);
    pkt[5] = static_cast<uint8_t>(sum >> 8);
}

std::vector<uint8_t> ackPacket(uint16_t sequence)
{
    std::vector<uint8_t> ack(20, 0);
    ack[0] = static_cast<uint8_t>(~20);
    ack[1] = static_cast<uint8_t>((~20) >> 8);
    ack[2] = 3;
    ack[3] = 64;
    ack[10] = static_cast<uint8_t>(sequence);
    ack[11] = static_cast<uint8_t>(sequence >> 8);
    ack[12] = 2;
    ack[17] = 0xCC;
    ack[18] = 0x8F;
    putChecksum(ack);
    return ack;
}

std::vector<uint8_t> dataPacket(uint16_t sequence, const char *text)
{
    const std::size_t textLen = std::strlen(text) + 1;
    std::vector<uint8_t> data(19 + textLen, 0);
    const auto n = static_cast<uint16_t>(data.size());
    data[0] = static_cast<uint8_t>(~n);
    data[1] = static_cast<uint8_t>((~n) >> 8);
    data[2] = 3;
    data[3] = 64;
    data[10] = static_cast<uint8_t>(sequence);
    data[11] = static_cast<uint8_t>(sequence >> 8);
    data[12] = 2;
    data[17] = 0xCC;
    data[18] = ';';
    std::memcpy(data.data() + 19, text, textLen);
    putChecksum(data);
    return data;
}

} // namespace

TEST(AtcpCodec, CommandPacketCarriesMnemonicWithoutFraming)
{
    const auto pkt = atcl::encodeCommand(0xFFFF0001u, 1, "HGfv");
    ASSERT_TRUE(pkt.has_value());
    ASSERT_EQ(pkt->size(), 71u);
    EXPECT_EQ(static_cast<uint16_t>(~readLe16(pkt->data())), 71u);
    EXPECT_EQ((*pkt)[2], 3);
    EXPECT_EQ((*pkt)[3], 63);
    EXPECT_EQ(readLe16(pkt->data() + 4), checksum(*pkt));
    EXPECT_EQ((*pkt)[12], 2);
    EXPECT_EQ(std::memcmp(pkt->data() + 13, "\0\0\0\0\0\0", 6), 0);
    EXPECT_EQ(std::string(reinterpret_cast<const char *>(pkt->data() + 19)), "HGfv");
    EXPECT_EQ(std::memchr(pkt->data(), '!', pkt->size()), nullptr);
    EXPECT_EQ(std::memchr(pkt->data(), ';', pkt->size()), nullptr);
}

TEST(AtcpCodec, RejectsCommandLongerThan49)
{
    EXPECT_FALSE(atcl::encodeCommand(1, 1, std::string(50, 'A')).has_value());
}

TEST(AtcpCodec, RejectsCommandWithBangOrSemicolon)
{
    EXPECT_FALSE(atcl::encodeCommand(1, 1, "H!fv").has_value());
    EXPECT_FALSE(atcl::encodeCommand(1, 1, "HG;v").has_value());
}

TEST(AtcpCodec, DecodesAckNackAndData)
{
    auto cmd = atcl::encodeCommand(1, 7, "HGfv");
    ASSERT_TRUE(cmd.has_value());
    std::vector<uint8_t> ack(20, 0);
    ack[0] = static_cast<uint8_t>(~20);
    ack[1] = static_cast<uint8_t>((~20) >> 8);
    ack[2] = 3;
    ack[3] = 64;
    ack[12] = 2;
    ack[10] = 7;
    ack[17] = 0xCC;
    ack[18] = 0x8F;
    const uint16_t ackSum = checksum(ack);
    ack[4] = static_cast<uint8_t>(ackSum);
    ack[5] = static_cast<uint8_t>(ackSum >> 8);
    const atcl::AtcpDecoded got = atcl::decodePacket(ack.data(), ack.size(), 7);
    EXPECT_EQ(got.kind, atcl::AtcpDecoded::Kind::Ack);

    ack[18] = 0xA5;
    const uint16_t nackSum = checksum(ack);
    ack[4] = static_cast<uint8_t>(nackSum);
    ack[5] = static_cast<uint8_t>(nackSum >> 8);
    EXPECT_EQ(atcl::decodePacket(ack.data(), ack.size(), 7).kind, atcl::AtcpDecoded::Kind::Nack);

    std::vector<uint8_t> data = ack;
    data.resize(19 + 6);
    data[0] = static_cast<uint8_t>(~data.size());
    data[1] = static_cast<uint8_t>((~static_cast<uint16_t>(data.size())) >> 8);
    data[18] = ';';
    std::memcpy(data.data() + 19, "3.00", 5);
    const uint16_t dataSum = checksum(data);
    data[4] = static_cast<uint8_t>(dataSum);
    data[5] = static_cast<uint8_t>(dataSum >> 8);
    const atcl::AtcpDecoded body = atcl::decodePacket(data.data(), data.size(), 7);
    EXPECT_EQ(body.kind, atcl::AtcpDecoded::Kind::Data);
    EXPECT_EQ(body.text, "3.00");
}

TEST(AtcpCodec, RejectWrongSequenceChecksumAndHardwareByte)
{
    auto cmd = atcl::encodeCommand(1, 1, "HGfv");
    ASSERT_TRUE(cmd.has_value());
    std::vector<uint8_t> pkt = *cmd;
    pkt[3] = 64;
    pkt[17] = 0xCC;
    pkt[18] = 0x8F;
    EXPECT_EQ(atcl::decodePacket(pkt.data(), pkt.size(), 2).kind, atcl::AtcpDecoded::Kind::BadPacket);
    pkt[10] = 2;
    pkt[4] ^= 0xFF;
    EXPECT_EQ(atcl::decodePacket(pkt.data(), pkt.size(), 2).kind, atcl::AtcpDecoded::Kind::BadPacket);
    auto good = atcl::encodeCommand(1, 2, "HGfv");
    ASSERT_TRUE(good.has_value());
    std::vector<uint8_t> hw = *good;
    hw[3] = 64;
    hw[17] = 0x00;
    hw[18] = 0x8F;
    const uint16_t sum = checksum(hw);
    hw[4] = static_cast<uint8_t>(sum);
    hw[5] = static_cast<uint8_t>(sum >> 8);
    EXPECT_EQ(atcl::decodePacket(hw.data(), hw.size(), 2).kind, atcl::AtcpDecoded::Kind::NotConnected);
}

TEST(AtcpCodec, Type99IsARejection)
{
    std::vector<uint8_t> pkt(20, 0);
    pkt[0] = static_cast<uint8_t>(~20);
    pkt[1] = static_cast<uint8_t>((~20) >> 8);
    pkt[2] = 3;
    pkt[3] = 99;
    pkt[10] = 4;
    pkt[12] = 2;
    std::memcpy(pkt.data() + 15, "bad", 4);
    const uint16_t sum = checksum(pkt);
    pkt[4] = static_cast<uint8_t>(sum);
    pkt[5] = static_cast<uint8_t>(sum >> 8);
    const atcl::AtcpDecoded got = atcl::decodePacket(pkt.data(), pkt.size(), 4);
    EXPECT_EQ(got.kind, atcl::AtcpDecoded::Kind::Reject);
    EXPECT_EQ(got.text, "bad");
}

TEST(AtcpLink, DataReplyBecomesReplyData)
{
    ScriptTransport io;
    std::vector<uint8_t> reply(19 + 6, 0);
    reply[0] = static_cast<uint8_t>(~reply.size());
    reply[1] = static_cast<uint8_t>((~static_cast<uint16_t>(reply.size())) >> 8);
    reply[2] = 3;
    reply[3] = 64;
    reply[10] = 1;
    reply[12] = 2;
    reply[17] = 0xCC;
    reply[18] = ';';
    std::memcpy(reply.data() + 19, "3.00", 5);
    const uint16_t sum = checksum(reply);
    reply[4] = static_cast<uint8_t>(sum);
    reply[5] = static_cast<uint8_t>(sum >> 8);
    io.responses.push_back(reply);

    atcl::ATCPLink link(io, 1);
    const atcl::Reply got = link.transact("HGfv", "", 1000);
    EXPECT_EQ(got.kind, atcl::ReplyKind::Data);
    EXPECT_EQ(got.data, "3.00");
    ASSERT_EQ(io.writes.size(), 1u);
    EXPECT_EQ(io.writes[0].size(), 71u);
}

TEST(AtcpLink, BadChecksumIsRetriedOnce)
{
    ScriptTransport io;
    auto bad = atcl::encodeCommand(1, 1, "HGfv");
    ASSERT_TRUE(bad.has_value());
    (*bad)[3] = 64;
    (*bad)[17] = 0xCC;
    (*bad)[18] = 0x8F;
    (*bad)[4] ^= 0xFF;
    io.responses.push_back(*bad);
    std::vector<uint8_t> ack(20, 0);
    ack[0] = static_cast<uint8_t>(~20);
    ack[1] = static_cast<uint8_t>((~20) >> 8);
    ack[2] = 3;
    ack[3] = 64;
    ack[10] = 2;
    ack[12] = 2;
    ack[17] = 0xCC;
    ack[18] = 0x8F;
    const uint16_t sum = checksum(ack);
    ack[4] = static_cast<uint8_t>(sum);
    ack[5] = static_cast<uint8_t>(sum >> 8);
    io.responses.push_back(ack);

    atcl::ATCPLink link(io, 1);
    const atcl::Reply got = link.transact("HGfv", "", 1000);
    EXPECT_EQ(got.kind, atcl::ReplyKind::Ack);
    EXPECT_EQ(io.writes.size(), 2u);
}

TEST(AtcpLink, Type99IsNotRetried)
{
    ScriptTransport io;
    std::vector<uint8_t> pkt(20, 0);
    pkt[0] = static_cast<uint8_t>(~20);
    pkt[1] = static_cast<uint8_t>((~20) >> 8);
    pkt[2] = 3;
    pkt[3] = 99;
    pkt[10] = 1;
    pkt[12] = 2;
    std::memcpy(pkt.data() + 15, "nope", 5);
    const uint16_t sum = checksum(pkt);
    pkt[4] = static_cast<uint8_t>(sum);
    pkt[5] = static_cast<uint8_t>(sum >> 8);
    io.responses.push_back(pkt);
    atcl::ATCPLink link(io, 1);
    const atcl::Reply got = link.transact("HGfv", "", 1000);
    EXPECT_EQ(got.kind, atcl::ReplyKind::Nack);
    EXPECT_EQ(got.data, "nope");
    EXPECT_EQ(io.writes.size(), 1u);
}

TEST(AtcpLink, LongCommandIsTransportAndUnsent)
{
    ScriptTransport io;
    atcl::ATCPLink link(io, 1);
    const atcl::Reply got = link.transact(std::string(50, 'A'), "", 1000);
    EXPECT_EQ(got.kind, atcl::ReplyKind::Transport);
    EXPECT_TRUE(io.writes.empty());
}

TEST(AtcpLink, UnexpectedType65IsTransportWithTypeLogged)
{
    ScriptTransport io;
    std::vector<uint8_t> pkt(25, 0);
    pkt[0] = static_cast<uint8_t>(~pkt.size());
    pkt[1] = static_cast<uint8_t>((~static_cast<uint16_t>(pkt.size())) >> 8);
    pkt[2] = 3;
    pkt[3] = 65;
    pkt[10] = 1;
    pkt[12] = 2;
    std::memcpy(pkt.data() + 19, "body", 5);
    const uint16_t sum = checksum(pkt);
    pkt[4] = static_cast<uint8_t>(sum);
    pkt[5] = static_cast<uint8_t>(sum >> 8);
    io.responses.push_back(pkt);

    atcl::ATCPLink link(io, 1);
    const atcl::Reply got = link.transact("HGfv", "", 1000);
    EXPECT_EQ(got.kind, atcl::ReplyKind::Transport);
    EXPECT_NE(got.data.find("65"), std::string::npos);
    EXPECT_EQ(got.data.find("body"), std::string::npos);
    EXPECT_EQ(io.writes.size(), 1u);
}

TEST(AtcpCodec, DataPacketWithNoTextRoomDoesNotReadPastTheBuffer)
{
    std::vector<uint8_t> pkt(19, 0);
    pkt[0] = static_cast<uint8_t>(~19);
    pkt[1] = static_cast<uint8_t>((~19) >> 8);
    pkt[2] = 3;
    pkt[3] = 64;
    pkt[10] = 3;
    pkt[12] = 2;
    pkt[17] = 0xCC;
    pkt[18] = ';';
    putChecksum(pkt);

    std::vector<uint8_t> buf(pkt.size() + 5, 0);
    std::memcpy(buf.data(), pkt.data(), pkt.size());
    std::memcpy(buf.data() + pkt.size(), "PAST", 4);

    const atcl::AtcpDecoded got = atcl::decodePacket(buf.data(), pkt.size(), 3);
    EXPECT_EQ(got.kind, atcl::AtcpDecoded::Kind::Data);
    EXPECT_EQ(got.text, "");
}

TEST(AtcpCodec, RejectWithoutNulStopsAtPacketEnd)
{
    std::vector<uint8_t> pkt(20, 0);
    pkt[0] = static_cast<uint8_t>(~20);
    pkt[1] = static_cast<uint8_t>((~20) >> 8);
    pkt[2] = 3;
    pkt[3] = 99;
    pkt[10] = 4;
    pkt[12] = 2;
    std::memcpy(pkt.data() + 15, "noNUL", 5);
    putChecksum(pkt);

    std::vector<uint8_t> buf(pkt.size() + 3, 0);
    std::memcpy(buf.data(), pkt.data(), pkt.size());
    std::memcpy(buf.data() + pkt.size(), "QQ", 2);

    const atcl::AtcpDecoded got = atcl::decodePacket(buf.data(), pkt.size(), 4);
    EXPECT_EQ(got.kind, atcl::AtcpDecoded::Kind::Reject);
    EXPECT_EQ(got.text, "noNUL");
}

TEST(AtcpLink, FlushDropsStaleAckBeforeTheNextCommand)
{
    ScriptTransport io;
    /* write() must keep unread bytes, or it would hide a missing flush. */
    io.keepUnread = true;
    io.responses.push_back({});
    io.responses.push_back(dataPacket(2, "3.00"));

    atcl::ATCPLink link(io, 1);
    /* Spend sequence 1. The ACK for that command is not in the buffer yet. */
    EXPECT_EQ(link.transact("HGsm", "", 1000).kind, atcl::ReplyKind::Timeout);

    /* Script a stale ACK for sequence 1, then the data reply for sequence 2. */
    io.pending = ackPacket(1);
    io.pos = 0;

    const atcl::Reply got = link.transact("HGfv", "", 1000);
    EXPECT_EQ(got.kind, atcl::ReplyKind::Data);
    EXPECT_EQ(got.data, "3.00");
    ASSERT_EQ(io.writes.size(), 2u);
    EXPECT_EQ(io.writes[1][10], 2);
}