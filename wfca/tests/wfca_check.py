# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
import os
from pathlib import Path
import subprocess
import tempfile


def main():
    here = Path(__file__).resolve().parent
    wfca_c = here.parent / 'wfca.c'
    fixture = (here / 'wfca_test.c').read_text(encoding='utf-8')
    source = wfca_c.read_text(encoding='utf-8')
    for header in ('android/log.h', 'sys/eventfd.h'):
        source = source.replace(chr(35) + 'include <' + header + '>\n', '')
    source = source.replace('\nint main(void)\n', '\nstatic int wfca_main(void)\n')
    with tempfile.TemporaryDirectory(prefix='wfca-host-') as d:
        c_path = Path(d) / 'wfca_test.c'
        bin_path = Path(d) / 'wfca_test'
        c_path.write_text(fixture.replace('@WFCA_SOURCE@', source), encoding='utf-8')
        cc = os.environ.get('CC', 'clang')
        subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror',
                        '-Wno-unused-function', '-Wno-unused-variable',
                        '-pthread', '-fsanitize=address,undefined',
                        '-fno-sanitize-recover=all', str(c_path), '-o', str(bin_path)],
                       check=True, timeout=60)
        subprocess.run([str(bin_path)], check=True, timeout=30)
    print('PASS wfca_check: checksum, IMSA framing, relay queue, filters, PDN GC')


if __name__ == '__main__':
    main()
