import Foundation

public enum TaggedValue: Hashable {
    case empty
    case bool(Bool)
    case int(Int64)
    case uint(UInt64)
    case float(Float)
    case double(Double)
    case str(String)
    case bin(Data)
    case arr([TaggedValue])
    case map([TaggedValue: TaggedValue])
    case ext(Int8, Data)
}
