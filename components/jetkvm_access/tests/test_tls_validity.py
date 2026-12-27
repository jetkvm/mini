#!/usr/bin/env python3
"""Run the production validity period of jetkvm_tls.c's self-signed
certificate, with a clock that is set and with the clock of a Mini that has
not reached a time server.
"""
from pathlib import Path
import subprocess
import tempfile

component = Path(__file__).resolve().parents[1]
source = (component / 'jetkvm_tls.c').read_text()
clock = source[source.index('#define CLOCK_SET'):source.index('\n', source.index('#define CLOCK_SET'))]
validity = source[source.index('static void validity('):source.index('static bool self_signed(')]
harness = r'''
#define _POSIX_C_SOURCE 200809L
#include <stdlib.h>
#include <stdio.h>
#include <time.h>
CLOCK
VALIDITY
int main(int argc, char **argv)
{
    (void)argc;
    char before[16], after[16];
    validity((time_t)atoll(argv[1]), before, after);
    printf("%s %s", before, after);
    return 0;
}
'''.replace('CLOCK\n', clock + '\n', 1).replace('VALIDITY', validity)
with tempfile.TemporaryDirectory() as directory:
    c = Path(directory) / 'validity.c'
    binary = Path(directory) / 'validity'
    c.write_text(harness)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', str(c), '-o', str(binary)], check=True)
    for now, expected in (
        (1798416000, '20261227000000 20361225000000'),
        (0, '20231231000000 20331229000000'),
        (300, '20231231000000 20331229000000'),
    ):
        period = subprocess.run([str(binary), str(now)], check=True, capture_output=True, text=True).stdout
        assert period == expected, (now, period)
print('TLS certificate validity: also valid from a clock that is not set: PASS')
