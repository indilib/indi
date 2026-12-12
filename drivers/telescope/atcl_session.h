/*
    Lock-step ATCL session.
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

    DOC-11 §1.1: the client must not send another command until the previous
    reply has fully arrived. Asynchronous messages may arrive between a
    command and its reply, never in the middle of a reply.
*/

#pragma once

#include "atcl_transport.h"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace atcl
{

constexpr uint8_t kEnter = 0xB1;
constexpr uint8_t kAck = 0x8F;
constexpr uint8_t kNack = 0xA5;
constexpr uint8_t kStatus = 0x9A;
constexpr uint8_t kWarning = 0x9B;
constexpr uint8_t kAlert = 0x9C;
constexpr uint8_t kInternalError = 0x9D;
constexpr uint8_t kSyntaxError = 0x9E;
constexpr uint8_t kVerify = 0xA0;
constexpr uint8_t kFraming = 0xA1;
constexpr uint8_t kOverrun = 0xA2;
constexpr uint8_t kChangeNotify = 0xAA;
constexpr uint8_t kAclAck = 0x06; /* Never transmit. Switches the controller into LX200 ACL mode. */

enum class AsyncKind
{
    Status,
    Warning,
    Alert,
    Internal,
    Syntax,
    Verify,
    Sscn
};

struct AsyncMessage
{
    AsyncKind kind = AsyncKind::Status;
    std::string text;
    std::string sscnMnemonic;
    std::string sscnValue;
    std::string sequence; /* packet-sequence letter, when present */
};

enum class ReplyKind
{
    Ack,
    Nack,
    Data,
    Timeout,
    Transport,
    Framing,
    Internal
};

struct Reply
{
    ReplyKind kind = ReplyKind::Timeout;
    std::string data;
    bool echoMismatch = false;
    bool retried = false; /* the controller reported a framing or overrun error and the command was sent again */
    std::vector<AsyncMessage> async;
};

class ATCLSession
{
    public:
        explicit ATCLSession(ATCLTransport &transport);

        using AsyncHandler = std::function<void(const AsyncMessage &)>;
        void setAsyncHandler(AsyncHandler handler);

        void setPacketSeq(bool enabled);
        bool packetSeq() const
        {
            return packetSeq_;
        }

        bool internalError() const
        {
            return internal_;
        }

        /* 0xB1 until 0x8F. Attempts are spaced by the per-try wait, which returns early on ACK. */
        bool enterATCL(int attempts, int perTryMs);

        Reply transact(std::string_view mnemonic, std::string_view param, int timeoutMs = 1000);

    private:
        Reply transactOnce(std::string_view mnemonic, std::string_view param, int timeoutMs);
        int readByte(uint8_t &b, int timeoutMs);
        bool readUntilSemicolon(std::string &body, int timeoutMs);
        void handleAsync(uint8_t prefix, std::vector<AsyncMessage> *bucket);
        void drainStale();
        char nextEcho();

        ATCLTransport &transport_;
        AsyncHandler onAsync_;
        bool packetSeq_ = false;
        bool internal_ = false;
        bool stale_ = false; /* a command timed out; its reply may still arrive */
        char echo_ = 'A';
        int echoIndex_ = 0;
};

const char *asyncKindName(AsyncKind kind);

} // namespace atcl
