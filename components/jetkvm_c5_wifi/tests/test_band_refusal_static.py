#!/usr/bin/env python3
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / "jetkvm_c5_wifi.c").read_text()
join = source[source.index("static c5_join_result_t c5_join("):source.index("static wifi_network_security_t c5_security(")]
refusal = join[join.index("wifi_band_mode_t band_mode;"):join.index("why.kind = WIFI_JOIN_REFUSED_ON_2GHZ;")]
condition = refusal[:refusal.index(") {") + 3]
for check in ("result == C5_JOIN_AUTH",
              "first_reason == WIFI_JOIN_REASON_AUTH_FAIL",
              "why.reason == WIFI_JOIN_REASON_AUTH_FAIL",
              "band_mode == WIFI_BAND_MODE_2G_ONLY"):
    assert check in condition, check
assert "c5_seen_on_5ghz" not in condition
assert "if (c5_seen_on_5ghz(network, &seen) != ESP_OK) s_band_restore_failed = true;" in refusal
assert refusal.index("s_band_restore_failed = true;") < refusal.index("if (seen) {")
assert join.index("why.kind = WIFI_JOIN_REFUSED_ON_2GHZ;") < join.index("c5_show_failure(")

probe = source[source.index("static esp_err_t c5_seen_on_5ghz(const wifi_saved_network_t *network, bool *seen)\n{"):
               source.index("static size_t c5_scan(")]
assert ".ghz_2_channels = 1U" in probe
assert probe.index("esp_wifi_set_band_mode(WIFI_BAND_MODE_AUTO)") < probe.index("c5_scan_start_and_wait(&scan, false)")
assert "records[i].primary > 14U" in probe
assert "memcmp(records[i].ssid, network->ssid, network->ssid_len) == 0" in probe
assert probe.index("c5_scan_start_and_wait(") < probe.index("esp_err_t restore = c5_apply_band();")
assert "return" not in probe[:probe.index("c5_apply_band()")]
assert "    return restore;\n}" in probe

candidates = source[source.index("static c5_conn_state_t c5_conn_join_candidates("):source.index("static c5_conn_state_t c5_conn_scan_and_join(")]
assert "!s_band_restore_failed; ++i)" in candidates
connected = source[source.index("static c5_conn_state_t c5_conn_connected("):source.index("static bool c5_find_saved(")]
assert connected.index("c5_join(current, 0U, NULL)") < connected.index("if (s_band_restore_failed) break;")

task = source[source.index("static void c5_conn_task(void *argument)"):source.index("static void c5_apply_factory_mac(void)")]
restore = task[task.index("if (s_band_restore_failed) {"):]
assert restore.index("c5_conn_restart_radio()") < restore.index("continue;") < restore.index("s_band_restore_failed = false;")
assert task.index("if (s_band_restore_failed) {") < task.index("c5_conn_connect_now(&current)")
assert task.index("if (s_band_restore_failed) {") < task.index("switch (state)")
band = task[task.index("C5_NOTIFY_BAND) != 0U"):task.index("if (s_band_restore_failed) {")]
assert band.index("band_search = request;") < band.index("s_band_restore_failed = false;")
print("2.4 GHz refusal needs AUTH_FAIL twice, the 2.4 GHz band and the SSID on 5 GHz; a failed band restore stops scans and joins until the radio restarts: PASS")
