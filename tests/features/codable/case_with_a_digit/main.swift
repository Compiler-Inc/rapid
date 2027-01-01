import Foundation
print(String(data: try JSONEncoder().encode(ways()), encoding: .utf8)!, try JSONDecoder().decode([Way].self, from: try JSONEncoder().encode(ways())))
