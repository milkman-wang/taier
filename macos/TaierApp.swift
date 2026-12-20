// 三网测速 — macOS 界面。测速由内置的 taier（同仓库 taier.c）完成，这里读它 -j 输出的 JSON 事件来驱动界面。
import AppKit
import Charts
import SwiftUI

// MARK: - 配色

/// 随系统浅色 / 深色自动切换的颜色
func dyn(_ light: (Double, Double, Double, Double), _ dark: (Double, Double, Double, Double)) -> Color {
	Color(nsColor: NSColor(name: nil) { ap in
		let c = ap.bestMatch(from: [.darkAqua, .aqua]) == .darkAqua ? dark : light
		return NSColor(srgbRed: c.0, green: c.1, blue: c.2, alpha: c.3)
	})
}

enum Palette {
	static let tintTop = dyn((0.93, 0.95, 0.99, 0.45), (0.07, 0.10, 0.18, 0.55))     // 玻璃底色
	static let tintBottom = dyn((0.86, 0.90, 0.97, 0.55), (0.03, 0.05, 0.10, 0.72))
	static let down = dyn((0.16, 0.42, 0.86, 1), (0.56, 0.77, 1.00, 1))              // 冰蓝
	static let downDeep = dyn((0.42, 0.62, 0.96, 1), (0.35, 0.55, 0.93, 1))
	static let up = dyn((0.86, 0.48, 0.10, 1), (1.00, 0.80, 0.54, 1))                // 琥珀
	static let upDeep = dyn((0.96, 0.70, 0.36, 1), (0.95, 0.62, 0.36, 1))
	static let ring = dyn((0.10, 0.14, 0.24, 0.85), (1, 1, 1, 0.95))
	static let cardFill = dyn((1, 1, 1, 0.45), (1, 1, 1, 0.06))       // 卡片玻璃
	static let edgeHi = dyn((1, 1, 1, 0.95), (1, 1, 1, 0.20))
	static let edgeLo = dyn((1, 1, 1, 0.30), (1, 1, 1, 0.04))
	static let dim = Color.primary.opacity(0.50)
	static let faint = Color.primary.opacity(0.09)
}

// MARK: - 测速引擎（包装 taier 进程）

/// 每 0.5 秒一次的实时速率采样，用来画稳定性曲线
struct Sample: Identifiable {
	let id: Int
	let up: Bool
	let mbps: Double
}

struct NodeRow: Identifiable {
	let id: Int
	var place: String
	var op: String
	var rtt: Double?
	var down: Double?
	var up: Double?
	var down1: Double?
	var up1: Double?
	var err: String?
	var samples: [Sample] = []
	var done = false
}

@MainActor
final class Engine: ObservableObject {
	@Published var running = false
	@Published var rows: [NodeRow] = []
	@Published var notes: [String] = []
	@Published var current: Int?
	@Published var gauge: Double = 0
	@Published var gaugeDir = "down"
	@Published var me: (text: String, ip: String)?
	@Published var finished = false

	private var proc: Process?
	private var buffer = Data()

	var focus: NodeRow? {
		if let c = current, let r = rows.first(where: { $0.id == c }) { return r }
		return rows.first
	}

	func start(arguments: [String]) {
		guard !running, let exe = Bundle.main.url(forAuxiliaryExecutable: "taier-cli") else { return }
		rows = []; notes = []; current = nil; gauge = 0; gaugeDir = "down"; finished = false; buffer = Data()
		let p = Process()
		p.executableURL = exe
		p.arguments = ["-j"] + arguments
		let pipe = Pipe()
		p.standardOutput = pipe
		p.standardError = FileHandle.nullDevice
		pipe.fileHandleForReading.readabilityHandler = { [weak self] h in
			let data = h.availableData
			DispatchQueue.main.async { MainActor.assumeIsolated { self?.consume(data) } } /* 保证事件按顺序处理 */
		}
		p.terminationHandler = { [weak self] _ in
			DispatchQueue.main.async { MainActor.assumeIsolated {
				guard let self else { return }
				pipe.fileHandleForReading.readabilityHandler = nil
				self.consume(pipe.fileHandleForReading.readDataToEndOfFile())
				self.running = false
				self.finished = true
				self.gauge = 0
				self.proc = nil
			} }
		}
		do {
			try p.run()
			proc = p
			running = true
		} catch {
			notes = ["无法启动测速程序：\(error.localizedDescription)"]
		}
	}

