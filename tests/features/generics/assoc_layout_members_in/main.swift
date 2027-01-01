let o = Outer(base: [1, 2], value: 7) { $0 * 10 }
print(o.inner.extra, o.lazyInner.extra, o.lazyInner.base.first ?? -1)
