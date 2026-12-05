"""Bridge the toolkit CSV parser (fx3u.dsl.gxworks_csv) to the bytecode compiler (pinned wheel)."""
import argparse
import json
import sys
from pathlib import Path

import toolkit_wheel
toolkit_wheel.activate()
from fx3u.bytecode import Instruction, assemble
from fx3u.client import digest


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('source', type=Path)
    p.add_argument('output', type=Path)
    args = p.parse_args()
    from fx3u.dsl.gxworks_csv import parse
    _, rows = parse(args.source)
    instructions = [Instruction(r['mnemonic'], tuple(r['operands'])) for r in rows]
    data, mapping = assemble(instructions)
    args.output.write_bytes(data)
    args.output.with_suffix('.il').write_text('\n'.join(map(str, instructions))+'\n', encoding='utf-8')
    args.output.with_suffix('.map.json').write_text(json.dumps(mapping, indent=2)+'\n', encoding='utf-8')
    print(json.dumps({'source_sha256': digest(args.source.read_bytes()),
                      'image_sha256': digest(data), 'instructions': len(mapping)}))


if __name__ == '__main__':
    main()
