extension Payload {
    init(_ raw: String, doubled: Bool) {
        self.value = doubled ? raw + raw : raw
    }
}
