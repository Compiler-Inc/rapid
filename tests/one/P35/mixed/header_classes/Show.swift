import QuartzCore
import Foundation
func show(_ s: String) { print(s) }
func show(_ i: Int) { print(i) }
func show(_ b: Bool) { print(b) }
func show(_ d: Double) { print(d) }
func show(_ d: Float) { print(d) }
func show(_ d: CGFloat) { print(d) }
func show(_ r: CGRect) { print(r) }
func show(_ s: String?) { print(s ?? "nil") }
final class Watcher: NSObject, CALayerDelegate {}