	func stop() { proc?.interrupt() }

	private func consume(_ data: Data) {
		guard !data.isEmpty else { return }
		buffer.append(data)
		while let nl = buffer.firstIndex(of: 0x0A) {
			let line = buffer[buffer.startIndex..<nl]
			buffer.removeSubrange(buffer.startIndex...nl)
			if let obj = try? JSONSerialization.jsonObject(with: line) as? [String: Any] { handle(obj) }
		}
	}

	private func update(_ i: Int, _ body: (inout NodeRow) -> Void) {
		if let k = rows.firstIndex(where: { $0.id == i }) { body(&rows[k]) }
	}

	private func handle(_ ev: [String: Any]) {
		let i = ev["i"] as? Int ?? 0
		func num(_ k: String) -> Double? { (ev[k] as? NSNumber)?.doubleValue }
		switch ev["ev"] as? String {
		case "me":
			let parts = ["prov", "city", "op"].compactMap { ev[$0] as? String }.filter { !$0.isEmpty }
			me = (parts.joined(separator: " "), ev["ip"] as? String ?? "")
			UserDefaults.standard.set(me?.text, forKey: "lastLine")
			UserDefaults.standard.set(ev["op"] as? String, forKey: "lastOp")
		case "note":
			if let m = ev["msg"] as? String { notes.append(m) }
		case "slot":
			rows.append(NodeRow(id: i, place: ev["place"] as? String ?? "", op: ev["op"] as? String ?? ""))
			current = i
			gauge = 0
		case "node":
			update(i) { $0.place = ev["place"] as? String ?? $0.place; $0.rtt = num("rtt") }
		case "prog":
			gaugeDir = ev["dir"] as? String ?? "down"
			gauge = num("mbps") ?? 0
			if gaugeDir == "down" || gaugeDir == "up" {
				update(i) { $0.samples.append(Sample(id: $0.samples.count, up: gaugeDir == "up", mbps: gauge)) }
			}
		case "phase":
			let v = num("mbps")
			update(i) {
				switch ev["dir"] as? String {
				case "up": $0.up = v
				case "down1": $0.down1 = v
				case "up1": $0.up1 = v
				default: $0.down = v
				}
			}
			gauge = 0
		case "row":
			update(i) {
				$0.place = ev["place"] as? String ?? $0.place
				let rtt = num("rtt"), d = num("down"), u = num("up")
				$0.rtt = (rtt ?? -1) >= 0 ? rtt : $0.rtt
				$0.down = (d ?? -1) >= 0 ? d : nil
				$0.up = (u ?? -1) >= 0 ? u : nil
				if let d1 = num("down1") { $0.down1 = d1 >= 0 ? d1 : nil }
				if let u1 = num("up1") { $0.up1 = u1 >= 0 ? u1 : nil }
				$0.err = ev["err"] as? String
				$0.done = true
			}
			gauge = 0
		case "done":
			for k in rows.indices where !rows[k].done {
				rows[k].done = true
				if rows[k].down == nil && rows[k].up == nil { rows[k].err = "已停止" }
			}
		default: break
		}
	}
}

// MARK: - 设置

enum Choices {
	static let ops = [("mine", "只测本机运营商"), ("all", "三网都测"), ("ct", "只测电信"), ("cu", "只测联通"), ("cm", "只测移动")]
	static let cities = [("auto", "官方推荐节点"), ("default", "北京 · 上海 · 广州"), ("custom", "指定城市…")]
	static let secs = [("4", "每个方向 4 秒"), ("8", "每个方向 8 秒"), ("15", "每个方向 15 秒")]
	static let dir = [("both", "下行 + 上行"), ("down", "只测下行"), ("up", "只测上行")]
	static let family = [("4", "IPv4"), ("6", "IPv6")]
	static let streams = [("1", "单线程"), ("4", "4 条连接"), ("8", "8 条连接"), ("16", "16 条连接"), ("32", "32 条连接")]
}

