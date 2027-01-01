@propertyWrapper struct Capped { var wrappedValue: Int }
class Base { @Capped var amount = 250; var plain = 1 }
class Low: Base {}
let a = Low().$amount
let b = Low().$plain
