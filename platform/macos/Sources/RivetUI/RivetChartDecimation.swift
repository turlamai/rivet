// Presentation-only reduction. Mirrors the portable C++ chart decimator.
enum RivetChartDecimation {
    static func indices(_ samples: ArraySlice<RivetChartBatch.Sample>, buckets: Int) -> [Int] {
        let count = samples.count
        guard count > 0, buckets > 0 else { return [] }
        let budget = min(buckets, count)
        guard count / 4 > budget || (count / 4 == budget && count % 4 != 0) else {
            return Array(samples.indices)
        }
        let origin = UInt64(bitPattern: samples[samples.startIndex].tsNs)
        let span = UInt64(bitPattern: samples[samples.endIndex - 1].tsNs) &- origin
        func bucket(_ i: Int) -> Int {
            guard span > 0 else { return 0 }
            let offset = UInt64(bitPattern: samples[i].tsNs) &- origin
            if offset >= span { return budget - 1 }
            let scaled = Double(offset) / Double(span) * Double(budget)
            return scaled >= Double(budget) ? budget - 1 : Int(scaled)
        }
        var result: [Int] = []
        result.reserveCapacity(budget * 4)
        var first = samples.startIndex
        var low = first
        var high = first
        var current = bucket(first)
        func flush(_ last: Int) {
            for index in [first, low, high, last].sorted() {
                if result.last != index { result.append(index) }
            }
        }
        for i in (samples.startIndex + 1)..<samples.endIndex {
            let next = bucket(i)
            if next != current {
                flush(i - 1)
                first = i
                low = i
                high = i
                current = next
            } else {
                if samples[i].value < samples[low].value { low = i }
                if samples[i].value > samples[high].value { high = i }
            }
        }
        flush(samples.endIndex - 1)
        return result
    }
}
