import CoreGraphics

func isWider(_ width: CGFloat, than limit: Double) -> Bool { width > limit }
func isDoubleWider(_ width: CGFloat, than limit: Double) -> Bool { width * 2 >= limit && limit != 0 }
func isSame(_ a: Double, _ b: CGFloat) -> Bool { a == b }
func differs(_ a: CGFloat, _ b: Double?) -> Bool { a != b }

func place(_ x: CGFloat, _ y: CGFloat) -> CGPoint { CGPoint(x: x, y: y) }

func center(width: Double, height: CGFloat) -> CGPoint {
    let sum = width + height
    let point = place(width / 2, height - width / 4)
    return sum > 10 ? point : place(sum, -sum)
}

func total(_ parts: [CGFloat], scale: Double) -> Double {
    var sum = 0.0
    for part in parts where part < scale * 10 { sum += part * scale }
    return sum
}
