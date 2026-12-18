'use strict';
'require view';
'require rpc';
'require poll';

var callSummary = rpc.declare({
	object: 'luci.conntrack_stats',
	method: 'summary',
	expect: {}
});

function buildTrendSvg(samples, maxLimit) {
	var W = 600, H = 135;
	var padL = 46, padR = 16, padT = 14, padB = 22;
	var plotW = W - padL - padR;
	var plotH = H - padT - padB;
	var ns = 'http://www.w3.org/2000/svg';
	var svg = document.createElementNS(ns, 'svg');
	svg.setAttribute('viewBox', '0 0 ' + W + ' ' + H);
	svg.setAttribute('style', 'width:100%;max-width:720px;height:auto;background:var(--background-color-low,#f8f9fa);border:1px solid var(--border-color-medium,#d0d7de);border-radius:6px;display:block;');

	function addEl(tag, attrs, text) {
		var el = document.createElementNS(ns, tag);
		for (var k in attrs)
			el.setAttribute(k, attrs[k]);
		if (text !== undefined)
			el.textContent = text;
		svg.appendChild(el);
		return el;
	}

	var peak = 10;
	for (var i = 0; i < samples.length; i++) {
		if (samples[i] > peak)
			peak = samples[i];
	}
	var yMax = Math.max(20, Math.ceil(peak * 1.25 / 10) * 10);
	if (maxLimit > 0 && yMax > maxLimit)
		yMax = maxLimit;

	for (var g = 0; g <= 4; g++) {
		var v = Math.round(yMax * g / 4);
		var gy = padT + (1 - g / 4) * plotH;
		addEl('line', { x1: padL, y1: gy, x2: W - padR, y2: gy, stroke: '#e2e8f0', 'stroke-dasharray': g === 0 ? '' : '3,3' });
		addEl('text', { x: padL - 6, y: gy + 4, 'text-anchor': 'end', 'font-size': '10', fill: '#64748b' }, String(v));
	}

	if (samples.length >= 2) {
		var maxPts = 60;
		var d = [];
		var fillD = [];
		for (var j = 0; j < samples.length; j++) {
			var x = padL + (j / (maxPts - 1)) * plotW;
			var y = padT + (1 - Math.min(samples[j], yMax) / yMax) * plotH;
			if (j === 0) {
				d.push('M ' + x.toFixed(1) + ' ' + y.toFixed(1));
				fillD.push('M ' + x.toFixed(1) + ' ' + (padT + plotH).toFixed(1));
				fillD.push('L ' + x.toFixed(1) + ' ' + y.toFixed(1));
			} else {
				d.push('L ' + x.toFixed(1) + ' ' + y.toFixed(1));
				fillD.push('L ' + x.toFixed(1) + ' ' + y.toFixed(1));
			}
		}
		var lastX = padL + ((samples.length - 1) / (maxPts - 1)) * plotW;
		fillD.push('L ' + lastX.toFixed(1) + ' ' + (padT + plotH).toFixed(1));
		fillD.push('Z');
		addEl('path', { d: fillD.join(' '), fill: 'rgba(14, 165, 233, 0.16)' });
		addEl('path', { d: d.join(' '), fill: 'none', stroke: '#0284c7', 'stroke-width': '2' });
	}

	return svg;
}

