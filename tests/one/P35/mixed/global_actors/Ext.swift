import Foundation
extension OnMain {
    @objc func inExtension() { seen("in extension") }
    @objc var extended: Int { 3 }
}
