import Foundation

final class Job: NSObject, ProgressReporting {
    let progress = Progress(totalUnitCount: 8)

    func step(_ units: Int64) { progress.completedUnitCount += units }
}

func reporter(_ value: Any) -> (any ProgressReporting)? { value as? any ProgressReporting }

func done(_ value: Any) -> Double { reporter(value)?.progress.fractionCompleted ?? -1 }

func isObject(_ value: Any) -> Bool { value is any NSObjectProtocol }