struct Prefs {
	var ops, cities, custom, secs, dir, streams, family: String
	var refresh: Bool

	var summary: String {
		let o = Choices.ops.first { $0.0 == ops }?.1 ?? ""
		let c = cities == "custom" ? custom : (Choices.cities.first { $0.0 == cities }?.1 ?? "")
		return "\(o) · \(c)"
	}

	func arguments() -> [String] {
		var a: [String] = []
		let opCode = ["电信": "ct", "联通": "cu", "移动": "cm"]
		var o = ["mine": "", "all": "ct,cu,cm", "ct": "ct", "cu": "cu", "cm": "cm"][ops] ?? ""
		let c: String
		switch family == "6" ? "auto" : cities { /* IPv6 只支持自动选点 */
		case "default": c = "default"
		case "custom": c = custom.lowercased().filter { $0.isLetter || $0.isNumber || $0 == "," || $0 == "-" }
		default: c = ""
		}
		if !c.isEmpty {
			a += ["-c", c]
			/* 指定城市时 taier 不识别线路，“本机运营商”用上次识别到的 */
			if ops == "mine" { o = opCode[UserDefaults.standard.string(forKey: "lastOp") ?? ""] ?? "ct,cu,cm" }
		}
		if !o.isEmpty { a += ["-o", o] }
		a += ["-t", secs, "-n", streams]
		if dir == "down" { a.append("-d") }
		if dir == "up" { a.append("-u") }
		if refresh { a.append("-r") }
		if family == "6" { a.append("-6") }
		return a
	}
}

struct SettingsPanel: View {
	@AppStorage("ops") var ops = "mine"
	@AppStorage("cities") var cities = "auto"
	@AppStorage("custom") var custom = ""
	@AppStorage("secs") var secs = "4"
	@AppStorage("dir") var dir = "both"
	@AppStorage("streams") var streams = "8"
	@AppStorage("refresh") var refresh = false
	@AppStorage("family") var family = "4"

	func picker(_ sel: Binding<String>, _ items: [(String, String)]) -> some View {
		Picker("", selection: sel) {
			ForEach(items, id: \.0) { Text($0.1).tag($0.0) }
		}
		.labelsHidden()
		.pickerStyle(.menu)
		.frame(width: 200, alignment: .leading)
	}

	var body: some View {
		VStack(alignment: .leading, spacing: 10) {
			Picker("", selection: $family) {
				ForEach(Choices.family, id: \.0) { Text($0.1).tag($0.0) }
			}
			.labelsHidden()
			.pickerStyle(.segmented)
			.frame(width: 200)
			picker($ops, Choices.ops)
			picker($cities, Choices.cities).disabled(family == "6")
			if cities == "custom" {
				TextField("jiangsu,shanghai", text: $custom)
					.textFieldStyle(.roundedBorder)
					.frame(width: 200)
			}
			picker($secs, Choices.secs)
			picker($dir, Choices.dir)
			picker($streams, Choices.streams)
			Toggle(isOn: $refresh) { Image(systemName: "arrow.triangle.2.circlepath") }
				.toggleStyle(.button)
				.help("下次测速重新识别本机线路")
		}
		.padding(16)
	}
}

// MARK: - 仪表

enum Scale {
	static let ticks: [Double] = [0, 10, 50, 100, 250, 500, 1000, 2500, 5000]
	static let sweep = 240.0

	static func fraction(_ v: Double) -> Double {
		guard v > 0 else { return 0 }
		for i in 0..<(ticks.count - 1) where v < ticks[i + 1] {
			return (Double(i) + (v - ticks[i]) / (ticks[i + 1] - ticks[i])) / Double(ticks.count - 1)
		}
		return 1
	}

	static func label(_ t: Double) -> String {
		guard t >= 1000 else { return String(Int(t)) }
		return String(format: "%gk", t / 1000) /* 2500 → 2.5k */
	}
}

