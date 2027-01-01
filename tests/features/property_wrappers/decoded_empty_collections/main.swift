import Foundation

@propertyWrapper
struct Field<T: Decodable>: Decodable {
    var wrappedValue: T
    init<Info>(wrappedValue: T, help: Info) { self.wrappedValue = wrappedValue }
}
struct Options: Decodable {
    @Field(help: "entry") var names = [String]()
    @Field(help: "entry") var scores = [String: Int]()
}
let data = Data(#"{"names":{"wrappedValue":["a"]},"scores":{"wrappedValue":{"a":7}}}"#.utf8)
let result = try JSONDecoder().decode(Options.self, from: data)
print(result.names.count, result.scores["a"] ?? 0)
