/*******************************************************************************
  Copyright(c) 2026 Andreas R.

 This library is free software; you can redistribute it and/or
 modify it under the terms of the GNU Library General Public
 License version 2 as published by the Free Software Foundation.

 This library is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 Library General Public License for more details.

 You should have received a copy of the GNU Library General Public License
 along with this library; see the file COPYING.LIB.  If not, write to
 the Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 Boston, MA 02110-1301, USA.
*******************************************************************************/

#pragma once

#include <string>
#include <vector>

/**
 * Names of USB serial ports that stay the same across reboots (Linux), used by Connection::Serial.
 *
 * The kernel numbers /dev/ttyUSB<n> and /dev/ttyACM<n> in the order the adapters are found, which can change at
 * every boot. udev adds /dev/serial/by-id/ links (vendor, product and serial number) and /dev/serial/by-path/
 * links (USB socket). Adapters without a unique serial number (e.g. two CH340 chips) share one by-id link, which
 * points to whichever was found last, so only by-path tells them apart.
 *
 * On other systems all functions return the port unchanged or nothing.
 * @a root is a prefix of /dev and /sys for unit tests, empty on a real system.
 */
namespace Connection
{
namespace SerialPorts
{
/** All USB serial ports, each under its stable name, sorted by name (so the order doesn't follow ttyUSB numbers). */
std::vector<std::string> list(const std::string &root = "");

/**
 * The stable name of a USB serial port: its by-id link if the adapter reports a serial number that no other
 * connected adapter shares, else its by-path link, else @a port.
 */
std::string stableName(const std::string &port, const std::string &root = "");

/**
 * The name to save after a successful connection: the stable name for a kernel device node or a by-id link shared
 * by identical adapters, @a port itself for anything else (custom udev names, by-path links, Bluetooth, ...).
 */
std::string nameToSave(const std::string &port, const std::string &root = "");

/**
 * The other ports a by-id link can stand for: identical adapters (same vendor, product and serial number, or none)
 * share one by-id link, which points to whichever was found last. So a by-id name saved while such an adapter was
 * the only one can lead to another device of the same kind once a second one is plugged in. Returns the stable
 * (by-path) names of the other identical adapters, empty for a by-id link that is still unique and any other port.
 */
std::vector<std::string> sharedLinkPorts(const std::string &port, const std::string &root = "");

/** Label for a by-path port, e.g. "USB Serial @ USB 3-1.2.1"; empty for any other port. */
std::string label(const std::string &port, const std::string &root = "");

/** USB vendor and product ID of the adapter behind a port, e.g. "1a86:7523"; empty if unknown. */
std::string adapterType(const std::string &port, const std::string &root = "");

/** True if both names lead to the same device. */
bool sameDevice(const std::string &a, const std::string &b);

/** True for a kernel device node like /dev/ttyUSB0 (not a symlink to one). */
bool isKernelNode(const std::string &port);

/**
 * True for a /dev/serial/by-path/ link: the port is saved under its USB socket because the adapter has no unique
 * serial number, so the device is found under another name if it is moved to another socket.
 */
bool isSocketName(const std::string &port, const std::string &root = "");

/**
 * The ports an auto search tries, in order, each other port twice (the second pass catches ports that were busy).
 * The likely ports come first, both passes of them before any other port is opened: the ports with the same adapter
 * type (@a knownType, else the type of the adapter now at @a configuredPort), or, if neither is known and
 * @a configuredPort is a by-path link, the other by-path ports. @a configuredPort itself is tried once more after
 * the first pass of the likely ports. Each group keeps its order. Without likely ports the order is the one of
 * earlier versions: all ports, @a configuredPort, all ports.
 */
std::vector<std::string> searchOrder(const std::vector<std::string> &ports, const std::string &configuredPort,
                                     const std::string &knownType, const std::string &root = "");
}
}