return view.extend({
	load: function() {
		return callSummary();
	},

	render: function(initial) {
		var history = [];
		var filterText = '';
		var sortKey = 'total';
		var paused = false;
		var lastData = initial || {};

		function makeCard(title) {
			var valEl = E('div', { 'style': 'font-size:1.35em;font-weight:700;margin-top:4px;' }, '--');
			var subEl = E('div', { 'style': 'font-size:0.8em;opacity:0.7;margin-top:2px;' }, '');
			var card = E('div', {
				'style': 'padding:10px 12px;border:1px solid var(--border-color-medium,#d0d7de);border-radius:6px;background:var(--background-color-low,#f8f9fa);'
			}, [
				E('div', { 'style': 'font-size:0.85em;opacity:0.75;' }, title),
				valEl,
				subEl
			]);
			return { card: card, valEl: valEl, subEl: subEl };
		}

		var kpiGrid = E('div', {
			'style': 'display:grid;grid-template-columns:repeat(auto-fit,minmax(150px,1fr));gap:10px;margin-bottom:12px;'
		});

		var cTotal = makeCard(_('Active Connections'));
		var cProto = makeCard(_('TCP / UDP / ICMP'));
		var cTcpSt = makeCard(_('TCP ESTABLISHED / TIME_WAIT'));
		var cOffload = makeCard(_('HW Offloaded (Conntrack / PPE)'));
		var cIpVer = makeCard(_('IPv4 / IPv6'));

		kpiGrid.appendChild(cTotal.card);
		kpiGrid.appendChild(cProto.card);
		kpiGrid.appendChild(cTcpSt.card);
		kpiGrid.appendChild(cOffload.card);
		kpiGrid.appendChild(cIpVer.card);

		var gaugeFill = E('div', {
			'style': 'height:10px;width:0%;background:#0284c7;border-radius:5px;transition:width 0.3s;'
		});
		var gaugeWrap = E('div', {
			'style': 'height:10px;background:#e2e8f0;border-radius:5px;overflow:hidden;margin-bottom:12px;'
		}, [gaugeFill]);

		var trendHolder = E('div', { 'style': 'margin-bottom:14px;' });

		var searchInput = E('input', {
			'type': 'text',
			'placeholder': _('Filter by IP or hostname...'),
			'style': 'padding:5px 8px;min-width:220px;'
		});
		searchInput.addEventListener('input', function() {
			filterText = (searchInput.value || '').trim().toLowerCase();
			renderHosts(lastData);
		});

		var sortSel = E('select', { 'style': 'padding:5px 8px;' }, [
			E('option', { 'value': 'total' }, _('Sort by Total Connections')),
			E('option', { 'value': 'tcp' }, _('Sort by TCP')),
			E('option', { 'value': 'udp' }, _('Sort by UDP')),
			E('option', { 'value': 'established' }, _('Sort by ESTABLISHED')),
			E('option', { 'value': 'offloaded' }, _('Sort by HW Offloaded'))
		]);
		sortSel.addEventListener('change', function() {
			sortKey = sortSel.value;
			renderHosts(lastData);
		});

		var pauseBtn = E('button', {
			'class': 'btn cbi-button',
			'click': function() {
				paused = !paused;
				pauseBtn.textContent = paused ? _('Resume Auto-Refresh') : _('Pause Auto-Refresh');
			}
		}, _('Pause Auto-Refresh'));

		var tbody = E('tbody');
		var hostTable = E('table', { 'class': 'table' }, [
			E('tr', { 'class': 'tr table-titles' }, [
				E('th', { 'class': 'th' }, _('Source IP')),
				E('th', { 'class': 'th' }, _('Hostname')),
				E('th', { 'class': 'th' }, _('Total')),
				E('th', { 'class': 'th' }, _('TCP')),
				E('th', { 'class': 'th' }, _('ESTABLISHED')),
				E('th', { 'class': 'th' }, _('UDP')),
				E('th', { 'class': 'th' }, _('Other')),
				E('th', { 'class': 'th' }, _('Offloaded')),
				E('th', { 'class': 'th' }, _('Share'))
			]),
			tbody
		]);

		function renderHosts(s) {
			while (tbody.firstChild)
				tbody.removeChild(tbody.firstChild);

			var totalParsed = s.parsed || s.count || 1;
			var hosts = Array.isArray(s.hosts) ? s.hosts.slice() : [];
			if (filterText) {
				hosts = hosts.filter(function(h) {
					return (h.ip || '').toLowerCase().indexOf(filterText) !== -1 ||
					       (h.host || '').toLowerCase().indexOf(filterText) !== -1;
				});
			}
			hosts.sort(function(a, b) {
				return (b[sortKey] || 0) - (a[sortKey] || 0);
			});

			if (hosts.length === 0) {
				tbody.appendChild(E('tr', { 'class': 'tr' }, [
					E('td', { 'class': 'td', 'colspan': '9' }, _('No matching active connections.'))
				]));
				return;
			}

			hosts.slice(0, 100).forEach(function(h) {
				var pct = Math.min(100, (h.total * 100) / Math.max(1, totalParsed));
				tbody.appendChild(E('tr', { 'class': 'tr' }, [
					E('td', { 'class': 'td' }, E('code', {}, h.ip || '--')),
					E('td', { 'class': 'td' }, h.host || '--'),
					E('td', { 'class': 'td' }, E('strong', {}, String(h.total || 0))),
					E('td', { 'class': 'td' }, String(h.tcp || 0)),
					E('td', { 'class': 'td' }, String(h.established || 0)),
					E('td', { 'class': 'td' }, String(h.udp || 0)),
					E('td', { 'class': 'td' }, String(h.other || 0)),
					E('td', { 'class': 'td' }, String(h.offloaded || 0)),
					E('td', { 'class': 'td' }, [
						E('div', { 'style': 'display:flex;align-items:center;gap:6px;' }, [
							E('div', { 'style': 'width:70px;height:8px;background:#e2e8f0;border-radius:4px;overflow:hidden;' }, [
								E('div', { 'style': 'height:8px;width:' + pct.toFixed(1) + '%;background:#2563eb;' })
							]),
							E('span', { 'style': 'font-size:0.85em;' }, pct.toFixed(1) + '%')
						])
					])
				]));
			});
		}

		function updateView(s) {
			lastData = s || {};
			var cnt = s.count || 0;
			var mx = s.max || 16384;
			var pct = Math.min(100, (cnt * 100) / Math.max(1, mx));

			cTotal.valEl.textContent = cnt + ' / ' + mx;
			cTotal.subEl.textContent = pct.toFixed(1) + '% ' + _('of conntrack table');
			gaugeFill.style.width = pct.toFixed(1) + '%';
			gaugeFill.style.background = pct > 80 ? '#dc2626' : (pct > 55 ? '#d97706' : '#0284c7');

			var pr = s.proto || {};
			cProto.valEl.textContent = (pr.tcp || 0) + ' / ' + (pr.udp || 0) + ' / ' + (pr.icmp || 0);
			cProto.subEl.textContent = _('Other') + ': ' + (pr.other || 0);

			var ts = s.tcp_states || {};
			cTcpSt.valEl.textContent = (ts.ESTABLISHED || 0) + ' / ' + (ts.TIME_WAIT || 0);
			cTcpSt.subEl.textContent = 'SYN: ' + (ts.SYN || 0) + ' | FIN: ' + (ts.FIN_WAIT || 0);

			cOffload.valEl.textContent = (s.offloaded || 0) + ' / ' + (s.ppe_bound || 0);
			cOffload.subEl.textContent = _('Flowtable / MTK PPE bind');

			cIpVer.valEl.textContent = (s.ipv4 || 0) + ' / ' + (s.ipv6 || 0);
			cIpVer.subEl.textContent = _('Active hosts') + ': ' + (Array.isArray(s.hosts) ? s.hosts.length : 0);

			history.push(cnt);
			if (history.length > 60)
				history.shift();
			while (trendHolder.firstChild)
				trendHolder.removeChild(trendHolder.firstChild);
			trendHolder.appendChild(buildTrendSvg(history, mx));

			renderHosts(s);
		}

		updateView(lastData);

		poll.add(function() {
			if (paused)
				return Promise.resolve();
			return callSummary().then(updateView).catch(function() {});
		}, 3);

		return E('div', { 'class': 'cbi-map' }, [
			E('h2', {}, _('Real-Time Network Connection Count Statistics')),
			E('div', { 'class': 'cbi-map-descr' },
				_('Live conntrack table usage, protocol/TCP state breakdown, hardware offload counts, and per-host connection rankings. For long-term historical graphs, see Status -> Statistics -> Conntrack.')),
			E('div', { 'class': 'cbi-section' }, [
				kpiGrid,
				gaugeWrap,
				E('div', { 'style': 'font-size:0.9em;opacity:0.8;margin-bottom:4px;' },
					_('Live Connection Count Trend (3s interval, last 3 minutes):')),
				trendHolder
			]),
			E('div', { 'class': 'cbi-section' }, [
				E('h3', {}, _('Per-Host Active Connection Ranking')),
				E('div', { 'style': 'display:flex;flex-wrap:wrap;gap:8px;align-items:center;margin-bottom:10px;' }, [
					searchInput,
					sortSel,
					pauseBtn
				]),
				hostTable
			])
		]);
	},

	handleSaveApply: null,
	handleSave: null,
	handleReset: null
});
