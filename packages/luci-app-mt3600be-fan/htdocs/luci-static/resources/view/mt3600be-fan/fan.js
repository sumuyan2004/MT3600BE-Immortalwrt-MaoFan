'use strict';
'require view';
'require form';
'require uci';
'require rpc';
'require poll';
'require ui';

var callFanStatus = rpc.declare({
	object: 'luci.mt3600be_fan',
	method: 'status',
	expect: {}
});

var callSetManual = rpc.declare({
	object: 'luci.mt3600be_fan',
	method: 'set_manual',
	params: ['pwm'],
	expect: {}
});

function fmtTemp(mc) {
	if (!mc || mc <= 0)
		return '--';
	return (mc / 1000).toFixed(1) + ' \u00b0C';
}

function getCurvePointsFromUci() {
	var pts = [];
	uci.sections('mt3600be_fan', 'point', function(s) {
		var t = parseInt(s.temp, 10);
		var p = parseInt(s.pwm, 10);
		if (!isNaN(t) && !isNaN(p)) {
			pts.push({ temp: t, pwm: Math.max(0, Math.min(100, p)) });
		}
	});
	pts.sort(function(a, b) { return a.temp - b.temp; });
	return pts;
}

function buildCurveSvg(points, curTemp, curPct, emergTemp) {
	var W = 560, H = 210;
	var padL = 46, padR = 20, padT = 18, padB = 34;
	var plotW = W - padL - padR;
	var plotH = H - padT - padB;
	var minT = 20, maxT = 100;

	function xOf(t) {
		var clamped = Math.max(minT, Math.min(maxT, t));
		return padL + ((clamped - minT) / (maxT - minT)) * plotW;
	}
	function yOf(p) {
		var clamped = Math.max(0, Math.min(100, p));
		return padT + (1 - clamped / 100) * plotH;
	}

	var ns = 'http://www.w3.org/2000/svg';
	var svg = document.createElementNS(ns, 'svg');
	svg.setAttribute('viewBox', '0 0 ' + W + ' ' + H);
	svg.setAttribute('style', 'width:100%;max-width:640px;height:auto;background:var(--background-color-low,#f8f9fa);border:1px solid var(--border-color-medium,#d0d7de);border-radius:6px;display:block;');

	function addEl(tag, attrs, text) {
		var el = document.createElementNS(ns, tag);
		for (var k in attrs) {
			el.setAttribute(k, attrs[k]);
		}
		if (text !== undefined)
			el.textContent = text;
		svg.appendChild(el);
		return el;
	}

	// Grid lines (Y: 0..100%)
	for (var p = 0; p <= 100; p += 25) {
		var gy = yOf(p);
		addEl('line', { x1: padL, y1: gy, x2: W - padR, y2: gy, stroke: '#cbd5e1', 'stroke-dasharray': p === 0 ? '' : '3,3' });
		addEl('text', { x: padL - 6, y: gy + 4, 'text-anchor': 'end', 'font-size': '11', fill: '#64748b' }, p + '%');
	}

	// Grid lines (X: 20..100 C)
	for (var t = minT; t <= maxT; t += 10) {
		var gx = xOf(t);
		addEl('line', { x1: gx, y1: padT, x2: gx, y2: H - padB, stroke: '#e2e8f0', 'stroke-dasharray': t === minT ? '' : '3,3' });
		addEl('text', { x: gx, y: H - padB + 16, 'text-anchor': 'middle', 'font-size': '11', fill: '#64748b' }, t + '\u00b0C');
	}

	// Emergency temperature marker line
	if (emergTemp >= minT && emergTemp <= maxT) {
		var ex = xOf(emergTemp);
		addEl('line', { x1: ex, y1: padT, x2: ex, y2: H - padB, stroke: '#ef4444', 'stroke-width': '1.5', 'stroke-dasharray': '4,3' });
		addEl('text', { x: ex - 3, y: padT + 12, 'text-anchor': 'end', 'font-size': '10', fill: '#ef4444' }, _('Failsafe') + ' ' + emergTemp + '\u00b0C');
	}

	// Build piecewise curve path
	if (points.length > 0) {
		var d = [];
		var fillD = [];
		d.push('M ' + xOf(minT).toFixed(1) + ' ' + yOf(points[0].pwm).toFixed(1));
		fillD.push('M ' + xOf(minT).toFixed(1) + ' ' + yOf(0).toFixed(1));
		fillD.push('L ' + xOf(minT).toFixed(1) + ' ' + yOf(points[0].pwm).toFixed(1));

		for (var i = 0; i < points.length; i++) {
			var px = xOf(points[i].temp).toFixed(1);
			var py = yOf(points[i].pwm).toFixed(1);
			d.push('L ' + px + ' ' + py);
			fillD.push('L ' + px + ' ' + py);
		}
		var lastP = points[points.length - 1].pwm;
		d.push('L ' + xOf(maxT).toFixed(1) + ' ' + yOf(lastP).toFixed(1));
		fillD.push('L ' + xOf(maxT).toFixed(1) + ' ' + yOf(lastP).toFixed(1));
		fillD.push('L ' + xOf(maxT).toFixed(1) + ' ' + yOf(0).toFixed(1));
		fillD.push('Z');

		addEl('path', { d: fillD.join(' '), fill: 'rgba(37, 99, 235, 0.12)' });
		addEl('path', { d: d.join(' '), fill: 'none', stroke: '#2563eb', 'stroke-width': '2.5' });

		for (var j = 0; j < points.length; j++) {
			addEl('circle', {
				cx: xOf(points[j].temp).toFixed(1),
				cy: yOf(points[j].pwm).toFixed(1),
				r: '4',
				fill: '#ffffff',
				stroke: '#2563eb',
				'stroke-width': '2'
			});
		}
	}

	// Live operating point marker
	if (curTemp > 0) {
		var cx = xOf(curTemp).toFixed(1);
		var cy = yOf(curPct).toFixed(1);
		addEl('circle', { cx: cx, cy: cy, r: '8', fill: 'rgba(22, 163, 74, 0.25)' });
		addEl('circle', { cx: cx, cy: cy, r: '4.5', fill: '#16a34a', stroke: '#ffffff', 'stroke-width': '1.5' });
	}

	return svg;
}

