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

#include "atcl_transport.h"

#include <cerrno>
#include <cstring>
#include <poll.h>
#include <unistd.h>

#include <termios.h>

namespace atcl
{

FdTransport::FdTransport(int fd) : fd_(fd) {}

bool FdTransport::write(const uint8_t *data, std::size_t n)
{
    std::size_t off = 0;
    while (off < n)
    {
        const ssize_t w = ::write(fd_, data + off, n - off);
        if (w < 0)
        {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (w == 0)
            return false;
        off += static_cast<std::size_t>(w);
    }
    return true;
}

int FdTransport::readSome(uint8_t *data, std::size_t cap, int timeoutMs)
{
    if (cap == 0)
        return 0;
    pollfd pfd {};
    pfd.fd = fd_;
    pfd.events = POLLIN;
    const int rc = ::poll(&pfd, 1, timeoutMs);
    if (rc == 0)
        return 0;
    if (rc < 0)
        return errno == EINTR ? 0 : -1;
    const ssize_t n = ::read(fd_, data, cap);
    if (n < 0)
    {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
            return 0;
        return -1;
    }
    if (n == 0)
        return -1;
    return static_cast<int>(n);
}

void FdTransport::flushInput()
{
    if (tcflush(fd_, TCIFLUSH) == 0)
        return;
    uint8_t junk[64];
    while (readSome(junk, sizeof(junk), 0) > 0)
    {
    }
}

bool ATCPTransport::open(const std::string &host, int port, uint32_t passcode)
{
    (void)host;
    (void)port;
    (void)passcode;
    reason_ = "ATCP is not implemented. DOC-39 §2.5 does not specify the TCP port, "
              "framing, or how the 32-bit passcode is presented (design questions Q1-Q3).";
    return false;
}

bool ATCPTransport::write(const uint8_t *, std::size_t)
{
    return false;
}

int ATCPTransport::readSome(uint8_t *, std::size_t, int)
{
    return -1;
}

void ATCPTransport::flushInput() {}

} // namespace atcl