struct Arc: Shape {
	func path(in r: CGRect) -> Path {
		var p = Path()
		let start = 90 + (360 - Scale.sweep) / 2
		p.addArc(center: CGPoint(x: r.midX, y: r.midY), radius: min(r.width, r.height) / 2,
		         startAngle: .degrees(start), endAngle: .degrees(start + Scale.sweep), clockwise: false)
		return p
	}
}

/// 数值由 SwiftUI 逐帧插值（Animatable），数字、弧线、端点始终同步
struct Gauge: View, Animatable {
	var value: Double
	var up: Bool
	var single = false
	let size: CGFloat = 250

	var animatableData: Double {
		get { value }
		set { value = newValue }
	}

	var body: some View {
		let f = Scale.fraction(value)
		let c1 = up ? Palette.upDeep : Palette.downDeep
		let c2 = up ? Palette.up : Palette.down
		let start = 90 + (360 - Scale.sweep) / 2
		ZStack {
			Arc().stroke(Palette.faint, style: StrokeStyle(lineWidth: 16, lineCap: .round))
			Arc().trim(from: 0, to: f)
				.stroke(AngularGradient(colors: [c1, c2], center: .center,
				                        startAngle: .degrees(start), endAngle: .degrees(start + Scale.sweep)),
				        style: StrokeStyle(lineWidth: 16, lineCap: .round))
				.shadow(color: c2.opacity(0.55), radius: 10)
			Circle().fill(Color.white).frame(width: 10, height: 10)
				.shadow(color: c2, radius: 6)
				.offset(x: size / 2)
				.rotationEffect(.degrees(start + Scale.sweep * f))
				.opacity(f > 0.001 ? 1 : 0)
			ForEach(Array(Scale.ticks.enumerated()), id: \.offset) { i, t in
				let a = (start + Scale.sweep * Double(i) / Double(Scale.ticks.count - 1)) * .pi / 180
				Text(Scale.label(t))
					.font(.system(size: 11, weight: .medium, design: .rounded))
					.foregroundStyle(Double(i) / Double(Scale.ticks.count - 1) <= f + 0.0001 ? Color.primary : Palette.dim)
					.offset(x: cos(a) * (size / 2 - 32), y: sin(a) * (size / 2 - 32))
			}
			VStack(spacing: 2) {
				Text(String(format: value >= 1000 ? "%.0f" : "%.1f", max(value, 0)))
					.font(.system(size: 44, weight: .light, design: .rounded))
					.monospacedDigit()
					.opacity(value > 0 ? 1 : 0.35)
					.transaction { $0.animation = nil } /* 数字直接换，不做淡入淡出（否则会叠出残影） */
				HStack(spacing: 5) {
					Image(systemName: up ? "arrow.up.circle" : "arrow.down.circle")
					Text("Mbps")
					if single { Image(systemName: "1.circle.fill") }
				}
				.font(.system(size: 13, weight: .medium))
				.foregroundStyle(c2)
			}
			.offset(y: 74)
		}
		.frame(width: size, height: size)
	}
}

// MARK: - 玻璃

/// 窗口背景：模糊窗口后面的桌面
struct BackdropBlur: NSViewRepresentable {
	func makeNSView(context: Context) -> NSVisualEffectView {
		let v = NSVisualEffectView()
		v.material = .popover /* 随系统浅色 / 深色切换 */
		v.blendingMode = .behindWindow
		v.state = .active
		return v
	}
	func updateNSView(_ v: NSVisualEffectView, context: Context) {}
}

/// 把所在窗口设为透明，让背景的毛玻璃透出桌面
struct ClearWindow: NSViewRepresentable {
	func makeNSView(context: Context) -> NSView {
		let v = NSView()
		DispatchQueue.main.async {
			guard let w = v.window else { return }
			w.isOpaque = false
			w.backgroundColor = .clear
			w.titlebarAppearsTransparent = true
			w.isMovableByWindowBackground = true
		}
		return v
	}
	func updateNSView(_ v: NSView, context: Context) {}
}

