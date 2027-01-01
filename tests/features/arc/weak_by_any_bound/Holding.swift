/* A class by a protocol, by a protocol further up, by a superclass and by a where clause. */
func byProtocol<T: Kept>(_ t: T) -> () -> String {
    weak var seen: T? = t
    return { seen?.name ?? "gone" }
}

func byDeepProtocol<T: Deep>(_ t: T) -> () -> String {
    { [weak t] in t?.name ?? "gone" }
}

func bySuperclass<T: Part>(_ t: T) -> () -> Int {
    weak var seen = t
    return { seen?.size ?? -1 }
}

func byWhere<T>(_ t: T) -> () -> String where T: AnyObject, T: Named {
    { [weak t] in t?.name ?? "gone" }
}

extension Named where Self: AnyObject {
    func later() -> () -> String { { [weak self] in self?.name ?? "gone" } }
}

extension Named {
    func ownLater() -> () -> String where Self: Kept { { [weak self] in self?.name ?? "gone" } }
}

extension Named where Self: Part {
    func sizeLater() -> () -> Int { { [weak self] in self?.size ?? -1 } }
}

func boxes(_ kept: any Deep, _ sized: any Sized) -> () -> String {
    weak var one: (any Deep)? = kept
    unowned let two = sized
    let first = two.size
    return { "\(one?.name ?? "gone") \(first)" }
}
