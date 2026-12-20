'use strict';
'require view';
'require rpc';
'require poll';
'require ui';

var callStart = rpc.declare({
	object: 'luci.taier', method: 'start',
	params: [ 'ops', 'cities', 'streams', 'secs', 'dir', 'iface', 'refresh', 'v6' ],
	expect: { '': {} }
});
var callStop = rpc.declare({ object: 'luci.taier', method: 'stop', expect: { '': {} } });
var callStatus = rpc.declare({ object: 'luci.taier', method: 'status', params: [ 'offset' ], expect: { '': {} } });

var STORE = 'luci-app-taier';
var DEFAULTS = { fam: '4', ops: 'mine', cities: 'auto', custom: '', secs: '4', dir: 'both', streams: '8', iface: '', refresh: false };
var OPCODE = { '电信': 'ct', '联通': 'cu', '移动': 'cm' };

var CSS = [
	'.taier-me{font-size:1.25em;margin:.2em 0 .8em}',
	'.taier-me small{opacity:.55;margin-left:.6em;font-size:.75em}',
	'.taier-bar{display:flex;flex-wrap:wrap;gap:.5em;align-items:center}',
	'.taier-bar select,.taier-bar input[type=text]{width:auto;min-width:8em}',
	'.taier-adv{display:flex;flex-wrap:wrap;gap:.5em;align-items:center;margin-top:.6em}',
	'.taier-go{margin-top:1em}',
	'.taier-go .cbi-button{min-width:10em;font-size:1.1em;padding:.5em 1.5em}',
	'.taier-note{opacity:.7;margin:.3em 0}',
	'.taier-tab td.num,.taier-tab th.num{text-align:right;font-variant-numeric:tabular-nums}',
	'.taier-live{opacity:.65;font-style:italic}',
	'.taier-live:before{content:"";display:inline-block;width:.5em;height:.5em;border-radius:50%;background:currentColor;margin-right:.4em;animation:taier-blink 1s infinite}',
	'@keyframes taier-blink{50%{opacity:.2}}',
	'.taier-err{opacity:.7}',
	'.taier-when{opacity:.5;font-size:.85em;margin-top:.5em}'
].join('');

function loadOpts() {
	try { return Object.assign({}, DEFAULTS, JSON.parse(localStorage.getItem(STORE) || '{}')); }
	catch (e) { return Object.assign({}, DEFAULTS); }
}

function sel(value, options, onchange) {
	return E('select', { 'class': 'cbi-input-select', 'change': onchange },
		options.map(function(o) { return E('option', { 'value': o[0], 'selected': o[0] == value ? '' : null }, o[1]); }));
}

function fmt(v, unit) {
	return (v == null || v < 0) ? '—' : v.toFixed(unit == 'ms' ? 1 : 2) + (unit ? ' ' + unit : '');
}

