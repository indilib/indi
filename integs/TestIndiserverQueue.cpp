/* Tests of the send queue of indiserver (MsgQueue).
 * Copyright (C) 2026 Axel Pospischil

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

// Tests of the per client send queue of indiserver (MsgQueue): its size accounting and the cost of
// handling a long backlog, with plain messages, inline BLOBs and attached BLOBs mixed together.

#include <algorithm>
#include <chrono>
#include <ctype.h>
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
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

// Blob payloads are all zero bytes, so their base64 text is a run of 'A' and easy to check.
const ssize_t InlineBlobBytes = 3 * 1024;
const ssize_t AttachedBlobBytes = 3 * 8192;

// Attached blobs need shared memory buffers, which the test harness cannot allocate without it (macOS)
#ifdef ENABLE_INDI_SHARED_MEMORY
const bool AttachedBlobsSupported = true;
#else
const bool AttachedBlobsSupported = false;
#endif

// Starts indiserver (own port, own socket path) with the given queue limit in MB and one fake driver.
void startServer(IndiServerController &server, DriverMock &driver, int maxQueueMB)
{
    setupSigPipe();
    driver.setup();

    std::vector<std::string> args = { "-p", std::to_string(server.getTcpPort()), "-r", "0", "-m", std::to_string(maxQueueMB) };
#ifdef ENABLE_INDI_SHARED_MEMORY
    args.push_back("-u");
    args.push_back(server.getUnixSocketPath());
#endif
    args.push_back(FAKEDRIVER_PATH);
    server.start(args);

    driver.waitEstablish();
    driver.cnx.expectXml("<getProperties version='1.7'/>");
}

// Every client has asked for all properties and for blobs; the driver sees one getProperties per client
// and defines its properties.
void sendDefinitions(DriverMock &driver, int clients)
{
    for (int i = 0; i < clients; ++i)
        driver.cnx.expectXml("<getProperties version='1.7'/>");
    driver.cnx.send("<defNumberVector device='fakedev1' name='numprop' label='n' group='g' state='Idle' perm='ro' timeout='100' timestamp='2018-01-01T00:00:00'>\n"
                    "<defNumber name='v' label='v' format='%g' min='0' max='1e9' step='1'>0</defNumber>\n"
                    "</defNumberVector>\n");
    driver.cnx.send("<defBLOBVector device='fakedev1' name='testblob' label='b' group='g' state='Idle' perm='ro' timeout='100' timestamp='2018-01-01T00:00:00'>\n"
                    "<defBLOB name='content' label='content'/>\n"
                    "</defBLOBVector>\n");
}

std::string numberMessage(int seq)
{
    return "<setNumberVector device='fakedev1' name='numprop' state='Ok' timestamp='2018-01-01T00:01:00'>\n"
           "<oneNumber name='v'>" + std::to_string(seq) + "</oneNumber>\n"
           "</setNumberVector>\n";
}

void driverSendNumber(DriverMock &driver, int seq)
{
    driver.cnx.send(numberMessage(seq));
}

void driverSendInlineBlob(DriverMock &driver, int seq)
{
    // base64 of InlineBlobBytes zero bytes
    std::string text(InlineBlobBytes / 3 * 4, 'A');
    driver.cnx.send("<setBLOBVector device='fakedev1' name='testblob' timestamp='2018-01-01T00:01:00'>\n"
                    "<oneBLOB name='b" + std::to_string(seq) + "' size='" + std::to_string(InlineBlobBytes) + "' format='.fits'>\n"
                    + text + "\n</oneBLOB>\n</setBLOBVector>\n");
}

void driverSendAttachedBlob(DriverMock &driver, int seq)
{
    SharedBuffer fd;
    fd.allocate(AttachedBlobBytes);   // a new shared buffer is zero filled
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
            driverSendNumber(driver, seq);
    }
    return first + count;
}

// Seconds until the server has taken in one burst of plain messages, the fastest of several such bursts.
// The burst is written in one piece, so the time is spent in the server and not in this program.
double fastestBurst(DriverMock &driver, int count, int bursts)
{
    std::string burst;
    for (int i = 0; i < count; ++i)
        burst += numberMessage(i);

    double fastest = 0;
    for (int b = 0; b < bursts; ++b)
    {
        auto start = std::chrono::steady_clock::now();
        driver.cnx.send(burst);
        driver.ping();
        double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        fastest = b == 0 ? seconds : std::min(fastest, seconds);
    }
    return fastest;
}

// What a client saw: the sequence number of each message in arrival order, and whether it was a blob.
struct Seen
{
    int seq;
    bool blob;
    bool blobIntact;
};

int connectRaw(const IndiServerController &server)
{
    int fd = tcpSocketConnect("127.0.0.1", server.getTcpPort());
    const std::string hello = "<getProperties version='1.7'/>\n<enableBLOB>Also</enableBLOB>\n";
    EXPECT_EQ(::write(fd, hello.data(), hello.size()), (ssize_t)hello.size());
    return fd;
}

// Reads from fd until the stream holds `messages` complete set*Vector messages (returns true) or fd is
// closed or there was no data for timeoutMs (returns false). Everything read is appended to `data`.
bool readMessages(int fd, std::string &data, size_t messages, int timeoutMs)
{
    auto count = [&]()
    {
        size_t n = 0, pos = 0;
        while ((pos = data.find("</set", pos)) != std::string::npos)
        {
            ++n;
            pos += 5;
        }
        return n;
    };
    char buf[65536];
    while (count() < messages)
    {
        struct pollfd p = { fd, POLLIN, 0 };
        if (poll(&p, 1, timeoutMs) <= 0)
            return false;
        ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n <= 0)
            return false;
        data.append(buf, n);
    }
    return true;
}

std::vector<Seen> parseMessages(const std::string &data)
{
    std::vector<Seen> out;
    size_t pos = 0;
    while (true)
    {
        size_t n = data.find("<oneNumber name=\"v\">", pos);
        size_t b = data.find("<oneBLOB name=\"b", pos);
        if (n == std::string::npos && b == std::string::npos)
            break;
        if (n != std::string::npos && (b == std::string::npos || n < b))
        {
            pos = n + 20;
            out.push_back({ atoi(data.c_str() + pos), false, true });
        }
        else
        {
            pos = b + 16;
            Seen s = { atoi(data.c_str() + pos), true, false };
            size_t sizeAt = data.find("size=\"", pos);
            size_t textAt = data.find(">", pos);
            size_t endAt = data.find("</oneBLOB>", pos);
            if (sizeAt != std::string::npos && textAt != std::string::npos && endAt != std::string::npos)
            {
                size_t bytes = atol(data.c_str() + sizeAt + 6);
                size_t chars = 0;
                bool foreign = false;   // anything but 'A' and white space (the server wraps base64 lines)
                for (size_t i = textAt + 1; i < endAt; ++i)
                {
                    if (data[i] == 'A')
                        ++chars;
                    else if (!isspace((unsigned char)data[i]))
                        foreign = true;
                }
                s.blobIntact = !foreign && chars == bytes / 3 * 4;
            }
            out.push_back(s);
            pos = endAt == std::string::npos ? pos : endAt;
        }
    }
    return out;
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

// The accounting of the queue size has to stay exact while plain messages, inline blobs and attached
// blobs come and go. A reading client with bursts far below the queue limit must never be shut down,
// however much traffic adds up over time, and a client that does not read must be shut down once its
// backlog passes the limit.
TEST(IndiserverQueue, SizeAccountingWithMixedMessagesAndBlobs)
{
    const int Rounds = 80;
    const int PerRound = 200;

    DriverMock fakeDriver;
    IndiServerController indiServer;
    startServer(indiServer, fakeDriver, 1);   // 1 MB queue limit

    int reader = connectRaw(indiServer);
    int stalled = connectRaw(indiServer);
    sendDefinitions(fakeDriver, 2);
    fakeDriver.ping();

    std::string data;
    int seq = 0;
    size_t total = 0;
    for (int round = 0; round < Rounds; ++round)
    {
        int first = seq;
        seq = driverSendMixed(fakeDriver, first, PerRound);
        fakeDriver.ping();

        ASSERT_TRUE(readMessages(reader, data, PerRound, 5000)) << "reader lost messages in round " << round;
        auto seen = parseMessages(data);
        ASSERT_EQ((int)seen.size(), PerRound) << "round " << round;
        for (int i = 0; i < PerRound; ++i)
        {
            EXPECT_EQ(seen[i].seq, first + i) << "round " << round << " position " << i;
            EXPECT_TRUE(seen[i].blobIntact) << "blob " << seen[i].seq << " damaged";
        }
        total += data.size();
        data.clear();
    }

    // Many times the limit has passed through the reader's queue in total, in bursts far below it
    fprintf(stderr, "%zu bytes went through the reader's queue\n", total);
    EXPECT_GT(total, 3u * 1024 * 1024);

    // The reader still works
    const std::string ping = "<pingRequest uid='77'/>\n";
    ASSERT_EQ(::write(reader, ping.data(), ping.size()), (ssize_t)ping.size());
    std::string reply;
    char buf[256];
    struct pollfd p = { reader, POLLIN, 0 };
    ASSERT_GT(poll(&p, 1, 5000), 0);
    ssize_t n = ::read(reader, buf, sizeof(buf));
    ASSERT_GT(n, 0);
    reply.assign(buf, n);
    EXPECT_NE(reply.find("pingReply"), std::string::npos);

    // The client that never read has seen all of it queued, far more than 1 MB, and has been shut down
    size_t bytesBeforeClose = 0;
    EXPECT_TRUE(closedByServer(stalled, 5000, bytesBeforeClose)) << "client with a backlog over the limit was not shut down";
    fprintf(stderr, "stalled client received %zu bytes before the server shut it down\n", bytesBeforeClose);

    close(reader);
    close(stalled);
    fakeDriver.terminateDriver();
    indiServer.waitProcessEnd(1);
}

// A burst of messages must not take much longer because a client already has a long queue. A client that
// does not read keeps its whole backlog in the server. The same burst is timed before and after the backlog
// has built up. If the queue size is recomputed for every message, the second time is many times the first.
// Comparing the two times works on fast and on slow machines alike.
TEST(IndiserverQueue, LongBacklogIsCheap)
{
    const int Backlog = 30000;
    const int Burst = 2000;
    const int Bursts = 5;
    const double MaxSlowdown = 4.0;

    DriverMock fakeDriver;
    IndiServerController indiServer;
    startServer(indiServer, fakeDriver, 1024);

    int stalled = connectRaw(indiServer);
    sendDefinitions(fakeDriver, 1);
    fakeDriver.ping();

    double shortQueue = fastestBurst(fakeDriver, Burst, Bursts);
    driverSendMixed(fakeDriver, 0, Backlog);
    fakeDriver.ping();
    double longQueue = fastestBurst(fakeDriver, Burst, Bursts);

    fprintf(stderr, "burst of %d messages: %.1f ms with a short queue, %.1f ms behind %d queued messages\n",
            Burst, shortQueue * 1000, longQueue * 1000, Backlog);

    EXPECT_LT(longQueue, MaxSlowdown * shortQueue);

    close(stalled);
    fakeDriver.terminateDriver();
    indiServer.waitProcessEnd(1);
}
