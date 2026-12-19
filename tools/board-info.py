#!/usr/bin/env python3
"""Read Linux board facts for a porting issue. Only print selected public fields."""
from pathlib import Path


def field(path):
    try:
        return path.read_bytes().rstrip(b'\0\n').replace(b'\0', b', ').decode('ascii', 'replace')
    except OSError:
        return 'unavailable'


board = Path('/sys/class/dmi/id')
tree = Path('/sys/firmware/devicetree/base')
cpus = Path('/sys/devices/system/cpu')
print('DMI product:', field(board / 'product_name'), field(board / 'product_version'))
print('DT model:', field(tree / 'model'))
print('DT compatible:', field(tree / 'compatible'))
print('Online CPUs:', field(cpus / 'online'))
for cpu in sorted(cpus.glob('cpu[0-9]*'), key=lambda path: int(path.name[3:])):
    print(cpu.name, 'cluster:', field(cpu / 'topology/cluster_id'),
          'core:', field(cpu / 'topology/core_id'))

for device in sorted(Path('/sys/bus/pci/devices').glob('*')):
    if field(device / 'class') == '0x010802':
        print('NVMe controller:', field(device / 'vendor'), field(device / 'device'))
for connector in sorted(Path('/sys/class/drm').glob('card*-eDP-*')):
    print(connector.name, 'modes:', field(connector / 'modes').replace('\n', ', '))
