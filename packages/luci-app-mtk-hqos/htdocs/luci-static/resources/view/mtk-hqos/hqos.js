'use strict';
'require view';
'require form';
'require uci';
'require rpc';
'require poll';
'require ui';

var callHqosStatus = rpc.declare({
	object: 'luci.mtk_hqos',
	method: 'status',
	expect: {}
});

var callEnableHwOffload = rpc.declare({
	object: 'luci.mtk_hqos',
	method: 'enable_hw_offload',
	expect: {}
});

function fmtRate(kbps) {
	if (!kbps || kbps <= 0)
		return _('Unlimited');
	if (kbps >= 1000)
		return (kbps / 1000).toFixed(kbps % 1000 === 0 ? 0 : 1) + ' Mbps';
	return kbps + ' kbps';
}

function queueRole(qid) {
	if (qid === 0) return _('WAN Default (eth0 / SCH0)');
	if (qid === 1) return _('LAN Default (eth1 / SCH1)');
	if (qid >= 4 && qid <= 15) return _('Upload Class %d (WAN eth0)').format(qid - 3);
	if (qid >= 20 && qid <= 31) return _('Download Class %d (LAN eth1)').format(qid - 19);
	return _('Queue %d').format(qid);
}

return view.extend({
	load: function() {
		return Promise.all([
			uci.load('mtk_hqos'),
			callHqosStatus()
		]);
	},

	render: function(data) {
		var st = data[1] || {};

		var kpiGrid = E('div', {
			'style': 'display:grid;grid-template-columns:repeat(auto-fit,minmax(160px,1fr));gap:10px;margin-bottom:12px;'
		});

		function makeCard(title) {
			var valEl = E('div', { 'style': 'font-size:1.25em;font-weight:700;margin-top:4px;' }, '--');
			var card = E('div', {
				'style': 'padding:10px 12px;border:1px solid var(--border-color-medium,#d0d7de);border-radius:6px;background:var(--background-color-low,#f8f9fa);'
			}, [
				E('div', { 'style': 'font-size:0.85em;opacity:0.75;' }, title),
				valEl
			]);
			return { card: card, valEl: valEl };
		}

		var cKernel = makeCard(_('QDMA HQoS Kernel Engine'));
		var cFw = makeCard(_('PPE Hardware Offload (fw4)'));
		var cWed = makeCard(_('Wi-Fi WED 3.1 Offload'));
		var cFlows = makeCard(_('PPE Hardware-Bound Flows'));
		var cNft = makeCard(_('nftables Classification'));
		var cDpi = makeCard(_('DPI App Linkage (nDPI 5.0)'));

		kpiGrid.appendChild(cKernel.card);
		kpiGrid.appendChild(cFw.card);
		kpiGrid.appendChild(cWed.card);
		kpiGrid.appendChild(cFlows.card);
		kpiGrid.appendChild(cNft.card);
		kpiGrid.appendChild(cDpi.card);

		var offloadWarn = E('div', {
			'class': 'alert-message warning',
			'style': 'display:none;margin-bottom:12px;'
		});

		var enableOffloadBtn = E('button', {
			'class': 'btn cbi-button cbi-button-action',
			'style': 'margin-left:10px;',
			'click': ui.createHandlerFn(this, function() {
				return callEnableHwOffload().then(function() {
					ui.addNotification(null, E('p', _('Firewall hardware flow offloading enabled.')), 'info');
				});
			})
		}, _('Enable Hardware Flow Offloading Now'));

		offloadWarn.appendChild(E('span', {}, _('Hardware flow offloading is currently disabled in Firewall4. Enable it for full 2.5GbE PPE + QDMA line-rate HQoS.')));
		offloadWarn.appendChild(enableOffloadBtn);

		var qTableBody = E('tbody');
		var qTable = E('table', { 'class': 'table', 'style': 'margin-top:8px;' }, [
			E('tr', { 'class': 'tr table-titles' }, [
				E('th', { 'class': 'th' }, _('QID')),
				E('th', { 'class': 'th' }, _('Role / Direction')),
				E('th', { 'class': 'th' }, _('Scheduler')),
				E('th', { 'class': 'th' }, _('Min Guaranteed')),
				E('th', { 'class': 'th' }, _('Max Cap')),
				E('th', { 'class': 'th' }, _('WFQ Weight')),
				E('th', { 'class': 'th' }, _('HW Register'))
			]),
			qTableBody
		]);

		function updateLive(s) {
			if (!s.kernel_support) {
				cKernel.valEl.textContent = _('Not Detected');
				cKernel.valEl.style.color = '#dc2626';
			} else if (s.hw_enabled) {
				cKernel.valEl.textContent = _('ACTIVE (HW)');
				cKernel.valEl.style.color = '#16a34a';
			} else {
				cKernel.valEl.textContent = _('Ready (Disabled)');
				cKernel.valEl.style.color = '#64748b';
			}

			var hwOff = s.fw_flow_offloading && s.fw_flow_offloading_hw;
			cFw.valEl.textContent = hwOff ? _('Enabled (PPE)') : _('Disabled');
			cFw.valEl.style.color = hwOff ? '#16a34a' : '#d97706';
			offloadWarn.style.display = hwOff ? 'none' : '';

			if (s.wed_enabled && s.wed_active) {
				cWed.valEl.textContent = _('Active (WED 3.1)');
				cWed.valEl.style.color = '#16a34a';
			} else if (s.wed_enabled) {
				cWed.valEl.textContent = _('Enabled (Waiting)');
				cWed.valEl.style.color = '#d97706';
			} else {
				cWed.valEl.textContent = _('Disabled');
				cWed.valEl.style.color = '#64748b';
			}

			cFlows.valEl.textContent = String(s.ppe_bound_flows || 0);
			cNft.valEl.textContent = s.nft_active ? _('Loaded (prio -5)') : _('Inactive');

			if (s.dpi_linked) {
				cDpi.valEl.textContent = _('Linked (Delay %d pkts)').format(s.dpi_delay_packets || 25);
				cDpi.valEl.style.color = '#16a34a';
			} else if (s.dpi_running) {
				cDpi.valEl.textContent = _('DPI Running (HQoS Off)');
				cDpi.valEl.style.color = '#d97706';
			} else {
				cDpi.valEl.textContent = _('Disabled');
				cDpi.valEl.style.color = '#64748b';
			}

			while (qTableBody.firstChild)
				qTableBody.removeChild(qTableBody.firstChild);

			var qs = Array.isArray(s.queues) ? s.queues : [];
			if (qs.length === 0) {
				qTableBody.appendChild(E('tr', { 'class': 'tr' }, [
					E('td', { 'class': 'td', 'colspan': '7' }, _('No active hardware HQoS queues programmed yet.'))
				]));
			} else {
				qs.forEach(function(q) {
					qTableBody.appendChild(E('tr', { 'class': 'tr' }, [
						E('td', { 'class': 'td' }, 'Q' + q.qid),
						E('td', { 'class': 'td' }, queueRole(q.qid)),
						E('td', { 'class': 'td' }, 'SCH' + q.sch),
						E('td', { 'class': 'td' }, fmtRate(q.min_kbps)),
						E('td', { 'class': 'td' }, fmtRate(q.max_kbps)),
						E('td', { 'class': 'td' }, String(q.weight)),
						E('td', { 'class': 'td' }, E('code', {}, q.raw || '--'))
					]));
				});
			}
		}

		var statusBox = E('div', { 'class': 'cbi-section', 'style': 'margin-bottom:16px;' }, [
			E('h3', {}, _('Hardware QoS Live Status (MT7987A PPE + 32-Queue QDMA)')),
			kpiGrid,
			offloadWarn,
			E('div', { 'style': 'font-size:0.9em;opacity:0.8;margin-bottom:4px;' },
				_('Active QDMA Hardware Queue Shapers (read live from silicon registers):')),
			qTable,
			E('p', { 'style': 'font-size:0.85em;opacity:0.75;margin-top:8px;' },
				_('Note: QDMA hardware queues shape WAN upload (eth0 / SCH0, including Wi-Fi -> WAN) and wired LAN download (eth1 / SCH1) at line rate (~0% CPU). For WAN -> Wi-Fi wireless download, DSCP/WMM priority is preserved automatically, or use SQM (CAKE) if software ingress AQM is desired.'))
		]);

		updateLive(st);
		poll.add(function() {
			return callHqosStatus().then(updateLive).catch(function() {});
		}, 4);

		var m = new form.Map('mtk_hqos', _('MediaTek Hardware QoS (HQoS)'),
			_('Configure MT7987A PPE + QDMA hardware priority queues, guaranteed/capped bandwidth shapers, and pre-offload nftables traffic classification rules.'));

		var s = m.section(form.NamedSection, 'main', 'hqos', _('Global Settings'));

		var o = s.option(form.Flag, 'enabled', _('Enable Hardware QoS'));
		o.rmempty = false;
		o.default = '0';

		o = s.option(form.Value, 'wan_max_mbps', _('WAN Upload Total Cap (Mbps)'));
		o.description = _('Global fallback upload ceiling for classes whose Max Upload is 0 (0 = unlimited). Set ~95% of your ISP upload bandwidth for best queuing control.');
		o.datatype = 'range(0,2500)';
		o.default = '1000';

		o = s.option(form.Value, 'lan_max_mbps', _('LAN Download Total Cap (Mbps)'));
		o.description = _('Global fallback download ceiling for classes whose Max Download is 0 (0 = unlimited).');
		o.datatype = 'range(0,2500)';
		o.default = '2500';

		o = s.option(form.Value, 'default_class', _('Default Class ID for Unmatched Traffic'));
		o.description = _('Class ID (1-12) assigned to flows that do not match any specific rule below.');
		o.datatype = 'range(1,12)';
		o.default = '3';

		var clsSec = m.section(form.TableSection, 'class', _('Hardware QoS Priority Classes (1–12)'),
			_('Each class maps to two dedicated hardware QDMA queues: Upload Q(3+ID) on SCH0 and Download Q(19+ID) on SCH1. Higher WFQ weight receives more bandwidth during congestion.'));
		clsSec.addremove = true;
		clsSec.anonymous = true;

		o = clsSec.option(form.Value, 'id', _('Class ID'));
		o.datatype = 'range(1,12)';
		o.rmempty = false;

		o = clsSec.option(form.Value, 'name', _('Name'));
		o.rmempty = false;

		o = clsSec.option(form.Value, 'up_min_kbps', _('Up Min (kbps)'));
		o.datatype = 'uinteger';
		o.default = '0';

		o = clsSec.option(form.Value, 'up_max_kbps', _('Up Max (kbps)'));
		o.datatype = 'uinteger';
		o.default = '0';

		o = clsSec.option(form.Value, 'down_min_kbps', _('Down Min (kbps)'));
		o.datatype = 'uinteger';
		o.default = '0';

		o = clsSec.option(form.Value, 'down_max_kbps', _('Down Max (kbps)'));
		o.datatype = 'uinteger';
		o.default = '0';

		o = clsSec.option(form.Value, 'weight', _('Weight (1-63)'));
		o.datatype = 'range(1,63)';
		o.default = '16';

		o = clsSec.option(form.ListValue, 'dscp_mark', _('DSCP Mark'));
		o.value('', _('Keep'));
		o.value('ef', 'EF (VoIP / WMM VO)');
		o.value('cs5', 'CS5 (Gaming / WMM VI)');
		o.value('af41', 'AF41 (Video / WMM VI)');
		o.value('cs0', 'CS0 (Best Effort)');
		o.value('cs1', 'CS1 (Bulk / WMM BK)');
		o.default = '';

		var ruleSec = m.section(form.TableSection, 'rule', _('Traffic Classification Rules (Evaluated Top-to-Bottom Before PPE Offload)'),
			_('Assign flows by IP/CIDR, MAC address, protocol, destination ports, or DSCP to a Hardware QoS Class ID.'));
		ruleSec.addremove = true;
		ruleSec.anonymous = true;
		ruleSec.sortable = true;

		o = ruleSec.option(form.Flag, 'enabled', _('Enable'));
		o.default = '1';
		o.editable = true;

		o = ruleSec.option(form.Value, 'name', _('Rule Name'));

		o = ruleSec.option(form.Value, 'ip', _('IP / CIDR'));
		o.placeholder = '192.168.1.50';

		o = ruleSec.option(form.Value, 'mac', _('Source MAC'));
		o.placeholder = 'aa:bb:cc:dd:ee:ff';

		o = ruleSec.option(form.ListValue, 'proto', _('Protocol'));
		o.value('any', _('Any'));
		o.value('tcpudp', 'TCP+UDP');
		o.value('tcp', 'TCP');
		o.value('udp', 'UDP');
		o.value('icmp', 'ICMP');
		o.default = 'tcpudp';

		o = ruleSec.option(form.Value, 'dports', _('Dest Ports'));
		o.placeholder = '53,853,3478-3497';

		o = ruleSec.option(form.ListValue, 'dscp', _('Match DSCP'));
		o.value('', _('Any'));
		o.value('ef', 'EF');
		o.value('cs5', 'CS5');
		o.value('af41', 'AF41');
		o.value('cs1', 'CS1');
		o.default = '';

		o = ruleSec.option(form.Value, 'class_id', _('Target Class ID'));
		o.datatype = 'range(1,12)';
		o.rmempty = false;
		o.default = '1';

		return m.render().then(function(formEl) {
			return E('div', {}, [statusBox, formEl]);
		});
	}
});
