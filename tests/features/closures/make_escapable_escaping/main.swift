print(callEscaping({ $0 + 1 }, 41))
print(callOptional({ $0 * 2 }, 21))
print(callOptional(nil, 21))
print(callStored(Holder(cb: { $0 - 5 }), 12))
