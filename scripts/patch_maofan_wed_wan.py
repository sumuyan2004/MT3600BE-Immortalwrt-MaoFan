#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Patch MaoFan collector.uc and snapshot.uc so wireless WAN interfaces under
MT7987A WED 3.1 hardware offload report accurate real-time WAN rates & totals
via nf_conntrack (fed by the fixed MT7987A PPE 64-bit hardware MIB counters).

On wired WAN (e.g. eth0), /sys/class/net/<dev>/statistics/{rx,tx}_bytes reads
GMAC hardware MIB counters directly and already includes PPE-offloaded traffic.
On wireless bridge WAN (e.g. phy0.1-sta0 with mt7996e wed_enable=1), WED 3.1
bypasses mac80211 software netstats so /sys/class/net/phy0.1-sta0/statistics/
only sees <0.1% of real traffic.  Because MaoFan's dashboard JS prefers raw
snapshot.counters deltas over snapshot.latest_rate whenever counters != null,
both collector.uc (computing WAN rates from PPE/conntrack) and snapshot.uc
(suppressing raw wireless-WAN counters so the frontend uses latest_rate with
collector timestamps) must be patched together.
"""

import sys
from pathlib import Path

COLLECTOR_MARKER = "is_wed_wireless_wan"
SNAPSHOT_MARKER = "wed_wifi_wan"

COLLECTOR_PATCHES = [
    (
        "add WED wireless-WAN helper and state",
        "let lan_self_ips = {};",
        """let lan_self_ips = {};
let ct_wan_last_sample = null;

function is_wed_wireless_wan(cur_devs) {
\tlet wed = trim(fs.readfile('/sys/module/mt7996e/parameters/wed_enable') ?? '');
\tif (wed != 'Y' && wed != '1')
\t\treturn false;
\tfor (let item in (cur_devs ?? [])) {
\t\tif (item?.dev && (fs.access('/sys/class/net/' + item.dev + '/phy80211') || fs.access('/sys/class/net/' + item.dev + '/wireless')))
\t\t\treturn true;
\t}
\treturn false;
}""",
    ),
    (
        "extend poll_conntrack_accounting signature",
        "function poll_conntrack_accounting(mono, now) {",
        "function poll_conntrack_accounting(mono, now, wan_self_ips) {",
    ),
    (
        "track WAN-crossing byte deltas in poll_conntrack_accounting",
        "\tlet step_deltas = {};",
        "\tlet step_deltas = {};\n\tlet wan_step_drx = 0;\n\tlet wan_step_dtx = 0;",
    ),
    (
        "canonicalize reply destination IP d2",
        "\t\tlet s1k = ct_canon(s1);\n\t\tlet d1k = ct_canon(d1);\n\t\tlet s2k = s2 ? ct_canon(s2) : null;",
        "\t\tlet s1k = ct_canon(s1);\n\t\tlet d1k = ct_canon(d1);\n\t\tlet s2k = s2 ? ct_canon(s2) : null;\n\t\tlet d2k = d2 ? ct_canon(d2) : null;",
    ),
    (
        "classify LAN/router/Docker WAN-crossing flows",
        """\t\tlet mac = null, rx = 0, tx = 0;
\t\tif (m1 && !m2 && !lan_self_ips[d1k]) {
\t\t\tmac = m1;
\t\t\ttx = b1;
\t\t\trx = b2;
\t\t} else if (!m1 && !lan_self_ips[s1k] && (m2 || m2r)) {
\t\t\tmac = m2 ?? m2r;
\t\t\trx = b1;
\t\t\ttx = b2;
\t\t} else {
\t\t\tcontinue;
\t\t}""",
        """\t\tlet mac = null, rx = 0, tx = 0, is_wan_flow = false;
