#!/usr/bin/env python3
"""A join on 2.4 GHz refused with AUTH_FAIL twice names the band, not the password, only when the SSID is also on 5 GHz."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "jetkvm_c5_wifi.c").read_text()
join = source[source.index("static c5_join_result_t c5_join("):source.index("static wifi_network_security_t c5_security(")]
refusal = join[join.index("wifi_band_mode_t band_mode;"):join.index("why.kind = WIFI_JOIN_REFUSED_ON_2GHZ;")]
refusal = refusal[:refusal.index(") {") + 3]
for condition in ("result == C5_JOIN_AUTH",
                  "first_reason == WIFI_JOIN_REASON_AUTH_FAIL",
                  "why.reason == WIFI_JOIN_REASON_AUTH_FAIL",
                  "band_mode == WIFI_BAND_MODE_2G_ONLY"):
    assert condition in refusal, condition
# The 5 GHz scan runs only after every other condition holds.
assert refusal.rstrip().endswith("c5_seen_on_5ghz(network)) {")
assert join.index("why.kind = WIFI_JOIN_REFUSED_ON_2GHZ;") < join.index("c5_show_failure(")

probe = source[source.index("static bool c5_seen_on_5ghz(const wifi_saved_network_t *network)\n{"):
               source.index("static size_t c5_scan(")]
assert ".ghz_2_channels = 1U" in probe
assert probe.index("esp_wifi_set_band_mode(WIFI_BAND_MODE_AUTO)") < probe.index("c5_scan_start_and_wait(&scan, false)")
assert "records[i].primary > 14U" in probe
# The selected band comes back whatever the scan did.
assert probe.index("c5_scan_start_and_wait(") < probe.index("c5_apply_band()")
assert "return" not in probe[:probe.index("c5_apply_band()")]
print("2.4 GHz refusal needs AUTH_FAIL twice, the 2.4 GHz band and the SSID on 5 GHz: PASS")
