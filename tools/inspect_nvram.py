#!/usr/bin/env python3
"""Read the MNENG3 permanent database from a DECserver 90TL configram image."""

import argparse
from collections import Counter
import json
from pathlib import Path


STORE_BASE = 0x100000
RECORD_BASE = 0x0C00
IMAGE_SIZES = (0x8000, 0x10000)

# Initialized MNENG3 table at 0x079ac16c. Each row gives the logical primary
# base, stride, count and checksum boundary. Secondary counts are all zero.
RECORD_TABLE = (
    (0x0800, 0x00aa, 1, 0x00a8),  # 0
    (0x08aa, 0x0042, 1, 0x0040),  # 1
    (0x08ec, 0x0042, 1, 0x0040),  # 2
    (0x092e, 0x00d2, 1, 0x00d0),  # 3
    (0x0a00, 0x00dc, 1, 0xffff),  # 4
    (0x0adc, 0x0194, 1, 0x0192),  # 5
    (0x0c70, 0x0118, 16, 0x0116),  # 6
    (0x1df0, 0x00a4, 20, 0x00a2),  # 7
    (0x2ac0, 0x0006, 1, 0x0004),  # 8
    (0x2ac6, 0x002a, 1, 0x0028),  # 9
    (0x2af0, 0x0012, 16, 0x0010),  # 10
    (0x2c10, 0x001a, 4, 0x0018),  # 11
    (0x2c78, 0x0054, 16, 0x0052),  # 12
    (0x31b8, 0x0028, 16, 0x0026),  # 13
    (0x3438, 0x0060, 17, 0x005e),  # 14
    (0x3a98, 0x0022, 1, 0x0020),  # 15
    (0x3aba, 0x0802, 1, 0x0800),  # 16
    (0x42bc, 0x000a, 16, 0x0008),  # 17
    (0x435c, 0x0018, 16, 0x0016),  # 18
    (0x44dc, 0x000c, 1, 0x000a),  # 19
    (0x44e8, 0x0180, 8, 0x000a),  # 20
    (0x5ce8, 0x1770, 1, 0xffff),  # 21
    (0x7458, 0x0c00, 1, 0xffff),  # 22
    (0x8058, 0x0012, 16, 0x0010),  # 23
    (0x8178, 0x002a, 1, 0x0028),  # 24
    (0x81a2, 0x000a, 16, 0x0008),  # 25
    (0x8242, 0x0402, 1, 0x0400),  # 26
    (0x8644, 0x0402, 1, 0x0400),  # 27
    (0x8a46, 0x0014, 1, 0x0012),  # 28
    (0x8a5a, 0x0030, 16, 0x002e),  # 29
    (0x8d5a, 0x0020, 16, 0x001e),  # 30
    (0x8f5a, 0x0020, 16, 0x001e),  # 31
    (0x915a, 0x0024, 6, 0x0022),  # 32
    (0x9232, 0x0020, 6, 0x001e),  # 33
    (0x92f2, 0x0010, 1, 0x000e),  # 34
    (0x9302, 0x0028, 16, 0x0026),  # 35
    (0x9582, 0x0030, 1, 0x002e),  # 36
    (0x95b2, 0x0012, 16, 0x0010),  # 37
    (0x96d2, 0x1000, 1, 0xffff),  # 38
    (0xa6d2, 0x0020, 1, 0x001e),  # 39
    (0xa6f2, 0x1800, 1, 0xffff),  # 40
    (0xbef2, 0x000a, 16, 0x0008),  # 41
    (0x0000, 0x0000, 0, 0x0000),  # 42
    (0xbf92, 0x001c, 17, 0x001a),  # 43
    (0xc16e, 0x0800, 1, 0xffff),  # 44
    (0xc96e, 0x0146, 1, 0x0144),  # 45
    (0xcab4, 0x000c, 16, 0x000a),  # 46
    (0xcb74, 0x0118, 1, 0x0116),  # 47
    (0x0000, 0x0000, 0, 0x0000),  # 48
    (0x0000, 0x0004, 1, 0xffff),  # 49
    (0x0004, 0x000c, 1, 0xffff),  # 50
    (0x0010, 0x001c, 1, 0x001a),  # 51
    (0x002c, 0x0008, 2, 0x0006),  # 52
    (0x003c, 0x0028, 1, 0x0026),  # 53
    (0x0064, 0x0010, 1, 0x000e),  # 54
    (0x0074, 0x0020, 1, 0x001e),  # 55
    (0x0248, 0x0004, 1, 0xffff),  # 56
    (0x024c, 0x002c, 1, 0x0032),  # 57
    (0x0280, 0x002c, 32, 0x002a),  # 58
    (0xe7f0, 0x0010, 1, 0xffff),  # 59
)

SPEED_BPS = {8: 2400, 9: 4800, 11: 9600, 12: 19200}
PARITY = {0: 'none', 4: 'mark', 8: 'odd', 12: 'even'}
FLOW_CONTROL = {0: 'disabled', 1: 'xon', 7: 'dsr'}
ACCESS = {0: 'local', 1: 'remote', 3: 'dynamic'}