return view.extend({
	load: function() {
		return Promise.all([
			uci.load('mt3600be_fan'),
			callFanStatus()
		]);
	},

	render: function(data) {
		var st = data[1] || {};
		var statusBox = E('div', { 'class': 'cbi-section', 'style': 'margin-bottom:16px;' });
		var chartHolder = E('div', { 'style': 'margin-top:12px;' });
		var sliderValEl = E('span', { 'style': 'font-weight:bold;min-width:48px;display:inline-block;text-align:right;' }, (uci.get('mt3600be_fan', 'main', 'manual_pwm') || '50') + '%');
		var sliderEl = E('input', {
			'type': 'range',
			'min': '0',
			'max': '100',
			'step': '1',
			'value': uci.get('mt3600be_fan', 'main', 'manual_pwm') || '50',
			'style': 'flex:1;max-width:320px;vertical-align:middle;'
		});

		sliderEl.addEventListener('input', function() {
			sliderValEl.textContent = sliderEl.value + '%';
		});

		var applyBtn = E('button', {
			'class': 'btn cbi-button cbi-button-action',
			'click': ui.createHandlerFn(this, function() {
				var pct = parseInt(sliderEl.value, 10) || 0;
				return callSetManual(pct).then(function() {
					ui.addNotification(null, E('p', _('Manual fan speed set to %d%%').format(pct)), 'info');
					return uci.load('mt3600be_fan');
				});
			})
		}, _('Apply Manual Speed Now'));

		var kpiGrid = E('div', {
			'style': 'display:grid;grid-template-columns:repeat(auto-fit,minmax(145px,1fr));gap:10px;margin-bottom:12px;'
		});

		function makeCard(title, id) {
			var valEl = E('div', { 'style': 'font-size:1.35em;font-weight:700;margin-top:4px;', 'id': id }, '--');
			var card = E('div', {
				'style': 'padding:10px 12px;border:1px solid var(--border-color-medium,#d0d7de);border-radius:6px;background:var(--background-color-low,#f8f9fa);'
			}, [
				E('div', { 'style': 'font-size:0.85em;opacity:0.75;' }, title),
				valEl
			]);
			return { card: card, valEl: valEl };
		}

		var cCpu = makeCard(_('CPU Temperature'), 'fan-cpu-temp');
		var cWifi = makeCard(_('Wi-Fi Temperature (2.4G / 5G)'), 'fan-wifi-temp');
		var cRpm = makeCard(_('Fan Speed (RPM)'), 'fan-rpm');
		var cPwm = makeCard(_('PWM Duty Cycle'), 'fan-pwm');
		var cMode = makeCard(_('Active Mode / Policy'), 'fan-mode');

		kpiGrid.appendChild(cCpu.card);
		kpiGrid.appendChild(cWifi.card);
		kpiGrid.appendChild(cRpm.card);
		kpiGrid.appendChild(cPwm.card);
		kpiGrid.appendChild(cMode.card);

		var quickManualBar = E('div', {
			'style': 'display:flex;flex-wrap:wrap;align-items:center;gap:10px;padding:10px 12px;border:1px solid var(--border-color-medium,#d0d7de);border-radius:6px;margin-top:10px;'
		}, [
			E('strong', {}, _('Quick Manual Override:')),
			sliderEl,
			sliderValEl,
			applyBtn
		]);

		function updateLive(s) {
			cCpu.valEl.textContent = fmtTemp(s.cpu_temp_mc);
			var w0 = s.wifi0_temp_mc > 0 ? (s.wifi0_temp_mc / 1000).toFixed(0) : '--';
			var w1 = s.wifi1_temp_mc > 0 ? (s.wifi1_temp_mc / 1000).toFixed(0) : '--';
			cWifi.valEl.textContent = w0 + ' / ' + w1 + ' \u00b0C';
			cRpm.valEl.textContent = (s.rpm || 0) + ' RPM';
			cPwm.valEl.textContent = (s.pwm_pct || 0) + '% (' + (s.pwm_raw || 0) + '/255)';
			var modeLabel = s.failsafe ? _('FAILSAFE 100%') : (s.mode || 'curve');
			cMode.valEl.textContent = modeLabel + ' / ' + (s.policy || '--');

			var pts = getCurvePointsFromUci();
			var emerg = parseInt(uci.get('mt3600be_fan', 'main', 'emergency_temp') || '88', 10);
			var effT = s.effective_temp || Math.round((s.cpu_temp_mc || 0) / 1000);
			while (chartHolder.firstChild)
				chartHolder.removeChild(chartHolder.firstChild);
			chartHolder.appendChild(buildCurveSvg(pts, effT, s.pwm_pct || 0, emerg));
		}

		statusBox.appendChild(E('h3', {}, _('Live Thermal & Fan Telemetry')));
		statusBox.appendChild(kpiGrid);
		statusBox.appendChild(E('div', { 'style': 'font-size:0.9em;opacity:0.8;margin-bottom:4px;' },
			_('Cooling Curve Preview (green dot = live operating point)')));
		statusBox.appendChild(chartHolder);
		statusBox.appendChild(quickManualBar);

		updateLive(st);

		poll.add(function() {
			return callFanStatus().then(updateLive).catch(function() {});
		}, 2);

		// UCI Form
		var m = new form.Map('mt3600be_fan', _('GL-MT3600BE Fan Control'),
			_('Configure custom temperature-to-PWM cooling curve, manual fan speed, and thermal failsafe for GL.iNet GL-MT3600BE.'));

		var s = m.section(form.NamedSection, 'main', 'fan', _('General Settings'));
		s.anonymous = false;

		var o = s.option(form.Flag, 'enabled', _('Enable Fan Controller'));
		o.rmempty = false;
		o.default = '1';

		o = s.option(form.ListValue, 'mode', _('Control Mode'));
		o.value('curve', _('Custom Cooling Curve'));
		o.value('manual', _('Manual Fixed Speed'));
		o.value('kernel', _('Kernel Default (step_wise)'));
		o.default = 'curve';

		o = s.option(form.ListValue, 'sensor', _('Temperature Sensor Source'));
		o.value('max', _('Highest of CPU & Wi-Fi (Recommended)'));
		o.value('cpu', _('CPU Only (thermal_zone0)'));
		o.value('wifi', _('Wi-Fi Chip Only (MT7990)'));
		o.default = 'max';
		o.depends('mode', 'curve');

		o = s.option(form.Value, 'manual_pwm', _('Manual Fan Speed (%)'));
		o.datatype = 'range(0,100)';
		o.default = '50';
		o.depends('mode', 'manual');

		o = s.option(form.Value, 'poll_interval', _('Polling Interval (seconds)'));
		o.datatype = 'range(1,30)';
		o.default = '2';

		o = s.option(form.Value, 'hysteresis', _('Hysteresis (\u00b0C)'));
		o.description = _('Temperature drop required before stepping fan speed down, preventing rapid speed oscillation.');
		o.datatype = 'range(0,15)';
		o.default = '3';
		o.depends('mode', 'curve');

		o = s.option(form.Value, 'min_running_pwm', _('Minimum Running Duty (%)'));
		o.description = _('Minimum non-zero PWM percentage in curve mode so the blower spins smoothly.');
		o.datatype = 'range(0,100)';
		o.default = '20';
		o.depends('mode', 'curve');

		o = s.option(form.Flag, 'kickstart_enable', _('Spin-Up Kickstart'));
		o.description = _('Briefly pulse fan PWM when starting from 0 RPM to overcome static friction.');
		o.default = '1';

		o = s.option(form.Value, 'kickstart_pwm', _('Kickstart Pulse Duty (%)'));
		o.datatype = 'range(30,100)';
		o.default = '60';
		o.depends('kickstart_enable', '1');

		o = s.option(form.Value, 'emergency_temp', _('Emergency Failsafe Temperature (\u00b0C)'));
		o.description = _('Forces 100% fan speed immediately whenever temperature reaches or exceeds this limit, even in Manual mode.');
		o.datatype = 'range(60,110)';
		o.default = '88';

		var ptsSec = m.section(form.TableSection, 'point', _('Cooling Curve Points'),
			_('Fan duty cycle is linearly interpolated between points sorted by temperature.'));
		ptsSec.addremove = true;
		ptsSec.anonymous = true;
		ptsSec.sortable = false;

		o = ptsSec.option(form.Value, 'temp', _('Temperature (\u00b0C)'));
		o.datatype = 'range(20,105)';
		o.rmempty = false;

		o = ptsSec.option(form.Value, 'pwm', _('Fan Duty (%)'));
		o.datatype = 'range(0,100)';
		o.rmempty = false;

		return m.render().then(function(formEl) {
			return E('div', {}, [statusBox, formEl]);
		});
	}
});
