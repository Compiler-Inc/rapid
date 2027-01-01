import CoreGraphics
import Foundation

struct Corner { var at: CGPoint, extent: CGSize }

func corner(_ x: Double, _ y: Double) -> Corner {
    Corner(at: CGPoint(x: x, y: y), extent: CGSize(width: 3, height: 4))
}

func frame(_ c: Corner) -> CGRect { CGRect(origin: c.at, size: c.extent) }

func empty() -> (CGPoint, CGSize, CGRect, CGAffineTransform) { (CGPoint(), CGSize(), CGRect(), CGAffineTransform()) }

func turn(_ s: CGFloat) -> CGAffineTransform { CGAffineTransform(a: 0, b: s, c: -2, d: 0, tx: 5, ty: 7) }

func span(_ from: Int, _ count: Int) -> NSRange { NSRange(location: from, length: count) }

func moment() -> timespec { timespec(tv_sec: 12, tv_nsec: 34) }
