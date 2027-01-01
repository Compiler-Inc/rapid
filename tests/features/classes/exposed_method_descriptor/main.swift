@usableFromInline
class Holder {
    public let base = 7
    public func number() -> Int { base }
}
print(Holder().number())
