import Foundation
final class Point: NSObject, NSCopying, NSCoding {
    let x: Int
    init(x: Int) { self.x = x }
    init?(coder: NSCoder) { x = coder.decodeInteger(forKey: "x") }
    func encode(with coder: NSCoder) { coder.encode(x, forKey: "x") }
    func copy(with zone: NSZone? = nil) -> Any { Point(x: x + 100) }
    override var description: String { "P\(x)" }
    override var hash: Int { x }
    override func isEqual(_ other: Any?) -> Bool { (other as? Point)?.x == x }
}
func run() {
    let p = Point(x: 1)
    print(p, p == Point(x: 1), p.hash, (p.copy() as! Point).x, Set([p, Point(x: 1), Point(x: 2)]).count)
    let d = try! NSKeyedArchiver.archivedData(withRootObject: p, requiringSecureCoding: false)
    print(d.isEmpty, [p, Point(x: 5)].description, "\(p)")
}
