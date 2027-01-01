func reads() {
    let box: Box? = Box(), none: Box? = nil
    print(box[keyPath: \.?.size] as Any, none[keyPath: \.?.size] as Any, box[keyPath: \.isThere], none[keyPath: \Box?.isThere])
    print(box[keyPath: \Box?.?.inner?.depth] as Any, [1, nil, 3][keyPath: \[Int?].first] as Any)
    var number: Int? = 4
    number[keyPath: \Int?.!] += 1
    number[keyPath: \Int?.self] = number.map { $0 * 2 }
    print(number as Any)
    let links = [Link(next: Link()), nil]
    print(links.map(\Link?.?.next?.value), links.map(\.isThere), links.compactMap(\.self).count)
    var own = box
    own[keyPath: \Box?.!.size] = nil
    print(own?.size as Any)
}