def cpu_order(raw, byte_order):
    if len(raw) not in IMAGE_SIZES:
        raise ValueError(f'expected a 32768- or 65536-byte image, got {len(raw)} bytes')
    if byte_order == 'cpu':
        return raw
    normalized = bytearray(len(raw))
    normalized[::2] = raw[1::2]
    normalized[1::2] = raw[::2]
    return bytes(normalized)


def record_bounds(record_id):
    base, stride, count, checksum = RECORD_TABLE[record_id]
    return (
        RECORD_BASE + base // 2, stride // 2, count,
        None if checksum == 0xFFFF else checksum // 2,
    )


def checksum_status(slot, boundary):
    if slot.count(0xFF) == len(slot):
        return {'status': 'erased'}
    if boundary is None:
        return {'status': 'no-checksum'}
    if boundary >= len(slot):
        return {'status': 'outside-slot'}
    stored = slot[boundary]
    computed = sum(slot[:boundary]) & 0xFF
    return {
        'status': 'ok' if stored == computed else 'mismatch',
        'stored': stored,
        'computed': computed,
    }


def text_field(data, offset, length, capacity):
    if length > capacity:
        return None
    content = data[offset:offset + length]
    if any(byte < 0x20 or byte > 0x7E for byte in content):
        return None
    return content.decode('ascii')


def server_settings(slot):
    return {
        'name': text_field(slot, 0x07, slot[0x06], 16),
        'number': int.from_bytes(slot[0x02:0x04], 'big'),
    }


def port_settings(slot):
    input_speed, output_speed = slot[0] >> 4, slot[0] & 0x0F
    parity = slot[1] & 0x0C
    space_parity = bool(slot[0x82] & 0x10)
    flow = slot[0x02]
    access = slot[0x3A]
    name_length = (slot[0x3E] >> 4) or 16
    return {
        'name': text_field(slot, 0x3F, name_length, 16),
        'input_speed_bps': SPEED_BPS.get(input_speed),
        'output_speed_bps': SPEED_BPS.get(output_speed),
        'character_size': 8 if slot[1] & 0x10 else 7,
        'parity': 'space' if space_parity else PARITY[parity],
        'flow_control': FLOW_CONTROL.get(flow),
        'autobaud': bool(slot[0x07] & 0x08),
        'access': ACCESS.get(access),
        'codes': {
            'input_speed': input_speed,
            'output_speed': output_speed,
            'parity': parity,
            'space_parity': space_parity,
            'flow_control': flow,
            'access': access,
        },
    }


def decoded_record(image, record_id, index, decode):
    start, stride, _, boundary = record_bounds(record_id)
    offset = start + stride * index
    slot = image[offset:offset + stride]
    checksum = checksum_status(slot, boundary)
    return {
        'record_id': record_id,
        'slot': index,
        'offset': offset,
        'checksum': checksum,
        'settings': decode(slot) if checksum['status'] == 'ok' else None,
    }


def describe_layout(image):
    layout = []
    for record_id, (logical_base, logical_stride, _, logical_boundary) in enumerate(RECORD_TABLE):
        start, stride, count, boundary = record_bounds(record_id)
        if not count:
            continue
        checksums = Counter(
            checksum_status(image[offset:offset + stride], boundary)['status']
            for offset in range(start, start + count * stride, stride)
        )
        layout.append({
            'id': record_id,
            'offset': start,
            'slot_size': stride,
            'slots': count,
            'logical_base': logical_base,
            'logical_stride': logical_stride,
            'logical_checksum_boundary': logical_boundary,
            'checksum_offset_in_slot': boundary,
            'checksum_status_counts': dict(checksums),
        })
    return layout


def inspect_image(raw, byte_order='word-swapped', include_layout=False):
    image = cpu_order(raw, byte_order)
    result = {
        'format': 'DECserver 90TL MNENG3',
        'image_size': len(image),
        'byte_order': byte_order,
        'mapped_base': STORE_BASE,
        'reserved_boot_image_label': text_field(image, 0x0C1F, image[0x0C1E], 19),
        'server': decoded_record(image, 5, 0, server_settings),
        'ports': {
            port: decoded_record(image, 6, port - 1, port_settings)
            for port in range(1, 9)
        },
    }
    if include_layout:
        result['layout'] = describe_layout(image)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('image', type=Path, help='configram file or CPU-ordered window dump')
    parser.add_argument(
        '--byte-order', choices=('word-swapped', 'cpu'), default='word-swapped',
        help='word-swapped for little-endian MAME configram, cpu for normalized bytes',
    )
    parser.add_argument('--layout', action='store_true', help='include the firmware record directory')
    args = parser.parse_args()
    try:
        result = inspect_image(args.image.read_bytes(), args.byte_order, args.layout)
    except (OSError, ValueError) as error:
        parser.error(str(error))
    print(json.dumps(result, indent=2))


if __name__ == '__main__':
    main()
