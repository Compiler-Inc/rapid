struct Payload { let text: String }
struct PayloadBox { let value: Payload; init(_ value: Payload) { self.value = value } }
func badNonTrivial(_ p: borrowing Payload) -> PayloadBox { PayloadBox(p) }
