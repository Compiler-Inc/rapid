import Foundation
@MainActor @objc protocol Asked { func req(); @objc optional func maybe() }
class Answers: NSObject, Asked { func req() { seen("req") }; func maybe() { seen("maybe") } }
