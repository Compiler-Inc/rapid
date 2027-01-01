import Beta

func runCheck() {
    var list: [Packet] = [Packet(id: "0", text: "start")]
    let turn = Turn(tag: .alpha)
    let built = turn.make(id: "1", text: "hi")
    for item in built {
        print(item.id, item.text)
    }
    Turn.append(to: &list, built)
    print(list.count, turn.tag == .alpha, alphaPacketTag())
    print(scopedCalls())
}
