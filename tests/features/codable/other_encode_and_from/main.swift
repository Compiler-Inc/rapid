import Foundation
func js<T: Encodable>(_ v: T) -> String { let e = JSONEncoder(); e.outputFormatting = .sortedKeys; do { return String(data: try e.encode(v), encoding: .utf8)! } catch { return "error \(error)" } }
func un<T: Decodable>(_ t: T.Type, _ s: String) -> String { do { return "\(try JSONDecoder().decode(t, from: s.data(using: .utf8)!))" } catch { return "error" } }
print(js(Note(x: 3)), un(Note.self, "{\"x\":4}"), Note(from: [5]).x)