extension View {
	/// 卡片用的玻璃：自己画，不随窗口焦点变化（系统玻璃失焦后会变成扁平样式加硬边）
	func card<S: InsettableShape>(_ shape: S) -> some View {
		self.background(shape.fill(Palette.cardFill))
			.overlay(shape.strokeBorder(LinearGradient(colors: [Palette.edgeHi, Palette.edgeLo], startPoint: .top, endPoint: .bottom),
			                            lineWidth: 1))
			.shadow(color: .black.opacity(0.07), radius: 12, y: 4)
	}

	/// macOS 26+ 用 Liquid Glass，更早的系统用超薄材质
	@ViewBuilder func glass<S: Shape>(_ shape: S, tint: Color? = nil, interactive: Bool = false) -> some View {
		if #available(macOS 26.0, *) {
			let g: Glass = tint.map { Glass.regular.tint($0.opacity(0.18)) } ?? .regular
			self.glassEffect(interactive ? g.interactive() : g, in: shape)
		} else {
			self.background(.ultraThinMaterial, in: shape)
				.overlay(shape.stroke(Color.white.opacity(0.12), lineWidth: 1))
		}
	}
}

// MARK: - 开始按钮

struct StartButton: View {
	var action: () -> Void
	@State private var hover = false
	@Environment(\.accessibilityReduceMotion) private var reduceMotion

	var body: some View {
		Button(action: action) {
			ZStack {
				TimelineView(.animation(minimumInterval: 1.0 / 30, paused: reduceMotion)) { tl in
					let t = reduceMotion ? 0 : tl.date.timeIntervalSinceReferenceDate
					let breath = (sin(t * 1.6) + 1) / 2
					Circle()
						.stroke(AngularGradient(colors: [Palette.ring, Palette.ring.opacity(0.25), Palette.ring], center: .center),
						        lineWidth: 2)
						.rotationEffect(.degrees(t * 30))
						.shadow(color: Palette.ring.opacity(0.15 + 0.2 * breath), radius: 10 + 10 * breath)
				}
				Text("开始")
					.font(.system(size: 42, weight: .semibold, design: .rounded))
					.foregroundStyle(Color.primary)
			}
			.frame(width: 186, height: 186)
			.glass(Circle(), interactive: true)
			.contentShape(Circle())
			.scaleEffect(hover && !reduceMotion ? 1.025 : 1)
		}
		.buttonStyle(.plain)
		.onHover { h in withAnimation(.easeOut(duration: 0.2)) { hover = h } }
		.keyboardShortcut(.defaultAction)
	}
}

// MARK: - 主界面

struct Metric: View {
	var icon: String
	var unit: String
	var value: String
	var tint: Color
	var active: Bool

	var body: some View {
		VStack(spacing: 5) {
			HStack(spacing: 4) {
				Image(systemName: icon).font(.system(size: 12, weight: .semibold))
				Text(unit).font(.system(size: 10, weight: .medium)).opacity(0.7)
			}
			.foregroundStyle(active ? tint : Palette.dim)
			.animation(.easeInOut(duration: 0.20), value: active)
			Text(value)
				.font(.system(size: 22, weight: .regular, design: .rounded))
				.monospacedDigit()
				.foregroundStyle(Color.primary.opacity(value == "—" ? 0.35 : 1))
				.contentTransition(.opacity)
				.animation(.easeInOut(duration: 0.16), value: value)
		}
		.frame(maxWidth: .infinity)
	}
}

struct ContentView: View {
	@StateObject private var engine = Engine()
	@State private var showSettings = false
	@State private var chartSlots = 1 /* 本轮测速的采样容量，决定曲线横轴 */
	@AppStorage("ops") var ops = "mine"
	@AppStorage("cities") var cities = "auto"
	@AppStorage("custom") var custom = ""
	@AppStorage("secs") var secs = "4"
	@AppStorage("dir") var dir = "both"
	@AppStorage("streams") var streams = "8"
	@AppStorage("refresh") var refresh = false
	@AppStorage("lastLine") var lastLine = ""
	@AppStorage("family") var family = "4"
	@Environment(\.accessibilityReduceMotion) private var reduceMotion

	private var prefs: Prefs {
		Prefs(ops: ops, cities: cities, custom: custom, secs: secs, dir: dir, streams: streams, family: family, refresh: refresh)
	}

