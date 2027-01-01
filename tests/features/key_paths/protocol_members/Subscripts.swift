func bagSize<T>() -> KeyPath<any Bag<T>, Int> { \.size }
func bagAt<T>(_ i: Int) -> WritableKeyPath<any Bag<T>, T> { \.[at: i] }

func runSubscripts() {
    var item: any Store = Item(refined: 5, val: 10)
    let sub3: WritableKeyPath<any Store, Int> = \.[3]
    let sub4: WritableKeyPath<any Store, Int> = \.[4]
    print("sub:", item[keyPath: sub3], sub3 == otherSubPath(), sub3.hashValue == otherSubPath().hashValue, sub3 == sub4)
    item[keyPath: sub3] = 25
    item[keyPath: sub3] += 2
    print("sub2:", item[keyPath: \.val])

    let pair1: WritableKeyPath<any Store, Int> = \.[pair: 10, "hi"]
    let pair2: WritableKeyPath<any Store, Int> = \.[pair: 10, "hi"]
    let pair3: WritableKeyPath<any Store, Int> = \.[pair: 10, "bye"]
    print("pair:", item[keyPath: pair1], pair1 == pair2, pair1 == pair3)
    item[keyPath: pair1] = 42
    print("pair2:", item[keyPath: \.val])

    let extSub: WritableKeyPath<any Store, Int> = \.[tag: "hi"]
    print("extSub:", item[keyPath: extSub], extSub == otherExtSubPath(), extSub == \(any Store).[tag: "bye"])
    item[keyPath: extSub] = 52
    print("extSub2:", item[keyPath: \.val], item[keyPath: \.extRead])

    var refined: any Refined = Item(refined: 7, val: 20)
    let kpRef: WritableKeyPath<any Refined, Int> = \.refined
    print("ref:", refined[keyPath: kpRef], kpRef == otherRefinedPath())
    refined[keyPath: kpRef] = 88
    print("ref2:", refined[keyPath: kpRef])

    let meter: any ClassMeter = Meter(10)
    let kpStep: ReferenceWritableKeyPath<any ClassMeter, Int> = \.[5]
    print("meter:", meter[keyPath: kpStep])
    meter[keyPath: kpStep] = 35
    print("meter2:", meter[keyPath: \.count])

    var box: any BaseBox & Store = BaseBox(60)
    print("box:", box[keyPath: \.stored], box[keyPath: \.computed], box[keyPath: \.[4]])
    box[keyPath: \.stored] = 70
    box[keyPath: \.computed] = 81
    box[keyPath: \.[2]] = 92
    let kpBoxVal: WritableKeyPath<any BaseBox & Store, Int> = \.val
    box[keyPath: kpBoxVal] = 111
    print("box2:", box[keyPath: \.stored], box[keyPath: kpBoxVal])

    do {
        var tok: any Replaceable & AnyObject = Token(1)
        let kpTok: WritableKeyPath<any Replaceable & AnyObject, Int> = \.current
        tok[keyPath: kpTok] = 2
        let mid = tok[keyPath: kpTok]
        tok[keyPath: \.current] = 3
        print("tok:", mid, tok[keyPath: kpTok])
    }
    print("tok-drops:", tokenDrops)

    var bag: any Bag<String> = ArrayBag(items: ["a", "b", "c"])
    let kpSize: KeyPath<any Bag<String>, Int> = bagSize()
    let kpAt1: WritableKeyPath<any Bag<String>, String> = bagAt(1)
    let kpAt1b: WritableKeyPath<any Bag<String>, String> = bagAt(1)
    let kpAt2: WritableKeyPath<any Bag<String>, String> = bagAt(2)
    print("bag:", bag[keyPath: kpSize], bag[keyPath: kpAt1], kpAt1 == kpAt1b, kpAt1 == kpAt2)
    bag[keyPath: kpAt1] = "B"
    print("bag2:", bag[keyPath: kpAt1])

    var holder = Holder(bag: ArrayBag(items: [10, 20, 30]), store: Item(refined: 1, val: 4))
    let kpChain1: WritableKeyPath<Holder, Int> = \.bag[at: 2]
    let kpChain2: WritableKeyPath<Holder, Int> = \.store[3]
    print("chain:", holder[keyPath: kpChain1], holder[keyPath: kpChain2])
    holder[keyPath: kpChain1] = 300
    holder[keyPath: kpChain2] = 13
    print("chain2:", holder[keyPath: kpChain1], holder[keyPath: \.store.val])
}
