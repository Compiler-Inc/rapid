import Foundation
func enc<T: Encodable>(_ v: T) -> String {
    let e = JSONEncoder(); e.outputFormatting = .sortedKeys
    do { return String(decoding: try e.encode(v), as: UTF8.self) } catch { return "error" }
}
func dec<T: Decodable>(_ t: T.Type, _ s: String) -> T? {
    do { let r: T = try JSONDecoder().decode(t, from: Data(s.utf8)); return r }
    catch let e as DecodingError {
        switch e {
        case .keyNotFound(let k, _): print("no key", k.stringValue)
        case .typeMismatch(let t, let c): print("mismatch", t, c.codingPath.map { $0.stringValue })
        case .valueNotFound(let t, let c): print("no value", t, c.codingPath.map { $0.stringValue })
        case .dataCorrupted(let c): print("corrupt", c.codingPath.map { $0.stringValue })
        @unknown default: print("other")
        }
        return nil
    } catch { print("??"); return nil }
}
