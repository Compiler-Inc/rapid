import Lib
import SwiftUI
func show(_ o: Outline) { print(o.before, o.after, o.path.isEmpty, bounds(o.path), o.path.contains(CGPoint(x: 2, y: 3))) }
print(MemoryLayout<Path>.size, MemoryLayout<Path>.stride, MemoryLayout<Outline>.size, MemoryLayout<Path?>.size)
var p = Path(ellipseIn: CGRect(x: 0, y: 0, width: 10, height: 6))
show(Outline(box(3))); show(Outline(Path())); show(Outline(p))
show(Outline(Path(roundedRect: CGRect(x: 0, y: 0, width: 8, height: 8), cornerRadius: 2)))
let o = swapped(Outline(box(5)), &p); show(o); print(bounds(p))
p.move(to: CGPoint(x: 20, y: 20)); p.addLine(to: CGPoint(x: 30, y: 40)); print(bounds(p), p == box(5))
let all: [Path?] = [nil, box(1), Path(), p]; for q in all { print(q.map { bounds($0) } as Any, q == nil) }
