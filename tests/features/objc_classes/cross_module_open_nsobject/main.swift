import MixLib

class SubObj: BaseObj {
    override func doubled() -> Int { count * 3 }
}

let p = Payload(id: 5, tags: ["a", "b"])
print(try! encodeSorted(p))
let s = SubObj(count: 4)
print(s.doubled(), s.value(forKey: "count") as! Int)
