#!/usr/bin/env python3

# Copyright (C) 2026 Ajai Sehgal
#
# This program is free software; you can redistribute it and/or
# modify it under the terms of the GNU Lesser General Public
# License as published by the Free Software Foundation; either
# version 2.1 of the License, or (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
# Lesser General Public License for more details.
#
# You should have received a copy of the GNU Lesser General Public License
# along with this program. If not, see <https://www.gnu.org/licenses/>.

"""Fail if the driver sources quote a factory or hard-limit-override setter.

Soft limits, the GoTo horizon, meridian avoidance, motors, encoders, backlash,
gearing, hard-limit angles, and hard-limit enables are writable. Factory reset,
loading a mount preset, the bootloader, and hard-limit override are not.
"""

import sys
from pathlib import Path

FORBIDDEN = [
    "HHlo", "HHlb",
    "QSfd", "NSdm", "HQfb", "HQpr",
]


def main():
    root = Path(sys.argv[1] if len(sys.argv) > 1 else "src")
    bad = []
    # The sources share drivers/telescope/ with the other mounts. Only the ATCS files are in scope.
    paths = []
    for prefix in ("atcl_", "atcs_"):
        paths.extend(root.glob(prefix + "*.cpp"))
        paths.extend(root.glob(prefix + "*.h"))
    for path in paths:
        text = path.read_text()
        for code in FORBIDDEN:
            if f'"{code}"' in text or f"'{code}'" in text:
                bad.append(f"{path}: {code}")
    if bad:
        print("forbidden ATCL setters referenced:")
        print("\n".join(bad))
        return 1
    print(f"no forbidden setters in {root}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
