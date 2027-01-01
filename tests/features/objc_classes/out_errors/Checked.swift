import Foundation

/// Overrides of methods whose header writes the error as `out NSError **`.
class Model: NSObject {
  @objc dynamic var age = 1
  override func validateValue(_ io: AutoreleasingUnsafeMutablePointer<AnyObject?>, forKey k: String) throws {
    guard let n = io.pointee as? Int else { throw NSError(domain: "type", code: 1) }
    if n < 0 { throw CocoaError(.keyValueValidation) }; if n > 100 { io.pointee = 100 as NSNumber } }
}
final class Deep<T>: Model { let t: T; init(_ t: T) { self.t = t }
  override func validateValue(_ io: AutoreleasingUnsafeMutablePointer<AnyObject?>, forKey k: String) throws { print("deep", t, k); try super.validateValue(io, forKey: k); print("fine", t) } }

final class Half: NumberFormatter, @unchecked Sendable {
  override func getObjectValue(_ obj: AutoreleasingUnsafeMutablePointer<AnyObject?>?, for s: String, range: UnsafeMutablePointer<NSRange>?) throws { if s == "bad" { throw NSError(domain: "half", code: 3) }; obj?.pointee = NSNumber(value: Double(s.count) / 2); range?.pointee = NSRange(location: 0, length: 1) } }

final class Url: NSURL, @unchecked Sendable { override func setResourceValue(_ v: Any?, forKey k: URLResourceKey) throws { print("set", v ?? "nil", k.rawValue); if v == nil { throw URLError(.badURL) } } }

func code(_ f: () throws -> Void) -> String { do { try f(); return "ok" } catch { let e = error as NSError; return "\(e.domain) \(e.code)" } }
