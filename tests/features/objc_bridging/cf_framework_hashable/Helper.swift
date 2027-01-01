import Security

func hashOf<T: Hashable>(_ value: T) -> Int {
    value.hashValue
}

func same<T: Equatable>(_ a: T, _ b: T) -> Bool {
    a == b
}

func checkSecKey(_ key: SecKey?) -> Bool {
    guard let key else { return true }
    let h = hashOf(key)
    return same(key, key) && (h == key.hashValue)
}

func checkSecCert(_ cert: SecCertificate?) -> Bool {
    guard let cert else { return true }
    return same(cert, cert) && (hashOf(cert) == cert.hashValue)
}
