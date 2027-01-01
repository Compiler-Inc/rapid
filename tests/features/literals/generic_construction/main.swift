struct Caption<Value>: ExpressibleByStringInterpolation {
    let text: String
    init(stringLiteral value: String) { text = value }
    init(stringInterpolation builder: DefaultStringInterpolation) {
        text = String(stringInterpolation: builder)
    }
    func value() -> Value { text as! Value }
}

struct Record {
    func number() -> Int { 42 }
    func caption() -> String {
        Caption("item \(number())").value()
    }
}

let part = 7
print(Caption<Int>("part \(part)").text)
print(Caption<String>("plain").value())
print(Record().caption())
