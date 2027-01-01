import Choices

@propertyWrapper
struct Field<T: Decodable>: Decodable {
    var wrappedValue: T
    init(wrappedValue: T) { self.wrappedValue = wrappedValue }
}
struct Profile: Decodable {
    @Field var level = Settings.Level.normal
}
print(Profile().level.rawValue)
