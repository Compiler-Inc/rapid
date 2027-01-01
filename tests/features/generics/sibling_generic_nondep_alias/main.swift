protocol Item {
    associatedtype ID
}
struct Entry<Content>: Item {
    typealias ID = Int
}
struct Bucket<I: Item, ID> where I.ID == ID {}
struct Holder {
    typealias Entries = Bucket<Entry<String>, Entry.ID>
    let sample: Entries? = nil
}
let h = Holder()
print(h.sample == nil ? "ok" : "bad")
