import Foundation
struct U2: Codable { var id: Int; var name: String; var tags: [T]; struct T: Codable { var v: Double }; enum CodingKeys: String, CodingKey { case id = "ID", name, tags } }
enum E2: Codable { case a(x: Int), b }
func runCodableErrors() {
  let d = JSONDecoder()
  for j in ["{}", "{\"ID\":\"x\"}", "{\"ID\":1,\"name\":null,\"tags\":[]}", "{\"ID\":1,\"name\":\"n\",\"tags\":[{\"v\":1},{\"v\":\"z\"}]}", "[1]", "{"] {
    do { print(try d.decode(U2.self, from: Data(j.utf8))) } catch let e as DecodingError { switch e { case .typeMismatch(let t, let c): print("tm", t, c.codingPath.map(\.stringValue), c.debugDescription, c.codingPath); case .valueNotFound(let t, let c): print("vn", t, c.codingPath, c.debugDescription); case .keyNotFound(let k, let c): print("kn", k, c.codingPath, c.debugDescription); case .dataCorrupted(let c): print("dc", c.codingPath, c.debugDescription); @unknown default: print("?") } } catch { print("other") } }
  for j in ["{\"a\":{\"x\":1}}", "{\"b\":{}}", "{\"c\":{}}", "{\"a\":{},\"b\":{}}"] { do { print(try d.decode(E2.self, from: Data(j.utf8))) } catch { print(error) } }
  print(U2.CodingKeys.id, U2.CodingKeys.id.debugDescription)
}
