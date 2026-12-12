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

#include "atcl_session.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace
{

class ScriptTransport : public atcl::ATCLTransport
{
    public:
        std::vector<std::vector<uint8_t>> responses;
        std::vector<std::vector<uint8_t>> writes;
        std::vector<uint8_t> pending;
        std::size_t pos = 0;
        bool keepUnread = false; /* a real port keeps late bytes; write() does not discard them */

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
            pending.clear();
            pos = 0;
        }
};

std::vector<uint8_t> bytes(const std::string &text)
{
    return std::vector<uint8_t>(text.begin(), text.end());
}

} // namespace

TEST(Session, EnterAndAck)
{
    ScriptTransport link;
    link.responses.push_back({atcl::kAck});
    atcl::ATCLSession session(link);
    EXPECT_TRUE(session.enterATCL(2, 50));
    ASSERT_EQ(link.writes.size(), 1u);
    EXPECT_EQ(link.writes[0], std::vector<uint8_t>({atcl::kEnter}));
}

TEST(Session, DataEchoAndAsyncBeforeReply)
{
    ScriptTransport link;
    std::vector<uint8_t> reply = {atcl::kStatus};
    auto status = bytes("GoTo completed;");
    reply.insert(reply.end(), status.begin(), status.end());
    auto body = bytes("12:00:00.0|10:00:00A;");
    reply.insert(reply.end(), body.begin(), body.end());
    link.responses.push_back(reply);

    atcl::ATCLSession session(link);
    session.setPacketSeq(true);
    std::vector<atcl::AsyncMessage> seen;
    session.setAsyncHandler([&](const atcl::AsyncMessage & msg)
    {
        seen.push_back(msg);
    });

    auto result = session.transact("CGa3", "");
    EXPECT_EQ(result.kind, atcl::ReplyKind::Data);
    EXPECT_EQ(result.data, "12:00:00.0|10:00:00");
    EXPECT_FALSE(result.echoMismatch);
    ASSERT_EQ(seen.size(), 1u);
    EXPECT_EQ(seen[0].kind, atcl::AsyncKind::Status);
    EXPECT_EQ(seen[0].text, "GoTo completed");
    ASSERT_FALSE(link.writes.empty());
    EXPECT_EQ(link.writes[0].front(), static_cast<uint8_t>('!'));
    EXPECT_EQ(link.writes[0].back(), static_cast<uint8_t>(';'));
    EXPECT_EQ(link.writes[0][link.writes[0].size() - 2], static_cast<uint8_t>('A'));
}

TEST(Session, NackKeepsFollowingWarning)
{
    ScriptTransport link;
    std::vector<uint8_t> reply = {atcl::kNack, atcl::kWarning};
    auto text = bytes("Warning: GoTo below GoTo Horizon requested;");
    reply.insert(reply.end(), text.begin(), text.end());
    link.responses.push_back(reply);
    atcl::ATCLSession session(link);
    auto result = session.transact("GTrn", "");
    EXPECT_EQ(result.kind, atcl::ReplyKind::Nack);
    ASSERT_EQ(result.async.size(), 1u);
    EXPECT_EQ(result.async[0].text, "Warning: GoTo below GoTo Horizon requested");
}

TEST(Session, SscnStripsNulAndSequence)
{
    ScriptTransport link;
    std::vector<uint8_t> reply = {atcl::kChangeNotify};
    auto text = bytes("AGak=Yes");
    reply.insert(reply.end(), text.begin(), text.end());
    reply.push_back(0);
    reply.push_back(static_cast<uint8_t>('a'));
    reply.push_back(static_cast<uint8_t>(';'));
    reply.push_back(atcl::kAck);
    link.responses.push_back(reply);
    atcl::ATCLSession session(link);
    session.setPacketSeq(true);
    auto result = session.transact("QEcn", "");
    EXPECT_EQ(result.kind, atcl::ReplyKind::Ack);
    ASSERT_EQ(result.async.size(), 1u);
    EXPECT_EQ(result.async[0].sscnMnemonic, "AGak");
    EXPECT_EQ(result.async[0].sscnValue, "Yes");
    EXPECT_EQ(result.async[0].sequence, "a");
}

TEST(Session, FramingIsRetried)
{
    ScriptTransport link;
    link.responses.push_back({atcl::kFraming});
    link.responses.push_back({atcl::kAck});
    atcl::ATCLSession session(link);
    auto result = session.transact("HGfv", "");
    EXPECT_EQ(result.kind, atcl::ReplyKind::Ack);
    EXPECT_EQ(link.writes.size(), 2u);
    /* DOC-11 2.11.4 asks for the retry to be logged, so the caller has to be told. */
    EXPECT_TRUE(result.retried);
}

TEST(Session, CleanReplyIsNotMarkedRetried)
{
    ScriptTransport link;
    link.responses.push_back({atcl::kAck});
    atcl::ATCLSession session(link);
    auto result = session.transact("HGfv", "");
    EXPECT_EQ(result.kind, atcl::ReplyKind::Ack);
    EXPECT_FALSE(result.retried);
}

TEST(Session, LateReplyIsNotTakenAsTheNextAnswer)
{
    ScriptTransport link;
    link.keepUnread = true;
    link.responses.push_back({});
    link.responses.push_back(bytes("NEW;"));
    atcl::ATCLSession session(link);
    EXPECT_EQ(session.transact("HGfv", "").kind, atcl::ReplyKind::Timeout);
    /* The first command's answer arrives after its timeout. */
    link.pending = bytes("OLD;");
    link.pos = 0;
    auto result = session.transact("HGsm", "");
    EXPECT_EQ(result.kind, atcl::ReplyKind::Data);
    EXPECT_EQ(result.data, "NEW");
}

TEST(Session, EchoMismatchIsDroppedNotUsed)
{
    ScriptTransport link;
    link.responses.push_back(bytes("staleZ;goodA;"));
    link.responses.push_back(bytes("wrongZ;"));
    atcl::ATCLSession session(link);
    session.setPacketSeq(true);
    auto result = session.transact("HGfv", "");
    EXPECT_EQ(result.kind, atcl::ReplyKind::Data);
    EXPECT_EQ(result.data, "good");
    EXPECT_TRUE(result.echoMismatch);
    auto only = session.transact("HGsm", "");
    EXPECT_EQ(only.kind, atcl::ReplyKind::Timeout);
    EXPECT_TRUE(only.data.empty());
    EXPECT_TRUE(only.echoMismatch);
}

TEST(Session, InternalErrorStopsTheSession)
{
    ScriptTransport link;
    std::vector<uint8_t> reply = {atcl::kInternalError};
    auto text = bytes("controller halted;");
    reply.insert(reply.end(), text.begin(), text.end());
    link.responses.push_back(reply);
    link.responses.push_back({atcl::kAck});
    atcl::ATCLSession session(link);
    auto first = session.transact("HGfv", "");
    EXPECT_EQ(first.kind, atcl::ReplyKind::Internal);
    EXPECT_TRUE(session.internalError());
    auto second = session.transact("HGfv", "");
    EXPECT_EQ(second.kind, atcl::ReplyKind::Internal);
    EXPECT_EQ(link.writes.size(), 1u);
}

TEST(Atcp, RefusesUndocumentedFraming)
{
    atcl::ATCPTransport tcp;
    EXPECT_FALSE(tcp.open("192.0.2.10", 0, 0xFFFF0000));
    EXPECT_FALSE(tcp.reason().empty());
    uint8_t b = 0;
    EXPECT_FALSE(tcp.write(&b, 1));
    EXPECT_EQ(tcp.readSome(&b, 1, 0), -1);
}
