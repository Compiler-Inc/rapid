func runLive() {
    let holder = Holder()
    let item = SubItem(tag: 7, holder: holder, includeSelf: true)
    holder.hook.fire()
    print(item.count, holder.hook.onChange != nil)

    let holderNo = Holder()
    let itemNo = SubItem(tag: 3, holder: holderNo, includeSelf: false)
    holderNo.hook.fire()
    print(itemNo.count)

    let optHolder = Holder()
    let optNil = SubItem(maybeTag: -1, holder: optHolder)
    let optZero = SubItem(maybeTag: 0, holder: optHolder)
    optHolder.hook.fire()
    let optPos = SubItem(maybeTag: 2, holder: optHolder)
    optHolder.hook.fire()
    print(optNil == nil, optZero != nil, optPos?.count ?? -1)

    let gHook = Hook()
    let g = GenericBox(value: "ok", hook: gHook)
    gHook.fire()
    print(g.value, g.hits)
}

func runDealloc() {
    let holder = Holder()
    do {
        let temp = SubItem(tag: 5, holder: holder, includeSelf: true)
        holder.hook.fire()
        print(temp.count)
    }
    holder.hook.fire()
    print("after")
}

runLive()
runDealloc()