\t\tif (m1 && !m2 && !lan_self_ips[d1k]) {
\t\t\tmac = m1;
\t\t\ttx = b1;
\t\t\trx = b2;
\t\t\tis_wan_flow = true;
\t\t} else if (!m1 && !lan_self_ips[s1k] && (m2 || m2r)) {
\t\t\tmac = m2 ?? m2r;
\t\t\trx = b1;
\t\t\ttx = b2;
\t\t\tis_wan_flow = true;
\t\t} else if (wan_self_ips && ((d2k && wan_self_ips[d2k] && !lan_self_ips[d1k] && !m2) || (wan_self_ips[s1k] && !m2 && !lan_self_ips[d1k]))) {
\t\t\ttx = b1;
\t\t\trx = b2;
\t\t\tis_wan_flow = true;
\t\t} else if (wan_self_ips && wan_self_ips[d1k] && !m1 && !lan_self_ips[s1k]) {
\t\t\trx = b1;
\t\t\ttx = b2;
\t\t\tis_wan_flow = true;
\t\t} else {
\t\t\tcontinue;
\t\t}""",
    ),
    (
        "accumulate WAN deltas before per-MAC filter",
        """\t\tif (!ct_totals[mac])
\t\t\tct_totals[mac] = { rx: 0, tx: 0 };
\t\tif (drx > 0) ct_totals[mac].rx += drx;
\t\tif (dtx > 0) ct_totals[mac].tx += dtx;
\t\tif (!step_deltas[mac])
\t\t\tstep_deltas[mac] = [0, 0];
\t\tstep_deltas[mac][0] += drx;
\t\tstep_deltas[mac][1] += dtx;""",
        """\t\tif (is_wan_flow) {
\t\t\tif (drx > 0) wan_step_drx += drx;
\t\t\tif (dtx > 0) wan_step_dtx += dtx;
\t\t}
\t\tif (!mac)
\t\t\tcontinue;
\t\tif (!ct_totals[mac])
\t\t\tct_totals[mac] = { rx: 0, tx: 0 };
\t\tif (drx > 0) ct_totals[mac].rx += drx;
\t\tif (dtx > 0) ct_totals[mac].tx += dtx;
\t\tif (!step_deltas[mac])
\t\t\tstep_deltas[mac] = [0, 0];
\t\tstep_deltas[mac][0] += drx;
\t\tstep_deltas[mac][1] += dtx;""",
    ),
    (
        "export latest conntrack WAN sample",
        "\t\t\t\tdevice_updated = now;\n\t\t\t\tct_live_ready = true;",
        """\t\t\t\tct_wan_last_sample = {
\t\t\t\t\tdrx: wan_step_drx,
\t\t\t\t\tdtx: wan_step_dtx,
\t\t\t\t\trx_rate: int(wan_step_drx / dt_live + 0.5),
\t\t\t\t\ttx_rate: int(wan_step_dtx / dt_live + 0.5),
\t\t\t\t\tmono: mono
\t\t\t\t};
\t\t\t\tdevice_updated = now;
\t\t\t\tct_live_ready = true;""",
    ),
    (
        "merge WED wireless-WAN conntrack rates into WAN dashboard & history",
        """\tif (length(cur_devs) && mono != null) {
\t\tlet res = sample_wan_counters(prev_wan_counters, cur_devs, mono, interval);
\t\tprev_wan_counters = res.next_prev;

\t\tlet next_rates = {};
\t\tfor (let w in wan_info.wans) {
\t\t\tif (w.up && w.device && res.per_dev[w.device]) {
\t\t\t\tlet r = res.per_dev[w.device];
\t\t\t\tnext_rates[w.name] = { time: now, rx: r.rx, tx: r.tx };
\t\t\t}
\t\t}
\t\twan_rates = next_rates;

\t\tif (res.has_sample) {
\t\t\twan_latest = { time: now, rx: res.total_rx_rate, tx: res.total_tx_rate };
\t\t\tpush(wan_samples, [now, res.total_rx_rate, res.total_tx_rate]);

\t\t\t// Accumulate whole-home WAN hourly & daily totals
\t\t\tlet lt_now = localtime(now);
\t\t\tlet cur_day = sprintf('%04d-%02d-%02d', lt_now.year, lt_now.mon, lt_now.mday);
\t\t\tif (wan_hourly_day != cur_day) {
\t\t\t\twan_hourly_day = cur_day;
\t\t\t\twan_hourly = empty_hourly();
\t\t\t}
\t\t\tlet hr = lt_now.hour ?? 0;
\t\t\tif (hr >= 0 && hr < 24 && (res.total_drx > 0 || res.total_dtx > 0)) {
\t\t\t\twan_hourly[hr][0] += res.total_drx;
\t\t\t\twan_hourly[hr][1] += res.total_dtx;
\t\t\t\tlet wd = wan_days[cur_day] ?? [0, 0];
\t\t\t\twd[0] += res.total_drx;
\t\t\t\twd[1] += res.total_dtx;
\t\t\t\twan_days[cur_day] = wd;
\t\t\t\tdaily_dirty = true;
\t\t\t}
\t\t}
\t}""",
        """\tlet wan_self_ips = {};
