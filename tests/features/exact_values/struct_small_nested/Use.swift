func moved(_ h: Holder) -> Holder {
    return Holder(pair: Pair(x: h.pair.y, y: h.pair.x), ready: !h.ready, count: h.count - 1)
}

func pair(of h: Holder) -> Pair {
    return h.pair
}