	private func fmt(_ v: Double?, _ digits: Int = 1) -> String {
		guard let v else { return "—" }
		return String(format: "%.\(digits)f", v)
	}

	var body: some View {
		let r = engine.focus
		let showStats = engine.running || engine.finished
		/* 预热期（还没有实时读数）按进度推断接下来测哪个方向，颜色提前过渡 */
		let up = engine.gauge > 0
			? engine.gaugeDir.hasPrefix("up")
			: dir == "up" || (dir == "both" && r?.down != nil)
		let single = engine.gauge > 0 && engine.gaugeDir.hasSuffix("1")
		let active = engine.running && r?.done != true && !single && (up ? r?.up == nil : r?.down == nil)
		let showRows = engine.rows.count > 1 || engine.rows.first?.err != nil
		VStack(spacing: 0) {
			HStack {
				Spacer()
				Button { showSettings.toggle() } label: {
					Image(systemName: "slider.horizontal.3").font(.system(size: 14, weight: .medium))
						.frame(width: 30, height: 30)
						.glass(Circle(), interactive: true)
				}
				.buttonStyle(.plain)
				.foregroundStyle(Palette.dim)
				.disabled(engine.running)
				.popover(isPresented: $showSettings, arrowEdge: .bottom) { SettingsPanel() }
			}
			.frame(height: 34)
			.padding(.horizontal, 14)
			.padding(.top, 2)

			VStack(spacing: 6) {
				HStack {
					Metric(icon: "arrow.down", unit: "Mbps", value: fmt(r?.down), tint: Palette.down, active: active && !up)
					Metric(icon: "arrow.up", unit: "Mbps", value: fmt(r?.up), tint: Palette.up, active: active && up)
					Metric(icon: "timer", unit: "ms", value: fmt(r?.rtt), tint: Color.primary, active: false)
				}
				StabilityChart(samples: r?.samples ?? [], slots: chartSlots)
					.id(r?.id)
					.frame(height: 46)
					.padding(.horizontal, 14)
			}
			.padding(.vertical, 10)
			.card(RoundedRectangle(cornerRadius: 18))
			.padding(.horizontal, 18)
			.padding(.top, 10)
			.opacity(showStats ? 1 : 0)
			.animation(.easeInOut(duration: 0.22), value: showStats)

			ZStack {
				if engine.running {
					VStack(spacing: 12) {
						Gauge(value: engine.gauge, up: up, single: single)
							.animation(reduceMotion ? nil : .linear(duration: engine.gauge == 0 ? 0.18 : 0.46), value: engine.gauge)
							.id(up)
							.transition(.opacity)
							.animation(.easeInOut(duration: 0.20), value: up)
						ZStack {
							if let r, r.rtt != nil {
								Text("\(r.place) \(r.op)").font(.system(size: 13)).foregroundStyle(Palette.dim)
									.transition(.opacity)
							} else {
								ProgressView().controlSize(.small).transition(.opacity)
							}
						}
						.frame(height: 18)
						.animation(.easeInOut(duration: 0.16), value: r?.rtt != nil)
						Button { engine.stop() } label: {
							Image(systemName: "stop.fill").font(.system(size: 12))
								.frame(width: 34, height: 34)
								.glass(Circle(), interactive: true)
						}
						.buttonStyle(.plain)
						.foregroundStyle(Palette.dim)
						.keyboardShortcut(.cancelAction)
					}
					.transition(.opacity)
				} else {
					StartButton {
						let p = prefs
						chartSlots = (Int(p.secs) ?? 4) * 2 * (p.dir == "both" ? 2 : 1)
						engine.start(arguments: p.arguments())
						refresh = false
					}
					.offset(y: -38) /* 与仪表同一圆心，切换时不跳 */
					.transition(reduceMotion ? .opacity : .opacity.combined(with: .scale(scale: 1.06)))
				}
			}
			.frame(height: 340)
			.padding(.top, 14)
			.animation(.easeInOut(duration: 0.30), value: engine.running)

			ScrollViewReader { proxy in
				ScrollView {
					if showRows {
						VStack(spacing: 7) {
							HStack(spacing: 8) { /* 图标表头：延迟 / 下行 / 上行 */
								Spacer()
								HStack(spacing: 2) { Image(systemName: "timer"); Text("ms") }
									.foregroundStyle(Palette.dim).frame(width: 44, alignment: .trailing)
								HStack(spacing: 2) { Image(systemName: "arrow.down"); Text("Mbps") }
									.foregroundStyle(Palette.down).frame(width: 58, alignment: .trailing)
								HStack(spacing: 2) { Image(systemName: "arrow.up"); Text("Mbps") }
									.foregroundStyle(Palette.up).frame(width: 58, alignment: .trailing)
							}
							.font(.system(size: 9, weight: .semibold))
							.opacity(0.8)
							ForEach(engine.rows) { row in
								HStack(spacing: 8) {
									Text(row.place).frame(maxWidth: .infinity, alignment: .leading).lineLimit(1)
									Text(row.op).foregroundStyle(Palette.dim)
									if let e = row.err {
										Text(e).foregroundStyle(Palette.dim).frame(width: 170, alignment: .trailing)
									} else {
										Text(fmt(row.rtt)).foregroundStyle(Palette.dim).frame(width: 44, alignment: .trailing)
										Text(fmt(row.down)).foregroundStyle(Palette.down).frame(width: 58, alignment: .trailing)
										Text(fmt(row.up)).foregroundStyle(Palette.up).frame(width: 58, alignment: .trailing)
									}
								}
								.font(.system(size: 12, design: .rounded))
								.monospacedDigit()
								.transition(.opacity)
							}
						}
						.padding(12)
						.card(RoundedRectangle(cornerRadius: 16))
						.padding(.horizontal, 18)
						.transition(.opacity)
					}
				}
				.scrollBounceBehavior(.basedOnSize)
				.animation(.easeInOut(duration: 0.18), value: showRows)
				.animation(.easeInOut(duration: 0.18), value: engine.rows.count)
				.onChange(of: engine.rows.last?.id) { _, id in
					guard showRows, let id else { return }
					withAnimation(reduceMotion ? nil : .easeOut(duration: 0.20)) { proxy.scrollTo(id, anchor: .bottom) }
				}
			}
			.padding(.bottom, 8)

			Button { if !engine.running { showSettings = true } } label: {
				HStack(spacing: 10) {
					Image(systemName: "globe.asia.australia")
						.font(.system(size: 16, weight: .light))
						.frame(width: 34, height: 34)
						.card(Circle())
					Text(engine.me?.text ?? (lastLine.isEmpty ? "—" : lastLine))
						.font(.system(size: 15, weight: .medium))
					if let ip = engine.me?.ip, !ip.isEmpty {
						Text(ip).font(.system(size: 11)).foregroundStyle(Palette.dim)
					}
					Spacer()
					if !engine.notes.isEmpty {
						Image(systemName: "info.circle")
							.foregroundStyle(Palette.dim)
							.help(engine.notes.joined(separator: "\n"))
					}
				}
				.contentShape(Rectangle())
			}
			.buttonStyle(.plain)
			.padding(.horizontal, 22)
			.padding(.bottom, 20)
		}
		.foregroundStyle(Color.primary)
		.frame(width: 390, height: 726)
		.background(
			ZStack {
				BackdropBlur()
				LinearGradient(colors: [Palette.tintTop.opacity(0.55), Palette.tintBottom.opacity(0.72)], startPoint: .top, endPoint: .bottom)
				RadialGradient(colors: [(engine.running && up ? Palette.up : Palette.down).opacity(engine.running ? 0.12 : 0.05), .clear],
				               center: .init(x: 0.5, y: 0.45), startRadius: 10, endRadius: 260)
					.animation(.easeInOut(duration: 0.26), value: up)
					.animation(.easeInOut(duration: 0.26), value: engine.running)
			}
			.ignoresSafeArea()
		)
		.background(ClearWindow())
	}
}

