import Foundation

/// A typedef of a string with a type of its own: a result that is one object in a struct.
func activity(_ activity: ProcessInfo) -> ProcessInfo.ThermalState { activity.thermalState }

func kind(of path: String) throws -> FileAttributeType? {
    try FileManager.default.attributesOfItem(atPath: path)[.type] as? FileAttributeType
}

func domain(of error: NSError) -> String { error.domain }

func key(_ component: NSLocale.Key) -> NSLocale.Key { component }

func name(of locale: NSLocale, for key: NSLocale.Key) -> String {
    locale.object(forKey: key) as? String ?? "none"
}

func runMode(_ loop: RunLoop) -> RunLoop.Mode? { loop.currentMode }

func note(_ name: Notification.Name) -> NSNotification.Name { NSNotification(name: name, object: nil).name }
