print(seen)
print(describe(1000, 70000))
let h = host()
print(h[0] == h[1], h[3])
#if os(macOS)
print(h[1] == 1, h[2] == 9)
#else
print(h[1] == 2, h[2] == 1)
#endif
