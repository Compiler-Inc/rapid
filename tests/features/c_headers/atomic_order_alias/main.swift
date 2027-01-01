import AccessOrders

func pair(_ first: access_order_t, _ second: access_order_t) -> Int32 {
    order_pair(first, second)
}

print(pair(.relaxed, .consume), pair(.acquire, .release), pair(.acqRel, .seqCst))
