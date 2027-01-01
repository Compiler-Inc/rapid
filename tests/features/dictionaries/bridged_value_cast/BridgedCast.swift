import Foundation

enum SampleFailure: Error {
    case invalid
}

func runBridgedCollectionCasts() -> [String] {
    var out: [String] = []

    let dict: [String: String] = ["a": "alpha", "b": "beta"]
    let asNSStringDict = dict as [String: NSString]
    let keys = asNSStringDict.keys.sorted()
    for k in keys {
        out.append("\(k)=\(asNSStringDict[k]!.uppercased)")
    }

    let backDict = asNSStringDict as [String: String]
    out.append("backDict=\(backDict["a"] ?? "nil")")

    let asAnyObjDict = dict as [String: AnyObject]
    out.append("anyObj=\((asAnyObjDict["a"] as? String) ?? "nil")")

    let asNSObjDict = dict as [String: NSObject]
    out.append("nsObj=\((asNSObjDict["b"] as? NSString)?.length ?? -1)")

    let asKeyNSStringDict = dict as [NSString: String]
    out.append("nsKey=\(asKeyNSStringDict["a" as NSString] ?? "nil")")

    let nums: [String: Int] = ["x": 7]
    let asNSNumberDict = nums as [String: NSNumber]
    out.append("num=\(asNSNumberDict["x"]?.intValue ?? -1)")

    let optDict: [String: String?] = ["present": "ok", "empty": nil]
    let asOptNSStringDict = optDict as [String: NSString?]
    let present = (asOptNSStringDict["present"] ?? nil) as String?
    let empty = (asOptNSStringDict["empty"] ?? nil) as String?
    out.append("opt=\(present ?? "nil"),\(empty ?? "nil")")

    let nested: [String: [String]] = ["g": ["one", "two"]]
    let asNestedNS = nested as [String: [NSString]]
    let backNested = asNestedNS as [String: [String]]
    out.append("nested=\(backNested["g"]?.joined(separator: ",") ?? "nil")")

    let errs: [String: SampleFailure] = ["e": .invalid]
    let asNSErr = errs as [String: NSError]
    out.append("err=\(asNSErr["e"] != nil)")

    let arr: [String] = ["p", "q"]
    let asNSArr = arr as [NSString]
    let backArr = asNSArr as [String]
    out.append("arr=\(asNSArr.map { $0.uppercased }.joined(separator: ","))|\(backArr.joined(separator: ","))")

    let set: Set<String> = ["m"]
    let asNSSet = set as Set<NSString>
    let backSet = asNSSet as Set<String>
    out.append("set=\(asNSSet.contains("m" as NSString)),\(backSet.contains("m"))")

    return out
}