return view.extend({
	handleSaveApply: null,
	handleSave: null,
	handleReset: null,

	resetState: function() {
		this.st = { me: null, notes: [], rows: {}, order: [], dir: 3, running: false, offset: 0, buf: '', mtime: 0 };
	},

	ingest: function(res) {
		var st = this.st;
		if (!res || res.size == null) return;
		if (res.offset == 0 && st.offset > 0) { /* 日志被新一轮测速重写了 */
			var keep = st.running;
			this.resetState();
			st = this.st;
			st.running = keep;
		}
		st.running = !!res.running;
		st.mtime = res.mtime || 0;
		st.offset = res.size;
		var text = st.buf + (res.log || '');
		if (res.log && res.log.length && !/\n$/.test(res.log)) {
			var cut = text.lastIndexOf('\n');
			st.buf = text.substring(cut + 1);
			text = text.substring(0, cut + 1);
		} else {
			st.buf = '';
		}
		text.split('\n').forEach(function(line) {
			if (!line) return;
			var ev;
			try { ev = JSON.parse(line); } catch (e) { return; }
			var r = ev.i != null ? st.rows[ev.i] : null;
			switch (ev.ev) {
			case 'me': st.me = ev; break;
			case 'note': st.notes.push(ev.msg); break;
			case 'start': st.dir = ev.dir; break;
			case 'slot':
				st.rows[ev.i] = { place: ev.place, op: ev.op, rtt: null, down: null, up: null, live: null, done: false };
				st.order.push(ev.i);
				break;
			case 'node': if (r) { r.place = ev.place; r.rtt = ev.rtt; } break;
			case 'prog': if (r) r.live = { dir: ev.dir, mbps: ev.mbps }; break;
			case 'phase': if (r) { r[ev.dir] = ev.mbps; r.live = null; } break;
			case 'row':
				if (r) Object.assign(r, { place: ev.place, rtt: ev.rtt, down: ev.down, up: ev.up, err: ev.err, live: null, done: true });
				break;
			case 'done':
				st.stopped = ev.stopped;
				st.order.forEach(function(i) {
					var x = st.rows[i];
					if (x.done) return;
					x.done = true;
					x.live = null;
					if (x.down == null && x.up == null) x.err = ev.stopped ? '已停止' : '没有结果';
				});
				break;
			}
		});
	},

	cell: function(r, dir) {
		if (r.done || r[dir] != null) return fmt(r[dir]);
		if (r.live && r.live.dir == dir) return E('span', { 'class': 'taier-live' }, r.live.mbps.toFixed(2));
		return '';
	},

	renderAll: function() {
		var st = this.st, self = this;

		var me = st.me
			? [ [ st.me.prov, st.me.city, st.me.op ].filter(Boolean).join(' '), st.me.ip ? E('small', {}, st.me.ip) : '' ]
			: [];
		this.meEl.replaceChildren.apply(this.meEl, me);
		this.meEl.style.display = st.me ? '' : 'none';

		this.notesEl.replaceChildren.apply(this.notesEl,
			st.notes.map(function(n) { return E('div', { 'class': 'taier-note' }, n); }));

		var head = [ E('th', { 'class': 'th' }, '节点'), E('th', { 'class': 'th' }, '运营商'), E('th', { 'class': 'th num' }, '延迟') ];
		if (st.dir & 1) head.push(E('th', { 'class': 'th num' }, '下行 Mbps'));
		if (st.dir & 2) head.push(E('th', { 'class': 'th num' }, '上行 Mbps'));

		var rows = st.order.map(function(i) {
			var r = st.rows[i];
			var tds = [ E('td', { 'class': 'td' }, r.place), E('td', { 'class': 'td' }, r.op || '—') ];
			if (r.err) {
				tds.push(E('td', { 'class': 'td taier-err', 'colspan': 1 + ((st.dir & 1) ? 1 : 0) + ((st.dir & 2) ? 1 : 0) }, r.err));
			} else {
				tds.push(E('td', { 'class': 'td num' }, r.rtt != null ? fmt(r.rtt, 'ms') : (st.running && !r.done ? E('span', { 'class': 'taier-live' }, '排队') : '—')));
				if (st.dir & 1) tds.push(E('td', { 'class': 'td num' }, self.cell(r, 'down')));
				if (st.dir & 2) tds.push(E('td', { 'class': 'td num' }, self.cell(r, 'up')));
			}
			return E('tr', { 'class': 'tr' }, tds);
		});

		this.tableEl.replaceChildren(E('tr', { 'class': 'tr table-titles' }, head));
		rows.forEach(function(tr) { self.tableEl.appendChild(tr); });
		this.tableEl.style.display = st.order.length ? '' : 'none';
		this.resultEl.style.display = (st.order.length || st.notes.length) ? '' : 'none';

		this.whenEl.textContent = (!st.running && st.mtime && st.order.length)
			? new Date(st.mtime * 1000).toLocaleString() : '';

		this.btn.textContent = st.running ? '停止' : '开始测速';
		this.btn.className = 'cbi-button ' + (st.running ? 'cbi-button-negative' : 'cbi-button-action');
		this.btn.disabled = false;
	},

	tick: function() {
		var self = this;
		return callStatus(this.st.offset).then(function(res) {
			self.ingest(res);
			self.renderAll();
			if (!self.st.running) poll.remove(self.pollFn);
		});
	},

	startPolling: function() {
		poll.add(this.pollFn, 1);
		poll.start();
	},

	saveOpts: function() {
		localStorage.setItem(STORE, JSON.stringify(this.opts));
	},

	handleGo: function() {
		var self = this, o = this.opts;
		this.btn.disabled = true;
		if (this.st.running)
			return callStop().then(function() { return self.tick(); });

		var ops = { mine: '', all: 'ct,cu,cm', ct: 'ct', cu: 'cu', cm: 'cm' }[o.ops];
		var cities = o.cities == 'auto' ? '' : o.cities == 'default' ? 'default' : o.custom.trim().toLowerCase();
		if (o.cities == 'custom' && !/^[a-z0-9,-]+$/.test(cities)) {
			ui.addNotification(null, E('p', '城市只能填 taier -l 里的 id、省份拼音或城市拼音，逗号分隔，例如 jiangsu,shanghai'), 'warning');
			this.btn.disabled = false;
			return;
		}
		/* 指定城市时 taier 不做线路识别；“本机运营商”用上次识别到的结果 */
		if (cities && o.ops == 'mine')
			ops = (this.st.me && OPCODE[this.st.me.op]) || 'ct,cu,cm';

		var keepMe = this.st.me;
		this.resetState();
		if (cities) this.st.me = keepMe;
		this.st.running = true;
		this.st.dir = o.dir == 'down' ? 1 : o.dir == 'up' ? 2 : 3;
		this.renderAll();
		this.btn.disabled = true;

		return callStart(ops, cities, +o.streams, +o.secs, o.dir, o.iface.trim(), !!o.refresh, o.fam == '6').then(function(res) {
			if (res && res.error == 'running')
				ui.addNotification(null, E('p', '已经有一轮测速在进行'), 'info');
			o.refresh = false;
			self.refreshEl.checked = false;
			self.saveOpts();
			self.startPolling();
			return self.tick();
		});
	},

	load: function() {
		return callStatus(0);
	},

	render: function(res) {
		var self = this, o = this.opts = loadOpts();
		this.resetState();
		this.ingest(res);
		this.pollFn = L.bind(this.tick, this);

		var set = function(k) { return function(ev) { o[k] = ev.target.type == 'checkbox' ? ev.target.checked : ev.target.value; self.saveOpts(); }; };

		var custom = E('input', { 'type': 'text', 'class': 'cbi-input-text', 'placeholder': 'jiangsu,shanghai',
			'value': o.custom, 'style': o.cities == 'custom' ? '' : 'display:none', 'input': set('custom') });

		this.meEl = E('div', { 'class': 'taier-me' });
		this.notesEl = E('div');
		this.tableEl = E('table', { 'class': 'table taier-tab' });
		this.whenEl = E('div', { 'class': 'taier-when' });
		this.refreshEl = E('input', { 'type': 'checkbox', 'change': set('refresh') });
		this.btn = E('button', { 'class': 'cbi-button cbi-button-action', 'click': ui.createHandlerFn(this, 'handleGo') }, '开始测速');

		var view = E('div', {}, [
			E('style', {}, CSS),
			E('h2', {}, '三网测速'),
			E('div', { 'class': 'cbi-section' }, [
				this.meEl,
				E('div', { 'class': 'taier-bar' }, [
					sel(o.fam, [ [ '4', 'IPv4' ], [ '6', 'IPv6' ] ], set('fam')),
					sel(o.ops, [ [ 'mine', '只测本机运营商' ], [ 'all', '三网都测' ], [ 'ct', '只测电信' ], [ 'cu', '只测联通' ], [ 'cm', '只测移动' ] ], set('ops')),
					sel(o.cities, [ [ 'auto', '官方推荐节点' ], [ 'default', '北京 · 上海 · 广州' ], [ 'custom', '指定城市…' ] ], function(ev) {
						set('cities')(ev);
						custom.style.display = ev.target.value == 'custom' ? '' : 'none';
					}),
					custom,
					sel(o.secs, [ [ '4', '每个方向 4 秒' ], [ '8', '每个方向 8 秒' ], [ '15', '每个方向 15 秒' ] ], set('secs')),
					sel(o.dir, [ [ 'both', '下行 + 上行' ], [ 'down', '只测下行' ], [ 'up', '只测上行' ] ], set('dir'))
				]),
				E('details', { 'style': 'margin-top:.6em' }, [
					E('summary', { 'style': 'cursor:pointer;opacity:.7' }, '高级'),
					E('div', { 'class': 'taier-adv' }, [
						sel(o.streams, [ [ '1', '单线程' ], [ '4', '4 条连接' ], [ '8', '8 条连接' ], [ '16', '16 条连接' ], [ '32', '32 条连接' ] ], set('streams')),
						E('input', { 'type': 'text', 'class': 'cbi-input-text', 'placeholder': '出口网卡（默认自动）', 'value': o.iface, 'input': set('iface') }),
						E('label', { 'style': 'display:flex;align-items:center;gap:.3em' }, [ this.refreshEl, '重新识别线路' ])
					])
				]),
				E('div', { 'class': 'taier-go' }, this.btn)
			]),
			this.resultEl = E('div', { 'class': 'cbi-section' }, [ this.notesEl, this.tableEl, this.whenEl ])
		]);

		this.renderAll();
		if (this.st.running) this.startPolling();
		return view;
	}
});
