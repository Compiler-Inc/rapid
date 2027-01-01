/* The type of a property that nobody has written can follow from others that come later. */
enum Fixed { static let a = [b]; static let b = c + 1; static let c = d * 2; static let d = e; static let e = f + 1; static let f = 4 }
struct Kept { var a = Kept.b + 1; static let b = c * 2; static let c = 1.5 }
final class Late { lazy var a = b + 1; lazy var b = c * 2; lazy var c = d; lazy var d = 4; lazy var few = a > 3 ? [a] : [] }
