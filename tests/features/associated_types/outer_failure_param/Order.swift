@available(macOS 15.0, *)
func probeOrder() -> (String, String, String, Int, String, Int, String) {
    let f1: Pipe<Int, SampleError>.Iterator.Failure.Type = Pipe<Int, SampleError>.Iterator.Failure.self
    let f2: Pipe<Int, SampleError>.Failure.Type = Pipe<Int, SampleError>.Failure.self
    let f3: Wrapper<SampleError>.Seq.Failure.Type = Wrapper<SampleError>.Seq.Failure.self

    let p = Pipe<Int, SampleError>(payload: Payload(item: 7, failure: SampleError(code: 42)))
    let it = p.makeAsyncIterator()
    let typedCode: Int = it.payload.failure?.code ?? -1
    let wName = "\(it.witnessType())"

    let seq = Wrapper<SampleError>.Seq(payload: Payload(item: 1, failure: SampleError(code: 9)))
    let seqCode: Int = seq.payload.failure?.code ?? -1

    let explicit = Wrapper<SampleError>.ExplicitIter(error: AltError(tag: "alt"))
    let explicitTag: String = explicit.error.tag

    let aliased = AliasScope.Iter(held: SampleError(code: 5))
    let plain = PlainIter()
    let plainMsg = plain.witnessName(AltError(tag: "ok"))

    return (
        "\(f1)",
        "\(f2)",
        "\(f3)",
        typedCode + seqCode + aliased.held.code,
        explicitTag,
        wName == "\(f1)" ? 1 : 0,
        plainMsg
    )
}
