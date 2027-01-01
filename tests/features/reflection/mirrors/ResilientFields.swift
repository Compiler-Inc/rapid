import Foundation
struct R20 { var u: URL? = nil; var d = Date(timeIntervalSince1970: 1); var id: UUID? = nil; var i = 5; var l = Locale(identifier: "en") }
final class RC20 { var i = 1; var d = Date(timeIntervalSince1970: 1); var j = "j"; var u: URL? = URL(string: "a:b") }
enum RE20 { case d(Date), u(URL), n }
struct RG20<T> { var d: Date; var t: T }
func runResilientFields() { for c in Mirror(reflecting: R20()).children { print(c.label!, type(of: c.value)) }; print(Mirror(reflecting: RC20()).children.map { "\($0.label!) \($0.value)" }); print([RE20.d(Date(timeIntervalSince1970: 0)), .n], RE20.u(URL(string: "a:b")!)); print(RG20(d: Date(timeIntervalSince1970: 0), t: 1)); print(MemoryLayout<R20>.size == MemoryLayout<R20>.size) }
