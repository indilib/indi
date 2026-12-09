# Astrometric ATCS

`indi_atcs_telescope` drives an Astrometric PrimeTCS-Ui (or an older SkyWalker) over USB serial at 115200 8N1 and over Ethernet. The INDI device is **Astrometric ATCS**, in the Telescopes group, manufacturer **Astrometric** (the same name as DomePro2).

The driver is telescope-only. It does not drive a dome, focuser, rotator, or filter wheel, and it does not send factory reset, bootloader, or hard-limit override commands.

## ATCP passcode

Ethernet uses ATCP on TCP port 399. The passcode is the Connection-tab property `ATCS_NET_PASSCODE`.

That value is stored in **plain text** in the INDI configuration file (usually `~/.indi/Astrometric ATCS_config.xml`) and in the read-write property. Anyone who can read the config file or the INDI property can read the passcode. The controller has no separate secret store for it. Set a passcode other than the factory value `0xFFFF0000` before connecting over TCP, and treat the config file as sensitive.

Address, subnet, gateway, and passcode are written to the controller only while USB is the live connection. Power-cycle the controller after changing them.

## Park

Parking uses the standard `TELESCOPE_PARK` property (Park and Unpark). Marking the current position as park is `TELESCOPE_PARK_OPTION` / `PARK_CURRENT`, which calls `SetCurrentPark()` and sends the controller's mark-park command. The mount must be idle or tracking, which is the base-class rule for that property.
