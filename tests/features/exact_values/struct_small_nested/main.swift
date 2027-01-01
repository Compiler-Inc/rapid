let h = moved(Holder(pair: Pair(x: -5, y: 6), ready: false, count: 100))
print(h.pair.x, h.pair.y, h.ready, h.count, pair(of: h).x, pair(of: h).y)
