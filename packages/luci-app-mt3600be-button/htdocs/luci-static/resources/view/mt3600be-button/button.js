'use strict';
'require view';
'require form';
'require uci';
'require rpc';
'require poll';
'require ui';

var callBtnStatus = rpc.declare({
	object: 'luci.mt3600be_button',
	method: 'status',
	expect: {}
});

var callBtnTest = rpc.declare({
	object: 'luci.mt3600be_button',
	method: 'test_action',
	params: ['section'],
	expect: {}
});

function populateActions(opt, includeToggle) {
	opt.value('none', _('None (Disabled)'));
	opt.value('wifi_on', _('Enable All Wi-Fi Radios'));
	opt.value('wifi_off', _('Disable All Wi-Fi Radios'));
	if (includeToggle)
		opt.value('wifi_toggle', _('Toggle All Wi-Fi Radios'));
	opt.value('led_on', _('Turn Status LEDs ON'));
	opt.value('led_off', _('Turn Status LEDs OFF'));
	if (includeToggle)
		opt.value('led_toggle', _('Toggle Status LEDs'));
	opt.value('fan_turbo', _('Fan Turbo Mode (100%)'));
	opt.value('fan_curve', _('Fan Automatic Cooling Curve'));
	if (includeToggle)
		opt.value('fan_toggle', _('Toggle Fan Turbo / Curve'));
	opt.value('vpn_on', _('Start Configured VPN Interface'));
	opt.value('vpn_off', _('Stop Configured VPN Interface'));
	if (includeToggle)
		opt.value('vpn_toggle', _('Toggle Configured VPN Interface'));
	opt.value('hqos_on', _('Enable Hardware QoS'));
	opt.value('hqos_off', _('Disable Hardware QoS'));
	opt.value('custom', _('Custom Shell Command'));
}

return view.extend({
	load: function() {
		return Promise.all([
			uci.load('mt3600be_button'),
			callBtnStatus()
		]);
	},

	render: function(data) {
		var st = data[1] || {};

		var stateBadge = E('span', {
			'style': 'display:inline-block;padding:3px 10px;border-radius:12px;font-weight:700;margin-left:8px;'
		}, '--');
		var logPre = E('pre', {
			'style': 'max-height:130px;overflow:auto;padding:8px 10px;margin-top:8px;border:1px solid var(--border-color-medium,#d0d7de);border-radius:6px;background:var(--background-color-low,#f8f9fa);font-size:12px;'
		}, _('No button events recorded yet.'));

		function updateStatus(s) {
			var sw = s.switch_state || 'unknown';
			if (sw === 'on') {
				stateBadge.textContent = _('ON (GPIO 3 HIGH)');
				stateBadge.style.background = '#dcfce7';
				stateBadge.style.color = '#166534';
			} else if (sw === 'off') {
				stateBadge.textContent = _('OFF (GPIO 3 LOW)');
				stateBadge.style.background = '#e2e8f0';
				stateBadge.style.color = '#334155';
			} else {
				stateBadge.textContent = _('Unknown');
				stateBadge.style.background = '#fef3c7';
				stateBadge.style.color = '#92400e';
			}
			logPre.textContent = (s.log && s.log.trim()) ? s.log : _('No button events recorded yet.');
		}

		function makeTestBtn(label, sec) {
			return E('button', {
				'class': 'btn cbi-button',
				'style': 'margin-right:8px;',
				'click': ui.createHandlerFn(this, function() {
					return callBtnTest(sec).then(function() {
						ui.addNotification(null, E('p', _('Triggered test action: %s').format(label)), 'info');
					});
				})
			}, _('Test: %s').format(label));
		}

		var statusBox = E('div', { 'class': 'cbi-section', 'style': 'margin-bottom:16px;' }, [
			E('h3', {}, _('Hardware Button Live Status')),
			E('div', { 'style': 'margin-bottom:10px;' }, [
				E('strong', {}, _('Side Toggle Switch (BTN_0 / GPIO 3):')),
				stateBadge
			]),
			E('div', { 'style': 'margin-bottom:10px;' }, [
				makeTestBtn.call(this, _('Switch ON'), 'mode_on'),
				makeTestBtn.call(this, _('Switch OFF'), 'mode_off'),
				makeTestBtn.call(this, _('Reset 1-4s'), 'reset_short')
			]),
			E('div', { 'style': 'font-size:0.9em;opacity:0.8;' }, _('Recent Button Event Log:')),
			logPre
		]);

		updateStatus(st);
		poll.add(function() {
			return callBtnStatus().then(updateStatus).catch(function() {});
		}, 3);

		var m = new form.Map('mt3600be_button', _('GL-MT3600BE Physical Button Control'),
			_('Customize the GL.iNet GL-MT3600BE side toggle switch (GPIO 3 / BTN_0) and Reset button short press (GPIO 4, 1-4 seconds). Standard Reset <1s (reboot) and >=5s (factory reset) remain intact for recovery safety.'));

		var s = m.section(form.NamedSection, 'main', 'button', _('General Settings'));
		var o = s.option(form.Flag, 'enabled', _('Enable Custom Button Actions'));
		o.rmempty = false;
		o.default = '1';

		o = s.option(form.Flag, 'sync_on_boot', _('Sync Side Switch State on Boot'));
		o.description = _('Automatically execute the matching ON or OFF switch action at router startup.');
		o.default = '0';

		o = s.option(form.Flag, 'led_feedback', _('Status LED Blink Feedback'));
		o.default = '1';

		o = s.option(form.Value, 'vpn_iface', _('Target VPN Network Interface'));
		o.description = _('Logical OpenWrt network interface name controlled by VPN actions (e.g. wg0, ovpn).');
		o.default = 'wg0';
		o.placeholder = 'wg0';

		var sOn = m.section(form.NamedSection, 'mode_on', 'switch', _('Side Toggle Switch — ON Position (Pressed / GPIO 3 HIGH)'));
		o = sOn.option(form.ListValue, 'action', _('Action'));
		populateActions(o, false);
		o.default = 'none';
		o = sOn.option(form.Value, 'custom_cmd', _('Custom Shell Command'));
		o.depends('action', 'custom');
		o.placeholder = '/usr/bin/logger "Switch ON"';

		var sOff = m.section(form.NamedSection, 'mode_off', 'switch', _('Side Toggle Switch — OFF Position (Released / GPIO 3 LOW)'));
		o = sOff.option(form.ListValue, 'action', _('Action'));
		populateActions(o, false);
		o.default = 'none';
		o = sOff.option(form.Value, 'custom_cmd', _('Custom Shell Command'));
		o.depends('action', 'custom');
		o.placeholder = '/usr/bin/logger "Switch OFF"';

		var sRst = m.section(form.NamedSection, 'reset_short', 'press', _('Reset Button — Short Press (1–4 Seconds, GPIO 4)'));
		o = sRst.option(form.ListValue, 'action', _('Action'));
		populateActions(o, true);
		o.default = 'none';
		o = sRst.option(form.Value, 'custom_cmd', _('Custom Shell Command'));
		o.depends('action', 'custom');
		o.placeholder = '/usr/bin/logger "Reset short press"';

		return m.render().then(function(formEl) {
			return E('div', {}, [statusBox, formEl]);
		});
	}
});