/// 稳定性曲线：下行冰蓝、上行琥珀，沿固定时间轴从左往右生长
struct StabilityChart: View {
	let samples: [Sample]
	let slots: Int
	@Environment(\.accessibilityReduceMotion) private var reduceMotion

	var body: some View {
		Trace(samples: samples, lastX: Double(max(1, max(slots, samples.count) - 1)), progress: Double(samples.count))
			.animation(reduceMotion ? nil : .linear(duration: 0.46), value: samples.count)
	}

	/// 当前动画帧里的显示点（不改真实采样）
	private struct Point: Identifiable {
		let id: Int
		let up: Bool
		var x: Double
		var y: Double
		var alpha = 1.0
	}

	/// progress 由 SwiftUI 逐帧插值：末端从上一个采样点连续长到新采样点
	private struct Trace: View, Animatable {
		let samples: [Sample]
		let lastX: Double
		var progress: Double

		var animatableData: Double {
			get { progress }
			set { progress = newValue }
		}

		private func makeFrame() -> (points: [Point], top: Double) {
			var points: [Point] = []
			var top = 1.0
			for s in samples {
				let t = min(1.0, progress - Double(s.id))
				guard t > 0 else { break }
				let target = s.mbps > top ? s.mbps * 1.20 : top /* 超过上限才扩纵轴，留 20% */
				var p = Point(id: s.id, up: s.up, x: Double(s.id), y: s.mbps)
				if t < 1 {
					let scale = (1 - t) / top + t / target /* 屏幕高度比例线性插值，扩轴时旧线平滑下移 */
					let end = s.mbps / target
					if let a = points.last, a.up == s.up {
						p.x = a.x + t
						p.y = ((1 - t) * (a.y / top) + t * end) / scale
					} else { /* 每个方向的第一个点单独淡入，不跨方向连线 */
						p.y = end / scale
						p.alpha = min(1, t * 3)
					}
					top = 1 / scale
				} else {
					top = target
				}
				points.append(p)
			}
			return (points, top)
		}

