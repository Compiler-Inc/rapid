public enum Choice<Value> {
    case one(value: Value)
    case other(Value)
    case none
}
