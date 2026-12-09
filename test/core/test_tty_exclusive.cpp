/* SPDX-License-Identifier: LGPL-2.1-or-later */

// Regression: tty_connect() sets TIOCEXCL, and close() does not clear it.
//
// Linux (confirmed on 6.18, drivers/tty/tty_io.c) stores that as TTY_EXCLUSIVE
// and tty_release() never clears the bit. tty_reopen() then fails with EBUSY
// while the tty object still exists. A pty slave is kept alive by its master,
// so disconnecting the opener while the master stays open leaves the port
// unusable in this process. TIOCNXCL before close drops the flag.

#include <gtest/gtest.h>

#include "indicom.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>
#include <unistd.h>

#if defined(__APPLE__) || defined(__OpenBSD__) || defined(__NetBSD__)
#include <util.h>
#elif defined(__FreeBSD__)
#include <libutil.h>
#else
#include <pty.h>
#endif

namespace
{

class TtyExclusiveTest : public ::testing::Test
{
    protected:
        void SetUp() override
        {
            // Private config so nothing here touches the user's ~/.indi.
            m_Config = "/tmp/test_tty_exclusive_" + std::to_string(getpid()) + "_config.xml";
            setenv("INDICONFIG", m_Config.c_str(), 1);
            std::remove(m_Config.c_str());

            char name[128] = {0};
            ASSERT_EQ(0, openpty(&m_Master, &m_Slave, name, nullptr, nullptr)) << strerror(errno);
            m_Name = name;
        }

        void TearDown() override
        {
            if (m_Slave >= 0)
                close(m_Slave);
            if (m_Master >= 0)
                close(m_Master);
            std::remove(m_Config.c_str());
        }

        // Close and forget. The destructor must not close the same fd again.
        struct OpenPort
        {
            int fd {-1};
            ~OpenPort()
            {
                if (fd >= 0)
                    tty_disconnect(fd);
            }
        };

        int m_Master {-1};
        int m_Slave {-1};
        std::string m_Name;
        std::string m_Config;
};

TEST_F(TtyExclusiveTest, ReopenWhileMasterHeld)
{
    ASSERT_FALSE(m_Name.empty());

    OpenPort first;
    ASSERT_EQ(TTY_OK, tty_connect(m_Name.c_str(), 9600, 8, 0, 1, &first.fd));
    ASSERT_GT(first.fd, 0);

    ASSERT_EQ(TTY_OK, tty_disconnect(first.fd));
    first.fd = -1;

    // Master and the original slave fd are still open, so the tty object lives.
    OpenPort second;
    EXPECT_EQ(TTY_OK, tty_connect(m_Name.c_str(), 9600, 8, 0, 1, &second.fd))
            << "errno " << errno << " (" << strerror(errno) << ")";
    EXPECT_GT(second.fd, 0);
}

}

int main(int argc, char **argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