		var body: some View {
			let frame = makeFrame()
			let lastDown = frame.points.last(where: { !$0.up })?.id
			Chart(frame.points) { p in
				let color = p.up ? Palette.up : Palette.down
				let series = p.up ? "up" : "down"
				AreaMark(x: .value("t", p.x), y: .value("v", p.y), series: .value("d", series), stacking: .unstacked)
					.foregroundStyle(LinearGradient(colors: [color.opacity(0.24), .clear], startPoint: .top, endPoint: .bottom))
					.interpolationMethod(.monotone)
				LineMark(x: .value("t", p.x), y: .value("v", p.y), series: .value("d", series))
					.foregroundStyle(color)
					.lineStyle(StrokeStyle(lineWidth: 1.6, lineCap: .round))
					.interpolationMethod(.monotone)
				if p.id == lastDown || p.id == frame.points.last?.id {
					PointMark(x: .value("t", p.x), y: .value("v", p.y))
						.symbolSize(18)
						.foregroundStyle(color)
						.opacity(p.alpha)
				}
			}
			.chartXAxis(.hidden)
			.chartYAxis(.hidden)
			.chartXScale(domain: 0.0...lastX, range: .plotDimension(startPadding: 3, endPadding: 3))
			.chartYScale(domain: 0.0...frame.top, range: .plotDimension(startPadding: 3, endPadding: 3))
			.transaction { $0.animation = nil } /* 插值已由 Trace 完成，Charts 不再另做动画 */
		}
	}
}

@main
struct TaierApp: App {
	@NSApplicationDelegateAdaptor private var delegate: AppDelegate

	var body: some Scene {
		WindowGroup("三网测速") { ContentView() }
			.windowStyle(.hiddenTitleBar)
			.windowResizability(.contentSize)
	}
}

final class AppDelegate: NSObject, NSApplicationDelegate {
	func applicationWillFinishLaunching(_ notification: Notification) {
		/* 默认跟随系统；调试用：open Taier.app --args -appearance dark|light */
		switch UserDefaults.standard.string(forKey: "appearance") {
		case "dark": NSApp.appearance = NSAppearance(named: .darkAqua)
		case "light": NSApp.appearance = NSAppearance(named: .aqua)
		default: break
		}
	}

	func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { true }
}