\tfor (let w in wan_info.wans) {
\t\tif (w.up && w.ip) wan_self_ips[w.ip] = true;
\t}
\tlet wed_wifi_wan = is_wed_wireless_wan(cur_devs);
\tlet ct_polled_this_tick = false;
\tif (wed_wifi_wan && mono != null) {
\t\tlet ct_cnt_w = read_num('/proc/sys/net/netfilter/nf_conntrack_count') ?? 0;
\t\tlet ct_gap_w = ct_cnt_w > 5000 ? 6 : interval;
\t\tif ((mono - ct_last_poll_mono) >= ct_gap_w) {
\t\t\tif (!length(keys(lan_ip_to_mac)))
\t\t\t\tpoll_known_clients(now);
\t\t\tct_last_poll_mono = mono;
\t\t\tct_live_interval = ct_gap_w;
\t\t\tif (poll_conntrack_accounting(mono, now, wan_self_ips) && !nlbw_available)
\t\t\t\taccounting_source = 'conntrack';
\t\t\tct_polled_this_tick = true;
\t\t}
\t}

\tif (length(cur_devs) && mono != null) {
\t\tlet res = sample_wan_counters(prev_wan_counters, cur_devs, mono, interval);
\t\tprev_wan_counters = res.next_prev;

\t\tlet eff_rx_rate = res.total_rx_rate;
\t\tlet eff_tx_rate = res.total_tx_rate;
\t\tlet eff_drx = res.total_drx;
\t\tlet eff_dtx = res.total_dtx;
\t\tif (wed_wifi_wan && ct_wan_last_sample && (mono - ct_wan_last_sample.mono) <= (interval * 2 + 2)) {
\t\t\tif (ct_wan_last_sample.rx_rate > eff_rx_rate) eff_rx_rate = ct_wan_last_sample.rx_rate;
\t\t\tif (ct_wan_last_sample.tx_rate > eff_tx_rate) eff_tx_rate = ct_wan_last_sample.tx_rate;
\t\t\tif (ct_polled_this_tick) {
\t\t\t\tif (ct_wan_last_sample.drx > eff_drx) eff_drx = ct_wan_last_sample.drx;
\t\t\t\tif (ct_wan_last_sample.dtx > eff_dtx) eff_dtx = ct_wan_last_sample.dtx;
\t\t\t}
\t\t}

\t\tlet next_rates = {};
\t\tfor (let w in wan_info.wans) {
\t\t\tif (w.up && w.device && res.per_dev[w.device]) {
\t\t\t\tlet r = res.per_dev[w.device];
\t\t\t\tlet wrx = (wed_wifi_wan && primary && w.name == primary.name && eff_rx_rate > r.rx) ? eff_rx_rate : r.rx;
\t\t\t\tlet wtx = (wed_wifi_wan && primary && w.name == primary.name && eff_tx_rate > r.tx) ? eff_tx_rate : r.tx;
\t\t\t\tnext_rates[w.name] = { time: now, rx: wrx, tx: wtx };
\t\t\t}
\t\t}
\t\twan_rates = next_rates;

\t\tif (res.has_sample) {
\t\t\twan_latest = { time: now, rx: eff_rx_rate, tx: eff_tx_rate };
\t\t\tpush(wan_samples, [now, eff_rx_rate, eff_tx_rate]);

\t\t\t// Accumulate whole-home WAN hourly & daily totals
\t\t\tlet lt_now = localtime(now);
\t\t\tlet cur_day = sprintf('%04d-%02d-%02d', lt_now.year, lt_now.mon, lt_now.mday);
\t\t\tif (wan_hourly_day != cur_day) {
\t\t\t\twan_hourly_day = cur_day;
\t\t\t\twan_hourly = empty_hourly();
\t\t\t}
\t\t\tlet hr = lt_now.hour ?? 0;
\t\t\tif (hr >= 0 && hr < 24 && (eff_drx > 0 || eff_dtx > 0)) {
\t\t\t\twan_hourly[hr][0] += eff_drx;
\t\t\t\twan_hourly[hr][1] += eff_dtx;
\t\t\t\tlet wd = wan_days[cur_day] ?? [0, 0];
\t\t\t\twd[0] += eff_drx;
\t\t\t\twd[1] += eff_dtx;
\t\t\t\twan_days[cur_day] = wd;
\t\t\t\tdaily_dirty = true;
\t\t\t}
\t\t}
\t}""",
    ),
    (
        "avoid duplicate conntrack poll in same tick",
        "\tif (mono != null) {\n\t\tlet ct_cnt = read_num('/proc/sys/net/netfilter/nf_conntrack_count') ?? 0;",
        "\tif (mono != null && !ct_polled_this_tick) {\n\t\tlet ct_cnt = read_num('/proc/sys/net/netfilter/nf_conntrack_count') ?? 0;",
    ),
]

SNAPSHOT_PATCHES = [
    (
        "detect WED wireless WAN in snapshot.uc",
        "if (have_counters)\n\tcounters = { rx: sum_rx, tx: sum_tx };",
        """if (have_counters)
