import CoreGraphics

func useColors() {
    let color = CGColor(red: 1, green: 0, blue: 0, alpha: 1)
    let half = color.copy(alpha: 0.5)
    say("\(half!.alpha) \(color.alpha) \(color.numberOfComponents)")
}
