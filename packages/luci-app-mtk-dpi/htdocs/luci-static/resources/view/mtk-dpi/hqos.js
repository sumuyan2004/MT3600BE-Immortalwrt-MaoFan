'use strict';
'require view';
'require form';
'require uci';
'require rpc';

var callCatalog = rpc.declare({
	object: 'luci.mtk_dpi',
	method: 'catalog',
	expect: {}
});

var CAT_LABELS = {
	game: _('Gaming'),
	voip: _('VoIP / Video Calls'),
	video: _('Video & Live Streaming'),
	chat: _('Chat & Social'),
	web: _('Web / Office / AI'),
	shopping: _('Shopping & Lifestyle'),
	download: _('Downloads / Netdisk / P2P'),
	music: _('Music'),
	vpn: _('VPN & Remote Access'),
	other: _('Network & Other')
};

return view.extend({
	load: function() {
		return Promise.all([
			uci.load('mtk_dpi'),
			uci.load('mtk_hqos'),
			callCatalog()
		]);
	},

	render: function(data) {
		var catalog = data[2] || {};
		var apps = Array.isArray(catalog.apps) ? catalog.apps : [];
		var hqosEnabled = (uci.get('mtk_hqos', 'main', 'enabled') === '1');

		var classChoices = [
			['0', _('0 - Do Not Override (Use HQoS Default)')]
		];
		var hqosClasses = uci.sections('mtk_hqos', 'class') || [];
		var seenIds = {};
		hqosClasses.forEach(function(c) {
			var id = String(c.id || '');
			if (id && !seenIds[id]) {
				seenIds[id] = true;
				classChoices.push([id, 'Class ' + id + ' - ' + (c.name || '')]);
			}
		});
		for (var i = 1; i <= 12; i++) {
			if (!seenIds[String(i)])
				classChoices.push([String(i), 'Class ' + i]);
		}

		var banner = E('div', {
			'class': hqosEnabled ? 'alert-message info' : 'alert-message warning',
			'style': 'margin-bottom:12px;'
		}, [
			hqosEnabled
				? _('MT7987A Hardware QoS (QDMA HQoS) is ENABLED. Flows classified by nDPI 5.0 automatically inherit the hardware queue priority below before being offloaded into PPE + WED 3.1 silicon.')
				: _('MT7987A Hardware QoS (QDMA HQoS) is currently DISABLED. Enable it under Network -> Hardware QoS (HQoS) to activate line-rate hardware queue shaping for these DPI classes.'),
			' ',
			E('a', {
				'href': L.url('admin/network/mtk-hqos'),
				'class': 'btn cbi-button',
				'style': 'margin-left:8px;'
			}, _('Open Hardware QoS Settings'))
		]);

		var m = new form.Map('mtk_dpi', _('Application-Level Hardware HQoS Linkage'),
			_('Map DPI application categories and individual applications directly to MT7987A 32-queue QDMA Hardware QoS classes (1–12). Both upload and download directions of each flow automatically match the assigned hardware queue.'));

		var s = m.section(form.NamedSection, 'main', 'dpi', _('Linkage Control'));
		var o = s.option(form.Flag, 'hqos_enable', _('Enable DPI -> Hardware HQoS Linkage'));
		o.rmempty = false;
		o.default = '1';

		var cs = m.section(form.TableSection, 'cat_hqos', _('Category -> Hardware HQoS Class Mapping'),
			_('Default hardware queue class assigned to each DPI category.'));
		cs.anonymous = false;
		cs.addremove = false;

		o = cs.option(form.DummyValue, 'category', _('Application Category'));
		o.cfgvalue = function(sid) {
			var key = uci.get('mtk_dpi', sid, 'category') || sid;
			return (CAT_LABELS[key] || key) + ' (' + key + ')';
		};

		o = cs.option(form.ListValue, 'class_id', _('Target Hardware HQoS Class'));
		classChoices.forEach(function(pair) { o.value(pair[0], pair[1]); });
		o.default = '0';

		var as = m.section(form.TableSection, 'app_hqos', _('Per-Application HQoS Overrides'),
			_('Fine-grained overrides take precedence over Category mappings (for example, shape SteamDownload into Bulk Class 4 while keeping Steam gameplay in Class 1).'));
		as.addremove = true;
		as.anonymous = true;

		o = as.option(form.Flag, 'enabled', _('Enable'));
		o.default = '1';
		o.editable = true;

		o = as.option(form.Value, 'app', _('Application Identifier'));
		o.rmempty = false;
		o.placeholder = 'SteamDownload';
		apps.forEach(function(a) {
			o.value(a.proto, a.name + ' (' + a.proto + ')');
		});

		o = as.option(form.ListValue, 'class_id', _('Target Hardware HQoS Class'));
		classChoices.forEach(function(pair) { o.value(pair[0], pair[1]); });
		o.default = '4';

		return m.render().then(function(formEl) {
			return E('div', {}, [banner, formEl]);
		});
	}
});
