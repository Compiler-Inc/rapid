import Foundation

let enc = JSONEncoder()
enc.outputFormatting = .sortedKeys

let custom = try JSONDecoder().decode(CustomKeys.self, from: Data(#"{"total": 42, "label": "hi"}"#.utf8))
print("custom:", custom.count, custom.label, CustomKeys.countKey, CustomKeys.countRaw, isCustomKeys(custom), isCustomKeys("no"))
print("custom-desc:", CustomKeys.countDesc)
print("custom-enc:", String(decoding: try enc.encode(custom), as: UTF8.self))

let plain = try JSONDecoder().decode(PlainKeys.self, from: Data(#"{"value": 11, "tag": "x"}"#.utf8))
print("plain:", plain.value, plain.tag, PlainKeys.valueKey)
print("plain-enc:", String(decoding: try enc.encode(plain), as: UTF8.self))

let synth = SynthKeys()
print("synth:", SynthKeys.itemKey, SynthKeys.itemIntNil, String(decoding: try enc.encode(synth), as: UTF8.self))

let priv = try JSONDecoder().decode(PrivateKeys.self, from: Data(#"{"pts": 88}"#.utf8))
print("private:", priv.score, PrivateKeys.inType, PrivateKeys.inExt, String(decoding: try enc.encode(priv), as: UTF8.self))

let nested = try JSONDecoder().decode(Outer.Inner.self, from: Data(#"{"amount": 55}"#.utf8))
print("nested:", nested.amount, Outer.Inner.key, String(decoding: try enc.encode(nested), as: UTF8.self))

let same = try JSONDecoder().decode(WithSameCaseName.self, from: Data(#"{"v": 99}"#.utf8))
print("same:", same.value, same.kind == .value, String(decoding: try enc.encode(same), as: UTF8.self))

print("other:", unrelatedKey(), publicKey())
