final class Token {
    let id: Int
    init(_ id: Int) { self.id = id }
}

let tok = Token(42)
let u = Unmanaged.passUnretained(tok)
let bits = Int(bitPattern: u.toOpaque())
let back1 = Unmanaged<Token>.Holder.roundTrip(bits) == bits
let u2 = Unmanaged<Token>.Holder.decodeBits(bits)
let back2 = Unmanaged<Token>.Holder.encodeBits(u2) == bits
print(back1, back2, u2.takeUnretainedValue().id)

let box = Box<String>("hello")
let w1 = Wrap<String>(box)
let w2 = Wrap<String>(explicit: box)
print(w1.inner.box.value, w2.inner.box.value)
