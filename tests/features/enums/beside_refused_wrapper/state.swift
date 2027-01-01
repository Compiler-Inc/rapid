@propertyWrapper
struct Kept<Value: Equatable>: Equatable {
    var wrappedValue: Value
}

struct Screen: Equatable {
    @Kept var width = if limit > 3 { 10 } else { 20 }
}

let limit = 5