\tcounters = { rx: sum_rx, tx: sum_tx };
let wed_val = trim(fs.readfile('/sys/module/mt7996e/parameters/wed_enable') ?? '');
let wed_wifi_wan = false;
if (wed_val == 'Y' || wed_val == '1') {
\tfor (let w in wan_info.wans) {
\t\tif (w.up && w.device && (fs.access('/sys/class/net/' + w.device + '/phy80211') || fs.access('/sys/class/net/' + w.device + '/wireless'))) {
\t\t\twed_wifi_wan = true;
\t\t\tbreak;
\t\t}
\t}
}""",
    ),
    (
        "prefer collector latest_rate over bypassed wireless-WAN counters",
        "\tcounters,\n\tlatest_rate: cache_valid ? cache.wan_latest : null,",
        "\tcounters: (wed_wifi_wan && cache_valid && cache.wan_latest?.rx != null) ? null : counters,\n\tlatest_rate: cache_valid ? cache.wan_latest : null,",
    ),
]


def apply_patches(path: Path, marker: str, patches: list) -> None:
    if not path.is_file():
        raise FileNotFoundError(f"{path} does not exist")
    src = path.read_text(encoding="utf-8").replace("\r\n", "\n")
    if marker in src:
        print(f"Already patched: {path}")
        return
    for desc, old, new in patches:
        count = src.count(old)
        if count != 1:
            raise RuntimeError(
                f"patch step '{desc}' expected 1 match in {path}, found {count}"
            )
        src = src.replace(old, new, 1)
    path.write_text(src, encoding="utf-8", newline="\n")
    print(f"Patched successfully: {path}")


def main() -> int:
    if len(sys.argv) != 2:
        print(f"Usage: {sys.argv[0]} <path/to/usr/share/maofan>", file=sys.stderr)
        return 2

    maofan_dir = Path(sys.argv[1])
    if maofan_dir.is_file():
        maofan_dir = maofan_dir.parent

    try:
        apply_patches(maofan_dir / "collector.uc", COLLECTOR_MARKER, COLLECTOR_PATCHES)
        apply_patches(maofan_dir / "snapshot.uc", SNAPSHOT_MARKER, SNAPSHOT_PATCHES)
    except Exception as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
