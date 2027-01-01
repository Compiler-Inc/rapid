import CryptoKit

enum Digest {
    case marker
}

func verifyShadowed() -> Bool {
    let key = P256.Signing.PrivateKey()
    let data: [UInt8] = [1, 2, 3]
    let digest = SHA256.hash(data: data)
    let sig = try! key.signature(for: digest)
    return key.publicKey.isValidSignature(sig, for: digest) && Digest.marker == .marker
}
