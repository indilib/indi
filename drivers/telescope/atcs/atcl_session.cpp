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

#include <chrono>

namespace atcl
{
namespace
{

using clock = std::chrono::steady_clock;

bool prefixKind(uint8_t b, AsyncKind &kind)
{
    switch (b)
    {
        case kStatus:
            kind = AsyncKind::Status;
            return true;
        case kWarning:
            kind = AsyncKind::Warning;
            return true;
        case kAlert:
            kind = AsyncKind::Alert;
            return true;
        case kInternalError:
            kind = AsyncKind::Internal;
            return true;
        case kSyntaxError:
            kind = AsyncKind::Syntax;
            return true;
        case kVerify:
            kind = AsyncKind::Verify;
            return true;
        case kChangeNotify:
            kind = AsyncKind::Sscn;
            return true;
        default:
            return false;
    }
}

void stripSequence(std::string &body, std::string &sequence, bool packetSeq)
{
    const auto nul = body.find('\0');
    if (nul != std::string::npos)
    {
        sequence = body.substr(nul + 1);
        body.resize(nul);
        return;
    }
    /* Q8: whether a literal NUL is on the wire is undocumented. Only strip a
       trailing a-z when packet sequencing is on AND the body is longer than
       one character, so a value of "a" is preserved. SSCN values we care about
       ("Yes", "No", "Sidereal", angles) do not end in a single sequence letter
       that we would confuse with data when the NUL is absent — if the NUL is
       missing we leave the body intact and let the caller see the raw text. */
    (void)packetSeq;
}

void parseSscn(AsyncMessage &msg)
{
    if (msg.text.size() < 5 || msg.text[4] != '=')
        return;
    msg.sscnMnemonic = msg.text.substr(0, 4);
    msg.sscnValue = msg.text.substr(5);
}

} // namespace

const char *asyncKindName(AsyncKind kind)
{
    switch (kind)
    {
        case AsyncKind::Status:
            return "status";
        case AsyncKind::Warning:
            return "warning";
        case AsyncKind::Alert:
            return "alert";
        case AsyncKind::Internal:
            return "internal";
        case AsyncKind::Syntax:
            return "syntax";
        case AsyncKind::Verify:
            return "verify";
        case AsyncKind::Sscn:
            return "sscn";
    }
    return "async";
}

ATCLSession::ATCLSession(ATCLTransport &transport) : transport_(transport) {}

void ATCLSession::setAsyncHandler(AsyncHandler handler)
{
    onAsync_ = std::move(handler);
}

void ATCLSession::setPacketSeq(bool enabled)
{
    packetSeq_ = enabled;
}

char ATCLSession::nextEcho()
{
    echo_ = static_cast<char>('A' + (echoIndex_ % 26));
    ++echoIndex_;
    return echo_;
}

int ATCLSession::readByte(uint8_t &b, int timeoutMs)
{
    return transport_.readSome(&b, 1, timeoutMs);
}

bool ATCLSession::readUntilSemicolon(std::string &body, int timeoutMs)
{
    const auto deadline = clock::now() + std::chrono::milliseconds(timeoutMs);
    body.clear();
    while (clock::now() < deadline)
    {
        const int left = static_cast<int>(
                             std::chrono::duration_cast<std::chrono::milliseconds>(deadline - clock::now()).count());
        uint8_t b = 0;
        const int n = readByte(b, left > 0 ? left : 0);
        if (n < 0)
            return false;
        if (n == 0)
            return false;
        if (b == ';')
            return true;
        if (body.size() < 256)
            body.push_back(static_cast<char>(b));
    }
    return false;
}

void ATCLSession::handleAsync(uint8_t prefix, std::vector<AsyncMessage> *bucket)
{
    AsyncKind kind = AsyncKind::Status;
    prefixKind(prefix, kind);
    AsyncMessage msg;
    msg.kind = kind;
    std::string body;
    if (!readUntilSemicolon(body, 1000))
    {
        msg.text = body;
    }
    else
    {
        stripSequence(body, msg.sequence, packetSeq_);
        msg.text = body;
        if (kind == AsyncKind::Sscn)
            parseSscn(msg);
    }
    if (kind == AsyncKind::Internal)
        internal_ = true;
    if (bucket)
        bucket->push_back(msg);
    if (onAsync_)
        onAsync_(msg);
}

bool ATCLSession::enterATCL(int attempts, int perTryMs)
{
    for (int attempt = 0; attempt < attempts; ++attempt)
    {
        transport_.flushInput();
        const uint8_t enter = kEnter;
        if (!transport_.write(&enter, 1))
            return false;

        const auto deadline = clock::now() + std::chrono::milliseconds(perTryMs);
        while (clock::now() < deadline)
        {
            const int left = static_cast<int>(
                                 std::chrono::duration_cast<std::chrono::milliseconds>(deadline - clock::now()).count());
            uint8_t b = 0;
            const int n = readByte(b, left > 0 ? left : 0);
            if (n <= 0)
                break;
            if (b == kAck)
                return true;
            AsyncKind kind;
            if (prefixKind(b, kind))
            {
                handleAsync(b, nullptr);
                if (internal_)
                    return false;
                continue;
            }
            /* Junk or an ACL byte. Keep scanning for ACK within this attempt. */
        }
    }
    return false;
}

Reply ATCLSession::transact(std::string_view mnemonic, std::string_view param, int timeoutMs)
{
    Reply reply = transactOnce(mnemonic, param, timeoutMs);
    if (reply.kind == ReplyKind::Framing)
    {
        /* DOC-11 §2.11.4: flush and resend the unanswered command. */
        transport_.flushInput();
        reply = transactOnce(mnemonic, param, timeoutMs);
        reply.retried = true;
    }
    return reply;
}

/* Discard what a timed-out command left behind, so it is not read as the next reply.
   Asynchronous messages are still delivered. */
void ATCLSession::drainStale()
{
    uint8_t b = 0;
    while (readByte(b, 0) > 0)
    {
        AsyncKind kind;
        if (prefixKind(b, kind))
            handleAsync(b, nullptr);
    }
}

Reply ATCLSession::transactOnce(std::string_view mnemonic, std::string_view param, int timeoutMs)
{
    Reply reply;
    if (stale_)
    {
        drainStale();
        stale_ = false;
    }
    if (mnemonic.size() != 4 || internal_)
    {
        reply.kind = internal_ ? ReplyKind::Internal : ReplyKind::Transport;
        return reply;
    }

    std::string frame;
    frame.reserve(8 + param.size());
    frame.push_back('!');
    frame.append(mnemonic);
    frame.append(param);
    char echo = 0;
    if (packetSeq_)
    {
        echo = nextEcho();
        frame.push_back(echo);
    }
    frame.push_back(';');

    /* Refuse the ACL enter byte even if a caller assembles one. */
    if (frame.size() == 1 && static_cast<uint8_t>(frame[0]) == kAclAck)
    {
        reply.kind = ReplyKind::Transport;
        return reply;
    }

    if (!transport_.write(reinterpret_cast<const uint8_t *>(frame.data()), frame.size()))
    {
        reply.kind = ReplyKind::Transport;
        return reply;
    }

    const auto deadline = clock::now() + std::chrono::milliseconds(timeoutMs);
    std::string data;
    bool inData = false;
    while (clock::now() < deadline)
    {
        const int left = static_cast<int>(
                             std::chrono::duration_cast<std::chrono::milliseconds>(deadline - clock::now()).count());
        uint8_t b = 0;
        const int n = readByte(b, left > 0 ? left : 0);
        if (n < 0)
        {
            reply.kind = ReplyKind::Transport;
            return reply;
        }
        if (n == 0)
        {
            stale_ = true;
            reply.kind = ReplyKind::Timeout;
            return reply;
        }

        if (!inData && b >= 0x80)
        {
            if (b == kAck)
            {
                reply.kind = ReplyKind::Ack;
                return reply;
            }
            if (b == kNack)
            {
                reply.kind = ReplyKind::Nack;
                /* The NACK reason is an async message. It may already have been
                   collected, or it may still be in the UART buffer. Peek briefly
                   so the failing command can log it. A later command is not in
                   flight, so this cannot steal a reply. */
                const auto extra = clock::now() + std::chrono::milliseconds(40);
                while (clock::now() < extra)
                {
                    const int peek = static_cast<int>(
                                         std::chrono::duration_cast<std::chrono::milliseconds>(extra - clock::now()).count());
                    uint8_t nbyte = 0;
                    const int nr = readByte(nbyte, peek > 0 ? peek : 0);
                    if (nr <= 0)
                        break;
                    AsyncKind peekKind;
                    if (prefixKind(nbyte, peekKind))
                        handleAsync(nbyte, &reply.async);
                    else
                        break;
                }
                return reply;
            }
            if (b == kFraming || b == kOverrun)
            {
                reply.kind = ReplyKind::Framing;
                return reply;
            }
            AsyncKind kind;
            if (prefixKind(b, kind))
            {
                handleAsync(b, &reply.async);
                if (internal_)
                {
                    reply.kind = ReplyKind::Internal;
                    return reply;
                }
                continue;
            }
            reply.kind = ReplyKind::Framing;
            return reply;
        }

        if (!inData && b == ';')
            continue; /* Extra ';' characters are ignored (DOC-11 §1.2). */

        inData = true;
        if (b == ';')
        {
            if (packetSeq_)
            {
                if (!data.empty() && data.back() == echo)
                    data.pop_back();
                else
                {
                    /* This answers some other command. Drop it and keep waiting for ours. */
                    reply.echoMismatch = true;
                    data.clear();
                    inData = false;
                    continue;
                }
            }
            reply.kind = ReplyKind::Data;
            reply.data = data;
            return reply;
        }
        if (data.size() < 512)
            data.push_back(static_cast<char>(b));
    }

    stale_ = true;
    reply.kind = ReplyKind::Timeout;
    return reply;
}

} // namespace atcl
