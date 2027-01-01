import Foundation
print(String(data: try JSONEncoder().encode(odd()), encoding: .utf8)!, try JSONDecoder().decode(Odd.self, from: "{\"self\":5}".data(using: .utf8)!))
