import Rounding

let a = 0x1.0000002p0
let b = 0x1.ffffffcp-1
let residual = -0x1p-54
print(combined(a, b, -1) == residual)
print(separate(a, b, -1) == 0)
print(reordered(a, b, -1) == 0)
print(localSeparate(a, b, -1) == 0)
print(restored(a, b, -1) == residual)
