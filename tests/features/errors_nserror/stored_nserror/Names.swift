import Foundation

func name(_ step: Int) -> String {
    do {
        return try load(step)
    } catch let e as URLError {
        return "url \(e.code.rawValue) \(e.code == .badURL)"
    } catch let e as CocoaError where e.code == .fileNoSuchFile {
        return "cocoa \(e.code.rawValue) \(e.userInfo["step"] as? Int ?? -1)"
    } catch {
        return "other \(error)"
    }
}
