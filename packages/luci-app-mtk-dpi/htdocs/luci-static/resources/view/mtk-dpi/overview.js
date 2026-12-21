'use strict';
'require view';
'require rpc';
'require poll';
'require ui';

var callDpiStatus = rpc.declare({
	object: 'luci.mtk_dpi',
	method: 'status',
	expect: {}
});

var callDpiStats = rpc.declare({
	object: 'luci.mtk_dpi',
	method: 'stats',
	expect: {}
});

var callResetStats = rpc.declare({
	object: 'luci.mtk_dpi',
	method: 'reset_stats',
	expect: {}
});

var callReloadDpi = rpc.declare({
	object: 'luci.mtk_dpi',
	method: 'reload',
	expect: {}
});

function fmtBytes(b) {
	b = Number(b) || 0;
	if (b >= 1073741824) return (b / 1073741824).toFixed(2) + ' GB';
	if (b >= 1048576) return (b / 1048576).toFixed(2) + ' MB';
	if (b >= 1024) return (b / 1024).toFixed(1) + ' KB';
	return b + ' B';
}

function fmtRate(Bps) {
	var bits = (Number(Bps) || 0) * 8;
	if (bits >= 1000000000) return (bits / 1000000000).toFixed(2) + ' Gbps';
	if (bits >= 1000000) return (bits / 1000000).toFixed(2) + ' Mbps';
	if (bits >= 1000) return (bits / 1000).toFixed(1) + ' Kbps';
	return Math.round(bits) + ' bps';
}

function fmtTime(ts) {
	if (!ts) return '--';
	var d = new Date(ts * 1000);
	var p = function(n) { return n < 10 ? '0' + n : String(n); };
	return p(d.getHours()) + ':' + p(d.getMinutes()) + ':' + p(d.getSeconds());
}

var CAT_COLORS = {
	1: '#ef4444',
	2: '#f97316',
	3: '#8b5cf6',
	4: '#06b6d4',
	5: '#3b82f6',
	6: '#ec4899',
	7: '#64748b',
	8: '#10b981',
	9: '#eab308',
	10: '#94a3b8'
};

