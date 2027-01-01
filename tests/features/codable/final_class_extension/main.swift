import Foundation
print(try JSONDecoder().decode(Card.self, from: "{\"n\":5}".data(using: .utf8)!).n)
