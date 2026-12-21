'use strict';
'require view';
'require form';
'require uci';
'require rpc';
'require ui';

var callGetCustomProtos = rpc.declare({
	object: 'luci.mtk_dpi',
	method: 'get_custom_protos',
	expect: {}
});

var callSetCustomProtos = rpc.declare({
	object: 'luci.mtk_dpi',
	method: 'set_custom_protos',
	params: [ 'content' ],
	expect: {}
});

return view.extend({
	load: function() {
		return Promise.all([
			uci.load('mtk_dpi'),
			callGetCustomProtos()
		]);
	},

	render: function(data) {
		var customText = (data[1] && data[1].content) ? data[1].content : '';

		var m = new form.Map('mtk_dpi', _('DPI Engine Settings & Custom Signatures'),
			_('Configure nDPI 5.0 delayed hardware offload thresholds and define custom application signatures.'));

		var s = m.section(form.NamedSection, 'main', 'dpi', _('Engine & Delayed Offload Parameters'));

		var o = s.option(form.Flag, 'enabled', _('Enable DPI Engine'));
		o.rmempty = false;
		o.default = '1';
		o.description = _('When disabled, fw4 automatically reverts to stock zero-delay PPE + WED hardware offloading.');

		o = s.option(form.Value, 'delay_packets', _('Delayed Offload Fallback Threshold (Packets)'));
		o.datatype = 'range(8,120)';
		o.default = '25';
		o.description = _('Unclassified flows stay on CPU for at most this many packets before being promoted to PPE + WED hardware offload. Flows identified earlier (typically 1–6 packets) offload immediately upon classification.');

		o = s.option(form.Value, 'max_inspect_packets', _('Max nDPI Inspection Packets per Flow'));
		o.datatype = 'range(5,100)';
		o.default = '20';
		o.description = _('Maximum packets inspected by nDPI 5.0 per connection before finalizing classification and freeing flow inspection memory. Keep <= Delayed Offload Threshold.');

		o = s.option(form.Value, 'lan_ifname', _('LAN Bridge Interface'));
		o.default = 'br-lan';
		o.rmempty = false;

		o = s.option(form.Value, 'queue_num', _('NFQUEUE Number'));
		o.datatype = 'range(0,65535)';
		o.default = '100';

		var textarea = E('textarea', {
			'class': 'cbi-input-textarea',
			'rows': 12,
			'style': 'width:100%;font-family:monospace;font-size:0.9em;'
		}, customText);

		var customBox = E('div', { 'class': 'cbi-section', 'style': 'margin-top:16px;' }, [
			E('h3', {}, _('Custom Application Signature Rules (/etc/mtk_dpi/custom_protos.txt)')),
			E('div', { 'class': 'cbi-section-descr' },
				_('Add custom apps using standard nDPI 5.0 syntax, one rule per line. Example: host:"example.com",host:"cdn.example.com"@MyVideoApp,cat=26 or tcp:25565@Minecraft,cat=8. Categories: 8=Game, 10=VoIP, 26=Video, 9=Chat, 5=Web, 27=Shopping, 7=Download, 25=Music, 2=VPN.')),
			textarea,
			E('div', { 'style': 'margin-top:8px;' }, [
				E('button', {
					'class': 'btn cbi-button cbi-button-save',
					'click': ui.createHandlerFn(this, function() {
						return callSetCustomProtos(textarea.value || '').then(function() {
							ui.addNotification(null, E('p', _('Custom application rules saved and nDPI engine hot-reloaded.')), 'info');
						});
					})
				}, _('Save & Hot-Reload Custom Signatures'))
			])
		]);

		return m.render().then(function(formEl) {
			return E('div', {}, [formEl, customBox]);
		});
	}
});
