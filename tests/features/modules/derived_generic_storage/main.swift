import Fields
import Foundation

struct List: Decodable {
    @Field(limit: 3) var names = [String]()
}
let input = Data(#"{"names":{"wrappedValue":["one","two"]}}"#.utf8)
let list = try JSONDecoder().decode(List.self, from: input)
print(list.names.joined())
