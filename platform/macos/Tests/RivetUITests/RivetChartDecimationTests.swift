import Testing
@testable import RivetUI

@Test func chartDecimationPreservesPeaksAndEndpoints() {
    var samples = (0..<16_384).map { RivetChartBatch.Sample(tsNs: Int64($0), value: 0) }
    samples[123] = .init(tsNs: 123, value: 10_000)
    samples[124] = .init(tsNs: 124, value: -10_000)
    let selected = RivetChartDecimation.indices(samples[...], buckets: 800)
    #expect(selected.count <= 3200)
    #expect(selected.first == 0)
    #expect(selected.last == samples.count - 1)
    #expect(selected.contains(123))
    #expect(selected.contains(124))
    #expect(selected == Array(Set(selected)).sorted())
    #expect(RivetChartDecimation.indices(samples[10..<13], buckets: 10) == [10, 11, 12])
    #expect(RivetChartDecimation.indices(samples[0..<0], buckets: 10).isEmpty)
    #expect(RivetChartDecimation.indices(samples[...], buckets: 0).isEmpty)
}

@Test func chartDecimationHandlesFullTimestampRange() {
    let samples: [RivetChartBatch.Sample] = [
        .init(tsNs: .min, value: 0), .init(tsNs: -4, value: 1),
        .init(tsNs: -3, value: -8), .init(tsNs: -2, value: 9),
        .init(tsNs: -1, value: 0), .init(tsNs: 0, value: 1),
        .init(tsNs: 1, value: 0), .init(tsNs: 2, value: -3),
        .init(tsNs: 3, value: 4), .init(tsNs: .max, value: 0),
    ]
    #expect(RivetChartDecimation.indices(samples[...], buckets: 1) == [0, 2, 3, 9])
}
