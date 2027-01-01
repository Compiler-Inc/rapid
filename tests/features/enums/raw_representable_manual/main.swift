func describe<T: RawRepresentable & Equatable>(_ value: T) -> String where T.RawValue == String {
    let ok = T(rawValue: value.rawValue) == value
    return "\(value.rawValue)|\(ok)"
}

func checkRawType<T: RawRepresentable>(_ value: T, as type: T.RawValue.Type) -> String where T.RawValue == String {
    return "\(type == String.self)|\(value.rawValue)"
}

print(describe(MediaKind.text), describe(MediaKind.custom("xml")), MediaKind(rawValue: "") == nil)
print(describe(TagKind.primary), describe(TagKind.labeled("beta")), TagKind(rawValue: "") == nil)
print(describe(RouteKind.home), describe(RouteKind.named("about")), RouteKind(rawValue: "") == nil)
print(checkRawType(MediaKind.binary, as: MediaKind.RawValue.self))
print(Set([MediaKind.text, .custom("x"), .custom("x")]).count)
