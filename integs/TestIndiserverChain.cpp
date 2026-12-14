/* Tests of two chained indiservers: a far server that runs the driver and a near server that reaches
 * the device as fakedev1@host:port. Review test for the send queue accounting (MsgQueue).

    Copyright (C) 2026 Jasem Mutlaq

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

#include <algorithm>
#include <chrono>
#include <ctype.h>
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdexcept>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

#include "gtest/gtest.h"

#include "utils.h"

#include "DriverMock.h"
#include "IndiClientMock.h"
#include "IndiServerController.h"
#include "SharedBuffer.h"

namespace
{

const ssize_t InlineBlobBytes = 3 * 1024;
const ssize_t AttachedBlobBytes = 3 * 8192;

// Attached blobs need shared memory buffers, which the test harness cannot allocate without it (macOS)
#ifdef ENABLE_INDI_SHARED_MEMORY
const bool AttachedBlobsSupported = true;
#else
const bool AttachedBlobsSupported = false;
#endif

// Every blob has its own content, so a blob that is damaged, cut or swapped with another one is noticed.
unsigned char patternByte(int seq, size_t i)
{
    return (unsigned char)((seq * 131 + i * 7 + (i >> 8)) & 0xff);
}

std::string pattern(int seq, size_t bytes)
{
    std::string out(bytes, '\0');
    for (size_t i = 0; i < bytes; ++i)
        out[i] = (char)patternByte(seq, i);
    return out;
}

const char Base64Chars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64Encode(const std::string &in)
{
    std::string out;
    size_t i = 0;
    for (; i + 2 < in.size(); i += 3)
    {
        unsigned v = ((unsigned char)in[i] << 16) | ((unsigned char)in[i + 1] << 8) | (unsigned char)in[i + 2];
        out += Base64Chars[(v >> 18) & 63];
        out += Base64Chars[(v >> 12) & 63];
        out += Base64Chars[(v >> 6) & 63];
        out += Base64Chars[v & 63];
    }
    if (i + 1 == in.size())
    {
        unsigned v = (unsigned char)in[i] << 16;
        out += Base64Chars[(v >> 18) & 63];
        out += Base64Chars[(v >> 12) & 63];
        out += "==";
    }
    else if (i + 2 == in.size())
    {
        unsigned v = ((unsigned char)in[i] << 16) | ((unsigned char)in[i + 1] << 8);
        out += Base64Chars[(v >> 18) & 63];
        out += Base64Chars[(v >> 12) & 63];
        out += Base64Chars[(v >> 6) & 63];
        out += '=';
    }
    return out;
}

// Decodes base64 text, white space allowed anywhere. Returns false on a foreign character.
bool base64Decode(const std::string &in, size_t from, size_t to, std::string &out)
{
    unsigned acc = 0;
    int bits = 0;
    out.clear();
    for (size_t i = from; i < to; ++i)
    {
        char c = in[i];
        if (isspace((unsigned char)c) || c == '=')
            continue;
        const char *at = strchr(Base64Chars, c);
        if (!at || !c)
            return false;
        acc = (acc << 6) | (unsigned)(at - Base64Chars);
        bits += 6;
        if (bits >= 8)
        {
            bits -= 8;
            out += (char)((acc >> bits) & 0xff);
        }
    }
    return true;
}

const char *NumberDefinition =
    "<defNumberVector device='fakedev1' name='numprop' label='n' group='g' state='Idle' perm='rw' timeout='100' timestamp='2018-01-01T00:00:00'>\n"
    "<defNumber name='v' label='v' format='%g' min='0' max='1e9' step='1'>0</defNumber>\n"
    "</defNumberVector>\n";
const char *BlobDefinition =
    "<defBLOBVector device='fakedev1' name='testblob' label='b' group='g' state='Idle' perm='ro' timeout='100' timestamp='2018-01-01T00:00:00'>\n"
    "<defBLOB name='content' label='content'/>\n"
    "</defBLOBVector>\n";

#ifdef ENABLE_INDI_SHARED_MEMORY
// Two IndiServerController of one test program share their unix socket path, so the near server gets its own
std::string nearUnixSocketPath()
{
    return uniqueTestName("/tmp/indi-test-near-server");
}
#endif

// Starts the far server with the fake driver, then the near server that is chained to it for fakedev1.
// Returns once the link between the two servers is up.
void startChain(IndiServerController &farServer, IndiServerController &nearServer, DriverMock &driver, int maxQueueMB)
{
    setupSigPipe();
    driver.setup();

    std::vector<std::string> args = { "-p", std::to_string(farServer.getTcpPort()), "-r", "0", "-m", std::to_string(maxQueueMB) };
#ifdef ENABLE_INDI_SHARED_MEMORY
    args.push_back("-u");
    args.push_back(farServer.getUnixSocketPath());
#endif
    args.push_back(FAKEDRIVER_PATH);
    farServer.start(args);

    driver.waitEstablish();
    driver.cnx.expectXml("<getProperties version='1.7'/>");
    // The far server learns the device name from the first message of the driver
    driver.cnx.send(NumberDefinition);
    driver.cnx.send(BlobDefinition);
    driver.ping();

    args = { "-p", std::to_string(nearServer.getTcpPort()), "-r", "0", "-m", std::to_string(maxQueueMB) };
#ifdef ENABLE_INDI_SHARED_MEMORY
    args.push_back("-u");
    args.push_back(nearUnixSocketPath());
#endif
    args.push_back("fakedev1@127.0.0.1:" + std::to_string(farServer.getTcpPort()));
    nearServer.start(args);

    // The near server asks the far server for the device, and the far server passes that on to the driver
    driver.cnx.expectXml("<getProperties device='fakedev1' version='1.7'/>");
    driver.cnx.send(NumberDefinition);
    driver.cnx.send(BlobDefinition);
    driver.ping();
}

// The near server may not listen yet right after its start
int connectWhenReady(const IndiServerController &server)
{
    for (int i = 0; i < 500; ++i)
    {
        int fd = tcpSocketConnect("127.0.0.1", server.getTcpPort(), true);
        if (fd >= 0)
            return fd;
        usleep(10000);
    }
    throw std::runtime_error("near server does not accept connections");
}

// A client asks for blobs and then for all properties, in this order. Both servers keep the order, so once
// the driver sees the getProperties, blobs are enabled on the whole way from the driver to this client.
int connectRaw(const IndiServerController &nearServer, DriverMock &driver)
{
    int fd = connectWhenReady(nearServer);
    const std::string hello = "<enableBLOB>Also</enableBLOB>\n<getProperties version='1.7'/>\n";
    EXPECT_EQ(::write(fd, hello.data(), hello.size()), (ssize_t)hello.size());
    driver.cnx.expectXml("<getProperties version='1.7'/>");
    return fd;
}

std::string numberMessage(int seq)
{
    return "<setNumberVector device='fakedev1' name='numprop' state='Ok' timestamp='2018-01-01T00:01:00'>\n"
           "<oneNumber name='v'>" + std::to_string(seq) + "</oneNumber>\n"
           "</setNumberVector>\n";
}

void driverSendInlineBlob(DriverMock &driver, int seq)
{
    driver.cnx.send("<setBLOBVector device='fakedev1' name='testblob' timestamp='2018-01-01T00:01:00'>\n"
                    "<oneBLOB name='b" + std::to_string(seq) + "' size='" + std::to_string(InlineBlobBytes) + "' format='.fits'>\n"
                    + base64Encode(pattern(seq, InlineBlobBytes)) + "\n</oneBLOB>\n</setBLOBVector>\n");
}

void driverSendAttachedBlob(DriverMock &driver, int seq)
{
    SharedBuffer fd;
    fd.allocate(AttachedBlobBytes);
    std::string content = pattern(seq, AttachedBlobBytes);
    fd.write(content.data(), 0, content.size());
    driver.cnx.send("<setBLOBVector device='fakedev1' name='testblob' timestamp='2018-01-01T00:01:00'>\n"
                    "<oneBLOB name='b" + std::to_string(seq) + "' size='" + std::to_string(AttachedBlobBytes) +
                    "' format='.fits' attached='true'/>\n", fd);
    driver.cnx.send("</setBLOBVector>\n");
    fd.release();
    // The server has to take the attachment before the next one is sent
    driver.ping();
}

// One round of mixed traffic: numbers, inline blobs and attached blobs, numbered from first on.
int driverSendMixed(DriverMock &driver, int first, int count)
{
    for (int i = 0; i < count; ++i)
    {
        int seq = first + i;
        if (i % 20 == 7)
            driverSendInlineBlob(driver, seq);
        else if (AttachedBlobsSupported && i % 50 == 11)
            driverSendAttachedBlob(driver, seq);
        else
            driver.cnx.send(numberMessage(seq));
    }
    return first + count;
}

// What a client saw: the sequence number of each message in arrival order, and whether a blob has the
// content that the driver sent.
struct Seen
{
    int seq;
    bool blob;
    bool blobIntact;
    size_t blobBytes;
};

// Parses the complete messages in data, starting at pos, and moves pos behind the last complete one.
void parseMessages(const std::string &data, size_t &pos, std::vector<Seen> &out)
{
    while (true)
    {
        size_t n = data.find("<oneNumber name=\"v\">", pos);
        size_t b = data.find("<oneBLOB name=\"b", pos);
        if (n == std::string::npos && b == std::string::npos)
            return;
        if (n != std::string::npos && (b == std::string::npos || n < b))
        {
            size_t endAt = data.find("</setNumberVector>", n);
            if (endAt == std::string::npos)
                return;
            out.push_back({ atoi(data.c_str() + n + 20), false, true, 0 });
            pos = endAt;
        }
        else
        {
            size_t endAt = data.find("</oneBLOB>", b);
            if (endAt == std::string::npos)
                return;
            Seen s = { atoi(data.c_str() + b + 16), true, false, 0 };
            size_t sizeAt = data.find("size=\"", b);
            size_t textAt = data.find(">", b);
            if (sizeAt != std::string::npos && sizeAt < textAt && textAt < endAt)
            {
                s.blobBytes = atol(data.c_str() + sizeAt + 6);
                std::string content;
                s.blobIntact = base64Decode(data, textAt + 1, endAt, content) && content == pattern(s.seq, s.blobBytes);
            }
            out.push_back(s);
            pos = endAt;
        }
    }
}

// Reads from fd until `messages` complete messages were seen (true), or fd is closed or silent for
// timeoutMs (false).
bool readMessages(int fd, std::vector<Seen> &seen, size_t messages, int timeoutMs, size_t *bytes = nullptr)
{
    std::string data;
    size_t pos = 0;
    char buf[65536];
    while (seen.size() < messages)
    {
        struct pollfd p = { fd, POLLIN, 0 };
        if (poll(&p, 1, timeoutMs) <= 0)
            return false;
        ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n <= 0)
            return false;
        if (bytes)
            *bytes += n;
        data.append(buf, n);
        parseMessages(data, pos, seen);
        // Keep only what is not parsed yet
        data.erase(0, pos);
        pos = 0;
    }
    return true;
}

// True once the server has closed the connection (end of stream), reading and discarding what is left.
bool closedByServer(int fd, int timeoutMs, size_t &bytesBeforeClose)
{
    char buf[65536];
    bytesBeforeClose = 0;
    while (true)
    {
        struct pollfd p = { fd, POLLIN, 0 };
        if (poll(&p, 1, timeoutMs) <= 0)
            return false;
        ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n == 0)
            return true;
        if (n < 0)
            return errno == ECONNRESET;
        bytesBeforeClose += n;
    }
}

}

// Numbers, inline blobs and attached blobs travel driver -> far server -> near server -> client. Both servers
// run with a 1 MB queue limit. Every message must arrive in order with the content the driver sent, a client
// of the near server that does not read must be shut down by it, and the chain must keep working after that,
// in both directions.
TEST(IndiserverChain, MixedMessagesAndBlobsThroughTwoServers)
{
    const int Rounds = 60;
    const int PerRound = 200;

    DriverMock fakeDriver;
    IndiServerController farServer, nearServer;
    startChain(farServer, nearServer, fakeDriver, 1);

    int stalled = connectRaw(nearServer, fakeDriver);
    int reader = connectRaw(nearServer, fakeDriver);

    int seq = 0;
    size_t total = 0, blobs = 0, blobBytes = 0;
    for (int round = 0; round < Rounds; ++round)
    {
        int first = seq;
        seq = driverSendMixed(fakeDriver, first, PerRound);
        fakeDriver.ping();

        std::vector<Seen> seen;
        ASSERT_TRUE(readMessages(reader, seen, PerRound, 5000, &total)) << "reader lost messages in round " << round;
        ASSERT_EQ((int)seen.size(), PerRound) << "round " << round;
        for (int i = 0; i < PerRound; ++i)
        {
            ASSERT_EQ(seen[i].seq, first + i) << "round " << round << " position " << i;
            ASSERT_TRUE(seen[i].blobIntact) << "blob " << seen[i].seq << " damaged";
            if (seen[i].blob)
            {
                ++blobs;
                blobBytes += seen[i].blobBytes;
            }
        }
    }
    fprintf(stderr, "%zu bytes went through the chain to the reader, %zu blobs with %zu bytes\n", total, blobs, blobBytes);
    EXPECT_GT(total, 3u * 1024 * 1024);
    EXPECT_EQ(blobs, (size_t)Rounds * (AttachedBlobsSupported ? 14 : 10));

    // The client that never read is shut down by the near server
    size_t bytesBeforeClose = 0;
    EXPECT_TRUE(closedByServer(stalled, 5000, bytesBeforeClose)) << "client with a backlog over the limit was not shut down";
    fprintf(stderr, "stalled client received %zu bytes before the near server shut it down\n", bytesBeforeClose);

    // Client to driver, through both servers
    const std::string request = "<newNumberVector device='fakedev1' name='numprop'>\n"
                                "<oneNumber name='v'>\n42\n</oneNumber>\n"
                                "</newNumberVector>\n";
    ASSERT_EQ(::write(reader, request.data(), request.size()), (ssize_t)request.size());
    fakeDriver.cnx.expectXml("<newNumberVector device='fakedev1' name='numprop'>");
    fakeDriver.cnx.expectXml("<oneNumber name='v'>");
    fakeDriver.cnx.expect("\n42");
    fakeDriver.cnx.expectXml("</oneNumber>");
    fakeDriver.cnx.expectXml("</newNumberVector>");

    // And the chain still delivers after the shut down of the stalled client
    int first = seq;
    seq = driverSendMixed(fakeDriver, first, PerRound);
    fakeDriver.ping();
    std::vector<Seen> seen;
    ASSERT_TRUE(readMessages(reader, seen, PerRound, 5000));
    for (int i = 0; i < PerRound; ++i)
    {
        ASSERT_EQ(seen[i].seq, first + i);
        ASSERT_TRUE(seen[i].blobIntact);
    }

    close(reader);
    close(stalled);
    fakeDriver.terminateDriver();
    farServer.waitProcessEnd(1);
    // The near server has lost its only driver
    nearServer.waitProcessEnd(1);
}

#ifdef ENABLE_INDI_SHARED_MEMORY
// A local (unix socket) client of the near server gets every blob as a shared buffer: the far server sends
// blobs to the near server as base64, and the near server turns them into attachments again.
TEST(IndiserverChain, BlobsReachUnixClientAsSharedBuffers)
{
    DriverMock fakeDriver;
    IndiServerController farServer, nearServer;
    startChain(farServer, nearServer, fakeDriver, 64);

    close(connectWhenReady(nearServer));
    IndiClientMock client;
    client.connectUnix(nearUnixSocketPath());
    client.cnx.send("<enableBLOB>Also</enableBLOB>\n<getProperties version='1.7'/>\n");
    fakeDriver.cnx.expectXml("<getProperties version='1.7'/>");

    for (int seq = 0; seq < 40; ++seq)
    {
        bool attached = seq % 2;
        ssize_t bytes = attached ? AttachedBlobBytes : InlineBlobBytes;
        fakeDriver.cnx.send(numberMessage(seq));
        if (attached)
            driverSendAttachedBlob(fakeDriver, seq);
        else
            driverSendInlineBlob(fakeDriver, seq);
        fakeDriver.ping();

        client.cnx.expectXml("<setNumberVector device='fakedev1' name='numprop' state='Ok' timestamp='2018-01-01T00:01:00'>");
        client.cnx.expectXml("<oneNumber name='v'>");
        client.cnx.expect("\n" + std::to_string(seq));
        client.cnx.expectXml("</oneNumber>");
        client.cnx.expectXml("</setNumberVector>");

        client.cnx.allowBufferReceive(true);
        client.cnx.expectXml("<setBLOBVector device='fakedev1' name='testblob' timestamp='2018-01-01T00:01:00'>");
        std::string blobTag = "<oneBLOB name='b" + std::to_string(seq) + "' size='" + std::to_string(bytes) + "'";
        client.cnx.expectXml(blobTag + " format='.fits' attached='true'/>");
        client.cnx.expectXml("</setBLOBVector>");
        SharedBuffer received;
        client.cnx.expectBuffer(received);
        client.cnx.allowBufferReceive(false);

        ASSERT_GE(received.getSize(), bytes) << "blob " << seq;
        std::string content(bytes, '\0');
        ASSERT_EQ(::pread(received.getFd(), &content[0], bytes, 0), bytes) << "blob " << seq;
        ASSERT_TRUE(content == pattern(seq, bytes)) << "blob " << seq << " damaged";
    }

    fakeDriver.terminateDriver();
    farServer.waitProcessEnd(1);
    // The near server has lost its only driver
    nearServer.waitProcessEnd(1);
}
#endif

// Time for a burst of plain messages to travel through both servers to a client that reads. Reports the
// time, and checks that every message arrives in order.
TEST(IndiserverChain, BurstThroughTwoServers)
{
    const int Count = 20000;

    DriverMock fakeDriver;
    IndiServerController farServer, nearServer;
    startChain(farServer, nearServer, fakeDriver, 1024);

    int reader = connectRaw(nearServer, fakeDriver);

    std::string burst;
    for (int i = 0; i < Count; ++i)
        burst += numberMessage(i);

    auto start = std::chrono::steady_clock::now();
    fakeDriver.cnx.send(burst);
    std::vector<Seen> seen;
    ASSERT_TRUE(readMessages(reader, seen, Count, 120000)) << "only " << seen.size() << " messages arrived";
    double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    for (int i = 0; i < Count; ++i)
        ASSERT_EQ(seen[i].seq, i);
    fprintf(stderr, "%d messages through two servers in %.2f s\n", Count, seconds);

    close(reader);
    fakeDriver.terminateDriver();
    farServer.waitProcessEnd(1);
    // The near server has lost its only driver
    nearServer.waitProcessEnd(1);
}
