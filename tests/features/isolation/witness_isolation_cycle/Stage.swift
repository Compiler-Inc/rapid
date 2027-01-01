protocol StageSource: AnyObject {
    @MainActor @preconcurrency
    func stageLabel() -> String
}

protocol ExtendedStageSource: StageSource {
    @MainActor @preconcurrency
    func stageCode() -> Int
}

final class Runner {
    func describe(_ source: any StageSource) -> String {
        source.stageLabel()
    }

    func describeExtended(_ source: any ExtendedStageSource) -> String {
        "\(source.stageLabel()):\(source.stageCode())"
    }
}

func runCycleCase() async -> String {
    let source = LocalStage(label: "alpha", code: 7)
    let direct = source.stageLabel()
    let runner = Runner()
    let viaBase = await withCheckedContinuation { continuation in
        let result = runner.describe(source)
        continuation.resume(returning: result)
    }
    let viaExt = runner.describeExtended(source)
    return "\(direct)|\(viaBase)|\(viaExt)"
}

private final class LocalStage: ExtendedStageSource {
    private let label: String
    private let code: Int

    init(label: String, code: Int) {
        self.label = label
        self.code = code
    }

    func stageLabel() -> String {
        label
    }

    func stageCode() -> Int {
        code
    }
}
