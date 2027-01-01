import Foundation
func dec(_ s: String) throws -> [String] {
    struct Item: Decodable { let id: Int; let displayName: String?
        enum CodingKeys: String, CodingKey { case id; case displayName = "display_name" } }
    struct Page: Decodable { var items: [Item]; var next: Next?; enum Next: String, Codable { case more, done } }
    let p = try JSONDecoder().decode(Page.self, from: Data(s.utf8))
    return p.items.map { "\($0.id):\($0.displayName ?? "-")" } + [p.next?.rawValue ?? "none"]
}
func enumerate() -> String {
    enum Tab: String, CaseIterable, Identifiable, Hashable { case home, search; var id: Self { self }; var title: String { rawValue.capitalized } }
    let d = Dictionary(uniqueKeysWithValues: Tab.allCases.map { ($0, $0.title) })
    var seen: Set<Tab> = []; seen.insert(.home); seen.insert(.home)
    return Tab.allCases.map { d[$0]! }.joined(separator: ",") + "\(seen.count)" + (Tab.allCases.first?.id.title ?? "")
}
func opt() -> [Int?] {
    enum Kind: Int { case a = 3, b = 9 }
    struct Two: Equatable { var k: Kind?; var o: [Kind: Int] = [:]; var t: (Int, Int)? { nil } }
    let all: [Two?] = [Two(k: .a), nil, Two(k: nil, o: [.b: 1])]
    return all.map { $0?.k?.rawValue ?? $0?.o[.b] } + [Two(k: .a) == Two(k: .b) ? 1 : 0]
}
