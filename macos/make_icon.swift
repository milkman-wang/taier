// 画 App 图标（1024×1024 PNG）：深色圆角底 + 渐变弧形仪表 + 发光端点
import AppKit

let size = 1024.0
let img = NSImage(size: NSSize(width: size, height: size))
img.lockFocus()
let ctx = NSGraphicsContext.current!.cgContext
let rect = CGRect(x: 100, y: 100, width: 824, height: 824)
let bg = NSBezierPath(roundedRect: rect, xRadius: 185, yRadius: 185)
NSGradient(colors: [NSColor(red: 0.10, green: 0.12, blue: 0.21, alpha: 1), NSColor(red: 0.03, green: 0.04, blue: 0.08, alpha: 1)])!
	.draw(in: bg, angle: -90)

let c = CGPoint(x: 512, y: 470), r = 270.0
let start = -30.0, end = 210.0   // 逆时针 240°，开口朝下
func arc(_ from: Double, _ to: Double) -> NSBezierPath {
	let p = NSBezierPath()
	p.appendArc(withCenter: c, radius: r, startAngle: to, endAngle: from, clockwise: true)
	p.lineWidth = 64
	p.lineCapStyle = .round
	return p
}
NSColor(white: 1, alpha: 0.10).setStroke()
arc(start, end).stroke()

// 渐变弧：分段画出颜色过渡（深蓝 → 冰蓝）
let filled = 0.78, steps = 120
let tip = end - (end - start) * filled
for i in 0..<steps {
	let a0 = end - (end - start) * filled * Double(i) / Double(steps)
	let a1 = end - (end - start) * filled * Double(i + 1) / Double(steps)
	let t = Double(i) / Double(steps)
	NSColor(red: 0.35 + 0.21 * t, green: 0.55 + 0.22 * t, blue: 0.93 + 0.07 * t, alpha: 1).setStroke()
	let p = NSBezierPath()
	p.appendArc(withCenter: c, radius: r, startAngle: a0, endAngle: a1 - 0.6, clockwise: true)
	p.lineWidth = 64
	p.lineCapStyle = i == 0 ? .round : .butt
	p.stroke()
}
ctx.setShadow(offset: .zero, blur: 40, color: NSColor(red: 0.56, green: 0.77, blue: 1.0, alpha: 1).cgColor)
let tp = CGPoint(x: c.x + r * cos(tip * .pi / 180), y: c.y + r * sin(tip * .pi / 180))
NSColor.white.setFill()
NSBezierPath(ovalIn: CGRect(x: tp.x - 30, y: tp.y - 30, width: 60, height: 60)).fill()
ctx.setShadow(offset: .zero, blur: 0, color: nil)

// 中间三条柱：三网
for (k, h) in [150.0, 230.0, 190.0].enumerated() {
	let x = 512 - 105 + Double(k) * 75
	NSColor(white: 1, alpha: 0.9).setFill()
	NSBezierPath(roundedRect: CGRect(x: x, y: 330, width: 60, height: h), xRadius: 30, yRadius: 30).fill()
}
img.unlockFocus()
let rep = NSBitmapImageRep(data: img.tiffRepresentation!)!
try! rep.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: CommandLine.arguments[1]))
