let runner = Runner()
runner.apply(SampleReader.handle, to: 5) { SampleReader() }
runner.apply(SampleWriter.handle, to: 7) { SampleWriter() }
runner.apply(SampleReader.handle, to: "abc") { SampleReader() }
runner.apply(SampleWriter.handle, to: "yes") { SampleWriter() }
for line in runner.out { print(line) }
