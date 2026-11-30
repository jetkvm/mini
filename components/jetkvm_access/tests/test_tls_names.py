#!/usr/bin/env python3
"""Run the production code of jetkvm_tls.c for the names of the self-signed
certificate: the subjectAltName value that the Mini writes, and the check of
a certificate's entries against the Mini's host name and address.

A browser checks the certificate against the address that it opens: the
host name, the host name with .local, or the IPv4 address. A certificate
with other names fails that check for every connection.
"""
from pathlib import Path
import subprocess
import tempfile

component = Path(__file__).resolve().parents[1]
source = (component / 'jetkvm_tls.c').read_text()
names = source[source.index('static size_t san_value('):source.index('/* The self-signed certificate names the host name')]
harness = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
NAMES
/* The entries of a subjectAltName value, as a certificate parser gives them
 * to san_entry(): a context tag, a length and the bytes. */
static void entries(const uint8_t *value, size_t size, const char *host, uint32_t address, bool *names_host, bool *names_address)
{
    assert(size > 2 && value[0] == 0x30);
    size_t at = value[1] == 0x81 ? 3 : 2;
    assert((value[1] == 0x81 ? value[2] : value[1]) == size - at);
    /* The long form of the length is for 128 bytes and more only. */
    assert((value[1] == 0x81) == (size - at >= 128));
    *names_host = *names_address = false;
    while (at < size) {
        assert(at + 2 <= size && at + 2 + value[at + 1] <= size);
        san_entry(value[at], value + at + 2, value[at + 1], host, address, names_host, names_address);
        at += 2 + value[at + 1];
    }
    assert(at == size);
}
int main(void)
{
    const uint32_t address = 0x0a0200c0, other = 0x0b0200c0;   /* 192.0.2.10 and 192.0.2.11 as the network has them */
    uint8_t value[160];
    bool names_host, names_address;

    /* The host name, its mDNS name and the address, in this order. */
    static const uint8_t expected[] = {0x30, 32, 0x82, 8, 'j', 'e', 't', 'k', 'v', 'm', '-', '7',
        0x82, 14, 'j', 'e', 't', 'k', 'v', 'm', '-', '7', '.', 'l', 'o', 'c', 'a', 'l', 0x87, 4, 192, 0, 2, 10};
    size_t size = san_value(value, sizeof(value), "jetkvm-7", address);
    assert(size == sizeof(expected) && !memcmp(value, expected, size));
    entries(value, size, "jetkvm-7", address, &names_host, &names_address);
    assert(names_host && names_address);
    /* A host name is the same in every letter case. */
    entries(value, size, "JetKVM-7", address, &names_host, &names_address);
    assert(names_host && names_address);
    /* Another address, and another host name with the same start or end. */
    entries(value, size, "jetkvm-7", other, &names_host, &names_address);
    assert(names_host && !names_address);
    entries(value, size, "jetkvm-70", address, &names_host, &names_address);
    assert(!names_host && names_address);
    entries(value, size, "jetkvm", address, &names_host, &names_address);
    assert(!names_host && names_address);

    /* A Mini without an address names its host name only. */
    size = san_value(value, sizeof(value), "jetkvm-7", 0);
    assert(size == sizeof(expected) - 6 && value[1] == 26);
    entries(value, size, "jetkvm-7", address, &names_host, &names_address);
    assert(names_host && !names_address);

    /* The longest DNS label makes a value of more than 127 bytes. */
    char longest[64];
    memset(longest, 'a', 63);
    longest[63] = 0;
    size = san_value(value, sizeof(value), longest, address);
    assert(size == 3 + 2 + 63 + 2 + 69 + 6 && value[1] == 0x81);
    entries(value, size, longest, address, &names_host, &names_address);
    assert(names_host && names_address);

    /* No value for what is no label, and none that does not fit. */
    char too_long[65];
    memset(too_long, 'a', 64);
    too_long[64] = 0;
    assert(san_value(value, sizeof(value), too_long, address) == 0);
    assert(san_value(value, sizeof(value), "", address) == 0);
    assert(san_value(value, sizeof(expected) - 1, "jetkvm-7", address) == 0);
    puts("TLS certificate names: host name, mDNS name and address are written and found: OK");
    return 0;
}
'''.replace('NAMES', names)
with tempfile.TemporaryDirectory() as directory:
    c = Path(directory) / 'names.c'
    binary = Path(directory) / 'names'
    c.write_text(harness)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', str(c), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
