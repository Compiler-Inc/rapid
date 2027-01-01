import Foundation

func check(_ mode: Int) -> String {
    let runner = TaskRunner()
    do {
        try runner.runMode(mode)
        return "ok"
    } catch let error as TaskError where error.code == .canceled {
        return "canceled \(error.code.rawValue) \(error == TaskError(.canceled))"
    } catch let error as TaskError where error.code == .timeout {
        return "timeout \(error.code.rawValue) \(error.errorCode)"
    } catch is TaskError {
        return "other-task"
    } catch {
        return "unknown"
    }
}

func run() {
    for mode in 0...3 {
        print(check(mode))
    }
    let built = TaskError(.timeout)
    print(built.code == .timeout, TaskError.canceled.rawValue, TaskError.errorDomain)
}