return view.extend({
	handleSaveApply: null,
	handleSave: null,
	handleReset: null,

	load: function() {
		return Promise.all([
			callDpiStatus(),
			callDpiStats()
		]);
	},

	render: function(data) {
		var sortBy = 'bytes';
		var searchQuery = '';

		var kpiGrid = E('div', {
			'style': 'display:grid;grid-template-columns:repeat(auto-fit,minmax(165px,1fr));gap:10px;margin-bottom:14px;'
		});

		function makeCard(title) {
			var valEl = E('div', { 'style': 'font-size:1.2em;font-weight:700;margin-top:4px;' }, '--');
			var subEl = E('div', { 'style': 'font-size:0.8em;opacity:0.7;margin-top:2px;' }, '');
			var card = E('div', {
				'style': 'padding:10px 12px;border:1px solid var(--border-color-medium,#d0d7de);border-radius:8px;background:var(--background-color-low,#f8f9fa);'
			}, [
				E('div', { 'style': 'font-size:0.85em;opacity:0.75;' }, title),
				valEl,
				subEl
			]);
			return { card: card, valEl: valEl, subEl: subEl };
		}

		var cEngine = makeCard(_('DPI Engine (nDPI 5.0)'));
		var cHw = makeCard(_('PPE + WED 3.1 Offload'));
		var cFlows = makeCard(_('DPI Active / Offloaded'));
		var cRate = makeCard(_('Live DPI Traffic Rate'));
		var cBlocked = makeCard(_('Blocked Connections'));
		var cHqos = makeCard(_('Hardware HQoS Linkage'));

		kpiGrid.appendChild(cEngine.card);
		kpiGrid.appendChild(cHw.card);
		kpiGrid.appendChild(cFlows.card);
		kpiGrid.appendChild(cRate.card);
		kpiGrid.appendChild(cBlocked.card);
		kpiGrid.appendChild(cHqos.card);

		var toolbar = E('div', {
			'style': 'display:flex;flex-wrap:wrap;gap:8px;align-items:center;margin-bottom:14px;'
		}, [
			E('button', {
				'class': 'btn cbi-button cbi-button-action',
				'click': ui.createHandlerFn(this, function() {
					return callReloadDpi().then(function() {
						ui.addNotification(null, E('p', _('DPI rules reloaded.')), 'info');
					});
				})
			}, _('Hot-Reload Rules')),
			E('button', {
				'class': 'btn cbi-button cbi-button-reset',
				'click': ui.createHandlerFn(this, function() {
					return callResetStats().then(function() {
						ui.addNotification(null, E('p', _('Daily DPI statistics cleared.')), 'info');
					});
				})
			}, _('Clear Daily Stats')),
			E('span', { 'style': 'flex:1;' }),
			E('input', {
				'type': 'text',
				'class': 'cbi-input-text',
				'style': 'max-width:200px;',
				'placeholder': _('Filter app or protocol...'),
				'input': function(ev) {
					searchQuery = (ev.target.value || '').trim().toLowerCase();
					if (lastStatus && lastStats) updateUI(lastStatus, lastStats);
				}
			}),
			E('select', {
				'class': 'cbi-input-select',
				'style': 'max-width:160px;',
				'change': function(ev) {
					sortBy = ev.target.value;
					if (lastStatus && lastStats) updateUI(lastStatus, lastStats);
				}
			}, [
				E('option', { 'value': 'bytes' }, _('Sort by Daily Traffic')),
				E('option', { 'value': 'rate' }, _('Sort by Live Rate')),
				E('option', { 'value': 'flows' }, _('Sort by Active Flows')),
				E('option', { 'value': 'blocked' }, _('Sort by Blocked Hits'))
			])
		]);

		var catBar = E('div', {
			'style': 'display:flex;height:14px;border-radius:7px;overflow:hidden;background:var(--border-color-low,#e5e7eb);margin-bottom:10px;'
		});
		var catBody = E('tbody');
		var catTable = E('table', { 'class': 'table' }, [
			E('tr', { 'class': 'tr table-titles' }, [
				E('th', { 'class': 'th' }, _('Category')),
				E('th', { 'class': 'th' }, _('Active Flows')),
				E('th', { 'class': 'th' }, _('Live Download')),
				E('th', { 'class': 'th' }, _('Live Upload')),
				E('th', { 'class': 'th' }, _('Daily Download')),
				E('th', { 'class': 'th' }, _('Daily Upload')),
				E('th', { 'class': 'th' }, _('HQoS Queue'))
			]),
			catBody
		]);

		var appBody = E('tbody');
		var appTable = E('table', { 'class': 'table' }, [
			E('tr', { 'class': 'tr table-titles' }, [
				E('th', { 'class': 'th' }, _('Application')),
				E('th', { 'class': 'th' }, _('Category')),
				E('th', { 'class': 'th' }, _('Flows (HW)')),
				E('th', { 'class': 'th' }, _('Live Down / Up')),
				E('th', { 'class': 'th' }, _('Daily Down / Up')),
				E('th', { 'class': 'th' }, _('HQoS')),
				E('th', { 'class': 'th' }, _('Blocked'))
			]),
			appBody
		]);

		var devBody = E('tbody');
		var devTable = E('table', { 'class': 'table' }, [
			E('tr', { 'class': 'tr table-titles' }, [
				E('th', { 'class': 'th' }, _('Device')),
				E('th', { 'class': 'th' }, _('Live Down / Up')),
				E('th', { 'class': 'th' }, _('Daily Total')),
				E('th', { 'class': 'th' }, _('Top Applications Used')),
				E('th', { 'class': 'th' }, _('Blocked'))
			]),
			devBody
		]);

		var evBody = E('tbody');
		var evTable = E('table', { 'class': 'table' }, [
			E('tr', { 'class': 'tr table-titles' }, [
				E('th', { 'class': 'th' }, _('Time')),
				E('th', { 'class': 'th' }, _('Device')),
				E('th', { 'class': 'th' }, _('Application')),
				E('th', { 'class': 'th' }, _('SNI / Host')),
				E('th', { 'class': 'th' }, _('Action / Queue'))
			]),
			evBody
		]);

		var lastStatus = data[0] || {};
		var lastStats = data[1] || {};

		function clearEl(el) {
			while (el.firstChild) el.removeChild(el.firstChild);
		}

		function updateUI(st, sp) {
			lastStatus = st || {};
			lastStats = sp || {};

			if (st.running && st.nft_active) {
				cEngine.valEl.textContent = _('Running');
				cEngine.valEl.style.color = '#16a34a';
				cEngine.subEl.textContent = _('%d protos | Delay %d pkts').format(
					sp.ndpi_protocols || 0, st.delay_packets || sp.delay_packets || 25);
			} else {
				cEngine.valEl.textContent = _('Stopped');
				cEngine.valEl.style.color = '#dc2626';
				cEngine.subEl.textContent = _('Enable in Engine Settings tab');
			}

			var hwOn = st.fw_flow_offloading && st.fw_flow_offloading_hw;
			cHw.valEl.textContent = hwOn ? (st.wed_active ? _('PPE + WED 3.1') : _('PPE Active')) : _('Software Only');
			cHw.valEl.style.color = hwOn ? '#16a34a' : '#d97706';
			cHw.subEl.textContent = _('PPE bound: %d flows').format(st.ppe_bound_flows || 0);

			cFlows.valEl.textContent = '%d / %d'.format(sp.active_dpi_flows || 0, sp.offloaded_dpi_flows || 0);
			cFlows.subEl.textContent = _('Classified total: %d').format(sp.total_flows_classified || 0);

			cRate.valEl.textContent = '↓ ' + fmtRate(sp.total_rx_bps || 0);
			cRate.subEl.textContent = '↑ ' + fmtRate(sp.total_tx_bps || 0);

			cBlocked.valEl.textContent = String(sp.total_blocked_hits || 0);
			cBlocked.valEl.style.color = (sp.total_blocked_hits > 0) ? '#dc2626' : '';
			cBlocked.subEl.textContent = _('Inspecting now: %d').format(sp.inspecting_flows || 0);

			if (st.hqos_enabled && st.dpi_hqos_enable) {
				cHqos.valEl.textContent = _('Linked (HW)');
				cHqos.valEl.style.color = '#16a34a';
				cHqos.subEl.textContent = _('QDMA Hardware Queues Active');
			} else if (st.dpi_hqos_enable) {
				cHqos.valEl.textContent = _('Ready (HQoS Off)');
				cHqos.valEl.style.color = '#d97706';
				cHqos.subEl.textContent = _('Enable in Network -> HQoS');
			} else {
				cHqos.valEl.textContent = _('Disabled');
				cHqos.valEl.style.color = '#64748b';
				cHqos.subEl.textContent = '';
			}

			/* Category bar & table */
			clearEl(catBar);
			clearEl(catBody);
			var cats = Array.isArray(sp.categories) ? sp.categories.slice() : [];
			var grandBytes = 0;
			cats.forEach(function(c) { grandBytes += (c.rx_bytes || 0) + (c.tx_bytes || 0); });
			cats.sort(function(a, b) {
				return ((b.rx_bytes || 0) + (b.tx_bytes || 0)) - ((a.rx_bytes || 0) + (a.tx_bytes || 0));
			});
			cats.forEach(function(c) {
				var tot = (c.rx_bytes || 0) + (c.tx_bytes || 0);
				if (grandBytes > 0 && tot > 0) {
					var pct = (tot * 100 / grandBytes);
					if (pct >= 0.5) {
						catBar.appendChild(E('div', {
							'style': 'width:' + pct.toFixed(2) + '%;background:' + (CAT_COLORS[c.id] || '#94a3b8') + ';',
							'title': c.name + ': ' + fmtBytes(tot) + ' (' + pct.toFixed(1) + '%)'
						}));
					}
				}
				if (tot === 0 && (c.active_flows || 0) === 0) return;
				catBody.appendChild(E('tr', { 'class': 'tr' }, [
					E('td', { 'class': 'td' }, [
						E('span', {
							'style': 'display:inline-block;width:10px;height:10px;border-radius:50%;margin-right:6px;background:' + (CAT_COLORS[c.id] || '#94a3b8') + ';'
						}),
						c.name
					]),
					E('td', { 'class': 'td' }, String(c.active_flows || 0)),
					E('td', { 'class': 'td' }, fmtRate(c.rx_bps)),
					E('td', { 'class': 'td' }, fmtRate(c.tx_bps)),
					E('td', { 'class': 'td' }, fmtBytes(c.rx_bytes)),
					E('td', { 'class': 'td' }, fmtBytes(c.tx_bytes)),
					E('td', { 'class': 'td' }, c.hqos_class > 0 ? ('Class ' + c.hqos_class) : _('Default'))
				]));
			});
			if (!catBody.firstChild) {
				catBody.appendChild(E('tr', { 'class': 'tr' }, [
					E('td', { 'class': 'td', 'colspan': '7' }, _('Waiting for forwarded LAN traffic...'))
				]));
			}

			/* Apps table */
			clearEl(appBody);
			var apps = Array.isArray(sp.apps) ? sp.apps.slice() : [];
			if (searchQuery) {
				apps = apps.filter(function(a) {
					return (a.name || '').toLowerCase().indexOf(searchQuery) >= 0 ||
					       (a.proto || '').toLowerCase().indexOf(searchQuery) >= 0 ||
					       (a.cat_name || '').toLowerCase().indexOf(searchQuery) >= 0;
				});
			}
			apps.sort(function(a, b) {
				if (sortBy === 'rate')
					return ((b.rx_bps || 0) + (b.tx_bps || 0)) - ((a.rx_bps || 0) + (a.tx_bps || 0));
				if (sortBy === 'flows')
					return (b.active_flows || 0) - (a.active_flows || 0);
				if (sortBy === 'blocked')
					return (b.blocked_hits || 0) - (a.blocked_hits || 0);
				return ((b.rx_bytes || 0) + (b.tx_bytes || 0)) - ((a.rx_bytes || 0) + (a.tx_bytes || 0));
			});
			apps.slice(0, 50).forEach(function(a) {
				appBody.appendChild(E('tr', { 'class': 'tr' }, [
					E('td', { 'class': 'td' }, [
						E('strong', {}, a.name || a.proto),
						E('span', { 'style': 'font-size:0.8em;opacity:0.65;margin-left:6px;' },
							(a.proto && a.proto !== a.name) ? ('(' + a.proto + ')') : '')
					]),
					E('td', { 'class': 'td' }, a.cat_name || '--'),
					E('td', { 'class': 'td' }, '%d (%d)'.format(a.active_flows || 0, a.offloaded_flows || 0)),
					E('td', { 'class': 'td' }, '↓ ' + fmtRate(a.rx_bps) + ' / ↑ ' + fmtRate(a.tx_bps)),
					E('td', { 'class': 'td' }, '↓ ' + fmtBytes(a.rx_bytes) + ' / ↑ ' + fmtBytes(a.tx_bytes)),
					E('td', { 'class': 'td' }, a.hqos_class > 0 ? ('Class ' + a.hqos_class) : '-'),
					E('td', { 'class': 'td', 'style': (a.blocked_hits > 0 ? 'color:#dc2626;font-weight:700;' : '') },
						String(a.blocked_hits || 0))
				]));
			});
			if (!appBody.firstChild) {
				appBody.appendChild(E('tr', { 'class': 'tr' }, [
					E('td', { 'class': 'td', 'colspan': '7' }, _('No application traffic recorded yet.'))
				]));
			}

			/* Devices table */
			clearEl(devBody);
			var devs = Array.isArray(sp.devices) ? sp.devices.slice() : [];
			devs.sort(function(a, b) {
				return ((b.rx_bytes || 0) + (b.tx_bytes || 0)) - ((a.rx_bytes || 0) + (a.tx_bytes || 0));
			});
			devs.forEach(function(d) {
				var pills = [];
				(d.top_apps || []).forEach(function(ta) {
					pills.push(E('span', {
						'style': 'display:inline-block;padding:2px 7px;margin:2px 4px 2px 0;border-radius:12px;font-size:0.82em;border:1px solid var(--border-color-medium,#cbd5e1);background:var(--background-color-low,#f1f5f9);'
					}, (ta.name || '--') + ' ' + fmtBytes(ta.bytes)));
				});
				devBody.appendChild(E('tr', { 'class': 'tr' }, [
					E('td', { 'class': 'td' }, [
						E('div', { 'style': 'font-weight:600;' }, d.hostname || d.ip),
						E('div', { 'style': 'font-size:0.8em;opacity:0.7;' }, d.ip + (d.mac ? (' · ' + d.mac) : ''))
					]),
					E('td', { 'class': 'td' }, '↓ ' + fmtRate(d.rx_bps) + ' / ↑ ' + fmtRate(d.tx_bps)),
					E('td', { 'class': 'td' }, fmtBytes((d.rx_bytes || 0) + (d.tx_bytes || 0))),
					E('td', { 'class': 'td' }, pills.length ? pills : '--'),
					E('td', { 'class': 'td', 'style': (d.blocked_hits > 0 ? 'color:#dc2626;font-weight:700;' : '') },
						String(d.blocked_hits || 0))
				]));
			});
			if (!devBody.firstChild) {
				devBody.appendChild(E('tr', { 'class': 'tr' }, [
					E('td', { 'class': 'td', 'colspan': '5' }, _('No active LAN device DPI records yet.'))
				]));
			}

			/* Recent events table */
			clearEl(evBody);
			var evs = Array.isArray(sp.events) ? sp.events.slice(0, 25) : [];
			evs.forEach(function(ev) {
				var badge = ev.blocked
					? E('span', { 'style': 'color:#fff;background:#dc2626;padding:2px 6px;border-radius:4px;font-size:0.82em;' }, _('Blocked'))
					: (ev.hqos_class > 0
						? E('span', { 'style': 'color:#fff;background:#2563eb;padding:2px 6px;border-radius:4px;font-size:0.82em;' }, 'HQoS Class ' + ev.hqos_class)
						: E('span', { 'style': 'opacity:0.75;font-size:0.82em;' }, _('Allowed')));
				evBody.appendChild(E('tr', { 'class': 'tr' }, [
					E('td', { 'class': 'td' }, fmtTime(ev.ts)),
					E('td', { 'class': 'td' }, ev.hostname || ev.ip),
					E('td', { 'class': 'td' }, [E('strong', {}, ev.app || '--'), ' ', E('span', { 'style': 'opacity:0.65;font-size:0.85em;' }, '[' + (ev.cat || '') + ']')]),
					E('td', { 'class': 'td' }, E('code', { 'style': 'font-size:0.85em;' }, ev.sni || '-')),
					E('td', { 'class': 'td' }, badge)
				]));
			});
			if (!evBody.firstChild) {
				evBody.appendChild(E('tr', { 'class': 'tr' }, [
					E('td', { 'class': 'td', 'colspan': '5' }, _('No DPI classification events yet.'))
				]));
			}
		}

		updateUI(lastStatus, lastStats);
		poll.add(function() {
			return Promise.all([callDpiStatus(), callDpiStats()]).then(function(res) {
				updateUI(res[0], res[1]);
			}).catch(function() {});
		}, 3);

		return E('div', {}, [
			E('h2', {}, _('DPI Real-Time Traffic & Application Identification')),
			E('div', { 'class': 'cbi-map-descr' },
				_('Powered by nDPI 5.0 + NFQUEUE + fw4 Smart Delayed Offload: inspects only initial handshake packets, then promotes flows directly to MT7987A PPE + WED 3.1 hardware acceleration while maintaining accurate hardware-MIB per-app and per-device traffic accounting.')),
			kpiGrid,
			toolbar,
			E('div', { 'class': 'cbi-section' }, [
				E('h3', {}, _('Traffic Breakdown by Category')),
				catBar,
				catTable
			]),
			E('div', { 'class': 'cbi-section' }, [
				E('h3', {}, _('Application Traffic Leaderboard (Hardware-Accelerated Accounting)')),
				appTable
			]),
			E('div', { 'class': 'cbi-section' }, [
				E('h3', {}, _('Per-Device Application Usage')),
				devTable
			]),
			E('div', { 'class': 'cbi-section' }, [
				E('h3', {}, _('Recent DPI Classification & Block Events')),
				evTable
			])
		]);
	}
});
