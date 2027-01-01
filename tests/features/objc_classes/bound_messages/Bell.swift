import Foundation

@objc protocol Ringing { func ring(_ times: Int) -> String; func quiet() }

final class Bell: NSObject, Ringing {
    let name: String
    var log: [String] = []
    init(_ name: String) { self.name = name }
    deinit { print("gone", name) }
    func ring(_ times: Int) -> String { log.append("ring \(times)"); return name + String(repeating: "!", count: times) }
    func quiet() { log.append("quiet") }
    @objc dynamic func swing(by angle: Double, _ word: String?) -> String? { word.map { $0 + " \(angle * 2)" } }
    @objc dynamic func fail(_ n: Int) throws -> String { if n < 0 { throw CocoaError(.fileNoSuchFile) }; return "fine \(n)" }
}
