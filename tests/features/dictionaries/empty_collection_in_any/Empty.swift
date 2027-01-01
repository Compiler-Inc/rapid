func emptyCollectionsSummary() -> (Int, Int, String, Int, Int, Int) {
    let plainArray: Any = []
    let plainDict: Any = [:]
    let payload: [String: Any] = [
        "result": [
            "title": "ok",
            "items": [],
            "extra": [:],
        ],
        "numbers": [
            "list": [1, 2],
            "empty": [],
        ],
    ]
    let arr = plainArray as! [Any]
    let dict = plainDict as! [AnyHashable: Any]
    let res = payload["result"] as! [String: Any]
    let items = res["items"] as! [Any]
    let extra = res["extra"] as! [AnyHashable: Any]
    let nums = payload["numbers"] as! [String: Any]
    let emptyNums = nums["empty"] as! [Int]
    return (arr.count, dict.count, res["title"] as! String, items.count, extra.count, emptyNums.count)
}
