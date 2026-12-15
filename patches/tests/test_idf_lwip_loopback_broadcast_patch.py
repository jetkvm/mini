#!/usr/bin/env python3
"""Run lwIP's UDP socket match with and without the loopback-broadcast patch."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
IDF = Path(os.environ.get("IDF_PATH", "/nonexistent"))
PATCH = ROOT / "patches/esp-idf-6.0.2-lwip-loopback-broadcast.patch"
LWIP = "components/lwip/lwip/src/core"
UDP = f"{LWIP}/udp.c"
INCLUDE = "components/lwip/lwip/src/include"

HARNESS = r"""
#include <stdio.h>
#include <string.h>
#include "lwip/ip.h"
#include "lwip/netif.h"
#include "lwip/udp.h"
struct ip_globals ip_data;
const ip_addr_t ip_addr_any_type = IPADDR_ANY_TYPE_INIT;
@MATCH@
static int match(const char *local, const char *destination) {
    struct netif lan;
    struct udp_pcb pcb;
    memset(&lan, 0, sizeof lan);
    memset(&pcb, 0, sizeof pcb);
    IP_ADDR4(&lan.ip_addr, 192, 168, 1, 50);
    IP_ADDR4(&lan.netmask, 255, 255, 255, 0);
    lan.flags = NETIF_FLAG_UP | NETIF_FLAG_BROADCAST;
    ip_data.current_netif = ip_data.current_input_netif = &lan;
    unsigned a, b, c, d;
    if (sscanf(local, "%u.%u.%u.%u", &a, &b, &c, &d) != 4) return -1;
    IP_ADDR4(&pcb.local_ip, a, b, c, d);
    if (sscanf(destination, "%u.%u.%u.%u", &a, &b, &c, &d) != 4) return -1;
    IP_ADDR4(&ip_data.current_iphdr_dest, a, b, c, d);
    return udp_input_local_match(&pcb, &lan,
        ip4_addr_isbroadcast(ip_2_ip4(&ip_data.current_iphdr_dest), &lan) != 0);
}
int main(void) {
    printf("%d%d%d%d%d%d\n",
           match("127.0.0.1", "255.255.255.255"),
           match("127.0.0.1", "127.0.0.1"),
           match("0.0.0.0", "255.255.255.255"),
           match("192.168.1.50", "255.255.255.255"),
           match("192.168.1.50", "192.168.1.255"),
           match("127.0.0.1", "192.168.1.255"));
    return 0;
}
"""


def function(text, signature):
    begin = text.index(signature)
    return text[begin:text.index("\n}\n", begin) + 3]


assert f"apply_idf_patch(patches/{PATCH.name})" in (ROOT / "CMakeLists.txt").read_text()
if not (IDF / UDP).is_file():
    print("SKIP loopback broadcast regression: needs IDF_PATH")
    raise SystemExit(0)

with tempfile.TemporaryDirectory() as directory:
    tmp = Path(directory)
    target = tmp / UDP
    target.parent.mkdir(parents=True)
    shutil.copyfile(IDF / UDP, target)
    (tmp / "lwipopts.h").write_text("#define NO_SYS 1\n#define LWIP_IPV4 1\n#define LWIP_IPV6 1\n"
                                    "#define LWIP_NETCONN 0\n#define LWIP_SOCKET 0\n")
    (tmp / "arch").mkdir()
    (tmp / "arch/cc.h").write_text("#include <stdio.h>\n#include <stdlib.h>\n"
                                   "#define LWIP_PLATFORM_ASSERT(x) abort()\n")
    # idf.py reconfigure may have patched this ESP-IDF already.
    if subprocess.run(["git", "apply", "--reverse", "--check", str(PATCH)], cwd=tmp,
                      capture_output=True).returncode == 0:
        subprocess.run(["git", "apply", "--reverse", str(PATCH)], cwd=tmp, check=True)
    # Loopback socket: LAN broadcast, own packet. LAN sockets: the broadcasts.
    for patched, expected in ((False, "111110"), (True, "011110")):
        if patched:
            subprocess.run(["git", "apply", str(PATCH)], cwd=tmp, check=True)
        source = tmp / "test.c"
        source.write_text(HARNESS.replace(
            "@MATCH@", function(target.read_text(), "static u8_t\nudp_input_local_match(")))
        binary = tmp / "test"
        subprocess.run(["cc", "-std=gnu11", "-Wall", "-Werror", f"-I{tmp}", f"-I{IDF / INCLUDE}",
                        str(source), str(IDF / LWIP / "ipv4/ip4_addr.c"), str(IDF / LWIP / "def.c"),
                        "-o", str(binary)], check=True)
        result = subprocess.run([str(binary)], check=True, capture_output=True, text=True).stdout.strip()
        assert result == expected, (patched, result)
print("lwIP: a LAN broadcast does not reach a loopback socket; other UDP matches are as in stock lwIP: PASS")
