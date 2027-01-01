import Foundation
import WrapLib

struct Config: Decodable {
    @Toggle(note: "Enable extra output.")
    var verbose = false

    @Setting(note: Note("Repeat count.", detail: "n"))
    var count = 3
}

let json = Data("{\"verbose\":true,\"count\":7}".utf8)
let cfg = try JSONDecoder().decode(Config.self, from: json)
let helper = PlainHelper(seed: cfg.count)
print(cfg.verbose, helper.seed)
