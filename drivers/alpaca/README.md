# INDI Alpaca Server

The INDI Alpaca Server is a bridge that allows ASCOM Alpaca clients to connect to INDI devices. It provides an Alpaca REST API server that translates Alpaca requests to INDI commands and vice versa.

## Features

- Automatic discovery of INDI devices
- Support for telescopes/mounts, cameras and focusers (with more device types planned)
- Full implementation of the Alpaca REST API
- ASCOM Alpaca Discovery Protocol support for network device discovery
- Configurable server settings

## Installation

### Dependencies

- INDI Library
- C++11 compatible compiler
- CMake
- httplib (included)

### Building

```bash
mkdir build
cd build
cmake ..
make
sudo make install
```

## Usage

Start the INDI server with your devices:

```bash
indiserver indi_simulator_telescope
```

Then start the Alpaca server:

```bash
indi_alpaca_server
```

The Alpaca server will start automatically when the driver is connected, after a configurable startup delay (default: 3 seconds). This delay allows time for the INDI server to start. Each INDI device will be made available through Alpaca as soon as it is fully initialized and its driver interface is defined. By default, the server listens on port 11111, and the discovery service listens on port 32227. You can configure these settings in the INDI control panel under the Options tab.

## Supported Devices

Currently, the following INDI device types are supported:

- Telescopes/Mounts (Alpaca `telescope`)
- Cameras (Alpaca `camera`)
- Focusers (Alpaca `focuser`)

Support for the following device types is planned:

- Filter Wheels
- Domes

An INDI device is served as one Alpaca device for each supported interface its driver reports. A mount with a focuser
port, such as OnStep, is served as an Alpaca `telescope` and an Alpaca `focuser`. Alpaca numbers devices from 0
within each device type.

### Focusers

Focusers are served as ASCOM Alpaca focusers (IFocuserV3), from the standard INDI focuser properties:

| Alpaca | INDI |
|---|---|
| `Absolute`, `Position`, `MaxStep` | `ABS_FOCUS_POSITION` (`Position` is not implemented on a relative focuser) |
| `Move` | `ABS_FOCUS_POSITION`, or on a relative focuser `FOCUS_MOTION` then `REL_FOCUS_POSITION` |
| `MaxIncrement` | the smaller of the `REL_FOCUS_POSITION` and `ABS_FOCUS_POSITION` maximums |
| `IsMoving` | true from `Move` until the driver reports the move done or failed |
| `Halt` | `FOCUS_ABORT_MOTION` |
| `Temperature` | `FOCUS_TEMPERATURE`, if the driver defines it |

`StepSize` and temperature compensation have no standard INDI property and are reported as not implemented. A focuser
that moves only by direction and time, without steps, cannot be moved through Alpaca.

Setting `Connected` to true connects the INDI device if it is not connected yet. Setting it to false does not
disconnect the INDI device, which may also be serving a mount or other INDI clients such as KStars/Ekos.

## Alpaca API

The server implements the ASCOM Alpaca API as defined at https://ascom-standards.org/api/

## Alpaca Discovery Protocol

The server implements the ASCOM Alpaca Discovery Protocol as defined at https://github.com/DanielVanNoord/AlpacaDiscoveryTests. This allows Alpaca clients to discover the server on the local network without knowing its IP address or port.

The discovery protocol works as follows:

1. Clients broadcast a UDP message containing "alpacadiscovery" to port 32227
2. The server responds with a JSON message containing the Alpaca API port: `{"AlpacaPort": 11111}`
3. Clients can then connect to the server using the IP address from the response and the provided port

The discovery protocol supports both IPv4 broadcast and IPv6 multicast for maximum compatibility.

### Management API

- `/management/apiversions` - Return supported API versions
- `/management/v1/description` - Return server description
- `/management/v1/configureddevices` - Return list of configured devices

### Device API

- `/api/v1/{device_type}/{device_number}/{method}` - Device-specific methods

## License

This project is licensed under the GNU General Public License v2.0.
