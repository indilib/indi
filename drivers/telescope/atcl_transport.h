/*
    Byte transport for ATCL.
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

    USB serial is the byte transport. The driver opens it at 115200 8N1
    with no flow control, which is what Maestro 4 and PrimeTCS-Ui firmware
    4.00.103 use. DOC-11 §2.10 says 19200. ATCP framing, the TCP port, and
    the passcode are implemented in src/atcl_atcp.h. Firmware 4.00.103 does
    not emit SSCN (0xAA) on Ethernet, so the ATCP client polls. ATCPTransport
    stays a closed stub. The driver speaks ATCP with FdTransport and ATCPLink
    on the INDI TCP socket.
*/

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace atcl
{

class ATCLTransport
{
    public:
        virtual ~ATCLTransport() = default;

        /* Write the whole buffer. False on a short write or an OS error. */
        virtual bool write(const uint8_t *data, std::size_t n) = 0;

        /* Read up to cap bytes. >0 is a count, 0 is a timeout, -1 is an error or EOF. */
        virtual int readSome(uint8_t *data, std::size_t cap, int timeoutMs) = 0;

        virtual void flushInput() = 0;
};

class FdTransport : public ATCLTransport
{
    public:
        explicit FdTransport(int fd);

        bool write(const uint8_t *data, std::size_t n) override;
        int readSome(uint8_t *data, std::size_t cap, int timeoutMs) override;
        void flushInput() override;

    private:
        int fd_;
};

/* Closed stub. ATCP is implemented in src/atcl_atcp.h. */
class ATCPTransport : public ATCLTransport
{
    public:
        bool open(const std::string &host, int port, uint32_t passcode);

        bool write(const uint8_t *data, std::size_t n) override;
        int readSome(uint8_t *data, std::size_t cap, int timeoutMs) override;
        void flushInput() override;

        const std::string &reason() const
        {
            return reason_;
        }

    private:
        std::string reason_ = "see src/atcl_atcp.h";
};

} // namespace atcl
