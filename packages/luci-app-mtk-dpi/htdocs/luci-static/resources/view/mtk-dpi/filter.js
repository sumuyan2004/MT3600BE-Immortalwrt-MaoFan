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

var callClients = rpc.declare({
	object: 'luci.mtk_dpi',
	method: 'clients',
	expect: {}
});

return view.extend({
	load: function() {
		return Promise.all([
			uci.load('mtk_dpi'),
			callCatalog(),
			callClients()
		]);
	},

	render: function(data) {
		var catalog = data[1] || {};
		var clients = (data[2] && Array.isArray(data[2].clients)) ? data[2].clients : [];
		var apps = Array.isArray(catalog.apps) ? catalog.apps : [];
		var cats = Array.isArray(catalog.categories) ? catalog.categories : [];

		var m = new form.Map('mtk_dpi', _('Application Filtering & Parental Control'),
			_('Block specific applications or entire categories for all devices or selected MAC/IP addresses during scheduled hours. Works seamlessly with PPE + WED 3.1 hardware acceleration — blocked flows are terminated with TCP RST / UDP Drop and never offloaded to hardware.'));

		var ws = m.section(form.NamedSection, 'main', 'dpi', _('Exempt Whitelist'));
		var o = ws.option(form.DynamicList, 'whitelist', _('Whitelisted Devices (IP or MAC)'));
		o.description = _('Devices listed here are never blocked by any Application Filter rule below.');
		clients.forEach(function(c) {
			if (c.mac) o.value(c.mac, c.mac + ' (' + c.hostname + ' / ' + c.ip + ')');
			if (c.ip) o.value(c.ip, c.ip + ' (' + c.hostname + ')');
		});

		var rs = m.section(form.GridSection, 'filter_rule', _('Application Filter Rules'),
			_('After clicking Save & Apply, rules hot-reload and existing hardware-offloaded connections of newly blocked apps are evicted immediately.'));
		rs.addremove = true;
		rs.anonymous = true;
		rs.sortable = true;
		rs.modaltitle = _('Edit Application Filter Rule');

		o = rs.option(form.Flag, 'enabled', _('Enable'));
		o.default = '1';
		o.editable = true;

		o = rs.option(form.Value, 'name', _('Rule Name'));
		o.rmempty = false;
		o.placeholder = _('e.g., Night Gaming & Short Video Block');

		o = rs.option(form.ListValue, 'target_type', _('Target Scope'));
		o.value('all', _('All LAN Devices'));
		o.value('mac', _('Specific MAC Address(es)'));
		o.value('ip', _('Specific IP Address(es)'));
		o.default = 'all';

		o = rs.option(form.Value, 'target', _('Target IP / MAC'));
		o.depends('target_type', 'mac');
		o.depends('target_type', 'ip');
		o.placeholder = 'aa:bb:cc:dd:ee:ff or 192.168.10.124';
		o.description = _('Comma-separated MAC or IP addresses. You can pick from online DHCP devices.');
		clients.forEach(function(c) {
			if (c.mac) o.value(c.mac, c.mac + ' (' + c.hostname + ')');
			if (c.ip) o.value(c.ip, c.ip + ' (' + c.hostname + ')');
		});

		o = rs.option(form.ListValue, 'match_type', _('Match Mode'));
		o.value('app', _('Specific Applications'));
		o.value('category', _('Entire Categories'));
		o.default = 'app';

		o = rs.option(form.Value, 'apps', _('Blocked Applications'));
		o.depends('match_type', 'app');
		o.placeholder = 'Douyin,HonorOfKings,Bilibili,Xunlei';
		o.description = _('Comma-separated protocol names (e.g. Douyin, Kuaishou, Bilibili, HonorOfKings, PeacekeeperElite, MihoyoGames, Steam, BitTorrent, Xunlei, WeChat, QQ, YouTube).');
		apps.forEach(function(a) {
			o.value(a.proto, a.name + ' (' + a.proto + ' · ' + a.cat_name + ')');
		});

		o = rs.option(form.Value, 'categories', _('Blocked Categories'));
		o.depends('match_type', 'category');
		o.placeholder = 'game,video';
		o.description = _('Comma-separated category keys: game, voip, video, chat, web, shopping, download, music, vpn.');
		cats.forEach(function(c) {
			o.value(c.key, c.name + ' (' + c.key + ')');
		});

		o = rs.option(form.Value, 'weekdays', _('Active Weekdays'));
		o.default = '0,1,2,3,4,5,6';
		o.modalonly = true;
		o.description = _('Comma-separated days: 0=Sun, 1=Mon, 2=Tue, 3=Wed, 4=Thu, 5=Fri, 6=Sat. Leave empty for every day.');
		o.value('0,1,2,3,4,5,6', _('Every Day (0-6)'));
		o.value('1,2,3,4,5', _('Weekdays Mon-Fri (1-5)'));
		o.value('0,6', _('Weekends Sat-Sun (0,6)'));

		o = rs.option(form.Value, 'start_time', _('Start Time'));
		o.placeholder = '22:00';
		o.description = _('24-hour HH:MM (leave empty for all day). Overnight windows like 22:00 to 07:00 are supported.');

		o = rs.option(form.Value, 'end_time', _('End Time'));
		o.placeholder = '07:00';

		var catalogHint = E('div', { 'class': 'cbi-section', 'style': 'margin-top:16px;' }, [
			E('h3', {}, _('Quick Reference: Built-in Application Identifiers')),
			E('div', { 'style': 'display:flex;flex-wrap:wrap;gap:6px;' },
				apps.map(function(a) {
					return E('span', {
						'style': 'padding:3px 8px;border-radius:6px;font-size:0.84em;border:1px solid var(--border-color-medium,#cbd5e1);background:var(--background-color-low,#f8fafc);'
					}, [E('strong', {}, a.name), ' → ', E('code', {}, a.proto)]);
				})
			)
		]);

		return m.render().then(function(formEl) {
			return E('div', {}, [formEl, catalogHint]);
		});
	}
});
